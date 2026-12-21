#pragma once

#include "rpc/Json.h"
#include "edge/Utf8Path.h"
#include <windows.h>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace corevideo::edge {

// Register and finish on the storage worker. During a take the controller
// submits bounded event snapshots. The writer never holds the queue lock on I/O.
class TakeJournal {
 public:
  TakeJournal() = default;
  ~TakeJournal();
  TakeJournal(const TakeJournal&) = delete;
  TakeJournal& operator=(const TakeJournal&) = delete;

  static std::filesystem::path defaultIndex();
  bool open(const std::filesystem::path& index, const std::filesystem::path& dir,
            const std::string& id, rpc::Json::Object intended);
  bool post(const char* type, std::int64_t elapsedMs, rpc::Json::Object payload, int slot = 0);
  // Storage worker only. Stop accepting events and join the queue before
  // deciding the manifest outcome. Keep the lease until finish returns.
  void drain();
  bool finish(bool complete, std::int64_t elapsedMs, rpc::Json::Object payload,
              const std::function<void()>& invalidateManifest = {});
  [[nodiscard]] std::int64_t worstFlushMs() const { return (worstFlush100ns_.load() + 9999) / 10000; }
  [[nodiscard]] std::int64_t worstCommitMs() const { return (worstCommit100ns_.load() + 9999) / 10000; }
  [[nodiscard]] std::int64_t worstQueueMs() const { return (worstQueue100ns_.load() + 9999) / 10000; }
  [[nodiscard]] bool writeFailed() const { return failed_.load(); }
  [[nodiscard]] bool failed() const { return failed_.load() || late_.load(); }
  [[nodiscard]] bool delayed() const;

 private:
  struct Event {
    std::string type;
    std::int64_t elapsedMs;
    rpc::Json::Object payload;
    int slot;
    std::int64_t postedAt = 0;
  };
  bool append(Event event);
  void writeEvent(Event event);
  void run();
  void close();
  std::string id_;
  std::filesystem::path entry_;
  HANDLE lock_ = INVALID_HANDLE_VALUE, file_ = INVALID_HANDLE_VALUE;
  std::uint64_t seq_ = 0;
  std::atomic<bool> failed_{false}, late_{false};
  std::atomic<std::int64_t> writingSince_{0}, queuedSince_{0}, worstFlush100ns_{0};
  std::atomic<std::int64_t> worstCommit100ns_{0}, worstQueue100ns_{0};
  std::uint64_t slowestSeq_ = 0, slowestCommitSeq_ = 0;
  std::thread worker_;
  std::mutex mutex_;
  std::condition_variable cv_;
  std::deque<Event> pending_;
  bool closing_ = false;
};

bool saveManifest(const std::filesystem::path& path, const std::string& text);

}  // namespace corevideo::edge
