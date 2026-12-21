#include "edge/RecoveryJob.h"
#include "edge/RecoveryCatalog.h"
#include "edge/MediaTools.h"
#include "edge/VerifiedCopy.h"
#include "edge/Utf8Path.h"

#include <windows.h>
#include <algorithm>
#include <fstream>
#include <set>

namespace corevideo::edge {
namespace fs = std::filesystem;
using rpc::Json;
namespace {
struct Pins {
  std::vector<HANDLE> handles;
  ~Pins() { for (HANDLE h : handles) CloseHandle(h); }
  bool add(const fs::path& path, DWORD access, DWORD sharing, DWORD flags = 0) {
    HANDLE h = CreateFileW(path.c_str(), access, sharing, nullptr, OPEN_EXISTING,
                           flags | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    handles.push_back(h);
    return localTakePath(path);
  }

  bool directory(const fs::path& dir) {
    if (!localTakePath(dir)) return false;
    auto path = dir.root_path();
    for (const auto& part : dir.relative_path()) {
      if (part.empty()) continue;
      path /= part;
      if (!add(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_FLAG_BACKUP_SEMANTICS))
        return false;
    }
    return fs::is_directory(dir);
  }
};

bool outside(const fs::path& source, const fs::path& destination) {
  for (auto dir = destination; !dir.empty(); dir = dir.parent_path()) {
    if (fs::equivalent(source, dir)) return false;
    if (dir == dir.root_path()) break;
  }
  return true;
}

struct Temp {
  fs::path path;
  bool owned = false;
  ~Temp() { if (owned) DeleteFileW(path.c_str()); }
};

std::string uniqueSuffix() {
  GUID guid{};
  wchar_t text[40]{};
  if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, text, 40))
    throw std::runtime_error("temporary name unavailable");
  return utf8Path(text);
}
}  // namespace

bool RecoveryJob::submit(const std::shared_ptr<RecoveryJob>& job) {
  job->publish("queued");
  auto* lease = new std::shared_ptr<RecoveryJob>(job);
  if (TrySubmitThreadpoolCallback([](PTP_CALLBACK_INSTANCE, void* context) {
        std::unique_ptr<std::shared_ptr<RecoveryJob>> owner(static_cast<std::shared_ptr<RecoveryJob>*>(context));
        auto& task = **owner;
        try {
          task.run();
        } catch (const std::exception&) {
          task.publish("failed", "Could not inspect the selected files. Check drive access.");
        }
        task.done = true;
      }, lease, nullptr)) return true;
  delete lease;
  return false;
}

Json RecoveryJob::state() const {
  std::lock_guard lock(mutex_);
  return snapshot_;
}

void RecoveryJob::publish(const std::string& status, const std::string& message) {
  Json::Object data{{"jobId", id}, {"takeId", take_.getString("takeId")},
                    {"operation", backup_ ? "backup-take" : destination_.empty() ? "verify-take" : "recover-copy"},
                    {"status", status}, {"files", Json(completed_)}, {"message", message}};
  if (!disks_.empty()) data.emplace("disks", disks_);
  if (!activeFile_.empty()) data.emplace("file", activeFile_);
  if (!destination_.empty()) data.emplace("destination", destination_);
  std::lock_guard lock(mutex_);
  snapshot_ = Json(std::move(data));
}

void RecoveryJob::run() {
  const auto dir = pathFromUtf8(take_.getString("directory"));
  const auto destination = pathFromUtf8(destination_);
  const bool copying = !destination.empty();
  Pins pins;
  if (!pins.directory(dir)) return publish("failed", "Original folder unavailable or redirected.");
  const auto lock = dir / ".take.lock";
  if (fs::exists(lock)) {
    if (!pins.add(lock, GENERIC_READ, 0)) return publish("failed", "Take in use. Wait for release.");
  } else if (take_.get("events") || take_.get("indexed")->asBool()) {
    return publish("failed", "Ownership evidence missing. Refresh the take list.");
  }
  if (cancel) return publish("cancelled");
  const auto files = take_.getStringArray("files");
  if (files.empty()) return publish("failed", "No ISO files found.");
  if (copying && (!pins.directory(destination) || !outside(dir, destination)))
    return publish("failed", "Select a separate local folder outside the original take.");
  Json::Array timeline;
  Json manifest;
  if (backup_) {
    disks_ = compareDisks(dir, destination);
    const auto path = dir / "manifest.json";
    if (!take_.get("events") || !pins.add(path, GENERIC_READ, FILE_SHARE_READ) ||
        fs::file_size(path) > 65536 || fs::exists(dir / "manifest.json.tmp"))
      return publish("failed", "Closed manifest unavailable. Refresh the take.");
    std::ifstream input(path, std::ios::binary);
    std::string body((std::istreambuf_iterator<char>(input)), {});
    const auto parsed = Json::parse(body);
    if (!parsed || !parsed->get("complete") || !parsed->get("complete")->asBool() ||
        parsed->getString("product") != "CoreVideo Edge" || parsed->getString("takeId") != take_.getString("takeId") ||
        !parsed->get("isos") || parsed->get("isos")->asArray().size() != files.size())
      return publish("failed", "Manifest or file set changed. Refresh and verify the original.");
    manifest = *parsed;
  }
  if (take_.get("events")) {
    const auto path = dir / "take.events.jsonl";
    if (!pins.add(path, GENERIC_READ, FILE_SHARE_READ))
      return publish("failed", "Journal unavailable. Refresh the take list.");
    std::ifstream journal(path, std::ios::binary);
    const auto replay = replayJournal(journal, cancel, backup_ ? &timeline : nullptr);
    if (cancel) return publish("cancelled");
    if (backup_ && (!replay.warning.empty() || replay.lastType != "closed" || replay.slots.size() != files.size() ||
        !take_.get("slots") || Json(replay.slots).stringify() != take_.get("slots")->stringify()))
      return publish("failed", "Journal or inventory changed. Review the take.");
    if (replay.takeId != take_.getString("takeId") || replay.events != take_.getNumber("events"))
      return publish("failed", "Take changed. Refresh the take list.");
  }

  // Open all inputs read-only, refusing any current writer or later
  // replacement. No output is created until the entire inventory passes.
  std::uintmax_t required = 0;
  for (const auto& name : files) {
    const auto leaf = pathFromUtf8(name);
    if (!safeMediaName(name) || !pins.add(dir / leaf, GENERIC_READ, FILE_SHARE_READ))
      return publish("failed", "A source changed or is in use. Refresh and retry.");
    const bool existing = copying && fs::exists(destination / leaf);
    if (existing && !backup_)
      return publish("failed", "A destination file exists. Choose an empty folder.");
    const auto bytes = fs::file_size(dir / leaf);
    if (bytes > (1ull << 52)) return publish("failed", "Unsupported file size.");
    if (backup_) {
      const auto& inventory = manifest.get("isos")->asArray();
      const auto& slots = take_.get("slots")->asArray();
      if (std::count_if(slots.begin(), slots.end(), [&](const Json& s) { return s.getString("file") == name; }) != 1 ||
          std::count_if(inventory.begin(), inventory.end(), [&](const Json& s) {
            return s.getString("file") == name && s.getNumber("bytes") == static_cast<double>(bytes) &&
                   s.getString("state") == "finalized";
          }) != 1) return publish("failed", "Expected ISO inventory does not match the original files.");
    }
    if (!existing) required += bytes + bytes / 20 + (1 << 20);
  }
  if (backup_) required += 4 * 1024 * 1024;
  if (copying && fs::space(destination).available < required)
    return publish("failed", "Insufficient destination space. Choose a larger volume.");
  if (cancel) return publish("cancelled");
  MediaTools tools(cancel);
  auto* configured = _wgetenv(L"COREVIDEO_FFMPEG_DIR");
  if (!configured || !pins.directory(configured) || !outside(dir, configured) ||
      (copying && !outside(destination, configured)) || !tools.available(configured)) {
    if (cancel) return publish("cancelled");
    return publish("unavailable", "Verification unavailable. Set COREVIDEO_FFMPEG_DIR to a trusted local folder containing matching FFmpeg and FFprobe 8 builds, then restart.");
  }
  bool all = true;
  if (const auto* slots = take_.get("slots")) {
    for (const auto& slot : slots->asArray()) {
      const auto name = slot.getString("file");
      if (std::find(files.begin(), files.end(), name) == files.end()) {
        completed_.emplace_back(Json::Object{{"file", name}, {"status", "missing"}});
        all = false;
      }
    }
  }
  for (const auto& name : files) {
    if (cancel) return publish("cancelled");
    activeFile_ = name;
    publish("decoding");
    const auto leaf = pathFromUtf8(name), source = dir / leaf;
    auto decoded = tools.decode(source);
    if (cancel) return publish("cancelled");
    auto summary = decoded.summary();
    Json::Object row{{"file", name}, {"source", summary}};
    std::string status = summary.getString("status");
    if (backup_) {
      for (const auto& entry : take_.get("slots")->asArray())
        if (entry.getString("file") == name) row.emplace("slot", entry.getNumber("slot"));
      for (const auto& entry : manifest.get("isos")->asArray()) {
        if (entry.getString("file") != name) continue;
        for (auto key : {"bytes","videoFrames","videoLost","videoDropped","audioSamples","audioLostPackets",
                         "inputWidth","inputHeight","silenceSamples","cadenceRepeats","cadenceSkipped",
                         "heldRepeats","prerollFrames","encoderBacklogPeak"})
          if (const auto* value = entry.get(key); value && value->isNumber()) row.emplace(key, *value);
      }
      if (decoded.verified()) {
        publish("copying");
        const auto result = verifiedCopy(source, destination / leaf, cancel);
        status = result.status;
        if (!result.sha256.empty()) row.emplace("sha256", result.sha256);
        if (cancel) return publish("cancelled");
      }
    } else if (copying) {
      publish("remuxing");
      Temp temp{destination / (uniqueSuffix() + ".partial")};
      temp.owned = tools.remux(source, temp.path);
      if (cancel) return publish("cancelled");
      status = "remux-failed";
      if (temp.owned) {
        publish("checking-copy");
        MediaResult copy;
        {
          Pins readback;
          if (!readback.add(temp.path, GENERIC_READ, FILE_SHARE_READ))
            return publish("failed", "Could not reopen the temporary copy.");
          copy = tools.decode(temp.path);
        }
        if (cancel) return publish("cancelled");
        row.emplace("copy", copy.summary());
        status = "copy-incomplete";
        if (copy.matches(decoded) && !decoded.tracks.empty()) {
          status = MoveFileExW(temp.path.c_str(), (destination / leaf).c_str(), MOVEFILE_WRITE_THROUGH)
              ? "verified" : "publish-failed";
          if (status == "verified") temp.owned = false;
        }
      }
    }
    row.emplace("status", status);
    if (status != "verified") all = false;
    completed_.emplace_back(std::move(row));
  }
  activeFile_.clear();
  if (cancel) return publish("cancelled");
  if (backup_) {
    if (!all) return publish("partial", "Incomplete handoff. Inspect each file and retry. Existing files are never replaced.");
    Json report{Json::Object{{"schemaVersion", 1}, {"takeId", take_.getString("takeId")},
        {"startedUtc", manifest.getString("startedUtc")}, {"stoppedUtc", manifest.getString("stoppedUtc")},
        {"files", Json(completed_)}, {"timeline", Json(std::move(timeline))},
        {"disks", disks_}, {"independentRecorderVerified", false}}};
    if (!publishReport(destination / "take-report.json", report.stringify() + "\n", cancel))
      return publish(cancel ? "cancelled" : "failed", "Report unavailable or different. Check destination and retry.");
    return publish("verified", disks_ == "shared" ? "Hashes match. Same disk as the original. Copy to another physical device." :
        disks_ == "unknown" ? "Hashes match. Disk independence unknown. Verify the destination." :
        "Hashes match on different disks. Rehearse an independent recorder separately.");
  }
  if (!all)
    return publish("partial", "At least one file is missing, unreadable or incomplete. Review each result.");
  publish("verified", copying
      ? "Both tracks decoded in each recovery copy. Check the originals, gaps and duration separately."
      : "Both tracks decoded in each original. Check gaps and duration separately.");
}

}  // namespace corevideo::edge
