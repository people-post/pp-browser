// "Busy" belongs to one thread (B112): the real AgentTurnController is driven with a fake chat screen. What is
// checked: what the open thread shows as it switches, the queue of AI sends of other threads and how it drains,
// the queued bubble, the stop key, and the fate of a held send.
#include "gui/chat/AgentTurnController.h"
#include "feature/presenters/NewsReader.h"
#include "foundation/data/SessionStore.h"
#include "foundation/i18n/LocalizationService.h"
#include "gui/UserFeedback.h"
#include "gui/chat/ThreadDrafts.h"

#include <gtest/gtest.h>

#include <chrono>
#include <deque>
#include <fstream>
#include <sstream>
#include <thread>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace pbr {
namespace {

class FakeHost : public AgentTurnHost {
public:
  std::string active_thread;
  std::vector<bool> activity;             // ShellSetActivity(visible, ...) calls, in order
  std::deque<QueuedSendOutcome> outcomes; // scripted; NotStarted when it runs dry
  std::vector<QueuedAgentSend> handed_over;
  std::vector<std::pair<std::string, std::string>> put_back; // (thread, text) handed back to that thread's composer
  struct Sent {
    std::string text;
    bool from_home_chip = false;
  };
  std::vector<Sent> sent;
  SessionStore store;
  bool messaging_ready = false;
  /** What ChatController does when a queued send starts a turn (marks that chat busy). */
  std::function<void(const std::string& thread_id)> on_started;
  std::vector<std::string> ended;                             // OnAgentTurnEnded(thread), in order
  std::vector<std::pair<std::string, std::string>> news_text; // OnNewsReadText(thread, text so far), in order

  std::vector<std::pair<std::string, std::string>> previews; // OpenAiPicturePreview(thread, path)
  bool preview_ok = true;
  bool OpenAiPicturePreview(std::string path) override {
    previews.emplace_back(active_thread, std::move(path));
    return preview_ok;
  }

  ConversationsFacade* Facade() const override { return nullptr; }
  bool MessagingIsReady() const override { return messaging_ready; }
  bool MessagingInitialized() const override { return false; }
  bool MessagingReady() const override { return false; }
  const std::string& ActiveThreadId() const override { return active_thread; }
  ShellChromeSnapshot ChromeSnapshot() const override { return {}; }
  bool InAiComposerContext() const override { return true; }
  void SyncDisplayFromThread() override {}
  void SyncShellSessions() override {}
  void SyncComposerInputState() override {}
  void UpdateSidebarPreview(const std::string&) override {}
  bool EnsureHomeOutboundSession(const std::string&) override { return true; }
  void SendUserText(const std::string& text, std::optional<std::string>, bool from_home_chip) override {
    sent.push_back({text, from_home_chip});
  }
  void ShellSetActivity(bool visible, const ui::String&) override { activity.push_back(visible); }
  void ShowAttachChoice(std::function<void()>, std::function<void()>) override {}
  void RegisterMessagingTools(ToolRegistry&) override {}
  SessionStore& Store() override { return store; }
  void HandleLocalAction(const std::string&, const std::optional<std::string>&, const std::string&) override {}
  void PutBackDraft(const std::string& thread_id, const std::string& text) override {
    put_back.push_back({thread_id, text});
  }
  void OnAgentTurnEnded(const std::string& thread_id) override { ended.push_back(thread_id); }
  void OnNewsReadText(const std::string& thread_id, const std::string& text_so_far) override {
    news_text.push_back({thread_id, text_so_far});
  }
  QueuedSendOutcome RunQueuedAgentSend(const QueuedAgentSend& item) override {
    handed_over.push_back(item);
    if (outcomes.empty()) {
      return QueuedSendOutcome::NotStarted;
    }
    const QueuedSendOutcome outcome = outcomes.front();
    outcomes.pop_front();
    if (outcome == QueuedSendOutcome::Started && on_started) {
      on_started(item.thread_id);
    }
    return outcome;
  }
};

AgentEvent Loading(bool loading, const std::string& thread = {}) {
  AgentEvent event;
  event.type = AgentEventType::LoadingChanged;
  event.loading = loading;
  event.thread_id = thread;
  return event;
}

QueuedAgentSend Queued(const std::string& thread, const std::string& text = "question") {
  QueuedAgentSend item;
  item.thread_id = thread;
  item.text = text;
  return item;
}

std::vector<std::string> Threads(const std::vector<QueuedAgentSend>& items) {
  std::vector<std::string> out;
  for (const QueuedAgentSend& item : items) {
    out.push_back(item.thread_id);
  }
  return out;
}

class AgentTurnBusyTest : public ::testing::Test {
protected:
  AgentTurnBusyTest() {
    // A mock-reply setup (no base_url): "ready" then only needs the agent session to exist.
    host_.store.Initialize(BootstrapResult{});
    host_.store.Mutable().config.llm.base_url.clear();
    host_.on_started = [this](const std::string& thread_id) { controller_.MarkAgentBusy(thread_id); };
  }

  void Open(const std::string& thread) {
    host_.active_thread = thread;
    controller_.RefreshBusyForActiveThread();
  }

  /** The agent session port: exists, counts how often Stop reached it. */
  void BindSession() {
    AgentUiPorts ports;
    ports.has_session = [] { return true; };
    ports.cancel = [this](const std::string& thread_id) {
      ++cancel_calls_;
      cancelled_thread_ = thread_id;
    };
    controller_.BindPorts(std::move(ports));
  }

  FakeHost host_;
  ChatScreenState chat_;
  std::map<std::string, std::vector<MarkdownLink>> chat_links_;
  ChatWidgetHost widgets_;
  bool ws_active_ = false;
  ui::String ws_title_, ws_subtitle_, ws_rml_;
  TurnWidgetState ws_widget_;
  WorkingSetController working_set_{{ws_active_, ws_title_, ws_subtitle_, ws_rml_, ws_widget_}};
  ShellFeedbackPorts feedback_;
  AgentTurnController controller_{host_, chat_, chat_links_, widgets_, working_set_, feedback_};
  int cancel_calls_ = 0;
  std::string cancelled_thread_;
};

// --- what the open thread shows ----------------------------------------------------------------

TEST_F(AgentTurnBusyTest, ThinkingShowsOnlyInTheThreadWhoseTurnRuns) {
  Open("A");
  EXPECT_FALSE(chat_.loading);
  controller_.MarkAgentBusy("A");
  EXPECT_TRUE(chat_.loading);

  Open("B");
  EXPECT_FALSE(chat_.loading) << "another thread keeps the send key";
  Open("A");
  EXPECT_TRUE(chat_.loading);

  controller_.MarkAgentIdle("A");
  EXPECT_FALSE(chat_.loading);
}

TEST_F(AgentTurnBusyTest, StatusBarActivityFollowsTheOpenThread) {
  Open("A");
  controller_.MarkAgentBusy("A");
  EXPECT_TRUE(host_.activity.back());
  Open("B");
  EXPECT_FALSE(host_.activity.back());
  Open("A");
  EXPECT_TRUE(host_.activity.back());
  controller_.MarkAgentIdle("A");
  EXPECT_FALSE(host_.activity.back());
}

TEST_F(AgentTurnBusyTest, UnknownThreadShowsThinkingNowhere) {
  // Kenneth 2026-10-28: "thinking" belongs to the conversation that is answering; when that is unknown it is shown
  // nowhere. Whether a send may start is the sessions' answer, not this.
  controller_.MarkAgentBusy("");
  EXPECT_FALSE(controller_.Busy().Any());
  for (const char* thread : {"A", "B", "C"}) {
    Open(thread);
    EXPECT_FALSE(chat_.loading) << thread;
  }
}

TEST_F(AgentTurnBusyTest, LoadingChangedCarriesTheThreadIn) {
  Open("A");
  controller_.HandleAgentEvent(Loading(true, "A"));
  EXPECT_TRUE(chat_.loading);
  EXPECT_TRUE(controller_.Busy().BusyIn("A"));
  Open("B");
  EXPECT_FALSE(chat_.loading);
  EXPECT_FALSE(controller_.Busy().BusyIn("B"));

  controller_.HandleAgentEvent(Loading(false, "A"));
  EXPECT_FALSE(controller_.Busy().Any());
  EXPECT_FALSE(chat_.loading);
}

TEST_F(AgentTurnBusyTest, AnEventWithoutAThreadKeepsTheThreadHandedOver) {
  // The send marks busy synchronously with its thread; the late LoadingChanged(true) may not name one.
  Open("A");
  controller_.MarkAgentBusy("A");
  controller_.HandleAgentEvent(Loading(true));
  EXPECT_TRUE(controller_.Busy().BusyIn("A"));
  EXPECT_FALSE(controller_.Busy().BusyIn("B"));
}

// --- the queue ---------------------------------------------------------------------------------

TEST_F(AgentTurnBusyTest, IdleEventDrainsTheQueue) {
  Open("A");
  controller_.HandleAgentEvent(Loading(true, "A"));
  ASSERT_TRUE(controller_.QueueSend(Queued("B")));
  EXPECT_TRUE(host_.handed_over.empty()) << "nothing is handed over while the AI is busy";

  controller_.HandleAgentEvent(Loading(false, "A"));
  EXPECT_EQ(Threads(host_.handed_over), (std::vector<std::string>{"B"}));
  EXPECT_EQ(controller_.QueuedCount(), 0u);
}

TEST_F(AgentTurnBusyTest, ATurnThatStartedHoldsBackTheRestAtCapOne) {
  // The mock assistant answers one chat at a time, like a guest's sessions.
  host_.outcomes = {QueuedSendOutcome::Started};
  controller_.MarkAgentBusy("A");
  controller_.QueueSend(Queued("B"));
  controller_.QueueSend(Queued("C"));

  controller_.HandleAgentEvent(Loading(false, "A"));
  EXPECT_EQ(Threads(host_.handed_over), (std::vector<std::string>{"B"})) << "C waits for B's turn to end";
  EXPECT_EQ(controller_.QueuedCount(), 1u);
  EXPECT_TRUE(controller_.HasQueued("C"));
  EXPECT_FALSE(controller_.HasQueued("B"));
}

TEST_F(AgentTurnBusyTest, ASendThatDidNotStartIsSkippedAndTheNextOneRuns) {
  host_.outcomes = {QueuedSendOutcome::NotStarted, QueuedSendOutcome::Started};
  controller_.MarkAgentBusy("A");
  controller_.QueueSend(Queued("B"));
  controller_.QueueSend(Queued("C"));

  controller_.HandleAgentEvent(Loading(false, "A"));
  EXPECT_EQ(Threads(host_.handed_over), (std::vector<std::string>{"B", "C"}));
  EXPECT_EQ(controller_.QueuedCount(), 0u);
}

TEST_F(AgentTurnBusyTest, AQueueOfSendsThatNeverStartStillEmpties) {
  // outcomes run dry -> NotStarted for each
  controller_.MarkAgentBusy("A");
  controller_.QueueSend(Queued("B"));
  controller_.QueueSend(Queued("C"));
  controller_.QueueSend(Queued("D"));

  controller_.HandleAgentEvent(Loading(false, "A"));
  EXPECT_EQ(Threads(host_.handed_over), (std::vector<std::string>{"B", "C", "D"}));
  EXPECT_EQ(controller_.QueuedCount(), 0u);
}

TEST_F(AgentTurnBusyTest, ARefusedSendGoesBackToTheHeadInOrder) {
  host_.outcomes = {QueuedSendOutcome::Busy};
  controller_.MarkAgentBusy("A");
  controller_.QueueSend(Queued("B"));
  controller_.QueueSend(Queued("C"));

  controller_.HandleAgentEvent(Loading(false, "A"));
  EXPECT_EQ(Threads(host_.handed_over), (std::vector<std::string>{"B"})) << "C is not handed over behind a refusal";
  EXPECT_EQ(controller_.QueuedCount(), 2u);

  // The next idle event offers B first again, then C.
  host_.handed_over.clear();
  host_.outcomes = {QueuedSendOutcome::NotStarted, QueuedSendOutcome::NotStarted};
  controller_.HandleAgentEvent(Loading(false, "A"));
  EXPECT_EQ(Threads(host_.handed_over), (std::vector<std::string>{"B", "C"}));
}

TEST_F(AgentTurnBusyTest, ASendTheSessionCannotStartStaysAtTheHead) {
  // The sessions answer Full while another thread's turn runs that the UI has not heard of: nothing is handed over
  // and nothing is lost; that turn's end drains it.
  TurnStart answer = TurnStart::Full;
  AgentUiPorts ports;
  ports.has_session = [] { return true; };
  ports.can_start = [&answer](const std::string&) { return answer; };
  controller_.BindPorts(std::move(ports));
  controller_.MarkAgentBusy("A");
  controller_.QueueSend(Queued("B"));
  controller_.QueueSend(Queued("C"));

  controller_.HandleAgentEvent(Loading(false, "A"));
  EXPECT_TRUE(host_.handed_over.empty());
  EXPECT_EQ(controller_.QueuedCount(), 2u);

  answer = TurnStart::Yes;
  host_.outcomes = {QueuedSendOutcome::Started};
  controller_.HandleAgentEvent(Loading(false, "X"));
  EXPECT_EQ(Threads(host_.handed_over), (std::vector<std::string>{"B"}));
}

TEST_F(AgentTurnBusyTest, AHomeQuestionTheSessionDidNotTakeGoesBackToTheComposer) {
  SubmitOutcome answer = SubmitOutcome::BusyHere;
  AgentUiPorts ports;
  ports.has_session = [] { return true; };
  ports.submit = [&answer](const std::string&, std::optional<std::string>) { return answer; };
  controller_.BindPorts(std::move(ports));
  Open("A");

  controller_.SubmitHomeQuestion("A", "hello", std::nullopt);
  EXPECT_FALSE(controller_.Busy().Any());
  ASSERT_EQ(host_.put_back.size(), 1u);
  EXPECT_EQ(host_.put_back.front(), (std::pair<std::string, std::string>{"A", "hello"}));

  answer = SubmitOutcome::Started;
  controller_.SubmitHomeQuestion("A", "hello", std::nullopt);
  EXPECT_TRUE(controller_.Busy().BusyIn("A"));
  EXPECT_EQ(host_.put_back.size(), 1u);
}

TEST_F(AgentTurnBusyTest, AHomeTurnIsStoppedAndWatchedInTheHomeSession) {
  // No messaging router: the question runs in the Home session while "thinking" shows in the open chat.
  bool home_busy = true;
  AgentUiPorts ports;
  ports.has_session = [] { return true; };
  ports.submit = [](const std::string&, std::optional<std::string>) { return SubmitOutcome::Started; };
  ports.cancel = [this](const std::string& thread_id) {
    ++cancel_calls_;
    cancelled_thread_ = thread_id;
  };
  ports.is_busy = [&home_busy](const std::string& thread_id) { return thread_id.empty() && home_busy; };
  ports.any_busy = [&home_busy] { return home_busy; };
  controller_.BindPorts(std::move(ports));
  controller_.SetUseLlm(true);
  Open("A");

  controller_.SubmitHomeQuestion("A", "hello", std::nullopt);
  EXPECT_TRUE(chat_.loading) << "thinking shows where it was asked";

  // The session for "A" has no turn, the Home session has: the recovery must not end it.
  controller_.Tick();
  std::this_thread::sleep_for(std::chrono::milliseconds(2100));
  controller_.Tick();
  EXPECT_TRUE(controller_.Busy().BusyIn("A"));

  controller_.OnStopTurn();
  EXPECT_EQ(cancel_calls_, 1);
  EXPECT_EQ(cancelled_thread_, "") << "the stop reaches the Home session";

  controller_.HandleAgentEvent(Loading(false)); // the Home session's end names no thread
  EXPECT_FALSE(controller_.Busy().Any());
  home_busy = false;
}

TEST_F(AgentTurnBusyTest, AnImageQuestionTheSessionDidNotTakeComesBack) {
  SubmitOutcome answer = SubmitOutcome::Full;
  int submits = 0;
  AgentUiPorts ports;
  ports.has_session = [] { return true; };
  ports.submit_image_to_thread = [&](const std::string&, const std::string&, AgentImageTurn) {
    ++submits;
    return answer;
  };
  controller_.BindPorts(std::move(ports));
  const auto image = [] {
    AgentTurnController::PendingAiImage out;
    out.image = BriefAiImage{.mime = "image/jpeg", .data = {1, 2, 3}};
    out.name = "cat.jpg";
    return out;
  };

  // Asked in the open chat: the picture is back in its composer, the text in its draft, "busy" there ends.
  Open("A");
  controller_.MarkAgentBusy("A");
  controller_.SubmitStoredImageQuestion("A", "what is it", "what is it", "m1", image(), "");
  EXPECT_EQ(submits, 1);
  EXPECT_FALSE(controller_.Busy().Any());
  EXPECT_TRUE(controller_.HasPendingImage());
  EXPECT_TRUE(chat_.image_chip);
  ASSERT_EQ(host_.put_back.size(), 1u);
  EXPECT_EQ(host_.put_back.front(), (std::pair<std::string, std::string>{"A", "what is it"}));
  controller_.DiscardPendingAiImage();

  // Asked in "B", now showing "A": kept for "B" until it is opened again; A's "busy" is left alone.
  answer = SubmitOutcome::BusyHere;
  controller_.MarkAgentBusy("A");
  controller_.SubmitStoredImageQuestion("B", "", "Describe this image.", "m2", image(), "");
  EXPECT_TRUE(controller_.Busy().BusyIn("A"));
  EXPECT_FALSE(controller_.HasPendingImage());
  EXPECT_EQ(host_.put_back.size(), 1u) << "an empty question puts no text back";
  controller_.RestorePendingImage("B");
  EXPECT_TRUE(controller_.HasPendingImage());
  controller_.DiscardPendingAiImage();

  // Taken: nothing comes back.
  answer = SubmitOutcome::Started;
  controller_.SubmitStoredImageQuestion("A", "again", "again", "m3", image(), "");
  EXPECT_FALSE(controller_.HasPendingImage());
  EXPECT_EQ(host_.put_back.size(), 1u);
}

// A picture chosen for the assistant (the "+" picker, the camera, a drop) in an open conversation goes to the chat's
// preview page, not to the composer's chip.
TEST_F(AgentTurnBusyTest, APictureChosenInAnOpenAiConversationOpensThePreviewPageNotTheChip) {
  Open("A");
  controller_.OnAiImagePicked("/pics/cat.jpg");
  ASSERT_EQ(host_.previews.size(), 1u);
  EXPECT_EQ(host_.previews[0], (std::pair<std::string, std::string>{"A", "/pics/cat.jpg"}));
  EXPECT_FALSE(chat_.image_chip) << "no attachment chip in the composer";
  EXPECT_FALSE(chat_.image_preparing);
  EXPECT_FALSE(controller_.HasPendingImage());
}

TEST_F(AgentTurnBusyTest, ThePreviewPagesSendWaitsWhileTheAssistantAnswersThatConversation) {
  BindSession();
  Open("A");
  EXPECT_TRUE(controller_.MayStartAiPicture("A"));
  controller_.MarkAgentBusy("A");
  EXPECT_FALSE(controller_.MayStartAiPicture("A")) << "the picture is not queued: the page stays and says why";
  EXPECT_FALSE(controller_.MayStartAiPicture(ThreadDrafts::kHome))
      << "from the AI home too: the open turn is the one that runs";
  controller_.MarkAgentIdle("A");
  Open("");
  EXPECT_TRUE(controller_.MayStartAiPicture(ThreadDrafts::kHome)) << "the AI home, nothing running";
}

// The wide layout's AI tab shows an open conversation as the right column (primary pane "chat"), never as the phone's
// overlay (compact_chat_open stays false). A send from that composer goes into the open conversation; only the AI home
// (primary pane "home", nothing picked) starts a new one, and it stays on the AI page.
TEST(AgentTurnHomeSendTest, OnTheWideAiTabAnOpenConversationKeepsTheSendAndTheAiHomeStartsANewOne) {
  ShellChromeSnapshot chrome;
  chrome.layout_mode = LayoutMode::Expanded;
  chrome.nav_tab = NavTab::Home;
  chrome.primary_pane_key = "home";
  EXPECT_FALSE(AiConversationOpenBesideList(chrome));
  EXPECT_TRUE(SendStartsHomeConversation(chrome)) << "the AI home's composer starts a conversation";
  chrome.primary_pane_key = "chat";
  EXPECT_TRUE(AiConversationOpenBesideList(chrome));
  EXPECT_FALSE(SendStartsHomeConversation(chrome)) << "an open AI conversation: the message goes into it";
  // Other tabs and the phone are as they were.
  chrome.nav_tab = NavTab::Sessions;
  EXPECT_FALSE(AiConversationOpenBesideList(chrome));
  EXPECT_FALSE(SendStartsHomeConversation(chrome));
  chrome.layout_mode = LayoutMode::Compact;
  chrome.nav_tab = NavTab::Home;
  chrome.primary_pane_key = "chat";
  chrome.compact_chat_open = false;
  EXPECT_TRUE(SendStartsHomeConversation(chrome)) << "phone: the AI page's list composer, unchanged";
  chrome.compact_chat_open = true;
  EXPECT_FALSE(SendStartsHomeConversation(chrome)) << "phone: the overlay sends into its conversation, unchanged";
  EXPECT_FALSE(AiConversationOpenBesideList(chrome));
}

// The open conversation keeps its own draft, and a first send from the AI home stays on the AI page.
TEST(AgentTurnHomeSendTest, TheWideAiConversationHasItsOwnDraftAndAFirstSendStaysOnTheAiPage) {
  ShellChromeSnapshot chrome;
  chrome.layout_mode = LayoutMode::Expanded;
  chrome.nav_tab = NavTab::Home;
  chrome.primary_pane_key = "chat";
  // The controller keys its draft and its busy checks on the same helper, and a first send from the AI home stays on
  // the AI page instead of jumping to the Chats list (read from the source: the controller needs a live facade).
  std::ifstream in(std::string(PP_SOURCE_DIR) + "/src/gui/chat/ChatController.cpp");
  std::stringstream source;
  source << in.rdbuf();
  const std::string text = source.str();
  const size_t key = text.find("std::string ChatController::CurrentDraftKey() const {");
  ASSERT_NE(key, std::string::npos);
  EXPECT_NE(text.substr(key, 600).find("!AiConversationOpenBesideList(chrome)"), std::string::npos);
  const size_t ensure = text.find("bool ChatController::EnsureHomeOutboundSession(");
  ASSERT_NE(ensure, std::string::npos);
  const std::string body = text.substr(ensure, text.find("\n}\n", ensure) - ensure);
  EXPECT_EQ(body.find("ShellSelectNavTab(NavTab::Sessions)"), std::string::npos) << "no jump to the chat list";
  EXPECT_NE(body.find("ShellSetPrimaryPane(\"chat\")"), std::string::npos);
  const size_t allowed = text.find("bool ChatController::ComposerSendAllowed(");
  ASSERT_NE(allowed, std::string::npos);
  EXPECT_NE(text.substr(allowed, 500).find("AiConversationOpenBesideList(ChromeSnapshot())"), std::string::npos);
}

// Kenneth 2026-11-07 (round 11): a picture asked in an AI conversation opened from the drawer went to a brand-new
// "新对话". SendImageQuestion started a Home conversation whenever the AI page (Home) was the tab, while the text path
// already left an open conversation alone. Both now share SendStartsHomeConversation.
TEST(AgentTurnHomeSendTest, OnlyTheAiPagesOwnComposerStartsANewConversation) {
  ShellChromeSnapshot chrome;
  chrome.nav_tab = NavTab::Home;
  EXPECT_TRUE(SendStartsHomeConversation(chrome)) << "the PP 助手 page's composer";
  chrome.compact_chat_open = true;
  EXPECT_FALSE(SendStartsHomeConversation(chrome)) << "a conversation open over the AI page";
  chrome.compact_chat_open = false;
  chrome.nav_tab = NavTab::Sessions;
  EXPECT_FALSE(SendStartsHomeConversation(chrome));
  // The image path cannot run without a messaging facade here: it is read from the source.
  std::ifstream in(std::string(PP_SOURCE_DIR) + "/src/gui/chat/AgentTurnController.cpp");
  std::stringstream source;
  source << in.rdbuf();
  const std::string text = source.str();
  const size_t start = text.find("bool AgentTurnController::SendImageQuestion(");
  ASSERT_NE(start, std::string::npos);
  const std::string body = text.substr(start, text.find("\n}\n", start) - start);
  EXPECT_NE(body.find("SendStartsHomeConversation(host_.ChromeSnapshot())"), std::string::npos);
  EXPECT_EQ(body.find("nav_tab == NavTab::Home"), std::string::npos);
}

TEST_F(AgentTurnBusyTest, AQueueTheSessionsRefusedIsAskedAgainEverySecond) {
  // Nothing marked busy and no turn end coming: the queue is offered again from Tick, at most once a second.
  TurnStart answer = TurnStart::Full;
  AgentUiPorts ports;
  ports.has_session = [] { return true; };
  ports.can_start = [&answer](const std::string&) { return answer; };
  controller_.BindPorts(std::move(ports));
  controller_.MarkAgentBusy("A");
  controller_.QueueSend(Queued("B"));
  controller_.HandleAgentEvent(Loading(false, "A"));
  EXPECT_EQ(controller_.QueuedCount(), 1u);
  controller_.Tick(); // asked again at once: still refused
  EXPECT_TRUE(host_.handed_over.empty());

  answer = TurnStart::Yes;
  host_.outcomes = {QueuedSendOutcome::Started};
  controller_.Tick();
  EXPECT_TRUE(host_.handed_over.empty()) << "not before a second has passed";
  std::this_thread::sleep_for(std::chrono::milliseconds(1100));
  controller_.Tick();
  EXPECT_EQ(Threads(host_.handed_over), (std::vector<std::string>{"B"}));
}

TEST_F(AgentTurnBusyTest, TwoIdleEventsInARowHandOverOnlyOnce) {
  controller_.MarkAgentBusy("A");
  controller_.QueueSend(Queued("B"));
  controller_.HandleAgentEvent(Loading(false, "A"));
  controller_.HandleAgentEvent(Loading(false, "A"));
  EXPECT_EQ(Threads(host_.handed_over), (std::vector<std::string>{"B"}));
}

TEST_F(AgentTurnBusyTest, AnErrorWaitsForTheTurnsEndBeforeDraining) {
  Open("A");
  controller_.MarkAgentBusy("A");
  controller_.QueueSend(Queued("B"));

  AgentEvent error;
  error.type = AgentEventType::Error;
  error.message = "boom";
  controller_.HandleAgentEvent(error);
  EXPECT_TRUE(controller_.Busy().Any()) << "the turn's own LoadingChanged(false) ends it";
  EXPECT_TRUE(host_.handed_over.empty());

  AgentEvent ended;
  ended.type = AgentEventType::LoadingChanged;
  ended.loading = false;
  ended.thread_id = "A";
  controller_.HandleAgentEvent(ended);
  EXPECT_FALSE(chat_.loading);
  EXPECT_EQ(Threads(host_.handed_over), (std::vector<std::string>{"B"}));
}

TEST_F(AgentTurnBusyTest, ALateEndOfAnOlderTurnDoesNotEndTheQueuedOne) {
  Open("B");
  controller_.MarkAgentBusy("B"); // the queued turn that started after A's end
  AgentEvent late;
  late.type = AgentEventType::LoadingChanged;
  late.loading = false;
  late.thread_id = "A";
  controller_.HandleAgentEvent(late);
  EXPECT_TRUE(controller_.Busy().BusyIn("B"));
  EXPECT_TRUE(chat_.loading);
}

TEST_F(AgentTurnBusyTest, QueuingWhileIdleSendsAtOnce) {
  // The AI went idle while the "@ai+" confirm was open: the queued send must not wait for another turn's end.
  host_.outcomes.push_back(QueuedSendOutcome::Started);
  controller_.QueueSend(Queued("B"));
  EXPECT_EQ(Threads(host_.handed_over), (std::vector<std::string>{"B"}));
  EXPECT_EQ(controller_.QueuedCount(), 0u);
}

TEST_F(AgentTurnBusyTest, NothingIsHandedOverWhileStillBusy) {
  controller_.MarkAgentBusy("A");
  controller_.QueueSend(Queued("B"));
  controller_.DrainQueue();
  EXPECT_TRUE(host_.handed_over.empty());
  EXPECT_EQ(controller_.QueuedCount(), 1u);
}

// --- the queued bubble -------------------------------------------------------------------------

TEST_F(AgentTurnBusyTest, QueuedBubbleShowsInItsOwnThreadOnly) {
  Open("B");
  controller_.MarkAgentBusy("A");
  EXPECT_FALSE(chat_.has_queued);

  ASSERT_TRUE(controller_.QueueSend(Queued("B", "what is the news")));
  EXPECT_TRUE(chat_.has_queued);
  EXPECT_STREQ(chat_.queued_text.c_str(), "what is the news");

  Open("A");
  EXPECT_FALSE(chat_.has_queued) << "the bubble belongs to B";
  EXPECT_STREQ(chat_.queued_text.c_str(), "");
  Open("B");
  EXPECT_TRUE(chat_.has_queued);
}

TEST_F(AgentTurnBusyTest, QueuingForAnotherThreadShowsNoBubbleHere) {
  Open("A");
  controller_.MarkAgentBusy("A");
  ASSERT_TRUE(controller_.QueueSend(Queued("B")));
  EXPECT_FALSE(chat_.has_queued);
  EXPECT_STREQ(chat_.queued_text.c_str(), "");
}

TEST_F(AgentTurnBusyTest, TakingTheQueuedSendRemovesTheBubble) {
  Open("B");
  controller_.MarkAgentBusy("A");
  controller_.QueueSend(Queued("B", "text"));
  const auto taken = controller_.TakeQueued("B");
  ASSERT_TRUE(taken.has_value());
  EXPECT_EQ(taken->text, "text");
  EXPECT_FALSE(chat_.has_queued);
  EXPECT_STREQ(chat_.queued_text.c_str(), "");
  EXPECT_FALSE(controller_.HasQueued("B"));
  EXPECT_FALSE(controller_.TakeQueued("B").has_value());
}

TEST_F(AgentTurnBusyTest, ASecondQueuedSendForTheSameThreadIsRefused) {
  controller_.MarkAgentBusy("A");
  EXPECT_TRUE(controller_.QueueSend(Queued("B", "first")));
  EXPECT_FALSE(controller_.QueueSend(Queued("B", "second")));
  EXPECT_EQ(controller_.QueuedCount(), 1u);
}

// --- the stop key ------------------------------------------------------------------------------

TEST_F(AgentTurnBusyTest, StopReachesTheSessionOnlyFromTheThreadWhoseTurnRuns) {
  BindSession();
  controller_.MarkAgentBusy("A");

  Open("B");
  controller_.OnStopTurn();
  EXPECT_EQ(cancel_calls_, 0);

  Open("A");
  controller_.OnStopTurn();
  EXPECT_EQ(cancel_calls_, 1);
  EXPECT_EQ(cancelled_thread_, "A") << "only that thread's turn is stopped";
}

TEST_F(AgentTurnBusyTest, StopWithNothingRunningDoesNothing) {
  BindSession();
  Open("A");
  controller_.OnStopTurn();
  EXPECT_EQ(cancel_calls_, 0);
}

// --- a held send -------------------------------------------------------------------------------

HeldAgentSend::Send Held(const std::string& thread, bool chip = false) {
  return {.text = "held question", .payload = std::nullopt, .from_home_chip = chip, .thread_id = thread};
}

TEST(HeldSendFateBusyTest, OnlyAReplyInTheSendsOwnThreadHoldsItBack) {
  // The third argument is now "a turn runs in the send's own thread".
  EXPECT_EQ(HeldSendFateOf(Held("B"), "B", false), HeldSendFate::Send);
  EXPECT_EQ(HeldSendFateOf(Held("B"), "B", true), HeldSendFate::BackToDraft);
  EXPECT_EQ(HeldSendFateOf(Held("B", true), "B", true), HeldSendFate::Drop);
  EXPECT_EQ(HeldSendFateOf(Held("B"), "A", false), HeldSendFate::BackToDraft);
}

TEST_F(AgentTurnBusyTest, HeldSendGoesOutWhenOnlyAnotherThreadIsBusy) {
  BindSession();
  Open("B");
  controller_.MarkAgentBusy("A");
  controller_.HoldSend(Held("B"));
  controller_.Tick();
  ASSERT_EQ(host_.sent.size(), 1u) << "SendUserText decides (queues) it; the held slot does not block on A's turn";
  EXPECT_EQ(host_.sent[0].text, "held question");
}

TEST_F(AgentTurnBusyTest, HeldSendGoesBackToTheDraftWhenItsOwnThreadIsBusy) {
  BindSession();
  Open("B");
  controller_.MarkAgentBusy("B");
  controller_.HoldSend(Held("B"));
  controller_.Tick();
  EXPECT_TRUE(host_.sent.empty());
  ASSERT_EQ(host_.put_back.size(), 1u);
  EXPECT_EQ(host_.put_back[0], (std::pair<std::string, std::string>{"B", "held question"}));
}

TEST_F(AgentTurnBusyTest, HeldChipIsDroppedWhenItsOwnThreadIsBusy) {
  BindSession();
  Open("B");
  controller_.MarkAgentBusy("B");
  controller_.HoldSend(Held("B", /*chip=*/true));
  controller_.Tick();
  EXPECT_TRUE(host_.sent.empty());
  EXPECT_TRUE(host_.put_back.empty());
}

TEST_F(AgentTurnBusyTest, HeldSendOfAnotherThreadThanTheOpenOneGoesBackToItsOwnDraft) {
  BindSession();
  Open("A");
  controller_.HoldSend(Held("B"));
  controller_.Tick();
  EXPECT_TRUE(host_.sent.empty());
  // Into B's composer, not into the open A's (one Enter would have sent B's text to A).
  ASSERT_EQ(host_.put_back.size(), 1u);
  EXPECT_EQ(host_.put_back[0].first, "B");
  EXPECT_STREQ(chat_.draft.c_str(), "");
}

// B183: a Brief key renewed on a turn's thread reaches the sessions only once no turn runs (a configure under a
// running turn would rebuild its client and tools).
TEST_F(AgentTurnBusyTest, ARenewedKeyReconfiguresTheSessionsOnceNoTurnRuns) {
  bool busy = true;
  int configures = 0;
  AgentUiPorts ports;
  ports.has_session = [] { return true; };
  ports.any_busy = [&busy] { return busy; };
  ports.configure = [&configures](const AppConfig&) { ++configures; };
  controller_.BindPorts(std::move(ports));

  controller_.ReloadAgentConfigWhenIdle();
  controller_.Tick();
  EXPECT_EQ(configures, 0);
  busy = false;
  controller_.Tick();
  EXPECT_EQ(configures, 1);
  controller_.Tick();
  EXPECT_EQ(configures, 1); // once
}

TEST_F(AgentTurnBusyTest, AnotherChatsTurnIsSaidAboveTheComposer) {
  controller_.MarkAgentBusy("A");
  Open("B");
  controller_.RefreshBusyForActiveThread();
  EXPECT_TRUE(chat_.busy_elsewhere);
  EXPECT_FALSE(chat_.loading);
  Open("A");
  controller_.RefreshBusyForActiveThread();
  EXPECT_FALSE(chat_.busy_elsewhere) << "in its own chat it is \"thinking\", not \"another chat\"";
  controller_.MarkAgentIdle("A");
  Open("B");
  controller_.RefreshBusyForActiveThread();
  EXPECT_FALSE(chat_.busy_elsewhere);
}

// --- several chats at once (DEV/PLAN-ai-concurrent-turns.md, step 3) ---------------------------------

/** The sessions as the controller sees them: a cap, the chats whose turn runs, Stop per chat. */
struct FakeSessions {
  size_t cap = kMaxConcurrentTurns;
  std::set<std::string> running;
  std::vector<std::string> cancelled;

  TurnStart CanStart(const std::string& thread_id) const {
    if (running.count(thread_id) > 0) {
      return TurnStart::BusyHere;
    }
    return running.size() >= cap ? TurnStart::Full : TurnStart::Yes;
  }
};

class AgentTurnConcurrentTest : public AgentTurnBusyTest {
protected:
  void Bind(const size_t cap) {
    sessions_.cap = cap;
    AgentUiPorts ports;
    ports.has_session = [] { return true; };
    ports.can_start = [this](const std::string& thread_id) { return sessions_.CanStart(thread_id); };
    ports.max_thread_turns = [this] { return sessions_.cap; };
    ports.is_busy = [this](const std::string& thread_id) { return sessions_.running.count(thread_id) > 0; };
    ports.cancel = [this](const std::string& thread_id) { sessions_.cancelled.push_back(thread_id); };
    controller_.BindPorts(std::move(ports));
    controller_.SetUseLlm(true);
    host_.on_started = [this](const std::string& thread_id) {
      sessions_.running.insert(thread_id);
      controller_.MarkAgentBusy(thread_id);
    };
  }

  /** What ChatController does with an AI send in `thread_id`: DecideSend, then start it or queue it. */
  SendDecision Send(const std::string& thread_id) {
    const SendDecision decision = DecideSend(true, controller_.CanStart(thread_id),
                                             controller_.Busy().BusyIn(thread_id), controller_.HasQueued(thread_id));
    if (decision == SendDecision::Send) {
      sessions_.running.insert(thread_id);
      controller_.MarkAgentBusy(thread_id);
    } else if (decision == SendDecision::Queue) {
      EXPECT_TRUE(controller_.QueueSend(Queued(thread_id)));
    }
    return decision;
  }

  void End(const std::string& thread_id) {
    sessions_.running.erase(thread_id);
    controller_.HandleAgentEvent(Loading(false, thread_id));
  }

  FakeSessions sessions_;
};

TEST_F(AgentTurnConcurrentTest, TwoThreadsThinkAtOnceThirdQueuesAndStartsWhenOneEnds) {
  Bind(2); // two at once here; the product answers kMaxConcurrentTurns
  Open("A");
  EXPECT_EQ(Send("A"), SendDecision::Send);
  EXPECT_EQ(Send("B"), SendDecision::Send) << "B does not wait for A";
  EXPECT_TRUE(chat_.loading);
  Open("B");
  EXPECT_TRUE(chat_.loading) << "both chats think at once";
  EXPECT_FALSE(chat_.busy_elsewhere);

  Open("C");
  EXPECT_TRUE(chat_.busy_elsewhere) << "a question here would wait";
  host_.outcomes = {QueuedSendOutcome::Started};
  EXPECT_EQ(Send("C"), SendDecision::Queue);
  EXPECT_TRUE(host_.handed_over.empty());
  EXPECT_TRUE(chat_.has_queued);
  EXPECT_FALSE(chat_.loading);
  EXPECT_STREQ(chat_.queued_note.c_str(), Tr("chat.ai_queue.pending_cap", {{"count", "2"}}).c_str());

  End("A");
  EXPECT_EQ(Threads(host_.handed_over), (std::vector<std::string>{"C"})) << "A's end frees a turn for C";
  EXPECT_FALSE(chat_.has_queued);
  EXPECT_TRUE(chat_.loading) << "C thinks now";
  EXPECT_TRUE(controller_.Busy().BusyIn("B"));
  EXPECT_FALSE(controller_.Busy().BusyIn("A"));
}

TEST_F(AgentTurnConcurrentTest, SeveralQueuedSendsStartWhileTurnsAreFree) {
  Bind(3);
  for (const char* thread : {"A", "B", "C"}) {
    EXPECT_EQ(Send(thread), SendDecision::Send) << thread;
  }
  EXPECT_EQ(Send("D"), SendDecision::Queue);
  EXPECT_EQ(Send("E"), SendDecision::Queue);
  EXPECT_EQ(Send("F"), SendDecision::Queue);

  host_.outcomes = {QueuedSendOutcome::Started, QueuedSendOutcome::Started, QueuedSendOutcome::Started};
  sessions_.running.erase("A");
  sessions_.running.erase("B");
  End("C"); // three ended before the screen heard of them: one drain hands over as many as are free
  controller_.HandleAgentEvent(Loading(false, "A"));
  controller_.HandleAgentEvent(Loading(false, "B"));
  EXPECT_EQ(Threads(host_.handed_over), (std::vector<std::string>{"D", "E", "F"}));
  EXPECT_EQ(controller_.QueuedCount(), 0u);
}

TEST_F(AgentTurnConcurrentTest, QueuedSendCancelsWithEscape) {
  Bind(1);
  EXPECT_EQ(Send("A"), SendDecision::Send);
  Open("B");
  EXPECT_EQ(Send("B"), SendDecision::Queue);
  ASSERT_TRUE(chat_.has_queued);

  // One Escape in B's composer cancels its queued question (ChatController::CancelQueuedHere takes it).
  ASSERT_EQ(DecideEscape(1000, std::nullopt, controller_.HasQueued("B"), controller_.Busy().BusyIn("B")),
            EscapeAction::CancelQueued);
  const auto taken = controller_.TakeQueued("B");
  ASSERT_TRUE(taken.has_value());
  EXPECT_FALSE(chat_.has_queued);

  host_.outcomes = {QueuedSendOutcome::Started};
  End("A");
  EXPECT_TRUE(host_.handed_over.empty()) << "a cancelled question is never sent";
  EXPECT_TRUE(sessions_.cancelled.empty()) << "cancelling a queued question stops no turn";
}

TEST_F(AgentTurnConcurrentTest, FullFromTheSessionsGoesToTheQueueNotTheFloor) {
  // The screen has heard of no turn, yet the sessions are full (turns it was not told of): the send is queued, kept,
  // and handed over once the sessions can start it.
  Bind(1);
  sessions_.running.insert("X");
  ASSERT_FALSE(controller_.Busy().Any());
  Open("B");
  EXPECT_EQ(Send("B"), SendDecision::Queue);
  EXPECT_EQ(controller_.QueuedCount(), 1u);
  EXPECT_TRUE(host_.handed_over.empty());
  EXPECT_TRUE(host_.put_back.empty()) << "nothing dropped, nothing bounced";

  host_.outcomes = {QueuedSendOutcome::Started};
  End("X"); // an end the screen did not expect still frees the turn
  EXPECT_EQ(Threads(host_.handed_over), (std::vector<std::string>{"B"}));
}

TEST_F(AgentTurnConcurrentTest, AGuestIsAnsweredOneChatAtATime) {
  Bind(kMaxConcurrentGuestTurns);
  EXPECT_EQ(Send("A"), SendDecision::Send);
  Open("B");
  EXPECT_EQ(Send("B"), SendDecision::Queue);
  EXPECT_STREQ(chat_.queued_note.c_str(), Tr("chat.ai_queue.pending").c_str()) << "one at a time: no number to say";
}

TEST_F(AgentTurnConcurrentTest, StopEndsOnlyTheOpenChatsTurn) {
  Bind(3);
  EXPECT_EQ(Send("A"), SendDecision::Send);
  EXPECT_EQ(Send("B"), SendDecision::Send);
  Open("B");
  controller_.OnStopTurn();
  EXPECT_EQ(sessions_.cancelled, std::vector<std::string>{"B"});
  End("B");
  EXPECT_TRUE(controller_.Busy().BusyIn("A")) << "A goes on answering";
}

TEST_F(AgentTurnConcurrentTest, StepLabelsStayInTheirOwnChat) {
  Bind(3);
  EXPECT_EQ(Send("A"), SendDecision::Send);
  EXPECT_EQ(Send("B"), SendDecision::Send);
  Open("A");
  AgentEvent step;
  step.type = AgentEventType::ToolActivity;
  step.tool_name = "search_web";
  step.status = "tool";
  step.thread_id = "B";
  controller_.HandleAgentEvent(step);
  EXPECT_STREQ(chat_.status.c_str(), "") << "B's step is not shown in A";
  Open("B");
  EXPECT_STRNE(chat_.status.c_str(), "");
  End("B");
  EXPECT_STREQ(chat_.status.c_str(), "");
}

// --- the Home session's turn (its events name no thread) -----------------------------------------------

AgentEvent HomeDelta(const std::string& entry_id, const std::string& text) {
  AgentEvent event;
  event.type = AgentEventType::AssistantDelta;
  event.entry_id = entry_id;
  event.text = text; // thread_id empty: the Home session
  return event;
}

TEST_F(AgentTurnBusyTest, AHomeStreamShowsInItsChatAndIsClearedAtItsEnd) {
  AgentUiPorts ports;
  ports.has_session = [] { return true; };
  ports.submit = [](const std::string&, std::optional<std::string>) { return SubmitOutcome::Started; };
  controller_.BindPorts(std::move(ports));
  host_.messaging_ready = true;
  Open("A");
  controller_.SubmitHomeQuestion("A", "hello", std::nullopt);

  controller_.HandleAgentEvent(HomeDelta("e1", "Hel"));
  ASSERT_FALSE(chat_.messages.empty());
  EXPECT_STREQ(chat_.messages.back().message_id.c_str(), "streaming-e1") << "the Home answer streams into A";
  EXPECT_EQ(chat_links_.count("streaming-e1"), 1u);

  controller_.HandleAgentEvent(Loading(false)); // ended without an answer
  EXPECT_EQ(chat_links_.count("streaming-e1"), 0u) << "nothing of the stream is left behind";
  EXPECT_FALSE(controller_.Busy().Any());
}

TEST_F(AgentTurnBusyTest, AHomeTurnStartedElsewhereShowsThinkingAndIsRecovered) {
  // A Home card resumed (or a Home button) starts a Home turn without SubmitHomeQuestion.
  bool home_busy = true;
  AgentUiPorts ports;
  ports.has_session = [] { return true; };
  ports.cancel = [this](const std::string& thread_id) {
    ++cancel_calls_;
    cancelled_thread_ = thread_id;
  };
  ports.is_busy = [&home_busy](const std::string& thread_id) { return thread_id.empty() && home_busy; };
  controller_.BindPorts(std::move(ports));
  controller_.SetUseLlm(true);
  Open("A");

  controller_.HandleAgentEvent(Loading(true)); // no thread: the Home session
  EXPECT_TRUE(chat_.loading) << "thinking shows in the open chat";
  controller_.OnStopTurn();
  EXPECT_EQ(cancel_calls_, 1);
  EXPECT_EQ(cancelled_thread_, "") << "the stop reaches the Home session";

  // Its end is never heard: once the Home session has no turn for 2 s the chat stops "thinking".
  home_busy = false;
  controller_.Tick();
  std::this_thread::sleep_for(std::chrono::milliseconds(2100));
  controller_.Tick();
  EXPECT_FALSE(controller_.Busy().Any());
  EXPECT_FALSE(chat_.loading);
}

TEST_F(AgentTurnBusyTest, AnotherChatsStreamIsRenderedOnlyWhenShown) {
  host_.messaging_ready = true;
  Open("A");
  AgentEvent delta;
  delta.type = AgentEventType::AssistantDelta;
  delta.entry_id = "e2";
  delta.thread_id = "B";
  delta.text = "answer in B";
  controller_.HandleAgentEvent(delta);
  EXPECT_EQ(chat_links_.count("streaming-e2"), 0u) << "B is not on screen: no Markdown rendered for it";
  EXPECT_TRUE(chat_.messages.empty());

  Open("B");
  controller_.Tick();
  ASSERT_FALSE(chat_.messages.empty());
  EXPECT_STREQ(chat_.messages.back().message_id.c_str(), "streaming-e2");
  EXPECT_EQ(chat_links_.count("streaming-e2"), 1u);
}

// --- errors -----------------------------------------------------------------------------------

TEST_F(AgentTurnBusyTest, AnErrorWritesIntoHomeOnlyForHomesOwnTurn) {
  std::vector<std::string> written; // Home entries the error text was written into
  AgentUiPorts ports;
  ports.has_session = [] { return true; };
  ports.complete_assistant_message = [&written](const std::string& entry_id, const std::string&) {
    written.push_back(entry_id);
  };
  ports.set_assistant_display_plain = [](const std::string&, const std::string&) {};
  controller_.BindPorts(std::move(ports));
  Open("A");

  AgentEvent error;
  error.type = AgentEventType::Error;
  error.message = "model unavailable";
  error.thread_id = "X";
  error.entry_id = "question-in-x";
  controller_.HandleAgentEvent(error);
  EXPECT_TRUE(written.empty()) << "chat X's error must not touch Home";

  error.thread_id.clear();
  error.entry_id.clear();
  controller_.HandleAgentEvent(error);
  EXPECT_TRUE(written.empty()) << "an error outside any turn must not touch Home";

  error.entry_id = "home-question";
  controller_.HandleAgentEvent(error);
  ASSERT_EQ(written.size(), 1u);
  EXPECT_EQ(written[0], "home-question") << "Home's own turn: written into that turn's entry";
}

// --- deleting an AI conversation ---------------------------------------------------------------

TEST_F(AgentTurnBusyTest, DeletingAnAiConversationStopsItsTurnAndDropsItsQueuedSend) {
  BindSession();
  Open("A");
  controller_.HandleAgentEvent(Loading(true, "A"));
  controller_.HandleAgentEvent(Loading(true, "B"));
  ASSERT_TRUE(controller_.QueueSend(Queued("C")));

  controller_.ForgetThread("A");
  EXPECT_EQ(cancel_calls_, 1);
  EXPECT_EQ(cancelled_thread_, "A") << "only the deleted conversation's turn is stopped";
  EXPECT_FALSE(controller_.Busy().BusyIn("A"));
  EXPECT_TRUE(controller_.Busy().BusyIn("B")) << "the other chats go on answering";

  controller_.ForgetThread("C");
  EXPECT_FALSE(controller_.HasQueued("C")) << "a question queued for a deleted chat has nowhere to go";
  EXPECT_EQ(cancel_calls_, 1) << "C had no turn running, nothing to stop";
}

TEST_F(AgentTurnBusyTest, TheDeletedConversationListIsEmptiedOnResetAndProfileReset) {
  BindSession();
  Open("B");
  for (const bool full_reset : {true, false}) {
    controller_.ForgetThread("A");
    controller_.HandleAgentEvent(Loading(true, "A"));
    EXPECT_FALSE(controller_.Busy().BusyIn("A")) << "dropped while remembered";
    if (full_reset) {
      controller_.Reset();
    } else {
      controller_.ClearForgottenThreads();
    }
    controller_.HandleAgentEvent(Loading(true, "A"));
    EXPECT_TRUE(controller_.Busy().BusyIn("A")) << "a thread with the same id in a new profile works again";
    controller_.HandleAgentEvent(Loading(false, "A"));
  }
}

TEST_F(AgentTurnBusyTest, ALateEventOfADeletedConversationIsIgnored) {
  BindSession();
  Open("B");
  controller_.HandleAgentEvent(Loading(true, "A"));
  controller_.ForgetThread("A");

  controller_.HandleAgentEvent(Loading(true, "A")); // the session was still streaming
  EXPECT_FALSE(controller_.Busy().BusyIn("A")) << "no \"thinking\" comes back for a deleted chat";

  AgentEvent delta;
  delta.type = AgentEventType::AssistantDelta;
  delta.thread_id = "A";
  delta.entry_id = "q1";
  delta.text = "partial answer";
  controller_.HandleAgentEvent(delta);
  EXPECT_TRUE(controller_.StreamingText("A").empty()) << "no streamed row for a deleted chat";

  AgentEvent ready;
  ready.type = AgentEventType::AssistantReady;
  ready.thread_id = "A";
  ready.entry_id = "q1";
  ready.text = "answer";
  controller_.HandleAgentEvent(ready); // would store a message into (and so re-create) the thread
  EXPECT_FALSE(controller_.Busy().Any());
}

// A Brief guest key on its way (the mint runs off the UI thread now): the setup banner keeps what it showed, rather than
// flashing "Brief unavailable" until the key lands. With no mint in flight, a missing key still shows it.
TEST_F(AgentTurnBusyTest, NoBriefUnavailableBannerWhileTheKeyMintIsInFlight) {
  host_.store.Mutable().config.llm.base_url = "https://llm.example/api/llm/v1";
  host_.store.Mutable().config.llm.preset = "brief";
  std::vector<std::string> banners;
  ShellFeedbackPorts ports;
  ports.show_banner = [&](const std::string& message, bool) { banners.push_back(message); };
  UserFeedback::BindPorts(ports);

  auto ticket = controller_.BriefKeyRun()->TryStart();
  ASSERT_TRUE(ticket);
  controller_.RefreshLlmSetupBanner();
  EXPECT_TRUE(banners.empty()) << "a mint in flight: no unavailable banner";

  EXPECT_FALSE(controller_.BriefKeyRun()->Finish(*ticket));
  controller_.RefreshLlmSetupBanner();
  EXPECT_EQ(banners.size(), 1u) << "no key and no mint: the banner says so";

  UserFeedback::BindPorts({});
}

// The Home plus menu always lists Camera first, then Photos (the camera's own notice tells when it is unavailable).
TEST(HomeAttachMenuTest, ListsCameraPhotosThenFileUnconditionally) {
  int camera = 0, photos = 0, file = 0;
  const std::vector<ContextMenuAction> actions =
      AgentTurnController::HomeAttachActions([&] { ++camera; }, [&] { ++photos; }, [&] { ++file; });
  ASSERT_EQ(actions.size(), 3u);
  EXPECT_EQ(actions[0].id, "home_attach_camera");
  EXPECT_EQ(actions[1].id, "home_attach_photo");
  EXPECT_EQ(actions[2].id, "home_attach_file");
  EXPECT_FALSE(actions[2].enabled);
  EXPECT_FALSE(actions[0].enabled) << "no availability gate";
  EXPECT_FALSE(actions[1].enabled);
  EXPECT_FALSE(actions[0].icon.empty());
  actions[0].run();
  actions[1].run();
  actions[2].run();
  EXPECT_EQ(camera, 1);
  EXPECT_EQ(photos, 1);
  EXPECT_EQ(file, 1);
}

} // namespace
} // namespace pbr

namespace pbr {
namespace {

// A news read (DEV/PLAN-news-inline-digest.md) is a turn of its AI thread like any other: "thinking" with the step
// "Reading “title”", the stop key stops it, and a question there waits for it. Its answer is never stored or drawn
// by the chat screen (the session stored it hidden), and its end reaches the screen, which updates the reader.
TEST_F(AgentTurnBusyTest, ANewsReadShowsAsTheThreadsTurnAndStopsLikeOne) {
  ASSERT_TRUE(LocalizationService::Instance().LoadFromAssets(PP_BROWSER_ASSETS_DIR));
  LocalizationService::Instance().SetPreferredLanguage("en");
  std::vector<std::pair<std::string, std::string>> submitted;
  std::string sent_title;
  AgentUiPorts ports;
  ports.has_session = [] { return true; };
  ports.submit_news_read = [&](const std::string& thread_id, const std::string& text, const std::string& title, bool) {
    submitted.push_back({thread_id, text});
    sent_title = title;
    return SubmitOutcome::Started;
  };
  ports.cancel = [this](const std::string& thread_id) {
    ++cancel_calls_;
    cancelled_thread_ = thread_id;
  };
  controller_.BindPorts(std::move(ports));
  Open("A");

  ASSERT_EQ(controller_.StartNewsRead("A", "https://n.example/a\nWhat's in the article", "Rates rise"),
            SubmitOutcome::Started);
  ASSERT_EQ(submitted.size(), 1u);
  EXPECT_EQ(submitted[0].second, "https://n.example/a\nWhat's in the article");
  EXPECT_EQ(sent_title, "Rates rise") << "the title goes beside the message, as data";
  EXPECT_TRUE(controller_.ReadingNews("A"));
  EXPECT_TRUE(chat_.loading) << "the composer shows the stop key";
  EXPECT_EQ(std::string(chat_.status.c_str()), "Reading \u201cRates rise\u201d");
  EXPECT_EQ(controller_.CanStart("A"), TurnStart::BusyHere) << "a question here waits for the read";

  AgentEvent step;
  step.type = AgentEventType::ToolActivity;
  step.tool_name = "read_url";
  step.status = "tool";
  step.thread_id = "A";
  controller_.HandleAgentEvent(step);
  EXPECT_NE(std::string(chat_.status.c_str()).find("Rates rise"), std::string::npos) << "the label stays";

  AgentEvent ready;
  ready.type = AgentEventType::AssistantReady;
  ready.thread_id = "A";
  ready.entry_id = "digest-1";
  ready.text = "Source: n.example";
  ready.render_mode = RenderMode::Markdown;
  ready.answer_kind = "news_digest";
  controller_.HandleAgentEvent(ready);
  EXPECT_TRUE(chat_links_.empty()) << "the chat screen never stores or draws the digest";

  controller_.OnStopTurn();
  EXPECT_EQ(cancel_calls_, 1);
  EXPECT_EQ(cancelled_thread_, "A");

  controller_.HandleAgentEvent(Loading(false, "A"));
  EXPECT_FALSE(controller_.ReadingNews("A"));
  EXPECT_FALSE(chat_.loading);
  EXPECT_EQ(host_.ended, std::vector<std::string>{"A"});
}

// A news read's streamed text goes to the reader (the host), never into the chat as a streaming bubble; an ordinary
// turn's text in another chat still streams as before.
TEST_F(AgentTurnBusyTest, ANewsReadsStreamedTextGoesToTheReaderNotTheChat) {
  host_.messaging_ready = true;
  AgentUiPorts ports;
  ports.has_session = [] { return true; };
  ports.submit_news_read = [](const std::string&, const std::string&, const std::string&, bool) {
    return SubmitOutcome::Started;
  };
  controller_.BindPorts(std::move(ports));
  Open("A");
  ASSERT_EQ(controller_.StartNewsRead("A", "https://n.example/a\nWhat's in the article", "Rates rise"),
            SubmitOutcome::Started);
  const size_t rows_before = chat_.messages.size();

  AgentEvent delta;
  delta.type = AgentEventType::AssistantDelta;
  delta.thread_id = "A";
  delta.entry_id = "req-1";
  delta.text = "n.example \u00b7 Nov 24\n\n";
  controller_.HandleAgentEvent(delta);
  delta.text += "The article says rates rose.";
  controller_.HandleAgentEvent(delta);
  controller_.Tick();

  ASSERT_EQ(host_.news_text.size(), 2u);
  EXPECT_EQ(host_.news_text[0], (std::pair<std::string, std::string>{"A", "n.example \u00b7 Nov 24\n\n"}));
  EXPECT_EQ(host_.news_text[1].second, "n.example \u00b7 Nov 24\n\nThe article says rates rose.");
  EXPECT_EQ(chat_.messages.size(), rows_before) << "no streaming bubble in the chat";
  EXPECT_TRUE(chat_links_.empty());

  // Once the read ended, a later turn of the chat streams into it as usual.
  controller_.HandleAgentEvent(Loading(false, "A"));
  delta.entry_id = "q-2";
  delta.text = "An ordinary answer";
  controller_.HandleAgentEvent(delta);
  EXPECT_EQ(host_.news_text.size(), 2u);
  EXPECT_EQ(chat_.messages.size(), rows_before + 1) << "the ordinary answer's streaming bubble";
}

// "Try again" after a failed read takes the path of a tap on an unread item: read now (marked as a retry for the
// metrics line), or, while the chat answers something else, the "wait" pill and no request.
TEST_F(AgentTurnBusyTest, TryAgainReadsTheItemAgainOrWaits) {
  std::vector<bool> retries;
  bool running = false;
  AgentUiPorts ports;
  ports.has_session = [] { return true; };
  ports.submit_news_read = [&](const std::string&, const std::string&, const std::string&, const bool retry) {
    retries.push_back(retry);
    running = true;
    return SubmitOutcome::Started;
  };
  ports.can_start = [&](const std::string&) { return running ? TurnStart::BusyHere : TurnStart::Yes; };
  controller_.BindPorts(std::move(ports));
  Open("A");
  const std::string url = "https://n.example/a";
  ASSERT_EQ(controller_.StartNewsRead("A", url + "\nWhat's in the article", "One"), SubmitOutcome::Started);
  running = false;
  controller_.HandleAgentEvent(Loading(false, "A")); // ended with nothing stored: the failure line and the button
  const NewsReads failed;                            // no digest for it

  ASSERT_EQ(DecideNewsTapFor(failed, url, "", controller_.NewsReadMustWait("A")), NewsTap::StartRead);
  ASSERT_EQ(controller_.StartNewsRead("A", url + "\nWhat's in the article", "One", /*retry=*/true),
            SubmitOutcome::Started);
  EXPECT_EQ(retries, (std::vector<bool>{false, true}));
  EXPECT_TRUE(controller_.ReadingNews("A"));
  running = false;
  controller_.HandleAgentEvent(Loading(false, "A"));

  // Another answer runs in this chat: the retry waits; nothing is asked.
  controller_.MarkAgentBusy("A");
  EXPECT_EQ(DecideNewsTapFor(failed, url, "", controller_.NewsReadMustWait("A")), NewsTap::Wait);
  EXPECT_EQ(retries.size(), 2u);
}

// What a tap on a news item does, against the chat's real busy state (ChatController::ShowNewsItem asks exactly this).
TEST_F(AgentTurnBusyTest, ATapOnANewsItemWaitsStartsOrShowsTheStoredDigest) {
  std::set<std::string> running; // the sessions' threads with a turn
  AgentUiPorts ports;
  ports.has_session = [] { return true; };
  ports.submit_news_read = [&](const std::string& thread_id, const std::string&, const std::string&, bool) {
    running.insert(thread_id);
    return SubmitOutcome::Started;
  };
  ports.can_start = [&](const std::string& thread_id) {
    return running.count(thread_id) > 0 ? TurnStart::BusyHere : TurnStart::Yes;
  };
  controller_.BindPorts(std::move(ports));
  Open("A");
  NewsReads reads;
  reads.digests[NormalizeNewsUrl("https://n.example/read")] = {"d1", "digest"};
  const auto tap = [&](const std::string& url, const std::string& reading_url) {
    return DecideNewsTapFor(reads, url, reading_url, controller_.NewsReadMustWait("A"));
  };

  EXPECT_EQ(tap("https://n.example/new", ""), NewsTap::StartRead);
  EXPECT_EQ(tap("https://n.example/read#comments", ""), NewsTap::ShowStored);

  // Another answer runs in this chat: an unread item waits, a read one still shows at once.
  controller_.MarkAgentBusy("A");
  EXPECT_EQ(tap("https://n.example/new", ""), NewsTap::Wait);
  EXPECT_EQ(tap("https://n.example/read", ""), NewsTap::ShowStored);
  controller_.MarkAgentIdle("A");

  // A read of item 1 runs (the sheet was closed): item 1 shows loading again, item 2 waits.
  ASSERT_EQ(controller_.StartNewsRead("A", "https://n.example/1\nWhat's in the article", "One"),
            SubmitOutcome::Started);
  EXPECT_EQ(tap("https://n.example/1?utm_source=x", "https://n.example/1"), NewsTap::ShowReading);
  EXPECT_EQ(tap("https://n.example/2", "https://n.example/1"), NewsTap::Wait);
  running.erase("A");
  controller_.HandleAgentEvent(Loading(false, "A"));
  EXPECT_EQ(tap("https://n.example/2", ""), NewsTap::StartRead);
}

// The 2-second safety net for a turn end that was never heard also tells the reader (it stops waiting).
TEST_F(AgentTurnBusyTest, ARecoveredNewsReadEndReachesTheReader) {
  AgentUiPorts ports;
  ports.has_session = [] { return true; };
  ports.submit_news_read = [](const std::string&, const std::string&, const std::string&, bool) {
    return SubmitOutcome::Started;
  };
  ports.is_busy = [](const std::string&) { return false; }; // the session's turn is over; its end was lost
  ports.any_busy = [] { return false; };
  controller_.BindPorts(std::move(ports));
  controller_.SetUseLlm(true);
  Open("A");
  ASSERT_EQ(controller_.StartNewsRead("A", "https://n.example/1\nWhat's in the article", "One"),
            SubmitOutcome::Started);
  controller_.Tick();
  std::this_thread::sleep_for(std::chrono::milliseconds(2100));
  controller_.Tick();
  EXPECT_FALSE(controller_.Busy().BusyIn("A"));
  EXPECT_FALSE(controller_.ReadingNews("A"));
  EXPECT_EQ(host_.ended, std::vector<std::string>{"A"});
}

TEST_F(AgentTurnBusyTest, ANewsReadTheSessionDidNotTakeLeavesNothingBusy) {
  AgentUiPorts ports;
  ports.has_session = [] { return true; };
  ports.submit_news_read = [](const std::string&, const std::string&, const std::string&, bool) {
    return SubmitOutcome::BusyHere;
  };
  controller_.BindPorts(std::move(ports));
  Open("A");
  EXPECT_EQ(controller_.StartNewsRead("A", "https://n.example/a\nWhat's in the article", "T"), SubmitOutcome::BusyHere);
  EXPECT_FALSE(controller_.ReadingNews("A"));
  EXPECT_FALSE(controller_.Busy().BusyIn("A"));
}

} // namespace
} // namespace pbr
