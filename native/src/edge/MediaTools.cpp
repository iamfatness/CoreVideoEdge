#include "edge/MediaTools.h"
#include "edge/RecoveryCatalog.h"

#ifdef EDGE_STALL_LAB
#include "Stall.h"
#endif
#include <windows.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>

namespace corevideo::edge {
namespace fs = std::filesystem;
using rpc::Json;
namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

struct Handle {
  HANDLE h = nullptr;
  Handle() = default;
  Handle(const Handle&) = delete;
  Handle& operator=(const Handle&) = delete;
  ~Handle() { close(); }
  void close() { if (valid()) CloseHandle(h); h = nullptr; }
  bool valid() const { return h && h != INVALID_HANDLE_VALUE; }
};

using Consumer = std::function<bool(const char*, size_t)>;

// No shell, no inherited meeting environment, and no output in support
// logs. Discard diagnostic contents but fail a decode on any error bytes.
bool run(const fs::path& exe, const std::wstring& args, const std::atomic<bool>& cancel,
         const Consumer& consume, bool quick = false, std::string* failure = nullptr) {
  if (failure) *failure = cancel ? "cancelled" : "launch";
  if (cancel || exe.empty()) return false;
  SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
  Handle job, reader, writer, errors, diagnostics, input, process, thread;
  job.h = CreateJobObjectW(nullptr, nullptr);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE |
      JOB_OBJECT_LIMIT_ACTIVE_PROCESS | JOB_OBJECT_LIMIT_PROCESS_MEMORY;
  limits.BasicLimitInformation.ActiveProcessLimit = 1;
  limits.ProcessMemoryLimit = 1024ull * 1024 * 1024;
  if (!job.valid() || !SetInformationJobObject(job.h, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
    return false;
  if (!CreatePipe(&reader.h, &writer.h, &inherit, 256 * 1024) ||
      !CreatePipe(&errors.h, &diagnostics.h, &inherit, 4096)) return false;
  input.h = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr);
  if (!input.valid()) return false;
  HANDLE allowed[] = {input.h, writer.h, diagnostics.h};
  STARTUPINFOEXW si{};
  si.StartupInfo.cb = sizeof(si);
  si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  si.StartupInfo.hStdInput = input.h;
  si.StartupInfo.hStdOutput = writer.h;
  si.StartupInfo.hStdError = diagnostics.h;
  std::wstring command = L"\"" + exe.wstring() + L"\" " + args;
  std::wstring env;
  for (auto name : {L"SystemRoot", L"TEMP", L"TMP"}) {
    if (auto value = _wgetenv(name)) {
      env += std::wstring(name) + L"=" + value;
      env.push_back(0);
    }
  }
  env.push_back(0);
  PROCESS_INFORMATION pi{};
  SIZE_T bytes = 0;
  InitializeProcThreadAttributeList(nullptr, 2, 0, &bytes);
  std::vector<BYTE> storage(bytes);
  si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
  if (!InitializeProcThreadAttributeList(si.lpAttributeList, 2, 0, &bytes)) return false;
  const bool launched = UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
      allowed, sizeof(allowed), nullptr, nullptr) &&
      UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST,
      &job.h, sizeof(job.h), nullptr, nullptr) &&
      CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT | BELOW_NORMAL_PRIORITY_CLASS,
        env.data(), exe.parent_path().c_str(), &si.StartupInfo, &pi);
  DeleteProcThreadAttributeList(si.lpAttributeList);
  if (!launched) return false;
  process.h = pi.hProcess;
  thread.h = pi.hThread;
  writer.close();
  diagnostics.close();
  const auto start = Clock::now();
  auto progress = start;
  const auto deadline = start + (quick ? 15s : 12h);
  std::array<char, 65536> buffer{};
  const char* reason = "pipe";
  for (;;) {
    if (cancel) { reason = "cancelled"; break; }
    const auto now = Clock::now();
    if (now >= deadline) { reason = "deadline"; break; }
    if (now - progress >= 45s) { reason = "no-progress"; break; }
    const auto done = WaitForSingleObject(process.h, 0);
    if (done == WAIT_FAILED) { reason = "wait"; break; }
    DWORD errorBytes = 0, available = 0;
    if (!PeekNamedPipe(errors.h, nullptr, 0, nullptr, &errorBytes, nullptr) &&
        GetLastError() != ERROR_BROKEN_PIPE) break;
    if (errorBytes) { reason = "decoder-error"; break; }
    if (!PeekNamedPipe(reader.h, nullptr, 0, nullptr, &available, nullptr) &&
        GetLastError() != ERROR_BROKEN_PIPE) break;
    if (available) {
      DWORD n = 0;
      if (!ReadFile(reader.h, buffer.data(), std::min<DWORD>(available, static_cast<DWORD>(buffer.size())), &n,
                    nullptr) || !n) break;
      if (!consume(buffer.data(), n)) { reason = "invalid-output"; break; }
      progress = Clock::now();
    } else if (done == WAIT_OBJECT_0) {
      DWORD exit = 1;
      const bool ok = GetExitCodeProcess(process.h, &exit) && exit == 0 && !cancel;
      if (failure) *failure = ok ? "" : cancel ? "cancelled" : "decoder-exit";
      return ok;
    } else {
      WaitForSingleObject(process.h, 2);
    }
  }
  if (failure) *failure = reason;
  TerminateJobObject(job.h, 1);
  WaitForSingleObject(process.h, 2000);
  return false;
}

bool capture(const fs::path& tool, const std::wstring& args, const std::atomic<bool>& cancel, std::string& out) {
  return run(tool, args, cancel, [&](const char* data, size_t n) {
    if (out.size() + n > 65536) return false;
    out.append(data, n);
    return true;
  }, true);
}

std::wstring mediaInput(const fs::path& path) {
  return L"-v error -f mov -protocol_whitelist file -enable_drefs 0 -use_absolute_path 0 -i \"" +
      path.wstring() + L"\" ";
}

// Consume only the timestamps of fully decoded frames. Keep one line
// plus the most recent endpoint, even for a multi-hour recording.
struct FrameReader {
  TrackResult& track;
  std::string line;
  int num = 0, den = 0;
  bool push(const char* data, size_t count) {
    for (size_t i = 0; i < count; ++i) {
      if (data[i] != '\n') {
        if (line.size() >= 1024) return false;
        line += data[i];
        continue;
      }
      if (line.starts_with("#tb ")) {
        if (std::sscanf(line.c_str(), "#tb 0: %d/%d", &num, &den) != 2 || num <= 0 || den <= 0) return false;
      } else if (!line.starts_with("#")) {
        long long pts = 0, duration = 0;
        if (!den || std::sscanf(line.c_str(), " 0, %*lld, %lld, %lld,", &pts, &duration) != 2 || duration <= 0)
          return false;
        const double end = (static_cast<double>(pts) + duration) * num * 1e6 / den;
        if (end <= 0 || end > 9e15 || end < track.endpointUs - 1) return false;
        if (!track.frames) {
          const double start = static_cast<double>(pts) * num * 1e6 / den;
          if (start < -9e15 || end - start > 9e15) return false;
          track.startUs = std::llround(start);
        }
        if (end - track.startUs > 9e15) return false;
        track.endpointUs = std::llround(end);
        ++track.frames;
      }
      line.clear();
    }
    return true;
  }
};
}  // namespace

bool MediaTools::available(const fs::path& dir) {
  if (!localTakePath(dir)) return false;
  auto ff = dir / "ffmpeg.exe", probe = dir / "ffprobe.exe";
  if (!localTakePath(ff) || !localTakePath(probe)) return false;
  std::string a, b;
  if (!capture(ff, L"-version", cancel_, a) || !capture(probe, L"-version", cancel_, b) ||
      !a.starts_with("ffmpeg version 8.") || !b.starts_with("ffprobe version 8.") ||
      a.substr(15, a.find(' ', 15) - 15) != b.substr(16, b.find(' ', 16) - 16)) return false;
  ffmpeg_ = ff;
  probe_ = probe;
  return true;
}

MediaResult MediaTools::decode(const fs::path& path) const {
  MediaResult result;
  if (!localTakePath(path)) return result;
  std::string body;
  if (!capture(probe_, mediaInput(path) +
      L"-show_entries stream=index,codec_name,codec_type,width,height,avg_frame_rate,sample_rate,channels -of json", cancel_, body))
    return result;
  const auto info = Json::parse(body);
  const auto* streams = info ? info->get("streams") : nullptr;
  if (!streams || !streams->isArray() || streams->asArray().size() > 16) return result;
  for (const auto& desc : streams->asArray()) {
    if (cancel_) break;
    const auto kind = desc.getString("codec_type");
    if (kind != "video" && kind != "audio") continue;
    const auto idx = desc.getNumber("index", -1);
    if (idx < 0 || idx > 255 || std::floor(idx) != idx) return {};
    TrackResult t;
    t.index = static_cast<int>(idx);
    t.kind = kind;
    t.codec = desc.getString("codec_name");
    t.descriptor = desc;
    FrameReader frames{t};
    std::wstring command = L"-nostdin -xerror -nostats -copyts -threads 2 " + mediaInput(path) +
        L"-map 0:" + std::to_wstring(t.index) + L" -enc_time_base demux ";
    if (kind == "video") command += L"-fps_mode passthrough -c:v wrapped_avframe ";
    t.decoded = run(ffmpeg_, command + L"-f framecrc pipe:1", cancel_,
        [&](const char* data, size_t n) { return frames.push(data, n); }, false, &t.failure);
    if (t.decoded && (!frames.line.empty() || !t.frames || t.endpointUs <= 0)) {
      t.decoded = false;
      t.failure = frames.line.empty() ? "no-frames" : "truncated-output";
    }
    result.tracks.push_back(std::move(t));
  }
  return result;
}

bool MediaTools::remux(const fs::path& input, const fs::path& temp) const {
  if (!localTakePath(input) || !localTakePath(temp.parent_path()) || cancel_) return false;
  Handle out;
  out.h = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (!out.valid()) return false;
  // Only the parent can write the new, exclusively created file. No
  // destination or overwrite option is passed to the media process.
  const bool saved = run(ffmpeg_, L"-nostdin -nostats -copyts " + mediaInput(input) +
      L"-map 0:v? -map 0:a? -c copy -map_metadata -1 -map_chapters -1 "
      L"-movflags +frag_keyframe+empty_moov+default_base_moof -f mp4 pipe:1", cancel_,
      [&](const char* data, size_t n) {
        DWORD written = 0;
#ifdef EDGE_STALL_LAB
        if (lab::selected("copy-full")) {
          WriteFile(out.h, data, static_cast<DWORD>(n / 2), &written, nullptr);
          SetLastError(ERROR_DISK_FULL);
          return false;
        }
#endif
        return WriteFile(out.h, data, static_cast<DWORD>(n), &written, nullptr) && written == n;
      }) && FlushFileBuffers(out.h);
  out.close();
  if (!saved) DeleteFileW(temp.c_str());
  return saved;
}

bool MediaResult::verified() const {
  bool video = false, audio = false;
  for (const auto& t : tracks) {
    if (!t.decoded || t.endpointUs <= 0) return false;
    if (t.kind == "video") video = true;
    if (t.kind == "audio") audio = true;
  }
  return video && audio;
}

bool MediaResult::matches(const MediaResult& source) const {
  if (!verified() || tracks.size() != source.tracks.size()) return false;
  for (size_t i = 0; i < tracks.size(); ++i) {
    const auto& out = tracks[i];
    const auto& in = source.tracks[i];
    if (out.kind != in.kind || out.codec != in.codec || out.frames < in.frames ||
        out.endpointUs + 1000 < in.endpointUs) return false;
  }
  return true;
}

Json MediaResult::summary() const {
  Json::Array items;
  for (const auto& t : tracks) {
    Json::Object track{{"format", t.descriptor}, {"decoded", t.decoded}, {"frames", static_cast<double>(t.frames)}};
    if (!t.decoded && !t.failure.empty()) track.emplace("failure", t.failure);
    if (t.frames && t.endpointUs >= 0) {
      track.emplace("startUs", static_cast<double>(t.startUs));
      track.emplace("endpointUs", static_cast<double>(t.endpointUs));
      // Span on the presentation timeline. Gaps still need editorial review.
      track.emplace("durationUs", static_cast<double>(t.endpointUs - t.startUs));
    }
    items.emplace_back(std::move(track));
  }
  return Json::Object{{"status", verified() ? "verified" : tracks.empty() ? "unreadable" : "partial"},
                      {"tracks", Json(std::move(items))}};
}

}  // namespace corevideo::edge
