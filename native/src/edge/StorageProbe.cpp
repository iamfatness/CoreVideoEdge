#include "edge/StorageProbe.h"

#include <windows.h>
#include <objbase.h>
#include <algorithm>
#include <chrono>
#include <thread>
#include <vector>

namespace corevideo::edge {
namespace {
struct Scratch {
  HANDLE file = INVALID_HANDLE_VALUE;
  std::filesystem::path created;
  ~Scratch() {
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    // Only remove the empty directory created by this probe. Never sweep.
    if (!created.empty()) RemoveDirectoryW(created.c_str());
  }
};
}

StorageProbe checkStorage(const std::filesystem::path& folder, size_t sources,
                          const IsoWriterSettings& writer, RecordingPlan plan,
                          bool sustained, const std::atomic<bool>& cancel) {
  using namespace std::chrono;
  StorageProbe result;
  result.sustained = sustained;
  auto fail = [&](const char* why) {
    result.disk.refusal = why;
    return result;
  };
  std::error_code ec;
  const auto path = std::filesystem::absolute(folder, ec);
  if (ec || !std::filesystem::is_directory(path, ec))
    return fail("Choose an existing local recording folder for the write check.");
  const auto space = std::filesystem::space(path, ec);
  if (ec) return fail("Could not check free space. Check drive access.");
  result.disk = estimateDisk(space.available, sources, writer, plan);
  if (!result.disk.refusal.empty()) return result;
  if (sustained && !plan.minutes) return fail("Set planned minutes before a sustained check.");
  if (cancel) return fail("Storage check cancelled.");
  GUID guid{};
  wchar_t name[40]{};
  if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, name, 40))
    return fail("Could not allocate a unique probe name.");
  Scratch scratch;
  const auto directory = path / (std::wstring(L".edge-probe-") + name);
  if (!CreateDirectoryW(directory.c_str(), nullptr)) return fail("Cannot create a disposable folder. Check write permissions.");
  scratch.created = directory;
  scratch.file = CreateFileW((directory / L"write.tmp").c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
                             FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_WRITE_THROUGH, nullptr);
  if (scratch.file == INVALID_HANDLE_VALUE) return fail("Cannot create a disposable file. Check write permissions.");
  // 10 batches per second at 125% of aggregate rate. Round up to sectors.
  const auto batch = sustained ? ((result.disk.bytesPerSecond + 32767) / 32768) * 4096 : 4;
  if (batch > 16 * 1024 * 1024) return fail("Requested write rate exceeds the supported range.");
  std::vector<unsigned char> bytes(static_cast<size_t>(batch));
  unsigned seed = 1;
  for (auto& b : bytes) {
    seed = seed * 1664525u + 1013904223u;
    b = static_cast<unsigned char>(seed >> 24);
  }
  const auto begin = steady_clock::now();
  for (int i = 0; i < (sustained ? 300 : 1); ++i) {
    if (cancel) return fail("Storage check cancelled.");
    const auto start = steady_clock::now();
    DWORD n = 0;
    if (!WriteFile(scratch.file, bytes.data(), static_cast<DWORD>(batch), &n, nullptr) || n != batch ||
        !FlushFileBuffers(scratch.file)) return fail("Write or flush failed. Check the recording drive.");
    const auto end = steady_clock::now();
    result.written += n;
    result.worstWriteUs = std::max<std::uint64_t>(result.worstWriteUs, duration_cast<microseconds>(end - start).count());
    if (sustained) {
      const auto due = begin + (i + 1) * 100ms;
      if (end > due) ++result.missed;
      std::this_thread::sleep_until(due);
    }
  }
  result.elapsedMs = duration_cast<milliseconds>(steady_clock::now() - begin).count();
  if (!CloseHandle(scratch.file)) return fail("Could not close the disposable probe.");
  scratch.file = INVALID_HANDLE_VALUE;
  const auto after = std::filesystem::space(path, ec);
  if (ec) return fail("Cannot recheck free space after writing.");
  result.disk = estimateDisk(after.available, sources, writer, plan);
  if (sustained && (result.missed || result.written * 800 < result.disk.bytesPerSecond * result.elapsedMs))
    return fail("Sustained write target missed. Check for competing writers or choose another drive.");
  return result;
}
}  // namespace corevideo::edge
