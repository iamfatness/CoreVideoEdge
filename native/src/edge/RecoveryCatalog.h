#pragma once

#include "rpc/Json.h"
#include <atomic>
#include <filesystem>
#include <string>

namespace corevideo::edge {

struct JournalPrefix {
  std::string takeId, lastType, warning;
  std::int64_t events = 0, elapsedMs = 0;
  rpc::Json::Array slots;
};

// Read only whole, consecutive, supported events. Never repair an original.
JournalPrefix replayJournal(std::istream& input, const std::atomic<bool>& cancel,
                            rpc::Json::Array* timeline = nullptr);

// Only local drive paths, without redirecting components. The parent must
// also be checked when a child is selected for subsequent verification.
bool localTakePath(const std::filesystem::path& path);
bool safeMediaName(const std::string& name);

rpc::Json scanRecovery(const std::filesystem::path& index, const std::filesystem::path& root,
                       const std::atomic<bool>& cancel);

}  // namespace corevideo::edge
