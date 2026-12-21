#pragma once
#include "edge/IsoSourceRecorder.h"
#include <memory>

namespace corevideo::edge {

// One private IPC mapping and job per ISO. The owner is single-threaded.
class IsoProcess {
 public:
  IsoProcess();
  ~IsoProcess();
  bool start(const IsoSourceConfig& config, std::string& error, const std::atomic<bool>& cancelled);
  void cancelPrepared();
  [[nodiscard]] bool released() const;
  void begin(std::int64_t epoch);
  void stop(std::int64_t stopAt);
  void setParticipant(std::uint32_t id, std::uint32_t generation);
  IsoSourceHealth health();
 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

int runIsoProcess(HANDLE page);
}  // namespace corevideo::edge
