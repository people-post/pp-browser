#include "lib/live/LiveTxOnlyEscalation.h"

#include <gtest/gtest.h>

namespace pbr {
namespace {

LiveTxOnlyEscalationInput BaseReadyInput() {
  LiveTxOnlyEscalationInput in;
  in.has_circuit_reach = true;
  in.direct_active = true;
  in.active_session_id = "call:1";
  in.media_session_id = "call:1";
  in.tx_audio_frames = kLiveTxOnlyEscalateMinTxFrames;
  in.direct_connected_at_ms = 1000;
  in.now_ms = 1000 + kLiveTxOnlyEscalateGraceMs;
  in.peer_nonempty = true;
  return in;
}

TEST(LiveTxOnlyEscalationTest, EscalatesWhenTxOnlyPastGrace) {
  EXPECT_TRUE(ShouldEscalateTxOnlyPair(BaseReadyInput()));
}

TEST(LiveTxOnlyEscalationTest, SkipsWhenAlreadyOnCircuit) {
  auto in = BaseReadyInput();
  in.media_path_kind = "circuit";
  EXPECT_FALSE(ShouldEscalateTxOnlyPair(in));
}

TEST(LiveTxOnlyEscalationTest, SkipsWhenRxPresent) {
  auto in = BaseReadyInput();
  in.rx_audio_frames = 1;
  EXPECT_FALSE(ShouldEscalateTxOnlyPair(in));
}

TEST(LiveTxOnlyEscalationTest, SkipsBeforeGrace) {
  auto in = BaseReadyInput();
  in.now_ms = in.direct_connected_at_ms + kLiveTxOnlyEscalateGraceMs - 1;
  EXPECT_FALSE(ShouldEscalateTxOnlyPair(in));
}

TEST(LiveTxOnlyEscalationTest, SkipsWhenRelayAttached) {
  auto in = BaseReadyInput();
  in.relay_attached = true;
  EXPECT_FALSE(ShouldEscalateTxOnlyPair(in));
}

TEST(LiveTxOnlyEscalationTest, SkipsWhenAlreadyDone) {
  auto in = BaseReadyInput();
  in.already_done = true;
  EXPECT_FALSE(ShouldEscalateTxOnlyPair(in));
}

TEST(LiveTxOnlyEscalationTest, NeverSoftMigratePathKind) {
  // V038: escalate is circuit Ensure, not media_relay SoftMigrate.
  auto in = BaseReadyInput();
  in.media_path_kind = "direct";
  EXPECT_TRUE(ShouldEscalateTxOnlyPair(in));
}

} // namespace
} // namespace pbr
