#include "lib/live/LivePlannerSelectLogic.h"

#include <gtest/gtest.h>

namespace pbr {
namespace {

TEST(LivePlannerSelectTest, ArmRelayOnlyWhenNGe3) {
  EXPECT_FALSE(ShouldArmRelayPlanner(1));
  EXPECT_FALSE(ShouldArmRelayPlanner(2));
  EXPECT_TRUE(ShouldArmRelayPlanner(3));
  EXPECT_TRUE(ShouldArmRelayPlanner(8));
}

// V050: a 1:1 whose other invitees still ring is not a group yet — only joins move topology up.
TEST(LivePlannerSelectTest, ExpectGroupRelayOnlyFromJoined) {
  LiveExpectGroupRelayInput in;
  in.joined_count = 2;
  EXPECT_FALSE(ShouldExpectGroupRelayMigration(in));
  in.joined_count = 3;
  EXPECT_TRUE(ShouldExpectGroupRelayMigration(in));
}

TEST(LivePlannerSelectTest, ExpectGroupRelayFromHint) {
  LiveExpectGroupRelayInput in;
  in.joined_count = 2;
  in.has_relay_hint = true;
  EXPECT_TRUE(ShouldExpectGroupRelayMigration(in));
}

TEST(LivePlannerSelectTest, NoExpectOnPlainOneToOne) {
  LiveExpectGroupRelayInput in;
  in.joined_count = 2;
  EXPECT_FALSE(ShouldExpectGroupRelayMigration(in));
}

TEST(LivePlannerSelectTest, RelayCapNudgeSkippedForOneToOne) {
  LiveRelayCapNudgeInput in;
  in.media_relay_newly_true = true;
  in.joined_count = 2;
  EXPECT_FALSE(ShouldNudgeSoftMigrateOnRelayCap(in));
}

TEST(LivePlannerSelectTest, RelayCapNudgeWhenNGe3) {
  LiveRelayCapNudgeInput in;
  in.media_relay_newly_true = true;
  in.joined_count = 3;
  EXPECT_TRUE(ShouldNudgeSoftMigrateOnRelayCap(in));
}

TEST(LivePlannerSelectTest, RelayCapNudgeWhenAttachWait) {
  LiveRelayCapNudgeInput in;
  in.media_relay_newly_true = true;
  in.joined_count = 2;
  in.relay_attach_wait_active = true;
  EXPECT_TRUE(ShouldNudgeSoftMigrateOnRelayCap(in));
}

TEST(LivePlannerSelectTest, RelayCapNudgeSkippedWhenAlreadyOnRelay) {
  LiveRelayCapNudgeInput in;
  in.media_relay_newly_true = true;
  in.joined_count = 3;
  in.already_on_relay_for_session = true;
  EXPECT_FALSE(ShouldNudgeSoftMigrateOnRelayCap(in));
}

TEST(LivePlannerSelectTest, RelayCapNudgeSkippedWhenAttachedStable) {
  LiveRelayCapNudgeInput in;
  in.media_relay_newly_true = true;
  in.joined_count = 3;
  in.relay_attached = true;
  in.relay_attach_wait_active = false;
  EXPECT_FALSE(ShouldNudgeSoftMigrateOnRelayCap(in));
}

} // namespace
} // namespace pbr
