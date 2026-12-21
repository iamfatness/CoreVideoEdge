#pragma once

#include <cstdint>
#include <string>
#include <utility>

namespace corevideo::edge {

// Single owner, no I/O. All times are injected steady-clock ticks (100 ns).
// Every completion must match the current take and its generation.
struct TakeKey {
  std::string id;
  std::uint64_t generation = 0;
  bool operator==(const TakeKey&) const = default;
};

enum class TakePhase { Idle, Opening, Recording, Stopping, Closed, Incomplete };
enum class StopCause { Operator, Leave, Quit, ParentGone, EngineLost, RoutingChanged, OpenFailed, AllFailed };
enum class StopAction { None, AwaitExisting, CancelOpen, Drain };
enum class WriterEvent { Ready, Failed, Finalized };

class TakeLifecycle {
 public:
  using Time = std::int64_t;
  using Mask = std::uint32_t;
  static constexpr Mask bit(int slot) {
    return slot >= 1 && slot <= 8 ? Mask{1} << (slot - 1) : 0;
  }
  [[nodiscard]] const TakeKey& key() const { return key_; }
  [[nodiscard]] TakePhase phase() const { return phase_; }
  [[nodiscard]] bool busy() const { return !released_; }
  [[nodiscard]] bool armed(int slot) const { return busy() && (expected_ & bit(slot)); }
  [[nodiscard]] Mask failed() const { return failed_; }
  [[nodiscard]] Mask finalized() const { return finalized_; }
  [[nodiscard]] Time stopAt() const { return stopAt_; }
  [[nodiscard]] Time epoch() const { return epoch_; }
  [[nodiscard]] StopCause reason() const { return reason_; }
  [[nodiscard]] bool needsStop() const {
    return (phase_ == TakePhase::Opening && failed_) ||
           (phase_ == TakePhase::Recording && failed_ == expected_);
  }
  [[nodiscard]] bool ready() const {
    return phase_ == TakePhase::Opening && ready_ == expected_ && !failed_;
  }

  bool open(std::string id, Mask slots, Time now) {
    if (busy() || id.empty() || !slots || (slots & ~Mask{0xff})) return false;
    key_ = {std::move(id), key_.generation + 1};
    expected_ = slots;
    ready_ = failed_ = finalized_ = 0;
    openedAt_ = now;
    epoch_ = stopAt_ = 0;
    started_ = released_ = false;
    reason_ = StopCause::Operator;
    phase_ = TakePhase::Opening;
    return true;
  }

  bool writer(const TakeKey& key, int slot, WriterEvent event) {
    if (key != key_ || !armed(slot)) return false;
    const auto b = bit(slot);
    if ((failed_ | finalized_) & b) return false;
    switch (event) {
      case WriterEvent::Ready:
        if (phase_ != TakePhase::Opening || (ready_ & b)) return false;
        ready_ |= b;
        return true;
      case WriterEvent::Failed:
        if (phase_ != TakePhase::Opening && phase_ != TakePhase::Recording &&
            phase_ != TakePhase::Stopping) return false;
        failed_ |= b;
        return true;
      case WriterEvent::Finalized:
        if (phase_ != TakePhase::Stopping || !started_) return false;
        finalized_ |= b;
        return true;
    }
    return false;
  }

  bool begin(const TakeKey& key, Time epoch) {
    if (key != key_ || !ready() || epoch < openedAt_) return false;
    phase_ = TakePhase::Recording;
    epoch_ = epoch;
    started_ = true;
    return true;
  }

  StopAction stop(StopCause cause, Time now) {
    if (phase_ == TakePhase::Stopping) return StopAction::AwaitExisting;
    if (phase_ != TakePhase::Opening && phase_ != TakePhase::Recording)
      return StopAction::None;
    reason_ = cause;
    stopAt_ = now;
    phase_ = TakePhase::Stopping;
    return started_ ? StopAction::Drain : StopAction::CancelOpen;
  }

  // No success by inference. A deadline may end the operation but cannot
  // unlock a new take until release of the prior resources is confirmed.
  bool finish(const TakeKey& key, bool manifestCommitted, bool released) {
    if (key != key_ || phase_ != TakePhase::Stopping) return false;
    released_ = released;
    phase_ = started_ && released && manifestCommitted && finalized_ == expected_ && !failed_
        ? TakePhase::Closed : TakePhase::Incomplete;
    return true;
  }
  bool released(const TakeKey& key) {
    if (key != key_ || phase_ != TakePhase::Incomplete || released_) return false;
    released_ = true;
    return true;
  }
  [[nodiscard]] const char* stopReason() const {
    switch (reason_) {
      case StopCause::Leave: return "leave";
      case StopCause::Quit: return "quit";
      case StopCause::ParentGone: return "parent-gone";
      case StopCause::EngineLost: return "engine-lost";
      case StopCause::RoutingChanged: return "routing-changed";
      case StopCause::OpenFailed: return "open-failed";
      case StopCause::AllFailed: return "all-writers-failed";
      default: return "operator";
    }
  }

  [[nodiscard]] const char* phaseName() const {
    switch (phase_) {
      case TakePhase::Opening: return "opening";
      case TakePhase::Recording: return "recording";
      case TakePhase::Stopping: return "stopping";
      case TakePhase::Closed: return "closed";
      case TakePhase::Incomplete: return "incomplete";
      default: return "idle";
    }
  }

 private:
  TakeKey key_;
  TakePhase phase_ = TakePhase::Idle;
  StopCause reason_ = StopCause::Operator;
  Mask expected_ = 0, ready_ = 0, failed_ = 0, finalized_ = 0;
  Time openedAt_ = 0, epoch_ = 0, stopAt_ = 0;
  bool started_ = false, released_ = true;
};

}  // namespace corevideo::edge
