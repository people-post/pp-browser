// live-sessions S3: a session's seat on a media relay — the seat request, the attach through the mesh's own, the frame
// reader and the subscriptions, the transport-loss watch — on the simulator (manual clock, one queue).
#include "feature/live/LiveRelaySeat.h"
#include "feature/live/testing/LiveSim.h"
#include "feature/live/testing/SimEngine.h"
#include "feature/live/testing/SimNet.h"
#include "feature/live/testing/SimPair.h"
#include "feature/live/testing/SimRelay.h"
#include "mesh/types/MediaChannel.h"

#include "common/runtime/OwnerOutbox.h"
#include "common/runtime/OwnerTasks.h"

#include <gtest/gtest.h>

#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "common/MeshAlias.h"

namespace pbr::live_testing {
namespace {

/** Two devices on one relay: A takes its seat through a LiveRelaySeat whose events come back on the owner's queue. */
class LiveRelaySeatTest : public ::testing::Test {
protected:
  void SetUp() override {
    net_.AddEndpoint("relay", "peerRelay", "1.2.3.4");
    for (const std::string name : {"A", "B"}) {
      net_.AddEndpoint(name, "peer" + name, name == "A" ? "10.0.0.1" : "10.0.0.2");
      net_.Connect(name, "relay", SimLinkSpec{25, 0, 0});
    }
    relays_.Add(relay_);
    seat_.SetOutbox(MakeOwnerOutbox<LiveRelaySeatEvent>(tasks_, [this](LiveRelaySeatEvent& event) {
      if (auto* attached = std::get_if<live_seat_event::Attached>(&event)) {
        seat_.OnAttached(*attached);
      } else if (auto* lost = std::get_if<live_seat_event::TransportLost>(&event)) {
        if (seat_.IsCurrent(*lost)) {
          ++losses_;
        }
      }
    }));
  }
  void TearDown() override { relays_.Remove(relay_); }

  mesh::MediaRelayAttachRequest Request() const {
    return LiveRelaySeat::Request(LiveRole::PublisherAndSubscriber, "session:sim", 2, 32'000, 32'000, "peerRelay",
                                  "/ip4/1.2.3.4/udp/443/p2p/peerRelay");
  }

  /** A takes its seat; the answer, as the seat hands it to `done` on the owner. */
  std::optional<live_seat_event::Attached> Attach() {
    std::optional<live_seat_event::Attached> answer;
    seat_.Attach(Request(), {}, [&](const live_seat_event::Attached& a) { answer = a; });
    sim_.AdvanceUntil([&] { return answer.has_value(); }, 20'000);
    return answer;
  }

  LiveSim sim_{17};
  pp::OwnerTasks tasks_{sim_.Owner()};
  SimNet net_{sim_};
  SimRelays relays_;
  SimRelay relay_{net_, SimRelaySpec{"relay", 4}};
  SimRelayClient a_{net_, relays_, "A"};
  SimDial a_dial_{net_, "A"};
  LiveRelaySeat seat_{[this]() {
    mesh::MediaRelayAttachPorts ports;
    ports.relay = &a_;
    ports.dial = &a_dial_;
    return ports;
  }};
  int losses_ = 0;
};

TEST_F(LiveRelaySeatTest, TheSeatRequestPassesTheRatesAndTheSessionIsTheAuth) {
  const mesh::MediaRelayAttachRequest request = Request();
  EXPECT_EQ(request.session_id, "session:sim");
  EXPECT_EQ(request.auth, "session:sim");
  EXPECT_EQ(request.hop_peer_id, "peerRelay");
  EXPECT_EQ(request.quote.participants, 2);
  EXPECT_EQ(request.quote.want_up_bps, 32'000);
  EXPECT_EQ(request.quote.want_down_bps, 32'000);
  const mesh::MediaRelayAttachRequest publisher =
      LiveRelaySeat::Request(LiveRole::Publisher, "s", 3, 64'000, 64'000, "peerRelay", "");
  EXPECT_EQ(publisher.quote.participants, 3);
  EXPECT_EQ(publisher.quote.want_up_bps, 64'000);
  EXPECT_EQ(publisher.quote.want_down_bps, 0) << "a publisher receives nothing";
}

TEST_F(LiveRelaySeatTest, AnAttachIsAnsweredOnTheOwnerOnce) {
  const auto answer = Attach();
  ASSERT_TRUE(answer.has_value());
  EXPECT_TRUE(answer->ok) << answer->error;
  EXPECT_TRUE(a_.IsAttached());
  EXPECT_EQ(relay_.SeatsOf("session:sim"), std::vector<std::string>{"peerA"});
  seat_.OnAttached(*answer); // handed back again (a stale event): its done ran once already
}

TEST_F(LiveRelaySeatTest, ARefusedAttachSaysWhy) {
  relay_.RefuseQuotes(mesh::MediaRelayErr::HopRefused, "scope");
  const auto answer = Attach();
  ASSERT_TRUE(answer.has_value());
  EXPECT_FALSE(answer->ok);
  EXPECT_FALSE(answer->error.empty());
}

TEST_F(LiveRelaySeatTest, ItsSubscriptionsBringTheStreamsItAskedFor) {
  ASSERT_TRUE(Attach()->ok);
  seat_.StartReading();
  seat_.Subscribe(4242, mesh::VideoChannel(mesh::kDefaultVideoLevel));
  sim_.Advance(100);
  EXPECT_TRUE(relay_.Subscribed("peerA", 4242, mesh::kMediaChannelAudio));
  EXPECT_TRUE(relay_.Subscribed("peerA", 4242, mesh::VideoChannel(mesh::kDefaultVideoLevel)));
}

TEST_F(LiveRelaySeatTest, ATransportLossIsReportedToTheCurrentWatchOnly) {
  ASSERT_TRUE(Attach()->ok);
  seat_.WatchLoss();
  EXPECT_TRUE(seat_.IsWatching());
  relay_.DropSession("peerA");
  sim_.Advance(100);
  EXPECT_EQ(losses_, 1);

  ASSERT_TRUE(Attach()->ok);
  seat_.UnwatchLoss(); // the mesh rewires: a loss from before is stale
  EXPECT_FALSE(seat_.IsWatching());
  relay_.DropSession("peerA");
  sim_.Advance(100);
  EXPECT_EQ(losses_, 1) << "nobody watches: nothing reported";

  ASSERT_TRUE(Attach()->ok);
  seat_.WatchLoss();
  seat_.Detach(); // the owner leaves the relay itself: not a lost transport
  sim_.Advance(100);
  EXPECT_EQ(losses_, 1);
}

} // namespace
} // namespace pbr::live_testing
