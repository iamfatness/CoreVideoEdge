#include "edge/RecordingCapacity.h"
#include "edge/IsoMp4Writer.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace corevideo::edge {
namespace {
constexpr std::uint64_t kGiB = 1ull << 30;
constexpr std::uint64_t kExact = (1ull << 53) - 1;
std::string gb(std::uint64_t bytes) {
  char text[48];
  std::snprintf(text, sizeof(text), "%.2f GB", static_cast<double>(bytes) / 1e9);
  return text;
}
}  // namespace

RecordingPlan readPlan(const rpc::Json& input, RecordingPlan plan) {
  auto read = [&](const char* key, std::uint64_t& value) {
    if (const auto* field = input.get(key)) {
      const auto n = field->asNumber(-1);
      if (!std::isfinite(n) || n < 0 || n > kExact || std::floor(n) != n) plan.valid = false;
      else value = static_cast<std::uint64_t>(n);
    }
  };
  if (input.get("plannedMinutes") && input.get("reserveBytes")) plan.valid = true;
  read("plannedMinutes", plan.minutes);
  read("reserveBytes", plan.reserveBytes);
  return plan;
}

DiskEstimate estimateDisk(std::uint64_t freeBytes, size_t sources, const IsoWriterSettings& writer,
                          RecordingPlan plan, std::uint64_t observed) {
  DiskEstimate out;
  out.freeBytes = freeBytes;
  out.observedBytesPerSecond = observed;
  if (!sources || sources > 8 || writer.videoBitrateMbps <= 0 || writer.audioBitrateKbps <= 0 ||
      !plan.valid || plan.reserveBytes > kExact) {
    out.refusal = "Check the armed ISOs, bitrate, whole planned minutes and reserve.";
    return out;
  }
  // At most eight sources and two positive int32 rates. These operations
  // fit uint64_t even at INT_MAX. The plan must also fit the JSON integer range.
  const auto rate = sources * (std::uint64_t(writer.videoBitrateMbps) * 125000 +
                               std::uint64_t(writer.audioBitrateKbps) * 125);
  out.bytesPerSecond = rate;
  out.reserveBytes = std::max({2 * kGiB, plan.reserveBytes, rate * 60});
  out.requiredBytes = std::max(2 * kGiB, rate * 600);
  if (out.requiredBytes > kExact || out.reserveBytes > kExact ||
      plan.minutes > (kExact - out.reserveBytes) / (rate * 75)) {
    out.refusal = "Planned duration or reserve exceeds supported storage calculations.";
    return out;
  }
  // Each whole minute requires exactly 75 seconds at the configured rate
  // with the 25% margin, so there is no floating-point rounding.
  if (plan.minutes) out.requiredBytes = std::max(out.requiredBytes, out.reserveBytes + plan.minutes * rate * 75);
  if (freeBytes < out.requiredBytes) {
    out.refusal = "Not enough disk space. " + gb(freeBytes) + " free. " +
        (plan.minutes ? "Planned minimum " : "Start minimum ") + gb(out.requiredBytes) +
        " (" + std::to_string(out.requiredBytes) + " bytes).";
  }
  if (freeBytes > out.reserveBytes) out.remainingSeconds = (freeBytes - out.reserveBytes) / std::max(rate, observed);
  const auto mins = out.remainingSeconds / 60;
  if (mins < 60) {
    const auto rawMinutes = freeBytes / rate / 60;
    out.warning = freeBytes <= out.reserveBytes ? "Storage reserve reached. " :
        mins < 10 ? "Urgent. Fewer than ten usable minutes. " : "";
    out.warning += "Usable time " + (mins ? std::to_string(mins) + " minutes" : "less than a minute") +
        " before reserve (" + std::to_string(rawMinutes) + " minutes at configured rate without reserve).";
    if (mins < 10) out.warning += " Stop soon to finalize.";
  }
  return out;
}

rpc::Json::Object DiskEstimate::fields() const {
  rpc::Json::Object fields{{"freeBytes", static_cast<double>(freeBytes)},
      {"requiredBytes", static_cast<double>(requiredBytes)}, {"reserveBytes", static_cast<double>(reserveBytes)},
      {"bytesPerSecond", static_cast<double>(bytesPerSecond)}, {"remainingSeconds", static_cast<double>(remainingSeconds)}};
  if (observedBytesPerSecond) fields.emplace("observedBytesPerSecond", static_cast<double>(observedBytesPerSecond));
  return fields;
}
}  // namespace corevideo::edge
