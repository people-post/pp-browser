// The call screen's words for live's media health (live-sessions S5b: the locale keys moved from live's LiveHealth to
// the app, which words what live grades).
#include "feature/presenters/CallQualityText.h"

#include <gtest/gtest.h>

namespace pbr {
namespace {

TEST(CallQualityTextTest, TheQualityLineSaysOnlyWhatIsWrongWithTheNetwork) {
  EXPECT_STREQ(CallPathQualityLabelKey(LivePathQuality::Excellent), "");
  EXPECT_STREQ(CallPathQualityLabelKey(LivePathQuality::Good), "");
  EXPECT_STREQ(CallPathQualityLabelKey(LivePathQuality::Fair), "call.quality.fair");
  EXPECT_STREQ(CallPathQualityLabelKey(LivePathQuality::Poor), "call.quality.poor");
  EXPECT_STREQ(CallPathQualityLabelKey(LivePathQuality::Reconnecting), "call.status.reconnecting");
  EXPECT_STREQ(CallPathQualityLabelKey(LivePathQuality::NoAudio), "call.quality.no_audio");
  EXPECT_STREQ(CallPathQualityLabelKey(LivePathQuality::NoMic), "") << "the network is fine";
}

TEST(CallQualityTextTest, TheDetailsSheetAlwaysNamesTheQuality) {
  EXPECT_STREQ(CallPathQualityDetailsLabelKey(LivePathQuality::Excellent), "call.quality.excellent");
  EXPECT_STREQ(CallPathQualityDetailsLabelKey(LivePathQuality::Good), "call.quality.good");
  EXPECT_STREQ(CallPathQualityDetailsLabelKey(LivePathQuality::Fair), "call.quality.fair");
  EXPECT_STREQ(CallPathQualityDetailsLabelKey(LivePathQuality::Poor), "call.quality.poor");
  EXPECT_STREQ(CallPathQualityDetailsLabelKey(LivePathQuality::Reconnecting), "call.status.reconnecting");
  EXPECT_STREQ(CallPathQualityDetailsLabelKey(LivePathQuality::NoAudio), "call.quality.no_audio");
  EXPECT_STREQ(CallPathQualityDetailsLabelKey(LivePathQuality::NoMic), "call.quality.no_mic");
}

TEST(CallQualityTextTest, OneWayAudioHasItsHint) {
  EXPECT_STREQ(CallAudioAsymmetryHintKey(LiveAudioAsymmetry::None), "");
  EXPECT_STREQ(CallAudioAsymmetryHintKey(LiveAudioAsymmetry::SendingOnly), "call.quality.hint.connecting_voice");
  EXPECT_STREQ(CallAudioAsymmetryHintKey(LiveAudioAsymmetry::ReceivingOnly), "call.quality.hint.receiving_only");
}

} // namespace
} // namespace pbr
