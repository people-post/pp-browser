// live-sessions S2: today's call paths on the deterministic simulator (pp_live_testing) — the fixtures of
// call_live_sim_fixtures.h, checked here: a pair connects and reconnects, a guest attaches and reattaches, frames
// flow. The golden traces of today's behaviour (call_live_traces_*_test) are built on the same fixtures.
#include "feature/calls/tests/call_live_sim_fixtures.h"
#include "lib/live/CallDirectPathLogic.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace pbr {
namespace {

using live_sim::HopOnTheSimulatorTest;
using live_sim::PairOnTheSimulatorTest;
using live_testing::SimLinkSpec;
using live_testing::SimNat;
using live_testing::SimPathKind;
using live_testing::SimReceiver;
using live_testing::SimRelayClient;

TEST_F(PairOnTheSimulatorTest, APairConnectsDirectAndFramesFlowBothWays) {
  PlaceAndStart();
  ASSERT_TRUE(sim_.AdvanceUntil([&] { return DirectLive(); }, 5'000)) << sim_.Trace().Text();
  EXPECT_EQ(a_.ActiveLinkKind(), CallMediaLinkKind::Direct);
  EXPECT_GE(sim_.Trace().Count("A", "report connected"), 1u);
  EXPECT_EQ(sim_.Trace().Count("B", "connected"), 1u);
  EXPECT_EQ(sim_.Trace().Count("A", "dialed B"), 1u) << "an open pair: the dial reached it";

  const size_t a_got_before = sim_.Trace().Count("A", "frame-in from=B");
  a_send_.Start();
  b_send_.Start();
  sim_.Advance(1'000);
  EXPECT_EQ(b_got_.From("A"), 25u) << "26 sent (0..1000 ms), the last still on its way";
  EXPECT_EQ(sim_.Trace().Count("A", "frame-in from=B") - a_got_before, 25u);
  EXPECT_EQ(sim_.Trace().Count("A", "report dropped"), 0u);
}

TEST_F(PairOnTheSimulatorTest, ALinkThatGoesAndComesBackIsReconnectedOnManualTime) {
  PlaceAndStart();
  ASSERT_TRUE(sim_.AdvanceUntil([&] { return DirectLive(); }, 5'000)) << sim_.Trace().Text();
  a_send_.Start();
  sim_.Advance(400);
  const size_t before = b_got_.From("A");
  ASSERT_GT(before, 0u);

  const size_t connected = sim_.Trace().Count("A", "report connected");
  net_.SetLinkUp("A", "B", false);
  sim_.Advance(1'500);
  EXPECT_EQ(sim_.Trace().Count("A", "path lost"), 1u);
  EXPECT_EQ(sim_.Trace().Count("A", "report progress Reconnecting"), 1u)
      << sim_.Trace().TextWithout({"frame-in", "got"});
  EXPECT_EQ(b_got_.From("A"), before) << "nothing crosses a path that is down";

  net_.SetLinkUp("A", "B", true);
  ASSERT_TRUE(
      sim_.AdvanceUntil([&] { return DirectLive() && a_.ActiveLinkKind() == CallMediaLinkKind::Direct; }, 25'000))
      << sim_.Trace().TextWithout({"frame-in", "got"});
  EXPECT_EQ(sim_.Trace().Count("A", "migrated"), 1u) << "the offerer moved the call onto the link it reached again";
  EXPECT_EQ(sim_.Trace().Count("B", "path changed"), 1u);
  EXPECT_EQ(sim_.Trace().Count("A", "report connected"), connected + 1);
  sim_.Advance(100); // a frame A sent before its end was back is lost: count from here
  const size_t after = b_got_.From("A");
  sim_.Advance(400);
  EXPECT_EQ(b_got_.From("A"), after + 10) << "frames flow again";
  EXPECT_EQ(sim_.Trace().Count("A", "report dropped"), 0u);
}

TEST_F(PairOnTheSimulatorTest, AReconnectingCallsReanchorTriesAgain2sAfterAMiss) {
  // K014's re-anchor, pinned before live-sessions S4c moves it (the dials the offerer's reach makes, after the link
  // went): the re-anchor reaches at once; while the link is down the mesh's reach keeps dialing on its own (each dial
  // fails at the simulator's 3 s, the next 1.5 s later), so 1, 4500, 9000 ms. A network move then (K012) cancels the
  // reach in flight, which the re-anchor takes as a miss: its next reach comes the retry's 2 s later, at 11000, and the
  // mesh's cadence again from there. The settle's 2.5 s (CallLivePolicy::kPairNetworkSettle) never shows here: the miss's retry
  // replaces the settle's timer (as today's code does; a finding for S4c, kept).
  PlaceAndStart();
  ASSERT_TRUE(sim_.AdvanceUntil([&] { return DirectLive(); }, 5'000)) << sim_.Trace().Text();
  const int64_t down = sim_.ElapsedMs();
  net_.SetLinkUp("A", "B", false);
  std::vector<int64_t> dials;
  int seen = dial_.Dials();
  const auto run = [&](const int64_t until) {
    while (sim_.ElapsedMs() - down < until) {
      sim_.Advance(1);
      if (dial_.Dials() != seen) {
        seen = dial_.Dials();
        dials.push_back(sim_.ElapsedMs() - down);
      }
    }
  };
  run(9'000);
  net_.MoveEndpoint("A", "198.51.100.7");
  OnCallsOwner([&] { bridge_->OnLocalNetworkChanged(); });
  run(18'000);
  EXPECT_EQ(dials, (std::vector<int64_t>{1, 4'500, 9'000, 11'000, 15'500}))
      << sim_.Trace().TextWithout({"frame-in", "got"});
  EXPECT_EQ(sim_.Trace().Count("A", "report progress Reconnecting"), 1u);
}

// k3 / K013: a relayed call, Live, has its offerer punch for a direct link at +3 / +20 / +60 s — also when it got onto
// the relay by a failover onto its relayed standby (K003) or a quiet rebind (K011), not only at a connect.

TEST_F(PairOnTheSimulatorTest, AFailoverOntoTheRelayedStandbyTriesForDirectAgainAndMovesBack) {
  net_.Connect("A", "B", SimLinkSpec{30, 0, 0}, SimPathKind::Relayed);
  PlaceAndStart();
  ASSERT_TRUE(sim_.AdvanceUntil([&] { return a_.StandbyLinkKind() == CallMediaLinkKind::Relayed; }, 10'000))
      << sim_.Trace().Text();
  net_.SetLinkUp("A", "B", false);
  ASSERT_TRUE(sim_.AdvanceUntil([&] { return a_.ActiveLinkKind() == CallMediaLinkKind::Relayed; }, 1'000));
  const int64_t failed_over = sim_.ElapsedMs();
  net_.SetLinkUp("A", "B", true); // the direct path works again; nobody dials it
  ASSERT_TRUE(
      sim_.AdvanceUntil([&] { return DirectLive() && a_.ActiveLinkKind() == CallMediaLinkKind::Direct; }, 10'000))
      << sim_.Trace().TextWithout({"frame-in", "got"});
  EXPECT_GE(sim_.ElapsedMs() - failed_over, kDirectUpgradeDelaysMs[0]) << "the first upgrade punch, 3 s after";
  EXPECT_LE(sim_.ElapsedMs() - failed_over, kDirectUpgradeDelaysMs[0] + 500);
  EXPECT_EQ(sim_.Trace().Count("A", "reached B direct"), 1u) << "the upgrade's punch";
  EXPECT_EQ(sim_.Trace().Count("A", "report progress Reconnecting"), 0u);
}

TEST_F(PairOnTheSimulatorTest, AfterAFailoverAPunchTheNatRefusesIsTriedAgainAt20s) {
  net_.Connect("A", "B", SimLinkSpec{30, 0, 0}, SimPathKind::Relayed);
  PlaceAndStart();
  ASSERT_TRUE(sim_.AdvanceUntil([&] { return a_.StandbyLinkKind() == CallMediaLinkKind::Relayed; }, 10'000))
      << sim_.Trace().Text();
  net_.SetLinkUp("A", "B", false);
  ASSERT_TRUE(sim_.AdvanceUntil([&] { return a_.ActiveLinkKind() == CallMediaLinkKind::Relayed; }, 1'000));
  net_.SetNat("A", "B", SimNat::CircuitOnly); // the network under the call changed: no punch gets through
  net_.SetLinkUp("A", "B", true);
  ASSERT_TRUE(sim_.AdvanceUntil([&] { return sim_.Trace().Count("A", "reach peerB punch failed") == 1; }, 10'000))
      << sim_.Trace().TextWithout({"frame-in", "got"});
  const int64_t missed = sim_.ElapsedMs();
  EXPECT_EQ(a_.ActiveLinkKind(), CallMediaLinkKind::Relayed) << "the call stays on the relay";
  net_.SetNat("A", "B", SimNat::PunchNeeded); // a punch gets through again
  ASSERT_TRUE(
      sim_.AdvanceUntil([&] { return DirectLive() && a_.ActiveLinkKind() == CallMediaLinkKind::Direct; }, 30'000))
      << sim_.Trace().TextWithout({"frame-in", "got"});
  EXPECT_GE(sim_.ElapsedMs() - missed, kDirectUpgradeDelaysMs[1]) << "the second punch, 20 s after the miss";
  EXPECT_LE(sim_.ElapsedMs() - missed, kDirectUpgradeDelaysMs[1] + 500);
}

TEST_F(PairOnTheSimulatorTest, AQuietRebindOntoARelayedLinkTriesForDirectAgainAndMovesBack) {
  net_.Connect("A", "B", SimLinkSpec{30, 0, 0}, SimPathKind::Relayed);
  PlaceAndStart();
  ASSERT_TRUE(sim_.AdvanceUntil([&] { return DirectLive(); }, 5'000)) << sim_.Trace().Text();
  net_.SetAssociated("A", "B", SimPathKind::Relayed, true); // the peer is Connected on a relayed link too
  net_.SetLinkUp("A", "B", false);
  ASSERT_TRUE(sim_.AdvanceUntil([&] { return a_.ActiveLinkKind() == CallMediaLinkKind::Relayed; }, 1'000));
  const int64_t rebound = sim_.ElapsedMs();
  net_.SetLinkUp("A", "B", true);
  ASSERT_TRUE(
      sim_.AdvanceUntil([&] { return DirectLive() && a_.ActiveLinkKind() == CallMediaLinkKind::Direct; }, 10'000))
      << sim_.Trace().TextWithout({"frame-in", "got"});
  EXPECT_GE(sim_.ElapsedMs() - rebound, kDirectUpgradeDelaysMs[0]);
  EXPECT_LE(sim_.ElapsedMs() - rebound, kDirectUpgradeDelaysMs[0] + 500);
  EXPECT_EQ(sim_.Trace().Count("A", "report progress Reconnecting"), 0u);
}

// --- The group path ------------------------------------------------------------------------------------------------

TEST_F(HopOnTheSimulatorTest, AGuestAttachesThroughTheRelayAndEveryoneGetsEveryonesFrames) {
  ASSERT_TRUE(AttachC());
  ASSERT_TRUE(topo_->IsSfuAttached());
  EXPECT_EQ(relay_.SeatsOf(kCall), (std::vector<std::string>{"12D3KooWSimA", "12D3KooWSimB", "12D3KooWSimC"}));
  EXPECT_EQ(sim_.Trace().Count("C", "report media-attempted"), 1u);
  sim_.Advance(100); // C's subscriptions reach the relay

  StartC();
  for (auto& [name, member] : members_) {
    (void)name;
    member.sender->Start();
  }
  sim_.Advance(1'000);
  for (const std::string name : {"A", "B"}) {
    const SimReceiver& got = *members_[name].got;
    EXPECT_EQ(got.From("C"), 24u) << name << ": C's frames opened under the call's key (sent by 950 ms: 50 ms away)";
    EXPECT_EQ(got.From(name == std::string("A") ? "B" : "A"), 24u);
    EXPECT_EQ(got.Unopened(), 0u);
  }
  const auto channel = topo_->MediaChannelForTest();
  EXPECT_EQ(sim_.Trace().Count("C", "frame-in"), 48u) << "A's and B's, as the relay forwarded them";
  EXPECT_EQ(channel->UnopenedFrames(), 0u);
  EXPECT_GT(channel->LastFreshFrameMs(PublisherStreamIdForIdentity("account:A")), 0);
  EXPECT_GT(channel->LastFreshFrameMs(PublisherStreamIdForIdentity("account:B")), 0);
}

TEST_F(HopOnTheSimulatorTest, ADroppedRelaySessionIsReattachedOnManualTime) {
  ASSERT_TRUE(AttachC());
  sim_.Advance(100);
  StartC();
  members_["A"].sender->Start();
  sim_.Advance(400);
  const int attaches = c_client_->AttachCalls();

  relay_.DropSession("12D3KooWSimC");
  ASSERT_TRUE(sim_.AdvanceUntil([&] { return c_client_->AttachCalls() > attaches && c_client_->IsAttached(); }, 10'000))
      << sim_.Trace().TextWithout({"frame-in", "got"});
  EXPECT_EQ(sim_.Trace().Count("C", "session lost"), 1u);
  EXPECT_EQ(c_client_->ReaderStarts(), 2);
  sim_.Advance(200);
  const size_t a_had = members_["A"].got->From("C");
  sim_.Advance(400);
  EXPECT_EQ(members_["A"].got->From("C"), a_had + 10) << "C's frames reach A again";
  EXPECT_EQ(members_["A"].got->Unopened(), 0u);
}

TEST_F(HopOnTheSimulatorTest, AMeshStopAndStartUnderALiveCallReattachesThroughTheNewClient) {
  // The device's deps change under the call (unwatch, rewire, watch — SessionMesh::RefreshMeshCapabilities): the old
  // client's session goes while the path is unwatched, so no loss reaches it. The new client has no session for the
  // call: the path reattaches as for a lost session, at once, not at V067's cut-off 30 s later.
  ASSERT_TRUE(AttachC());
  sim_.Advance(100);
  StartC();
  members_["A"].sender->Start();
  sim_.Advance(400);
  const size_t live_reports = sim_.Trace().Count("C", "report progress Live");
  OnCallsOwner([&] {
    topo_->UnwatchRelay();
    hops_->SetMediaRelayDeps({});
    topo_->OnRelayDepsChanged();
  });
  c_client_.reset();
  sim_.Advance(500);
  c_client_ = std::make_unique<SimRelayClient>(net_, relays_, "C");
  OnCallsOwner([&] {
    topo_->UnwatchRelay();
    CallHopMediaRelayDeps deps;
    deps.relay = c_client_.get();
    deps.dial = &c_dial_;
    hops_->SetMediaRelayDeps(std::move(deps));
    topo_->OnRelayDepsChanged();
  });
  ASSERT_TRUE(
      sim_.AdvanceUntil([&] { return c_client_->IsAttached(); }, CallLivePolicy::kGuestReattachSlowRetry.count()))
      << sim_.Trace().TextWithout({"frame-in", "got"});
  EXPECT_EQ(c_client_->AttachCalls(), 1);
  EXPECT_EQ(c_client_->ReaderStarts(), 1);
  EXPECT_EQ(sim_.Trace().Count("C", "report progress Live"), live_reports + 1) << "the reattach reports Live";
  sim_.Advance(200);
  const size_t a_had = members_["A"].got->From("C");
  sim_.Advance(400);
  EXPECT_EQ(members_["A"].got->From("C"), a_had + 10) << "C's frames reach A again";
  EXPECT_EQ(members_["A"].got->Unopened(), 0u);
  EXPECT_EQ(sim_.Trace().Count("C", "report rejoin-wanted"), 0u);
}

TEST_F(HopOnTheSimulatorTest, ARewireThatKeepsTheClientAndItsSessionDoesNotReattach) {
  ASSERT_TRUE(AttachC());
  sim_.Advance(100);
  StartC();
  members_["A"].sender->Start();
  sim_.Advance(400);
  const int attaches = c_client_->AttachCalls();
  OnCallsOwner([&] {
    topo_->UnwatchRelay();
    CallHopMediaRelayDeps deps;
    deps.relay = c_client_.get();
    deps.dial = &c_dial_;
    hops_->SetMediaRelayDeps(std::move(deps));
    topo_->OnRelayDepsChanged();
  });
  const size_t a_had = members_["A"].got->From("C");
  sim_.Advance(2'000);
  EXPECT_EQ(c_client_->AttachCalls(), attaches) << "the session is still there: nothing to reattach";
  EXPECT_EQ(sim_.Trace().Count("C", "report progress Attaching"), 0u);
  EXPECT_EQ(members_["A"].got->From("C"), a_had + 50) << "C's frames went on reaching A";
}

TEST_F(HopOnTheSimulatorTest, AGuestReattachRunsAtOnceThenBacksOff400MsTimesNThenEvery3S) {
  // The guest reattach's schedule (pinned before ILivePolicy::Recovery answered it, live-sessions S4): the lost session
  // is tried again at once; a failed quick attempt n (1, 2) waits 400 ms × n before the next; once the three quick
  // attempts are spent, each next one comes the slow retry (3 s) after the last failed — every 3 s while the call is on
  // the hop (until S4b's fix it waited the last backoff, 1.2 s, first: every 4.2 s). The drop reaches C 25 ms after the
  // relay's; each attempt's quote is refused one round trip (2 × 25 ms) after it is asked.
  ASSERT_TRUE(AttachC());
  sim_.Advance(100);
  StartC();
  sim_.Advance(400);
  relay_.RefuseQuotes();
  const int quotes = c_client_->QuoteCalls();
  relay_.DropSession("12D3KooWSimC");
  const int64_t lost = sim_.ElapsedMs();
  std::vector<int64_t> asked;
  for (int n = 1; n <= 6; ++n) {
    ASSERT_TRUE(sim_.AdvanceUntil([&] { return c_client_->QuoteCalls() >= quotes + n; }, 10'000, 1))
        << n << "\n"
        << sim_.Trace().TextWithout({"frame-in", "got"});
    asked.push_back(sim_.ElapsedMs() - lost);
  }
  EXPECT_EQ(asked, (std::vector<int64_t>{25, 475, 1'325, 4'375, 7'425, 10'475}))
      << sim_.Trace().TextWithout({"frame-in", "got"});
  EXPECT_FALSE(c_client_->IsAttached());
  EXPECT_TRUE(topo_->IsAwaitingSfuRecovery());
}

} // namespace
} // namespace pbr
