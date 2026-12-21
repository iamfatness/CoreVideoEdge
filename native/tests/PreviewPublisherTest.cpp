#include "TestHarness.h"

#include "edge/PreviewPublisher.h"

#include <vector>
#include <windows.h>

using corevideo::edge::PreviewPublisher;

namespace {
struct Rgb { int r, g, b; };
Rgb convert(int y, int u, int v) {
  std::vector<std::uint8_t> Y(4 * 4, static_cast<std::uint8_t>(y)), U(2 * 2, static_cast<std::uint8_t>(u)),
      V(2 * 2, static_cast<std::uint8_t>(v));
  std::vector<std::uint8_t> out(16 * 9 * 4);
  PreviewPublisher::i420ToBgraFit(Y.data(), U.data(), V.data(), 4, 4, out.data(), 16, 9);
  const size_t centre = (4 * 16 + 8) * 4;  // row 4, col 8: inside the pillarboxed picture
  return {out[centre + 2], out[centre + 1], out[centre + 0]};
}
bool nearColor(int a, int b) { return a >= b - 3 && a <= b + 3; }
}  // namespace

TEST(PreviewPublisher, RateUsesCompleteIntervalsAcrossMissedPollsAndStalls) {
  corevideo::edge::PreviewRate rate;
  EXPECT_EQ(rate.observe(0, 1), -1);
  EXPECT_EQ(rate.observe(900, 54), -1);
  EXPECT_EQ(rate.observe(1000, 0), -1);
  EXPECT_EQ(rate.observe(1100, 12), 6000);
  EXPECT_EQ(rate.observe(2100, 0), 0);
  EXPECT_EQ(rate.observe(2200, 1), 0);
  EXPECT_EQ(rate.observe(3200, 30), 3000);
}

TEST(PreviewPublisher, RetiresLiveMappingBeforeReusingSlot) {
  namespace fs = std::filesystem;
  const auto dir = fs::temp_directory_path() / ("edge-preview-test-" + std::to_string(GetCurrentProcessId())
      + "-" + std::to_string(GetTickCount64()));
  ASSERT_TRUE(fs::create_directory(dir));
  PreviewPublisher publisher;
  std::string error;
  ASSERT_TRUE(publisher.start(dir, error));
  const auto path = dir / "slot-1.cvp";
  const auto wait = [&](bool present) {
    for (int i = 0; i < 200; ++i) {
      if (publisher.measures().count(1) == static_cast<size_t>(present) && fs::exists(path) == present) return true;
      Sleep(10);
    }
    return false;
  };
  publisher.setSlots("test-", {{1, "preview-test", 41}});
  ASSERT_TRUE(wait(true));
  HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, 0, nullptr);
  ASSERT_TRUE(file != INVALID_HANDLE_VALUE);
  HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
  CloseHandle(file);
  ASSERT_TRUE(mapping);
  const auto* header = static_cast<const volatile DWORD*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 64));
  CloseHandle(mapping);
  ASSERT_TRUE(header);
  EXPECT_EQ(header[11], 41u);
  publisher.setSlots("test-", {});
  EXPECT_TRUE(wait(false));
  publisher.setSlots("test-", {{1, "preview-test", 42}});
  EXPECT_TRUE(wait(true));
  EXPECT_EQ(header[0], 0u);
  EXPECT_EQ(header[11], 0u);
  UnmapViewOfFile(const_cast<const DWORD*>(header));
  publisher.stop();
  EXPECT_FALSE(fs::exists(dir));
}

TEST(PreviewPublisher, FullRangeBt709ColoursConvert) {
  const auto white = convert(255, 128, 128);
  EXPECT_TRUE(nearColor(white.r, 255) && nearColor(white.g, 255) && nearColor(white.b, 255));
  const auto black = convert(0, 128, 128);
  EXPECT_TRUE(nearColor(black.r, 0) && nearColor(black.g, 0) && nearColor(black.b, 0));
  // BT.709 full-range red: Y = 54, Cb = 99, Cr = 255.
  const auto red = convert(54, 99, 255);
  EXPECT_TRUE(red.r >= 250 && red.g <= 6 && red.b <= 6);
}

TEST(PreviewPublisher, A43SourceIsPillarboxedNotStretched) {
  std::vector<std::uint8_t> Y(4 * 3, 255), U(2, 128), V(2, 128);  // 4:3 white
  std::vector<std::uint8_t> out(16 * 9 * 4);
  PreviewPublisher::i420ToBgraFit(Y.data(), U.data(), V.data(), 4, 3, out.data(), 16, 9);
  EXPECT_EQ(out[(4 * 16 + 0) * 4], std::uint8_t{0});    // left bar black
  EXPECT_EQ(out[(4 * 16 + 8) * 4], std::uint8_t{255});  // picture white
  EXPECT_EQ(out[(4 * 16 + 0) * 4 + 3], std::uint8_t{255});  // opaque
}
