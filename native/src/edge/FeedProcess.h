#pragma once

#include "edge/FeedSender.h"
#include "edge/IsolatedChild.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <string>
#include <type_traits>

namespace corevideo::edge::relay {

// Private, fixed-size IPC. No pixels, audio, config paths or meeting tokens.
// One writer (the child) and one reader (the supervisor). Neither waits on
// the other to publish a snapshot or request a stop.
struct Snapshot {
  char state[24]{}, error[512]{}, encoder[24]{};
  std::uint64_t framesSent{}, framesSkipped{}, audioSeconds{}, audioDiscarded{}, videoSlotsDropped{};
  int receivers = -1;
  bool connected{};
};

inline constexpr std::uint32_t kVersion = 2;
struct Channel {
  std::uint32_t version = kVersion, size = sizeof(Channel);
  std::uint32_t participantId{};
  int slot{}, fps{};
  char prefix[512]{}, source[256]{}, guest[1024]{}, target[1024]{};
  bool srt{}, software{};
  char host[256]{}, passphrase[80]{};
  int port{}, latency{};
  std::atomic<bool> stop{};
  std::atomic<std::uint64_t> progress{};
#ifdef EDGE_STALL_LAB
  std::atomic<int> injected{};
#endif
  std::atomic_flag busy{};
  Snapshot health;
};

static_assert(std::atomic<std::uint64_t>::is_always_lock_free && std::atomic<bool>::is_always_lock_free);
static_assert(std::is_trivially_copyable_v<Snapshot>);

template <size_t N>
bool put(char (&out)[N], const std::string& value) {
  if (value.size() >= N || value.find('\0') != std::string::npos) return false;
  std::copy(value.begin(), value.end(), out);
  out[value.size()] = 0;
  return true;
}

template <size_t N>
std::string text(const char (&in)[N]) {
  return {in, std::find(in, in + N, '\0')};
}

inline void publish(Channel& channel, const FeedHealth& health) {
  channel.progress = GetTickCount64();
  if (channel.busy.test_and_set()) return;
  auto& snapshot = channel.health;
  put(snapshot.state, health.state);
  if (!put(snapshot.error, health.error)) put(snapshot.error, "Relay error. Check the destination.");
  put(snapshot.encoder, health.encoder);
  snapshot.framesSent = health.framesSent;
  snapshot.framesSkipped = health.framesSkipped;
  snapshot.audioSeconds = health.audioSeconds;
  snapshot.audioDiscarded = health.audioDiscarded;
  snapshot.videoSlotsDropped = health.videoSlotsDropped;
  snapshot.receivers = health.receivers;
  snapshot.connected = health.connected;
  channel.busy.clear();
}

inline void read(Channel& channel, FeedHealth& health) {
  if (channel.busy.test_and_set()) return;
  const auto snapshot = channel.health;
  channel.busy.clear();
  if (!snapshot.state[0]) return;
  health.state = text(snapshot.state);
  health.error = text(snapshot.error);
  health.encoder = text(snapshot.encoder);
  health.framesSent = snapshot.framesSent;
  health.framesSkipped = snapshot.framesSkipped;
  health.audioSeconds = snapshot.audioSeconds;
  health.audioDiscarded = snapshot.audioDiscarded;
  health.videoSlotsDropped = snapshot.videoSlotsDropped;
  health.receivers = snapshot.receivers;
  health.connected = snapshot.connected;
}

struct Process {
  HANDLE process{}, mapping{}, job{};
  Channel* channel{};
  Process() = default;
  Process(const Process&) = delete;
  Process& operator=(const Process&) = delete;
  ~Process() {
    if (job) CloseHandle(job);
    if (process) CloseHandle(process);
    if (channel) UnmapViewOfFile(channel);
    if (mapping) CloseHandle(mapping);
  }

  bool prepare() {
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, sizeof(Channel), nullptr);
    if (!mapping) return false;
    auto* p = MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Channel));
    if (!p) return false;
    channel = new(p) Channel{};
    return true;
  }

  bool endJob() {
    // Verify that the relay AND any FFmpeg child have left the private
    // job. An absent direct child alone does not prove the slot is free.
    TerminateJobObject(job, ERROR_TIMEOUT);
    const auto deadline = GetTickCount64() + 1000;
    do {
      JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info{};
      if (!QueryInformationJobObject(job, JobObjectBasicAccountingInformation, &info, sizeof(info), nullptr))
        return false;
      if (!info.ActiveProcesses) return true;
      Sleep(10);
    } while (GetTickCount64() < deadline);
    return false;
  }

  bool start(const std::filesystem::path& ffmpeg) {
    std::array<wchar_t, 32768> path{};
    const auto n = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!n || n == path.size()) return false;
    std::filesystem::path exe(path.data());
    std::wstring args = L"\"" + exe.wstring() + L"\" --relay-worker " +
        std::to_wstring(reinterpret_cast<std::uintptr_t>(mapping));
    std::wstring environment;
    if (channel->srt) {
      if (ffmpeg.empty()) return false;
      environment = L"COREVIDEO_FFMPEG_DIR=" + ffmpeg.parent_path().wstring();
      environment.push_back(0);
    }
    for (auto key : {
#ifdef EDGE_STALL_LAB
          L"EDGE_LAB_LONG", L"EDGE_LAB_STALL", L"EDGE_LAB_STALL_MS",
#endif
          L"LOCALAPPDATA", L"NDI_RUNTIME_DIR", L"ProgramData", L"ProgramFiles", L"SystemRoot", L"TEMP", L"TMP"}) {
      if (auto value = _wgetenv(key)) {
        environment += std::wstring(key) + L"=" + value;
        environment.push_back(0);
      }
    }
    environment.push_back(0);
    channel->progress = GetTickCount64();
    return launchIsolatedChild(job, process, mapping, exe, std::move(args), environment.data());
  }
};

}  // namespace corevideo::edge::relay
