// live-sessions S4: the port a live session asks its product's choices through (ILivePolicy, DESIGN § Ports) — the
// recovery's backoff rule live reads, and the fake products' tests write their policy with.
#include "feature/live/ILivePolicy.h"
#include "feature/live/testing/FakeLivePolicy.h"

#include <gtest/gtest.h>

#include <chrono>
#include <string>
#include <vector>

namespace pbr {
namespace {

using live_testing::FakeLivePolicy;
using std::chrono::milliseconds;

TEST(LivePolicyTest, ARecoverysBackoffFollowsItsListAndKeepsItsLastEntry) {
  LiveRecovery recovery;
  recovery.quick_attempts = 3;
  recovery.backoff = {milliseconds(500), milliseconds(1'000), milliseconds(2'000)};
  EXPECT_EQ(recovery.BackoffAfter(1), milliseconds(500));
  EXPECT_EQ(recovery.BackoffAfter(2), milliseconds(1'000));
  EXPECT_EQ(recovery.BackoffAfter(3), milliseconds(2'000));
  EXPECT_EQ(recovery.BackoffAfter(4), milliseconds(2'000)) << "past the list: its last entry";
  EXPECT_EQ(recovery.BackoffAfter(40), milliseconds(2'000));
  EXPECT_EQ(recovery.BackoffAfter(0), milliseconds(500)) << "no attempt yet reads as the first";
}

TEST(LivePolicyTest, ARecoveryWithNoBackoffWaitsNothing) {
  const LiveRecovery recovery;
  EXPECT_EQ(recovery.quick_attempts, 0);
  EXPECT_EQ(recovery.BackoffAfter(1), milliseconds(0));
  EXPECT_EQ(recovery.steady_retry, milliseconds(0));
}

TEST(LivePolicyTest, TheFakeAnswersWhatTheTestSetAndRecordsEachAsk) {
  FakeLivePolicy policy;
  const ILivePolicy& port = policy;

  // Unset: the pair's default policy, moves only up (no way back to a pair), every quote accepted.
  const LivePathPolicy path = port.PathPolicy("session:1");
  EXPECT_TRUE(path.punch_at_start);
  EXPECT_TRUE(path.upgrade_to_direct);
  EXPECT_FALSE(path.relay_only);
  EXPECT_TRUE(port.MayMigrate("session:1", LiveMigration::PairToRelay));
  EXPECT_FALSE(port.MayMigrate("session:1", LiveMigration::RelayToPair));
  EXPECT_TRUE(port.MayMigrate("session:1", LiveMigration::RelayMove));
  EXPECT_TRUE(port.RelayCandidates("session:1").empty());
  LiveRelayQuote quote;
  quote.rate = 2.5;
  EXPECT_TRUE(port.QuoteGate("session:1")(quote));

  // Set: what the test wrote, per session where it is a function.
  policy.path_policy = [](const LiveSessionId& session) {
    LivePathPolicy out;
    out.relay_only = session == "session:2";
    return out;
  };
  policy.relay_to_pair = true;
  LiveRelayCandidate relay;
  relay.peer_id = "12D3KooWRelay";
  policy.relay_candidates = {relay};
  policy.quote_gate = [](const LiveRelayQuote& q) -> Roe<void> {
    if (q.rate > 0) {
      return Error("paid relay");
    }
    return {};
  };
  policy.recovery.quick_attempts = 2;
  policy.liveness.quiet_ms = 3'000;
  EXPECT_FALSE(port.PathPolicy("session:1").relay_only);
  EXPECT_TRUE(port.PathPolicy("session:2").relay_only);
  EXPECT_TRUE(port.MayMigrate("session:2", LiveMigration::RelayToPair));
  ASSERT_EQ(port.RelayCandidates("session:2").size(), 1u);
  EXPECT_EQ(port.RelayCandidates("session:2").front().peer_id, "12D3KooWRelay");
  const LiveQuoteGate gate = port.QuoteGate("session:2");
  EXPECT_FALSE(gate(quote));
  quote.rate = 0;
  EXPECT_TRUE(gate(quote));
  EXPECT_EQ(port.Recovery("session:2", LiveLoss::RelaySeat).quick_attempts, 2);
  EXPECT_EQ(port.Liveness("session:2").quiet_ms, 3'000);

  EXPECT_EQ(policy.asks.front(), "PathPolicy session:1");
  EXPECT_EQ(policy.asks.back(), "Liveness session:2");
  EXPECT_EQ(policy.asks.size(), 14u);
}

} // namespace
} // namespace pbr
