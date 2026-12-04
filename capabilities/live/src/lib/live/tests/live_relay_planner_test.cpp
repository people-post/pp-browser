#include "lib/live/LiveRelayPlanner.h"

#include <gtest/gtest.h>

namespace pbr {
namespace {

TEST(LiveRelayPlannerTest, LocalAcceptN3WithoutNIgnored) {
  LiveRelayPlannerApplyContext ctx;
  auto out = DecideLiveRelayPlannerPhase(LiveRelayPlannerPhase::Idle, LiveRelayPlannerEvent::LocalAcceptN3, ctx);
  EXPECT_EQ(out.decision, LiveRelayPlannerDecision::Ignore);
}

TEST(LiveRelayPlannerTest, LocalAcceptN3ToWaiting) {
  LiveRelayPlannerApplyContext ctx;
  ctx.should_arm_relay = true;
  auto out = DecideLiveRelayPlannerPhase(LiveRelayPlannerPhase::Idle, LiveRelayPlannerEvent::LocalAcceptN3, ctx);
  EXPECT_EQ(out.decision, LiveRelayPlannerDecision::Transition);
  EXPECT_EQ(out.next, LiveRelayPlannerPhase::WaitingAttach);
}

TEST(LiveRelayPlannerTest, LocalAcceptWithHintToAttaching) {
  LiveRelayPlannerApplyContext ctx;
  ctx.should_arm_relay = true;
  ctx.has_relay_hint = true;
  auto out = DecideLiveRelayPlannerPhase(LiveRelayPlannerPhase::Idle, LiveRelayPlannerEvent::LocalAcceptN3, ctx);
  EXPECT_EQ(out.next, LiveRelayPlannerPhase::Attaching);
}

TEST(LiveRelayPlannerTest, InboundRelayIgnoredWhenStatusDisallowsRelay) {
  LiveRelayPlannerApplyContext ctx;
  ctx.allows_relay_path = false;
  auto out = DecideLiveRelayPlannerPhase(LiveRelayPlannerPhase::Idle, LiveRelayPlannerEvent::RelayAttachInbound, ctx);
  EXPECT_EQ(out.decision, LiveRelayPlannerDecision::Ignore);
}

TEST(LiveRelayPlannerTest, SoftMigrateToMigrating) {
  LiveRelayPlannerApplyContext ctx;
  ctx.should_arm_relay = true;
  auto out = DecideLiveRelayPlannerPhase(LiveRelayPlannerPhase::WaitingAttach,
                                         LiveRelayPlannerEvent::SoftMigrateRequested, ctx);
  EXPECT_EQ(out.decision, LiveRelayPlannerDecision::Transition);
  EXPECT_EQ(out.next, LiveRelayPlannerPhase::Migrating);
}

TEST(LiveRelayPlannerTest, AttachSucceededToLive) {
  LiveRelayPlannerApplyContext ctx;
  auto out = DecideLiveRelayPlannerPhase(LiveRelayPlannerPhase::Attaching, LiveRelayPlannerEvent::AttachSucceeded, ctx);
  EXPECT_EQ(out.next, LiveRelayPlannerPhase::Live);
}

TEST(LiveRelayPlannerTest, AttachWaitExpiredClears) {
  LiveRelayPlannerApplyContext ctx;
  auto out =
      DecideLiveRelayPlannerPhase(LiveRelayPlannerPhase::WaitingAttach, LiveRelayPlannerEvent::AttachWaitExpired, ctx);
  EXPECT_EQ(out.next, LiveRelayPlannerPhase::Idle);
}

TEST(LiveRelayPlannerTest, LateAttachSucceededFromIdleIgnored) {
  LiveRelayPlannerApplyContext ctx;
  auto out = DecideLiveRelayPlannerPhase(LiveRelayPlannerPhase::Idle, LiveRelayPlannerEvent::AttachSucceeded, ctx);
  EXPECT_EQ(out.decision, LiveRelayPlannerDecision::Ignore);
}

} // namespace
} // namespace pbr
