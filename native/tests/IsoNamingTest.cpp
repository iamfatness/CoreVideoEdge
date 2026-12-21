#include "TestHarness.h"

#include "edge/IsoSession.h"
#include "edge/StorageProbe.h"
#include "modules/IsoFrameConform.h"

using namespace corevideo::edge;

TEST(IsoNaming, IsoFileNamesUseTheRosterName) {
  EXPECT_EQ(isoFileName(1, "Dr. Jane O'Neil", "zoom101"), std::string("ISO-01-Dr-Jane-ONeil.mp4"));
  EXPECT_EQ(isoFileName(12, "../../evil\\name", "zoom7"), std::string("ISO-12-evilname.mp4"));
  EXPECT_EQ(isoFileName(3, "", "zoom555"), std::string("ISO-03-zoom555.mp4"));
}

TEST(IsoNaming, SessionFolderIsPrefixAndStamp) {
  EXPECT_EQ(sessionFolderName("Edge 01", "20261108-214100"), std::string("Edge-01-20261108-214100"));
  EXPECT_EQ(sessionFolderName("", "20261108-214100"), std::string("edge-20261108-214100"));
}

TEST(IsoDisk, StorageProbeRequiresAPlanAndHonorsCancellation) {
  const auto root = std::filesystem::temp_directory_path();
  std::atomic<bool> cancel = false;
  auto missing = checkStorage(root, 1, {}, {}, true, cancel);
  EXPECT_FALSE(missing.disk.refusal.empty());
  EXPECT_EQ(missing.written, 0ull);
  cancel = true;
  auto stopped = checkStorage(root, 1, {}, {1}, true, cancel);
  EXPECT_FALSE(stopped.disk.refusal.empty());
  EXPECT_EQ(stopped.written, 0ull);
  cancel = false;
  auto quick = checkStorage(root, 1, {}, {}, false, cancel);
  EXPECT_TRUE(quick.disk.refusal.empty());
  EXPECT_FALSE(quick.sustained);
  EXPECT_EQ(quick.written, 4ull);
}

TEST(IsoDisk, RefusesWhenTenMinutesDoNotFit) {
  IsoWriterSettings writer;  // 18 Mbps + 192 kbps per ISO
  const auto tight = estimateDisk(3ull * 1000 * 1000 * 1000, 6, writer);
  EXPECT_FALSE(tight.refusal.empty());
  const auto roomy = estimateDisk(500ull * 1000 * 1000 * 1000, 6, writer);
  EXPECT_TRUE(roomy.refusal.empty());
  EXPECT_TRUE(roomy.warning.empty());
}

TEST(IsoDisk, WarnsUnderAnHour) {
  IsoWriterSettings writer;
  // 6 ISOs ~ 13.6 MB/s; 30 GB is ~36 minutes.
  const auto d = estimateDisk(30ull * 1000 * 1000 * 1000, 6, writer);
  EXPECT_TRUE(d.refusal.empty());
  EXPECT_FALSE(d.warning.empty());
  EXPECT_TRUE(d.warning.find("36 minutes") != std::string::npos);
  const auto low = estimateDisk(d.bytesPerSecond * 45, 6, writer);
  EXPECT_FALSE(low.refusal.empty());
  EXPECT_TRUE(low.warning.find("less than a minute") != std::string::npos);
}

TEST(IsoSession, DistinguishesFileCompletionFromMediaLoss) {
  IsoSourceHealth h;
  h.state = "finalized";
  EXPECT_FALSE(allIsosFinalized({}));
  EXPECT_FALSE(allIsosFinalized({h}));
  h.bytes = 1024;
  EXPECT_TRUE(allIsosFinalized({h}));
  EXPECT_FALSE(isoMediaWarning(h).empty());
  h.videoFrames = 30;
  EXPECT_TRUE(isoMediaWarning(h).empty());  // A muted guest is normal.
  h.audioLostPackets = 1;
  EXPECT_FALSE(isoMediaWarning(h).empty());
  const auto saved = h;
  h.state = "failed";
  h.warning = "write failed";
  EXPECT_FALSE(allIsosFinalized({saved, h}));
  EXPECT_EQ(isoMediaWarning(h), h.warning);
}

TEST(IsoConform, A360pRampFrameIsScaledIntoTheFullSizeFile) {
  // 640x360 grey frame into the 1920x1080 writer: no bars (same aspect), all
  // luma carried through.
  std::vector<std::uint8_t> i420(640 * 360 * 3 / 2, 128);
  std::fill(i420.begin(), i420.begin() + 640 * 360, 200);
  std::vector<std::uint8_t> nv12;
  corevideo::modules::conformI420ToNv12(i420.data(), 640, 360, 1920, 1080, nv12);
  EXPECT_EQ(nv12.size(), size_t{1920 * 1080 * 3 / 2});
  EXPECT_EQ(static_cast<int>(nv12[0]), 200);
  EXPECT_EQ(static_cast<int>(nv12[1920 * 1080 - 1]), 200);
}

TEST(IsoDisk, TwoHourBoundaryAndOneByteShort) {
  constexpr std::uint64_t required = 165875483648;
  const auto exact = estimateDisk(required, 8, {}, {120, 0});
  EXPECT_EQ(exact.bytesPerSecond, 18192000ull);
  EXPECT_EQ(exact.requiredBytes, required);
  EXPECT_EQ(exact.reserveBytes, 2147483648ull);
  EXPECT_EQ(exact.remainingSeconds, 9000ull);
  EXPECT_TRUE(exact.refusal.empty());
  EXPECT_FALSE(estimateDisk(required - 1, 8, {}, {120, 0}).refusal.empty());
  EXPECT_EQ(estimateDisk(required, 8, {}, {120, 0}, 36384000).remainingSeconds, 4500ull);
  EXPECT_EQ(estimateDisk(required, 8, {}, {120, 0}, 1).remainingSeconds, 9000ull);
}

TEST(IsoDisk, DurationUncheckedAndReserveFloor) {
  const auto basic = estimateDisk(10915200000ull, 8, {});
  EXPECT_TRUE(basic.refusal.empty());
  EXPECT_EQ(basic.requiredBytes, 10915200000ull);
  EXPECT_EQ(basic.remainingSeconds, 481ull);
  const auto reserve = estimateDisk(4000000000ull, 1, {}, {10, 4000000000ull});
  EXPECT_FALSE(reserve.refusal.empty());
  EXPECT_EQ(reserve.remainingSeconds, 0ull);
  EXPECT_EQ(reserve.reserveBytes, 4000000000ull);
  EXPECT_FALSE(reserve.warning.empty());
  IsoWriterSettings fast;
  fast.videoBitrateMbps = 50;
  EXPECT_EQ(estimateDisk(100000000000ull, 8, fast, {10, 0}).reserveBytes, 3011520000ull);
}

TEST(IsoDisk, InvalidAndOverflowingInputsFailClosed) {
  EXPECT_FALSE(estimateDisk(UINT64_MAX, 0, {}).refusal.empty());
  EXPECT_FALSE(estimateDisk(UINT64_MAX, 9, {}).refusal.empty());
  EXPECT_FALSE(estimateDisk(UINT64_MAX, 8, {}, {UINT64_MAX, 1}).refusal.empty());
  EXPECT_FALSE(estimateDisk(UINT64_MAX, 8, {}, {1, UINT64_MAX}).refusal.empty());
  for (const auto* bad : {"-1", "0.01", "1e20", "false", "null"}) {
    auto json = corevideo::rpc::Json::parse(std::string("{\"plannedMinutes\":") + bad + "}");
    ASSERT_TRUE(json);
    EXPECT_FALSE(readPlan(*json).valid);
  }
}
