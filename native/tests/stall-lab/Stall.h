#pragma once

// Only compiled into the separate, SDK-free stall lab build.
#include "core/BoundedAsyncLog.h"
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <string_view>
#include <thread>

namespace lab {

inline std::atomic<int>* injected = nullptr;

inline bool selected(std::string_view point) {
  static const char* kind = std::getenv("EDGE_LAB_STALL");
  return kind && point == kind;
}

inline void block(const char* point, int slot) {
  if (slot != 2 || !selected(point)) return;
  static std::atomic<bool> triggered{false};
  if (triggered.exchange(true)) return;
  if (injected) *injected = 1;
  // EDGE_LAB_STALL_MS: a short write stall the ISO write queue must ride through.
  const char* shortMs = std::getenv("EDGE_LAB_STALL_MS");
  const int ms = shortMs ? std::atoi(shortMs) : (std::getenv("EDGE_LAB_LONG") ? 65 : 10) * 1000;
  corevideo::core::nativeLogf("[lab] begin %s %d\n", point, ms / 1000);
  std::this_thread::sleep_for(std::chrono::milliseconds(ms));
  corevideo::core::nativeLogf("[lab] end %s\n", point);
}

}  // namespace lab
