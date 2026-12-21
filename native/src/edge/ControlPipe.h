#pragma once

#include <windows.h>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

namespace corevideo::edge {

// Reserve one result per command before posting it. State snapshots can be
// replaced, but accepted results must remain ordered even if stdout stalls.
class ControlPipe {
 public:
  using Command = std::function<void(std::string)>;
  using Lost = std::function<void()>;

  void start(Command command, Lost lost) {
    lost_ = std::move(lost);
    writer_ = std::thread([this] { writeLoop(); });
    reader_ = std::thread([this, command = std::move(command)] { readLoop(command); });
  }

  void post(std::string line, bool state) {
    std::lock_guard lock(mutex_);
    if (broken_ || closing_) return;
    if (state) {
      // A pending snapshot keeps its place only until a newer state arrives.
      for (auto it = queue_.begin(); it != queue_.end(); ++it) {
        if (it->state) {
          queue_.erase(it);
          break;
        }
      }
    }
    queue_.push_back({std::move(line), state});
    changed_.notify_all();
  }

  void close() {
    {
      std::lock_guard lock(mutex_);
      closing_ = true;
    }
    changed_.notify_all();
    join(reader_, 0);
    join(writer_, 1000);
  }

  ~ControlPipe() { close(); }

 private:
  struct Line { std::string text; bool state; };
  std::deque<Line> queue_;
  std::mutex mutex_;
  std::condition_variable changed_;
  std::atomic<bool> closing_{false};
  std::atomic<bool> broken_{false};
  std::size_t outstanding_ = 0;
  Lost lost_;
  std::thread reader_, writer_;

  static void join(std::thread& thread, DWORD grace) {
    if (!thread.joinable()) return;
    HANDLE handle = thread.native_handle();
    if (WaitForSingleObject(handle, grace) != WAIT_OBJECT_0) {
      do { CancelSynchronousIo(handle); } while (WaitForSingleObject(handle, 20) == WAIT_TIMEOUT);
    }
    thread.join();
  }

  void readLoop(const Command& command) {
    std::string line;
    char buffer[4096];
    DWORD count = 0;
    while (!closing_ && !broken_ &&
           ReadFile(GetStdHandle(STD_INPUT_HANDLE), buffer, sizeof(buffer), &count, nullptr) && count) {
      for (DWORD i = 0; i < count; ++i) {
        if (buffer[i] != '\n') {
          if (line.size() == 65536) { lost_(); return; }
          line.push_back(buffer[i]);
          continue;
        }
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        {
          std::unique_lock lock(mutex_);
          changed_.wait(lock, [this] { return outstanding_ < 256 || closing_ || broken_; });
          if (closing_ || broken_) return;
          ++outstanding_;
        }
        command(std::move(line));
        line.clear();
      }
    }
    if (!closing_ && !broken_) lost_();
  }

  void writeLoop() {
    for (;;) {
      Line next;
      {
        std::unique_lock lock(mutex_);
        changed_.wait(lock, [this] { return !queue_.empty() || closing_; });
        if (queue_.empty()) return;
        next = std::move(queue_.front());
        queue_.pop_front();
      }
      next.text.push_back('\n');
      for (size_t offset = 0; offset < next.text.size();) {
        DWORD written = 0;
        if (!WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), next.text.data() + offset,
                       static_cast<DWORD>(next.text.size() - offset), &written, nullptr) || !written) {
          {
            std::lock_guard lock(mutex_);
            broken_ = true;
          }
          changed_.notify_all();
          if (!closing_) lost_();
          return;
        }
        offset += written;
      }
      if (!next.state) {
        std::lock_guard lock(mutex_);
        --outstanding_;
        changed_.notify_all();
      }
    }
  }
};

}  // namespace corevideo::edge
