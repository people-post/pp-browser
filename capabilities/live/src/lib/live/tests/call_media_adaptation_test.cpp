#include "lib/live/CallMediaAdaptation.h"

#include <gtest/gtest.h>

namespace pbr {
namespace {

TEST(CallMediaAdaptationTest, AudioAlwaysPreferredOverVideo) {
  CallAdaptationInput in;
  in.per_user_up_bps = 40'000; // enough for audio, not video
  in.camera_user_wants = true;
  const auto d = CallMediaAdaptation::Evaluate(in);
  EXPECT_TRUE(d.publish_audio);
  EXPECT_FALSE(d.publish_video_lo);
  EXPECT_FALSE(d.video_fits);
}

TEST(CallMediaAdaptationTest, VideoLoWhenBudgetAllows) {
  CallAdaptationInput in;
  in.per_user_up_bps = 600'000;
  in.camera_user_wants = true;
  const auto d = CallMediaAdaptation::Evaluate(in);
  EXPECT_TRUE(d.publish_audio);
  EXPECT_TRUE(d.publish_video_lo);
  EXPECT_TRUE(d.video_fits);
  EXPECT_FALSE(d.publish_video_hi);
  EXPECT_GT(d.target_video_lo_bps, 0);
}

TEST(CallMediaAdaptationTest, PathPressureDropsVideo) {
  CallAdaptationInput in;
  in.per_user_up_bps = 2'000'000;
  in.camera_user_wants = true;
  in.path_pressure = 0.9;
  const auto d = CallMediaAdaptation::Evaluate(in);
  EXPECT_TRUE(d.publish_audio);
  EXPECT_FALSE(d.publish_video_lo);
}

// #888: adaptation is re-judged every second, so a pause for path pressure needs the path steady before video comes
// back; anything else applies at once.
CallAdaptationDecision VideoOn() {
  CallAdaptationInput in;
  in.per_user_up_bps = 600'000;
  in.camera_user_wants = true;
  return CallMediaAdaptation::Evaluate(in);
}

CallAdaptationDecision PressureDrop() {
  CallAdaptationInput in;
  in.per_user_up_bps = 600'000;
  in.camera_user_wants = true;
  in.path_pressure = 0.9;
  return CallMediaAdaptation::Evaluate(in);
}

CallAdaptationDecision CameraOff() {
  CallAdaptationInput in;
  in.per_user_up_bps = 600'000;
  in.camera_user_wants = false;
  return CallMediaAdaptation::Evaluate(in);
}

TEST(CallAdaptationSteadierTest, VideoComesOnAtOnceWhenNothingHeldItOff) {
  CallAdaptationSteadier steadier;
  EXPECT_FALSE(steadier.Step(CameraOff(), 0).video_fits);
  EXPECT_TRUE(steadier.Step(VideoOn(), 1'000).video_fits) << "the camera turned on: no wait";
}

TEST(CallAdaptationSteadierTest, APauseForPressureHoldsUntilThePathHasBeenSteady) {
  CallAdaptationSteadier steadier;
  ASSERT_TRUE(steadier.Step(VideoOn(), 0).video_fits);
  const CallAdaptationDecision dropped = steadier.Step(PressureDrop(), 1'000);
  EXPECT_FALSE(dropped.video_fits) << "a drop applies at once";
  EXPECT_EQ(dropped.reason, "path_pressure_drop_video");
  const CallAdaptationDecision settling = steadier.Step(VideoOn(), 2'000);
  EXPECT_FALSE(settling.video_fits);
  EXPECT_FALSE(settling.publish_video_lo);
  EXPECT_EQ(settling.target_video_lo_bps, 0);
  EXPECT_EQ(settling.reason, "path_pressure_settling");
  EXPECT_TRUE(settling.publish_audio) << "audio is not held";
  EXPECT_FALSE(steadier.Step(VideoOn(), 2'000 + CallAdaptationSteadier::kSteadyMs - 1).video_fits);
  EXPECT_TRUE(steadier.Step(VideoOn(), 2'000 + CallAdaptationSteadier::kSteadyMs).video_fits);
}

TEST(CallAdaptationSteadierTest, PressureBackAboveTheLineStartsTheWaitAgain) {
  CallAdaptationSteadier steadier;
  (void)steadier.Step(PressureDrop(), 0);
  (void)steadier.Step(VideoOn(), 1'000);
  (void)steadier.Step(PressureDrop(), 2'500); // a path near the line: not steady
  EXPECT_FALSE(steadier.Step(VideoOn(), 3'000).video_fits);
  EXPECT_FALSE(steadier.Step(VideoOn(), 3'000 + CallAdaptationSteadier::kSteadyMs - 1).video_fits);
  EXPECT_TRUE(steadier.Step(VideoOn(), 3'000 + CallAdaptationSteadier::kSteadyMs).video_fits);
}

TEST(CallAdaptationSteadierTest, OffForAnotherReasonEndsTheHold) {
  CallAdaptationSteadier steadier;
  (void)steadier.Step(PressureDrop(), 0);
  EXPECT_FALSE(steadier.Step(CameraOff(), 500).video_fits) << "the camera turned off";
  EXPECT_TRUE(steadier.Step(VideoOn(), 600).video_fits) << "turned on again on a clear path: no wait";
}

TEST(CallMediaAdaptationTest, VideoHiOnlyWhenAllowed) {
  CallAdaptationInput in;
  in.per_user_up_bps = 3'000'000;
  in.camera_user_wants = true;
  in.allow_video_hi = true;
  const auto d = CallMediaAdaptation::Evaluate(in);
  EXPECT_TRUE(d.publish_video_lo);
  EXPECT_TRUE(d.publish_video_hi);
}

TEST(CallMediaTopologyTest, GroupUsesRelay) {
  EXPECT_FALSE(CallMediaTopology::ShouldUseMediaRelay(1));
  EXPECT_FALSE(CallMediaTopology::ShouldUseMediaRelay(2));
  EXPECT_TRUE(CallMediaTopology::ShouldUseMediaRelay(3));
  EXPECT_TRUE(CallMediaTopology::ShouldUseMediaRelay(8));
  EXPECT_TRUE(CallMediaTopology::ShouldSoftMigrateToSfu(2, 3));
  EXPECT_FALSE(CallMediaTopology::ShouldSoftMigrateToSfu(3, 4));
  EXPECT_FALSE(CallMediaTopology::ShouldSoftMigrateToSfu(1, 2));
  // V025: stale sfu_hint on 1:1 must not select SFU.
  EXPECT_EQ(CallMediaTopology::DecidePath(2, true), CallMediaPathAction::IgnoreSfuHint);
  EXPECT_EQ(CallMediaTopology::DecidePath(2, false), CallMediaPathAction::StayP2p);
  EXPECT_EQ(CallMediaTopology::DecidePath(3, false), CallMediaPathAction::UseSfu);
  EXPECT_EQ(CallMediaTopology::DecidePath(3, true), CallMediaPathAction::UseSfu);
}

TEST(CallMediaAdaptationTest, QuoteWantUpBps) {
  EXPECT_EQ(CallMediaAdaptation::QuoteWantUpBps(false), CallMediaAdaptation::kDefaultAudioBps);
  EXPECT_EQ(CallMediaAdaptation::QuoteWantUpBps(true),
            CallMediaAdaptation::kDefaultAudioBps + CallMediaAdaptation::kDefaultVideoLoBps);
}

TEST(CallMediaAdaptationTest, PressureLowersAudioBps) {
  EXPECT_EQ(CallMediaAdaptation::AudioBpsForPressure(0.0), CallMediaAdaptation::kComfortAudioBps);
  EXPECT_EQ(CallMediaAdaptation::AudioBpsForPressure(1.0), CallMediaAdaptation::kMinAudioBps);
  EXPECT_LT(CallMediaAdaptation::AudioBpsForPressure(0.5), CallMediaAdaptation::kComfortAudioBps);
  CallAdaptationInput in;
  in.path_pressure = 0.9;
  in.per_user_up_bps = 2'000'000;
  const auto d = CallMediaAdaptation::Evaluate(in);
  EXPECT_TRUE(d.publish_audio);
  EXPECT_LE(d.target_audio_bps, CallMediaAdaptation::kComfortAudioBps);
  EXPECT_GE(d.target_audio_bps, CallMediaAdaptation::kMinAudioBps);
}

} // namespace
} // namespace pbr
