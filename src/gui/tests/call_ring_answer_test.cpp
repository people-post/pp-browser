// DEV/PLAN-desktop-call-ui.md B: what answering a ring does on the desktop. The ring carries the chat it belongs to; a
// call that was answered closes the open layers and opens that chat, once and in that order; nothing else (a decline, a
// ring with no chat, a call nobody answered, the phone's full-screen call page) moves anything. CallController only fills
// the field and makes the two calls; the decisions are the presenter's.
#include "common/runtime/AppRuntime.h"
#include "foundation/i18n/LocalizationService.h"
#include "gui/CallController.h"
#include "gui/tests/CallControllerTestAccess.h"

#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <vector>

namespace pbr {

namespace {

class CallRingAnswerTest : public testing::Test {
protected:
  void SetUp() override {
    AppRuntime::Initialize();
    ASSERT_TRUE(LocalizationService::Instance().LoadFromAssets(PP_BROWSER_ASSETS_DIR));
    LocalizationService::Instance().SetPreferredLanguage("en");
    controller = std::make_unique<CallController>();
    controller->BindOpenThread([this](const std::string& thread_id) { events.push_back("open:" + thread_id); });
    ShellCallChromePorts ports;
    ports.phone_layout = [this]() { return phone; };
    ports.close_all_layers = [this]() { events.push_back("close"); };
    controller->BindShellCallChrome(std::move(ports));
  }
  void TearDown() override {
    controller.reset();
    AppRuntime::Shutdown();
  }
  void Ring(const std::string& thread_id) {
    CallScreen& screen = CallControllerTestAccess::Screen(*controller);
    screen = {};
    screen.kind = CallScreen::Kind::Ringing;
    screen.ring_call_id = "c1";
    screen.caller_identity = "alice";
    screen.thread_id = thread_id;
    CallControllerTestAccess::Render(*controller);
  }

  std::unique_ptr<CallController> controller;
  std::vector<std::string> events;
  bool phone = false;
};

TEST_F(CallRingAnswerTest, TheRingCarriesTheChatItBelongsTo) {
  Ring("t1");
  EXPECT_EQ(std::string(CallControllerTestAccess::Ring(*controller).thread_id.c_str()), "t1");
  Ring("");
  EXPECT_TRUE(CallControllerTestAccess::Ring(*controller).thread_id.empty()) << "no chat for this call: empty";
}

// The jump runs after the click handler that answered returns (closing the layers and opening the chat remount the
// shell: the card under the click must not be destroyed mid-dispatch), once, layers first.
TEST_F(CallRingAnswerTest, AnAnsweredCallClosesTheLayersThenOpensItsChatOnceAfterTheHandlerReturns) {
  CallControllerTestAccess::OpenChatOfAnswered(*controller, "c1", "t1");
  EXPECT_TRUE(events.empty()) << "nothing moves inside the click handler";
  AppRuntime::RunUITasks();
  EXPECT_EQ(events, (std::vector<std::string>{"close", "open:t1"}));
  AppRuntime::RunUITasks();
  EXPECT_EQ(events.size(), 2u) << "once";
}

// A chat deleted while the call went on: the card's click and the answer's jump find nothing to open and move nothing.
TEST_F(CallRingAnswerTest, AChatThatNoLongerExistsIsNotOpenedAndNoLayerIsClosed) {
  std::vector<std::string> asked;
  controller->BindThreadExists([&asked](const std::string& thread_id) {
    asked.push_back(thread_id);
    return false;
  });
  CallControllerTestAccess::OpenChatOfAnswered(*controller, "c1", "gone");
  AppRuntime::RunUITasks();
  EXPECT_TRUE(events.empty());
  CallInProgressState& in_call = CallControllerTestAccess::InCall(*controller);
  in_call.active = true;
  in_call.thread_id = "gone";
  controller->OpenCallChat();
  AppRuntime::RunUITasks();
  EXPECT_TRUE(events.empty());
  EXPECT_FALSE(asked.empty()) << "it was looked for";
}

TEST_F(CallRingAnswerTest, NothingMovesWithoutAChatOrWithoutAnAnswer) {
  CallControllerTestAccess::OpenChatOfAnswered(*controller, "c1", "");
  AppRuntime::RunUITasks();
  EXPECT_TRUE(events.empty()) << "a guest in a group this device has no chat for: no jump, no layers closed";
  CallControllerTestAccess::OpenChatOfAnswered(*controller, "", "t1");
  AppRuntime::RunUITasks();
  EXPECT_TRUE(events.empty()) << "nothing was answered";
}

TEST_F(CallRingAnswerTest, ThePhonesFullScreenCallPageStaysAsItIs) {
  phone = true;
  CallControllerTestAccess::OpenChatOfAnswered(*controller, "c1", "t1");
  AppRuntime::RunUITasks();
  EXPECT_TRUE(events.empty());
}

// With no call engine up nothing is answered (the presenter returns no call id): none of the answer buttons moves anything.
// A decline never does.
TEST_F(CallRingAnswerTest, DecliningOrAnAnswerThatDidNotHappenMovesNothing) {
  Ring("t1");
  controller->DeclineIncoming();
  controller->AcceptIncoming();
  controller->AcceptIncomingVoiceOnly();
  controller->AcceptIncomingWithCharge();
  EXPECT_TRUE(events.empty());
}

} // namespace
} // namespace pbr
