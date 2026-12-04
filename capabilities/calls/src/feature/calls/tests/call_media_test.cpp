#include "feature/calls/CallMedia.h"

#include "feature/calls/CallDirectPath.h"
#include "feature/calls/CallDirectPathQueries.h"
#include "feature/calls/tests/call_stack_compose_support.h"
#include "lib/calls/testing/InMemoryCallStores.h"
#include "lib/media/MediaEngineAdapter.h"
#include "amp/L1/Clock.h"

#include <gtest/gtest.h>

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace pbr {
namespace {

using pp::core::test::FakeCallMediaTransport;
using pp::core::test::FakeDialRegistry;

/** The device as a call's 1:1 path asks it (live-sessions S5c: a real path over a fake transport, no driver fake). */
class DirectQueries final : public CallDirectPathQueries {
public:
  const LiveCall* LiveCallOf(const std::string& call_id) const override { return live.Find(call_id); }
  CallMedia* CallMediaOf(const std::string& call_id) override {
    return media && media->CallId() == call_id ? media : nullptr;
  }
  Roe<std::optional<std::string>> PeerIdentityForCall(const std::string&) const override {
    return std::optional<std::string>("account:peer");
  }
  Roe<std::optional<std::string>> RelayIdentityForMeshPeerId(const std::string&, const std::string&) const override {
    return std::optional<std::string>("account:peer");
  }
  Roe<std::optional<std::string>> MeshPeerIdForAccount(const std::string&) const override {
    return std::optional<std::string>{};
  }
  LiveCalls live;
  CallMedia* media = nullptr;
};

class CallMediaTest : public ::testing::Test {
protected:
  void SetUp() override {
    engine_.SetSkipDeviceOpenForTest(true);
    with_seat_.engine = &port_;
    with_seat_.seat = &seat_;
    // Each call's 1:1 path is a real one over the fake transport (its start and its hand-off are what is looked at).
    with_seat_.make_direct = [this](const std::string& call_id, uint64_t, LiveSession& session,
                                    std::shared_ptr<std::atomic<bool>> carries) {
      auto path = std::make_unique<CallDirectPath>(call_id, queries_, sessions_, keys_, session, transport_,
                                                   mesh::PeerReachPorts{&dial_, nullptr, nullptr}, clock_, clock_);
      path->SetHopCarriesMediaFlag(std::move(carries));
      OwnerOutbox<DirectPathEvent>::Sink sink; // what the path asks to run next, recorded
      sink.emit = [this](DirectPathEvent event) { path_events_.push_back(std::move(event)); };
      path->SetOutbox(OwnerOutbox<DirectPathEvent>(std::move(sink)));
      return path;
    };
    no_seat_.engine = &port_;
  }
  void TearDown() override { engine_.Stop(); }

  MediaEngine engine_;
  MediaEngineAdapter port_{engine_};
  LiveMediaClaim seat_;
  InMemoryCallSessionStore sessions_;
  InMemoryCallMediaKeyStore keys_;
  FakeCallMediaTransport transport_;
  FakeDialRegistry dial_;
  pp::adp::VirtualClock clock_{1'000};
  DirectQueries queries_;
  std::vector<DirectPathEvent> path_events_;
  CallMediaResources with_seat_;
  CallMediaResources no_seat_;
};

// A call's media runs the one engine for that call: it takes the seat and starts the engine.
TEST_F(CallMediaTest, StartTakesTheSeatAndRunsTheEngineOnThePath) {
  CallMedia call("call:1", with_seat_);
  ASSERT_TRUE(call.StartEngine(CallMediaPath::Direct, [](const MediaEngine::MediaPacket&) {}));
  EXPECT_TRUE(seat_.IsBound("call:1"));
  EXPECT_EQ(engine_.ActiveSessionId(), "call:1");
  const uint64_t direct_epoch = seat_.Epoch();

  // Direct → Hop on the same call re-points the running engine; the seat stays this call's.
  ASSERT_TRUE(call.StartEngine(CallMediaPath::Hop, [](const MediaEngine::MediaPacket&) {}));
  EXPECT_TRUE(seat_.IsBound("call:1"));
  EXPECT_GT(seat_.Epoch(), direct_epoch) << "a release posted before the re-point cannot stop it";
  EXPECT_EQ(engine_.ActiveSessionId(), "call:1");
}

// Another call starting media takes the seat from the first (one call owns media at a time).
TEST_F(CallMediaTest, ASecondCallTakesTheSeat) {
  CallMedia first("call:1", with_seat_);
  CallMedia second("call:2", with_seat_);
  ASSERT_TRUE(first.StartEngine(CallMediaPath::Direct, [](const MediaEngine::MediaPacket&) {}));
  ASSERT_TRUE(second.StartEngine(CallMediaPath::Direct, [](const MediaEngine::MediaPacket&) {}));
  EXPECT_TRUE(seat_.IsBound("call:2"));
  EXPECT_FALSE(seat_.IsBound("call:1"));
  EXPECT_EQ(engine_.ActiveSessionId(), "call:2");
}

TEST_F(CallMediaTest, WithoutASeatOnlyTheEngineIsDriven) {
  CallMedia call("call:1", no_seat_);
  ASSERT_TRUE(call.StartEngine(CallMediaPath::Direct, [](const MediaEngine::MediaPacket&) {}));
  EXPECT_EQ(engine_.ActiveSessionId(), "call:1");
  call.StopEngine("test");
  EXPECT_FALSE(engine_.IsActive());
}

// The call starts on the direct path through its media: the claim first, then its 1:1 path's start.
TEST_F(CallMediaTest, BeginDirectTakesTheSeatThenStartsTheOneToOnePath) {
  CallMedia call("call:1", with_seat_);
  queries_.media = &call;
  ASSERT_TRUE(call.BeginDirect("account:peer", true));
  EXPECT_TRUE(seat_.IsBound("call:1"));
  ASSERT_NE(call.DirectIfBuilt(), nullptr);
  ASSERT_EQ(path_events_.size(), 1u);
  const auto* start = std::get_if<direct_event::StartOfferer>(&path_events_.front());
  ASSERT_NE(start, nullptr) << "its offerer start was scheduled";
  EXPECT_EQ(start->call_id, "call:1");
  EXPECT_EQ(start->peer, "account:peer");
  queries_.media = nullptr;
}

// Direct → Hop hand-off: once the hop runs the call, the call's media drops the 1:1 transport — only while this call
// holds the seat (the session's check, MayHandOffPair).
TEST_F(CallMediaTest, ReleaseDirectOnlyWhileTheCallHoldsTheSeat) {
  CallMedia call("call:1", with_seat_);
  ASSERT_NE(call.Direct(), nullptr); // the call ran 1:1 first
  call.HoldSeatForHop();
  call.ReleaseDirect();
  EXPECT_EQ(transport_.detach_calls, 1) << "the 1:1 transport dropped";

  CallMedia other("call:2", with_seat_);
  other.HoldSeatForHop(); // another call took the seat
  call.ReleaseDirect();
  EXPECT_EQ(transport_.detach_calls, 1) << "not this call's transport to drop any more";
}

// A call already on the hop (the call's path, which LiveCall keeps) never goes back to Direct; with no group path,
// a join stays 1:1. (Which joins the group path takes is its own: call_hop_path_test, the hop_v050 traces.)
TEST_F(CallMediaTest, GroupIsOneWayAndNoGroupPathMeansDirect) {
  CallMedia call("call:1", no_seat_);
  EXPECT_EQ(call.DecideOnRemoteAccept(2, "account:bob", CallMediaPath::Undecided), CallMediaPath::Direct);
  EXPECT_EQ(call.DecideOnRemoteAccept(2, "account:bob", CallMediaPath::Hop), CallMediaPath::Hop) << "group is one-way";
  EXPECT_EQ(call.DecideOnLocalAccept(5, std::nullopt), CallMediaPath::Direct) << "no group path wired";
  EXPECT_FALSE(call.HopAttached());
  EXPECT_FALSE(call.HopInFlight());
  EXPECT_FALSE(call.ExpectsHop());
}

} // namespace
} // namespace pbr
