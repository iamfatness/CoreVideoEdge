#pragma once

#include "rpc/Json.h"
#include <atomic>
#include <filesystem>
#include <vector>

namespace corevideo::edge {

struct TrackResult {
  int index = 0;
  std::string kind, codec;
  std::int64_t endpointUs = -1;
  std::uint64_t frames = 0;
  bool decoded = false;
  rpc::Json descriptor;
  std::int64_t startUs = 0;
  std::string failure;  // fixed diagnostic code only, never tool output
};

struct MediaResult {
  std::vector<TrackResult> tracks;
  bool verified() const;
  bool matches(const MediaResult& source) const;
  rpc::Json summary() const;
};

// The operator configures a local directory. Never use executable names
// from a recording, a manifest or the working directory.
class MediaTools {
 public:
  explicit MediaTools(const std::atomic<bool>& cancel) : cancel_(cancel) {}
  bool available(const std::filesystem::path& approved);
  MediaResult decode(const std::filesystem::path& input) const;
  bool remux(const std::filesystem::path& input, const std::filesystem::path& temp) const;

 private:
  const std::atomic<bool>& cancel_;
  std::filesystem::path probe_, ffmpeg_;
};

}  // namespace corevideo::edge
