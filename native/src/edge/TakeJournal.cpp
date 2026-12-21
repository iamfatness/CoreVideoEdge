#include "edge/TakeJournal.h"
#include "edge/SteadyClock.h"
#ifdef EDGE_STALL_LAB
#include "Stall.h"
#endif
#include <cstdlib>
#include <utility>

namespace corevideo::edge {
namespace fs = std::filesystem;
using rpc::Json;
namespace {
constexpr size_t kMaxEvents = 64;
constexpr size_t kMaxBytes = 64 * 1024;

bool writeAndFlush(HANDLE file, const std::string& text) {
  DWORD written = 0;
  return text.size() <= kMaxBytes &&
      WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) &&
      written == text.size() && FlushFileBuffers(file);
}

bool publish(const fs::path& path, const std::string& text, bool replace) {
  auto temp = path;
  temp += L".tmp";
  const auto file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
  if (file == INVALID_HANDLE_VALUE) return false;
  const bool saved = writeAndFlush(file, text);
  CloseHandle(file);
  if (saved && MoveFileExW(temp.c_str(), path.c_str(),
                           MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0))) return true;
  DeleteFileW(temp.c_str());
  return false;
}
}  // namespace

bool saveManifest(const fs::path& path, const std::string& text) {
  return publish(path, text + "\n", true);
}

fs::path TakeJournal::defaultIndex() {
  const auto* local = _wgetenv(L"LOCALAPPDATA");
  if (!local || !*local) return {};
  return fs::path(local) / "CoreVideoEdge" / "pending";
}

TakeJournal::~TakeJournal() { close(); }

bool TakeJournal::open(const fs::path& index, const fs::path& dir,
                       const std::string& id, Json::Object intended) {
  if (worker_.joinable() || file_ != INVALID_HANDLE_VALUE || !index.is_absolute() || !dir.is_absolute() ||
      id.empty() || id.size() > 40 || id.find_first_not_of("{}-0123456789abcdefABCDEF") != std::string::npos)
    return false;
  id_ = id;
  seq_ = slowestSeq_ = slowestCommitSeq_ = 0;
  worstFlush100ns_ = worstCommit100ns_ = worstQueue100ns_ = 0;
  late_ = failed_ = closing_ = false;
  std::error_code ec;
  fs::create_directories(index, ec);
  if (ec) return false;
  entry_ = index / (id + ".json");
  lock_ = CreateFileW((dir / ".take.lock").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                      FILE_ATTRIBUTE_HIDDEN, nullptr);
  if (lock_ == INVALID_HANDLE_VALUE) return false;
  const auto indexText = Json(Json::Object{{"schemaVersion", 1}, {"takeId", id},
      {"directory", utf8Path(dir)}}).stringify();
  if (!publish(entry_, indexText, false)) { close(); return false; }
  file_ = CreateFileW((dir / "take.events.jsonl").c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                      CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
  if (file_ == INVALID_HANDLE_VALUE || !append({"registered", 0, std::move(intended), 0})) {
    close();
    return false;
  }
  worker_ = std::thread([this] { run(); });
  return true;
}

bool TakeJournal::post(const char* type, std::int64_t elapsedMs, Json::Object payload, int slot) {
  std::lock_guard lock(mutex_);
  if (closing_ || failed_ || !worker_.joinable()) return false;
  Event next{type, elapsedMs, std::move(payload), slot, steadyNow100ns()};
  if (next.type == "checkpoint" && !pending_.empty() && pending_.back().type == next.type) {
    // Replacing stale counters must not restart the durability deadline.
    next.postedAt = pending_.back().postedAt;
    pending_.back() = std::move(next);
    return true;
  }
  // Reserve the last half of the bounded queue for recording events.
  if (next.type == "marker" && pending_.size() >= kMaxEvents / 2) return false;
  if (pending_.size() >= kMaxEvents) {
    failed_ = true;  // stop the prefix at the first missing lifecycle event
    return false;
  }
  pending_.push_back(std::move(next));
  if (pending_.size() == 1) queuedSince_ = pending_.front().postedAt;
  cv_.notify_one();
  return true;
}

bool TakeJournal::append(Event event) {
  Json::Object row{{"schemaVersion", 1}, {"takeId", id_}, {"seq", static_cast<double>(++seq_)},
                   {"elapsedMs", static_cast<double>(event.elapsedMs)}, {"type", event.type},
                   {"payload", Json(std::move(event.payload))}};
  if (event.slot) row.emplace("slot", event.slot);
  const auto text = Json(std::move(row)).stringify() + "\n";
  return writeAndFlush(file_, text);
}

void TakeJournal::run() {
  for (;;) {
    std::unique_lock lock(mutex_);
    cv_.wait(lock, [&] { return closing_ || !pending_.empty(); });
    if (pending_.empty()) return;
    auto next = std::move(pending_.front());
    writingSince_ = next.postedAt;
    pending_.pop_front();
    queuedSince_ = pending_.empty() ? 0 : pending_.front().postedAt;
    lock.unlock();
    writeEvent(std::move(next));
    if (failed_) return;
  }
}

void TakeJournal::writeEvent(Event next) {
  const auto start = steadyNow100ns();
  const auto posted = next.postedAt ? next.postedAt : start;
  writingSince_ = posted;
  if (start - posted > worstQueue100ns_) worstQueue100ns_ = start - posted;
  try {
#ifdef EDGE_STALL_LAB
    lab::block("journal", 2);
    if (lab::selected("journal-queue") && next.type == "marker") {
      core::nativeLogf("[lab] begin journal-queue marker\n");
      std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    }
#endif
    if (!append(std::move(next))) failed_ = true;
  } catch (...) {
    failed_ = true;
  }
  const auto end = steadyNow100ns();
  const auto elapsed = end - start;
  if (elapsed > worstFlush100ns_) {
    worstFlush100ns_ = elapsed;
    slowestSeq_ = seq_;
  }
  if (end - posted > worstCommit100ns_) {
    worstCommit100ns_ = end - posted;
    slowestCommitSeq_ = seq_;
  }
  if (end - posted > 20'000'000) late_ = true;
  writingSince_ = 0;
}

bool TakeJournal::delayed() const {
  const auto queued = queuedSince_.load();
  const auto writing = writingSince_.load();
  const auto now = steadyNow100ns();
  return (queued && now - queued > 20'000'000) || (writing && now - writing > 20'000'000);
}

bool TakeJournal::finish(bool complete, std::int64_t elapsedMs, Json::Object payload,
                         const std::function<void()>& invalidateManifest) {
  if (file_ == INVALID_HANDLE_VALUE) return false;
  drain();
  if (!failed_) {
    payload.emplace("priorWorstFlushMs", static_cast<double>(worstFlushMs()));
    payload.emplace("priorSlowestSeq", static_cast<double>(slowestSeq_));
    payload.emplace("priorWorstCommitMs", static_cast<double>(worstCommitMs()));
    payload.emplace("priorWorstQueueMs", static_cast<double>(worstQueueMs()));
    payload.emplace("priorSlowestCommitSeq", static_cast<double>(slowestCommitSeq_));
    writeEvent({complete && !failed() ? "closed" : "incomplete", elapsedMs, std::move(payload), 0});
  }
  if (complete && failed() && invalidateManifest) invalidateManifest();
  close();
  // Failed writes and incomplete takes remain indexed for inspection.
  if (complete && !failed()) DeleteFileW(entry_.c_str());
  return !failed();
}

void TakeJournal::drain() {
  if (worker_.joinable()) {
    {
      std::lock_guard lock(mutex_);
      closing_ = true;
    }
    cv_.notify_all();
    worker_.join();
  }
  pending_.clear();
  queuedSince_ = 0;
}

void TakeJournal::close() {
  drain();
  if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_);
  if (lock_ != INVALID_HANDLE_VALUE) CloseHandle(lock_);
  lock_ = file_ = INVALID_HANDLE_VALUE;
}
}  // namespace corevideo::edge
