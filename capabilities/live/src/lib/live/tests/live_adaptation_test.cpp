#include "lib/live/LiveAdaptation.h"

#include <gtest/gtest.h>

namespace pbr {
namespace {

TEST(LiveAdaptationTest, AudioAlwaysPreferredOverVideo) {
  LiveAdaptationInput in;
  in.per_user_up_bps = 40'000; // enough for audio, not video
  in.camera_user_wants = true;
  const auto d = LiveAdaptation::Evaluate(in);
  EXPECT_TRUE(d.publish_audio);
  EXPECT_FALSE(d.publish_video_lo);
  EXPECT_FALSE(d.video_fits);
}

TEST(LiveAdaptationTest, VideoLoWhenBudgetAllows) {
  LiveAdaptationInput in;
  in.per_user_up_bps = 600'000;
  in.camera_user_wants = true;
  const auto d = LiveAdaptation::Evaluate(in);
  EXPECT_TRUE(d.publish_audio);
  EXPECT_TRUE(d.publish_video_lo);
  EXPECT_TRUE(d.video_fits);
  EXPECT_FALSE(d.publish_video_hi);
  EXPECT_GT(d.target_video_lo_bps, 0);
}

TEST(LiveAdaptationTest, PathPressureDropsVideo) {
  LiveAdaptationInput in;
  in.per_user_up_bps = 2'000'000;
  in.camera_user_wants = true;
  in.path_pressure = 0.9;
  const auto d = LiveAdaptation::Evaluate(in);
  EXPECT_TRUE(d.publish_audio);
  EXPECT_FALSE(d.publish_video_lo);
}

// #888: adaptation is re-judged every second, so a pause for path pressure needs the path steady before video comes
// back; anything else applies at once.
LiveAdaptationDecision VideoOn() {
  LiveAdaptationInput in;
  in.per_user_up_bps = 600'000;
  in.camera_user_wants = true;
  return LiveAdaptation::Evaluate(in);
}

LiveAdaptationDecision PressureDrop() {
  LiveAdaptationInput in;
  in.per_user_up_bps = 600'000;
  in.camera_user_wants = true;
  in.path_pressure = 0.9;
  return LiveAdaptation::Evaluate(in);
}

LiveAdaptationDecision CameraOff() {
  LiveAdaptationInput in;
  in.per_user_up_bps = 600'000;
  in.camera_user_wants = false;
  return LiveAdaptation::Evaluate(in);
}

TEST(LiveAdaptationSteadierTest, VideoComesOnAtOnceWhenNothingHeldItOff) {
  LiveAdaptationSteadier steadier;
  EXPECT_FALSE(steadier.Step(CameraOff(), 0).video_fits);
  EXPECT_TRUE(steadier.Step(VideoOn(), 1'000).video_fits) << "the camera turned on: no wait";
}

TEST(LiveAdaptationSteadierTest, APauseForPressureHoldsUntilThePathHasBeenSteady) {
  LiveAdaptationSteadier steadier;
  ASSERT_TRUE(steadier.Step(VideoOn(), 0).video_fits);
  const LiveAdaptationDecision dropped = steadier.Step(PressureDrop(), 1'000);
  EXPECT_FALSE(dropped.video_fits) << "a drop applies at once";
  EXPECT_EQ(dropped.reason, "path_pressure_drop_video");
  const LiveAdaptationDecision settling = steadier.Step(VideoOn(), 2'000);
  EXPECT_FALSE(settling.video_fits);
  EXPECT_FALSE(settling.publish_video_lo);
  EXPECT_EQ(settling.target_video_lo_bps, 0);
  EXPECT_EQ(settling.reason, "path_pressure_settling");
  EXPECT_TRUE(settling.publish_audio) << "audio is not held";
  EXPECT_FALSE(steadier.Step(VideoOn(), 2'000 + LiveAdaptationSteadier::kSteadyMs - 1).video_fits);
  EXPECT_TRUE(steadier.Step(VideoOn(), 2'000 + LiveAdaptationSteadier::kSteadyMs).video_fits);
}

TEST(LiveAdaptationSteadierTest, PressureBackAboveTheLineStartsTheWaitAgain) {
  LiveAdaptationSteadier steadier;
  (void)steadier.Step(PressureDrop(), 0);
  (void)steadier.Step(VideoOn(), 1'000);
  (void)steadier.Step(PressureDrop(), 2'500); // a path near the line: not steady
  EXPECT_FALSE(steadier.Step(VideoOn(), 3'000).video_fits);
  EXPECT_FALSE(steadier.Step(VideoOn(), 3'000 + LiveAdaptationSteadier::kSteadyMs - 1).video_fits);
  EXPECT_TRUE(steadier.Step(VideoOn(), 3'000 + LiveAdaptationSteadier::kSteadyMs).video_fits);
}

TEST(LiveAdaptationSteadierTest, OffForAnotherReasonEndsTheHold) {
  LiveAdaptationSteadier steadier;
  (void)steadier.Step(PressureDrop(), 0);
  EXPECT_FALSE(steadier.Step(CameraOff(), 500).video_fits) << "the camera turned off";
  EXPECT_TRUE(steadier.Step(VideoOn(), 600).video_fits) << "turned on again on a clear path: no wait";
}

TEST(LiveAdaptationTest, VideoHiOnlyWhenAllowed) {
  LiveAdaptationInput in;
  in.per_user_up_bps = 3'000'000;
  in.camera_user_wants = true;
  in.allow_video_hi = true;
  const auto d = LiveAdaptation::Evaluate(in);
  EXPECT_TRUE(d.publish_video_lo);
  EXPECT_TRUE(d.publish_video_hi);
}

TEST(LiveTopologyTest, GroupUsesRelay) {
  EXPECT_FALSE(LiveTopology::ShouldUseMediaRelay(1));
  EXPECT_FALSE(LiveTopology::ShouldUseMediaRelay(2));
  EXPECT_TRUE(LiveTopology::ShouldUseMediaRelay(3));
  EXPECT_TRUE(LiveTopology::ShouldUseMediaRelay(8));
  EXPECT_TRUE(LiveTopology::ShouldSoftMigrateToRelay(2, 3));
  EXPECT_FALSE(LiveTopology::ShouldSoftMigrateToRelay(3, 4));
  EXPECT_FALSE(LiveTopology::ShouldSoftMigrateToRelay(1, 2));
  // V025: stale sfu_hint on 1:1 must not select SFU.
  EXPECT_EQ(LiveTopology::DecidePath(2, true), LivePathAction::IgnoreRelayHint);
  EXPECT_EQ(LiveTopology::DecidePath(2, false), LivePathAction::StayP2p);
  EXPECT_EQ(LiveTopology::DecidePath(3, false), LivePathAction::UseRelay);
  EXPECT_EQ(LiveTopology::DecidePath(3, true), LivePathAction::UseRelay);
}

TEST(LiveAdaptationTest, QuoteWantUpBps) {
  EXPECT_EQ(LiveAdaptation::QuoteWantUpBps(false), LiveAdaptation::kDefaultAudioBps);
  EXPECT_EQ(LiveAdaptation::QuoteWantUpBps(true),
            LiveAdaptation::kDefaultAudioBps + LiveAdaptation::kDefaultVideoLoBps);
}

TEST(LiveAdaptationTest, PressureLowersAudioBps) {
  EXPECT_EQ(LiveAdaptation::AudioBpsForPressure(0.0), LiveAdaptation::kComfortAudioBps);
  EXPECT_EQ(LiveAdaptation::AudioBpsForPressure(1.0), LiveAdaptation::kMinAudioBps);
  EXPECT_LT(LiveAdaptation::AudioBpsForPressure(0.5), LiveAdaptation::kComfortAudioBps);
  LiveAdaptationInput in;
  in.path_pressure = 0.9;
  in.per_user_up_bps = 2'000'000;
  const auto d = LiveAdaptation::Evaluate(in);
  EXPECT_TRUE(d.publish_audio);
  EXPECT_LE(d.target_audio_bps, LiveAdaptation::kComfortAudioBps);
  EXPECT_GE(d.target_audio_bps, LiveAdaptation::kMinAudioBps);
}

} // namespace
} // namespace pbr
