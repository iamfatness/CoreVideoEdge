#pragma once

#include <chrono>
#include <cstdint>
#include <optional>

namespace edge_audio {
// The existing 16-bit reserved field is zero in legacy producers. Use
// 1..65535 for the low milliseconds of the same steady clock as ISO video.
// Resolve only on fresh drains of the 128-slot ring. This is an arrival
// estimate, never an identity check, wall time or a cross-host timestamp.
inline std::uint16_t stamp(std::uint64_t ms) {
  return static_cast<std::uint16_t>(1 + ms % 65535);
}

inline std::uint16_t stampNow() {
  const auto now = std::chrono::steady_clock::now().time_since_epoch();
  return stamp(std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

inline std::optional<std::int64_t> recentEnd100ns(std::uint16_t value, std::int64_t readAt) {
  if (!value || readAt < 0) return {};
  const auto ms = readAt / 10000;
  const auto age = (ms % 65535 + 65535 - (value - 1)) % 65535;
  if (age > 2000 || age > ms) return {};
  return (ms - age) * 10000;
}
}  // namespace edge_audio
