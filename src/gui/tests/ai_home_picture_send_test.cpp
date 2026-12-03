// The AI home's picture send (SendAiPicture with the home queue key): the picture is prepared on a worker, and only
// then does the send make the new conversation. By then the person may have gone to another chat, or the assistant
// may be busy: nothing is created, nothing is switched, the picture and the line go back (done(false)) and the pill
// says why. Fake host; the worker and UI run through AppRuntime with a bounded wait.
#include "gui/chat/AgentTurnController.h"
#include "common/runtime/AppRuntime.h"
#include "foundation/data/SessionStore.h"
#include "foundation/i18n/LocalizationService.h"
#include "gui/UserFeedback.h"
#include "gui/chat/ThreadDrafts.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <thread>
#include <vector>

namespace pbr {
namespace {

// A real 1 x 1 PNG: the preparation decodes it.
constexpr unsigned char kPng[] = {0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48,
                                  0x44, 0x52, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00,
                                  0x00, 0x1f, 0x15, 0xc4, 0x89, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x44, 0x41, 0x54, 0x78,
                                  0xda, 0x63, 0xfc, 0xcf, 0xc0, 0x50, 0x0f, 0x00, 0x04, 0x85, 0x01, 0x80, 0x84, 0xa9,
                                  0x8c, 0x21, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82};

class HomeHost : public AgentTurnHost {
public:
  std::string active_thread;
  ShellChromeSnapshot chrome; // the AI home surface by default
  int ensure_calls = 0;
  bool ensure_ok = true;
  SessionStore store;
  ConversationsFacade* Facade() const override { return nullptr; }
  bool MessagingIsReady() const override { return true; }
  bool MessagingInitialized() const override { return true; }
  bool MessagingReady() const override { return true; }
  const std::string& ActiveThreadId() const override { return active_thread; }
  ShellChromeSnapshot ChromeSnapshot() const override { return chrome; }
  bool InAiComposerContext() const override { return chrome.nav_tab == NavTab::Home; }
  void SyncDisplayFromThread() override {}
  void SyncShellSessions() override {}
  void SyncComposerInputState() override {}
  void UpdateSidebarPreview(const std::string&) override {}
  bool EnsureHomeOutboundSession(const std::string&) override {
    ++ensure_calls;
    if (ensure_ok) {
      active_thread = "new-ai-thread"; // the conversation this send made, now the open one
    }
    return ensure_ok;
  }
  void SendUserText(const std::string&, std::optional<std::string>, bool) override {}
  void ShellSetActivity(bool, const ui::String&) override {}
  void ShowAttachChoice(std::function<void()>, std::function<void()>) override {}
  void RegisterMessagingTools(ToolRegistry&) override {}
  SessionStore& Store() override { return store; }
  void HandleLocalAction(const std::string&, const std::optional<std::string>&, const std::string&) override {}
  void PutBackDraft(const std::string&, const std::string&) override {}
  QueuedSendOutcome RunQueuedAgentSend(const QueuedAgentSend&) override { return QueuedSendOutcome::NotStarted; }
};

class AiHomePictureSendTest : public ::testing::Test {
protected:
  void SetUp() override {
    AppRuntime::Initialize();
    dir_ = std::filesystem::temp_directory_path() /
           ("pp-ai-home-picture-" + std::to_string(::testing::UnitTest::GetInstance()->random_seed()) + "-" +
            ::testing::UnitTest::GetInstance()->current_test_info()->name());
    std::filesystem::create_directories(dir_);
    host_.store.Initialize(BootstrapResult{});
    host_.store.Mutable().config.llm.base_url.clear(); // mock replies: ready once the session exists
    AgentUiPorts ports;
    ports.has_session = [] { return true; };
    ports.can_start = [this](const std::string&) { return can_start_; };
    ports.submit_image_to_thread = [this](const std::string&, const std::string&, AgentImageTurn) {
      ++submits_;
      return SubmitOutcome::Started;
    };
    controller_.BindPorts(std::move(ports));
    ShellFeedbackPorts feedback;
    feedback.show_toast = [this](const std::string& text, ToastDuration) { toasts_.push_back(text); };
    UserFeedback::BindPorts(feedback);
  }
  void TearDown() override {
    UserFeedback::BindPorts({});
    AppRuntime::Shutdown();
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }

  /** SendAiPicture from the home queue; waits (bounded) for `done`. Returns whether a turn started. */
  bool SendFromHome() {
    const std::filesystem::path file = dir_ / "pic.png";
    {
      std::ofstream out(file, std::ios::binary);
      out.write(reinterpret_cast<const char*>(kPng), sizeof(kPng));
    }
    std::optional<bool> started;
    controller_.SendAiPicture(ThreadDrafts::kHome, file.string(), "What is this?", [&](bool ok) { started = ok; });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!started && std::chrono::steady_clock::now() < deadline) {
      AppRuntime::DrainWorkersThenUI();
      AppRuntime::RunUITasks();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    EXPECT_TRUE(started.has_value()) << "the send never answered";
    return started.value_or(false);
  }

  HomeHost host_;
  ChatScreenState chat_;
  std::map<std::string, std::vector<MarkdownLink>> chat_links_;
  ChatWidgetHost widgets_;
  bool ws_active_ = false;
  ui::String ws_title_, ws_subtitle_, ws_rml_;
  TurnWidgetState ws_widget_;
  WorkingSetController working_set_{{ws_active_, ws_title_, ws_subtitle_, ws_rml_, ws_widget_}};
  ShellFeedbackPorts feedback_;
  AgentTurnController controller_{host_, chat_, chat_links_, widgets_, working_set_, feedback_};
  std::filesystem::path dir_;
  TurnStart can_start_ = TurnStart::Yes;
  int submits_ = 0;
  std::vector<std::string> toasts_;
};

TEST_F(AiHomePictureSendTest, AHumanChatOpenedWhilePreparingGetsNoNewThreadAndNoSwitch) {
  host_.chrome.nav_tab = NavTab::Sessions; // the person went to a chat while the picture was being prepared
  host_.active_thread = "human-chat";
  EXPECT_FALSE(SendFromHome());
  EXPECT_EQ(host_.ensure_calls, 0) << "no AI thread is made and the person is not moved to the AI tab";
  EXPECT_EQ(host_.active_thread, "human-chat");
  EXPECT_EQ(submits_, 0);
  ASSERT_EQ(toasts_.size(), 1U);
  EXPECT_EQ(toasts_[0], Tr("chat.attach.not_sent_left_chat"));
}

TEST_F(AiHomePictureSendTest, AnAiConversationOpenedWhilePreparingIsNotTheHomeEither) {
  host_.chrome.compact_chat_open = true; // the phone's chat overlay is up: a send there goes into that chat
  host_.active_thread = "other-ai";
  EXPECT_FALSE(SendFromHome());
  EXPECT_EQ(host_.ensure_calls, 0);
  EXPECT_EQ(submits_, 0);
}

TEST_F(AiHomePictureSendTest, AnAssistantThatBecameBusyWhilePreparingMakesNoEmptyThread) {
  can_start_ = TurnStart::Full; // another chat took the assistant after the busy check on the page
  EXPECT_FALSE(SendFromHome());
  EXPECT_EQ(host_.ensure_calls, 0) << "the check comes before the thread is made, so none is left empty";
  EXPECT_EQ(host_.active_thread, "");
  EXPECT_EQ(submits_, 0);
  ASSERT_EQ(toasts_.size(), 1U);
  EXPECT_EQ(toasts_[0], Tr("chat.ai_queue.image_busy"));
}

} // namespace
} // namespace pbr
