#include "lib/live/LivePairSessionLogic.h"

#include <gtest/gtest.h>

namespace pbr {
namespace {

TEST(LivePairSessionLogicTest, ConnectTimeoutReturnsIdle) {
  // SESSION_MACHINES golden #7 (pure): ConnectTimeout → Idle from Dialing/HelloOutbound.
  auto dialing = DecideLivePairSessionPhase(LivePairSessionPhase::Dialing, LivePairSessionEvent::ConnectTimeout);
  EXPECT_EQ(dialing.decision, LivePairSessionPhaseDecision::Transition);
  EXPECT_EQ(dialing.next, LivePairSessionPhase::Idle);

  auto hello = DecideLivePairSessionPhase(LivePairSessionPhase::HelloOutbound, LivePairSessionEvent::ConnectTimeout);
  EXPECT_EQ(hello.decision, LivePairSessionPhaseDecision::Transition);
  EXPECT_EQ(hello.next, LivePairSessionPhase::Idle);
}

TEST(LivePairSessionLogicTest, LateOpenStreamOkIgnoredWhenIdle) {
  // SESSION_MACHINES golden #7: after timeout → Idle; late OpenStreamOk ignored.
  auto late = DecideLivePairSessionPhase(LivePairSessionPhase::Idle, LivePairSessionEvent::OpenStreamOk);
  EXPECT_EQ(late.decision, LivePairSessionPhaseDecision::Ignore);

  auto detaching = DecideLivePairSessionPhase(LivePairSessionPhase::Detaching, LivePairSessionEvent::OpenStreamOk);
  EXPECT_EQ(detaching.decision, LivePairSessionPhaseDecision::Ignore);
}

TEST(LivePairSessionLogicTest, OpenStreamOkResumesDialingWhenWaiterActive) {
  LivePairSessionApplyContext ctx;
  ctx.connect_waiter_active = true;
  auto out = DecideLivePairSessionPhase(LivePairSessionPhase::Idle, LivePairSessionEvent::OpenStreamOk, ctx);
  EXPECT_EQ(out.decision, LivePairSessionPhaseDecision::Transition);
  EXPECT_EQ(out.next, LivePairSessionPhase::Dialing);
}

TEST(LivePairSessionLogicTest, FailNotifySuppressedWhenIdleOrDetaching) {
  // SESSION_MACHINES golden #5 / SoftMigrate ReleaseDirect.
  EXPECT_TRUE(LiveFailNotifySuppressed(LivePairSessionPhase::Idle));
  EXPECT_TRUE(LiveFailNotifySuppressed(LivePairSessionPhase::Detaching));
  EXPECT_FALSE(LiveFailNotifySuppressed(LivePairSessionPhase::MediaReady));
  EXPECT_FALSE(LiveFailNotifySuppressed(LivePairSessionPhase::Dialing));
}

TEST(LivePairSessionLogicTest, DetachFromDialingGoesIdle) {
  auto out = DecideLivePairSessionPhase(LivePairSessionPhase::Dialing, LivePairSessionEvent::DetachRequested);
  EXPECT_EQ(out.decision, LivePairSessionPhaseDecision::Transition);
  EXPECT_EQ(out.next, LivePairSessionPhase::Idle);
}

TEST(LivePairSessionLogicTest, LocalWinsPairGlareIsTotalOrder) {
  EXPECT_TRUE(LocalWinsPairGlare("b", "a"));
  EXPECT_FALSE(LocalWinsPairGlare("a", "b"));
  EXPECT_FALSE(LocalWinsPairGlare("same", "same"));
  EXPECT_FALSE(LocalWinsPairGlare("peer", ""));
  EXPECT_FALSE(LocalWinsPairGlare("", "peer"));
  EXPECT_FALSE(LocalWinsPairGlare("", ""));
}

} // namespace
} // namespace pbr
