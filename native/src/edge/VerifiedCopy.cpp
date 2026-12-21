#include "edge/VerifiedCopy.h"
#include "edge/RecoveryCatalog.h"

#ifdef EDGE_STALL_LAB
#include "Stall.h"
#endif
#include <windows.h>
#include <bcrypt.h>
#include <winioctl.h>
#include <cstring>
#include <optional>
#include <vector>

namespace corevideo::edge {
namespace fs = std::filesystem;
namespace {
struct File {
  HANDLE h = INVALID_HANDLE_VALUE;
  bool temporary = false;
  File() = default;
  File(const File&) = delete;
  File& operator=(const File&) = delete;
  ~File() {
    if (h == INVALID_HANDLE_VALUE) return;
    if (temporary) {
      FILE_DISPOSITION_INFO disposition{TRUE};
      SetFileInformationByHandle(h, FileDispositionInfo, &disposition, sizeof(disposition));
    }
    CloseHandle(h);
  }
  bool read(const fs::path& path, bool singleLink) {
    h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                    FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    BY_HANDLE_FILE_INFORMATION info{};
    return h != INVALID_HANDLE_VALUE && localTakePath(path) && GetFileInformationByHandle(h, &info) &&
           !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && (!singleLink || info.nNumberOfLinks == 1);
  }
  bool create(const fs::path& target) {
    GUID guid{};
    wchar_t name[40]{};
    if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, name, 40)) return false;
    const auto path = target.parent_path() / (std::wstring(name) + L".partial");
    h = CreateFileW(path.c_str(), GENERIC_WRITE | DELETE | GENERIC_READ, 0,
                    nullptr, CREATE_NEW, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    temporary = h != INVALID_HANDLE_VALUE;
    return temporary;
  }
  bool publish(const fs::path& target) {
    const auto length = static_cast<DWORD>(target.native().size() * sizeof(wchar_t));
    std::vector<unsigned char> data(sizeof(FILE_RENAME_INFO) + length);
    auto* info = reinterpret_cast<FILE_RENAME_INFO*>(data.data());
    info->ReplaceIfExists = FALSE;
    info->FileNameLength = length;
    std::memcpy(info->FileName, target.c_str(), length);
    if (!SetFileInformationByHandle(h, FileRenameInfo, info, static_cast<DWORD>(data.size()))) return false;
    temporary = false;
    return true;
  }
};

struct Hash {
  BCRYPT_ALG_HANDLE algorithm = nullptr;
  BCRYPT_HASH_HANDLE hash = nullptr;
  ~Hash() {
    if (hash) BCryptDestroyHash(hash);
    if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
  }
  std::string run(HANDLE input, const std::atomic<bool>& cancel, HANDLE output = INVALID_HANDLE_VALUE) {
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0 ||
        BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) < 0 ||
        !SetFilePointerEx(input, {}, nullptr, FILE_BEGIN)) return {};
    std::vector<unsigned char> block(1024 * 1024);
    while (!cancel) {
      DWORD n = 0, written = 0;
      if (!ReadFile(input, block.data(), static_cast<DWORD>(block.size()), &n, nullptr)) return {};
      if (!n) break;
      if (BCryptHashData(hash, block.data(), n, 0) < 0) return {};
      if (output != INVALID_HANDLE_VALUE &&
          (!WriteFile(output, block.data(), n, &written, nullptr) || written != n)) return {};
    }
    unsigned char digest[32];
    if (cancel || BCryptFinishHash(hash, digest, sizeof(digest), 0) < 0) return {};
    std::string value;
    constexpr auto hex = "0123456789abcdef";
    for (auto b : digest) { value += hex[b >> 4]; value += hex[b & 15]; }
    return value;
  }
};

std::optional<DWORD> disk(const fs::path& path) {
  File volume;
  const auto device = std::wstring(L"\\\\.\\") + path.root_name().native();
  volume.h = CreateFileW(device.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
  VOLUME_DISK_EXTENTS extents{};
  DWORD count = 0;
  if (volume.h == INVALID_HANDLE_VALUE ||
      !DeviceIoControl(volume.h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, nullptr, 0, &extents, sizeof(extents),
                       &count, nullptr) || extents.NumberOfDiskExtents != 1) return {};
  return extents.Extents[0].DiskNumber;
}
}  // namespace

std::string compareDisks(const fs::path& source, const fs::path& destination) {
  auto a = disk(source), b = disk(destination);
  if (!a || !b) return "unknown";
  return *a == *b ? "shared" : "distinct";
}

CopyResult verifiedCopy(const fs::path& source, const fs::path& target, const std::atomic<bool>& cancel) {
  File input, output;
  if (cancel) return {"cancelled", {}};
  if (!input.read(source, false)) return {"read-failed", {}};
  const bool existing = fs::exists(target);
  if (!(existing ? output.read(target, true) : output.create(target))) return {"destination-unavailable", {}};
  auto original = Hash{}.run(input.h, cancel, existing ? INVALID_HANDLE_VALUE : output.h);
  if (original.empty() || (!existing && !FlushFileBuffers(output.h)))
    return {cancel ? "cancelled" : "copy-failed", {}};
#ifdef EDGE_STALL_LAB
  if (!existing) lab::block("backup-readback", 2);
#endif
  auto reread = Hash{}.run(output.h, cancel);
  if (cancel) return {"cancelled", {}};
  if (reread.empty() || original != reread) return {"hash-mismatch", original};
  if (!existing && !output.publish(target)) return {"publish-failed", original};
  return {"verified", original};
}

bool publishReport(const fs::path& target, const std::string& bytes, const std::atomic<bool>& cancel) {
  if (cancel || bytes.empty() || bytes.size() > 4 * 1024 * 1024) return false;
  File output;
  DWORD n = 0;
  if (fs::exists(target)) {
    std::string prior(bytes.size() + 1, '\0');
    return output.read(target, true) && ReadFile(output.h, prior.data(), static_cast<DWORD>(prior.size()), &n, nullptr) &&
           n == bytes.size() && !prior.compare(0, n, bytes);
  }
  if (!output.create(target) || !WriteFile(output.h, bytes.data(), static_cast<DWORD>(bytes.size()), &n, nullptr) ||
      n != bytes.size() || !FlushFileBuffers(output.h)) return false;
  return !cancel && output.publish(target);
}
}  // namespace corevideo::edge
