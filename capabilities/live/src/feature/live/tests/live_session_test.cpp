// live-sessions S3: one session — the only one that starts and stops the engine, its legs reaching it only through the
// handle it lends them (V057), over the neutral engine port (LS005: headless, a fake port here); its one key ring.
#include "feature/live/LiveSession.h"
#include "feature/live/testing/FakeLivePolicy.h"
#include "feature/live/testing/FakeSessionEngine.h"

#include <gtest/gtest.h>

#include <memory>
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
  ParticipantLivenessSample sample;
  sample.our_media_live = true;
  sample.peers = {{"a", 0}};
  sample.now_ms = 1'000;
  (void)session.Liveness().Step(sample);
  sample.now_ms = 2'000;
  sample.peers = {{"a", 1'500}};
  (void)session.Liveness().Step(sample);
  sample.now_ms = 3'000;
  (void)session.Liveness().Step(sample);
  sample.now_ms = 4'600; // 3.1 s since a's last frame: past the quiet window
  const ParticipantLivenessStep step = session.Liveness().Step(sample);
  EXPECT_EQ(step.quiet, std::vector<std::string>{"a"});
  EXPECT_EQ(session.Liveness().Quiet(), std::vector<std::string>{"a"});
}

} // namespace
} // namespace pbr
