#include "TestHarness.h"

#include "edge/IsoWriteQueue.h"

#include <atomic>
#include <thread>

using namespace corevideo::edge;

TEST(IsoWriteQueue, DepthIsOneSecondPlusOneAtTheCaptureRate) {
  EXPECT_EQ(isoWriteQueueDepth(30), 31);
  EXPECT_EQ(isoWriteQueueDepth(60), 61);
  EXPECT_EQ(isoWriteQueueDepth(0), 31);
}

TEST(IsoWriteQueue, KeepsOrderAcrossKinds) {
  IsoWriteQueue q(4, 48000);
  q.pushSilence(480);
  EXPECT_TRUE(q.pushVideo(std::vector<std::uint8_t>(8, 1), 100));
  EXPECT_TRUE(q.pushAudio(std::vector<float>(960, 0.5f), 480, 200));
  q.pushHeld(300);
  q.close();
  bool finished = false;
  const IsoWriteOp::Kind expected[] = {IsoWriteOp::Kind::Silence, IsoWriteOp::Kind::Video, IsoWriteOp::Kind::Audio,
                                       IsoWriteOp::Kind::Held};
  for (const auto kind : expected) {
    auto op = q.pop(std::chrono::milliseconds(0), finished);
    ASSERT_TRUE(op.has_value());
    EXPECT_TRUE(op->kind == kind);
  }
  EXPECT_FALSE(q.pop(std::chrono::milliseconds(0), finished).has_value());
  EXPECT_TRUE(finished);
}

TEST(IsoWriteQueue, RefusesPicturesPastTheDepthAndRecordsThePeak) {
  IsoWriteQueue q(3, 48000);
  for (int i = 0; i < 3; ++i) EXPECT_TRUE(q.pushVideo({}, i));
  EXPECT_FALSE(q.pushVideo({}, 3));  // full: the caller counts it dropped
  q.pushHeld(4);                     // held repeats and silence carry no picture
  q.pushSilence(100);
  EXPECT_EQ(q.videoQueued(), 3);
  bool finished = false;
  (void)q.pop(std::chrono::milliseconds(0), finished);
  EXPECT_TRUE(q.pushVideo({}, 5));   // room again once the writer took one
  EXPECT_EQ(q.videoPeak(), 3);
}

TEST(IsoWriteQueue, AudioOverTheCapKeepsItsLengthAsSilence) {
  IsoWriteQueue q(2, 1000);
  EXPECT_TRUE(q.pushAudio(std::vector<float>(1600), 800, 0));
  EXPECT_FALSE(q.pushAudio(std::vector<float>(800), 400, 0));  // 1200 > 1000
  bool finished = false;
  auto first = q.pop(std::chrono::milliseconds(0), finished);
  auto second = q.pop(std::chrono::milliseconds(0), finished);
  ASSERT_TRUE(first.has_value() && second.has_value());
  EXPECT_TRUE(first->kind == IsoWriteOp::Kind::Audio);
  EXPECT_TRUE(second->kind == IsoWriteOp::Kind::Silence);
  EXPECT_EQ(second->frames, 400);
  EXPECT_TRUE(second->stereo.empty());
  // The writer took the audio: the cap is free again.
  EXPECT_TRUE(q.pushAudio(std::vector<float>(1600), 800, 0));
}

TEST(IsoWriteQueue, ClosedQueueDeliversWhatWasQueuedThenFinishes) {
  IsoWriteQueue q(4, 48000);
  EXPECT_TRUE(q.pushVideo({}, 1));
  q.close();
  EXPECT_FALSE(q.pushVideo({}, 2));  // nothing after close
  bool finished = false;
  EXPECT_TRUE(q.pop(std::chrono::milliseconds(0), finished).has_value());
  EXPECT_TRUE(finished);
}

TEST(IsoWriteQueue, ReusesOnlyAFewBuffers) {
  IsoWriteQueue q(8, 48000);
  for (int i = 0; i < 8; ++i) q.returnBuffer(std::vector<std::uint8_t>(16));
  int reused = 0;
  while (!q.takeBuffer().empty()) ++reused;
  EXPECT_EQ(reused, 4);  // memory beyond a few pictures is released after a stall
}

TEST(IsoWriteQueue, ARiderThroughAStalledWriterLosesNothing) {
  // 30 fps for 1.5 s while the writer is blocked for 0.8 s: every picture fits.
  IsoWriteQueue q(isoWriteQueueDepth(30), 4 * 48000);
  std::atomic<bool> release{false};
  std::atomic<int> written{0};
  std::thread writer([&] {
    while (!release.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    bool finished = false;
    while (!finished)
      if (auto op = q.pop(std::chrono::milliseconds(20), finished); op && op->kind == IsoWriteOp::Kind::Video)
        ++written;
  });
  int refused = 0;
  // Time scaled 1:16 (2 ms per 33 ms picture) so the test stays short.
  for (int i = 0; i < 45; ++i) {
    if (!q.pushVideo({}, i)) ++refused;
    if (i == 24) release = true;  // the writer wakes after 0.8 s worth of pictures
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  q.close();
  writer.join();
  EXPECT_EQ(refused, 0);
  EXPECT_EQ(written.load(), 45);
}
