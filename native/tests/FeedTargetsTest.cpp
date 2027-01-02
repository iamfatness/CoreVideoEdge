#include "TestHarness.h"

#include "edge/FeedTargets.h"
#include "edge/SrtFeedSink.h"
#include <cstdlib>
#include <fstream>

using namespace corevideo::edge;

TEST(FeedTargets, NdiNamesAreStablePerNodeAndSlot) {
  EXPECT_EQ(ndiFeedName("CoreVideo Edge - EDGE-01", 3), std::string("CoreVideo Edge EDGE-01 S3"));
  EXPECT_EQ(ndiFeedName("Stage Left/2", 1), std::string("CoreVideo Edge Stage Left-2 S1"));
  EXPECT_EQ(ndiFeedName("", 8), std::string("CoreVideo Edge node S8"));
  EXPECT_EQ(ndiFeedName("CoreVideo Edge (validator)", 2), std::string("CoreVideo Edge validator S2"));
}

TEST(FeedTargets, SrtSlotsMapOntoProsListenerPorts) {
  SrtSettings s;
  s.host = "10.0.0.5";
  EXPECT_EQ(srtPort(s, 1), 10000);
  EXPECT_EQ(srtPort(s, 8), 10007);
  EXPECT_EQ(srtUrl(s, 2, false), std::string("srt://10.0.0.5:10001?mode=caller&transtype=live&latency=120000"));
}

TEST(FeedTargets, PassphraseIsValidatedAndNeverShownInState) {
  SrtSettings s;
  s.host = "pro";
  s.passphrase = "short";
  EXPECT_FALSE(validateSrt(s).empty());
  s.passphrase = "has&ampersand#x";
  EXPECT_FALSE(validateSrt(s).empty());  // would break the SRT URL
  s.passphrase = "correct-horse-battery";
  EXPECT_TRUE(validateSrt(s).empty());
  const auto shown = srtUrl(s, 1, true);
  EXPECT_TRUE(shown.find("correct") == std::string::npos);
  EXPECT_TRUE(shown.find("<redacted>") != std::string::npos);
  EXPECT_TRUE(srtUrl(s, 1, false).find("passphrase=correct-horse-battery") != std::string::npos);
}

TEST(FeedTargets, SrtHostIsAnAddressWithoutUrlOptions) {
  SrtSettings settings;
  for (auto host : {"pro.local", "192.0.2.5", "[::1]"}) {
    settings.host = host;
    EXPECT_TRUE(validateSrt(settings).empty());
  }
  for (auto host : {"pro.local:10000", "pro.local?option", "https://example.invalid", "bad host", "user@host"}) {
    settings.host = host;
    EXPECT_FALSE(validateSrt(settings).empty());
  }
  settings.host = "pro";
  settings.basePort = 2147483647;
  EXPECT_FALSE(validateSrt(settings).empty());
}

TEST(FeedTargets, SrtNeedsProsAddress) {
  SrtSettings s;
  EXPECT_FALSE(validateSrt(s).empty());
  FeedMode m;
  EXPECT_TRUE(parseFeedMode("ndi", m) && m == FeedMode::Ndi);
  EXPECT_FALSE(parseFeedMode("rtmp", m));
}

#if defined(_WIN32)
TEST(FeedTargets, ExplicitFfmpegFolderCannotFallBackToAnotherTool) {
  const auto* previous = _wgetenv(L"COREVIDEO_FFMPEG_DIR");
  const std::wstring saved = previous ? previous : L"";
  const auto dir = std::filesystem::current_path() / L"relay-tool-fixture";
  const auto file = dir / L"ffmpeg.exe";
  if (!std::filesystem::create_directory(dir)) { EXPECT_TRUE(false); return; }
  std::ofstream(file) << "fixture";
  _wputenv_s(L"COREVIDEO_FFMPEG_DIR", L"relay-tool-fixture");
  const bool refusedRelative = findFfmpeg().empty();
  _wputenv_s(L"COREVIDEO_FFMPEG_DIR", dir.c_str());
  const bool acceptedAbsolute = findFfmpeg() == std::filesystem::canonical(file);
  std::filesystem::remove(file);
  const bool refusedMissing = findFfmpeg().empty();
  _wputenv_s(L"COREVIDEO_FFMPEG_DIR", saved.c_str());
  std::filesystem::remove(dir);
  EXPECT_TRUE(refusedRelative);
  EXPECT_TRUE(acceptedAbsolute);
  EXPECT_TRUE(refusedMissing);
}
#endif

#include "edge/SrtFeedArgs.h"

namespace {
bool hasPair(const std::vector<std::wstring>& a, const wchar_t* flag, const wchar_t* value) {
  for (size_t i = 0; i + 1 < a.size(); ++i)
    if (a[i] == flag && a[i + 1] == value) return true;
  return false;
}
}  // namespace

TEST(SrtFeedArgs, PictureIsBt709LimitedAndLabelled) {
  for (const bool nvenc : {true, false}) {
    const auto a = srtFeedArguments(nvenc, 30, L"audio-pipe", L"srt://pro:10000");
    std::wstring vf;
    for (size_t i = 0; i + 1 < a.size(); ++i)
      if (a[i] == L"-vf") vf = a[i + 1];
    // Pinned matrix both sides (swscale defaults to BT.601), studio range out,
    // and the frames labelled before the encoder sees them (Pro #1452).
    EXPECT_TRUE(vf.find(L"in_color_matrix=bt709") != std::wstring::npos);
    EXPECT_TRUE(vf.find(L"out_color_matrix=bt709") != std::wstring::npos);
    EXPECT_TRUE(vf.find(L"in_range=full") != std::wstring::npos);
    EXPECT_TRUE(vf.find(L"out_range=tv") != std::wstring::npos);
    EXPECT_TRUE(vf.find(L"setparams=range=tv:colorspace=bt709:color_primaries=bt709:color_trc=bt709") !=
                std::wstring::npos);
    EXPECT_TRUE(hasPair(a, L"-colorspace", L"bt709"));
    EXPECT_TRUE(hasPair(a, L"-color_primaries", L"bt709"));
    EXPECT_TRUE(hasPair(a, L"-color_trc", L"bt709"));
    EXPECT_TRUE(hasPair(a, L"-color_range", L"tv"));
    EXPECT_TRUE(hasPair(a, L"-c:v", nvenc ? L"h264_nvenc" : L"libx264"));
    EXPECT_TRUE(hasPair(a, L"-bf", L"0"));
    EXPECT_EQ(a.back(), std::wstring(L"srt://pro:10000"));
  }
}

TEST(SrtFeedArgs, RateIsThirtyOrSixtyWithAKeyframeEachSecond) {
  const auto sixty = srtFeedArguments(true, 60, L"p", L"u");
  EXPECT_TRUE(hasPair(sixty, L"-framerate", L"60"));
  EXPECT_TRUE(hasPair(sixty, L"-g", L"60"));
  const auto other = srtFeedArguments(true, 25, L"p", L"u");
  EXPECT_TRUE(hasPair(other, L"-framerate", L"30"));
  EXPECT_TRUE(hasPair(other, L"-g", L"30"));
}

TEST(SrtFeedArgs, AutomaticSrtKeepsTheGpuWhileHardwareIsosAreArmed) {
  EXPECT_TRUE(srtKeepsGpuForIsos(true, 1));
  EXPECT_TRUE(srtKeepsGpuForIsos(true, 8));
  EXPECT_FALSE(srtKeepsGpuForIsos(true, 0));   // nothing to record: NVENC stays available
  EXPECT_FALSE(srtKeepsGpuForIsos(false, 8));  // software ISOs need no GPU sessions
}

TEST(SrtFeedArgs, PacerCatchesUpTwoSecondsAndCountsLongerStalls) {
  // Within the bound: no resync, the missed slots are written as repeats.
  EXPECT_FALSE(srtPacerStep(0, 30).resync);
  EXPECT_FALSE(srtPacerStep(1'500'000, 30).resync);  // the old 1 s reset skipped these
  EXPECT_FALSE(srtPacerStep(kSrtCatchUpBoundUs, 60).resync);
  // Beyond it: resync and count every slot that will never be written.
  const auto thirty = srtPacerStep(3'000'000, 30);
  EXPECT_TRUE(thirty.resync);
  EXPECT_EQ(thirty.droppedSlots, 90u);
  const auto sixty = srtPacerStep(2'500'000, 60);
  EXPECT_TRUE(sixty.resync);
  EXPECT_EQ(sixty.droppedSlots, 150u);
}
