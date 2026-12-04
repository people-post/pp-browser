// The 1:1 path's decisions (CallDirectPath runs the outcomes).
#include "lib/live/LivePairPathLogic.h"

#include <gtest/gtest.h>

namespace pbr {
namespace {

PairHealthInput Connecting() {
  PairHealthInput in;
  in.engine_running = true;
  in.has_call = true;
  in.n_joined = 2;
  in.started_at_ms = 1000;
  in.now_ms = 2000;
  in.timeout_ms = 75000;
  return in;
}

TEST(LivePairPathLogicTest, ConnectHealth) {
  PairHealthInput in = Connecting();
  EXPECT_EQ(DecidePairHealth(in), PairHealthAction::None) << "still in time";
  in.now_ms = in.started_at_ms + in.timeout_ms;
  EXPECT_EQ(DecidePairHealth(in), PairHealthAction::TimedOut);

  PairHealthInput dialing = in;
  dialing.connect_in_flight = true;
  EXPECT_EQ(DecidePairHealth(dialing), PairHealthAction::None) << "never time out a dial in progress";
  PairHealthInput moving = in;
  moving.relay_in_flight = true;
  EXPECT_EQ(DecidePairHealth(moving), PairHealthAction::None) << "the hop owns it";
  PairHealthInput group = in;
  group.n_joined = 3;
  EXPECT_EQ(DecidePairHealth(group), PairHealthAction::None) << "a group is the hop's to judge";
  PairHealthInput failed = in;
  failed.already_failed = true;
  EXPECT_EQ(DecidePairHealth(failed), PairHealthAction::None) << "surfaced once";

  in.direct_ready = true;
  EXPECT_EQ(DecidePairHealth(in), PairHealthAction::HealConnected) << "the stream is up, the engine lags";
  in.media_connected = true;
  EXPECT_EQ(DecidePairHealth(in), PairHealthAction::Healthy);
  in.has_call = false;
  EXPECT_EQ(DecidePairHealth(in), PairHealthAction::Healthy);
  in.media_connected = false;
  EXPECT_EQ(DecidePairHealth(in), PairHealthAction::None) << "nothing to commit without a call";
}

// K014: a call whose stream was connected and is gone is never a connect timeout — however long
// since the engine started. Its leg reports the end; past a short grace with no report, it dropped.
TEST(LivePairPathLogicTest, AConnectedSessionDropsItNeverTimesOut) {
  PairHealthInput in = Connecting();
  in.now_ms = in.started_at_ms + in.timeout_ms * 4; // well past the connect budget
  in.direct_was_connected = true;
  in.media_connected = true;
  EXPECT_EQ(DecidePairHealth(in), PairHealthAction::None) << "just gone: the leg's report decides";
  in.stream_gone_ms = kPairStreamGoneGraceMs - 1;
  EXPECT_EQ(DecidePairHealth(in), PairHealthAction::None);
  in.stream_gone_ms = kPairStreamGoneGraceMs;
  EXPECT_EQ(DecidePairHealth(in), PairHealthAction::Dropped) << "no report came: dropped, not timed out";

  PairHealthInput ended = in;
  ended.peer_ended = true;
  EXPECT_EQ(DecidePairHealth(ended), PairHealthAction::None) << "the peer said bye: its call_leave ends it";
  PairHealthInput hop = in;
  hop.relay_attached = true;
  EXPECT_EQ(DecidePairHealth(hop), PairHealthAction::None) << "the hop carries it";
  PairHealthInput moving = in;
  moving.relay_expected = true;
  EXPECT_EQ(DecidePairHealth(moving), PairHealthAction::None) << "released for the hop: the hop's to judge";
  PairHealthInput group = in;
  group.n_joined = 3;
  EXPECT_EQ(DecidePairHealth(group), PairHealthAction::None) << "a group's media is the hop's";
  PairHealthInput reconnecting = in;
  reconnecting.direct_ready = true; // a reconnecting leg stays MediaReady for its window
  EXPECT_EQ(DecidePairHealth(reconnecting), PairHealthAction::Healthy);
}

TEST(LivePairPathLogicTest, AFailedCarrier) {
  BundleFailureInput in;
  in.engine_call = true;
  in.engine_running = true;
  EXPECT_EQ(DecideBundleFailure(in), BundleFailureAction::Fail);
  in.soft_close = true;
  EXPECT_EQ(DecideBundleFailure(in), BundleFailureAction::Fail) << "a clean close before media connected";
  in.media_connected = true;
  EXPECT_EQ(DecideBundleFailure(in), BundleFailureAction::AwaitRelay) << "PreferLocal released the 1:1 stream";
  in.relay_attached = true;
  EXPECT_EQ(DecideBundleFailure(in), BundleFailureAction::CarriedByRelay);
  in.direct_ready = true;
  EXPECT_EQ(DecideBundleFailure(in), BundleFailureAction::Ignore) << "another carrier has the stream";

  BundleFailureInput moving;
  moving.engine_call = true;
  moving.relay_pending = true;
  EXPECT_EQ(DecideBundleFailure(moving), BundleFailureAction::AwaitRelay);
  moving.engine_call = false;
  EXPECT_EQ(DecideBundleFailure(moving), BundleFailureAction::Ignore) << "not the engine's call";
}

TEST(LivePairPathLogicTest, NetworkChange) {
  EXPECT_EQ(DecideOnNetworkChange(LivePairPlannerPhase::Reconnecting, false, false), NetworkChangeAction::Reanchor);
  EXPECT_EQ(DecideOnNetworkChange(LivePairPlannerPhase::Live, true, true), NetworkChangeAction::RestartDirectUpgrade);
  EXPECT_EQ(DecideOnNetworkChange(LivePairPlannerPhase::Live, true, false), NetworkChangeAction::None)
      << "the answerer follows";
  EXPECT_EQ(DecideOnNetworkChange(LivePairPlannerPhase::Live, false, true), NetworkChangeAction::None)
      << "a direct path fails over by itself";
}

TEST(LivePairPathLogicTest, UpgradeAndStandby) {
  PathKeepingInput in;
  in.offerer = true;
  in.has_call = true;
  in.on_relay = true;
  in.policy_upgrade_to_direct = true;
  in.policy_relay_standby = true;
  in.has_circuit_reach = true;
  EXPECT_TRUE(ShouldArmDirectUpgrade(in));
  EXPECT_FALSE(ShouldArmRelayStandby(in)) << "already on the relay";
  in.on_relay = false;
  EXPECT_FALSE(ShouldArmDirectUpgrade(in));
  EXPECT_TRUE(ShouldArmRelayStandby(in));
  in.has_circuit_reach = false;
  EXPECT_FALSE(ShouldArmRelayStandby(in));
  in.has_circuit_reach = true;
  in.already_for_call = true;
  EXPECT_FALSE(ShouldArmRelayStandby(in));
  in.already_for_call = false;
  in.offerer = false;
  EXPECT_FALSE(ShouldArmRelayStandby(in)) << "the offerer drives";

  EXPECT_EQ(RetryDelayMs(kRelayStandbyDelaysMs, 0), 5000);
  EXPECT_EQ(RetryDelayMs(kDirectUpgradeDelaysMs, 2), 60000);
  EXPECT_EQ(RetryDelayMs(kDirectUpgradeDelaysMs, 3), std::nullopt);
}

} // namespace
} // namespace pbr
