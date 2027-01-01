#pragma once

// The hand-off between an ISO's ring reader and its Media Foundation writer
// (Pro #1702). Media Foundation's WriteSample blocked ~500 ms under load with
// eight ISOs. While the reader and the writer were one thread, a block longer
// than the engine's 4-frame ring (~130 ms at 30 fps) overwrote frames before
// they were read. The reader now keeps draining the ring into this queue and
// the writer works through it in order, so a write stall of up to a second
// loses nothing.
//
// Bounded: at most `videoDepth` pictures (one second plus one at the
// capture rate) and `audioCapSamples` of PCM. A picture that does not fit is
// refused and counted by the caller as dropped. Audio that does not fit is
// queued as the same number of silent samples, so the stem keeps its length
// and its place on the epoch. Held-frame repeats and silence carry no buffer.
//
// Pure: no Windows or Media Foundation, so the tests drive it directly.

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace corevideo::edge {

struct IsoWriteOp {
  enum class Kind { Video, Audio, Silence, Held };
  Kind kind = Kind::Silence;
  std::int64_t pts100ns = 0;      // Video / Held: on the take epoch. Audio: arrival, for the stall lab only.
  std::int64_t frames = 0;        // Audio / Silence: stereo sample frames
  std::vector<std::uint8_t> nv12; // Video
  std::vector<float> stereo;      // Audio
};

// Pictures a queue must hold to ride through a one-second write stall.
inline int isoWriteQueueDepth(int captureFps) {
  const int rate = captureFps > 0 ? captureFps : 30;
  return (rate * 1000 + 999) / 1000 + 1;
}

class IsoWriteQueue {
 public:
  IsoWriteQueue(int videoDepth, std::int64_t audioCapSamples)
      : videoDepth_(videoDepth > 0 ? videoDepth : 1), audioCap_(audioCapSamples > 0 ? audioCapSamples : 1) {}

  // A buffer for the next picture: reused when the writer has returned one.
  std::vector<std::uint8_t> takeBuffer() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (spare_.empty()) return {};
    auto buffer = std::move(spare_.back());
    spare_.pop_back();
    return buffer;
  }
  // Keeps only a few spares, so memory is spent only while a stall lasts.
  void returnBuffer(std::vector<std::uint8_t>&& buffer) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (spare_.size() < kSpares) spare_.push_back(std::move(buffer));
  }

  // False: the queue already holds `videoDepth` pictures; nothing is queued.
  bool pushVideo(std::vector<std::uint8_t>&& nv12, std::int64_t pts100ns) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (closed_ || videoQueued_ >= videoDepth_) return false;
      IsoWriteOp op;
      op.kind = IsoWriteOp::Kind::Video;
      op.pts100ns = pts100ns;
      op.nv12 = std::move(nv12);
      ops_.push_back(std::move(op));
      ++videoQueued_;
      videoPeak_ = videoQueued_ > videoPeak_ ? videoQueued_ : videoPeak_;
    }
    cv_.notify_one();
    return true;
  }

  // False: over the audio cap; the same length was queued as silence instead.
  bool pushAudio(std::vector<float>&& stereo, std::int64_t frames, std::int64_t arrival100ns) {
    bool kept = true;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (closed_) return false;
      IsoWriteOp op;
      op.frames = frames;
      op.pts100ns = arrival100ns;
      if (audioQueued_ + frames > audioCap_) {
        op.kind = IsoWriteOp::Kind::Silence;
        kept = false;
      } else {
        op.kind = IsoWriteOp::Kind::Audio;
        op.stereo = std::move(stereo);
        audioQueued_ += frames;
      }
      ops_.push_back(std::move(op));
    }
    cv_.notify_one();
    return kept;
  }

  void pushSilence(std::int64_t frames) { pushPlain(IsoWriteOp::Kind::Silence, 0, frames); }
  void pushHeld(std::int64_t pts100ns) { pushPlain(IsoWriteOp::Kind::Held, pts100ns, 0); }

  // No more input. The writer still receives everything already queued.
  void close() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      closed_ = true;
    }
    cv_.notify_all();
  }

  // The next operation, waiting up to `wait`. Empty when none arrived in
  // time; `finished` becomes true once the queue is closed and empty.
  std::optional<IsoWriteOp> pop(std::chrono::milliseconds wait, bool& finished) {
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait_for(lock, wait, [this] { return !ops_.empty() || closed_; });
    if (ops_.empty()) {
      finished = closed_;
      return std::nullopt;
    }
    auto op = std::move(ops_.front());
    ops_.pop_front();
    finished = closed_ && ops_.empty();
    if (op.kind == IsoWriteOp::Kind::Video) --videoQueued_;
    if (op.kind == IsoWriteOp::Kind::Audio) audioQueued_ -= op.frames;
    return op;
  }

  [[nodiscard]] int videoDepth() const { return videoDepth_; }
  [[nodiscard]] int videoQueued() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return videoQueued_;
  }
  [[nodiscard]] int videoPeak() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return videoPeak_;
  }

 private:
  static constexpr size_t kSpares = 4;

  void pushPlain(IsoWriteOp::Kind kind, std::int64_t pts100ns, std::int64_t frames) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (closed_) return;
      IsoWriteOp op;
      op.kind = kind;
      op.pts100ns = pts100ns;
      op.frames = frames;
      ops_.push_back(std::move(op));
    }
    cv_.notify_one();
  }

  const int videoDepth_;
  const std::int64_t audioCap_;
  mutable std::mutex mutex_;
  std::condition_variable cv_;
  std::deque<IsoWriteOp> ops_;
  std::vector<std::vector<std::uint8_t>> spare_;
  int videoQueued_ = 0;
  int videoPeak_ = 0;
  std::int64_t audioQueued_ = 0;
  bool closed_ = false;
};

}  // namespace corevideo::edge
