// live-sessions S2: golden traces of today's 1:1 path (CallDirectPath) on the deterministic simulator — what the path
// reports up and the frames each end got, per scenario (PHASES S2), in live_traces/pair_*.trace. Each later step keeps
// them equal or changes them in a named commit with the reason (LS004); PP_UPDATE_LIVE_TRACES=1 rewrites them.
//
// A is the device under test (the offerer, CallDirectPath over the simulated pair transport, dial registry and circuit
// reach); B is a scripted answerer. Both send a frame every 40 ms once connected; a trace counts what reached each end
// per window (`frames B:25`), not each frame. Pinned as today's paths do it, oddities included: the first connect
// reports `connected` twice, the relayed standby is tried 5 s after a connect.
#include "feature/calls/tests/call_live_sim_fixtures.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace pbr {
namespace {

using live_sim::FrameTally;
using live_sim::MatchesGoldenTrace;
using live_testing::SimLinkSpec;
using live_testing::SimNat;
using live_testing::SimPathKind;

class PairTraceTest : public live_sim::PairOnTheSimulatorTest {
protected:
  /**
   * The frames each end got since the last tally, and A's people as its screen reads them (S5c's pin: the call's live
   * session's view; a 1:1 call has no group path, so nobody reads as quiet), into the trace.
   */
  void Tally() {
    tally_.Note({"A", "B"});
    live_sim::NotePeople(sim_, "A", sessions_, kCall, "account:local", live_session_.View());
  }
  std::string Golden() { return sim_.Trace().GoldenText(live_sim::PerFrameLines()); }
  bool LiveOn(LiveLinkKind kind) const { return DirectLive() && a_.ActiveLinkKind() == kind; }

  /** A places the call; once it is live both ends talk. */
  void ConnectAndTalk(int64_t budget_ms = 5'000) {
    PlaceAndStart();
    ASSERT_TRUE(sim_.AdvanceUntil([&] { return DirectLive(); }, budget_ms)) << sim_.Trace().Text();
    a_send_.Start();
    b_send_.Start();
  }

  /** The end of a scenario: what each end got last, the senders stopped, the trace against its golden file. */
  void Finish(const std::string& name) {
    Tally();
    a_send_.Stop();
    b_send_.Stop();
    EXPECT_TRUE(MatchesGoldenTrace(name, Golden()));
  }

  FrameTally tally_{sim_};
};

// --- Connect -----------------------------------------------------------------------------------------------------

TEST_F(PairTraceTest, ConnectDirect) {
  ConnectAndTalk();
  EXPECT_EQ(a_.ActiveLinkKind(), LiveLinkKind::Direct);
  sim_.Advance(1'000);
  Tally();
  sim_.Advance(9'000); // the relayed standby's first try (5 s after the connect): no circuit to the peer
  Finish("pair_connect_direct");
}

TEST_F(PairTraceTest, ConnectPunched) {
  net_.SetNat("A", "B", SimNat::PunchNeeded); // a dial never lands; a punch does
  ConnectAndTalk(20'000);
  EXPECT_EQ(a_.ActiveLinkKind(), LiveLinkKind::Direct);
  sim_.Advance(1'000);
  Tally();
  sim_.Advance(9'000);
  Finish("pair_connect_punched");
}

TEST_F(PairTraceTest, ConnectCircuit) {
  net_.SetNat("A", "B", SimNat::CircuitOnly); // neither lands: only the relayed path carries the pair
  net_.Connect("A", "B", SimLinkSpec{30, 0, 0}, SimPathKind::Relayed);
  ConnectAndTalk(20'000);
  EXPECT_EQ(a_.ActiveLinkKind(), LiveLinkKind::Relayed);
  sim_.Advance(1'000);
  Tally();
  sim_.Advance(9'000); // on the relay: the direct upgrade's punches (3 s after) find the NAT closed
  Finish("pair_connect_circuit");
}

// --- A path that goes ---------------------------------------------------------------------------------------------

TEST_F(PairTraceTest, LinkDropAndQuietRebind) {
  // K011: the call's path goes with no standby, but the peer is still Connected on a relayed link (another use of it):
  // the offerer moves the call there at once and nobody hears Reconnecting. On the relay, its upgrade punch (3 s later)
  // takes the call back onto the direct path once that is up again.
  net_.Connect("A", "B", SimLinkSpec{30, 0, 0}, SimPathKind::Relayed);
  ConnectAndTalk();
  sim_.Advance(1'000);
  net_.SetAssociated("A", "B", SimPathKind::Relayed, true);
  Tally();
  net_.SetLinkUp("A", "B", false);
  sim_.Advance(2'000);
  EXPECT_EQ(a_.ActiveLinkKind(), LiveLinkKind::Relayed);
  Tally();
  net_.SetLinkUp("A", "B", true);
  sim_.Advance(10'000);
  Finish("pair_link_drop_quiet_rebind");
}

TEST_F(PairTraceTest, LinkDropReconnects) {
  // No other link: Reconnecting, the offerer re-anchors every 2 s, the link comes back inside the window (K014).
  ConnectAndTalk();
  sim_.Advance(1'000);
  Tally();
  net_.SetLinkUp("A", "B", false);
  sim_.Advance(6'000);
  Tally();
  net_.SetLinkUp("A", "B", true);
  ASSERT_TRUE(sim_.AdvanceUntil([&] { return LiveOn(LiveLinkKind::Direct); }, 10'000)) << sim_.Trace().Text();
  sim_.Advance(2'000);
  Finish("pair_link_drop_reconnects");
}

TEST_F(PairTraceTest, LinkGoneDropsTheCall) {
  // No link back within the reconnect window: the call drops (K014: a connected call drops, it never times out).
  ConnectAndTalk();
  sim_.Advance(1'000);
  Tally();
  net_.SetLinkUp("A", "B", false);
  sim_.Advance(35'000);
  Finish("pair_link_gone_drops");
}

TEST_F(PairTraceTest, ReanchorAfterAnAddressChange) {
  // K012-K014: A roams (its address changes; every association through it is gone at both ends) and its network
  // monitor says so; the call re-anchors once the links settle.
  ConnectAndTalk();
  sim_.Advance(1'000);
  Tally();
  net_.MoveEndpoint("A", "198.51.100.7");
  OnCallsOwner([&] { bridge_->OnLocalNetworkChanged(); });
  ASSERT_TRUE(sim_.AdvanceUntil([&] { return LiveOn(LiveLinkKind::Direct) && sim_.ElapsedMs() > 3'000; }, 20'000))
      << sim_.Trace().Text();
  sim_.Advance(2'000);
  Finish("pair_reanchor_after_move");
}

// --- The relayed standby and TX-only ---------------------------------------------------------------------------------

TEST_F(PairTraceTest, RelayedStandbyAndItsFailover) {
  // K003 / K013: a direct call gets a relayed standby from its offerer 5 s in; when the direct path goes the call is
  // on the standby at once, both ends, no Reconnecting; the offerer's upgrade punch (3 s later) takes it back onto the
  // direct path once that is up again, and a relayed standby is kept behind it.
  net_.Connect("A", "B", SimLinkSpec{30, 0, 0}, SimPathKind::Relayed);
  ConnectAndTalk();
  ASSERT_TRUE(sim_.AdvanceUntil([&] { return a_.StandbyLinkKind() == LiveLinkKind::Relayed; }, 10'000))
      << sim_.Trace().Text();
  sim_.Advance(1'000);
  Tally();
  net_.SetLinkUp("A", "B", false);
  sim_.Advance(2'000);
  EXPECT_EQ(a_.ActiveLinkKind(), LiveLinkKind::Relayed);
  Tally();
  net_.SetLinkUp("A", "B", true);
  sim_.Advance(10'000);
  Finish("pair_relayed_standby_failover");
}

TEST_F(PairTraceTest, TxOnlyEscalatesOntoACircuit) {
  // k3-4: A's frames go out, none come back (B is silent); the escalation builds a circuit under the live call and
  // moves onto it (make before break). The trigger is the engine's counters on real threads, so the test fires it
  // (EscalateTxOnlyForTest) at the time the check would.
  net_.Connect("A", "B", SimLinkSpec{30, 0, 0}, SimPathKind::Relayed);
  PlaceAndStart();
  ASSERT_TRUE(sim_.AdvanceUntil([&] { return DirectLive(); }, 5'000)) << sim_.Trace().Text();
  a_send_.Start();
  sim_.Advance(2'000);
  Tally();
  OnCallsOwner([&] { bridge_->EscalateTxOnlyForTest(kCall); });
  ASSERT_TRUE(sim_.AdvanceUntil([&] { return LiveOn(LiveLinkKind::Relayed); }, 10'000)) << sim_.Trace().Text();
  b_send_.Start();
  sim_.Advance(2'000);
  Finish("pair_tx_only_escalation");
}

} // namespace
} // namespace pbr
