#pragma once

#include "rpc/Json.h"
#include <atomic>
#include <mutex>

namespace corevideo::edge {

// A single disposable task with no controller references. The caller
// holds one job at a time and cancels on new capture or shutdown.
class RecoveryJob {
 public:
  RecoveryJob(std::string jobId, rpc::Json selected, std::string destination, bool backup = false)
      : id(std::move(jobId)), take_(std::move(selected)), destination_(std::move(destination)), backup_(backup) {}
  static bool submit(const std::shared_ptr<RecoveryJob>& task);
  rpc::Json state() const;
  const std::string id;
  std::atomic<bool> cancel{false}, done{false};

 private:
  rpc::Json take_;
  std::string destination_;
  bool backup_;
  std::string disks_;
  mutable std::mutex mutex_;
  rpc::Json snapshot_;
  rpc::Json::Array completed_;
  std::string activeFile_;
  void run();
  void publish(const std::string& status, const std::string& message = {});
};

}  // namespace corevideo::edge
