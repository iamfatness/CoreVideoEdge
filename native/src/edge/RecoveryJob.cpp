#include "edge/RecoveryJob.h"
#include "edge/RecoveryCatalog.h"
#include "edge/MediaTools.h"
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
                    {"operation", destination_.empty() ? "verify-take" : "recover-copy"},
                    {"status", status}, {"files", Json(completed_)}, {"message", message}};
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
  if (take_.get("events")) {
    const auto path = dir / "take.events.jsonl";
    if (!pins.add(path, GENERIC_READ, FILE_SHARE_READ))
      return publish("failed", "Journal unavailable. Refresh the take list.");
    std::ifstream journal(path, std::ios::binary);
    const auto replay = replayJournal(journal, cancel);
    if (cancel) return publish("cancelled");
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
    if (copying && fs::exists(destination / leaf))
      return publish("failed", "A destination file exists. Choose an empty folder.");
    const auto bytes = fs::file_size(dir / leaf);
    if (bytes > (1ull << 52)) return publish("failed", "Unsupported file size.");
    required += bytes + bytes / 20 + (1 << 20);
  }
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
    if (copying) {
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
  publish(all ? "verified" : "partial", all
      ? "Both tracks decoded in each file. Check gaps and duration separately."
      : "At least one file is missing, unreadable or incomplete. Review each result.");
}

}  // namespace corevideo::edge
