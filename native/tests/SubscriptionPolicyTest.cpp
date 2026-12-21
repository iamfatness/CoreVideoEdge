#include "TestHarness.h"

#include "edge/SubscriptionPolicy.h"

using namespace corevideo::edge;

namespace {
std::vector<RosterEntry> roster(int count, std::uint32_t firstId = 101) {
  std::vector<RosterEntry> r;
  for (int i = 0; i < count; ++i) r.push_back({firstId + i, "Guest " + std::to_string(i + 1), false});
  return r;
}
}  // namespace

TEST(SubscriptionPolicy, NothingIsSubscribedUnlessAsked) {
  SubscriptionBook book;
  std::vector<SubscriptionAction> actions;
  book.applyRoster(roster(12), actions);
  EXPECT_TRUE(actions.empty());
  EXPECT_TRUE(book.selections().empty());
}

TEST(SubscriptionPolicy, DefaultCapIsEightAndIsEnforced) {
  SubscriptionBook book;
  EXPECT_EQ(book.cap(), 8);
  const auto people = roster(9);
  std::vector<SubscriptionAction> actions;
  for (int i = 0; i < 8; ++i) EXPECT_EQ(book.request(people[i], true, actions), std::string());
  const auto refusal = book.request(people[8], true, actions);
  EXPECT_FALSE(refusal.empty());
  EXPECT_EQ(book.selections().size(), size_t{8});
  EXPECT_EQ(actions.size(), size_t{8});
}

// Breakout move: the node's new room lists nobody it routed; coming back,
// even a repeated Zoom ID requires confirmation.
TEST(SubscriptionPolicy, SameIdAfterDiscontinuityNeedsConfirmation) {
  SubscriptionBook book;
  std::vector<SubscriptionAction> actions;
  const auto people = roster(3);
  book.request(people[0], true, actions);
  book.request(people[1], true, actions);
  actions.clear();
  book.applyRoster({}, actions);  // moved: nobody routed is here
  ASSERT_TRUE(actions.size() == 2);
  EXPECT_EQ(actions.front().kind, SubscriptionAction::Kind::Unsubscribe);
  EXPECT_FALSE(book.selections()[0].present);
  actions.clear();
  book.applyRoster(people, actions);  // back
  EXPECT_TRUE(actions.empty());
  EXPECT_FALSE(book.findBySlot(1)->present);
  EXPECT_TRUE(book.confirm(1, people[0].id, people, actions).empty());
  EXPECT_FALSE(book.confirm(2, people[0].id, people, actions).empty());
  EXPECT_TRUE(book.confirm(2, people[1].id, people, actions).empty());
  EXPECT_EQ(actions.size(), size_t{2});
  EXPECT_TRUE(book.selections()[0].present && book.selections()[1].present);
  EXPECT_EQ(book.selections()[0].slot, 1);
}

TEST(SubscriptionPolicy, CapCannotExceedTheEngineIsoTable) {
  SubscriptionBook book(50);
  EXPECT_EQ(book.cap(), kHardMaxSubscriptions);
  book.setCap(0);
  EXPECT_EQ(book.cap(), 1);
}

TEST(SubscriptionPolicy, NeverSubscribesItself) {
  SubscriptionBook book;
  std::vector<SubscriptionAction> actions;
  EXPECT_FALSE(book.request({99, "CoreVideo Edge", true}, true, actions).empty());
  EXPECT_TRUE(actions.empty());
}

TEST(SubscriptionPolicy, SlotsAreStableAndReused) {
  SubscriptionBook book;
  const auto people = roster(3);
  std::vector<SubscriptionAction> actions;
  book.request(people[0], true, actions);
  book.request(people[1], true, actions);
  book.request(people[2], true, actions);
  EXPECT_EQ(book.findByParticipant(102)->slot, 2);
  book.request(people[1], false, actions);
  EXPECT_EQ(actions.back().kind, SubscriptionAction::Kind::Unsubscribe);
  EXPECT_EQ(actions.back().slot, 2);
  book.request({200, "Late", false}, true, actions);
  EXPECT_EQ(book.findByParticipant(200)->slot, 2);
  EXPECT_EQ(slotSourceUuid(2), std::string("edge-s2"));
}

TEST(SubscriptionPolicy, ARejoinedGuestKeepsTheirSlot) {
  SubscriptionBook book;
  std::vector<SubscriptionAction> actions;
  book.request({101, "Alice", false}, true, actions);
  actions.clear();
  // Alice drops: slot held and old target revoked.
  book.applyRoster({{102, "Bob", false}}, actions);
  ASSERT_TRUE(actions.size() == 1);
  EXPECT_EQ(actions.front().kind, SubscriptionAction::Kind::Unsubscribe);
  actions.clear();
  EXPECT_FALSE(book.findBySlot(1)->present);
  // Alice returns with a new Zoom id: the name can only suggest a match.
  book.applyRoster({{102, "Bob", false}, {555, "Alice", false}}, actions);
  EXPECT_TRUE(actions.empty());
  EXPECT_TRUE(book.confirm(1, 555, {{555, "Alice"}}, actions).empty());
  ASSERT_TRUE(actions.size() == 1);
  EXPECT_EQ(actions[0].slot, 1);
  EXPECT_EQ(actions[0].participantId, 555u);
  EXPECT_EQ(actions[0].reason, std::string("confirmed"));
  EXPECT_TRUE(book.findBySlot(1)->present);
}

TEST(SubscriptionPolicy, AmbiguousNamesNeverPickTheFirstRosterEntry) {
  SubscriptionBook book;
  std::vector<SubscriptionAction> actions;
  book.setConfigNames({"Alice"});
  book.applyRoster({{101, "Alice"}, {102, "ALICE"}}, actions);
  EXPECT_TRUE(actions.empty());
  EXPECT_FALSE(book.configWarning().empty());
  book.applyRoster({{101, "Alice"}}, actions);
  ASSERT_TRUE(actions.size() == 1);
  actions.clear();
  book.applyRoster({{102, "Alice"}, {103, "Alice"}}, actions);
  ASSERT_TRUE(actions.size() == 1);
  EXPECT_EQ(actions.front().kind, SubscriptionAction::Kind::Unsubscribe);
  actions.clear();
  EXPECT_FALSE(book.findBySlot(1)->present);
  book.applyRoster({{102, "Alice"}}, actions);
  EXPECT_TRUE(actions.empty());  // the remaining namesake is still not identified
  book.applyRoster({{102, "Alice"}, {101, "Alice"}}, actions);
  EXPECT_TRUE(actions.empty());
  EXPECT_FALSE(book.findBySlot(1)->present);
  EXPECT_FALSE(book.configWarning().empty());
}

TEST(SubscriptionPolicy, OneNewGuestCannotChooseBetweenTwoDepartedSlots) {
  SubscriptionBook book;
  std::vector<SubscriptionAction> actions;
  book.request({101, "Alice"}, true, actions);
  book.request({102, "Alice"}, true, actions);
  actions.clear();
  book.applyRoster({{103, "Alice"}}, actions);
  EXPECT_EQ(actions.size(), size_t{2});
  for (const auto& action : actions) EXPECT_EQ(action.kind, SubscriptionAction::Kind::Unsubscribe);
  EXPECT_FALSE(book.configWarning().empty());
}

TEST(SubscriptionPolicy, ConfigNamesAreSubscribedWhenPresentAndRespectTheCap) {
  SubscriptionBook book(2);
  book.setConfigNames({"guest 1", "Guest 2", "Guest 3"});
  std::vector<SubscriptionAction> actions;
  book.applyRoster(roster(5), actions);
  EXPECT_EQ(actions.size(), size_t{2});
  EXPECT_TRUE(book.findByParticipant(101) && book.findByParticipant(101)->fromConfig);
  EXPECT_FALSE(book.configWarning().empty());
  actions.clear();
  book.applyRoster(roster(5), actions);  // idempotent
  EXPECT_TRUE(actions.empty());
}

TEST(SubscriptionPolicy, IsoDefaultsOnAndCanBeToggled) {
  SubscriptionBook book;
  std::vector<SubscriptionAction> actions;
  book.request({101, "A", false}, true, actions);
  EXPECT_TRUE(book.findBySlot(1)->iso);
  EXPECT_EQ(book.setIso(1, false), std::string());
  EXPECT_FALSE(book.findBySlot(1)->iso);
  EXPECT_FALSE(book.setIso(7, true).empty());
}

// Routing (owner 2026-11-09): a crosspoint take. A named slot routes the
// guest to THAT slot, moving them if routed elsewhere and replacing whoever
// held it; a slot past the cap is refused.
TEST(SubscriptionPolicy, ARouteMayNameItsSlot) {
  SubscriptionBook book;
  const auto people = roster(3);
  std::vector<SubscriptionAction> actions;
  EXPECT_EQ(book.request(people[0], true, actions, "operator", 5), std::string());
  if (actions.size() != size_t{1}) { EXPECT_EQ(actions.size(), size_t{1}); return; }
  EXPECT_EQ(actions[0].slot, 5);
  EXPECT_FALSE(book.request(people[1], true, actions, "operator", 9).empty());  // past the cap
  EXPECT_EQ(book.request(people[1], true, actions, "operator"), std::string());
  EXPECT_EQ(book.findByParticipant(people[1].id)->slot, 1);  // unnamed: lowest free
}

TEST(SubscriptionPolicy, ATakeOnAnotherSlotMovesTheGuestWithTheirSettings) {
  SubscriptionBook book;
  const auto people = roster(1);
  std::vector<SubscriptionAction> actions;
  book.request(people[0], true, actions, "operator", 2, 720, 60);
  book.setIso(2, false);
  actions.clear();
  EXPECT_EQ(book.request(people[0], true, actions, "operator", 6), std::string());
  if (actions.size() != size_t{2}) { EXPECT_EQ(actions.size(), size_t{2}); return; }
  EXPECT_TRUE(actions[0].kind == SubscriptionAction::Kind::Unsubscribe);
  EXPECT_EQ(actions[0].slot, 2);
  EXPECT_TRUE(actions[1].kind == SubscriptionAction::Kind::Subscribe);
  EXPECT_EQ(actions[1].slot, 6);
  EXPECT_EQ(book.selections().size(), size_t{1});
  const auto* s = book.findBySlot(6);
  EXPECT_TRUE(s != nullptr);
  if (!s) return;
  EXPECT_EQ(s->height, 720);
  EXPECT_EQ(s->fps, 60);
  EXPECT_FALSE(s->iso);
  actions.clear();
  EXPECT_EQ(book.request(people[0], true, actions, "operator", 6), std::string());  // already there
  EXPECT_TRUE(actions.empty());
}

TEST(SubscriptionPolicy, ATakeOnAnOccupiedSlotReplacesTheOccupant) {
  SubscriptionBook book;
  const auto people = roster(2);
  std::vector<SubscriptionAction> actions;
  book.request(people[0], true, actions, "operator", 3);
  actions.clear();
  EXPECT_EQ(book.request(people[1], true, actions, "operator", 3), std::string());
  if (actions.size() != size_t{2}) { EXPECT_EQ(actions.size(), size_t{2}); return; }
  EXPECT_TRUE(actions[0].kind == SubscriptionAction::Kind::Unsubscribe);
  EXPECT_EQ(actions[0].participantId, people[0].id);
  EXPECT_EQ(book.findBySlot(3)->participantId, people[1].id);
  EXPECT_TRUE(book.findByParticipant(people[0].id) == nullptr);
}

TEST(SubscriptionPolicy, AtTheCapATakeOnAnOccupiedSlotStillWorks) {
  SubscriptionBook book(2);
  const auto people = roster(3);
  std::vector<SubscriptionAction> actions;
  book.request(people[0], true, actions);
  book.request(people[1], true, actions);
  EXPECT_FALSE(book.request(people[2], true, actions).empty());                     // no free slot
  EXPECT_EQ(book.request(people[2], true, actions, "operator", 1), std::string());  // replace S1
  EXPECT_EQ(book.findBySlot(1)->participantId, people[2].id);
}

TEST(SubscriptionPolicy, FrameRateIsPerSlotAndValidated) {
  SubscriptionBook book;
  const auto people = roster(1);
  std::vector<SubscriptionAction> actions;
  EXPECT_FALSE(book.request(people[0], true, actions, "operator", 0, 1080, 25).empty());
  EXPECT_EQ(book.request(people[0], true, actions), std::string());
  EXPECT_EQ(book.findBySlot(1)->fps, 0);  // default: as Zoom sends
  EXPECT_EQ(book.setFps(1, 60), std::string());
  EXPECT_EQ(book.findBySlot(1)->fps, 60);
  EXPECT_FALSE(book.setFps(1, 24).empty());
  EXPECT_FALSE(book.setFps(4, 30).empty());
}

// Feed resolution is the operator's explicit choice per slot (1080p default).
TEST(SubscriptionPolicy, FeedResolutionDefaultsTo1080AndIsPerSlot) {
  SubscriptionBook book;
  const auto people = roster(2);
  std::vector<SubscriptionAction> actions;
  EXPECT_EQ(book.request(people[0], true, actions), std::string());
  EXPECT_EQ(book.findBySlot(1)->height, 1080);
  EXPECT_EQ(book.request(people[1], true, actions, "operator", 0, 720), std::string());
  EXPECT_EQ(book.findBySlot(2)->height, 720);
  EXPECT_FALSE(book.request(roster(1, 900)[0], true, actions, "operator", 0, 480).empty());
}

// Changing a routed slot's resolution re-subscribes that slot only (an
// unsubscribe then a subscribe: the engine and the fake both honour a fresh
// subscription's resolution, not every in-place change).
TEST(SubscriptionPolicy, ChangingResolutionResubscribesThatSlot) {
  SubscriptionBook book;
  const auto people = roster(2);
  std::vector<SubscriptionAction> actions;
  book.request(people[0], true, actions);
  book.request(people[1], true, actions);
  actions.clear();
  EXPECT_EQ(book.setHeight(2, 720, actions), std::string());
  if (actions.size() != size_t{2}) { EXPECT_EQ(actions.size(), size_t{2}); return; }
  EXPECT_TRUE(actions[0].kind == SubscriptionAction::Kind::Unsubscribe);
  EXPECT_TRUE(actions[1].kind == SubscriptionAction::Kind::Subscribe);
  EXPECT_EQ(actions[1].slot, 2);
  EXPECT_EQ(book.findBySlot(2)->height, 720);
  actions.clear();
  EXPECT_EQ(book.setHeight(2, 720, actions), std::string());  // unchanged: nothing sent
  EXPECT_TRUE(actions.empty());
  EXPECT_FALSE(book.setHeight(7, 720, actions).empty());     // no such slot
  EXPECT_FALSE(book.setHeight(1, 540, actions).empty());     // not a Zoom tier
}

TEST(SubscriptionPolicy, ContinuousRenameAndContradictoryId) {
  SubscriptionBook book;
  std::vector<SubscriptionAction> actions;
  book.request({101, "First", false, "a"}, true, actions);
  actions.clear();
  book.applyRoster({{101, "New", false, "a"}}, actions);
  EXPECT_TRUE(actions.empty());
  EXPECT_EQ(book.findBySlot(1)->displayName, "New");
  book.applyRoster({{101, "New", false, "b"}}, actions);
  EXPECT_FALSE(book.findBySlot(1)->present);
  EXPECT_FALSE(book.confirm(1, 101, {{101, "New", false, "b"}}, actions).empty());
  EXPECT_FALSE(book.confirm(1, 101, {{101, "New"}, {101, "New"}}, actions).empty());
  EXPECT_FALSE(book.confirm(1, 101, {{101, "Self", true}}, actions).empty());
  EXPECT_FALSE(book.confirm(1, 333, {{333, "First", false, "a"}, {555, "Other", false, "a"}}, actions).empty());
  EXPECT_TRUE(book.confirm(1, 333, {{333, "First", false, "a"}}, actions).empty());
}
