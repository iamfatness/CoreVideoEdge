#include "edge/SrtFeedSink.h"

#include "core/BoundedAsyncLog.h"
#include "edge/FastConform.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace corevideo::edge {

std::filesystem::path findFfmpeg() {
#if defined(_WIN32)
  // Do not search the working directory or silently replace an explicit
  // configuration. Windows package manager links resolve to their real file.
  const auto candidate = [](const std::filesystem::path& dir) -> std::filesystem::path {
    if (!dir.is_absolute() || dir.root_name().native().size() != 2) return {};
    std::error_code ec;
    auto exe = std::filesystem::canonical(dir / L"ffmpeg.exe", ec);
    if (ec || exe.root_name().native().size() != 2 || !std::filesystem::is_regular_file(exe, ec)) return {};
    return exe;
  };
  if (const auto* dir = _wgetenv(L"COREVIDEO_FFMPEG_DIR"); dir && *dir) return candidate(dir);
  if (const auto* search = _wgetenv(L"PATH")) {
    std::wstring paths(search);
    size_t offset = 0;
    while (offset < paths.size()) {
      const auto end = paths.find(L';', offset);
      const auto found = candidate(paths.substr(offset, end - offset));
      if (!found.empty()) return found;
      if (end == std::wstring::npos) break;
      offset = end + 1;
    }
  }
  return {};
#else
  if (const char* dir = std::getenv("COREVIDEO_FFMPEG_DIR"); dir && *dir) {
    const auto p = std::filesystem::path(dir) / "ffmpeg";
    if (std::filesystem::exists(p)) return p.string();
  }
  return {};
#endif
}

#if defined(_WIN32)

namespace {

constexpr int kW = 1920, kH = 1080;
constexpr size_t kAudioQueueMax = 48000 * 2 * 2;  // 2 s of stereo floats

std::wstring widen(const std::string& s) { return std::filesystem::path(s).wstring(); }

class SrtSink final : public FeedSink {
 public:
  SrtSink(SrtSettings settings, int slot, int fps)
      : settings_(std::move(settings)), slot_(slot), fps_(fps == 60 ? 60 : 30) {}
  ~SrtSink() override {
    running_ = false;
    audioCv_.notify_all();
    killProcess();
    if (supervisor_.joinable()) supervisor_.join();
  }

  bool open(std::string& error) override {
    ffmpeg_ = findFfmpeg();
    if (ffmpeg_.empty()) {
      error = "FFmpeg was not found (install it or set COREVIDEO_FFMPEG_DIR); SRT feeds need it.";
      return false;
    }
    supervisor_ = std::thread([this] { supervise(); });
    return true;
  }

  void video(const std::uint8_t* i420, int w, int h) override {
    std::lock_guard<std::mutex> lock(frameMutex_);
    conform_.run(i420, w, h, kW, kH, latest_);  // full-range NV12 1080p
    haveFrame_ = true;
  }

  void audio(const float* stereo, int frames) override {
    std::lock_guard<std::mutex> lock(audioMutex_);
    audioQueue_.insert(audioQueue_.end(), stereo, stereo + static_cast<size_t>(frames) * 2);
    if (audioQueue_.size() > kAudioQueueMax) {  // FFmpeg not reading: bounded, oldest goes
      discarded_ += (audioQueue_.size() - kAudioQueueMax) / 2;
      audioQueue_.erase(audioQueue_.begin(), audioQueue_.begin() + static_cast<long long>(audioQueue_.size() - kAudioQueueMax));
    }
    audioCv_.notify_one();
  }

  std::string problem() override {
    // A full FFmpeg pipe can block its pacer independently of frame
    // ingestion. Never infer delivery from the shared-memory reader.
    {
      std::lock_guard<std::mutex> processLock(processMutex_);
      const auto mark = writeProgress_.load();
      if (process_ && mark && GetTickCount64() - mark >= 10000) {
        connected_ = false;
        writeProgress_ = 0;
        TerminateProcess(process_, ERROR_TIMEOUT);
        setProblem("SRT video write stalled. Check the receiver. Retrying.");
      }
    }
    std::lock_guard<std::mutex> lock(stateMutex_);
    return problem_;
  }
  bool connected() override { return connected_.load(); }
  std::uint64_t audioDiscarded() const override { return discarded_.load(); }
  std::string encoder() const override {
    if (!connected_) return {};
    return usingNvenc_ ? "nvenc" : "libx264";
  }

 private:
  std::vector<std::wstring> argv(bool nvenc, const std::wstring& audioPipe) const {
    std::vector<std::wstring> a = {L"-hide_banner", L"-nostats", L"-loglevel", L"info",
                                   L"-fflags", L"nobuffer",
                                   L"-f", L"rawvideo", L"-pix_fmt", L"nv12", L"-s", L"1920x1080",
                                   L"-framerate", std::to_wstring(fps_),
                                   L"-i", L"pipe:0",
                                   L"-f", L"f32le", L"-ar", L"48000", L"-ac", L"2", L"-i", audioPipe,
                                   L"-map", L"0:v", L"-map", L"1:a",
                                   // Zoom delivers full range; broadcast receivers expect studio range.
                                   L"-vf", L"scale=in_range=full:out_range=tv,format=yuv420p"};
    if (nvenc) {
      for (const auto* s : {L"-c:v", L"h264_nvenc", L"-preset", L"p1", L"-tune", L"ll", L"-zerolatency", L"1",
                            L"-rc", L"cbr", L"-b:v", L"8M", L"-maxrate", L"8M", L"-bufsize", L"1M"})
        a.emplace_back(s);
    } else {
      for (const auto* s : {L"-c:v", L"libx264", L"-preset", L"ultrafast", L"-tune", L"zerolatency",
                            L"-b:v", L"8M", L"-maxrate", L"8M", L"-bufsize", L"1M"})
        a.emplace_back(s);
    }
    a.push_back(L"-g");
    a.push_back(std::to_wstring(fps_));  // a keyframe each second
    for (const auto* s : {L"-bf", L"0", L"-c:a", L"aac", L"-b:a", L"192k",
                          L"-ar", L"48000", L"-f", L"mpegts"})
      a.emplace_back(s);
    a.push_back(widen(srtUrl(settings_, slot_, false)));
    return a;
  }

  static std::wstring quote(const std::wstring& s) {
    if (s.find_first_of(L" \t\"&?") == std::wstring::npos) return s;
    std::wstring out = L"\"";
    for (const wchar_t c : s) {
      if (c == L'"') out += L'\\';
      out += c;
    }
    return out + L"\"";
  }

  void setProblem(const std::string& p) {
    std::lock_guard<std::mutex> lock(stateMutex_);
    problem_ = p;
  }

  void killProcess() {
    std::lock_guard<std::mutex> lock(processMutex_);
    if (process_) TerminateProcess(process_, 1);
  }

  void supervise() {
    bool nvenc = !settings_.software;
    int attempt = 0;
    while (running_.load()) {
      ++attempt;
      const auto outcome = runOnce(nvenc, attempt);
      if (!running_.load()) break;
      if (outcome == Outcome::EncoderMissing && nvenc) { nvenc = false; continue; }
      // Pro not listening / connection lost: retry in 3 s, stated in health.
      for (int i = 0; i < 30 && running_.load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
  }

  enum class Outcome { Exited, EncoderMissing };

  Outcome runOnce(bool nvenc, int attempt) {
    connected_ = false;
    usingNvenc_ = nvenc;
    if (attempt > 1) {
      // A restarted pacer begins with the latest picture. Do not pair it
      // with speech buffered during a previous receiver outage.
      std::lock_guard<std::mutex> lock(audioMutex_);
      discarded_ += audioQueue_.size() / 2;
      audioQueue_.clear();
    }
    const std::wstring audioPipe = L"\\\\.\\pipe\\corevideo-edge-srt-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                                   std::to_wstring(slot_) + L"-" + std::to_wstring(attempt);
    HANDLE audio = CreateNamedPipeW(audioPipe.c_str(), PIPE_ACCESS_OUTBOUND | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                    PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 1 << 20,
                                    1 << 20, 0, nullptr);
    if (audio == INVALID_HANDLE_VALUE) {
      setProblem("Could not create the SRT feed's audio pipe.");
      return Outcome::Exited;
    }
    // Up to 8 slots launch FFmpeg at once. Every pipe is created
    // NON-inheritable and only this child's two ends are passed, through an
    // explicit handle list: otherwise one slot's FFmpeg inherits another
    // slot's pipe ends, the other slot never sees EOF / broken pipe, and a
    // reconfigure deadlocks the node (review 2026-11-09).
    HANDLE videoRead = nullptr, videoWrite = nullptr, logRead = nullptr, logWrite = nullptr;
    PROCESS_INFORMATION pi{};
    BOOL started = FALSE;
    {
      static std::mutex launchMutex;
      std::lock_guard<std::mutex> launch(launchMutex);
      if (CreatePipe(&videoRead, &videoWrite, nullptr, 8 << 20) && CreatePipe(&logRead, &logWrite, nullptr, 0) &&
          SetHandleInformation(videoRead, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) &&
          SetHandleInformation(logWrite, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT)) {
        std::wstring cmd = quote(ffmpeg_.wstring());
        for (const auto& a : argv(nvenc, audioPipe)) cmd += L" " + quote(a);
        HANDLE inherit[2] = {videoRead, logWrite};
        SIZE_T attrSize = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
        std::vector<unsigned char> attrBuffer(attrSize);
        auto* attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrBuffer.data());
        if (InitializeProcThreadAttributeList(attrs, 1, 0, &attrSize) &&
            UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, sizeof(inherit), nullptr,
                                      nullptr)) {
          STARTUPINFOEXW si{};
          si.StartupInfo.cb = sizeof(si);
          si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
          si.StartupInfo.hStdInput = videoRead;
          si.StartupInfo.hStdOutput = logWrite;
          si.StartupInfo.hStdError = logWrite;
          si.lpAttributeList = attrs;
          // Keep meeting credentials and FFmpeg debug/report settings out
          // of the relay process. Use the resolved binary as the application.
          std::wstring env;
          for (const auto* name : {L"SystemRoot", L"TEMP", L"TMP"}) {
            if (const auto* value = _wgetenv(name)) {
              env += std::wstring(name) + L"=" + value;
              env.push_back(0);
            }
          }
          env.push_back(0);
          started = CreateProcessW(ffmpeg_.c_str(), cmd.data(), nullptr, nullptr, TRUE,
                                   CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT,
                                   env.data(), ffmpeg_.parent_path().c_str(), &si.StartupInfo, &pi);
          DeleteProcThreadAttributeList(attrs);
        }
      }
      if (videoRead) CloseHandle(videoRead);
      if (logWrite) CloseHandle(logWrite);
    }
    if (!started) {
      setProblem("Could not start FFmpeg for the SRT feed.");
      if (videoWrite) CloseHandle(videoWrite);
      if (logRead) CloseHandle(logRead);
      CloseHandle(audio);
      return Outcome::Exited;
    }
    CloseHandle(pi.hThread);
    {
      std::lock_guard<std::mutex> lock(processMutex_);
      process_ = pi.hProcess;
      writeProgress_ = GetTickCount64();
    }
    std::atomic<bool> alive{true};
    std::atomic<bool> encoderMissing{false};

    std::thread log([&] {
      std::string line;
      char buf[1024];
      DWORD n = 0;
      while (ReadFile(logRead, buf, sizeof(buf), &n, nullptr) && n > 0) {
        for (DWORD i = 0; i < n; ++i) {
          if (buf[i] == '\n' || buf[i] == '\r') {
            if (line.empty()) continue;
            if (line.find("Output #0") != std::string::npos) {
              connected_ = true;
              setProblem({});
            }
            // Any NVENC failure falls back to x264: missing driver, no device,
            // and the common consumer-GPU one, out of encode sessions
            // ("OpenEncodeSessionEx failed: out of memory") once the ISOs
            // already hold several (review 2026-11-09).
            if ((line.find("nvenc") != std::string::npos || line.find("OpenEncodeSessionEx") != std::string::npos) &&
                (line.find("Cannot load") != std::string::npos || line.find("No capable devices") != std::string::npos ||
                 line.find("Unknown encoder") != std::string::npos || line.find("not found") != std::string::npos ||
                 line.find("failed") != std::string::npos || line.find("rror") != std::string::npos))
              encoderMissing = true;
            if (line.find("Error while opening encoder") != std::string::npos ||
                line.find("Error initializing output stream") != std::string::npos)
              encoderMissing = true;
            const bool mentionsSrt = line.find("srt://") != std::string::npos;
            if (line.find("Connection setup failure") != std::string::npos ||
                line.find("connection timed out") != std::string::npos ||
                line.find("Connection refused") != std::string::npos ||
                (mentionsSrt && line.find("failed") != std::string::npos) ||
                line.find("Error opening output") != std::string::npos) {
              setProblem("Pro is not listening at " + settings_.host + ":" + std::to_string(srtPort(settings_, slot_)) +
                         " (turn on SRT input " + std::to_string(slot_) + " in CoreVideo Pro). Retrying.");
            }
            // Never echo arbitrary tool text into health or logs.
            line.clear();
          } else if (line.size() < 4096) {
            line += buf[i];
          }
        }
      }
    });

    std::thread audioWriter([&] {
      if (!ConnectNamedPipe(audio, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED) return;
      ULONG peer = 0;
      if (!GetNamedPipeClientProcessId(audio, &peer) || peer != pi.dwProcessId) {
        if (alive.load()) killProcess();
        return;
      }
      std::vector<float> chunk;
      while (running_.load() && alive.load()) {
        {
          std::unique_lock<std::mutex> lock(audioMutex_);
          audioCv_.wait_for(lock, std::chrono::milliseconds(50), [&] { return !audioQueue_.empty() || !running_.load(); });
          chunk.assign(audioQueue_.begin(), audioQueue_.end());
          audioQueue_.clear();
        }
        if (chunk.empty()) continue;
        DWORD written = 0;
        if (!WriteFile(audio, chunk.data(), static_cast<DWORD>(chunk.size() * sizeof(float)), &written, nullptr)) break;
      }
    });

    // Video pacer: a constant fps_ (30 or 60, the slot's Routing rate) of the latest picture (repeat when Zoom
    // is slower, newest wins when faster). A guest with their camera off has
    // no frames at all; after 1 s the feed carries black so FFmpeg starts and
    // the guest's audio still reaches Pro (review 2026-11-09).
    std::vector<std::uint8_t> frame;
    const auto launched = std::chrono::steady_clock::now();
    auto next = launched;
    while (running_.load()) {
      if (WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0) break;
      {
        std::lock_guard<std::mutex> lock(frameMutex_);
        if (haveFrame_) frame = latest_;
      }
      if (frame.empty() && std::chrono::steady_clock::now() - launched > std::chrono::seconds(1)) {
        frame.assign(static_cast<size_t>(kW) * kH * 3 / 2, 128);
        std::fill(frame.begin(), frame.begin() + static_cast<long long>(kW) * kH, std::uint8_t{0});  // full-range black
      }
      if (!frame.empty()) {
        DWORD written = 0;
        if (!WriteFile(videoWrite, frame.data(), static_cast<DWORD>(frame.size()), &written, nullptr) ||
            written != frame.size()) break;
        writeProgress_ = GetTickCount64();
      }
      next += std::chrono::microseconds(1'000'000 / fps_);
      std::this_thread::sleep_until(next);
      if (std::chrono::steady_clock::now() - next > std::chrono::seconds(1)) next = std::chrono::steady_clock::now();
    }
    alive = false;
    CloseHandle(videoWrite);
    TerminateProcess(pi.hProcess, 0);
    WaitForSingleObject(pi.hProcess, 5000);
    {
      std::lock_guard<std::mutex> lock(processMutex_);
      process_ = nullptr;
    }
    CloseHandle(pi.hProcess);
    // Unblock a ConnectNamedPipe that never got a client.
    HANDLE poke = CreateFileW(audioPipe.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (poke != INVALID_HANDLE_VALUE) CloseHandle(poke);
    audioCv_.notify_all();
    audioWriter.join();
    CloseHandle(audio);
    log.join();
    CloseHandle(logRead);
    connected_ = false;
    if (running_.load()) {
      std::lock_guard<std::mutex> lock(stateMutex_);
      if (problem_.empty()) problem_ = "The SRT feed stopped. Retrying.";
      core::nativeLogf("[feeds] srt slot %d: %s\n", slot_, problem_.c_str());
    }
    return encoderMissing.load() ? Outcome::EncoderMissing : Outcome::Exited;
  }

  SrtSettings settings_;
  int slot_;
  int fps_;
  std::filesystem::path ffmpeg_;
  std::atomic<bool> running_{true};
  std::atomic<bool> connected_{false};
  std::atomic<std::uint64_t> writeProgress_{0};
  std::atomic<bool> usingNvenc_{false};
  std::atomic<std::uint64_t> discarded_{0};
  std::thread supervisor_;
  std::mutex processMutex_;
  HANDLE process_ = nullptr;
  std::mutex stateMutex_;
  std::string problem_;
  std::mutex frameMutex_;
  FastConform conform_;
  std::vector<std::uint8_t> latest_;
  bool haveFrame_ = false;
  std::mutex audioMutex_;
  std::condition_variable audioCv_;
  std::vector<float> audioQueue_;
};

}  // namespace

std::unique_ptr<FeedSink> makeSrtFeedSink(const SrtSettings& settings, int slot, int fps) {
  return std::make_unique<SrtSink>(settings, slot, fps);
}

#else

namespace {
class UnsupportedSrtSink final : public FeedSink {
 public:
  bool open(std::string& error) override {
    error = "SRT feeds are not built for this platform yet (Windows only in this build).";
    return false;
  }
  void video(const std::uint8_t*, int, int) override {}
  void audio(const float*, int) override {}
};
}  // namespace

std::unique_ptr<FeedSink> makeSrtFeedSink(const SrtSettings&, int, int) { return std::make_unique<UnsupportedSrtSink>(); }

#endif

}  // namespace corevideo::edge
