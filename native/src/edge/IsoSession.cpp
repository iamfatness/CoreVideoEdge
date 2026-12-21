#include "edge/IsoSession.h"
#ifdef EDGE_STALL_LAB
#include "Stall.h"
#endif

#include "core/BoundedAsyncLog.h"
#include "edge/SteadyClock.h"
#include "modules/RecordingArtifactNaming.h"
#include "rpc/Json.h"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <future>

namespace corevideo::edge {
namespace {

using rpc::Json;
namespace naming = modules::recording;

}  // namespace

std::string utcNowIso8601() {
  const auto now = std::chrono::system_clock::now();
  const auto seconds = std::chrono::system_clock::to_time_t(now);
  const auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
  std::tm tm{};
  gmtime_s(&tm, &seconds);
  char text[40];
  std::snprintf(text, sizeof(text), "%04d-%02d-%02dT%02d:%02d:%02d.%03lldZ", tm.tm_year + 1900, tm.tm_mon + 1,
                tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, static_cast<long long>(millis));
  return text;
}

bool allIsosFinalized(const std::vector<IsoSourceHealth>& streams) {
  return !streams.empty() && std::all_of(streams.begin(), streams.end(), [](const auto& h) {
    return h.state == "finalized" && h.bytes > 0;
  });
}

std::string isoMediaWarning(const IsoSourceHealth& h) {
  if (!h.warning.empty()) return h.warning;
  if (h.state == "finalized" && h.videoFrames == 0) return "No camera frames were recorded.";
  if (h.videoDropped || h.videoLost || h.audioLostPackets) {
    return "Media loss: " + std::to_string(h.videoLost) + " video frame(s) lost, " +
           std::to_string(h.videoDropped) + " dropped by the encoder, " +
           std::to_string(h.audioLostPackets) + " audio packet(s) lost.";
  }
  return {};
}

std::string sessionFolderName(const std::string& prefix, const std::string& stamp) {
  return naming::sanitizeForFilename(prefix, "edge") + "-" + stamp;
}

std::string isoFileName(int index, const std::string& displayName, const std::string& sourceId) {
  char head[16];
  std::snprintf(head, sizeof(head), "ISO-%02d-", index);
  return std::string(head) + naming::sanitizeForFilename(displayName, sourceId) + ".mp4";
}

IsoSession::~IsoSession() {
  if (active_) stop();
  else if (stoppedUtc_.empty()) cancelPrepared();
}

std::string IsoSession::prepare(const IsoSessionRequest& request, const std::atomic<bool>& cancelled) {
  if (active_) return "Already recording.";
  volumeWarning_.clear();
  capacity_.reset();
  samples_.clear();
  files_.clear();
  growth_.clear();
  manifestError_.clear();
  manifestDirty_ = false;
  sessionDir_.clear();
  recorders_.clear();
  if (request.sources.empty()) return "Turn on ISO for at least one subscribed source.";
  if (request.folder.empty()) return "Choose a record folder first.";
  std::error_code ec;
  const auto folder = std::filesystem::absolute(request.folder, ec);
  if (ec) return "The record folder path is not valid: " + utf8Path(request.folder);
  std::filesystem::create_directories(folder, ec);
  if (ec || !std::filesystem::is_directory(folder)) {
    return "Cannot use record folder " + utf8Path(folder) + ": " + (ec ? ec.message() : "not a directory") + ".";
  }
#ifdef EDGE_STALL_LAB
  lab::block("disk", 2);
#endif
  auto space = std::filesystem::space(folder, ec);
#ifdef EDGE_STALL_LAB
  if (lab::selected("late-space")) {
    core::nativeLogf("[lab] begin late-space at start\n");
    space.available = 1;
  }
#endif
  if (cancelled.load()) return "Opening cancelled.";
  if (ec) return "Cannot read free space for " + utf8Path(folder) + ": " + ec.message() + ".";
  const auto disk = estimateDisk(space.available, request.sources.size(), request.writer, request.plan);
  if (!disk.refusal.empty()) return disk.refusal;

  auto dir = folder / pathFromUtf8(sessionFolderName(request.prefix, naming::sessionTimestampFolder()));
  for (int n = 2; std::filesystem::exists(dir) && n < 100; ++n) {
    dir = folder / pathFromUtf8(sessionFolderName(request.prefix, naming::sessionTimestampFolder()) + "-" + std::to_string(n));
  }
  if (!std::filesystem::create_directory(dir, ec) || ec) {
    return "Cannot create the session folder " + utf8Path(dir) + ": " + (ec ? ec.message() : "already exists") + ".";
  }
  {
    // Prove we can write here before announcing a take.
    const auto probe = dir / ".write-probe";
    std::ofstream out(probe, std::ios::binary);
    out << "ok";
    out.close();
    if (!out || !std::filesystem::exists(probe)) {
      std::filesystem::remove(dir, ec);  // never recursively delete a populated take directory
      return "The record folder is not writable: " + utf8Path(folder) + ".";
    }
    std::filesystem::remove(probe, ec);
  }

  capacity_ = disk;
  volumeWarning_ = disk.warning;
  request_ = request;
  request_.folder = folder;
  sessionDir_ = dir;

  stoppedUtc_.clear();
  recorders_.clear();
  participantHistory_.clear();

  Json::Array intended;
  int number = 0;
  for (const auto& source : request.sources) {
    const auto file = isoFileName(++number, source.displayName, "slot" + std::to_string(source.slot));
    files_.push_back(dir / pathFromUtf8(file));
    intended.emplace_back(Json::Object{{"slot", source.slot}, {"bindingGeneration", static_cast<double>(source.generation)}, {"file", file}});
  }
  if (!journal_.open(TakeJournal::defaultIndex(), dir, request.takeId,
                     {{"slots", Json(std::move(intended))}, {"utc", utcNowIso8601()}}))
    return "Could not register recovery metadata. Check local app data and the recording drive.";
  gaps_.assign(request.sources.size(), {});
  held_.assign(request.sources.size(), {});
  stopReason_.clear();
  elapsedAtStop_ = 0;
  std::string failure;
  std::vector<std::future<std::string>> opening;
  int index = 0;
  for (const auto& source : request_.sources) {
    if (cancelled.load()) {
      failure = "Opening cancelled.";
      break;
    }
    ++index;
    IsoSourceConfig config;
    config.index = index;
    config.slot = source.slot;
    config.slotUuid = source.slotUuid;
    config.participantId = source.participantId;
    config.generation = source.generation;
    config.displayName = source.displayName;
    config.path = files_[index - 1];
    growth_.emplace_back();
    config.shmPrefix = request_.shmPrefix;
    config.isoRingEpoch = request_.isoRingEpoch;

    config.writer = request_.writer;
    config.writer.constantFps = source.constantFps;
    auto* recorder = recorders_.emplace_back(std::make_unique<Recorder>()).get();
    participantHistory_.push_back({source.participantId});
    opening.push_back(std::async(std::launch::async, [this, recorder, config, &cancelled] {
      std::string error;
#ifdef EDGE_ISO_PROCESS
      const bool ok = recorder->start(config, error, cancelled);
#else
      const bool ok = recorder->start(config, error);
#endif
      if (!ok) return "S" + std::to_string(config.slot) + " " + error;
      auto ready = recorder->health();
      if (ready.state == "failed") return "S" + std::to_string(config.slot) + " failed before start.";
      ready.state = "ready";
      updateProgress(ready);
      return std::string{};
    }));
  }
  for (auto& task : opening) {
    auto error = task.get();
    if (failure.empty()) failure = std::move(error);
  }
  if (failure.empty()) {
    for (const auto& recorder : recorders_) {
      const auto h = recorder->health();
      if (h.state == "failed") failure = "S" + std::to_string(h.slot) + " failed before start.";
    }
  }
  if (!failure.empty()) {
    // All or nothing: a take that silently lacks one requested ISO is the
    // failure this whole design exists to prevent.
    cancelPrepared();  // preserve artifacts for recovery
    return failure;
  }
  return {};
}

void IsoSession::setProgress(std::vector<IsoSourceHealth> snapshot) {
  std::lock_guard lock(progressMutex_);
  progress_ = std::move(snapshot);
}

void IsoSession::updateProgress(const IsoSourceHealth& stream) {
  std::lock_guard lock(progressMutex_);
  for (auto& current : progress_)
    if (current.slot == stream.slot) current = stream;
}

std::vector<IsoSourceHealth> IsoSession::progress() const {
  std::lock_guard lock(progressMutex_);
  return progress_;
}

void IsoSession::cancelPrepared() {
  if (active_) return;
#ifdef EDGE_ISO_PROCESS
  for (auto& recorder : recorders_) recorder->cancelPrepared();
#else
  const auto now = steadyNow100ns();
  for (auto& recorder : recorders_) recorder->stop(now);
#endif
  if (released()) recorders_.clear();
  journal_.finish(false, 0, {{"reason", "open-not-completed"}});
}

bool IsoSession::released() const {
#ifdef EDGE_ISO_PROCESS
  for (const auto& recorder : recorders_) if (!recorder->released()) return false;
#endif
  return true;
}

void IsoSession::discardFinishedWriters() {
  // The controller has copied the terminal health and joined the operation.
  // Do not retain process handles and mapped channels until the next take.
  if (active_ || !released()) return;
  recorders_.clear();
  participantHistory_.clear();
  files_.clear();
  growth_.clear();
  samples_.clear();
  setProgress({});
}

void IsoSession::begin(std::int64_t epoch100ns) {
  // ONE epoch for every file in the take (Pro: one RecordingPtsClock epoch
  // across all ISO writers), so a clap lands at the same timestamp everywhere.
  // Taken after every file is open: no file's head waits on another's setup.
  epoch100ns_ = epoch100ns;
  markers_ = 0;
  startedUtc_ = utcNowIso8601();
  checkpointAt_ = epoch100ns_;
  samples_.push_back({epoch100ns_, 0});
  journal_.post("started", 0, {{"startedUtc", startedUtc_}});
  for (auto& recorder : recorders_) recorder->begin(epoch100ns_);
  active_ = true;
  writeManifest(false);
  core::nativeLogf("[iso] take started: %s (%zu ISO)\n", utf8Path(sessionDir_).c_str(), recorders_.size());
}

void IsoSession::stop(std::int64_t stopAt, std::string reason) {
  if (!active_) return;
  if (!stopAt) stopAt = steadyNow100ns();
  stopReason_ = std::move(reason);
  elapsedAtStop_ = std::max<std::int64_t>(0, (stopAt - epoch100ns_) / 10'000);
  journal_.post("stopping", elapsedAtStop_, {{"reason", stopReason_}});
  std::vector<std::future<void>> stopping;
  for (auto& recorder : recorders_) {
    stopping.push_back(std::async(std::launch::async, [this, worker = recorder.get(), stopAt] {
      worker->stop(stopAt);
      updateProgress(worker->health());
    }));
  }
  for (auto& f : stopping) f.get();
  if (manifestWrite_.valid()) manifestError_ = manifestWrite_.get();
  manifestDirty_ = false;
  volumeWarning_.clear();
  stoppedUtc_ = utcNowIso8601();
  journal_.drain();
  writeManifest(true);
  const bool complete = manifestError_.empty() && allIsosFinalized(health()) && released() && !journal_.failed();
  journal_.finish(complete, elapsedAtStop_, {{"reason", stopReason_}, {"stoppedUtc", stoppedUtc_},
      {"manifestCommitted", manifestError_.empty()}}, [this] { writeManifest(true); });
  active_ = false;
  core::nativeLogf("[iso] take stopped: %s\n", utf8Path(sessionDir_).c_str());
}

std::vector<IsoSourceHealth> IsoSession::health() const {
  std::vector<IsoSourceHealth> out;
  for (size_t i = 0; i < recorders_.size(); ++i) {
    auto h = recorders_[i]->health();
    if (active_ && h.state == "recording" && i < growth_.size()) {
      h.probeFailed = growth_[i].failed;
      h.observedBytes = growth_[i].bytes;
      if (growth_[i].changedAt)
        h.msSinceGrowth = (steadyNow100ns() - growth_[i].changedAt) / 10'000;
    }
    out.push_back(std::move(h));
  }
  return out;
}

void IsoSession::checkpoint(std::int64_t now) {
  if (now - checkpointAt_ < 10'000'000) return;
  checkpointAt_ = now;
  const auto elapsed = (now - epoch100ns_) / 10'000;
  Json::Array streams;
  const auto current = health();
  for (size_t i = 0; i < current.size(); ++i) {
    const auto& h = current[i];
    const std::string gap = !held_[i].empty() ? held_[i] : h.state == "failed" ? "writer-failed" : h.heartbeatAgeMs >= 5000 ? "writer-stalled"
        : h.msSinceVideo > 3000 || (h.msSinceVideo < 0 && elapsed > 5000) ? "video-unavailable" : "";
    if (gaps_[i] != gap) {
      if (!gaps_[i].empty()) journal_.post("gap-end", elapsed, {{"reason", gaps_[i]}}, h.slot);
      if (!gap.empty()) journal_.post("gap-start", elapsed, {{"reason", gap}}, h.slot);
      gaps_[i] = gap;
    }
    Json::Object stream{{"slot", h.slot}, {"bindingGeneration", static_cast<double>(request_.sources[i].generation)},
                        {"state", h.state}, {"videoFrames", static_cast<double>(h.videoFrames)},
                        {"videoLost", static_cast<double>(h.videoLost)}, {"videoDropped", static_cast<double>(h.videoDropped)},
                        {"heldRepeats", static_cast<double>(h.heldRepeats)}, {"audioSamples", static_cast<double>(h.audioSamples)},
                        {"silenceSamples", static_cast<double>(h.silenceSamples)},
                        {"audioLostPackets", static_cast<double>(h.audioLostPackets)}};
    if (!h.probeFailed && h.observedBytes >= 0) stream.emplace("observedBytes", static_cast<double>(h.observedBytes));
    streams.emplace_back(std::move(stream));
  }
  journal_.post("checkpoint", elapsed, {{"streams", Json(std::move(streams))}});
}

void IsoSession::pollStorage(bool probe) {
  checkpoint(steadyNow100ns());
  using namespace std::chrono_literals;
  if (manifestWrite_.valid() && manifestWrite_.wait_for(0ms) == std::future_status::ready) {
    manifestError_ = manifestWrite_.get();
    if (manifestDirty_) writeManifest(false);
  }
  if (volumeProbe_.valid()) {
    if (volumeProbe_.wait_for(0ms) != std::future_status::ready) {
      if (steadyNow100ns() - probeStarted_ > 50'000'000) {
        capacity_.reset();
        volumeWarning_ = "Storage checks delayed. Free space and file growth are unknown.";
        for (auto& g : growth_) g.failed = true;
      }
      return;
    }
    try {
      const auto next = volumeProbe_.get();
      if (next.epoch == epoch100ns_ && next.bytes.size() == growth_.size()) {
        volumeWarning_ = next.warning;
        capacity_.reset();
        std::uint64_t observed = 0, total = 0;
        bool measured = true;
        for (auto bytes : next.bytes) {
          if (bytes < 0 || static_cast<std::uint64_t>(bytes) > UINT64_MAX - total) { measured = false; break; }
          total += static_cast<std::uint64_t>(bytes);
        }
        if (measured) {
          samples_.push_back({next.measuredAt, total});
          while (samples_.size() > 1 && (samples_.size() > 16 ||
                 next.measuredAt - samples_[1].at >= 600'000'000)) samples_.pop_front();
          const auto& first = samples_.front();
          const auto span = next.measuredAt - first.at;
          if (span >= 600'000'000 && total >= first.total) {
            const auto delta = total - first.total;
            const auto elapsedMs = static_cast<std::uint64_t>(span / 10000);
            if (delta <= (UINT64_MAX - elapsedMs) / 1000)
              observed = (delta * 1000 + elapsedMs - 1) / elapsedMs;
          }
        } else samples_.clear();
        if (next.available) {
          capacity_ = estimateDisk(*next.available, files_.size(), request_.writer, request_.plan, observed);
          volumeWarning_ = capacity_->warning;
        }
        for (size_t i = 0; i < growth_.size(); ++i) {
          auto& g = growth_[i];
          g.failed = next.bytes[i] < 0;
          if (g.failed) continue;
          if (next.bytes[i] > g.bytes) g.changedAt = next.measuredAt;
          g.bytes = next.bytes[i];
        }
      }
    } catch (const std::exception&) {
      capacity_.reset();
      volumeWarning_ = "Storage check failed. Check the recording drive.";
      for (auto& g : growth_) g.failed = true;
    }
  }
  if (!probe) return;
  // At most one outstanding read-only probe, including across takes. The
  // Windows pool owns immutable values only. No references to the session
  // and no future destructor waiting for a disconnected volume at shutdown.
  using Task = std::packaged_task<StorageReading()>;
  auto task = std::make_unique<Task>([dir = sessionDir_, files = files_,
                                      epoch = epoch100ns_] {
    StorageReading result;
    result.epoch = epoch;
    std::error_code ec;
    const auto space = std::filesystem::space(dir, ec);
    if (ec) result.warning = "Cannot read free space on the record volume: " + ec.message() + ".";
    else result.available = space.available;
    for (const auto& path : files) {
      const auto bytes = std::filesystem::file_size(path, ec);
      result.bytes.push_back(ec || bytes > INT64_MAX ? -1 : static_cast<std::int64_t>(bytes));
    }
#ifdef EDGE_STALL_LAB
    if (lab::selected("reserve") || lab::selected("reserve-manifest")) {
      // First poll below ten usable minutes, second at the reserve,
      // then simulate an inaccessible drive. Never fill the host disk.
      static std::atomic<int> polls{0};
      const auto poll = polls++;
      core::nativeLogf("[lab] begin %s poll=%d\n",
                      lab::selected("reserve") ? "reserve" : "reserve-manifest", poll);
      if (poll < 2) result.available = (2ull << 30) + (poll == 0 ? 256ull << 20 : 0);
      else {
        result.available.reset();
        result.warning = "Cannot read free space on the record volume: drive offline.";
        for (auto& bytes : result.bytes) bytes = -1;
      }
    }
#endif
    result.measuredAt = steadyNow100ns();
    return result;
  });
  auto future = task->get_future();
  probeStarted_ = steadyNow100ns();
  auto* work = task.release();
  if (TrySubmitThreadpoolCallback([](PTP_CALLBACK_INSTANCE, void* context) {
        std::unique_ptr<Task> owner(static_cast<Task*>(context));
        (*owner)();
      }, work, nullptr)) {
    volumeProbe_ = std::move(future);
  } else {
    delete work;
    capacity_.reset();
    volumeWarning_ = "Storage check unavailable.";
    for (auto& g : growth_) g.failed = true;
  }
}

bool IsoSession::mark(const std::string& label, std::int64_t elapsedMs) {
  if (!active_ || markers_ >= 1024 || journal_.failed() || journal_.delayed()) return false;
  if (!journal_.post("marker", elapsedMs, {{"label", label}, {"utc", utcNowIso8601()}})) return false;
  ++markers_;
  return true;
}

void IsoSession::hold(int slot, const std::string& reason) {
  for (size_t i = 0; i < recorders_.size(); ++i) {
    if (request_.sources[i].slot != slot) continue;
    recorders_[i]->setParticipant(0, 0);
    const auto elapsed = (steadyNow100ns() - epoch100ns_) / 10'000;
    if (!gaps_[i].empty()) journal_.post("gap-end", elapsed, {{"reason", gaps_[i]}}, slot);
    held_[i] = gaps_[i] = reason;
    journal_.post("gap-start", elapsed, {{"reason", reason}}, slot);
  }
}

void IsoSession::rebind(int slot, std::uint32_t participantId, std::uint32_t generation) {
  for (size_t i = 0; i < recorders_.size(); ++i) {
    if (request_.sources[i].slot != slot) continue;
    const auto elapsed = (steadyNow100ns() - epoch100ns_) / 10'000;
    if (!gaps_[i].empty()) journal_.post("gap-end", elapsed, {{"reason", gaps_[i]}}, slot);
    gaps_[i].clear();
    held_[i].clear();
    request_.sources[i].generation = generation;
    recorders_[i]->setParticipant(participantId, generation);
    participantHistory_[i].push_back(participantId);
    journal_.post("binding", (steadyNow100ns() - epoch100ns_) / 10'000,
                  {{"bindingGeneration", static_cast<double>(generation)}}, slot);
  }
  if (active_) writeManifest(false);
}

void IsoSession::writeManifest(bool final) {
  if (!final && manifestWrite_.valid()) {
    manifestDirty_ = true;  // coalesce rebinds, never race a temp-file replacement
    return;
  }
  manifestDirty_ = false;
  Json::Array isos;
  const auto healths = health();
  for (size_t i = 0; i < healths.size(); ++i) {
    const auto& h = healths[i];
    Json::Array ids;
    for (auto id : participantHistory_[i]) ids.emplace_back(static_cast<double>(id));
    Json::Object entry{
        {"index", h.index},
        {"slot", request_.sources[i].slotUuid},
        {"sourceId", "zoom:" + std::to_string(participantHistory_[i].front())},
        {"kind", "zoom-participant"},
        {"name", h.displayName},
        {"file", utf8Path(files_[i].filename())},
        {"zoomUserIds", Json(std::move(ids))},
        {"state", h.state},
        {"frameRate", request_.sources[i].constantFps > 0
                          ? std::to_string(request_.sources[i].constantFps) + " (constant)"
                          : std::string("variable (source timing)")},
    };
    if (final) {
      if (h.lastWidth && h.lastHeight) {
        entry.emplace("inputWidth", static_cast<int>(h.lastWidth));
        entry.emplace("inputHeight", static_cast<int>(h.lastHeight));
      }
      entry.emplace("videoFrames", static_cast<double>(h.videoFrames));
      entry.emplace("prerollFrames", static_cast<double>(h.prerollFrames));
      entry.emplace("videoLost", static_cast<double>(h.videoLost));
      entry.emplace("videoDropped", static_cast<double>(h.videoDropped));
      entry.emplace("heldRepeats", static_cast<double>(h.heldRepeats));
      entry.emplace("encoderBacklogPeak", static_cast<double>(h.encoderBacklogPeak));
      entry.emplace("cadenceRepeats", static_cast<double>(h.cadenceRepeats));
      entry.emplace("cadenceSkipped", static_cast<double>(h.cadenceSkipped));
      entry.emplace("audioSamples", static_cast<double>(h.audioSamples));
      entry.emplace("silenceSamples", static_cast<double>(h.silenceSamples));
      entry.emplace("audioLostPackets", static_cast<double>(h.audioLostPackets));
      entry.emplace("bytes", static_cast<double>(h.bytes));
    }
    if (!h.encoder.empty()) entry.emplace("encoder", h.encoder);
    const auto warning = isoMediaWarning(h);
    if (!warning.empty()) entry.emplace("warning", warning);
    isos.emplace_back(std::move(entry));
  }
  Json::Object manifest{
      {"product", "CoreVideo Edge"},
      {"version", EDGE_VERSION},
      {"session", utf8Path(sessionDir_.filename())},
      {"node", request_.nodeName},
      {"meetingId", request_.meetingId},
      {"startedUtc", startedUtc_},
      {"complete", final && allIsosFinalized(healths) && released() && !journal_.failed()},
      {"epoch", Json::Object{
          {"note", "Every file's t=0 is this instant. steady100ns is the Windows QPC-based steady clock of this node; "
                   "startedUtc is the same instant on the wall clock, for aligning takes from several nodes."},
          {"steady100ns", static_cast<double>(epoch100ns_)},
      }},
      {"video", Json::Object{
          {"codec", "h264"},
          {"width", request_.writer.width},
          {"height", request_.writer.height},
          {"frameRate", "per ISO (isos[].frameRate)"},
          {"bitrateMbps", request_.writer.videoBitrateMbps},
          {"range", "bt709-full"},
      }},
      {"audio", Json::Object{
          {"codec", "aac"},
          {"sampleRate", request_.writer.audioSampleRate},
          {"channels", 2},
          {"bitrateKbps", request_.writer.audioBitrateKbps},
          {"content", "isolated participant audio (pre-mix), silence-filled to the epoch"},
      }},
      {"isos", Json(std::move(isos))},
  };
  manifest.emplace("takeId", request_.takeId);
  Json::Array failed, openGaps;
  for (size_t i = 0; i < healths.size(); ++i) {
    const auto& h = healths[i];
    if (final && (h.state != "finalized" || h.bytes <= 0)) failed.emplace_back(h.slot);
    if (!gaps_[i].empty()) openGaps.emplace_back(Json::Object{{"slot", h.slot}, {"reason", gaps_[i]}});
  }
  Json::Object outcome{{"schemaVersion", 1}, {"verification", "unverified"},
                       {"failedSlots", Json(std::move(failed))}, {"openGaps", Json(std::move(openGaps))}};
  if (request_.plan.minutes)
    outcome.emplace("intendedDurationMs", static_cast<double>(request_.plan.minutes * 60000));
  if (final) {
    manifest.emplace("stoppedUtc", stoppedUtc_);
    outcome.emplace("stopReason", stopReason_);
    outcome.emplace("priorWorstFlushMs", static_cast<double>(journal_.worstFlushMs()));
    outcome.emplace("priorWorstCommitMs", static_cast<double>(journal_.worstCommitMs()));
    outcome.emplace("priorWorstQueueMs", static_cast<double>(journal_.worstQueueMs()));
    if (journal_.failed()) outcome.emplace("journalWarning", journal_.writeFailed() ? "write-failed" : "flush-delayed");
    outcome.emplace("elapsedMs", static_cast<double>(elapsedAtStop_));
    if ((stopReason_ != "operator" && stopReason_ != "quit") ||
        static_cast<std::uint64_t>(elapsedAtStop_) < request_.plan.minutes * 60000)
      outcome.emplace("warning", "Take interrupted. Verify the duration before handoff.");
  }
  manifest.emplace("outcome", Json(std::move(outcome)));
  const auto path = sessionDir_ / "manifest.json";
  auto save = [path, text = Json(std::move(manifest)).stringify()]() -> std::string {
    if (saveManifest(path, text)) return {};
    const auto error = "Could not write " + utf8Path(path) + ".";
    core::nativeLogf("[iso] %s\n", error.c_str());
    return error;
  };
  if (final) manifestError_ = save();
  else manifestWrite_ = std::async(std::launch::async, std::move(save));
}

}  // namespace corevideo::edge
