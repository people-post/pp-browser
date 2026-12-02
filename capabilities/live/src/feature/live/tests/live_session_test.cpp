// live-sessions S3: one session — the only one that starts and stops the engine, its legs reaching it only through the
// handle it lends them (V057), over the neutral engine port (LS005: headless, a fake port here); its one key ring.
#include "feature/live/LiveSession.h"

#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <vector>

namespace pbr {
namespace {

/** The engine port as a session sees it: one running session, and what reached it. */
class FakeSessionEngine final : public IMediaSessionEngine {
public:
  Roe<void> StartDuplex(const std::string& session_id, MediaPacketSendFn /*send*/) override {
    running_ = session_id;
    return {};
  }
  void Stop() override { running_.clear(); }
  bool IsActive() const override { return !running_.empty(); }
  bool IsPacketMode() const override { return !running_.empty(); }
  std::string ActiveSessionId() const override { return running_; }
  int64_t StartedAtMs() const override { return running_.empty() ? 0 : 1; }

  void OnInboundPacket(const MediaPacket& packet) override { inbound_.push_back(packet.stream_id); }
  void ReleaseRemoteStream(uint32_t stream_id) override { released_.push_back(stream_id); }
  void NoteOutboundDrop() override { ++drops_; }
  void NoteUplinkBudget(int64_t per_user_up_bps) override { budget_ = per_user_up_bps; }
  void ApplyTargets(const MediaTargets& /*targets*/) override { ++targets_; }

  void SetMuted(bool /*muted*/) override {}
  bool IsMuted() const override { return false; }
  Roe<void> SetCameraEnabled(bool /*enabled*/, int /*display_rotation_degrees*/) override { return {}; }
  bool IsCameraEnabled() const override { return false; }
  bool HasLocalCapture() const override { return true; }
  void RequestVideoKeyframe() override {}

  double PathPressure() const override { return 0.0; }
  MediaEngineHealth HealthSnapshot() const override { return {}; }

  std::vector<uint32_t> inbound_;
  std::vector<uint32_t> released_;
  int drops_ = 0;
  int64_t budget_ = 0;
  int targets_ = 0;

private:
  std::string running_;
};

/** Windows for the clocks (the product's policy; any will do here). */
LiveLivenessWindows Windows() {
  LiveLivenessWindows windows;
  windows.quiet_ms = 3'000;
  windows.gone_ms = 30'000;
  windows.never_heard_gone_ms = 75'000;
  windows.quiet_together_ms = 2'000;
  windows.shut_out_ms = 5'000;
  windows.rejoin_wait_ms = 15'000;
  windows.rejoin_asks_max = 2;
  windows.slept_gap_ms = 5'000;
  return windows;
}

TEST(LiveSessionTest, ALegKnowsWhetherTheEngineRunsItsSessionAndForWhichLeg) {
  FakeSessionEngine engine;
  LiveSession mine("session:1", engine, Windows());
  LiveSession other("session:2", engine, Windows());
  const std::shared_ptr<LiveEngineHandle> lent = mine.Engine();
  EXPECT_FALSE(lent->Runs());
  EXPECT_FALSE(lent->RunsAnother());

  ASSERT_TRUE(mine.StartEngine({}));
  EXPECT_EQ(engine.ActiveSessionId(), "session:1") << "the session starts the engine under its own id";
  mine.NoteEngineStarted(LiveLegKind::RelaySeat);
  EXPECT_TRUE(lent->Runs());
  EXPECT_TRUE(lent->RunsOn(LiveLegKind::RelaySeat));
  EXPECT_FALSE(lent->RunsOn(LiveLegKind::Pair)) << "started for the relay seat, not the pair leg";
  EXPECT_FALSE(other.Engine()->Runs());
  EXPECT_TRUE(other.Engine()->RunsAnother()) << "another session's leg sees that someone else holds the media";

  mine.NoteEngineStarted(LiveLegKind::Pair);
  EXPECT_TRUE(lent->RunsOn(LiveLegKind::Pair)) << "a restart on the pair leg moves the fact with it";
  EXPECT_FALSE(lent->RunsOn(LiveLegKind::RelaySeat));
}

TEST(LiveSessionTest, AStopFromAnywhereEndsIt) {
  FakeSessionEngine engine;
  LiveSession mine("session:1", engine, Windows());
  ASSERT_TRUE(mine.StartEngine({}));
  mine.NoteEngineStarted(LiveLegKind::Pair);
  ASSERT_TRUE(mine.Engine()->RunsOn(LiveLegKind::Pair));
  engine.Stop(); // the device stopping a leftover, the seat letting go: not the session's own stop
  EXPECT_FALSE(mine.Engine()->Runs());
  EXPECT_FALSE(mine.Engine()->RunsOn(LiveLegKind::Pair));
  EXPECT_FALSE(mine.EngineUp());

  ASSERT_TRUE(mine.StartEngine({}));
  EXPECT_TRUE(mine.EngineUp());
  mine.StopEngine();
  EXPECT_FALSE(mine.EngineUp());
}

TEST(LiveSessionTest, WritesReachTheEngineOnlyWhileItRunsTheSession) {
  FakeSessionEngine engine;
  LiveSession mine("session:1", engine, Windows());
  LiveSession other("session:2", engine, Windows());
  MediaPacket packet;
  packet.stream_id = 7;
  packet.payload = {1, 2, 3};
  EXPECT_FALSE(mine.Engine()->Deliver(packet)) << "no session runs";

  ASSERT_TRUE(mine.StartEngine({}));
  mine.NoteEngineStarted(LiveLegKind::Pair);
  EXPECT_TRUE(mine.Engine()->Deliver(packet));
  EXPECT_FALSE(other.Engine()->Deliver(packet)) << "a packet for another session never reaches this session's";
  other.Engine()->ReleaseRemoteStream(7);
  other.Engine()->NoteOutboundDrop();
  other.Engine()->NoteUplinkBudget(64000);
  other.Engine()->ApplyTargets(MediaTargets{});
  EXPECT_TRUE(engine.released_.empty());
  EXPECT_EQ(engine.drops_, 0);
  EXPECT_EQ(engine.budget_, 0);
  EXPECT_EQ(engine.targets_, 0);

  mine.Engine()->ReleaseRemoteStream(7);
  mine.Engine()->NoteOutboundDrop();
  mine.Engine()->NoteUplinkBudget(64000);
  mine.Engine()->ApplyTargets(MediaTargets{});
  EXPECT_EQ(engine.inbound_, std::vector<uint32_t>{7});
  EXPECT_EQ(engine.released_, std::vector<uint32_t>{7});
  EXPECT_EQ(engine.drops_, 1);
  EXPECT_EQ(engine.budget_, 64000);
  EXPECT_EQ(engine.targets_, 1);
}

TEST(LiveSessionTest, OneKeyRingForTheWholeSession) {
  // DESIGN § Threads rule 3: the ring is created with the session and is the same for every leg and seat; a newer epoch
  // installed through one holder is what every other holder seals and opens with.
  FakeSessionEngine engine;
  LiveSession session("session:1", engine, Windows());
  const std::shared_ptr<SfuKeyRing> first = session.Keys();
  ASSERT_NE(first, nullptr);
  EXPECT_EQ(session.Keys(), first);
  first->Install(1, ByteVector(32, 0x11), 0);
  first->Install(2, ByteVector(32, 0x22), 10);
  EXPECT_EQ(session.Keys()->Current(20).epoch, 2u);
  EXPECT_EQ(session.Keys()->ForOpen(20).size(), 2u) << "epoch 1 opens for its grace";
}

TEST(LiveSessionTest, TheParticipantsClocksRunOnTheProductsWindows) {
  FakeSessionEngine engine;
  LiveSession session("session:1", engine, Windows());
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
