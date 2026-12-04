#include "lib/live/LivePairPlanner.h"

#include <gtest/gtest.h>

namespace pbr {
namespace {

// k4: a call that lost its last path is Reconnecting; a new path (migration) or a fresh connect
// brings it back to Live.
TEST(LivePairPlannerTest, PathLostReconnectsAndANewPathRecovers) {
  LivePairPlannerApplyContext ctx;
  ctx.allows_pair_path = true;
  for (const auto phase : {LivePairPlannerPhase::Live, LivePairPlannerPhase::DegradedTxOnly}) {
    auto lost = DecideLivePairPlannerPhase(phase, LivePairPlannerEvent::PathLost, ctx);
    EXPECT_EQ(lost.decision, LivePairPlannerDecision::Transition);
    EXPECT_EQ(lost.next, LivePairPlannerPhase::Reconnecting);
  }
  EXPECT_EQ(DecideLivePairPlannerPhase(LivePairPlannerPhase::Connecting, LivePairPlannerEvent::PathLost, ctx).decision,
            LivePairPlannerDecision::Ignore);
  for (const auto ev : {LivePairPlannerEvent::PathMigrated, LivePairPlannerEvent::ConnectSucceeded}) {
    auto back = DecideLivePairPlannerPhase(LivePairPlannerPhase::Reconnecting, ev, ctx);
    EXPECT_EQ(back.decision, LivePairPlannerDecision::Transition);
    EXPECT_EQ(back.next, LivePairPlannerPhase::Live);
  }
  auto failed =
      DecideLivePairPlannerPhase(LivePairPlannerPhase::Reconnecting, LivePairPlannerEvent::ConnectFailed, ctx);
  EXPECT_EQ(failed.next, LivePairPlannerPhase::Idle);
}

// K014: a connected call that lost its media for good is its own event (Dropped, not ConnectFailed): the 1:1
// planner goes Idle from any phase a connected call is in; an idle planner has nothing to drop.
TEST(LivePairPlannerTest, ADroppedSessionGoesIdle) {
  LivePairPlannerApplyContext ctx;
  ctx.allows_pair_path = true;
  for (const auto phase :
       {LivePairPlannerPhase::Live, LivePairPlannerPhase::DegradedTxOnly, LivePairPlannerPhase::Reconnecting}) {
    auto dropped = DecideLivePairPlannerPhase(phase, LivePairPlannerEvent::Dropped, ctx);
    EXPECT_EQ(dropped.decision, LivePairPlannerDecision::Transition);
    EXPECT_EQ(dropped.next, LivePairPlannerPhase::Idle);
  }
  EXPECT_EQ(DecideLivePairPlannerPhase(LivePairPlannerPhase::Idle, LivePairPlannerEvent::Dropped, ctx).decision,
            LivePairPlannerDecision::Ignore);
  EXPECT_STREQ(LivePairPlannerEventName(LivePairPlannerEvent::Dropped), "Dropped");
}

// k3: a path migration keeps a live call live and brings a TX-only one back (k3-4); nothing else
// has a path to move.
TEST(LivePairPlannerTest, PathMigratedKeepsALiveSessionAndIsIgnoredOtherwise) {
  LivePairPlannerApplyContext ctx;
  auto live = DecideLivePairPlannerPhase(LivePairPlannerPhase::Live, LivePairPlannerEvent::PathMigrated, ctx);
  EXPECT_EQ(live.decision, LivePairPlannerDecision::Keep);
  auto degraded =
      DecideLivePairPlannerPhase(LivePairPlannerPhase::DegradedTxOnly, LivePairPlannerEvent::PathMigrated, ctx);
  EXPECT_EQ(degraded.decision, LivePairPlannerDecision::Transition);
  EXPECT_EQ(degraded.next, LivePairPlannerPhase::Live);
  for (const auto phase : {LivePairPlannerPhase::Idle, LivePairPlannerPhase::Arming, LivePairPlannerPhase::KeyWait,
                           LivePairPlannerPhase::Connecting, LivePairPlannerPhase::Stopping}) {
    EXPECT_EQ(DecideLivePairPlannerPhase(phase, LivePairPlannerEvent::PathMigrated, ctx).decision,
              LivePairPlannerDecision::Ignore);
  }
}

TEST(LivePairPlannerTest, ScheduleWhileRelayDisallowedIgnoredWhenLive) {
  LivePairPlannerApplyContext ctx;
  ctx.allows_pair_path = false;
  ctx.peer_nonempty = true;
  auto out = DecideLivePairPlannerPhase(LivePairPlannerPhase::Live, LivePairPlannerEvent::ScheduleAnswerer, ctx);
  EXPECT_EQ(out.decision, LivePairPlannerDecision::Ignore);
}

TEST(LivePairPlannerTest, ScheduleWhileRelayDisallowedIgnoredFromIdle) {
  LivePairPlannerApplyContext ctx;
  ctx.allows_pair_path = false;
  ctx.peer_nonempty = true;
  auto out = DecideLivePairPlannerPhase(LivePairPlannerPhase::Idle, LivePairPlannerEvent::ScheduleAnswerer, ctx);
  EXPECT_EQ(out.decision, LivePairPlannerDecision::Ignore);
}

TEST(LivePairPlannerTest, ScheduleAnswererArmsFromIdle) {
  LivePairPlannerApplyContext ctx;
  ctx.allows_pair_path = true;
  ctx.peer_nonempty = true;
  auto out = DecideLivePairPlannerPhase(LivePairPlannerPhase::Idle, LivePairPlannerEvent::ScheduleAnswerer, ctx);
  EXPECT_EQ(out.decision, LivePairPlannerDecision::Transition);
  EXPECT_EQ(out.next, LivePairPlannerPhase::Arming);
}

TEST(LivePairPlannerTest, ScheduleWithoutPeerIgnored) {
  LivePairPlannerApplyContext ctx;
  ctx.allows_pair_path = true;
  auto out = DecideLivePairPlannerPhase(LivePairPlannerPhase::Idle, LivePairPlannerEvent::ScheduleOfferer, ctx);
  EXPECT_EQ(out.decision, LivePairPlannerDecision::Ignore);
}

TEST(LivePairPlannerTest, KeyReadyFromKeyWaitToConnecting) {
  LivePairPlannerApplyContext ctx;
  ctx.allows_pair_path = true;
  ctx.has_media_key = true;
  auto out = DecideLivePairPlannerPhase(LivePairPlannerPhase::KeyWait, LivePairPlannerEvent::KeyReady, ctx);
  EXPECT_EQ(out.decision, LivePairPlannerDecision::Transition);
  EXPECT_EQ(out.next, LivePairPlannerPhase::Connecting);
}

TEST(LivePairPlannerTest, KeyTimeoutClearsKeyWait) {
  LivePairPlannerApplyContext ctx;
  auto out = DecideLivePairPlannerPhase(LivePairPlannerPhase::KeyWait, LivePairPlannerEvent::KeyTimeout, ctx);
  EXPECT_EQ(out.decision, LivePairPlannerDecision::Transition);
  EXPECT_EQ(out.next, LivePairPlannerPhase::Idle);
}

TEST(LivePairPlannerTest, LateConnectSucceededIgnoredFromIdle) {
  LivePairPlannerApplyContext ctx;
  ctx.allows_pair_path = true;
  auto out = DecideLivePairPlannerPhase(LivePairPlannerPhase::Idle, LivePairPlannerEvent::ConnectSucceeded, ctx);
  EXPECT_EQ(out.decision, LivePairPlannerDecision::Ignore);
}

TEST(LivePairPlannerTest, ConnectSucceededFromConnectingToLive) {
  LivePairPlannerApplyContext ctx;
  ctx.allows_pair_path = true;
  auto out = DecideLivePairPlannerPhase(LivePairPlannerPhase::Connecting, LivePairPlannerEvent::ConnectSucceeded, ctx);
  EXPECT_EQ(out.decision, LivePairPlannerDecision::Transition);
  EXPECT_EQ(out.next, LivePairPlannerPhase::Live);
}

TEST(LivePairPlannerTest, TxOnlyOnlyFromLive) {
  LivePairPlannerApplyContext ctx;
  auto bad =
      DecideLivePairPlannerPhase(LivePairPlannerPhase::Connecting, LivePairPlannerEvent::TxOnlyGraceExpired, ctx);
  EXPECT_EQ(bad.decision, LivePairPlannerDecision::Ignore);
  auto ok = DecideLivePairPlannerPhase(LivePairPlannerPhase::Live, LivePairPlannerEvent::TxOnlyGraceExpired, ctx);
  EXPECT_EQ(ok.decision, LivePairPlannerDecision::Transition);
  EXPECT_EQ(ok.next, LivePairPlannerPhase::DegradedTxOnly);
}

TEST(LivePairPlannerTest, StopFromConnectingToIdle) {
  LivePairPlannerApplyContext ctx;
  auto out = DecideLivePairPlannerPhase(LivePairPlannerPhase::Connecting, LivePairPlannerEvent::Stop, ctx);
  EXPECT_EQ(out.decision, LivePairPlannerDecision::Transition);
  EXPECT_EQ(out.next, LivePairPlannerPhase::Idle);
}

TEST(LivePairPlannerTest, StoppingIgnoresConnectSucceeded) {
  LivePairPlannerApplyContext ctx;
  ctx.stopping = true;
  ctx.allows_pair_path = true;
  auto out = DecideLivePairPlannerPhase(LivePairPlannerPhase::Connecting, LivePairPlannerEvent::ConnectSucceeded, ctx);
  EXPECT_EQ(out.decision, LivePairPlannerDecision::Ignore);
}

TEST(LivePairPlannerTest, PhaseAfterArm) {
  EXPECT_EQ(PairPlannerPhaseAfterArm(true, false), LivePairPlannerPhase::Connecting);
  EXPECT_EQ(PairPlannerPhaseAfterArm(false, false), LivePairPlannerPhase::KeyWait);
  EXPECT_EQ(PairPlannerPhaseAfterArm(false, true), LivePairPlannerPhase::Connecting);
}

// B44: when a connect sequence gives up, the call shows Failed unless media is already up or the
// peer's hello is mid-handshake (one short grace). Failed leaves the call open.
TEST(LivePairPlannerTest, ConnectFailureCommitsGracesOrFails) {
  LiveConnectFailureFacts f;
  EXPECT_EQ(DecideConnectFailure(f), LiveConnectFailureDecision::Fail);

  LiveConnectFailureFacts ready;
  ready.direct_media_ready = true;
  ready.hello_grace_used = true;
  EXPECT_EQ(DecideConnectFailure(ready), LiveConnectFailureDecision::Commit) << "media up beats every give-up";

  LiveConnectFailureFacts hello;
  hello.inbound_in_progress = true;
  EXPECT_EQ(DecideConnectFailure(hello), LiveConnectFailureDecision::WaitForHello);
  hello.hello_grace_used = true;
  EXPECT_EQ(DecideConnectFailure(hello), LiveConnectFailureDecision::Fail) << "one grace only";
}

} // namespace
} // namespace pbr
