// live-sessions S2: today's call paths on the deterministic simulator (pp_live_testing) — the fixtures of
// call_live_sim_fixtures.h, checked here: a pair connects and reconnects, a guest attaches and reattaches, frames
// flow. The golden traces of today's behaviour (call_live_traces_*_test) are built on the same fixtures.
#include "feature/calls/tests/call_live_sim_fixtures.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace pbr {
namespace {

using live_sim::HopOnTheSimulatorTest;
using live_sim::PairOnTheSimulatorTest;
using live_testing::SimReceiver;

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

} // namespace
} // namespace pbr
