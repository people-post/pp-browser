// live-sessions S5: a session's relay path (LiveRelayPath) — the streams the seat carries (announced and
// counted in, subscribed only while seated, a keyframe asked of each publisher once, a leaver's stream dropped, never our
// own) and the participants' liveness tick on the product's windows, its findings reported as LiveEvents. On the
// simulator's relay, a fake engine port and a recording outbox (nothing runs by itself).
#include "feature/live/LiveRelayPath.h"
#include "feature/live/testing/FakeLivePolicy.h"
#include "feature/live/testing/FakeParticipantsOwner.h"
#include "feature/live/testing/FakeLiveSignals.h"
#include "feature/live/testing/FakeSessionEngine.h"
#include "feature/live/testing/LiveSim.h"
#include "feature/live/testing/SimNet.h"
#include "feature/live/testing/SimPair.h"
#include "feature/live/testing/SimRelay.h"
#include "common/live/MediaRelayStream.h"
#include "mesh/types/MediaChannel.h"

#include "common/runtime/OwnerOutbox.h"
#include "common/runtime/OwnerTasks.h"

#include <gtest/gtest.h>

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>
#include "common/MeshAlias.h"

namespace pbr::live_testing {
namespace {

/** The relay seat's frame context the product passes in (any string: these tests pin no bytes). */
std::string RelayContext(const std::string& id) {
  return "relay-frames|" + id;
}

using std::chrono::milliseconds;

LiveLivenessWindows Windows() {
  LiveLivenessWindows windows;
  windows.quiet_ms = 3'000;
  windows.gone_ms = 30'000;
  windows.never_heard_gone_ms = 75'000;
  windows.quiet_together_ms = 1'000;
  windows.shut_out_ms = 10'000;
  windows.rejoin_wait_ms = 10'000;
  windows.rejoin_asks_max = 2;
  windows.slept_gap_ms = 60'000;
  windows.step_ms = 1'000;
  return windows;
}

/** This device ("A") in session "session:sim" with B and C, its seat on the simulator's relay. */
class LiveRelayPathTest : public ::testing::Test {
protected:
  void SetUp() override {
    net_.AddEndpoint("relay", "peerRelay", "1.2.3.4");
    net_.AddEndpoint("A", "peerA", "10.0.0.1");
    net_.Connect("A", "relay", SimLinkSpec{25, 0, 0});
    relays_.Add(relay_);
    seat_.SetOutbox(MakeOwnerOutbox<LiveRelaySeatEvent>(tasks_, [this](LiveRelaySeatEvent& event) {
      if (auto* attached = std::get_if<live_seat_event::Attached>(&event)) {
        seat_.OnAttached(*attached);
      }
    }));
    for (const char* who : {"B", "C"}) {
      participants_.table.Admit(who, LiveRole::PublisherAndSubscriber);
    }
    LiveRelayPathPorts ports;
    ports.self = []() { return std::optional<LiveParticipantId>("A"); };
    ports.people_known = [this]() { return people_known_; };
    ports.video_channel = mesh::VideoChannel(mesh::kDefaultVideoLevel);
    path_.SetPorts(std::move(ports));
    OwnerOutbox<LiveRelayPathEvent>::Sink sink;
    sink.emit = [](LiveRelayPathEvent) {};
    sink.after = [this](milliseconds delay, LiveRelayPathEvent event) {
      due_.push_back({delay, std::get<live_relay_path_event::LivenessDue>(event)});
      return static_cast<pp::OwnerExecutor::TimerId>(due_.size());
    };
    sink.cancel = [this](pp::OwnerExecutor::TimerId id) { cancelled_.push_back(id); };
    path_.SetOutbox(OwnerOutbox<LiveRelayPathEvent>(std::move(sink)));
    OwnerOutbox<LiveEvent>::Sink events;
    events.emit = [this](LiveEvent event) { events_.push_back(std::move(event)); };
    path_.SetEvents(OwnerOutbox<LiveEvent>(std::move(events)));
  }
  void TearDown() override { relays_.Remove(relay_); }

  /** A takes its seat and the engine runs the session on it. */
  void Seat() {
    bool done = false;
    seat_.Attach(LiveRelaySeat::Request(LiveRole::PublisherAndSubscriber, "session:sim", 3, 32'000, 64'000, "peerRelay",
                                        "/ip4/1.2.3.4/udp/443/p2p/peerRelay"),
                 {}, [&](const live_seat_event::Attached& answer) { done = answer.ok; });
    sim_.AdvanceUntil([&] { return done; }, 20'000);
    ASSERT_TRUE(done);
    ASSERT_TRUE(engine_.StartDuplex("session:sim", {}));
  }
  bool Subscribed(const LiveParticipantId& who) const {
    return relay_.Subscribed("peerA", PublisherStreamIdForIdentity(who), mesh::VideoChannel(mesh::kDefaultVideoLevel));
  }
  std::vector<LiveParticipantId> KeyframesAsked() const {
    std::vector<LiveParticipantId> asked;
    for (const auto& sent : signals_.sent) {
      if (std::holds_alternative<LiveKeyframeWanted>(sent.signal)) {
        asked.insert(asked.end(), sent.to.begin(), sent.to.end());
      }
    }
    return asked;
  }

  LiveSim sim_{23};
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
  FakeSessionEngine engine_;
  std::shared_ptr<LiveEngineHandle> handle_ = std::make_shared<LiveEngineHandle>("session:sim", engine_);
  LiveFrameChannel channel_{"session:sim", RelayContext("session:sim"), handle_, nullptr, sim_.Clock()};
  ParticipantLivenessWatch liveness_{Windows()};
  FakeLiveSignals signals_;
  /** The product can vouch for its people now (calls: its rows read). */
  bool people_known_ = true;
  /** The session's participants, as the product admitted them (A is this device: the path never takes it as one). */
  FakeParticipantsOwner participants_;
  std::shared_ptr<LiveKeyRing> keys_ = std::make_shared<LiveKeyRing>();
  FakeLivePolicy policy_;
  LiveRelayPath path_{"session:sim", channel_,  seat_,    *handle_, keys_,
                      participants_, liveness_, signals_, policy_,  sim_.Clock()};
  struct Due {
    milliseconds delay;
    live_relay_path_event::LivenessDue due;
  };
  std::vector<Due> due_;
  std::vector<pp::OwnerExecutor::TimerId> cancelled_;
  /** The session's events, as its outbox hands them up. */
  std::vector<LiveEvent> events_;
};

TEST_F(LiveRelayPathTest, StreamsAreSubscribedOnlyWhileSeatedAndEachPublisherIsAskedForAKeyframeOnce) {
  path_.OnSignal(LiveSeatNotice{"peerRelay", "", 4242}, /*seated=*/false);
  path_.SyncSubscriptions(/*seated=*/false);
  EXPECT_EQ(channel_.RemoteStreams(), std::vector<uint32_t>{4242}) << "an announced publisher is noted at once";
  EXPECT_FALSE(Subscribed("B")) << "not seated: nothing is subscribed";
  EXPECT_TRUE(signals_.sent.empty());

  Seat();
  channel_.SetLocalStreamId(PublisherStreamIdForIdentity("A"));
  path_.SyncSubscriptions(/*seated=*/true);
  sim_.Advance(100);
  EXPECT_TRUE(Subscribed("B"));
  EXPECT_TRUE(Subscribed("C"));
  EXPECT_FALSE(Subscribed("A")) << "never our own stream";
  EXPECT_TRUE(relay_.Subscribed("peerA", 4242, mesh::VideoChannel(mesh::kDefaultVideoLevel)))
      << "the announced one too";
  EXPECT_EQ(KeyframesAsked(), (std::vector<LiveParticipantId>{"B", "C"}))
      << "each counted publisher once (V034); the announced stream names nobody the product counts";
  for (const auto& sent : signals_.sent) {
    EXPECT_EQ(sent.session, "session:sim");
  }

  path_.SyncSubscriptions(/*seated=*/true);
  EXPECT_EQ(KeyframesAsked().size(), 2u) << "a later sync asks nobody again";
}

TEST_F(LiveRelayPathTest, OurOwnAnnounceIsNotNotedAndALeaversStreamGoes) {
  channel_.SetLocalStreamId(PublisherStreamIdForIdentity("A"));
  path_.OnSignal(LiveSeatNotice{"peerRelay", "", PublisherStreamIdForIdentity("A")}, /*seated=*/true);
  path_.OnSignal(LiveSeatTrouble{"peerRelay", "x", {}}, /*seated=*/true);
  EXPECT_TRUE(channel_.RemoteStreams().empty()) << "our own seat notice, and signals that are not the leg's";

  path_.OnSignal(LiveSeatNotice{"peerRelay", "", PublisherStreamIdForIdentity("B")}, /*seated=*/false);
  EXPECT_FALSE(path_.DropParticipant("A")) << "never our own publisher";
  EXPECT_TRUE(path_.DropParticipant("B"));
  EXPECT_TRUE(channel_.RemoteStreams().empty());
  EXPECT_EQ(participants_.dropped, 1) << "the session is told; the path never writes the participants (LS002 rule 1)";
}

TEST_F(LiveRelayPathTest, TheLivenessStepsOnTheProductsWindowAndReportsWhoDeparted) {
  path_.StartLivenessWatch();
  path_.StartLivenessWatch();
  ASSERT_EQ(due_.size(), 1u) << "a watch running stays as it is";
  EXPECT_EQ(due_[0].delay, milliseconds(1'000)) << "the windows' step";

  sim_.Advance(1'000);
  ASSERT_TRUE(path_.OnLivenessDue(due_.back().due, /*our_media_live=*/true));
  EXPECT_TRUE(events_.empty()) << "everyone just started: nothing to say";
  ASSERT_EQ(due_.size(), 2u) << "the next step is armed";

  participants_.table.Remove("B"); // B left the session (the product's roster)
  sim_.Advance(1'000);
  ASSERT_TRUE(path_.OnLivenessDue(due_.back().due, /*our_media_live=*/true));
  ASSERT_EQ(events_.size(), 1u) << "what the step found goes up through the session's outbox";
  const auto* left = std::get_if<live_event::Left>(&events_.front());
  ASSERT_NE(left, nullptr);
  EXPECT_EQ(left->who, "B");
  EXPECT_EQ(left->why, LiveLeftWhy::Departed);

  const live_relay_path_event::LivenessDue armed = due_.back().due;
  EXPECT_EQ(participants_.steps, 2) << "each step goes to the session, which writes the clocks back";
  path_.StopLivenessWatch();
  EXPECT_EQ(participants_.resets, 1) << "the session starts the clocks over";
  EXPECT_FALSE(cancelled_.empty()) << "the armed step is cancelled";
  EXPECT_FALSE(path_.OnLivenessDue(armed, true)) << "a step armed before the stop is stale";
  EXPECT_EQ(events_.size(), 1u);
}

// V067 as it always was: while the product cannot vouch for who is in (calls: its rows unreadable), the clocks pause and
// nobody is taken as left or quiet; once it can again, the step reports what it missed.
TEST_F(LiveRelayPathTest, WhileTheProductCannotVouchForItsPeopleTheClocksPause) {
  path_.StartLivenessWatch();
  sim_.Advance(1'000);
  ASSERT_TRUE(path_.OnLivenessDue(due_.back().due, /*our_media_live=*/true));
  ASSERT_TRUE(events_.empty());

  people_known_ = false;
  participants_.table.Remove("B"); // the session was told B left; the product's rows cannot be read
  for (int step = 0; step < 40; ++step) {
    sim_.Advance(1'000);
    ASSERT_TRUE(path_.OnLivenessDue(due_.back().due, /*our_media_live=*/true));
  }
  EXPECT_TRUE(events_.empty()) << "40 s unvouched: nobody left, nobody quiet, nobody gone";

  people_known_ = true;
  sim_.Advance(1'000);
  ASSERT_TRUE(path_.OnLivenessDue(due_.back().due, /*our_media_live=*/true));
  ASSERT_FALSE(events_.empty());
  const auto* left = std::get_if<live_event::Left>(&events_.front());
  ASSERT_NE(left, nullptr) << "the leave the pause held back";
  EXPECT_EQ(left->who, "B");
}

// The session's commands: leaving the seat (a move or a re-pick goes on from there) and stopping the relay path.
TEST_F(LiveRelayPathTest, LeavingTheSeatAndStoppingLetGoOfTheRelay) {
  ASSERT_NO_FATAL_FAILURE(Seat());
  path_.SetSeated(true);
  path_.SetAttachedRelay("peerRelay");
  path_.LeaveSeat();
  EXPECT_FALSE(path_.Seated());
  EXPECT_TRUE(path_.AttachedRelay().empty());
  EXPECT_TRUE(path_.AttachingRelay().empty());

  path_.SetSeated(true);
  path_.SetAttachedRelay("peerRelay");
  path_.SetPendingMove("peerOther");
  const uint64_t gen = path_.ClaimFlight();
  path_.StartLivenessWatch();
  path_.Stop();
  EXPECT_FALSE(path_.Seated());
  EXPECT_TRUE(path_.AttachedRelay().empty());
  EXPECT_TRUE(path_.PendingMove().empty());
  EXPECT_FALSE(path_.InFlight());
  EXPECT_FALSE(path_.IsGenerationCurrent(gen)) << "a flight begun before the stop is fenced off";
  EXPECT_EQ(participants_.resets, 1) << "the liveness watch stopped: the clocks start over";
}

} // namespace
} // namespace pbr::live_testing
