// live-sessions S3: one session — the only one that starts and stops the engine, its legs reaching it only through the
// handle it lends them (V057), over the neutral engine port (LS005: headless, a fake port here); its one key ring.
#include "feature/live/LiveSession.h"

#include "common/live/MediaRelayStream.h"
#include "feature/live/testing/FakeLivePolicy.h"
#include "feature/live/testing/FakeLiveSignals.h"
#include "feature/live/testing/FakeSessionEngine.h"

#include <gtest/gtest.h>

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace pbr {
namespace {

using live_testing::FakeLivePolicy;
using live_testing::FakeSessionEngine;

/** A product's policy whose liveness windows the clocks run on (any will do here). */
FakeLivePolicy Policy() {
  FakeLivePolicy policy;
  LiveLivenessWindows& windows = policy.liveness;
  windows.quiet_ms = 3'000;
  windows.gone_ms = 30'000;
  windows.never_heard_gone_ms = 75'000;
  windows.quiet_together_ms = 2'000;
  windows.shut_out_ms = 5'000;
  windows.rejoin_wait_ms = 15'000;
  windows.rejoin_asks_max = 2;
  windows.slept_gap_ms = 5'000;
  return policy;
}

TEST(LiveSessionTest, APathKnowsWhetherTheEngineRunsItsSessionAndForWhichPath) {
  FakeSessionEngine engine;
  const FakeLivePolicy policy = Policy();
  LiveSession mine("session:1", engine, policy);
  LiveSession other("session:2", engine, policy);
  const std::shared_ptr<LiveEngineHandle> lent = mine.Engine();
  EXPECT_FALSE(lent->Runs());
  EXPECT_FALSE(lent->RunsAnother());

  ASSERT_TRUE(mine.StartEngine({}));
  EXPECT_EQ(engine.ActiveSessionId(), "session:1") << "the session starts the engine under its own id";
  mine.NoteEngineStarted(LivePathKind::RelaySeat);
  EXPECT_TRUE(lent->Runs());
  EXPECT_TRUE(lent->RunsOn(LivePathKind::RelaySeat));
  EXPECT_FALSE(lent->RunsOn(LivePathKind::Pair)) << "started for the relay seat, not the pair leg";
  EXPECT_FALSE(other.Engine()->Runs());
  EXPECT_TRUE(other.Engine()->RunsAnother()) << "another session's leg sees that someone else holds the media";

  mine.NoteEngineStarted(LivePathKind::Pair);
  EXPECT_TRUE(lent->RunsOn(LivePathKind::Pair)) << "a restart on the pair leg moves the fact with it";
  EXPECT_FALSE(lent->RunsOn(LivePathKind::RelaySeat));
}

TEST(LiveSessionTest, AStopFromAnywhereEndsIt) {
  FakeSessionEngine engine;
  const FakeLivePolicy policy = Policy();
  LiveSession mine("session:1", engine, policy);
  ASSERT_TRUE(mine.StartEngine({}));
  mine.NoteEngineStarted(LivePathKind::Pair);
  ASSERT_TRUE(mine.Engine()->RunsOn(LivePathKind::Pair));
  engine.Stop(); // the device stopping a leftover, the seat letting go: not the session's own stop
  EXPECT_FALSE(mine.Engine()->Runs());
  EXPECT_FALSE(mine.Engine()->RunsOn(LivePathKind::Pair));
  EXPECT_FALSE(mine.EngineUp());

  ASSERT_TRUE(mine.StartEngine({}));
  EXPECT_TRUE(mine.EngineUp());
  mine.StopEngine();
  EXPECT_FALSE(mine.EngineUp());
}

TEST(LiveSessionTest, WritesReachTheEngineOnlyWhileItRunsTheSession) {
  FakeSessionEngine engine;
  const FakeLivePolicy policy = Policy();
  LiveSession mine("session:1", engine, policy);
  LiveSession other("session:2", engine, policy);
  MediaPacket packet;
  packet.stream_id = 7;
  packet.payload = {1, 2, 3};
  EXPECT_FALSE(mine.Engine()->Deliver(packet)) << "no session runs";

  ASSERT_TRUE(mine.StartEngine({}));
  mine.NoteEngineStarted(LivePathKind::Pair);
  EXPECT_TRUE(mine.Engine()->Deliver(packet));
  EXPECT_FALSE(other.Engine()->Deliver(packet)) << "a packet for another session never reaches this session's";
  other.Engine()->ReleaseRemoteStream(7);
  other.Engine()->NoteOutboundDrop();
  other.Engine()->NoteUplinkBudget(64000);
  other.Engine()->ApplyTargets(MediaTargets{});
  EXPECT_TRUE(engine.Released().empty());
  EXPECT_EQ(engine.Drops(), 0u);
  EXPECT_EQ(engine.Budget(), 0);
  EXPECT_EQ(engine.Targets(), 0);

  mine.Engine()->ReleaseRemoteStream(7);
  mine.Engine()->NoteOutboundDrop();
  mine.Engine()->NoteUplinkBudget(64000);
  mine.Engine()->ApplyTargets(MediaTargets{});
  EXPECT_EQ(engine.Inbound(), std::vector<uint32_t>{7});
  EXPECT_EQ(engine.Released(), std::vector<uint32_t>{7});
  EXPECT_EQ(engine.Drops(), 1u);
  EXPECT_EQ(engine.Budget(), 64000);
  EXPECT_EQ(engine.Targets(), 1);
}

TEST(LiveSessionTest, OneKeyRingForTheWholeSession) {
  // DESIGN § Threads rule 3: the ring is created with the session and is the same for every leg and seat; a newer epoch
  // installed through one holder is what every other holder seals and opens with.
  FakeSessionEngine engine;
  const FakeLivePolicy policy = Policy();
  LiveSession session("session:1", engine, policy);
  const std::shared_ptr<LiveKeyRing> first = session.Keys();
  ASSERT_NE(first, nullptr);
  EXPECT_EQ(session.Keys(), first);
  first->Install(1, ByteVector(32, 0x11), 0);
  first->Install(2, ByteVector(32, 0x22), 10);
  EXPECT_EQ(session.Keys()->Current(20).epoch, 2u);
  EXPECT_EQ(session.Keys()->ForOpen(20).size(), 2u) << "epoch 1 opens for its grace";
}

TEST(LiveSessionTest, TheParticipantsClocksRunOnTheProductsWindows) {
  FakeSessionEngine engine;
  const FakeLivePolicy policy = Policy();
  LiveSession session("session:1", engine, policy);
  EXPECT_EQ(policy.asks, std::vector<std::string>{"Liveness session:1"}) << "the windows are the policy's for it";
  EXPECT_EQ(&session.Policy(), &policy) << "lent for the session's life";
  LiveParticipants people; // the session's table, as the session applies each step
  (void)people.Admit("a", LiveRole::PublisherAndSubscriber);
  const auto step_at = [&](int64_t now, int64_t a_heard) {
    ParticipantLivenessSample sample;
    sample.our_media_live = true;
    sample.now_ms = now;
    sample.peers = {{"a", a_heard, people.Find("a")->Clock()}};
    ParticipantLivenessStep step = session.Liveness().Step(sample);
    people.ApplyLivenessStep(step);
    return step;
  };
  (void)step_at(1'000, 0);
  (void)step_at(2'000, 1'500);
  (void)step_at(3'000, 1'500);
  const ParticipantLivenessStep step = step_at(4'600, 1'500); // 3.1 s since a's last frame: past the quiet window
  EXPECT_EQ(step.quiet, std::vector<std::string>{"a"});
  EXPECT_TRUE(people.Find("a")->Clock().quiet) << "the participant's clock says so";
}

// LS007: the product says who is in the session; each participant's stream id is computed once from its id.
TEST(LiveSessionTest, TheProductAdmitsAndRemovesItsParticipants) {
  FakeSessionEngine engine;
  const FakeLivePolicy policy = Policy();
  LiveSession session("session:1", engine, policy);
  const LiveParticipant& bob = session.Admit("account:bob");
  EXPECT_EQ(bob.Id(), "account:bob");
  EXPECT_EQ(bob.StreamId(), PublisherStreamIdForIdentity("account:bob"));
  EXPECT_EQ(bob.Role(), LiveRole::PublisherAndSubscriber);
  (void)session.Admit("account:carol");
  EXPECT_EQ(&session.Admit("account:bob"), &bob) << "admitted again: the same participant";
  ASSERT_EQ(session.Participants().CountInSession(), 2u);
  EXPECT_EQ(session.Participants().FindByStream(PublisherStreamIdForIdentity("account:carol"))->Id(), "account:carol");

  session.Remove("account:carol"); // never watched: gone at once
  EXPECT_EQ(session.Find("account:carol"), nullptr);
  EXPECT_EQ(session.Participants().CountInSession(), 1u);
}

// V067 keeps its timing: someone removed while their clock runs stays, departed, until the step reports them left; the
// table takes each step whole (its writer applies it: the session).
TEST(LiveSessionTest, ARemovedParticipantWhoseClockRunsStaysUntilTheStepSaysLeft) {
  const FakeLivePolicy policy = Policy();
  ParticipantLivenessWatch watch(policy.liveness);
  LiveParticipants people;
  (void)people.Admit("account:bob", LiveRole::PublisherAndSubscriber);
  ParticipantLivenessSample sample;
  sample.our_media_live = true;
  sample.now_ms = 1'000;
  sample.peers = {{"account:bob", 900, people.Find("account:bob")->Clock()}};
  people.ApplyLivenessStep(watch.Step(sample));
  ASSERT_TRUE(people.Find("account:bob")->Clock().watched) << "the step's clock written back";

  people.Remove("account:bob");
  ASSERT_NE(people.Find("account:bob"), nullptr) << "departed, its leave still to report";
  EXPECT_FALSE(people.Find("account:bob")->InSession());
  EXPECT_TRUE(people.InSession().empty());
  ASSERT_EQ(people.Departed().size(), 1u);
  sample.now_ms = 2'000;
  sample.peers.clear();
  sample.departed = {{"account:bob", 0, people.Departed().front()->Clock()}};
  const ParticipantLivenessStep left = watch.Step(sample);
  EXPECT_EQ(left.left, std::vector<std::string>{"account:bob"});
  people.ApplyLivenessStep(left);
  EXPECT_EQ(people.Find("account:bob"), nullptr) << "said: gone from the table";

  EXPECT_FALSE(people.Admit("account:bob", LiveRole::PublisherAndSubscriber).Clock().watched)
      << "a rejoin counts afresh";
}

// S5c: the engine's start for a path holds the device's media claim; the pair link goes only while the session holds it.
TEST(LiveSessionTest, TheEngineStartsForAPathUnderTheDevicesClaim) {
  FakeSessionEngine engine;
  const FakeLivePolicy policy = Policy();
  LiveMediaClaim claim;
  LiveSession mine("session:1", engine, policy);
  LiveSession other("session:2", engine, policy);
  mine.SetMediaClaim(&claim);
  other.SetMediaClaim(&claim);

  ASSERT_TRUE(mine.StartEngineFor(LivePathKind::RelaySeat, {}));
  EXPECT_TRUE(claim.IsBound("session:1"));
  EXPECT_TRUE(mine.Engine()->RunsOn(LivePathKind::RelaySeat));
  LiveMediaClaim::Token token;
  ASSERT_TRUE(mine.MayHandOffPair(&token)) << "Pair → Relay: the session holds the claim";
  EXPECT_EQ(token.session_id, "session:1");

  other.HoldMediaClaim(); // another session takes the device's media
  EXPECT_FALSE(mine.MayHandOffPair(&token)) << "the pair link is not this session's to drop now";
}

// S5c: the session holds its paths; the product opens each on what it lends and closes it before it lets go of that.
TEST(LiveSessionTest, TheSessionHoldsTheRelayPathItsProductOpens) {
  FakeSessionEngine engine;
  const FakeLivePolicy policy = Policy();
  LiveSession session("session:1", engine, policy);
  live_testing::FakeLiveSignals signals;
  pp::adp::VirtualClock clock;
  std::optional<Roe<void>> refused;
  session.TakeSeat({}, [&](Roe<void> r) { refused = std::move(r); });
  ASSERT_TRUE(refused.has_value());
  EXPECT_FALSE(*refused) << "no relay path open: no seat to take";

  LiveRelayPathSpec spec;
  spec.frame_context = "frames|session:1";
  spec.seat_ports = []() { return mesh::MediaRelayAttachPorts{}; };
  spec.signals = &signals;
  spec.clock = &clock;
  LiveRelayPath& path = session.OpenRelayPath(std::move(spec));
  EXPECT_EQ(session.RelayPath(), &path);
  ASSERT_NE(session.RelaySeat(), nullptr);
  ASSERT_NE(session.FrameChannel(), nullptr);
  const std::weak_ptr<LiveFrameChannel> channel = session.FrameChannel();
  session.CloseRelayPath();
  EXPECT_EQ(session.RelayPath(), nullptr);
  EXPECT_EQ(session.RelaySeat(), nullptr);
  EXPECT_TRUE(channel.expired()) << "nothing else held the channel";
}

} // namespace
} // namespace pbr
