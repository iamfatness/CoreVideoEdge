#include "edge/RecoveryCatalog.h"
#include "edge/Utf8Path.h"

#include <windows.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <set>

namespace corevideo::edge {
namespace fs = std::filesystem;
using rpc::Json;

namespace {
constexpr size_t maxLine = 65536;
constexpr size_t maxEntries = 128;
constexpr size_t maxChildren = 2048;
bool validId(const std::string& id) {
  return !id.empty() && id.size() <= 40 &&
      id.find_first_not_of("{}-0123456789abcdefABCDEF") == std::string::npos;
}

bool localSyntax(const fs::path& path) {
  if (!path.is_absolute() || path.root_name().native().size() != 2 || path.native().size() > 1024 ||
      path.native().find(L'\0') != std::wstring::npos || path.root_name().native()[1] != L':') return false;
  for (const auto& part : path.relative_path()) {
    const auto& name = part.native();
    if (!name.empty() && (name.back() == L'.' || name.back() == L' ' ||
        name.find_first_of(L"<>:\"|?*") != std::wstring::npos)) return false;
  }
  return true;
}

bool plainComponent(const fs::path& path) {
  const auto attr = GetFileAttributesW(path.c_str());
  if (attr == INVALID_FILE_ATTRIBUTES) return false;
  if (!(attr & FILE_ATTRIBUTE_REPARSE_POINT)) return true;
  // Files On-Demand metadata is common in Documents. Allow cloud tags
  // only, never junctions, mount points or symbolic links.
  const auto h = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE |
      FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  FILE_ATTRIBUTE_TAG_INFO info{};
  const bool safe = GetFileInformationByHandleEx(h, FileAttributeTagInfo, &info, sizeof(info)) &&
      (info.ReparseTag & ~0xf000u) == IO_REPARSE_TAG_CLOUD;
  CloseHandle(h);
  return safe;
}

struct Lease {
  HANDLE handle = INVALID_HANDLE_VALUE;
  ~Lease() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
};

std::optional<Json> readObject(const fs::path& path) {
  if (!plainComponent(path)) return {};
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  std::string body(maxLine + 1, '\0');
  in.read(body.data(), body.size());
  if (!in.eof() || in.bad() || in.gcount() > static_cast<std::streamsize>(maxLine)) return {};
  body.resize(static_cast<size_t>(in.gcount()));
  auto parsed = Json::parse(body);
  return parsed && parsed->isObject() ? parsed : std::nullopt;
}

bool inventory(const Json* entries, Json::Array& slots) {
  if (!entries || !entries->isArray() || entries->asArray().empty() || entries->asArray().size() > 8) return false;
  std::set<double> seen;
  std::set<std::string> files;
  for (const auto& item : entries->asArray()) {
    const auto file = item.getString("file");
    const auto slot = item.getNumber("slot");
    if (!safeMediaName(file) || slot < 1 || slot > 8 || slot != std::floor(slot) ||
        !seen.insert(slot).second || !files.insert(file).second) return false;
    slots.emplace_back(Json::Object{{"slot", slot}, {"file", file}});
  }
  return true;
}
}  // namespace

bool localTakePath(const fs::path& path) {
  if (!localSyntax(path)) return false;
  auto current = path.root_path();
  const auto type = GetDriveTypeW(current.c_str());
  if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE) return false;
  for (const auto& part : path.relative_path()) {
    current /= part;
    if (!plainComponent(current)) return false;
  }
  return true;
}

bool safeMediaName(const std::string& name) {
  return name.size() > 8 && name.size() <= 768 && name.starts_with("ISO-") && name.ends_with(".mp4") &&
      name.find_first_of("/\\:<>\"|?*") == std::string::npos &&
      std::none_of(name.begin(), name.end(), [](unsigned char ch) { return ch < 32; }) &&
      MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(), static_cast<int>(name.size()), nullptr, 0) > 0;
}

JournalPrefix replayJournal(std::istream& input, const std::atomic<bool>& cancel, Json::Array* timeline) {
  JournalPrefix result;
  std::string line;
  char ch;
  while (input.get(ch)) {
    if (ch != '\n') {
      if (line.size() >= maxLine) { result.warning = "oversized-event"; break; }
      line += ch;
      continue;
    }
    if (cancel) { result.warning = "cancelled"; break; }
    auto row = Json::parse(line);
    line.clear();
    if (!row || !row->isObject()) { result.warning = "invalid-event"; break; }
    if (row->getNumber("schemaVersion") != 1) { result.warning = "unsupported-version"; break; }
    if (row->getNumber("seq") != result.events + 1) { result.warning = "sequence-gap"; break; }
    const auto id = row->getString("takeId"), type = row->getString("type");
    const auto elapsed = row->getNumber("elapsedMs", -1);
    if (!validId(id) || (result.events && result.takeId != id) || type.empty() || type.size() > 64 ||
        elapsed < result.elapsedMs || elapsed != std::floor(elapsed) || elapsed > 9007199254740991. ||
        result.lastType == "closed" || result.lastType == "incomplete") {
      result.warning = "invalid-event";
      break;
    }
    if (!result.events) {
      const auto* payload = row->get("payload");
      if (type != "registered" || !payload || !inventory(payload->get("slots"), result.slots)) {
        result.slots.clear();
        result.warning = "invalid-registration";
        break;
      }
      result.takeId = id;
    } else if (type == "registered") {
      result.warning = "duplicate-registration";
      break;
    }
    if (timeline && (type == "marker" || type == "gap-start" || type == "gap-end")) {
      const auto* payload = row->get("payload");
      if (timeline->size() >= 8192 || !payload || !payload->isObject()) {
        result.warning = "invalid-timeline";
        break;
      }
      Json::Object event{{"type", type}, {"elapsedMs", elapsed}};
      if (type == "marker") {
        auto label = payload->getString("label"), utc = payload->getString("utc");
        if (label.size() > 80 || utc.size() > 40) { result.warning = "invalid-marker"; break; }
        event.emplace("label", label);
        event.emplace("utc", utc);
      } else {
        auto reason = payload->getString("reason");
        if (reason.size() > 64) { result.warning = "invalid-gap"; break; }
        event.emplace("slot", row->getNumber("slot"));
        event.emplace("reason", reason);
      }
      timeline->emplace_back(std::move(event));
    }
    result.lastType = type;
    result.elapsedMs = static_cast<std::int64_t>(elapsed);
    ++result.events;
  }
  if (result.warning.empty()) {
    if (input.bad()) result.warning = "journal-read-failed";
    else if (!line.empty()) result.warning = "torn-tail";
    else if (!result.events) result.warning = "empty-journal";
  }
  return result;
}

Json scanRecovery(const fs::path& index, const fs::path& root, const std::atomic<bool>& cancel) {
  Json::Array takes;
  std::set<std::wstring> visited;
  int skipped = 0, rejected = 0;
  bool truncated = false;
  auto inspect = [&](const fs::path& dir, const std::string& expected) {
    if (cancel) return;
    if (takes.size() >= maxEntries) { truncated = true; return; }
    if (!localSyntax(dir)) { ++rejected; return; }
    auto key = dir.lexically_normal().native();
    if (key.size() > 3 && key.back() == L'\\') key.pop_back();
    CharUpperBuffW(key.data(), static_cast<DWORD>(key.size()));
    if (!visited.insert(key).second) return;
    Json::Object row{{"directory", utf8Path(dir)}, {"indexed", !expected.empty()}};
    if (!localTakePath(dir)) {
      if (!expected.empty()) {
        row.emplace("takeId", expected);
        row.emplace("status", "unavailable");
        takes.emplace_back(std::move(row));
      } else ++rejected;
      return;
    }
    const auto lock = dir / ".take.lock";
    Lease lease;
    if (GetFileAttributesW(lock.c_str()) != INVALID_FILE_ATTRIBUTES) {
      if (!plainComponent(lock)) { ++rejected; return; }
      lease.handle = CreateFileW(lock.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
                                 FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
      if (lease.handle == INVALID_HANDLE_VALUE) { ++skipped; return; }
    } else if (GetLastError() != ERROR_FILE_NOT_FOUND) { ++rejected; return; }

    const auto journal = dir / "take.events.jsonl";
    const auto manifest = readObject(dir / "manifest.json");
    const bool hasManifest = manifest && manifest->getString("product") == "CoreVideo Edge";
    const bool hasJournal = plainComponent(journal);
    const bool hasTemp = plainComponent(dir / "manifest.json.tmp");
    Json::Array files;
    std::error_code ec;
    size_t count = 0;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
      if (cancel) return;
      if (++count > maxChildren || files.size() >= 32) { truncated = true; break; }
      auto name = utf8Path(it->path().filename());
      if (!safeMediaName(name)) continue;
      if (!plainComponent(it->path()) || !it->is_regular_file(ec)) { ++rejected; continue; }
      // Job teardown is asynchronous. The node's lease can disappear while
      // a helper still owns a writable file. Check sharing without reading
      // media. RecoveryJob acquires fresh, lasting pins when work starts.
      Lease media;
      media.handle = CreateFileW(it->path().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                 OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
      if (media.handle == INVALID_HANDLE_VALUE) {
        const auto error = GetLastError();
        if (error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION) ++skipped;
        else ++rejected;
        return;
      }
      files.emplace_back(std::move(name));
    }
    if (ec) ++rejected;
    if (expected.empty() && !hasJournal && !hasManifest && files.empty() && !hasTemp) return;
    JournalPrefix prefix;
    if (hasJournal) {
      std::ifstream input(journal, std::ios::binary);
      prefix = replayJournal(input, cancel);
      if (cancel) return;
    }
    const auto manifestId = hasManifest ? manifest->getString("takeId") : "";
    auto id = expected.empty() ? prefix.takeId : expected;
    if (id.empty() && validId(manifestId)) id = manifestId;
    const bool conflict = (!prefix.takeId.empty() && prefix.takeId != id) ||
                          (!manifestId.empty() && id != manifestId);
    const auto* complete = hasManifest ? manifest->get("complete") : nullptr;
    const bool closed = complete && complete->asBool() && prefix.lastType == "closed" &&
        prefix.warning.empty() && manifestId == id && !conflict && !hasTemp;
    std::string status = conflict ? "identity-conflict" : closed ? "closed" :
        hasJournal || !expected.empty() || hasTemp ? "incomplete" : hasManifest ? "legacy" : "orphan";
    row.emplace("status", status);
    if (!id.empty()) row.emplace("takeId", id);
    if (prefix.events) {
      row.emplace("events", static_cast<double>(prefix.events));
      row.emplace("lastEventMs", static_cast<double>(prefix.elapsedMs));
      row.emplace("slots", Json(std::move(prefix.slots)));
    }
    if (!prefix.warning.empty()) row.emplace("warning", prefix.warning);
    row.emplace("manifest", hasManifest);
    row.emplace("temporaryManifest", hasTemp);
    row.emplace("files", Json(std::move(files)));
    takes.emplace_back(std::move(row));
  };

  auto visit = [&](const fs::path& base, bool pending) {
    if (base.empty()) return;
    if (!localTakePath(base)) {
      if (!pending || GetFileAttributesW(base.c_str()) != INVALID_FILE_ATTRIBUTES) ++rejected;
      return;
    }
    std::error_code ec;
    size_t children = 0;
    if (!pending) inspect(base, {});
    for (fs::directory_iterator it(base, ec), end; !ec && it != end && !cancel; it.increment(ec)) {
      if (++children > maxChildren || takes.size() >= maxEntries) { truncated = true; break; }
      const auto& path = it->path();
      if (!pending) {
        if (plainComponent(path) && it->is_directory(ec)) inspect(path, {});
        continue;
      }
      if (path.extension() != L".json") continue;
      auto entry = readObject(path);
      auto id = entry ? entry->getString("takeId") : "";
      if (!entry || entry->getNumber("schemaVersion") != 1 || !validId(id) || utf8Path(path.stem()) != id) {
        ++rejected;
        continue;
      }
      try {
        inspect(pathFromUtf8(entry->getString("directory")), id);
      } catch (const std::exception&) { ++rejected; }
    }
    if (ec) ++rejected;
  };
  visit(index, true);
  if (!cancel) visit(root, false);
  return Json::Object{{"takes", Json(std::move(takes))}, {"skippedLocked", skipped}, {"rejected", rejected},
                      {"truncated", truncated}, {"cancelled", cancel.load()}};
}

}  // namespace corevideo::edge
