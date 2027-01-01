#include "edge/Utf8Path.h"
#include "edge/IsoSourceRecorder.h"
#ifdef EDGE_STALL_LAB
#include "Stall.h"
#endif

#include "core/BoundedAsyncLog.h"
#include "edge/IsoAudioTimeline.h"
#include "edge/IsoWriteQueue.h"
#include "edge/FastConform.h"
#include "edge/SteadyClock.h"
#include "modules/IsoFrameConform.h"
#include "modules/ZoomEngineClient.h"

#include "engine-ipc.h"
#include "audio-arrival.h"
#include "iso-video-ring.h"

#include <mfapi.h>
#include <objbase.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <vector>

namespace corevideo::edge {
namespace {

constexpr auto kPoll = std::chrono::milliseconds(5);


struct ComMfScope {
  bool com = false;
  bool mf = false;
  ComMfScope() {
    com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    mf = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE));
  }
  ~ComMfScope() {
    if (mf) MFShutdown();
    if (com) CoUninitialize();
  }
};

std::int64_t msSince(std::int64_t then100ns, std::int64_t now100ns) {
  return then100ns <= 0 ? -1 : (now100ns - then100ns) / 10'000;
}

}  // namespace

IsoSourceRecorder::~IsoSourceRecorder() {
  if (thread_.joinable()) stop(steadyNow100ns());
}

bool IsoSourceRecorder::start(const IsoSourceConfig& config, std::string& error) {
  config_ = config;
  binding_.store(bindingKey(config.participantId, config.generation));
  {
    std::lock_guard<std::mutex> lock(healthMutex_);
    health_ = {};
    health_.index = config.index;
    health_.slot = config.slot;
    health_.displayName = config.displayName;
    health_.participantId = config.participantId;
    health_.path = utf8Path(config.path);
    health_.state = "opening";
  }
  stopRequested_ = false;
  begun_ = false;
  thread_ = std::thread([this] { run(); });
  std::unique_lock<std::mutex> lock(openMutex_);
  openCv_.wait(lock, [this] { return openDone_; });
  if (!openOk_) {
    error = openError_;
    lock.unlock();
    thread_.join();
    return false;
  }
  return true;
}

void IsoSourceRecorder::begin(std::int64_t epoch100ns) {
  epoch100ns_.store(epoch100ns);
  begun_.store(true);
}

void IsoSourceRecorder::stop(std::int64_t stop100ns) {
  stopAt100ns_.store(stop100ns);
  stopRequested_.store(true);
  if (thread_.joinable()) thread_.join();
}

void IsoSourceRecorder::setParticipant(std::uint32_t participantId, std::uint32_t generation) {
  binding_.store(bindingKey(participantId, generation));
  std::lock_guard<std::mutex> lock(healthMutex_);
  health_.participantId = participantId;
}

IsoSourceHealth IsoSourceRecorder::health() const {
  std::lock_guard<std::mutex> lock(healthMutex_);
  return health_;
}

void IsoSourceRecorder::setWarning(const std::string& text) {
  std::lock_guard<std::mutex> lock(healthMutex_);
  if (health_.warning.empty()) health_.warning = text;
  core::nativeLogf("[iso] %s: %s\n", config_.displayName.c_str(), text.c_str());
}

void IsoSourceRecorder::run() {
  ComMfScope scope;
  IsoMp4Writer writer;
  std::string error;
#ifdef EDGE_STALL_LAB
  lab::block("open", config_.slot);
#endif
  bool opened = scope.com && scope.mf;
#ifdef EDGE_STALL_LAB
  if (config_.slot == 2 && lab::selected("hardware")) {
    opened = false;
    if (lab::injected) *lab::injected = 1;
    error = "test hardware refusal";
  }
#endif
  if (opened) opened = writer.open(config_.path, config_.writer, error);
  if (!scope.com || !scope.mf) error = "Media Foundation is not available on this machine";
  if (!opened && config_.writer.hardwareEncode && scope.mf) {
    // A GPU with no free encoder session (consumer cards cap them) or no H.264
    // MFT at all: fall back to the software encoder for THIS file, and say so
    // through the measured encoder path rather than pretending.
    core::nativeLogf("[iso] %s: hardware encoder open failed (%s); retrying in software\n",
                     config_.displayName.c_str(), error.c_str());
    auto settings = config_.writer;
    settings.hardwareEncode = false;
    error.clear();
    opened = writer.open(config_.path, settings, error);
  }
  {
    std::lock_guard<std::mutex> lock(openMutex_);
    openDone_ = true;
    openOk_ = opened;
    openError_ = opened ? std::string() : "ISO " + config_.displayName + ": " + error;
  }
  openCv_.notify_all();
  if (!opened) {
    std::lock_guard<std::mutex> lock(healthMutex_);
    health_.state = "failed";
    health_.warning = openError_;
    return;
  }
  {
    std::lock_guard<std::mutex> lock(healthMutex_);
    health_.state = "recording";
    health_.encoder = writer.encoderPath();
  }

  // Hold until every file of the take is open and the epoch is set.
  while (!begun_.load() && !stopRequested_.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  const std::int64_t epoch = begun_.load() ? epoch100ns_.load() : steadyNow100ns();

  // Pro #1702: the ring reader and this Media Foundation thread are separate.
  // The reader never waits on WriteSample; this thread writes every queued
  // operation in order. One second of pictures at the capture rate rides
  // through a write stall; four seconds of audio.
  const int captureFps = std::max({config_.writer.nominalFps, config_.writer.constantFps, 30});
  IsoWriteQueue queue(isoWriteQueueDepth(captureFps), std::int64_t{4} * config_.writer.audioSampleRate);
  WriterShare share;
  auto& failed = share.failed;
  std::int64_t realAudio = 0;  // the reader's; read here only after it has joined
  {
    std::lock_guard<std::mutex> lock(healthMutex_);
    health_.writeQueueDepth = queue.videoDepth();
  }

  std::thread reader([&] { readRings(epoch, queue, share, realAudio); });

  std::int64_t maxVideoWrite = 0, maxAudioWrite = 0;
  const auto fail = [&](const std::string& what) {
    if (!failed.exchange(true)) setWarning(what + error);
  };
  for (;;) {
    bool finished = false;
    auto op = queue.pop(std::chrono::milliseconds(20), finished);
    if (op && !failed.load()) {
      const auto start = steadyNow100ns();
      switch (op->kind) {
        case IsoWriteOp::Kind::Video:
#ifdef EDGE_STALL_LAB
          if (op->pts100ns >= 20'000'000) lab::block("video", config_.slot);
#endif
          if (!writer.writeVideo(op->nv12.data(), op->pts100ns, error)) fail("ISO writer stopped writing video: ");
          maxVideoWrite = std::max(maxVideoWrite, steadyNow100ns() - start);
          break;
        case IsoWriteOp::Kind::Audio:
#ifdef EDGE_STALL_LAB
          if (op->pts100ns >= 20'000'000) lab::block("audio", config_.slot);
#endif
          if (!writer.writeAudio(op->stereo.data(), op->frames, error)) fail("ISO writer stopped writing audio: ");
          maxAudioWrite = std::max(maxAudioWrite, steadyNow100ns() - start);
          break;
        case IsoWriteOp::Kind::Silence:
          if (!writer.writeSilence(op->frames, error)) fail("ISO writer stopped writing audio: ");
          break;
        case IsoWriteOp::Kind::Held:
          if (!writer.repeatHeldVideo(op->pts100ns, error)) fail("ISO writer stopped writing video: ");
          break;
      }
    }
    if (op && op->kind == IsoWriteOp::Kind::Video) queue.returnBuffer(std::move(op->nv12));
    // Progress is the writer's: a blocked WriteSample stops it, a busy reader does not.
    if (config_.progress) *config_.progress = steadyNow100ns();
    share.encoderBacklog = writer.videoBacklog();
    share.writerDropped = writer.videoDropped();
    {
      std::lock_guard<std::mutex> lock(healthMutex_);
      health_.worstVideoWrite100ns = maxVideoWrite;
      health_.worstAudioWrite100ns = maxAudioWrite;
      health_.videoFrames = writer.videoFrames();
      health_.prerollFrames = writer.prerollFrames();
      health_.heldRepeats = writer.heldRepeats();
      health_.videoDropped = share.writerDropped.load() + share.queueDropped.load();
      health_.encoderBacklogPeak = writer.videoBacklogPeak();
      health_.cadenceRepeats = writer.cadenceRepeats();
      health_.cadenceSkipped = writer.cadenceSkipped();
      if (failed.load()) health_.state = "failed";
    }
    if (finished) break;
  }
  reader.join();
  {
    std::lock_guard<std::mutex> lock(healthMutex_);
    if (health_.state != "failed") health_.state = "finalizing";
  }
  const auto stopPts = stopAt100ns_.load() - epoch;
  const auto finalizeStart = steadyNow100ns();
  std::string finalizeError;
#ifdef EDGE_STALL_LAB
  lab::block("finalize", config_.slot);
#endif
  const bool finalized = writer.finalize(stopPts > 0 ? stopPts : 0, finalizeError);
#ifdef EDGE_STALL_LAB
  core::nativeLogf("[lab] closed slot=%d ok=%d drain=%lld gap=%lld\n", config_.slot, finalized,
                   health().worstDrain100ns, health().worstGap100ns);
#endif
  std::lock_guard<std::mutex> lock(healthMutex_);
  health_.videoFrames = writer.videoFrames();
  health_.prerollFrames = writer.prerollFrames();
  health_.heldRepeats = writer.heldRepeats();
  health_.videoDropped = writer.videoDropped() + share.queueDropped.load();
  health_.encoderBacklogPeak = writer.videoBacklogPeak();
  health_.cadenceRepeats = writer.cadenceRepeats();
  health_.cadenceSkipped = writer.cadenceSkipped();
  health_.writeQueuePeak = queue.videoPeak();
  health_.silenceSamples = writer.audioSamplesWritten() - realAudio;
  health_.finalize100ns = steadyNow100ns() - finalizeStart;
  health_.bytes = writer.bytesOnDisk();
  if (!finalized) {
    health_.state = "failed";
    if (health_.warning.empty()) health_.warning = "ISO file did not finalize: " + finalizeError;
  } else if (!failed.load()) {
    health_.state = "finalized";
  }
}

// The ring reader. Never touches Media Foundation: it reads the engine's
// rings, conforms pictures and queues them with the audio, silence and held
// repeats that keep both tracks moving. Returns once stop is requested and the
// rings are drained, after closing the queue.
void IsoSourceRecorder::readRings(std::int64_t epoch, IsoWriteQueue& queue, WriterShare& share,
                                  std::int64_t& realAudio) {
  const auto& failed = share.failed;
  const auto currentBinding = [&] {
    return config_.sharedBinding ? config_.sharedBinding->load() : binding_.load();
  };
  std::uint64_t bound = 0;
  std::string videoName, audioName, uuid;
  ShmRegion videoRing, audioRing;
  std::uint32_t videoNext = 0;
  std::uint64_t audioNext = 0;
  bool audioSkipBacklog = true;  // a ring that already exists at start holds pre-take audio

  IsoAudioTimeline timeline(config_.writer.audioSampleRate);
  FastConform conform;
  std::vector<float> stereo;
  std::vector<modules::ZoomIsoVideoArrival> arrivals;
  std::vector<modules::ZoomEnginePcmAudioChunk> chunks;
  std::int64_t lastVideo100ns = 0, lastAudio100ns = 0, lastVideoQueued100ns = 0;
  const auto heldInterval = config_.writer.holdInterval100ns();
  std::int64_t silenceAudio = 0, lostVideo = 0, lostAudio = 0;
  std::uint32_t lastW = 0, lastH = 0;
  bool warnedFormat = false, warnedQueue = false;
  std::int64_t maxRead = 0, maxConform = 0;

  // Per-5 s diagnostics (live 2026-11-09: ~6 frames/s lost on 5 of 6 ISOs,
  // cause unknown). Where the reader's time goes, whether loss is ring
  // overwrite (reader too slow) or torn copies (writer lapped a read), and how
  // far the writer is behind (queue).
  struct Window {
    std::int64_t arrivals = 0, overwritten = 0, lostAtStart = 0;
    std::int64_t read100ns = 0, conform100ns = 0, worstDrain100ns = 0, worstGap100ns = 0;
    int queuePeak = 0;
  } stats;
  std::int64_t windowStart = steadyNow100ns(), lastDrainEnd = 0;
  const auto drain = [&]() {
    const auto now = steadyNow100ns();
    if (lastDrainEnd) stats.worstGap100ns = std::max(stats.worstGap100ns, now - lastDrainEnd);
    // ---- video: every arrival since the last poll -------------------------
    if (videoRing.ptr && bound == currentBinding()) {
      const auto& header = *static_cast<const zoom_iso::Header*>(videoRing.ptr);
      // The engine re-creates a target's ring when a slot is re-bound to a
      // rejoined guest (same name, same section, counter back to zero).
      if (zoom_iso::load(header.epoch) == config_.isoRingEpoch && zoom_iso::load(header.written) < videoNext)
        videoNext = 0;
      arrivals.clear();
      modules::ZoomIsoRingReadEvidence evidence;
      const auto readStart = steadyNow100ns();
      lostVideo += static_cast<std::int64_t>(modules::readZoomEngineIsoVideoRing(
          videoRing.ptr, videoRing.size, config_.isoRingEpoch, videoNext, uuid,
          static_cast<std::uint32_t>(bound), false, arrivals, &evidence));
      const auto readTime = steadyNow100ns() - readStart;
      stats.read100ns += readTime;
      maxRead = std::max(maxRead, readTime);
      stats.overwritten += static_cast<std::int64_t>(evidence.overwritten);
      stats.arrivals += static_cast<std::int64_t>(arrivals.size());
      for (auto& arrival : arrivals) {
        if (bound != currentBinding()) break;
        const auto pts = arrival.captured100ns - epoch;
        if (pts < 0) continue;  // captured before the take started
        const auto& frame = arrival.frame;
        if (frame.i420.empty() || frame.i420Width == 0 || frame.i420Height == 0) { ++lostVideo; continue; }
        lastW = frame.i420Width;
        lastH = frame.i420Height;
        lastVideo100ns = now;
        lastVideoQueued100ns = now;
        if (failed.load()) continue;
        const auto conformStart = steadyNow100ns();
        auto nv12 = queue.takeBuffer();
        conform.run(frame.i420.data(), static_cast<int>(frame.i420Width), static_cast<int>(frame.i420Height),
                    config_.writer.width, config_.writer.height, nv12);
        const auto conformTime = steadyNow100ns() - conformStart;
        stats.conform100ns += conformTime;
        maxConform = std::max(maxConform, conformTime);
        if (bound != currentBinding()) break;
        if (!queue.pushVideo(std::move(nv12), pts)) {
          ++share.queueDropped;
          if (!warnedQueue) {
            warnedQueue = true;
            setWarning("ISO writer fell more than a second behind; pictures were dropped");
          }
        }
      }
    }
    // ---- audio: isolated stem, placed on the shared epoch -----------------
    if (audioRing.ptr && bound == currentBinding()) {
      chunks.clear();
      lostAudio += static_cast<std::int64_t>(
          modules::readZoomEnginePcmAudioRing(audioRing.ptr, audioRing.size, audioNext, chunks));
      std::int64_t frames = 0;
      std::uint16_t stamp = 0;
      stereo.clear();
      for (const auto& chunk : chunks) {
        if (chunk.sampleRate != config_.writer.audioSampleRate || chunk.channels < 1 || chunk.channels > 2) {
          if (!warnedFormat) {
            warnedFormat = true;
            setWarning("audio arrived as " + std::to_string(chunk.sampleRate) + " Hz x" +
                       std::to_string(chunk.channels) + "; this ISO only records 48 kHz mono/stereo, so it is dropped");
          }
          continue;
        }
        const auto n = static_cast<std::int64_t>(chunk.pcm.size()) / chunk.channels;
        for (std::int64_t i = 0; i < n; ++i) {
          const float l = chunk.pcm[static_cast<size_t>(i * chunk.channels)];
          const float r = chunk.channels == 2 ? chunk.pcm[static_cast<size_t>(i * 2 + 1)] : l;
          stereo.push_back(l);
          stereo.push_back(r);
        }
        frames += n;
        stamp = chunk.arrivalStamp;
      }
      if (frames > 0 && bound == currentBinding()) {
        lastAudio100ns = now;
        // A late poll must not shift this stem.
        // Old engines leave the stamp zero. Keep their read-time fallback.
        const auto arrival = edge_audio::recentEnd100ns(stamp, steadyNow100ns());
        const auto placement = timeline.place(arrival.value_or(now) - epoch, frames, arrival.has_value());
        if (!failed.load()) {
          if (placement.silenceFrames > 0) queue.pushSilence(placement.silenceFrames);
          // Over the audio cap the same length is queued as silence: the stem
          // keeps its place, and the loss is counted as lost packets.
          if (queue.pushAudio(std::vector<float>(stereo), frames, now - epoch)) realAudio += frames;
          else lostAudio += static_cast<std::int64_t>(chunks.size());
        }
        silenceAudio += placement.silenceFrames;
      }
    }
    // ---- keep both tracks moving (the muxer holds one while the other waits)
    if (!failed.load()) {
      const auto silence = timeline.catchUp(now - epoch);
      if (silence > 0) {
        queue.pushSilence(silence);
        silenceAudio += silence;
      }
      // Avoid sending a whole second of grid samples on the next arrival.
      if (now - std::max(lastVideoQueued100ns, epoch) >= heldInterval) {
        queue.pushHeld(now - epoch);
        lastVideoQueued100ns = now;
      }
    }
    const auto end = steadyNow100ns();
    stats.worstDrain100ns = std::max(stats.worstDrain100ns, end - now);
    stats.queuePeak = std::max(stats.queuePeak, queue.videoQueued());
    const auto gap = stats.worstGap100ns;
    lastDrainEnd = end;
    if (end - windowStart >= 50'000'000) {
      const auto ms = [](std::int64_t t) { return static_cast<double>(t) / 10'000.0; };
      core::nativeLogf("[iso-diag] %s src=%ux%u arrivals=%lld lost=%lld (overwritten=%lld torn=%lld) "
                       "read=%.0fms conform=%.0fms worstDrain=%.1fms worstGap=%.1fms queue<=%d/%d dropped=%lld "
                       "backlog=%lld\n",
                       config_.displayName.c_str(), lastW, lastH, static_cast<long long>(stats.arrivals),
                       static_cast<long long>(lostVideo - stats.lostAtStart), static_cast<long long>(stats.overwritten),
                       static_cast<long long>(lostVideo - stats.lostAtStart - stats.overwritten),
                       ms(stats.read100ns), ms(stats.conform100ns), ms(stats.worstDrain100ns),
                       ms(stats.worstGap100ns), stats.queuePeak, queue.videoDepth(),
                       static_cast<long long>(share.queueDropped.load()),
                       static_cast<long long>(share.encoderBacklog.load()));
      stats = Window{};
      stats.lostAtStart = lostVideo;
      windowStart = end;
    }
    std::lock_guard<std::mutex> lock(healthMutex_);
    health_.worstDrain100ns = std::max(health_.worstDrain100ns, end - now);
    health_.worstGap100ns = std::max(health_.worstGap100ns, gap);
    health_.worstRead100ns = maxRead;
    health_.worstConform100ns = maxConform;
    health_.videoLost = lostVideo;
    health_.videoDropped = share.writerDropped.load() + share.queueDropped.load();
    health_.writeQueuePeak = queue.videoPeak();
    health_.audioSamples = realAudio;
    health_.silenceSamples = silenceAudio;
    health_.audioLostPackets = lostAudio;
    health_.lastWidth = lastW;
    health_.lastHeight = lastH;
    health_.msSinceVideo = msSince(lastVideo100ns, now);
    health_.msSinceAudio = msSince(lastAudio100ns, now);
  };

  while (!stopRequested_.load()) {
    // The engine creates a ring on the first frame/packet after it is armed.
    // The video ring holds only 4 frames, so look for it on every poll until
    // it exists (OpenFileMapping on a missing name is a cheap kernel miss).
    const auto next = currentBinding();
    if (next != bound) {
      shm_region_destroy(videoRing);
      shm_region_destroy(audioRing);
      videoNext = 0;
      audioNext = 0;
      audioSkipBacklog = true;
      arrivals.clear();
      chunks.clear();
      bound = next;
      uuid = mediaUuid(config_.slotUuid, static_cast<std::uint32_t>(bound >> 32));
      videoName = config_.shmPrefix + uuid + "-iso";
      audioName = config_.shmPrefix + uuid + "_audio";
    }
    if (static_cast<std::uint32_t>(bound) && (!videoRing.ptr || !audioRing.ptr)) {
      if (!videoRing.ptr) shm_region_open_read(videoRing, videoName, zoom_iso::bytes);
      if (!audioRing.ptr && shm_region_open_read(audioRing, audioName, audio_ring_region_size())) {
        if (audioSkipBacklog) {
          const auto& header = *static_cast<const ShmAudioRingHeader*>(audioRing.ptr);
          audioNext = header.magic == kAudioRingMagic ? header.write_counter : 0;
        }
      }
      audioSkipBacklog = false;  // a ring that appears later was born during the take
    }
    drain();
    std::this_thread::sleep_for(kPoll);
  }
  drain();
  queue.close();
  shm_region_destroy(videoRing);
  shm_region_destroy(audioRing);
}

}  // namespace corevideo::edge
