// DEV/PLAN-desktop-call-ui.md step E: the desktop status bar's one plain sentence about a ring or a call.
#include "foundation/i18n/LocalizationService.h"
#include "gui/shell/CallStatusLine.h"

#include <gtest/gtest.h>

#include <string>

namespace pbr {
namespace {

class CallStatusLineTest : public ::testing::Test {
protected:
  void SetUp() override {
    ASSERT_TRUE(LocalizationService::Instance().LoadFromAssets(PP_BROWSER_ASSETS_DIR));
    LocalizationService::Instance().SetPreferredLanguage("en");
  }
  void TearDown() override { LocalizationService::Instance().SetPreferredLanguage("en"); }
};

TEST_F(CallStatusLineTest, NothingWhenThereIsNeitherARingNorACall) {
  EXPECT_EQ(CallStatusLine({}), "");
}

TEST_F(CallStatusLineTest, ARingSaysWhoIsCallingAndThatNothingIsSentBeforeYouAnswer) {
  EXPECT_EQ(CallStatusLine({.ringing = true, .ring_name = "Li Xiaoming"}),
            "Incoming call from Li Xiaoming. They can't hear you until you answer.");
  EXPECT_EQ(CallStatusLine({.ringing = true, .ring_video = true, .ring_name = "Li Xiaoming"}),
            "Incoming video call from Li Xiaoming. Your camera stays off until you answer.");
  EXPECT_EQ(CallStatusLine({.ringing = true, .ring_group = true, .ring_name = "Hikers"}),
            "Incoming group call from Hikers. Your voice isn't sent until you join.");
  EXPECT_EQ(CallStatusLine({.ringing = true, .ring_conflict = true, .ring_name = "Li", .in_call = true,
                            .call_name = "Zhang"}),
            "Incoming call from Li. Answering ends your current call.")
      << "a ring over a call: the ring is what needs the person";
}

TEST_F(CallStatusLineTest, ACallSaysWhoItIsWithAndHowLongItHasRun) {
  EXPECT_EQ(CallStatusLine({.in_call = true, .call_name = "Li Xiaoming"}), "In a call with Li Xiaoming");
  EXPECT_EQ(CallStatusLine({.in_call = true, .call_name = "Li Xiaoming", .call_elapsed = "02:14"}),
            "In a call with Li Xiaoming \xC2\xB7 02:14");
  EXPECT_EQ(CallStatusLine({.in_call = true, .call_video = true, .call_name = "Li Xiaoming", .call_elapsed = "02:14"}),
            "In a video call with Li Xiaoming \xC2\xB7 02:14");
}

TEST_F(CallStatusLineTest, ChineseAndNoTechnicalWordsInEitherLanguage) {
  LocalizationService::Instance().SetPreferredLanguage("zh-Hans");
  EXPECT_EQ(CallStatusLine({.in_call = true, .call_name = "李小明", .call_elapsed = "02:14"}),
            "通话中 · 与李小明 \xC2\xB7 02:14");
  EXPECT_NE(CallStatusLine({.ringing = true, .ring_video = true, .ring_name = "李小明"}).find("视频来电"),
            std::string::npos);
  for (const char* lang : {"en", "zh-Hans"}) {
    LocalizationService::Instance().SetPreferredLanguage(lang);
    for (const CallStatusInputs& in :
         {CallStatusInputs{.ringing = true, .ring_name = "A"}, CallStatusInputs{.ringing = true, .ring_video = true},
          CallStatusInputs{.ringing = true, .ring_group = true}, CallStatusInputs{.ringing = true, .ring_conflict = true},
          CallStatusInputs{.in_call = true}, CallStatusInputs{.in_call = true, .call_video = true}}) {
      const std::string line = CallStatusLine(in);
      EXPECT_FALSE(line.empty()) << lang;
      EXPECT_EQ(line.find("shell.statusbar"), std::string::npos) << lang << ": a missing key answers with itself";
      for (const char* word : {"relay", "route", "codec", "SFU", "ICE", "Amp", "mesh", "中继", "路由", "编码"}) {
        EXPECT_EQ(line.find(word), std::string::npos) << lang << " " << word;
      }
    }
  }
}

} // namespace
} // namespace pbr
