#pragma once

#include "rpc/Json.h"
#include <cstdint>
#include <string>

namespace corevideo::edge {
struct IsoWriterSettings;
struct RecordingPlan {
  std::uint64_t minutes = 0;
  std::uint64_t reserveBytes = 0;
  bool valid = true;
};

RecordingPlan readPlan(const rpc::Json& input, RecordingPlan defaults = {});

struct DiskEstimate {
  std::uint64_t freeBytes = 0, bytesPerSecond = 0, requiredBytes = 0, reserveBytes = 0;
  std::uint64_t remainingSeconds = 0, observedBytesPerSecond = 0;
  std::string refusal;
  std::string warning;
  rpc::Json::Object fields() const;
};

DiskEstimate estimateDisk(std::uint64_t freeBytes, size_t sources, const IsoWriterSettings& writer,
                          RecordingPlan plan = {}, std::uint64_t observedBytesPerSecond = 0);
}  // namespace corevideo::edge
