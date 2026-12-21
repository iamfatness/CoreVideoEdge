#include "edge/Utf8Path.h"
#include "IsoProcess.h"
#include "core/BoundedAsyncLog.h"
#ifdef EDGE_STALL_LAB
#include "Stall.h"
#endif
#include "edge/SteadyClock.h"
#include <windows.h>
#include <psapi.h>
#include <array>
#include <algorithm>
#include <type_traits>
#include <vector>

namespace corevideo::edge {
namespace {

constexpr uint32_t kVersion = 3;
constexpr auto kLimit = 300'000'000LL;  // 30 seconds in 100 ns ticks

// Fixed-width protocol between binaries in the same x64 build. No pointers,
// parent heap data, meeting credentials or media are transmitted.
#define ISO_METRICS(X) X(videoFrames) X(prerollFrames) X(heldRepeats) X(videoDropped) \
  X(encoderBacklogPeak) X(cadenceRepeats) X(cadenceSkipped) X(videoLost) X(audioSamples) \
  X(silenceSamples) X(audioLostPackets) X(lastWidth) X(lastHeight) X(msSinceVideo) \
  X(msSinceAudio) X(bytes) X(worstDrain100ns) X(worstGap100ns) \
  X(worstRead100ns) X(worstConform100ns) X(worstVideoWrite100ns) X(worstAudioWrite100ns) \
  X(finalize100ns) X(probeFailed) X(msSinceGrowth)
struct Snapshot {
#define LAB_FIELD(f) decltype(IsoSourceHealth::f) f{};
  ISO_METRICS(LAB_FIELD)
#undef LAB_FIELD
  char state[32]{}, encoder[32]{}, warning[512]{};
};
struct Channel {
  uint32_t version = kVersion, size = sizeof(Channel);
  int index{}, slot{};
  char prefix[512]{}, uuid[128]{};
  wchar_t path[32768]{};
  IsoWriterSettings writer{};
  uint32_t ringEpoch{};
  std::atomic<uint64_t> binding{};
  std::atomic<int64_t> epoch{}, stop{}, progress{};
  std::atomic<int> opened{};
#ifdef EDGE_STALL_LAB
  std::atomic<int> injected{};
#endif
  std::atomic_flag busy{};
  Snapshot snapshot;
};

static_assert(std::is_trivially_copyable_v<Snapshot> && std::is_trivially_copyable_v<IsoWriterSettings>);
static_assert(std::atomic<int64_t>::is_always_lock_free && std::atomic<uint32_t>::is_always_lock_free);

template<class T, size_t N>
bool copy(T (&dst)[N], const std::basic_string<T>& s) {
  const auto n = std::min(s.size(), N - 1);
  std::copy_n(s.data(), n, dst);
  dst[n] = 0;
  return n == s.size();
}

template<size_t N>
std::string readText(const char (&s)[N]) {
  return {s, std::find(s, s + N, '\0')};
}

void publish(Channel& c, const IsoSourceHealth& h, bool terminal = false) {
  Snapshot value;
#define LAB_OUT(f) value.f = h.f;
  ISO_METRICS(LAB_OUT)
#undef LAB_OUT
  copy(value.state, h.state);
  copy(value.encoder, h.encoder);
  copy(value.warning, h.warning);
  while (c.busy.test_and_set()) {
    if (!terminal) return;
    Sleep(1);
  }
  c.snapshot = value;
  c.busy.clear();
}

struct Handles {
  HANDLE process{}, mapping{}, job{};
  Channel* channel{};
  ~Handles() {
    if (job) CloseHandle(job);
    if (process) CloseHandle(process);
    if (channel) UnmapViewOfFile(channel);
    if (mapping) CloseHandle(mapping);
  }
};

// Explicit environment allowlist. No arbitrary parent settings or SDK variables.
std::vector<wchar_t> environment() {
  std::vector<wchar_t> block;
  for (auto name : {
#ifdef EDGE_STALL_LAB
      L"EDGE_LAB_LONG", L"EDGE_LAB_STALL",
#endif
      L"LOCALAPPDATA", L"SystemRoot", L"TEMP", L"TMP"}) {
    if (const auto value = _wgetenv(name)) {
      const auto item = std::wstring(name) + L"=" + value;
      block.insert(block.end(), item.begin(), item.end());
      block.push_back(0);
    }
  }
  block.push_back(0);
  return block;
}

bool launch(Handles& h) {
  h.job = CreateJobObjectW(nullptr, nullptr);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  if (!h.job || !SetInformationJobObject(h.job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
    return false;
  std::array<wchar_t, 32768> self{};
  const auto n = GetModuleFileNameW(nullptr, self.data(), static_cast<DWORD>(self.size()));
  if (!n || n == self.size()) return false;
  auto exe = std::filesystem::path(self.data()).parent_path();
#ifdef EDGE_STALL_LAB
  exe /= "corevideo-edge-iso-lab.exe";
#else
  exe /= "corevideo-edge-iso.exe";
#endif
  std::wstring args = L"\"" + exe.wstring() + L"\" " + std::to_wstring(reinterpret_cast<uintptr_t>(h.mapping));
  auto env = environment();
  STARTUPINFOEXW si{};
  si.StartupInfo.cb = sizeof(si);
  SIZE_T bytes = 0;
  InitializeProcThreadAttributeList(nullptr, 2, 0, &bytes);
  std::vector<BYTE> storage(bytes);
  si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
  if (!InitializeProcThreadAttributeList(si.lpAttributeList, 2, 0, &bytes)) return false;
  PROCESS_INFORMATION pi{};
  const bool ok = UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                      &h.mapping, sizeof(HANDLE), nullptr, nullptr) &&
      UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST,
                      &h.job, sizeof(HANDLE), nullptr, nullptr) &&
      CreateProcessW(exe.c_str(), args.data(), nullptr, nullptr, TRUE,
          CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT,
          env.data(), exe.parent_path().c_str(), &si.StartupInfo, &pi);
  DeleteProcThreadAttributeList(si.lpAttributeList);
  if (!ok) return false;
  h.process = pi.hProcess;
  CloseHandle(pi.hThread);
  return true;
}
}  // namespace

int runIsoProcess(HANDLE page) {
  Handles h;
  h.mapping = page;
  h.channel = static_cast<Channel*>(MapViewOfFile(page, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Channel)));
  if (!h.channel) return 2;
  auto& c = *h.channel;
  if (c.version != kVersion || c.size != sizeof(c) || c.slot < 1 || c.slot > 8 ||
      c.path[std::size(c.path)-1] != 0) return 2;
#ifdef EDGE_STALL_LAB
  lab::injected = &c.injected;
#endif
  IsoSourceConfig config;
  config.index = c.index;
  config.slot = c.slot;
  config.path = c.path;
  config.writer = c.writer;
  config.slotUuid = readText(c.uuid);
  const auto initialBinding = c.binding.load();
  config.participantId = static_cast<uint32_t>(initialBinding);
  config.generation = static_cast<uint32_t>(initialBinding >> 32);
  config.sharedBinding = &c.binding;
  config.isoRingEpoch = c.ringEpoch;
  config.shmPrefix = readText(c.prefix);
  config.progress = &c.progress;
  IsoSourceRecorder writer;
  std::string error;
  if (!writer.start(config, error)) {
    publish(c, writer.health(), true);
    c.opened = -1;
    return 1;
  }
  publish(c, writer.health());
  c.opened = 1;
  while (!c.epoch.load() && !c.stop.load()) Sleep(1);
  if (const auto epoch = c.epoch.load()) writer.begin(epoch);
  while (!c.stop.load()) {
    publish(c, writer.health());
    Sleep(5);
  }
  writer.stop(c.stop.load());
  publish(c, writer.health(), true);
  return 0;
}

struct IsoProcess::Impl : Handles {
  IsoSourceHealth cached;
  bool failure = false, sawInjection = false, finished = false;
  uint64_t peak = 0;
  void sample() {
    PROCESS_MEMORY_COUNTERS_EX memory{};
    if (GetProcessMemoryInfo(process, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory)))
      peak = std::max<uint64_t>(peak, memory.PrivateUsage);
    auto& c = *channel;
#ifdef EDGE_STALL_LAB
    if (!sawInjection && c.injected.load()) {
      sawInjection = true;
      core::nativeLogf("[lab] begin %s isolated\n", std::getenv("EDGE_LAB_STALL"));
    }
#endif
    if (c.busy.test_and_set()) return;
    const auto value = c.snapshot;
    c.busy.clear();
    if (failure || !value.state[0]) return;
#define LAB_IN(f) cached.f = value.f;
    ISO_METRICS(LAB_IN)
#undef LAB_IN
    cached.state = readText(value.state);
    cached.encoder = readText(value.encoder);
    cached.warning = readText(value.warning);
  }
  void fail(const char* message) {
    if (failure) return;
    failure = true;
    cached.state = "failed";
    cached.warning = message;
    if (process && WaitForSingleObject(process, 0) != WAIT_OBJECT_0) {
      // Request termination without waiting on the controller. Release is a
      // separate condition, checked before the next take can be accepted.
      if (!TerminateJobObject(job, ERROR_TIMEOUT)) cached.warning += " Worker exit unconfirmed.";
    }
    core::nativeLogf("[iso-worker] failed slot=%d peak=%llu %s\n", cached.slot, peak, cached.warning.c_str());
  }
};

IsoProcess::IsoProcess() : impl_(std::make_unique<Impl>()) {}
IsoProcess::~IsoProcess() = default;

bool IsoProcess::start(const IsoSourceConfig& config, std::string& error, const std::atomic<bool>& cancelled) {
  auto& h = *impl_;
  error = "Could not start the isolated ISO writer.";
  SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
  h.mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, sizeof(Channel), nullptr);
  if (!h.mapping) return false;
  auto* p = MapViewOfFile(h.mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Channel));
  if (!p) return false;
  h.channel = new(p) Channel{};
  auto& c = *h.channel;
  c.index = h.cached.index = config.index;
  c.slot = h.cached.slot = config.slot;
  h.cached.participantId = config.participantId;
  c.binding = bindingKey(config.participantId, config.generation);
  h.cached.displayName = config.displayName;
  h.cached.path = utf8Path(config.path);
  h.cached.state = "opening";
  c.ringEpoch = config.isoRingEpoch;
  c.writer = config.writer;
  if (!copy(c.uuid, config.slotUuid) || !copy(c.path, config.path.wstring()) ||
      !copy(c.prefix, config.shmPrefix)) return false;
  const auto deadline = steadyNow100ns() + kLimit;
  if (!launch(h)) return false;
  SetHandleInformation(h.mapping, HANDLE_FLAG_INHERIT, 0);
  while (!c.opened.load() && !cancelled.load() && steadyNow100ns() < deadline) {
    if (WaitForSingleObject(h.process, 10) != WAIT_TIMEOUT) break;
    h.sample();
  }
  h.sample();
  if (cancelled.load() || c.opened.load() != 1 || released()) {
    h.fail(cancelled.load() ? "Opening cancelled." :
        c.opened.load() < 0 ? "Writer open failed." : "Writer timed out or exited during open.");
    error = h.cached.warning;
    return false;
  }
  error.clear();
  return true;
}

bool IsoProcess::released() const {
  return !impl_->process || WaitForSingleObject(impl_->process, 0) == WAIT_OBJECT_0;
}

void IsoProcess::cancelPrepared() {
  // No shared epoch or media demand has been issued. Never discard files.
  if (!released()) {
    impl_->fail("Opening cancelled.");
    WaitForSingleObject(impl_->process, 250);
  }
}

void IsoProcess::begin(int64_t epoch) {
  impl_->channel->progress = epoch;
  impl_->channel->epoch = epoch;
}

void IsoProcess::setParticipant(uint32_t id, uint32_t generation) {
  impl_->cached.participantId = id;
  if (impl_->channel) impl_->channel->binding = bindingKey(id, generation);
}

IsoSourceHealth IsoProcess::health() {
  auto& h = *impl_;
  if (!h.finished && !h.failure) {
    h.sample();
    if (WaitForSingleObject(h.process, 0) != WAIT_TIMEOUT) h.fail("Writer exited unexpectedly.");
    const auto last = h.channel->progress.load();
    if (last) {
      const auto age = steadyNow100ns() - last;
      h.cached.heartbeatAgeMs = std::max<int64_t>(age, 0) / 10'000;
      if (age >= kLimit) h.fail("Writer stopped progressing.");
    }
  }
  return h.cached;
}

void IsoProcess::stop(int64_t stopAt) {
  auto& h = *impl_;
  h.channel->stop = stopAt;
  const auto last = h.channel->progress.load();
  const auto deadline = (last > 0 ? std::min(last, stopAt) : stopAt) + kLimit;
  while (!h.failure && WaitForSingleObject(h.process, 20) == WAIT_TIMEOUT) {
    h.sample();
    if (steadyNow100ns() >= deadline) h.fail("Writer timed out during stop.");
  }
  h.sample();
  if (h.failure && !released()) WaitForSingleObject(h.process, 1500);
  DWORD status = STILL_ACTIVE;
  if (!GetExitCodeProcess(h.process, &status) || status != 0 || h.cached.state != "finalized")
    h.fail("Writer did not close cleanly.");
  h.finished = true;
  core::nativeLogf("[iso-worker] closed slot=%d ok=%d peak=%llu drain=%lld gap=%lld\n",
      h.cached.slot, !h.failure, h.peak, h.cached.worstDrain100ns, h.cached.worstGap100ns);
}
}  // namespace corevideo::edge
