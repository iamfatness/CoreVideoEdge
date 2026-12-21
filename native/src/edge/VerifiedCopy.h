#pragma once

#include <atomic>
#include <filesystem>
#include <string>

namespace corevideo::edge {

// The caller pins both directories and the original for the entire job.
// A retry accepts only a reread match. No existing file is ever replaced.
struct CopyResult {
  std::string status, sha256;
};
CopyResult verifiedCopy(const std::filesystem::path& source, const std::filesystem::path& target,
                        const std::atomic<bool>& cancel);
bool publishReport(const std::filesystem::path& target, const std::string& bytes,
                   const std::atomic<bool>& cancel);
std::string compareDisks(const std::filesystem::path& source, const std::filesystem::path& destination);
}  // namespace corevideo::edge
