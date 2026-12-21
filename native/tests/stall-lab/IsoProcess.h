#pragma once
#include "edge/IsoSourceRecorder.h"
#include <memory>

namespace corevideo::edge {

// Prototype restricted to the stall lab. One private IPC mapping and job per ISO.
class IsoProcess {
 public:
  IsoProcess();
  ~IsoProcess();
  bool start(const IsoSourceConfig& config, std::string& error);
  void begin(std::int64_t epoch);
  void stop(std::int64_t stopAt);
  void setParticipant(std::uint32_t id);
  IsoSourceHealth health();
 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

int runIsoProcess(HANDLE page);
}  // namespace corevideo::edge
