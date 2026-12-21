#include "TestHarness.h"
#include "edge/TakeLifecycle.h"

using namespace corevideo::edge;

namespace {
constexpr auto pairMask = TakeLifecycle::bit(1) | TakeLifecycle::bit(8);
TakeLifecycle recording() {
  TakeLifecycle t;
  EXPECT_TRUE(t.open("take", pairMask, 10));
  EXPECT_TRUE(t.writer(t.key(), 8, WriterEvent::Ready));
  EXPECT_TRUE(t.writer(t.key(), 1, WriterEvent::Ready));
  EXPECT_TRUE(t.begin(t.key(), 20));
  return t;
}
}  // namespace

TEST(TakeLifecycle, RejectsPartialBarrierAndDuplicateStart) {
  TakeLifecycle t;
  EXPECT_FALSE(t.open("empty", 0, 1));
  EXPECT_FALSE(t.open("unknown", 256, 1));
  ASSERT_TRUE(t.open("first", pairMask, 1));
  const auto key = t.key();
  EXPECT_FALSE(t.open("second", pairMask, 2));
  EXPECT_FALSE(t.writer(key, 2, WriterEvent::Ready));
  EXPECT_TRUE(t.writer(key, 1, WriterEvent::Ready));
  EXPECT_FALSE(t.writer(key, 1, WriterEvent::Ready));
  EXPECT_FALSE(t.begin(key, 3));
  EXPECT_TRUE(t.writer(key, 8, WriterEvent::Ready));
  EXPECT_FALSE(t.begin(key, 0));
  EXPECT_TRUE(t.begin(key, 4));
  EXPECT_FALSE(t.begin(key, 5));
  EXPECT_EQ(t.epoch(), 4);
  EXPECT_FALSE(t.writer(key, 1, WriterEvent::Finalized));
}

TEST(TakeLifecycle, CancelDuringOpenRejectsLateSuccess) {
  for (auto reason : {StopCause::Operator, StopCause::ParentGone, StopCause::Quit, StopCause::Leave,
                      StopCause::RoutingChanged, StopCause::EngineLost}) {
    TakeLifecycle t;
    ASSERT_TRUE(t.open("a", pairMask, 0));
    EXPECT_EQ(t.stop(reason, 5), StopAction::CancelOpen);
    EXPECT_FALSE(t.writer(t.key(), 8, WriterEvent::Ready));
    EXPECT_FALSE(t.begin(t.key(), 6));
    EXPECT_TRUE(t.finish(t.key(), true, true));
    EXPECT_EQ(t.phase(), TakePhase::Incomplete);
    EXPECT_FALSE(t.busy());
  }
}

TEST(TakeLifecycle, DuplicateStopsShareOneTimestampEvenOnControlLoss) {
  for (auto reason : {StopCause::Operator, StopCause::ParentGone, StopCause::EngineLost}) {
    auto t = recording();
    EXPECT_EQ(t.stop(reason, 100), StopAction::Drain);
    EXPECT_EQ(t.stop(StopCause::Quit, 200), StopAction::AwaitExisting);
    EXPECT_EQ(t.stopAt(), 100);
    EXPECT_EQ(t.reason(), reason);
    EXPECT_TRUE(t.writer(t.key(), 8, WriterEvent::Finalized));
    EXPECT_FALSE(t.open("early", pairMask, 201));
    EXPECT_TRUE(t.writer(t.key(), 1, WriterEvent::Finalized));
    EXPECT_TRUE(t.finish(t.key(), true, true));
    EXPECT_EQ(t.phase(), TakePhase::Closed);
    EXPECT_EQ(t.stop(reason, 202), StopAction::None);
  }
}

TEST(TakeLifecycle, FailedSlotIsStickyAndAllFailedRequiresStop) {
  auto t = recording();
  ASSERT_TRUE(t.writer(t.key(), 1, WriterEvent::Failed));
  EXPECT_FALSE(t.needsStop());
  EXPECT_TRUE(t.writer(t.key(), 8, WriterEvent::Failed));
  EXPECT_TRUE(t.needsStop());
  EXPECT_EQ(t.stop(StopCause::AllFailed, 70), StopAction::Drain);
  EXPECT_FALSE(t.writer(t.key(), 1, WriterEvent::Finalized));
  EXPECT_TRUE(t.finish(t.key(), true, true));
  EXPECT_EQ(t.phase(), TakePhase::Incomplete);
}

TEST(TakeLifecycle, ATimeoutCannotGrantReleaseOrChangeTheNextTake) {
  auto t = recording();
  const auto old = t.key();
  t.stop(StopCause::Operator, 50);
  EXPECT_TRUE(t.finish(old, false, false));
  EXPECT_EQ(t.phase(), TakePhase::Incomplete);
  EXPECT_FALSE(t.open("take", pairMask, 800));
  EXPECT_TRUE(t.released(old));
  EXPECT_TRUE(t.open("take", pairMask, 900));
  EXPECT_FALSE(t.writer(old, 1, WriterEvent::Ready));
  EXPECT_FALSE(t.writer(old, 8, WriterEvent::Failed));
  EXPECT_FALSE(t.released(old));
  EXPECT_FALSE(t.finish(old, true, true));
  EXPECT_EQ(t.failed(), 0u);
  EXPECT_EQ(t.phase(), TakePhase::Opening);
}

TEST(TakeLifecycle, OpenAndManifestErrorsCannotReportClosed) {
  TakeLifecycle t;
  ASSERT_TRUE(t.open("a", pairMask, 10));
  EXPECT_TRUE(t.writer(t.key(), 1, WriterEvent::Failed));
  EXPECT_TRUE(t.needsStop());
  t.stop(StopCause::OpenFailed, 11);
  t.finish(t.key(), false, true);
  EXPECT_EQ(t.phase(), TakePhase::Incomplete);
  for (bool manifest : {true, false}) {
    auto b = recording();
    b.stop(StopCause::Operator, 50);
    b.writer(b.key(), 1, WriterEvent::Finalized);
    if (!manifest) b.writer(b.key(), 8, WriterEvent::Finalized);
    b.finish(b.key(), manifest, true);
    EXPECT_EQ(b.phase(), TakePhase::Incomplete);
  }
}
