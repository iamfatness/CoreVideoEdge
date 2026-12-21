#pragma once
#include "edge/RecordingCapacity.h"

#include <atomic>
#include <filesystem>

namespace corevideo::edge {
struct StorageProbe {
  DiskEstimate disk;
  std::uint64_t written = 0, elapsedMs = 0, worstWriteUs = 0, missed = 0;
  bool sustained = false;
};

StorageProbe checkStorage(const std::filesystem::path& folder, size_t sources,
                          const IsoWriterSettings& writer, RecordingPlan plan,
                          bool sustained, const std::atomic<bool>& cancel);
}  // namespace corevideo::edge
