// live-sessions S3: a session's legs reach the engine only through the handle the session lends them (V057), over
// the neutral engine port (LS005) — so this runs headless, on a fake port.
#include "feature/live/LiveEngineHandle.h"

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

TEST(LiveEngineHandleTest, ALegKnowsWhetherTheEngineRunsItsSessionAndForWhichLeg) {
  FakeSessionEngine engine;
  LiveEngineHandle mine("session:1", engine);
  LiveEngineHandle other("session:2", engine);
  EXPECT_FALSE(mine.Runs());
  EXPECT_FALSE(mine.RunsAnother());

  ASSERT_TRUE(engine.StartDuplex("session:1", {}));
  mine.NoteStarted(LiveLegKind::RelaySeat);
  EXPECT_TRUE(mine.Runs());
  EXPECT_TRUE(mine.RunsOn(LiveLegKind::RelaySeat));
  EXPECT_FALSE(mine.RunsOn(LiveLegKind::Pair)) << "started for the relay seat, not the pair leg";
  EXPECT_FALSE(other.Runs());
  EXPECT_TRUE(other.RunsAnother()) << "another session's leg sees that someone else holds the media";

  mine.NoteStarted(LiveLegKind::Pair);
  EXPECT_TRUE(mine.RunsOn(LiveLegKind::Pair)) << "a restart on the pair leg moves the fact with it";
  EXPECT_FALSE(mine.RunsOn(LiveLegKind::RelaySeat));
}

TEST(LiveEngineHandleTest, AStopFromAnywhereEndsIt) {
  FakeSessionEngine engine;
  LiveEngineHandle mine("session:1", engine);
  ASSERT_TRUE(engine.StartDuplex("session:1", {}));
  mine.NoteStarted(LiveLegKind::Pair);
  ASSERT_TRUE(mine.RunsOn(LiveLegKind::Pair));
  engine.Stop(); // the device stopping a leftover, the seat letting go: not the session's own stop
  EXPECT_FALSE(mine.Runs());
  EXPECT_FALSE(mine.RunsOn(LiveLegKind::Pair));
}

TEST(LiveEngineHandleTest, WritesReachTheEngineOnlyWhileItRunsTheSession) {
  FakeSessionEngine engine;
  LiveEngineHandle mine("session:1", engine);
  LiveEngineHandle other("session:2", engine);
  MediaPacket packet;
  packet.stream_id = 7;
  packet.payload = {1, 2, 3};
  EXPECT_FALSE(mine.Deliver(packet)) << "no session runs";

  ASSERT_TRUE(engine.StartDuplex("session:1", {}));
  mine.NoteStarted(LiveLegKind::Pair);
  EXPECT_TRUE(mine.Deliver(packet));
  EXPECT_FALSE(other.Deliver(packet)) << "a packet for another session never reaches this session's";
  other.ReleaseRemoteStream(7);
  other.NoteOutboundDrop();
  other.NoteUplinkBudget(64000);
  other.ApplyTargets(MediaTargets{});
  EXPECT_TRUE(engine.released_.empty());
  EXPECT_EQ(engine.drops_, 0);
  EXPECT_EQ(engine.budget_, 0);
  EXPECT_EQ(engine.targets_, 0);

  mine.ReleaseRemoteStream(7);
  mine.NoteOutboundDrop();
  mine.NoteUplinkBudget(64000);
  mine.ApplyTargets(MediaTargets{});
  EXPECT_EQ(engine.inbound_, std::vector<uint32_t>{7});
  EXPECT_EQ(engine.released_, std::vector<uint32_t>{7});
  EXPECT_EQ(engine.drops_, 1);
  EXPECT_EQ(engine.budget_, 64000);
  EXPECT_EQ(engine.targets_, 1);
}

} // namespace
} // namespace pbr
