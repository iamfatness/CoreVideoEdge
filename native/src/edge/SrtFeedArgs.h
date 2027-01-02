#pragma once

// FFmpeg arguments and pacing rules for one SRT feed to CoreVideo Pro.
// Pure so the tests can pin them without FFmpeg or Windows.

#include <cstdint>
#include <string>
#include <vector>

namespace corevideo::edge {

// The relay writes full-range BT.709 NV12 (FastConform) at 1920x1080 on
// stdin and f32le 48 kHz stereo on `audioPipe`.
//
// Colour (Pro #1452): the picture is converted to BT.709 limited range AND
// labelled. Pro's SRT input converts to BGRA with FFmpeg's scaler, which reads
// the stream's colour description and falls back to BT.601 when there is none.
// An unlabelled feed therefore came out with BT.601 colours on every Edge SRT
// guest. `setparams` labels the frames entering the encoder (FFmpeg 8
// negotiates colourspace, so encoder flags alone on an unlabelled pipe are not
// enough); the encoder flags then write the H.264 VUI.
inline std::vector<std::wstring> srtFeedArguments(bool nvenc, int fps, const std::wstring& audioPipe,
                                                  const std::wstring& url) {
  const int rate = fps == 60 ? 60 : 30;
  std::vector<std::wstring> a = {L"-hide_banner", L"-nostats", L"-loglevel", L"info",
                                 L"-fflags", L"nobuffer",
                                 L"-f", L"rawvideo", L"-pix_fmt", L"nv12", L"-s", L"1920x1080",
                                 L"-framerate", std::to_wstring(rate),
                                 L"-i", L"pipe:0",
                                 L"-f", L"f32le", L"-ar", L"48000", L"-ac", L"2", L"-i", audioPipe,
                                 L"-map", L"0:v", L"-map", L"1:a",
                                 L"-vf",
                                 L"scale=in_color_matrix=bt709:out_color_matrix=bt709:in_range=full:out_range=tv,"
                                 L"format=yuv420p,"
                                 L"setparams=range=tv:colorspace=bt709:color_primaries=bt709:color_trc=bt709",
                                 L"-colorspace", L"bt709", L"-color_primaries", L"bt709", L"-color_trc", L"bt709",
                                 L"-color_range", L"tv"};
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
  a.push_back(std::to_wstring(rate));  // a keyframe each second
  for (const auto* s : {L"-bf", L"0", L"-c:a", L"aac", L"-b:a", L"192k", L"-ar", L"48000", L"-f", L"mpegts"})
    a.emplace_back(s);
  a.push_back(url);
  return a;
}

// Video pacing (Pro #1681). FFmpeg stamps video by frame count, audio by
// sample count, so every slot the pacer skips shortens the video timeline
// against the audio for the rest of the feed. A pacer that wakes late writes
// the missed slots as repeats of the latest picture, back to back. Only a
// stall longer than the bound skips slots, and those are counted.
inline constexpr std::int64_t kSrtCatchUpBoundUs = 2'000'000;

struct SrtPacerStep {
  bool resync = false;          // give up on the missed slots and restart the grid at now
  std::uint64_t droppedSlots = 0;
};

inline SrtPacerStep srtPacerStep(std::int64_t lateUs, int fps) {
  SrtPacerStep step;
  if (lateUs <= kSrtCatchUpBoundUs) return step;
  const std::int64_t period = 1'000'000 / (fps == 60 ? 60 : 30);
  step.resync = true;
  step.droppedSlots = static_cast<std::uint64_t>(lateUs / period);
  return step;
}

// Automatic SRT encodes with libx264 while hardware ISO recording is armed
// (issue #14). Consumer GPUs cap encoder sessions: eight NVENC feeds opened
// first left four of eight ISOs on the software encoder, at ~740 MB each
// against ~145 MB in hardware.
inline bool srtKeepsGpuForIsos(bool isoHardware, int armedIsos) { return isoHardware && armedIsos > 0; }

}  // namespace corevideo::edge
