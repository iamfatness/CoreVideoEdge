#include "TestHarness.h"
#include "edge/MediaTools.h"
#include <filesystem>

using namespace corevideo::edge;

TEST(MediaTools, NeitherAStreamHeaderNorOneTrackIsVerification) {
  MediaResult result;
  EXPECT_FALSE(result.verified());
  result.tracks.push_back({0, "video", "h264", 250000, 8, true});
  EXPECT_FALSE(result.verified());
  result.tracks.push_back({1, "audio", "aac", -1, 0, false});
  EXPECT_FALSE(result.verified());
  result.tracks.back() = {1, "audio", "aac", 256000, 12, true};
  EXPECT_TRUE(result.verified());
  EXPECT_TRUE(result.matches(result));
  auto shorter = result;
  shorter.tracks.front().frames--;
  EXPECT_FALSE(shorter.matches(result));
  shorter = result;
  shorter.tracks.back().endpointUs = 500;
  EXPECT_FALSE(shorter.matches(result));
  result.tracks.push_back({2, "audio", "aac", 2000, 1, false});
  EXPECT_FALSE(result.verified());
}

TEST(MediaTools, DurationUsesFirstPresentationTimeAndOmitsUnknownMeasurements) {
  MediaResult result;
  result.tracks.push_back({0, "video", "h264", 900000, 12, true});
  result.tracks.back().startUs = 500000;
  result.tracks.push_back({1, "audio", "aac", -1, 0, false});
  const auto summary = result.summary();
  const auto& tracks = summary.get("tracks")->asArray();
  EXPECT_EQ(tracks.front().getNumber("startUs"), 500000);
  EXPECT_EQ(tracks.front().getNumber("durationUs"), 400000);
  EXPECT_EQ(tracks.front().getNumber("endpointUs"), 900000);
  EXPECT_FALSE(tracks.back().get("durationUs"));
}

TEST(MediaTools, PartialDecodeReportsTheReasonAndTheObservedPrefix) {
  MediaResult result;
  result.tracks.push_back({0, "video", "h264", 2066998167, 62011, false});
  result.tracks.back().failure = "invalid-output";
  result.tracks.push_back({1, "audio", "aac", 3600021333LL, 168751, true});
  EXPECT_FALSE(result.verified());
  const auto summary = result.summary();
  const auto& tracks = summary.get("tracks")->asArray();
  EXPECT_EQ(tracks.front().getString("failure"), std::string("invalid-output"));
  EXPECT_EQ(tracks.front().getNumber("frames"), 62011);
  EXPECT_EQ(tracks.front().getNumber("endpointUs"), 2066998167);
  EXPECT_FALSE(tracks.back().get("failure"));
}

TEST(MediaTools, MissingOrCancelledToolDoesNotPass) {
  std::atomic<bool> cancelled{false};
  MediaTools tools(cancelled);
  EXPECT_FALSE(tools.available({}));
  EXPECT_FALSE(tools.available(std::filesystem::temp_directory_path() / "not-an-edge-installation"));
  cancelled = true;
  EXPECT_FALSE(tools.decode({}).verified());
  EXPECT_FALSE(tools.remux({}, {}));
}
