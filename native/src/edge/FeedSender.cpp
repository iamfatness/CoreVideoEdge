#include "edge/FeedSender.h"
#include "edge/FeedProcess.h"
#ifdef EDGE_STALL_LAB
#include "Stall.h"
#endif

#include "core/BoundedAsyncLog.h"
#include "edge/FeedSink.h"
#include "edge/IsoAudioTimeline.h"
#include "edge/NdiRuntime.h"
#include "edge/SrtFeedSink.h"
#include "modules/ZoomEngineClient.h"

#include "engine-ipc.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>

namespace corevideo::edge {

namespace {

std::int64_t steady100ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
             .count() / 100;
}

std::string xmlEscape(const std::string& s) {
  std::string out;
  for (const char c : s) {
    switch (c) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '"': out += "&quot;"; break;
      default: out += c;
    }
  }
  return out;
}

// Zoom raw video is requested BT.709 FULL range; NDI's YUV is studio range.
struct RangeLut {
  std::array<std::uint8_t, 256> y{}, c{};
  RangeLut() {
    for (int i = 0; i < 256; ++i) {
      y[static_cast<size_t>(i)] = static_cast<std::uint8_t>(16 + (i * 219 + 127) / 255);
      c[static_cast<size_t>(i)] = static_cast<std::uint8_t>(128 + ((i - 128) * 224 + (i >= 128 ? 127 : -127)) / 255);
    }
  }
};
const RangeLut& lut() {
  static const RangeLut table;
  return table;
}

}  // namespace

// ---------------------------------------------------------------------------
// Sinks
// ---------------------------------------------------------------------------

class NdiSink final : public FeedSink {
 public:
  explicit NdiSink(std::string name) : name_(std::move(name)) {}
  ~NdiSink() override {
    if (api_ && instance_) {
      if (api_->sendVideoAsync && frames_) api_->sendVideoAsync(instance_, nullptr);
      api_->sendDestroy(instance_);
    }
  }
  bool open(std::string& error) override {
    api_ = ndi::load(error);
    if (!api_) return false;
    ndi::SendCreate create{name_.c_str(), nullptr, false, false};  // frames go out as they arrive
    instance_ = api_->sendCreate(&create);
    if (!instance_) {
      error = "NDI could not create the sender \"" + name_ + "\".";
      return false;
    }
    return true;
  }
  void setGuest(const std::string& name, std::uint32_t id) override {
    metadata_ = "<corevideo_edge guest=\"" + xmlEscape(name) + "\" zoom_id=\"" + std::to_string(id) + "\"/>";
  }
  void video(const std::uint8_t* i420, int w, int h) override {
    const size_t yLen = static_cast<size_t>(w) * h;
    // The runtime owns the previous picture until the NEXT async send
    // returns. Two fixed slots bound retained pictures, with no backlog.
    auto& picture = pictures_[api_->sendVideoAsync ? frames_ % 2 : 0];
    auto& buffer = picture.pixels;
    buffer.resize(yLen + yLen / 2);
    const auto& t = lut();
    for (size_t i = 0; i < yLen; ++i) buffer[i] = t.y[i420[i]];
    for (size_t i = yLen; i < yLen + yLen / 2; ++i) buffer[i] = t.c[i420[i]];
    auto& frame = picture.descriptor;
    frame = {};
    frame.width = w;
    frame.height = h;
    frame.fourcc = ndi::kFourccI420;
    frame.fpsNumerator = 30000;   // informational: clock_video is off, frames carry their own timing
    frame.fpsDenominator = 1000;
    frame.aspect = static_cast<float>(w) / static_cast<float>(h);
    frame.frameFormat = 1;
    frame.timecode = ndi::kTimecodeSynthesize;
    frame.data = buffer.data();
    frame.stride = w;
    frame.metadata = (++frames_ % 30 == 1) && !metadata_.empty() ? metadata_.c_str() : nullptr;
    if (api_->sendVideoAsync) api_->sendVideoAsync(instance_, &frame);
    else api_->sendVideo(instance_, &frame);
  }
  void audio(const float* stereo, int frames) override {
    planar_.resize(static_cast<size_t>(frames) * 2);
    for (int i = 0; i < frames; ++i) {
      planar_[static_cast<size_t>(i)] = stereo[i * 2];
      planar_[static_cast<size_t>(frames + i)] = stereo[i * 2 + 1];
    }
    ndi::Audio a{};
    a.sampleRate = 48000;
    a.channels = 2;
    a.samples = frames;
    a.timecode = ndi::kTimecodeSynthesize;
    a.data = planar_.data();
    a.channelStrideBytes = frames * 4;
    api_->sendAudio(instance_, &a);
  }
  int receivers() override { return api_ && api_->sendConnections ? api_->sendConnections(instance_, 0) : -1; }

 private:
  std::string name_;
  const ndi::Api* api_ = nullptr;
  void* instance_ = nullptr;
  struct Picture {
    ndi::Video descriptor{};
    std::vector<std::uint8_t> pixels;
  };
  std::array<Picture, 2> pictures_;
  std::vector<float> planar_;
  std::string metadata_;
  std::uint64_t frames_ = 0;
};

// ---------------------------------------------------------------------------
// Worker: one routed slot
// ---------------------------------------------------------------------------

struct FeedSender::Worker {
  FeedSlotSpec spec;
  std::string prefix;
  std::unique_ptr<FeedSink> sink;
  relay::Channel* channel = nullptr;  // set only in the isolated child
  std::atomic<bool> released{true};
  std::thread thread;
  std::atomic<bool> running{true};
  std::atomic<bool> finished{false};
  mutable std::mutex healthMutex;
  FeedHealth health;

  ~Worker() {
    running = false;
    if (thread.joinable()) thread.join();
  }

  void setState(const std::string& state, const std::string& error = {}) {
    std::lock_guard<std::mutex> lock(healthMutex);
    health.state = state;
    health.error = error;
    if (state == "failed") { health.connected = false; health.receivers = -1; }
    if (channel) relay::publish(*channel, health);
  }

  void supervise(FeedMode mode, const SrtSettings& srt, const std::filesystem::path& ffmpeg) {
    relay::Process child;
    if (!child.prepare()) return setState("failed", "Cannot create a relay channel.");
    auto& c = *child.channel;
    c.slot = spec.slot;
    c.fps = spec.fps;
    c.participantId = spec.participantId;
    c.srt = mode == FeedMode::Srt;
    if (!relay::put(c.prefix, prefix) || !relay::put(c.source, spec.sourceUuid) ||
        !relay::put(c.guest, spec.guestName) || !relay::put(c.target, health.target))
      return setState("failed", "Relay route exceeds the supported size.");
    if (c.srt) {
      c.software = srt.software;
      c.port = srt.basePort;
      c.latency = srt.latencyMs;
      if (!relay::put(c.host, srt.host) || !relay::put(c.passphrase, srt.passphrase))
        return setState("failed", "Invalid SRT configuration.");
    }
    if (!running) return;
    if (!child.start(ffmpeg)) return setState("failed", "Cannot start the isolated relay.");
    std::uint64_t stopping = 0;
    for (;;) {
      const auto wait = WaitForSingleObject(child.process, 25);
      const auto now = GetTickCount64();
      if (!running && !stopping) {
        c.stop = true;
        stopping = now;
      }
      const auto progress = c.progress.load();
      const auto age = now > progress ? now - progress : 0;
      {
        std::lock_guard<std::mutex> lock(healthMutex);
        relay::read(c, health);
      }
#ifdef EDGE_STALL_LAB
      if (c.injected.exchange(0)) core::nativeLogf("[lab] begin relay isolated\n");
#endif
      if (wait == WAIT_OBJECT_0) {
        released = child.endJob();
        if (!released) return setState("failed", "Relay exit unconfirmed. Slot locked until node restart.");
        if (running && health.state != "failed") setState("failed", "Relay exited. Check the receiver and restart feeds.");
        return;
      }
      if (wait != WAIT_TIMEOUT || age >= 10000 || (stopping && now - stopping >= 1000)) {
        c.stop = true;
        // Never allow two generations of the same slot to send. Quarantine
        // a slot on unconfirmed exit until the node shuts down.
        released = child.endJob();
        return setState("failed", released ? "Relay timed out. Check the receiver and restart feeds."
                                            : "Relay exit unconfirmed. Slot locked until node restart.");
      }
      if (age >= 5000) setState("failed", "Relay stalled. Check network and receiver.");
    }
  }

  bool sending() const { return channel && !channel->stop.load(); }

  void run() {
    std::string error;
    if (!sink->open(error)) {
      setState("failed", error);
      core::nativeLogf("[feeds] slot %d: %s\n", spec.slot, error.c_str());
      return;
    }
    if (!sending()) return;
    sink->setGuest(spec.guestName, spec.participantId);
    setState("waiting");
    ShmRegion video{}, audio{};
    std::uint32_t lastSeq = 0;
    std::uint64_t audioNext = 0;
    std::vector<std::uint8_t> frame;
    std::vector<modules::ZoomEnginePcmAudioChunk> chunks;
    std::vector<float> stereo;
    IsoAudioTimeline timeline(48000);
    const auto start = steady100ns();
    std::uint64_t sent = 0, skipped = 0;
    std::int64_t audioFrames = 0;
    while (sending()) {
      if (!video.ptr) {
        const auto name = prefix + spec.sourceUuid;
        if (!shm_region_open_read(video, name, i420_region_capacity(kMaxVideoShmYLen)))
          shm_region_open_read(video, name, sizeof(ShmFrameHeader) + 1920u * 1080u * 3u / 2u);
      }
      if (!audio.ptr && shm_region_open_read(audio, prefix + spec.sourceUuid + "_audio", audio_ring_region_size())) {
        const auto& h = *static_cast<const ShmAudioRingHeader*>(audio.ptr);
        audioNext = h.magic == kAudioRingMagic ? h.write_counter : 0;
      }
      bool did = false;
      if (video.ptr) {
        const auto* h = static_cast<const volatile ShmFrameHeader*>(video.ptr);
        const std::uint32_t before = h->sequence;
        const std::uint32_t w = h->width, ht = h->height;
        const std::uint64_t yLen = static_cast<std::uint64_t>(w) * ht;
        if (before != lastSeq && (before & 1u) == 0 && w >= 2 && ht >= 2 && yLen <= kMaxVideoShmYLen &&
            sizeof(ShmFrameHeader) + yLen * 3 / 2 <= video.size) {
          frame.resize(static_cast<size_t>(yLen * 3 / 2));
          std::memcpy(frame.data(), static_cast<const std::uint8_t*>(video.ptr) + sizeof(ShmFrameHeader), frame.size());
          std::atomic_thread_fence(std::memory_order_acquire);
          if (h->sequence == before && sending()) {
            if (lastSeq) skipped += (before - lastSeq) / 2 - 1;  // frames Zoom delivered that we never saw
            lastSeq = before;
#ifdef EDGE_STALL_LAB
            lab::block("relay", spec.slot);
#endif
            if (!sending()) break;
            sink->video(frame.data(), static_cast<int>(w), static_cast<int>(ht));
            ++sent;
            did = true;
          }
        }
      }
      if (!sending()) break;
      if (audio.ptr) {
        chunks.clear();
        (void)modules::readZoomEnginePcmAudioRing(audio.ptr, audio.size, audioNext, chunks);
        stereo.clear();
        std::int64_t frames = 0;
        for (const auto& c : chunks) {
          if (c.sampleRate != 48000 || c.channels < 1 || c.channels > 2) continue;
          const auto n = static_cast<std::int64_t>(c.pcm.size()) / c.channels;
          for (std::int64_t i = 0; i < n; ++i) {
            const float l = c.pcm[static_cast<size_t>(i * c.channels)];
            stereo.push_back(l);
            stereo.push_back(c.channels == 2 ? c.pcm[static_cast<size_t>(i * 2 + 1)] : l);
          }
          frames += n;
        }
        const auto now = steady100ns() - start;
        if (frames > 0) {
          const auto placement = timeline.place(now, frames);
          sendSilence(placement.silenceFrames);
          if (!sending()) break;
          sink->audio(stereo.data(), static_cast<int>(frames));
          audioFrames += placement.silenceFrames + frames;
          did = true;
        }
      }
      {
        // Silence flows even before the engine has an audio ring for this
        // guest: Zoom sends nothing for someone who never speaks, and the
        // engine creates the ring on the first packet (live 2026-11-09: the
        // NDI feeds of silent guests had no audio track at all).
        const auto fill = timeline.catchUp(steady100ns() - start);
        if (fill > 0) { sendSilence(fill); audioFrames += fill; }
      }
      // Receiver queries can enter a vendor runtime. Keep them outside
      // the control thread's snapshot lock.
      const auto receivers = sink->receivers();
      const auto problem = sink->problem();
      const bool connected = sink->connected();
      const auto encoder = sink->encoder();
      const auto discarded = sink->audioDiscarded();
      const auto droppedSlots = sink->videoSlotsDropped();
      {
        std::lock_guard<std::mutex> lock(healthMutex);
        health.framesSent = sent;
        health.framesSkipped = skipped;
        health.audioSeconds = static_cast<std::uint64_t>(audioFrames / 48000);
        health.receivers = receivers;
        if (!problem.empty()) { health.state = "failed"; health.error = problem; }
        else if (sent > 0) { health.state = "sending"; health.error.clear(); }
        health.connected = connected;
        health.encoder = encoder;
        health.audioDiscarded = discarded;
        health.videoSlotsDropped = droppedSlots;
        relay::publish(*channel, health);
      }
      if (!did) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    shm_region_destroy(video);
    shm_region_destroy(audio);
  }

  void sendSilence(std::int64_t frames) {
    static const std::vector<float> zeros(4800 * 2, 0.0f);
    while (frames > 0 && sending()) {
      const auto n = static_cast<int>(std::min<std::int64_t>(frames, 4800));
      sink->audio(zeros.data(), n);
      frames -= n;
    }
  }
};

// ---------------------------------------------------------------------------

int FeedSender::runChild(std::uintptr_t page) {
  relay::Process child;
  child.mapping = reinterpret_cast<HANDLE>(page);
  child.channel = static_cast<relay::Channel*>(
      MapViewOfFile(child.mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(relay::Channel)));
  if (!child.channel) return 2;
  auto& c = *child.channel;
  if (c.size != sizeof(c) || c.version != relay::kVersion || c.slot < 1 || c.slot > 8) return 2;
  Worker worker;
  worker.channel = &c;
  worker.spec = {c.slot, relay::text(c.source), c.participantId, relay::text(c.guest), c.fps};
  worker.prefix = relay::text(c.prefix);
  if (c.srt) {
    SrtSettings settings;
    settings.host = relay::text(c.host);
    settings.basePort = c.port;
    settings.latencyMs = c.latency;
    settings.software = c.software;
    settings.passphrase = relay::text(c.passphrase);
    SecureZeroMemory(c.passphrase, sizeof(c.passphrase));
    if (!validateSrt(settings).empty()) return 2;
    worker.sink = makeSrtFeedSink(settings, c.slot, c.fps);
  } else {
    worker.sink = std::make_unique<NdiSink>(relay::text(c.target));
  }
#ifdef EDGE_STALL_LAB
  lab::injected = &c.injected;
  if (lab::selected("relay")) {
    struct LabSink final : FeedSink {
      bool open(std::string&) override { return true; }
      void video(const std::uint8_t*, int, int) override {}
      void audio(const float*, int) override {}
    };
    worker.sink = std::make_unique<LabSink>();
  }
#endif
  worker.run();
  worker.sink.reset();
  return 0;
}

FeedSender::FeedSender() = default;
FeedSender::~FeedSender() { stopAll(); }

std::string FeedSender::configure(FeedMode mode, const SrtSettings& srt, const std::string& nodeName) {
  if (mode == FeedMode::Srt) {
    const auto problem = validateSrt(srt);
    if (!problem.empty()) return problem;
  }
  auto ffmpeg = mode == FeedMode::Srt ? findFfmpeg() : std::filesystem::path{};
  if (mode == FeedMode::Srt && ffmpeg.empty()) return "SRT needs a local FFmpeg executable.";
#ifdef EDGE_STALL_LAB
  if (!lab::selected("relay"))
#endif
  if (mode == FeedMode::Ndi && !ndi::installed()) return "Install NDI Tools or set NDI_RUNTIME_DIR.";
  {
    std::lock_guard<std::mutex> lock(mutex_);
    const bool changed = mode != mode_ || srt.host != srt_.host || srt.basePort != srt_.basePort ||
                         srt.latencyMs != srt_.latencyMs || srt.passphrase != srt_.passphrase ||
                         srt.software != srt_.software || nodeName != nodeName_;
    ffmpeg_ = std::move(ffmpeg);
    mode_ = mode;
    srt_ = srt;
    nodeName_ = nodeName;
    modeError_.clear();
    if (changed) for (auto& [slot, worker] : workers_) worker->running = false;
  }
  reconcile();
  return {};
}

void FeedSender::keepGpuForIsos(bool on) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (on == keepGpu_) return;
    keepGpu_ = on;
    // Only an automatic SRT feed changes encoder; restart it on the new one.
    if (mode_ == FeedMode::Srt && !srt_.software)
      for (auto& [slot, worker] : workers_) worker->running = false;
  }
  reconcile();
}

bool FeedSender::keepingGpuForIsos() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return keepGpu_;
}

void FeedSender::setSlots(const std::string& shmPrefix, std::vector<FeedSlotSpec> slots) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    shmPrefix_ = shmPrefix;
    wanted_ = std::move(slots);
  }
  reconcile();
}

void FeedSender::stopAll() {
  std::lock_guard<std::mutex> lock(mutex_);
  for (auto& [slot, worker] : workers_) worker->running = false;
  workers_.clear();
}

void FeedSender::reconcile() {
  std::lock_guard<std::mutex> lock(mutex_);
  for (auto it = workers_.begin(); it != workers_.end();) {
    const auto match = std::find_if(wanted_.begin(), wanted_.end(), [&](const FeedSlotSpec& w) {
      return w.slot == it->first && w.sourceUuid == it->second->spec.sourceUuid &&
             w.participantId == it->second->spec.participantId && w.fps == it->second->spec.fps;
    });
    // Retire off the controller thread. Never start a replacement for
    // a slot until the previous sender and its network sink have exited.
    auto& worker = *it->second;
    if (mode_ == FeedMode::Off || match == wanted_.end() || shmPrefix_ != worker.prefix)
      worker.running = false;
    if (!worker.running && worker.finished && worker.released) it = workers_.erase(it);
    else ++it;
  }
  if (mode_ == FeedMode::Off || shmPrefix_.empty()) return;
  for (const auto& w : wanted_) {
    if (workers_.count(w.slot)) continue;
    auto worker = std::make_unique<Worker>();
    worker->spec = w;
    worker->prefix = shmPrefix_;
    worker->health.slot = w.slot;
    worker->health.target = mode_ == FeedMode::Ndi ? ndiFeedName(nodeName_, w.slot) : srtUrl(srt_, w.slot, true);
    worker->health.state = "starting";
    auto* raw = worker.get();
    auto settings = mode_ == FeedMode::Srt ? srt_ : SrtSettings{};
    if (mode_ == FeedMode::Srt && keepGpu_) settings.software = true;
    worker->thread = std::thread([raw, mode = mode_, settings = std::move(settings), ffmpeg = ffmpeg_] {
      try { raw->supervise(mode, settings, ffmpeg); }
      catch (...) {
        raw->released = false;
        raw->setState("failed", "Relay supervision failed. Slot locked until node restart.");
      }
      raw->finished = true;
    });
    workers_[w.slot] = std::move(worker);
  }
}

FeedMode FeedSender::mode() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return mode_;
}
SrtSettings FeedSender::srt() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return srt_;
}
std::string FeedSender::modeError() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return modeError_;
}

std::vector<FeedHealth> FeedSender::health() const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<FeedHealth> out;
  for (const auto& [slot, w] : workers_) {
    std::lock_guard<std::mutex> h(w->healthMutex);
    out.push_back(w->health);
    if (!w->running && w->released) {
      auto& item = out.back();
      item.state = "stopping";
      item.receivers = -1;
      item.connected = false;
      item.error.clear();
    }
  }
  return out;
}

}  // namespace corevideo::edge
