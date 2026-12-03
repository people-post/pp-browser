// 2026-12: a group call no longer spotlights its active speaker by itself. The speaking highlight (row.speaking)
// still follows who is heard; the spotlight changes only on the user's tap (CallSpotlight.h decides, the controller
// only stops resyncing on a speaker change).
#include "common/runtime/AppRuntime.h"
#include "common/media/CallMediaHealth.h"
#include "foundation/i18n/LocalizationService.h"
#include "gui/CallController.h"
#include "gui/tests/CallControllerTestAccess.h"

#include <gtest/gtest.h>

#include <memory>
#include <string>

namespace pbr {
namespace {

class CallSpotlightControllerTest : public testing::Test {
protected:
  void SetUp() override {
    AppRuntime::Initialize();
    AppRuntime::ShutdownUI();
    AppRuntime::InitializeUI();
    ASSERT_TRUE(LocalizationService::Instance().LoadFromAssets(PP_BROWSER_ASSETS_DIR));
    LocalizationService::Instance().SetPreferredLanguage("en");
    controller = std::make_unique<CallController>();
  }
  void TearDown() override {
    controller.reset();
    AppRuntime::ShutdownUI();
    AppRuntime::Shutdown();
  }
  /** A connected group call of us ("11") and two others ("22", "33"). */
  void GroupCall() {
    CallInProgressState& call = CallControllerTestAccess::InCall(*controller);
    call.active = true;
    call.show_roster = true;
    call.roster.resize(3);
    call.roster[0].is_local = true;
    call.roster[0].stream_id = "11";
    call.roster[1].stream_id = "22";
    call.roster[2].stream_id = "33";
  }
  /** "33" talks loudly for `ms`, one frame every 20 ms. */
  void ThirtyThreeTalks(const int64_t ms) {
    MediaEngineHealth engine;
    MediaStreamHealth loud;
    loud.stream_id = 33;
    loud.peak_level = 0.4f;
    engine.streams.push_back(loud);
    for (int64_t end = now_ + ms; now_ < end;) {
      now_ += 20;
      CallControllerTestAccess::NoteActiveSpeaker(*controller, engine, 0.f, now_);
    }
  }
  std::unique_ptr<CallController> controller;
  int64_t now_ = 1000;
};

TEST_F(CallSpotlightControllerTest, AGroupStaysOnTheGridWhileSomeoneSpeaksAndTheirRowLightsUp) {
  GroupCall();
  ThirtyThreeTalks(3000);
  const CallInProgressState& call = CallControllerTestAccess::InCall(*controller);
  EXPECT_TRUE(call.spotlight_stream.empty()) << "no auto spotlight";
  EXPECT_TRUE(call.spotlight_rows.empty());
  EXPECT_TRUE(call.strip_rows.empty());
  EXPECT_FALSE(call.roster[1].speaking);
  EXPECT_TRUE(call.roster[2].speaking) << "the speaking highlight still works";
}

TEST_F(CallSpotlightControllerTest, ATapSpotlightsAndBackToGridReturns) {
  GroupCall();
  ThirtyThreeTalks(3000);
  controller->SpotlightParticipant("22");
  const CallInProgressState& call = CallControllerTestAccess::InCall(*controller);
  EXPECT_EQ(std::string(call.spotlight_stream.c_str()), "22");
  ThirtyThreeTalks(3000);
  EXPECT_EQ(std::string(call.spotlight_stream.c_str()), "22") << "the speaker does not take it over";
  controller->SpotlightGrid();
  EXPECT_TRUE(call.spotlight_stream.empty());
  ThirtyThreeTalks(3000);
  EXPECT_TRUE(call.spotlight_stream.empty()) << "the grid stays";
}

TEST_F(CallSpotlightControllerTest, TheSpotlitPersonLeavingReturnsToTheGrid) {
  GroupCall();
  controller->SpotlightParticipant("33");
  CallInProgressState& call = CallControllerTestAccess::InCall(*controller);
  ASSERT_EQ(std::string(call.spotlight_stream.c_str()), "33");
  call.roster.pop_back();
  CallControllerTestAccess::ApplySpotlight(*controller); // what every roster refresh does
  EXPECT_TRUE(call.spotlight_stream.empty());
  EXPECT_TRUE(call.spotlight_rows.empty());
}

} // namespace
} // namespace pbr
