// DEV/PLAN-desktop-call-ui.md step C, through the real ShellHost on the real window document and stylesheets (the wide
// layout): the in-call card in the current main pane's call slot (the call's chat under its header, every other page at
// its top), the call's picture in the call's own chat (two thirds of the chat column, a reserve kept under it, collapsed /
// filling the column / filling the window), the keys always on the card, Escape's order, and the phone left alone.
// Measured from boxes, as chat_wide_layout_test and call_ring_card_test do.
#include "common/runtime/AppRuntime.h"
#include "foundation/i18n/LocalizationService.h"
#include "foundation/platform/IAssetLocator.h"
#include "feature/presenters/CallMediaFrame.h"
#include "gui/CallActionsPorts.h"
#include "gui/CallChromeSync.h"
#include "gui/UiFrameStats.h"
#include "gui/chat/ChatDataModel.h"
#include "gui/chat/ChatScreenState.h"
#include "gui/chat/ChatTranscriptScroller.h"
#include "gui/shell/DataModelHost.h"
#include "gui/shell/DocumentLoader.h"
#include "gui/shell/ShellCallChromePorts.h"
#include "gui/shell/ShellCallChromeRml.h"
#include "gui/shell/ShellHost.h"
#include "gui/shell/ShellLayoutRml.h"
#include "gui/shell/ShellNavigationPorts.h"
#include "lib/ui/ShellInterruption.h"
#include "lib/ui/ShellLayout.h"
#include "lib/ui/ViewCatalog.h"

#include <ui/core/Core.h>
#include <ui/dom/Context.h>
#include <ui/dom/Element.h>
#include <ui/dom/ElementDocument.h>
#include <ui/paint/RenderInterface.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace pbr {

/** Reaches ShellHost's private ring tap guard clock (a ring over a call). */
struct ShellHostRingCardAccess {
  static void SetClock(ShellHost& host, std::function<std::chrono::steady_clock::time_point()> now) {
    host.ring_guard_now_ = std::move(now);
  }
  static void Tick(ShellHost& host) { host.TickRingTapGuard(); }
  static bool Guarded(const ShellHost& host) { return host.RingTapGuarded(); }
  static void TickKeys(ShellHost& host) { host.TickPictureKeys(); }
  static bool KeysIdle(const ShellHost& host) { return host.picture_keys_.Idle(); }
  /** What the More / overflow key `key` would list. */
  static std::vector<std::string> MoreLabels(ShellHost& host, const ui::Element* key) {
    std::vector<std::string> labels;
    for (const ContextMenuAction& action : host.CallMoreActions(key)) {
      labels.push_back(action.label);
    }
    return labels;
  }
};

namespace {

using Clock = std::chrono::steady_clock;

class NullRender : public ui::RenderInterface {
public:
  ui::CompiledGeometryHandle CompileGeometry(ui::Span<const ui::Vertex>, ui::Span<const int>) override { return 1; }
  void RenderGeometry(ui::CompiledGeometryHandle, ui::Vector2f, ui::TextureHandle) override {}
  void ReleaseGeometry(ui::CompiledGeometryHandle) override {}
  ui::TextureHandle LoadTexture(ui::Vector2i&, const ui::String&) override { return 0; }
  ui::TextureHandle GenerateTexture(ui::Span<const ui::byte>, ui::Vector2i) override { return 1; }
  void ReleaseTexture(ui::TextureHandle) override {}
  void EnableScissorRegion(bool) override {}
  void SetScissorRegion(ui::Rectanglei) override {}
};

class AssetsLocator : public IAssetLocator {
public:
  std::string Resolve(const std::string& relative) const override {
    return (std::filesystem::path(PP_BROWSER_ASSETS_DIR) / relative).string();
  }
};

struct Box {
  float left, top, right, bottom;
  float W() const { return right - left; }
  float H() const { return bottom - top; }
};

/** A connected 1:1 call in chat `thread` ("" none), with or without video. */
CallChromeSnapshot Call(const char* thread = "t1", const bool video = false, const char* call_id = "c1") {
  CallChromeSnapshot snapshot;
  CallInProgressState& call = snapshot.in_progress;
  call.active = true;
  call.call_id = call_id;
  call.thread_id = thread;
  call.title = video ? "Video call" : "Voice call";
  call.phone_title = "Bob";
  call.peer_avatar_letter = "B";
  call.peer_avatar_tone = 3;
  call.subtitle = "02:14";
  call.elapsed = "02:14";
  call.card_status = video ? "Video call · 02:14" : "Connected · 02:14";
  call.card_note = "Connected directly";
  call.show_camera = true;
  if (video) {
    call.video = true;
    call.stage_visible = true;
    call.camera_on = true;
    call.local_preview = true;
    call.remote_video = true;
  }
  return snapshot;
}

/** A group video call of us and three others in chat `thread`, with `spotlit` (a stream id, or "": the grid). */
CallChromeSnapshot GroupCall(const char* thread = "g1", const std::string& spotlit = "") {
  CallChromeSnapshot snapshot = Call(thread, true, "gc1");
  CallInProgressState& call = snapshot.in_progress;
  call.show_roster = true;
  call.phone_title = "Hikers";
  call.card_status = "4 people · 02:14";
  const char* names[] = {"You", "Ann", "Bea", "Cy"};
  for (int i = 0; i < 4; ++i) {
    CallRosterParticipantState row;
    row.name = names[i];
    row.stream_id = std::to_string(10 + i).c_str();
    row.is_local = i == 0;
    row.video_enabled = true;
    row.has_remote_video = i != 0;
    call.roster.push_back(row);
  }
  call.participant_count = 4;
  call.spotlight_stream = spotlit.c_str();
  if (!spotlit.empty()) {
    for (const CallRosterParticipantState& row : call.roster) {
      (spotlit == row.stream_id.c_str() ? call.spotlight_rows : call.strip_rows).push_back(row);
    }
  }
  return snapshot;
}

/**
 * A group video call of us and `remote` others in the chat t1 (streams 11..), the first `with_video` of them with a picture;
 * `spotlit` as GroupCall. The people are named P1.. so a tile can be told by its name.
 */
CallChromeSnapshot GroupOf(const int remote, const int with_video, const std::string& spotlit = "") {
  CallChromeSnapshot snapshot = Call("t1", true, "gc1");
  CallInProgressState& call = snapshot.in_progress;
  call.show_roster = true;
  call.phone_title = "Hikers";
  call.card_status = "group";
  call.roster.clear();
  for (int i = 0; i <= remote; ++i) {
    CallRosterParticipantState row;
    row.name = i == 0 ? "You" : ("P" + std::to_string(i)).c_str();
    row.stream_id = std::to_string(10 + i).c_str();
    row.is_local = i == 0;
    row.video_enabled = i == 0 || i <= with_video;
    row.has_remote_video = i != 0 && i <= with_video;
    call.roster.push_back(row);
  }
  call.participant_count = remote + 1;
  call.spotlight_stream = spotlit.c_str();
  if (!spotlit.empty()) {
    for (const CallRosterParticipantState& row : call.roster) {
      (spotlit == row.stream_id.c_str() ? call.spotlight_rows : call.strip_rows).push_back(row);
    }
  }
  return snapshot;
}

class CallCardTest : public testing::Test {
protected:
  void SetUp() override {
    ui::SetRenderInterface(&renderer_);
    ASSERT_TRUE(ui::Initialise());
    ASSERT_TRUE(ui::LoadFontFace(Path("fonts/LatoLatin-Regular.ttf")));
    ASSERT_TRUE(ui::LoadFontFace(Path("fonts/Inter-Regular.ttf"), /*fallback_face=*/true));
    ASSERT_TRUE(LocalizationService::Instance().LoadFromAssets(PP_BROWSER_ASSETS_DIR));
    LocalizationService::Instance().SetPreferredLanguage("en");
    context_ = ui::CreateContext("call-card-test", {1280, 800});
    ASSERT_NE(context_, nullptr);
    AppRuntime::ShutdownUI();
    AppRuntime::InitializeUI();
    IAssetLocator::SetInstance(&locator_);
    ViewCatalog::ClearCache();
    host_.Initialize(context_);
    ASSERT_TRUE(host_.RegisterWindowModel(context_));
    ASSERT_TRUE(DataModelHost::Instance().Register(context_, "chat", [this](ui::DataModelConstructor& ctor) {
      BindChatScreenState(ctor, chat_);
      ctor.BindEventCallback("messages_scroll", [this](ui::DataModelHandle, ui::Event&, const ui::VariantList&) {
        if (scroller_) {
          scroller_->OnMessagesScroll();
        }
      });
    }));
    ASSERT_TRUE(DataModelHost::Instance().Register(
        context_, "shell", [this](ui::DataModelConstructor& ctor) { BindChatShellState(ctor, shell_); }));
    document_ = DocumentLoader::LoadFile(context_, Path("samples/window_shell.rml"));
    ASSERT_NE(document_, nullptr);
    host_.State().layout_mode = LayoutMode::Expanded;
    ShellLayout::SyncLayoutModeString(host_.State());
    host_.State().titlebar_visible = false;
    chat_.use_messages_layout = true;
    chat_.has_turns = true;
    chat_.thread_title = "Bob";
    chat_.show_call_actions = true;
    host_.RegisterPane(
        {.key = "chat", .rml_path = "views/chat.rml", .role = PaneRole::Primary, .provides_composer = true});
    host_.RegisterPane({.key = "contact_detail", .rml_path = "views/contact_detail.rml"});
    host_.RegisterPane({.key = "settings_detail", .rml_path = "views/settings_detail.rml"});
    host_.RegisterPane({.key = "home", .rml_path = "views/home.rml"});
    host_.SetOpenChatThread([this]() { return open_thread_; });
    host_.SettleStartupCoverArm(); // the app has been running: no start's logo over the page
    Clock::time_point* now = &now_;
    ShellHostRingCardAccess::SetClock(host_, [now]() { return *now; });
    now_ = Clock::now();
    host_.BindCallActions(Actions());
  }

  void TearDown() override {
    scroller_.reset();
    host_.BindCallActions({});
    host_.ApplyCallChromeSnapshot(CallChromeSnapshot{}, CallChromeUpdate::Remount);
    Settle();
    AppRuntime::ShutdownUI();
    AppRuntime::InitializeUI();
    IAssetLocator::SetInstance(nullptr);
    ViewCatalog::ClearCache();
    // DocumentLoader keeps the page it loaded in a static: left set, the next test's load would close a freed document.
    DocumentLoader::CloseActive(context_);
    DataModelHost::Instance().Clear();
    ui::RemoveContext("call-card-test");
    ui::Shutdown();
    ui::SetRenderInterface(nullptr);
  }

  static std::string Path(const char* relative) { return std::string(PP_BROWSER_ASSETS_DIR) + "/" + relative; }

  CallActionsPorts Actions() {
    CallActionsPorts ports;
    ports.open_call_chat = [this]() { ++opens_; };
    ports.toggle_mute = [this]() { ++mutes_; };
    ports.toggle_camera = [this]() { ++cameras_; };
    ports.leave_active = [this]() { ++leaves_; };
    ports.spotlight_grid = [this]() { ++grids_; };
    ports.spotlight_toggle_fill = [this]() { ++fill_toggles_; };
    ports.spotlight_choose_fill = [this](const bool fill) { fill_choices_.push_back(fill); };
    ports.spotlight_participant = [this](const std::string& stream) { spots_.push_back(stream); };
    ports.accept_incoming = [this]() { ++accepts_; };
    ports.decline_incoming = [this]() { ++declines_; };
    return ports;
  }

  void Settle() {
    for (int i = 0; i < 4; ++i) {
      AppRuntime::RunUITasks();
      context_->Update();
    }
  }

  /** The wide window showing `key` as the main pane (or the nav tab's empty state for ""); `thread` is the open chat. */
  void Show(const std::string& key, const NavTab tab = NavTab::Sessions, const char* thread = "t1") {
    open_thread_ = key == "chat" ? thread : "";
    host_.SelectNavTab(tab);
    if (key.empty()) {
      host_.ClearPrimaryPane();
    } else {
      host_.SetPrimaryPane(key);
    }
    host_.SyncLayout();
    Settle();
  }

  void Apply(const CallChromeSnapshot& snapshot) {
    host_.ApplyCallChromeSnapshot(snapshot, CallChromeUpdate::Remount);
    Settle();
  }
  void End() { Apply(CallChromeSnapshot{}); }

  /** A window whose chat column (the main pane) is `pane_dp` tall. */
  void PaneHeight(const float pane_dp) {
    Show("chat");
    const float now = BoxOf(Id("pane-chat")).H();
    const ui::Vector2i dims = context_->GetDimensions();
    context_->SetDimensions({dims.x, dims.y + static_cast<int>(std::lround(pane_dp - now))});
    host_.SyncLayout();
    Settle();
    ASSERT_NEAR(BoxOf(Id("pane-chat")).H(), pane_dp, 0.5f);
  }

  ui::Element* Id(const char* id) { return document_->GetElementById(id); }
  ui::Element* First(const char* cls) {
    ui::ElementList found;
    document_->GetElementsByClassName(found, cls);
    return found.empty() ? nullptr : found[0];
  }
  int Count(const char* cls) {
    ui::ElementList found;
    document_->GetElementsByClassName(found, cls);
    return static_cast<int>(found.size());
  }
  /** The shown elements of class `cls` inside `root`, in document order (a data-for keeps its hidden template). */
  static std::vector<ui::Element*> ShownIn(ui::Element* root, const char* cls) {
    std::vector<ui::Element*> out;
    if (!root) {
      return out;
    }
    ui::ElementList found;
    root->GetElementsByClassName(found, cls);
    for (ui::Element* element : found) {
      if (element->IsVisible(true)) {
        out.push_back(element);
      }
    }
    return out;
  }
  /** How many elements of class `cls` inside `root` are shown (a data-for keeps its hidden template). */
  static int Shown(ui::Element* root, const char* cls) {
    ui::ElementList found;
    root->GetElementsByClassName(found, cls);
    int shown = 0;
    for (ui::Element* element : found) {
      shown += element->IsVisible(true) ? 1 : 0;
    }
    return shown;
  }
  static bool Within(ui::Element* inner, ui::Element* outer) {
    for (ui::Element* up = inner; up; up = up->GetParentNode()) {
      if (up == outer) {
        return true;
      }
    }
    return false;
  }
  bool Reachable(ui::Element* element) {
    const Box b = BoxOf(element);
    ui::Element* hit = context_->GetElementAtPoint({(b.left + b.right) / 2, (b.top + b.bottom) / 2});
    return Within(hit, element);
  }
  static Box BoxOf(ui::Element* element) {
    const ui::Vector2f at = element->GetAbsoluteOffset(ui::BoxArea::Border);
    const ui::Vector2f size = element->GetBox().GetSize(ui::BoxArea::Border);
    return {at.x, at.y, at.x + size.x, at.y + size.y};
  }
  ui::Element* Card() { return Id("call-live-card"); }
  ui::Element* Picture() { return Id("call-picture"); }
  /** The slot id suffix the card is in ("" nowhere). */
  std::string Holder(ui::Element* element) {
    for (ui::Element* up = element ? element->GetParentNode() : nullptr; up; up = up->GetParentNode()) {
      const std::string id = up->GetId().c_str();
      if (id.rfind("pane-call-slot-", 0) == 0) {
        return id.substr(std::string("pane-call-slot-").size());
      }
    }
    return {};
  }
  void Click(ui::Element* element, const float dx = 0.f) {
    ASSERT_NE(element, nullptr);
    const Box b = BoxOf(element);
    const int x = static_cast<int>((b.left + b.right) / 2 + dx);
    const int y = static_cast<int>((b.top + b.bottom) / 2);
    context_->ProcessMouseMove(x, y, 0);
    context_->ProcessMouseButtonDown(0, 0);
    context_->ProcessMouseButtonUp(0, 0);
    Settle();
  }
  void Escape() {
    EXPECT_TRUE(host_.HandleDismiss());
    Settle();
  }

  void MakeTranscript() {
    for (int i = 0; i < 80; ++i) {
      MessageDisplayRow row;
      row.message_id = ("m" + std::to_string(i)).c_str();
      row.row_class = "message-row-peer";
      row.content_rml = "<div class=\"bubble\"><p>a message that takes some room</p><p>second line</p></div>";
      row.display_order = i;
      chat_.messages.push_back(std::move(row));
    }
    Show("chat");
    scroller_ = std::make_unique<ChatTranscriptScroller>(
        context_,
        ChatTranscriptScroller::View{chat_.show_jump_to_latest, chat_.jump_to_latest_count, chat_.messages,
                                     chat_.has_turns},
        messaging_ready_);
    scroller_->OnShellRemounted();
    Frames(4);
  }
  void Frames(const int n) {
    for (int frame = 0; frame < n; ++frame) {
      AppRuntime::RunUITasks();
      context_->Update();
      if (scroller_) {
        scroller_->ApplyPolicy();
      }
    }
  }
  float MaxScroll() {
    ui::Element* messages = Id("chat-messages");
    return messages->GetScrollHeight() - messages->GetClientHeight();
  }

  NullRender renderer_;
  ui::Context* context_ = nullptr;
  AssetsLocator locator_;
  ShellHost host_;
  ui::ElementDocument* document_ = nullptr;
  ChatScreenState chat_;
  ChatShellState shell_;
  Clock::time_point now_{};
  std::unique_ptr<ChatTranscriptScroller> scroller_;
  bool messaging_ready_ = true;
  std::string open_thread_;
  int opens_ = 0;
  int mutes_ = 0;
  int cameras_ = 0;
  int leaves_ = 0;
  int grids_ = 0;
  int fill_toggles_ = 0;
  std::vector<bool> fill_choices_;
  std::vector<std::string> spots_;
  int accepts_ = 0;
  int declines_ = 0;
};

// --- C-1: the card ---------------------------------------------------------------------------------------------------

// In the call's own chat (a voice call): the card under the header, above the transcript; the composer stays where it is.
TEST_F(CallCardTest, InTheCallsChatTheCardSitsUnderTheHeaderAboveTheTranscript) {
  Show("chat");
  ui::Element* header = First("chat-header");
  ui::Element* wrap = First("chat-messages-wrap");
  ui::Element* composer = Id("pane-composer-chat");
  ASSERT_NE(header, nullptr);
  ASSERT_NE(wrap, nullptr);
  ASSERT_NE(composer, nullptr);
  const Box header_before = BoxOf(header);
  const Box composer_before = BoxOf(composer);
  const float wrap_top_before = BoxOf(wrap).top;

  Apply(Call());
  ASSERT_NE(Card(), nullptr);
  EXPECT_EQ(Holder(Card()), "chat");
  const Box card = BoxOf(Card());
  EXPECT_FLOAT_EQ(BoxOf(header).top, header_before.top) << "the title does not move";
  EXPECT_GE(card.top, BoxOf(header).bottom) << "under the header";
  EXPECT_FLOAT_EQ(card.H(), static_cast<float>(kCallCardHeightDp)) << "the ring card's fixed height";
  EXPECT_GE(BoxOf(wrap).top, card.bottom) << "the transcript starts under the card";
  EXPECT_GT(BoxOf(wrap).top, wrap_top_before);
  EXPECT_FLOAT_EQ(BoxOf(composer).top, composer_before.top) << "the composer stays where it was";
  EXPECT_FLOAT_EQ(BoxOf(composer).bottom, composer_before.bottom);
  EXPECT_EQ(Picture(), nullptr) << "a voice call has no picture";
  EXPECT_EQ(Id("shell-call-in-progress-mount")->GetNumChildren(), 0) << "nothing over the window";

  End();
  EXPECT_EQ(Card(), nullptr);
  EXPECT_FLOAT_EQ(BoxOf(Id("pane-call-slot-chat")).H(), 0.f) << "the call over: the slot has no height again";
  EXPECT_FLOAT_EQ(BoxOf(wrap).top, wrap_top_before);
}

// Another chat, Contacts, Settings, the AI page and an empty main pane: the same card at the top of the page.
TEST_F(CallCardTest, EveryOtherPageShowsTheSameCardAtItsTop) {
  struct Case {
    const char* what;
    std::string key;
    NavTab tab;
    const char* thread;
    const char* holder;
  };
  for (const Case& c :
       {Case{"another chat", "chat", NavTab::Sessions, "t2", "chat"},
        Case{"contact", "contact_detail", NavTab::Contacts, "", "contact_detail"},
        Case{"settings", "settings_detail", NavTab::Me, "", "settings_detail"},
        Case{"ai", "home", NavTab::Home, "", "home"}, Case{"empty", "", NavTab::Sessions, "", "empty"}}) {
    SCOPED_TRACE(c.what);
    Show(c.key, c.tab, c.thread);
    Apply(Call("t1", /*video=*/true));
    ASSERT_NE(Card(), nullptr) << "the card, also for a video call";
    EXPECT_EQ(Holder(Card()), c.holder);
    EXPECT_EQ(Picture(), nullptr) << "no picture away from the call's chat";
    EXPECT_FALSE(host_.CallPictureOnScreen()) << "so no frames are copied for it";
    EXPECT_FLOAT_EQ(BoxOf(Card()).H(), static_cast<float>(kCallCardHeightDp));
    EXPECT_NE(Id("call-live-end"), nullptr) << "End is on it";
    if (!c.key.empty() && c.key != "chat") {
      EXPECT_GE(BoxOf(Id(("pane-body-" + c.key).c_str())).top, BoxOf(Card()).bottom) << "the page is pushed down";
    }
    End();
  }
}

// The card's blank area opens the call's chat; a key does only what the key does.
TEST_F(CallCardTest, AClickOnTheCardsBlankAreaOpensTheCallsChatAndAKeyOnlyDoesItsJob) {
  Show("chat", NavTab::Sessions, "t2"); // another chat
  Apply(Call());
  ASSERT_NE(Card(), nullptr);
  Click(Id("call-live-mute"));
  EXPECT_EQ(mutes_, 1);
  EXPECT_EQ(opens_, 0) << "a key's click is not a click on the card";
  Click(First("call-card-name"));
  EXPECT_EQ(opens_, 1) << "the name, part of the blank area, opens the chat";
  Click(Id("call-live-end"));
  EXPECT_EQ(leaves_, 1);
  EXPECT_EQ(opens_, 1);
}

// The desktop has no expanded bar and no corner chip any more, whatever mode a phone layout left the call in.
TEST_F(CallCardTest, TheWideLayoutHasNoCallBarAndNoChip) {
  Show("chat");
  for (const CallChromeMode mode : {CallChromeMode::Expanded, CallChromeMode::Minimized, CallChromeMode::Immersive}) {
    CallChromeSnapshot call = Call();
    call.in_progress.mode = mode;
    Apply(call);
    EXPECT_EQ(Count("shell-layer-call-bar"), 0);
    EXPECT_EQ(Count("shell-layer-call-minimized"), 0);
    EXPECT_EQ(Count("shell-layer-call-immersive"), 0) << "the full window only on its own key";
    ASSERT_NE(Card(), nullptr);
  }
}

// Connecting, connected, on hold, reconnecting: the line says it, the avatar dims while the call waits, the card's height
// never changes.
TEST_F(CallCardTest, TheCardKeepsItsHeightAndSaysWhereTheCallIsUpTo) {
  Show("chat", NavTab::Sessions, "t2");
  struct State {
    const char* status;
    const char* note;
    bool dim;
  };
  for (const State& st :
       {State{"Finding the most secure line…", "", false}, State{"Connected · 02:14", "Connected directly", false},
        State{"Bob stepped away. Please wait.", "", true},
        State{"Reconnecting…", "Their connection may be weak.", true}}) {
    SCOPED_TRACE(st.status);
    CallChromeSnapshot call = Call();
    call.in_progress.card_status = st.status;
    call.in_progress.card_note = st.note;
    call.in_progress.card_dim = st.dim;
    Apply(call);
    ASSERT_NE(Card(), nullptr);
    EXPECT_FLOAT_EQ(BoxOf(Card()).H(), static_cast<float>(kCallCardHeightDp));
    EXPECT_EQ(Card()->IsClassSet("call-live-card--dim"), st.dim);
    ui::Element* line = First("call-card-line");
    ASSERT_NE(line, nullptr);
    EXPECT_EQ(line->GetInnerRML(), st.status);
    EXPECT_EQ(First("call-card-hint")->IsVisible(true), st.note[0] != '\0');
  }
}

// Before connect (mockup "接通中"): the taller card with our avatar and theirs and three steps, the current one marked;
// at connect it is the fixed-height card again.
CallChromeSnapshot Connecting(CallChromeSnapshot snapshot = Call()) {
  CallInProgressState& call = snapshot.in_progress;
  call.story_active = true;
  call.calling = true;
  call.subtitle = "Connecting\xE2\x80\xA6";
  call.self_avatar_letter = "Y";
  call.self_avatar_tone = 1;
  call.card_step1 = "Calling Bob\xE2\x80\xA6";
  call.card_step2 = "Bob answered";
  call.card_step3 = "Finding the most secure line\xE2\x80\xA6";
  call.card_step_current = 2;
  return snapshot;
}

TEST_F(CallCardTest, BeforeConnectTheCardIsTallerWithBothAvatarsAndThreeSteps) {
  Show("chat", NavTab::Sessions, "t2");
  Apply(Connecting());
  ASSERT_NE(Card(), nullptr);
  EXPECT_FLOAT_EQ(BoxOf(Card()).H(), static_cast<float>(kCallCardConnectingHeightDp));
  EXPECT_GT(kCallCardConnectingHeightDp, kCallCardHeightDp);
  const std::vector<ui::Element*> avatars = ShownIn(Card(), "call-live-avatar");
  ASSERT_EQ(avatars.size(), 2u) << "ours and theirs";
  EXPECT_LT(BoxOf(avatars[0]).right, BoxOf(avatars[1]).left) << "ours on the left";
  EXPECT_LT(BoxOf(avatars[0]).W(), BoxOf(avatars[1]).W()) << "theirs the bigger";
  EXPECT_NE(std::string(avatars[0]->GetInnerRML().c_str()).find("Y"), std::string::npos);
  EXPECT_NE(std::string(avatars[1]->GetInnerRML().c_str()).find("B"), std::string::npos);
  const std::vector<ui::Element*> steps = ShownIn(Card(), "call-live-step");
  ASSERT_EQ(steps.size(), 3u);
  EXPECT_TRUE(steps[0]->IsClassSet("call-live-step--done"));
  EXPECT_TRUE(steps[1]->IsClassSet("call-live-step--done"));
  EXPECT_TRUE(steps[2]->IsClassSet("call-live-step--current"));
  EXPECT_FALSE(steps[2]->IsClassSet("call-live-step--done"));
  EXPECT_NE(std::string(steps[0]->GetInnerRML().c_str()).find("Calling Bob"), std::string::npos);
  EXPECT_NE(std::string(steps[2]->GetInnerRML().c_str()).find("most secure line"), std::string::npos);
  for (size_t i = 1; i < steps.size(); ++i) {
    EXPECT_LT(BoxOf(steps[i - 1]).bottom, BoxOf(steps[i]).top + 1.f) << "one under the other";
  }
  EXPECT_LE(BoxOf(steps.back()).bottom, BoxOf(Card()).bottom) << "all three inside the card";
  ASSERT_NE(Id("call-live-end"), nullptr);
  EXPECT_TRUE(Reachable(Id("call-live-end"))) << "Cancel is on the tall card too";

  // A step moving on is a bound value: the card is not rebuilt.
  ui::Element* card = Card();
  CallChromeSnapshot next = Connecting();
  next.in_progress.card_step_current = 3;
  host_.ApplyCallChromeSnapshot(next, CallChromeUpdate::DirtyOnly);
  Settle();
  EXPECT_EQ(Card(), card);
  EXPECT_TRUE(ShownIn(Card(), "call-live-step")[2]->IsClassSet("call-live-step--done"));

  Apply(Call("t1"));
  ASSERT_NE(Card(), nullptr);
  EXPECT_FLOAT_EQ(BoxOf(Card()).H(), static_cast<float>(kCallCardHeightDp)) << "connected: the fixed height again";
  EXPECT_EQ(ShownIn(Card(), "call-live-avatar").size(), 1u);
  EXPECT_TRUE(ShownIn(Card(), "call-live-step").empty());
}

// The pair's path: as long as the phone's connecting page has between its two avatars (148dp; the phone's spark keyframes
// travel exactly this track), the pair centred as a group, and the phone's travelling spark on it, running from the caller.
constexpr float kPairGapMinDp = 140.f;

TEST_F(CallCardTest, TheConnectingCardsPairIsSpreadAndCentredWithTheTravellingSpark) {
  Show("chat", NavTab::Sessions, "t2");
  Apply(Connecting());
  ASSERT_NE(Card(), nullptr);
  EXPECT_FLOAT_EQ(BoxOf(Card()).H(), static_cast<float>(kCallCardConnectingHeightDp));
  const std::vector<ui::Element*> avatars = ShownIn(Card(), "call-live-avatar");
  ASSERT_EQ(avatars.size(), 2u);
  EXPECT_GE(BoxOf(avatars[1]).left - BoxOf(avatars[0]).right, kPairGapMinDp) << "a visibly long path between the two";
  ui::Element* wrap = First("call-live-avatar-wrap--pair");
  ASSERT_NE(wrap, nullptr);
  const float pair_mid = (BoxOf(avatars[0]).left + BoxOf(avatars[1]).right) / 2.f;
  EXPECT_NEAR(pair_mid, (BoxOf(wrap).left + BoxOf(wrap).right) / 2.f, 1.f) << "the pair centred as a group";
  EXPECT_LE(BoxOf(avatars[1]).right, BoxOf(Card()).right);

  const std::vector<ui::Element*> sparks = ShownIn(Card(), "call-live-pair-spark");
  ASSERT_EQ(sparks.size(), 1u);
  ui::Element* path = First("call-live-pair-path");
  ASSERT_NE(path, nullptr);
  EXPECT_TRUE(Within(sparks[0], path)) << "the spark travels inside the path's fixed track";
  const ui::Property* animation = sparks[0]->GetProperty("animation");
  ASSERT_NE(animation, nullptr);
  const std::string rule = animation->ToString().c_str();
  EXPECT_NE(rule.find("call-phone-spark"), std::string::npos) << "the phone's keyframes: " << rule;
  EXPECT_EQ(rule.find("call-phone-spark-in"), std::string::npos) << "we call: from us to them";
  EXPECT_NE(rule.find("infinite"), std::string::npos);

  // The track does not change size while the spark runs.
  const Box before = BoxOf(path);
  for (int i = 0; i < 6; ++i) {
    Settle();
  }
  EXPECT_FLOAT_EQ(BoxOf(path).W(), before.W());
  EXPECT_FLOAT_EQ(BoxOf(Card()).H(), static_cast<float>(kCallCardConnectingHeightDp));

  Apply(Call("t1"));
  EXPECT_EQ(Count("call-live-pair-spark"), 0) << "no spark on the connected card";
  EXPECT_EQ(Count("call-live-pair-path"), 0);
}

TEST_F(CallCardTest, WhenWeAreCalledTheSparkRunsTowardsUs) {
  Show("chat", NavTab::Sessions, "t2");
  CallChromeSnapshot incoming = Connecting();
  incoming.in_progress.story_inbound = true;
  Apply(incoming);
  const std::vector<ui::Element*> sparks = ShownIn(Card(), "call-live-pair-spark");
  ASSERT_EQ(sparks.size(), 1u);
  const ui::Property* animation = sparks[0]->GetProperty("animation");
  ASSERT_NE(animation, nullptr);
  EXPECT_NE(std::string(animation->ToString().c_str()).find("call-phone-spark-in"), std::string::npos);
}

// Below 1100dp there is no room for the long path beside the keys: the short path (the spark still travels it), the pair
// and the keys inside the card; at 1100dp and up the full phone-length path fits with the card's words still readable.
TEST_F(CallCardTest, InANarrowWindowTheShortPairAndTheKeysStayInsideTheConnectingCard) {
  context_->SetDimensions({780, 800});
  Show("chat", NavTab::Sessions, "t2");
  Apply(Connecting());
  ASSERT_NE(Card(), nullptr);
  const Box card = BoxOf(Card());
  const std::vector<ui::Element*> avatars = ShownIn(Card(), "call-live-avatar");
  ASSERT_EQ(avatars.size(), 2u);
  EXPECT_GE(BoxOf(avatars[0]).left, card.left);
  EXPECT_LE(BoxOf(avatars[1]).right, card.right);
  ASSERT_NE(Id("call-live-end"), nullptr);
  EXPECT_LE(BoxOf(Id("call-live-end")).right, card.right);
  EXPECT_EQ(ShownIn(Card(), "call-live-pair-spark").size(), 1u);
  EXPECT_NE(std::string(ShownIn(Card(), "call-live-pair-spark")[0]->GetProperty("animation")->ToString().c_str())
                .find("call-live-spark-short"),
            std::string::npos);

  context_->SetDimensions({1100, 800}); // the narrowest window with the long path
  host_.SyncLayout();
  Settle();
  const std::vector<ui::Element*> wide = ShownIn(Card(), "call-live-avatar");
  ASSERT_EQ(wide.size(), 2u);
  EXPECT_GE(BoxOf(wide[1]).left - BoxOf(wide[0]).right, kPairGapMinDp);
  EXPECT_GE(BoxOf(wide[0]).left, BoxOf(Card()).left);
  EXPECT_LE(BoxOf(wide[1]).right, BoxOf(Card()).right);
  EXPECT_GE(BoxOf(wide[1]).W(), 72.f - 0.5f) << "their avatar is not squeezed";
  EXPECT_LE(BoxOf(Id("call-live-end")).right, BoxOf(Card()).right);
  EXPECT_GE(BoxOf(Id("call-live-end")).left, BoxOf(wide[1]).right) << "the keys stay clear of the pair";
  EXPECT_GE(BoxOf(First("call-card-text")).W(), 120.f) << "the name and the steps keep room";
}

TEST_F(CallCardTest, AGroupConnectingCardShowsTheGroupsAvatarAndItsThreeSteps) {
  Show("contact_detail", NavTab::Contacts);
  CallChromeSnapshot group = Connecting(GroupCall());
  group.in_progress.calling = false;
  Apply(group);
  ASSERT_NE(Card(), nullptr);
  EXPECT_FLOAT_EQ(BoxOf(Card()).H(), static_cast<float>(kCallCardConnectingHeightDp));
  const std::vector<ui::Element*> avatars = ShownIn(Card(), "call-live-avatar");
  ASSERT_EQ(avatars.size(), 1u) << "the group's avatar alone, no pair";
  EXPECT_TRUE(avatars[0]->IsClassSet("call-live-avatar--group"));
  EXPECT_EQ(ShownIn(Card(), "call-live-step").size(), 3u);
  EXPECT_NE(Id("call-live-end")->GetParentNode()->GetInnerRML().find("Leave"), std::string::npos);
}

// The tall card shrinking at connect keeps the transcript where it was, as the card coming and going does.
TEST_F(CallCardTest, TheTranscriptKeepsItsPlaceWhenTheConnectingCardShrinks) {
  MakeTranscript();
  ui::Element* messages = Id("chat-messages");
  messages->SetScrollTop(MaxScroll());
  context_->Update();
  scroller_->OnMessagesScroll();
  Frames(2);
  Apply(Connecting());
  Frames(6);
  ASSERT_NE(Card(), nullptr);
  EXPECT_FLOAT_EQ(BoxOf(Card()).H(), static_cast<float>(kCallCardConnectingHeightDp));
  EXPECT_NEAR(Id("chat-messages")->GetScrollTop(), MaxScroll(), 1.f) << "the tall card came: still at the bottom";
  Apply(Call());
  Frames(6);
  EXPECT_NEAR(Id("chat-messages")->GetScrollTop(), MaxScroll(), 1.f) << "it shrank: still at the bottom";

  Apply(Connecting());
  Frames(6);
  Id("chat-messages")->SetScrollTop(900.f);
  context_->Update();
  scroller_->OnMessagesScroll();
  Frames(2);
  ui::ElementList rows;
  Id("chat-messages")->GetElementsByClassName(rows, "message-row");
  const float viewport_bottom = BoxOf(Id("chat-messages")).bottom;
  int watched = -1;
  for (size_t i = 0; i < rows.size(); ++i) {
    if (BoxOf(rows[i]).bottom < viewport_bottom - 200.f) {
      watched = static_cast<int>(i);
    }
  }
  ASSERT_GE(watched, 0);
  const float before = BoxOf(rows[watched]).top;
  Apply(Call());
  Frames(6);
  Id("chat-messages")->GetElementsByClassName(rows, "message-row");
  EXPECT_NEAR(BoxOf(rows[watched]).top, before, 1.f) << "it shrank: the message did not move";
}

// The red key: End once connected, Cancel while it still rings them, Leave in a group; always the right-most key.
TEST_F(CallCardTest, TheRedKeyIsTheRightMostAndSaysCancelEndOrLeave) {
  Show("contact_detail", NavTab::Contacts);
  CallChromeSnapshot calling = Call();
  calling.in_progress.calling = true;
  Apply(calling);
  ui::Element* end = Id("call-live-end");
  ASSERT_NE(end, nullptr);
  EXPECT_NE(end->GetParentNode()->GetInnerRML().find("Cancel"), std::string::npos);
  ui::ElementList keys;
  Card()->GetElementsByClassName(keys, "call-live-btn");
  ASSERT_GE(keys.size(), 3u);
  EXPECT_EQ(keys.back(), end) << "End is the last key";
  Apply(GroupCall());
  EXPECT_NE(Id("call-live-end")->GetParentNode()->GetInnerRML().find("Leave"), std::string::npos);
}

// The transcript keeps its place when the card comes and goes: at the bottom it stays at the bottom; scrolled up, a
// message in view stays where it is on the screen.
TEST_F(CallCardTest, TheTranscriptKeepsItsPlaceWhenTheCardComesAndGoes) {
  MakeTranscript();
  ui::Element* messages = Id("chat-messages");
  messages->SetScrollTop(MaxScroll());
  context_->Update();
  scroller_->OnMessagesScroll();
  Frames(2);
  Apply(Call());
  Frames(6);
  EXPECT_NEAR(Id("chat-messages")->GetScrollTop(), MaxScroll(), 1.f) << "the card came: still at the bottom";
  End();
  Frames(6);
  EXPECT_NEAR(Id("chat-messages")->GetScrollTop(), MaxScroll(), 1.f) << "the card went: still at the bottom";

  Id("chat-messages")->SetScrollTop(900.f);
  context_->Update();
  scroller_->OnMessagesScroll();
  Frames(2);
  ui::ElementList rows;
  Id("chat-messages")->GetElementsByClassName(rows, "message-row");
  const float viewport_bottom = BoxOf(Id("chat-messages")).bottom;
  int watched = -1;
  for (size_t i = 0; i < rows.size(); ++i) {
    if (BoxOf(rows[i]).bottom < viewport_bottom - 200.f) {
      watched = static_cast<int>(i); // the last row well inside the view
    }
  }
  ASSERT_GE(watched, 0);
  const float before = BoxOf(rows[watched]).top;
  Apply(Call());
  Frames(6);
  Id("chat-messages")->GetElementsByClassName(rows, "message-row");
  EXPECT_NEAR(BoxOf(rows[watched]).top, before, 1.f) << "the card came: the message did not move";
  End();
  Frames(6);
  Id("chat-messages")->GetElementsByClassName(rows, "message-row");
  EXPECT_NEAR(BoxOf(rows[watched]).top, before, 1.f) << "the card went: still where it was";
}

// A layer the person opened goes over the card (as it went over the old bar); closed, the card is there and End works.
TEST_F(CallCardTest, UnderAnOpenLayerTheCardWaitsAndAfterItClosesEndStillWorks) {
  Show("chat");
  Apply(Call());
  const int layer = host_.PushLayer({.key = "dialog", .rml_path = "views/dialog.rml"});
  Settle();
  ASSERT_NE(Card(), nullptr) << "still in its slot";
  EXPECT_EQ(Holder(Card()), "chat");
  EXPECT_EQ(ShellInterruption::Top(host_.State()), InterruptionKind::OverlayLayer) << "the layer is on top";
  host_.CloseLayer(layer);
  Settle();
  ASSERT_NE(Card(), nullptr);
  EXPECT_TRUE(Reachable(Id("call-live-end")));
  Click(Id("call-live-end"));
  EXPECT_EQ(leaves_, 1);
}

// A ring during a call: both cards in the slot, the ring's on top; a layer opening floats the ring's card, the call's
// card stays in the slot.
TEST_F(CallCardTest, ARingDuringACallPutsTheRingCardAboveTheCallCard) {
  Show("chat");
  CallChromeSnapshot both = Call();
  both.ring.active = true;
  both.ring.call_id = "r2";
  both.ring.conflict = true;
  both.ring.phone_title = "Carol";
  both.ring.accept_short = "End & accept";
  Apply(both);
  ui::Element* ring = Id("call-ring-card");
  ASSERT_NE(ring, nullptr);
  ASSERT_NE(Card(), nullptr);
  EXPECT_EQ(Holder(ring), "chat");
  EXPECT_EQ(Holder(Card()), "chat");
  EXPECT_LE(BoxOf(ring).bottom, BoxOf(Card()).top) << "the ring's card above the call's";
  (void)host_.PushLayer({.key = "dialog", .rml_path = "views/dialog.rml"});
  Settle();
  EXPECT_EQ(Holder(Id("call-ring-card")), "") << "the ring's card floats over the layer";
  EXPECT_EQ(Holder(Card()), "chat") << "the call's card stays in its slot";
}

// A ring during a call: the ring's card is the tall card, above the call's card.
TEST_F(CallCardTest, ARingDuringACallIsTheTallCardAboveTheCallCard) {
  Show("chat");
  CallChromeSnapshot both = Call();
  both.ring.active = true;
  both.ring.call_id = "r2";
  both.ring.conflict = true;
  both.ring.conflict_hint = "Accepting ends your call with Bob.";
  both.ring.phone_title = "Carol";
  both.ring.avatar_letter = "C";
  both.ring.accept_short = "End & accept";
  both.ring.step1 = "Voice call received";
  both.ring.step2 = "Verifying who is calling";
  both.ring.step3 = "Joining the encrypted network\xE2\x80\xA6";
  both.ring.step2_current = true;
  both.ring.show_steps = true;
  Apply(both);
  ui::Element* ring = Id("call-ring-card");
  ASSERT_NE(ring, nullptr);
  ASSERT_NE(Card(), nullptr);
  EXPECT_FLOAT_EQ(BoxOf(ring).H(), static_cast<float>(kCallCardConnectingHeightDp));
  EXPECT_FLOAT_EQ(BoxOf(Card()).H(), static_cast<float>(kCallCardHeightDp)) << "the call's card keeps its own";
  EXPECT_LE(BoxOf(ring).bottom, BoxOf(Card()).top);
  EXPECT_EQ(ShownIn(ring, "call-live-avatar").size(), 2u);
  EXPECT_EQ(ShownIn(ring, "call-live-step").size(), 3u);
  EXPECT_NE(std::string(ShownIn(ring, "call-card-line")[0]->GetInnerRML().c_str()).find("Accepting ends"),
            std::string::npos);
  EXPECT_LE(BoxOf(Id("call-ring-accept")).right, BoxOf(ring).right);
}

// Answering does not move what is under the card nor the pair: the ring's card is already the connecting card's size
// and shape (the pair, the path and the words in the same places), so the slot keeps its height; only at connect it shrinks.
TEST_F(CallCardTest, AnsweringKeepsTheSlotHeightAndThePairWhereItWas) {
  Show("chat", NavTab::Sessions, "t2");
  CallChromeSnapshot ring;
  ring.ring.active = true;
  ring.ring.call_id = "c1";
  ring.ring.thread_id = "t2";
  ring.ring.phone_title = "Bob";
  ring.ring.media_label = "Incoming voice call";
  ring.ring.avatar_letter = "B";
  ring.ring.avatar_tone = 3;
  ring.ring.self_avatar_letter = "Y";
  ring.ring.self_avatar_tone = 1;
  ring.ring.step1 = "Voice call received";
  ring.ring.step2 = "Verifying who is calling";
  ring.ring.step3 = "Joining the encrypted network";
  ring.ring.step2_current = true;
  ring.ring.show_steps = true;
  Apply(ring);
  ui::Element* ring_card = Id("call-ring-card");
  ASSERT_NE(ring_card, nullptr);
  ui::Element* slot = Id("pane-call-slot-chat");
  ASSERT_NE(slot, nullptr);
  const float slot_height = BoxOf(slot).H();
  const Box card = BoxOf(ring_card);
  const std::vector<ui::Element*> before = ShownIn(ring_card, "call-live-avatar");
  ASSERT_EQ(before.size(), 2u);
  const Box ours = BoxOf(before[0]);
  const Box theirs = BoxOf(before[1]);
  const Box path = BoxOf(ShownIn(ring_card, "call-live-pair-path")[0]);
  const Box name = BoxOf(ShownIn(ring_card, "call-card-name")[0]);
  const Box first_step = BoxOf(ShownIn(ring_card, "call-live-step")[0]);

  CallChromeSnapshot answered = Connecting();
  answered.in_progress.story_inbound = true;
  answered.in_progress.thread_id = "t2";
  Apply(answered);
  EXPECT_EQ(Id("call-ring-card"), nullptr);
  ASSERT_NE(Card(), nullptr);
  EXPECT_FLOAT_EQ(BoxOf(slot).H(), slot_height) << "answering does not change the slot's height";
  const Box now_card = BoxOf(Card());
  EXPECT_FLOAT_EQ(now_card.top, card.top);
  EXPECT_FLOAT_EQ(now_card.left, card.left);
  EXPECT_FLOAT_EQ(now_card.H(), card.H());
  const std::vector<ui::Element*> after = ShownIn(Card(), "call-live-avatar");
  ASSERT_EQ(after.size(), 2u);
  EXPECT_NEAR(ours.W(), BoxOf(after[0]).W(), 0.5f);
  EXPECT_NEAR(theirs.W(), BoxOf(after[1]).W(), 0.5f);
  EXPECT_NEAR(path.W(), BoxOf(ShownIn(Card(), "call-live-pair-path")[0]).W(), 0.5f);
  for (const auto& pair : {std::pair<Box, Box>{ours, BoxOf(after[0])},
                           {theirs, BoxOf(after[1])},
                           {path, BoxOf(ShownIn(Card(), "call-live-pair-path")[0])},
                           {name, BoxOf(ShownIn(Card(), "call-card-name")[0])},
                           {first_step, BoxOf(ShownIn(Card(), "call-live-step")[0])}}) {
    EXPECT_NEAR(pair.first.left, pair.second.left, 0.5f);
    EXPECT_NEAR(pair.first.top, pair.second.top, 0.5f);
    EXPECT_NEAR(pair.first.H(), pair.second.H(), 0.5f);
  }
  // The words' widths differ (the keys beside them are not the same), where they start does not.
  const std::string spark = ShownIn(Card(), "call-live-pair-spark")[0]->GetProperty("animation")->ToString().c_str();
  EXPECT_NE(spark.find("call-phone-spark-in"), std::string::npos) << "the dot keeps coming towards us";
}

// Review item 1: a double-click on Answer must not hang up the call it just answered. The connecting card takes the ring
// card's place with End where Answer was, so for kCallAnsweredEndGuard after it replaced an answered ring its End is
// dimmed and ignores presses; after that End hangs up as always. A call we started (no ring card before) has no guard.
class CallAnsweredEndGuardTest : public CallCardTest {
protected:
  /** A ring for the call "c1" in the chat t2, its own guard run out. */
  void RingAndWait() {
    Show("chat", NavTab::Sessions, "t2");
    CallChromeSnapshot ring;
    ring.ring.active = true;
    ring.ring.call_id = "c1";
    ring.ring.thread_id = "t2";
    ring.ring.phone_title = "Bob";
    ring.ring.show_steps = true;
    Apply(ring);
    now_ += std::chrono::milliseconds(700);
    ShellHostRingCardAccess::Tick(host_);
    Settle();
  }
  /** The controller answered: the connecting card for the same call. */
  void Answered() {
    CallChromeSnapshot answered = Connecting();
    answered.in_progress.story_inbound = true;
    answered.in_progress.thread_id = "t2";
    Apply(answered);
  }
  void ClickAt(const ui::Vector2i at) {
    context_->ProcessMouseMove(at.x, at.y, 0);
    context_->ProcessMouseButtonDown(0, 0);
    context_->ProcessMouseButtonUp(0, 0);
    Settle();
  }
  bool EndLocked() {
    ui::Element* end = Id("call-live-end");
    return end && end->GetParentNode()->IsClassSet("call-live-key--locked");
  }
};

TEST_F(CallAnsweredEndGuardTest, TheSecondClickOfADoubleClickOnAnswerDoesNotHangUp) {
  for (const int second_ms : {80, 250}) {
    SCOPED_TRACE(second_ms);
    RingAndWait();
    const Box accept = BoxOf(Id("call-ring-accept"));
    const ui::Vector2i at{static_cast<int>((accept.left + accept.right) / 2),
                          static_cast<int>((accept.top + accept.bottom) / 2)};
    ClickAt(at);
    ASSERT_EQ(accepts_, 1);
    accepts_ = 0;
    Answered();
    ASSERT_NE(Card(), nullptr);
    context_->ProcessMouseMove(at.x, at.y, 0);
    ASSERT_TRUE(Within(context_->GetHoverElement(), Id("call-live-end"))) << "the premise: End is where Answer was";
    EXPECT_TRUE(EndLocked()) << "dimmed while it ignores presses";
    now_ += std::chrono::milliseconds(second_ms);
    ClickAt(at);
    EXPECT_EQ(leaves_, 0) << "the second click of the double-click does not hang up";
    End();
  }
}

TEST_F(CallAnsweredEndGuardTest, AfterTheGuardEndHangsUp) {
  RingAndWait();
  Click(Id("call-ring-accept"));
  Answered();
  now_ += kCallAnsweredEndGuard;
  ShellHostRingCardAccess::Tick(host_);
  Settle();
  EXPECT_FALSE(EndLocked()) << "no longer dimmed";
  Click(Id("call-live-end"));
  EXPECT_EQ(leaves_, 1) << "a deliberate hang-up after the guard";
}

TEST_F(CallAnsweredEndGuardTest, ACallWeStartedHasNoGuard) {
  Show("chat", NavTab::Sessions, "t2");
  CallChromeSnapshot ours = Connecting();
  ours.in_progress.thread_id = "t2";
  Apply(ours);
  EXPECT_FALSE(EndLocked());
  Click(Id("call-live-end"));
  EXPECT_EQ(leaves_, 1) << "Cancel works at once";
}

// A narrow wide-layout window (just over the phone threshold): neither card runs past its edge; End and the ring's answer
// are on them.
TEST_F(CallCardTest, InANarrowWindowTheKeysStayOnBothCards) {
  context_->SetDimensions({780, 800});
  Show("chat", NavTab::Sessions, "t2");
  CallChromeSnapshot both = Call("t1", /*video=*/true);
  both.in_progress.thread_id = ""; // no chat: the extra Show video key too
  both.in_progress.show_invite = true;
  both.in_progress.show_make_group = true; // More holds this; Add people is its own key
  // No speaker key: a desktop has no earpiece to switch from, and with it all seven keys no longer fit 780dp.
  both.ring.active = true;
  both.ring.call_id = "r2";
  both.ring.video_allowed = true;
  both.ring.phone_title = "Carol with a rather long name indeed";
  Apply(both);
  ASSERT_NE(Card(), nullptr);
  ASSERT_NE(Id("call-ring-card"), nullptr);
  const Box card = BoxOf(Card());
  for (const char* id :
       {"call-live-show-video", "call-live-mute", "call-live-invite", "call-live-more", "call-live-end"}) {
    ui::Element* key = Id(id);
    ASSERT_NE(key, nullptr) << id;
    EXPECT_GE(BoxOf(key).left, card.left) << id;
    EXPECT_LE(BoxOf(key).right, card.right) << id;
  }
  const Box ring = BoxOf(Id("call-ring-card"));
  EXPECT_LE(BoxOf(Id("call-ring-accept")).right, ring.right);
  EXPECT_GE(BoxOf(Id("call-ring-decline")).left, ring.left);
  EXPECT_LE(ring.right, BoxOf(Id("pane-chat")).right) << "the ring card stays in its pane";
}

// --- C-2: the picture ------------------------------------------------------------------------------------------------

// A 1:1 video call in its chat: the picture in place of the card, their camera in it, ours in a corner, two thirds of a
// 776dp chat column.
TEST_F(CallCardTest, AOneToOneVideoCallShowsItsPictureInTwoThirdsOfTheChatColumn) {
  PaneHeight(776.f);
  Apply(Call("t1", /*video=*/true));
  ui::Element* picture = Picture();
  ASSERT_NE(picture, nullptr);
  EXPECT_EQ(Card(), nullptr) << "the picture carries the keys";
  EXPECT_EQ(Holder(picture), "chat");
  EXPECT_NE(Id("call-remote-tile"), nullptr) << "their camera";
  EXPECT_NE(Id("call-local-tile"), nullptr) << "ours";
  EXPECT_NE(Id("call-picture-end"), nullptr) << "End on its bar";
  EXPECT_TRUE(host_.CallPictureOnScreen());
  const float expected = static_cast<float>(CallPictureHeightDp(776));
  EXPECT_EQ(CallPictureHeightDp(776), 517) << "2/3 of 776";
  EXPECT_NEAR(BoxOf(picture).H(), expected, 1.f);
  EXPECT_GE(BoxOf(picture).top, BoxOf(First("chat-header")).bottom - 0.5f) << "under the title";
  EXPECT_GE(BoxOf(First("chat-messages-wrap")).H(), static_cast<float>(kCallPictureReserveDp) - 0.5f);
}

// A 600dp chat column: two thirds would leave less than the reserve, so the picture gives way.
TEST_F(CallCardTest, AShortChatColumnKeepsTheReserveUnderThePicture) {
  PaneHeight(600.f);
  Apply(Call("t1", /*video=*/true));
  ASSERT_NE(Picture(), nullptr);
  EXPECT_EQ(CallPictureHeightDp(600), 600 - kChatHeaderHeightDp - kCallPictureReserveDp);
  EXPECT_NEAR(BoxOf(Picture()).H(), static_cast<float>(CallPictureHeightDp(600)), 1.f);
  EXPECT_NEAR(BoxOf(First("chat-messages-wrap")).H(), static_cast<float>(kCallPictureReserveDp), 1.f)
      << "exactly the reserve: a single-line composer and two rows";
}

// The composer growing over several lines floats over the transcript: the picture does not move.
TEST_F(CallCardTest, AGrowingComposerDoesNotResizeThePicture) {
  PaneHeight(776.f);
  Apply(Call("t1", /*video=*/true));
  ASSERT_NE(Picture(), nullptr);
  const Box before = BoxOf(Picture());
  Id("pane-composer-chat")->SetProperty("min-height", "220dp");
  Settle();
  EXPECT_GT(BoxOf(Id("pane-composer-chat")).H(), 200.f) << "it grew";
  EXPECT_FLOAT_EQ(BoxOf(Picture()).H(), before.H());
  EXPECT_FLOAT_EQ(BoxOf(Picture()).top, before.top);
}

// Their camera off: their round avatar in the middle of the picture.
TEST_F(CallCardTest, TheirCameraOffShowsTheirAvatarInTheMiddle) {
  Show("chat");
  CallChromeSnapshot call = Call("t1", /*video=*/true);
  call.in_progress.remote_video = false;
  call.in_progress.remote_placeholder = "Camera off";
  Apply(call);
  ui::Element* away = First("call-picture-away");
  ASSERT_NE(away, nullptr);
  EXPECT_TRUE(away->IsVisible(true));
  ui::Element* avatar = First("call-live-avatar--big");
  ASSERT_NE(avatar, nullptr);
  const Box a = BoxOf(avatar);
  const Box p = BoxOf(Picture());
  EXPECT_NEAR((a.left + a.right) / 2, (p.left + p.right) / 2, 2.f) << "centred";
  EXPECT_FALSE(Id("call-remote-tile")->IsVisible(true));
}

// A group's video call shows the people's cards (the old grid, until step D) in its chat's picture; a tap spotlights.
TEST_F(CallCardTest, AGroupVideoCallShowsThePeopleInItsChatsPicture) {
  Show("chat", NavTab::Sessions, "g1");
  Apply(GroupCall());
  ASSERT_NE(Picture(), nullptr);
  EXPECT_EQ(Shown(Picture(), "shell-call-peer-card"), 3)
      << "the others, cameras in the cards (we are the corner window)";
  ui::ElementList tiles;
  Picture()->GetElementsByTagName(tiles, "call-video-tile");
  EXPECT_GE(tiles.size(), 3u);
  Apply(GroupCall("g1", "11"));
  EXPECT_EQ(Shown(Picture(), "shell-call-peer-card--spotlit"), 1);
  EXPECT_NE(Id("call-picture-grid"), nullptr) << "back to the grid";
}

// --- D: the group's tiles ----------------------------------------------------------------------------------------------

// Equal tiles in a grid chosen by the number of the OTHERS (we are the small corner window, never a tile): 2 -> 2 columns,
// 3-4 -> 2, 5-6 -> 3, 7-8 -> 4, more -> 4 with extra rows. Every tile the same size; they fill the picture's width.
TEST_F(CallCardTest, TheGroupsTilesAreEqualAndTheColumnsFollowTheNumberOfOthers) {
  PaneHeight(776.f);
  struct Case {
    int remote;
    int columns;
    int rows;
  };
  for (const Case& c : {Case{2, 2, 1}, Case{4, 2, 2}, Case{6, 3, 2}, Case{8, 4, 2}, Case{10, 4, 3}}) {
    SCOPED_TRACE(c.remote);
    Apply(GroupOf(c.remote, c.remote));
    ASSERT_NE(Picture(), nullptr);
    ui::Element* grid = Id("call-picture-grid-area");
    ASSERT_NE(grid, nullptr);
    const std::vector<ui::Element*> tiles = ShownIn(grid, "call-tile");
    ASSERT_EQ(static_cast<int>(tiles.size()), c.remote) << "one per other person, none for us";
    const Box first = BoxOf(tiles[0]);
    std::set<int> lefts;
    std::set<int> tops;
    for (ui::Element* tile : tiles) {
      const Box b = BoxOf(tile);
      EXPECT_NEAR(b.W(), first.W(), 1.f) << "equal width";
      EXPECT_NEAR(b.H(), first.H(), 1.f) << "equal height";
      lefts.insert(static_cast<int>(std::lround(b.left)));
      tops.insert(static_cast<int>(std::lround(b.top)));
    }
    EXPECT_EQ(static_cast<int>(lefts.size()), c.columns);
    EXPECT_EQ(static_cast<int>(tops.size()), c.rows);
    const Box area = BoxOf(grid);
    EXPECT_NEAR(first.W(), area.W() / static_cast<float>(c.columns) - 8.f, 1.5f) << "the columns share the width";
    const float row_share = static_cast<float>(std::max(c.rows, c.rows <= 2 ? 2 : 3));
    EXPECT_NEAR(first.H(), area.H() / row_share - 8.f, 1.5f) << "two rows' height up to two rows, else three";
    for (ui::Element* tile : tiles) {
      EXPECT_GE(BoxOf(tile).left, area.left - 0.5f);
      EXPECT_LE(BoxOf(tile).right, area.right + 0.5f);
      EXPECT_LE(BoxOf(tile).bottom, area.bottom + 0.5f) << "up to three rows fit without scrolling";
    }
  }
}

// More than twelve others: four columns, rows of the same size, and the area scrolls inside the picture.
TEST_F(CallCardTest, MoreThanTwelveOthersAddRowsAndScrollInsideThePicture) {
  PaneHeight(776.f);
  Apply(GroupOf(14, 14));
  ui::Element* grid = Id("call-picture-grid-area");
  ASSERT_NE(grid, nullptr);
  const std::vector<ui::Element*> tiles = ShownIn(grid, "call-tile");
  ASSERT_EQ(tiles.size(), 14u);
  EXPECT_EQ(Shown(grid, "call-grid-cell--c4"), 0) << "the column count is on the area, not the cells";
  const Box first = BoxOf(tiles[0]);
  for (ui::Element* tile : tiles) {
    EXPECT_NEAR(BoxOf(tile).W(), first.W(), 1.f);
    EXPECT_NEAR(BoxOf(tile).H(), first.H(), 1.f);
  }
  EXPECT_GT(grid->GetScrollHeight(), grid->GetClientHeight() + 1.f) << "four rows do not fit three";
  EXPECT_NEAR(BoxOf(tiles[0]).H(), BoxOf(grid).H() / 3.f - 8.f, 1.5f) << "three rows are seen at a time";
  const float before = BoxOf(tiles[13]).top;
  grid->SetScrollTop(grid->GetScrollHeight());
  Settle();
  EXPECT_LT(BoxOf(tiles[13]).top, before) << "scrolled";
  EXPECT_LE(BoxOf(tiles[13]).bottom, BoxOf(grid).bottom + 1.f) << "the last row is in view at the end";
}

// A person with no picture (camera off, or beyond the decoder's limit) is a tile of the same size with the round
// avatar and the name; the others show their picture.
TEST_F(CallCardTest, APersonWithNoPictureIsAnAvatarTileOfTheSameSize) {
  PaneHeight(776.f);
  Apply(GroupOf(4, 2)); // P3 and P4 have no picture
  ui::Element* grid = Id("call-picture-grid-area");
  const std::vector<ui::Element*> tiles = ShownIn(grid, "call-tile");
  ASSERT_EQ(tiles.size(), 4u);
  for (size_t i = 0; i < tiles.size(); ++i) {
    SCOPED_TRACE(i);
    EXPECT_NEAR(BoxOf(tiles[i]).W(), BoxOf(tiles[0]).W(), 1.f);
    EXPECT_NEAR(BoxOf(tiles[i]).H(), BoxOf(tiles[0]).H(), 1.f);
    const int avatars = Shown(tiles[i], "shell-call-peer-avatar");
    const int videos = static_cast<int>(ShownIn(tiles[i], "shell-call-peer-tile").size());
    EXPECT_EQ(avatars, i < 2 ? 0 : 1) << "an avatar exactly where there is no picture";
    EXPECT_EQ(videos, i < 2 ? 1 : 0);
    EXPECT_EQ(Shown(tiles[i], "shell-call-peer-name"), 1) << "everyone has a name";
  }
  const Box avatar = BoxOf(ShownIn(tiles[2], "shell-call-peer-avatar")[0]);
  const Box tile = BoxOf(tiles[2]);
  EXPECT_NEAR((avatar.left + avatar.right) / 2, (tile.left + tile.right) / 2, 2.f) << "the avatar is centred";
  EXPECT_NEAR(avatar.W(), avatar.H(), 0.5f) << "round";
}

// Our own picture is the small corner window of the picture, not a tile.
TEST_F(CallCardTest, OurOwnPictureIsTheSmallCornerWindowAndNotATile) {
  PaneHeight(776.f);
  Apply(GroupOf(4, 4));
  ui::Element* self = Id("call-local-tile");
  ASSERT_NE(self, nullptr);
  const Box s = BoxOf(self);
  const Box p = BoxOf(Picture());
  EXPECT_NEAR(s.W(), 160.f, 1.f);
  EXPECT_NEAR(s.H(), 90.f, 1.f);
  EXPECT_NEAR(s.right, p.right - 16.f, 2.f);
  EXPECT_GT(s.top, (p.top + p.bottom) / 2) << "the lower right";
  for (ui::Element* tile : ShownIn(Id("call-picture-grid-area"), "call-tile")) {
    EXPECT_FALSE(Within(self, tile));
  }
}

// Whoever speaks has the lit edge on their tile (step A's class), nobody else; the tiles keep their order.
TEST_F(CallCardTest, TheSpeakerTileIsLitAndTheTilesKeepTheirOrder) {
  PaneHeight(776.f);
  CallChromeSnapshot call = GroupOf(4, 4);
  call.in_progress.roster[2].speaking = true; // P2
  Apply(call);
  std::vector<ui::Element*> tiles = ShownIn(Id("call-picture-grid-area"), "call-tile");
  ASSERT_EQ(tiles.size(), 4u);
  for (size_t i = 0; i < tiles.size(); ++i) {
    EXPECT_EQ(tiles[i]->IsClassSet("shell-call-peer-card--speaking"), i == 1) << i;
  }
  const float top = BoxOf(tiles[0]).top;
  call.in_progress.roster[2].speaking = false;
  call.in_progress.roster[4].speaking = true; // another speaks: the lit edge moves, nothing else does
  Apply(call);
  tiles = ShownIn(Id("call-picture-grid-area"), "call-tile");
  ASSERT_EQ(tiles.size(), 4u);
  EXPECT_TRUE(tiles[3]->IsClassSet("shell-call-peer-card--speaking"));
  EXPECT_FALSE(tiles[1]->IsClassSet("shell-call-peer-card--speaking"));
  EXPECT_FLOAT_EQ(BoxOf(tiles[0]).top, top);
  ui::ElementList names;
  Id("call-picture-grid-area")->GetElementsByClassName(names, "shell-call-peer-name");
  std::vector<std::string> order;
  for (ui::Element* name : names) {
    if (name->IsVisible(true)) {
      order.push_back(name->GetInnerRML().c_str());
    }
  }
  EXPECT_EQ(order, (std::vector<std::string>{"P1", "P2", "P3", "P4"}))
      << "the roster's order, speaking changes nothing";
}

// A tile click asks for the spotlight on that person; the spotlight is one big tile with a column of the small ones (not
// us); a click on the big tile, or the Back to grid key, asks for the grid.
TEST_F(CallCardTest, ATileClickSpotlightsThemAndClickingTheBigTileGoesBack) {
  PaneHeight(776.f);
  Apply(GroupOf(4, 4));
  std::vector<ui::Element*> tiles = ShownIn(Id("call-picture-grid-area"), "call-tile");
  ASSERT_EQ(tiles.size(), 4u);
  Click(tiles[2]);
  ASSERT_EQ(spots_.size(), 1u);
  EXPECT_EQ(spots_[0], "13") << "P3";

  Apply(GroupOf(4, 4, "13")); // the controller's answer
  EXPECT_EQ(Id("call-picture-grid-area"), nullptr);
  const std::vector<ui::Element*> big = ShownIn(Picture(), "shell-call-peer-card--spotlit");
  const std::vector<ui::Element*> small = ShownIn(Picture(), "shell-call-peer-card--strip");
  ASSERT_EQ(big.size(), 1u);
  ASSERT_EQ(small.size(), 3u) << "the other three; we are the corner window";
  for (ui::Element* tile : small) {
    EXPECT_GT(BoxOf(tile).left, BoxOf(big[0]).right - 0.5f) << "in a column to the right of the big tile";
    EXPECT_NEAR(BoxOf(tile).W(), BoxOf(small[0]).W(), 1.f);
    EXPECT_LT(BoxOf(tile).W(), BoxOf(big[0]).W() / 2);
    EXPECT_NEAR(BoxOf(tile).H(), BoxOf(small[0]).H(), 1.f);
  }
  EXPECT_NEAR(BoxOf(small[0]).left, BoxOf(small[1]).left, 1.f) << "one column";
  EXPECT_GT(BoxOf(small[1]).top, BoxOf(small[0]).bottom - 0.5f);
  ASSERT_NE(First("shell-call-fit-btn"), nullptr) << "the fill / fit button is on the big tile";
  EXPECT_TRUE(Within(First("shell-call-fit-btn"), ShownIn(Picture(), "call-picture-spotlight")[0]));

  Click(big[0]);
  EXPECT_EQ(grids_, 1) << "the big tile goes back to the grid";
  Click(Id("call-picture-grid"));
  EXPECT_EQ(grids_, 2) << "so does the Back to grid key";
  Escape();
  EXPECT_EQ(grids_, 3) << "and Escape";
}

// Frames are fetched only for the tiles in view: a tile scrolled out of the area is not in the list the call asks
// for; scrolled back it is. Nothing is listed where there is no picture on screen (collapsed, another page).
TEST_F(CallCardTest, OnlyTheTilesInViewAreListedForFrames) {
  PaneHeight(776.f);
  Apply(GroupOf(14, 14));
  ASSERT_NE(Picture(), nullptr);
  std::optional<std::vector<uint32_t>> seen = host_.CallVisiblePeerStreams();
  ASSERT_TRUE(seen.has_value());
  auto has = [&seen](const uint32_t stream) { return std::count(seen->begin(), seen->end(), stream) > 0; };
  EXPECT_TRUE(has(11)) << "the first row is in view";
  EXPECT_TRUE(has(18)) << "the second row";
  EXPECT_FALSE(has(24)) << "the last row (P13, P14) is below the area";
  EXPECT_FALSE(has(23));
  EXPECT_EQ(seen->size(), 12u) << "three rows of four";

  Id("call-picture-grid-area")->SetScrollTop(Id("call-picture-grid-area")->GetScrollHeight());
  Settle();
  seen = host_.CallVisiblePeerStreams();
  ASSERT_TRUE(seen.has_value());
  EXPECT_TRUE(has(24)) << "scrolled into view: listed again";
  EXPECT_FALSE(has(11)) << "the first row is out of view now";
  EXPECT_FALSE(has(12));

  Click(Id("call-picture-hide"));
  EXPECT_FALSE(host_.CallPictureOnScreen());
  EXPECT_FALSE(host_.CallVisiblePeerStreams().has_value()) << "collapsed: no picture, no list (and the picture is off)";
  Show("settings_detail", NavTab::Me);
  EXPECT_FALSE(host_.CallVisiblePeerStreams().has_value()) << "another page";
}

// A tile partly in view counts; the spotlight's strip is a scroll area of its own.
TEST_F(CallCardTest, TheSpotlightsBigTileAndTheStripsVisibleTilesAreListed) {
  PaneHeight(776.f);
  Apply(GroupOf(10, 10, "13"));
  const std::optional<std::vector<uint32_t>> seen = host_.CallVisiblePeerStreams();
  ASSERT_TRUE(seen.has_value());
  EXPECT_TRUE(std::count(seen->begin(), seen->end(), 13u) > 0) << "the big one";
  EXPECT_TRUE(std::count(seen->begin(), seen->end(), 11u) > 0);
  EXPECT_GE(seen->size(), 3u);
  EXPECT_LT(seen->size(), 10u) << "ten small tiles do not fit the column: the ones below it are not listed";
}

// Collapsed: no picture (nothing copied for it), the card with Show video; Show video brings the two thirds back.
TEST_F(CallCardTest, HidingThePictureLeavesTheCardWithShowVideoAndCopiesNothing) {
  PaneHeight(776.f);
  Apply(Call("t1", /*video=*/true));
  Click(Id("call-picture-hide"));
  EXPECT_EQ(host_.State().call_picture, CallPicture::Collapsed);
  EXPECT_EQ(Picture(), nullptr);
  ASSERT_NE(Card(), nullptr);
  EXPECT_FLOAT_EQ(BoxOf(Card()).H(), static_cast<float>(kCallCardHeightDp)) << "only the card's row is left";
  EXPECT_FALSE(host_.CallPictureOnScreen()) << "no frames for a picture nobody sees";
  ASSERT_NE(Id("call-live-show-video"), nullptr);
  Click(Id("call-live-show-video"));
  ASSERT_NE(Picture(), nullptr);
  EXPECT_NEAR(BoxOf(Picture()).H(), static_cast<float>(CallPictureHeightDp(776)), 1.f);
  EXPECT_TRUE(host_.CallPictureOnScreen());
}

/** The src of the icon inside `key` ("" none). */
std::string IconOf(ui::Element* key) {
  if (!key) {
    return {};
  }
  ui::ElementList svgs;
  key->GetElementsByTagName(svgs, "svg");
  return svgs.empty() ? std::string{} : svgs[0]->GetAttribute<ui::String>("src", "").c_str();
}

/** The icon inside `key` is drawn in its own square box, not stretched to its content (a chevron cropped became a "Λ"). */
bool IconKeepsItsShape(ui::Element* key) {
  ui::ElementList svgs;
  key->GetElementsByTagName(svgs, "svg");
  return !svgs.empty() && !svgs[0]->HasAttribute("crop-to-content");
}

// Device screenshot 2026-12-02: "Show video" wore the camera key's glyph right next to it, the hide key drew a crude
// "Λ" and the two fill keys two identical empty squares. Show / Hide are a matching chevron pair; the two fills differ.
TEST_F(CallCardTest, ShowAndHideVideoAreAChevronPairUnlikeTheCameraAndTheTwoFillsDiffer) {
  PaneHeight(776.f);
  Apply(Call("t1", /*video=*/true));
  ui::Element* hide = Id("call-picture-hide");
  ASSERT_NE(hide, nullptr);
  EXPECT_EQ(IconOf(hide), "../icons/chevron-up.svg");
  EXPECT_TRUE(IconKeepsItsShape(hide));
  const std::string column = IconOf(Id("call-picture-column"));
  const std::string window = IconOf(Id("call-picture-window"));
  EXPECT_FALSE(column.empty());
  EXPECT_NE(column, window) << "fill the column and fill the window are told apart";
  EXPECT_TRUE(IconKeepsItsShape(Id("call-picture-column")));
  EXPECT_TRUE(IconKeepsItsShape(Id("call-picture-window")));
  Click(hide);
  ui::Element* show = Id("call-live-show-video");
  ASSERT_NE(show, nullptr);
  EXPECT_EQ(IconOf(show), "../icons/chevron-down.svg") << "the opposite of Hide video";
  EXPECT_TRUE(IconKeepsItsShape(show));
  EXPECT_NE(IconOf(show), IconOf(Id("call-live-camera"))) << "not the camera key's glyph";
  EXPECT_NE(IconOf(show), "../icons/video.svg");
  EXPECT_NE(IconOf(show), "../icons/video-off.svg");
}

// Review fix: the card's "Show video" key depends on whether the open chat is the call's, not only on card-or-picture.
// The open chat changing under a call update that is not a remount (DirtyOnly) must not leave the key of the other chat.
TEST_F(CallCardTest, TheShowVideoKeyFollowsTheOpenChatNotOnlyTheSlotsContent) {
  PaneHeight(776.f);
  Apply(Call("t1", /*video=*/true));
  Click(Id("call-picture-hide"));
  ASSERT_EQ(host_.State().call_picture, CallPicture::Collapsed);
  EXPECT_NE(Id("call-live-show-video"), nullptr) << "in the call's own chat, collapsed";

  open_thread_ = "t2"; // another chat opens, and the next call update is a plain dirty
  host_.ApplyCallChromeSnapshot(Call("t1", /*video=*/true), CallChromeUpdate::DirtyOnly);
  Settle();
  EXPECT_EQ(Id("call-live-show-video"), nullptr) << "another chat: just the card, no shortcut to the full window";
  EXPECT_NE(Card(), nullptr);

  open_thread_ = "t1";
  host_.ApplyCallChromeSnapshot(Call("t1", /*video=*/true), CallChromeUpdate::DirtyOnly);
  Settle();
  EXPECT_NE(Id("call-live-show-video"), nullptr) << "back in the call's chat: Show video is there again";
}

// The same through a real chat switch (a sync of the layout, as OnSelectThread asks for).
TEST_F(CallCardTest, ShowVideoIsRightAfterAChatToChatSwitchWithThePictureCollapsed) {
  PaneHeight(776.f);
  Apply(Call("t1", /*video=*/true));
  Click(Id("call-picture-hide"));
  ASSERT_NE(Id("call-live-show-video"), nullptr);
  Show("chat", NavTab::Sessions, "t2");
  EXPECT_EQ(Id("call-live-show-video"), nullptr);
  Show("chat", NavTab::Sessions, "t1");
  EXPECT_NE(Id("call-live-show-video"), nullptr);
}

// Review fix, the safety net: a wide layout with no call slot for the current pane still shows the card, with its
// hang-up key, floating at the window's top in the root mount.
TEST_F(CallCardTest, WithNoCallSlotTheCardFloatsAtTheWindowsTopWithItsHangUpKey) {
  Show("chat");
  host_.SetPrimaryPane("not_a_registered_pane");
  host_.SyncLayout();
  Settle();
  ASSERT_TRUE(ShellLayoutRml::CallSlotKey(host_.State()).empty()) << "the premise: no slot here";
  Apply(Call("t1", /*video=*/true));
  ASSERT_NE(Card(), nullptr) << "a call is never without its card";
  EXPECT_TRUE(Within(Card(), Id("shell-call-in-progress-mount")));
  ASSERT_NE(Id("call-live-end"), nullptr);
  EXPECT_TRUE(Reachable(Id("call-live-end")));
  Click(Id("call-live-end"));
  EXPECT_EQ(leaves_, 1);
  EXPECT_LT(BoxOf(Card()).top, 40.f) << "at the top of the window";
}

// Review F1 (red line 1): a pushed page (Blocked people, Groups, a contact) fills the window at z 30, over the main pane
// and its call slot. While it is up the card floats at the window's top in the root mount (z 45, above the page) with
// its hang-up key; popped, the card is back in the pane's slot. A video call in its own chat too: the picture under the
// page is not mounted (no frames for it), the card floats.
TEST_F(CallCardTest, APushedPageFloatsTheCardWithItsHangUpOverItAndPoppingPutsItBack) {
  for (const bool video : {false, true}) {
    for (const char* key : {"blocked_people", "group_list", "contact_detail"}) {
      SCOPED_TRACE(std::string(key) + (video ? " video" : " voice"));
      Show("chat");
      Apply(Call("t1", video));
      ASSERT_EQ(video ? Picture() != nullptr : Card() != nullptr, true) << "the premise: in the pane first";
      host_.PushTransient({.key = key, .rml_path = std::string("views/") + key + ".rml"});
      Settle();
      ASSERT_NE(Id("shell-transient-layer"), nullptr);
      ASSERT_NE(Card(), nullptr) << "a pushed page never hides the call";
      EXPECT_TRUE(Within(Card(), Id("shell-call-in-progress-mount"))) << "in the root mount";
      EXPECT_EQ(Picture(), nullptr) << "nothing left under the page";
      EXPECT_FALSE(host_.CallPictureOnScreen()) << "no frames for a picture nobody can see";
      EXPECT_EQ(Id("pane-call-live-chat")->GetNumChildren(), 0) << "the pane's slot is empty";
      const Box card = BoxOf(Card());
      EXPECT_GE(card.left, 0.f);
      EXPECT_GE(card.top, 0.f);
      EXPECT_LE(card.right, 1280.f);
      EXPECT_LE(card.bottom, 800.f);
      EXPECT_LT(card.top, 40.f) << "at the top of the window";
      EXPECT_FLOAT_EQ(card.H(), static_cast<float>(kCallCardHeightDp)) << "the same card, its own height";
      EXPECT_GT(Id("shell-call-in-progress-mount")->GetProperty<float>("z-index"),
                Id("shell-transient-layer")->GetProperty<float>("z-index"))
          << "above the page";
      ASSERT_NE(Id("call-live-end"), nullptr);
      EXPECT_TRUE(Reachable(Id("call-live-end")));
      const int leaves = leaves_;
      Click(Id("call-live-end"));
      EXPECT_EQ(leaves_, leaves + 1) << "its hang-up works";

      host_.PopTransient();
      Settle();
      EXPECT_EQ(Id("shell-transient-layer"), nullptr);
      EXPECT_EQ(Id("shell-call-in-progress-mount")->GetNumChildren(), 0) << "nothing floats any more";
      ui::Element* back = video ? Picture() : Card();
      ASSERT_NE(back, nullptr) << "back in the pane";
      EXPECT_EQ(Holder(back), "chat");
      End();
    }
  }
}

// Review F5 (red line 3): a full SyncLayout (a layer opening or closing, the side panel, a page change) rebuilds every
// pane and so the call cards in them. A press on End held across one still ends the call on release, exactly once;
// so does a press on a key of the floating card and of the picture.
TEST_F(CallCardTest, APressOnEndHeldAcrossAFullSyncLayoutStillEndsTheCallOnce) {
  struct Case {
    const char* what;
    const char* key;
    bool video;
    bool pushed_page;
  };
  for (const Case& c :
       {Case{"slot card", "call-live-end", false, false}, Case{"picture", "call-picture-end", true, false},
        Case{"floating card", "call-live-end", false, true}}) {
    SCOPED_TRACE(c.what);
    Show("chat");
    if (c.pushed_page) {
      host_.PushTransient({.key = "blocked_people", .rml_path = "views/blocked_people.rml"});
      Settle();
    }
    Apply(Call("t1", c.video));
    ui::Element* key = Id(c.key);
    ASSERT_NE(key, nullptr);
    const Box b = BoxOf(key);
    const int x = static_cast<int>((b.left + b.right) / 2);
    const int y = static_cast<int>((b.top + b.bottom) / 2);
    context_->ProcessMouseMove(x, y, 0);
    context_->ProcessMouseButtonDown(0, 0);
    host_.RequestSyncLayout(false, "test");
    Settle();
    ASSERT_NE(Id(c.key), nullptr);
    const int leaves = leaves_;
    context_->ProcessMouseButtonUp(0, 0);
    Settle();
    EXPECT_EQ(leaves_, leaves + 1) << "pressed before the rebuild, released after it: one click";
    if (c.pushed_page) {
      host_.PopTransient();
    }
    End();
  }
}

// F5: a press that started on End but is released somewhere else after the rebuild is no click (as without one); and a
// press with no rebuild clicks once, never twice.
TEST_F(CallCardTest, OnlyAReleaseOnTheSameKeyClicksAndNeverTwice) {
  Show("chat");
  Apply(Call());
  const Box end = BoxOf(Id("call-live-end"));
  const Box mute = BoxOf(Id("call-live-mute"));
  context_->ProcessMouseMove(static_cast<int>((end.left + end.right) / 2), static_cast<int>((end.top + end.bottom) / 2),
                             0);
  context_->ProcessMouseButtonDown(0, 0);
  host_.RequestSyncLayout(false, "test");
  Settle();
  context_->ProcessMouseMove(static_cast<int>((mute.left + mute.right) / 2),
                             static_cast<int>((mute.top + mute.bottom) / 2), 0);
  context_->ProcessMouseButtonUp(0, 0);
  Settle();
  EXPECT_EQ(leaves_, 0) << "released on another key";
  EXPECT_EQ(mutes_, 0) << "which was not pressed";
  Click(Id("call-live-end"));
  EXPECT_EQ(leaves_, 1) << "no rebuild: the engine's own click, once";
}

// Second review: the duplicate guard of a rebuilt press covers the engine's click of that one release only. A later
// independent click on the same key (the keyboard, a programmatic Click) is a click of its own and is not swallowed.
TEST_F(CallCardTest, ARebuiltPressClicksOnceAndALaterIndependentClickOnTheSameKeyStillFires) {
  Show("chat");
  Apply(Call());
  const Box end = BoxOf(Id("call-live-end"));
  context_->ProcessMouseMove(static_cast<int>((end.left + end.right) / 2), static_cast<int>((end.top + end.bottom) / 2),
                             0);
  context_->ProcessMouseButtonDown(0, 0);
  host_.RequestSyncLayout(false, "test");
  Settle();
  context_->ProcessMouseButtonUp(0, 0);
  Settle();
  ASSERT_EQ(leaves_, 1) << "the synthesised click, once";
  host_.Update(context_); // the next frame: that release is over
  Id("call-live-end")->Click();
  Settle();
  EXPECT_EQ(leaves_, 2) << "an independent click is not a duplicate";
}

// Second review: only a left release completes a press whose key was rebuilt; another button's release, or a second
// press, cancels it.
TEST_F(CallCardTest, OnlyALeftReleaseCompletesARebuiltPress) {
  Show("chat");
  Apply(Call());
  const Box end = BoxOf(Id("call-live-end"));
  context_->ProcessMouseMove(static_cast<int>((end.left + end.right) / 2), static_cast<int>((end.top + end.bottom) / 2),
                             0);
  for (const int other : {1, 2}) {
    SCOPED_TRACE(other);
    context_->ProcessMouseButtonDown(0, 0);
    host_.RequestSyncLayout(false, "test");
    Settle();
    context_->ProcessMouseButtonUp(other, 0);
    Settle();
    context_->ProcessMouseButtonUp(0, 0);
    Settle();
    EXPECT_EQ(leaves_, 0) << "a right / middle release is no click";
  }
  context_->ProcessMouseButtonDown(0, 0);
  host_.RequestSyncLayout(false, "test");
  Settle();
  context_->ProcessMouseButtonDown(1, 0);
  context_->ProcessMouseButtonUp(1, 0);
  context_->ProcessMouseButtonUp(0, 0);
  Settle();
  EXPECT_EQ(leaves_, 0) << "a second press cancels the pending one";
  Click(Id("call-live-end"));
  EXPECT_EQ(leaves_, 1) << "a plain click still works";
}

// F1: a ring during a call with a pushed page up: both cards float over the page (the ring's in its own mount, z 53).
TEST_F(CallCardTest, APushedPageFloatsBothTheRingCardAndTheCallCard) {
  Show("contact_detail", NavTab::Contacts);
  host_.PushTransient({.key = "blocked_people", .rml_path = "views/blocked_people.rml"});
  Settle();
  CallChromeSnapshot both = Call();
  both.ring.active = true;
  both.ring.call_id = "r2";
  both.ring.conflict = true;
  both.ring.phone_title = "Carol";
  Apply(both);
  ASSERT_NE(Id("call-ring-card"), nullptr);
  ASSERT_NE(Card(), nullptr);
  EXPECT_TRUE(Within(Id("call-ring-card"), Id("shell-call-ring-mount")));
  EXPECT_TRUE(Within(Card(), Id("shell-call-in-progress-mount")));
  now_ += std::chrono::milliseconds(700);
  ShellHostRingCardAccess::Tick(host_);
  Settle();
  EXPECT_TRUE(Reachable(Id("call-ring-accept")));
  EXPECT_TRUE(Reachable(Id("call-ring-decline")));
}

// Review item 2 (a live microphone always has a visible hang-up): a ring during a call while both cards float - a pushed
// page over the pane, or a pane with no call slot. The ring's card is on top and the call's card directly under it, both
// whole and inside the window: Mute and End are not under the ring's card and a click on them reaches the call, and the
// ring's Accept and Decline still work.
class CallCardBothFloatTest : public CallCardTest, public testing::WithParamInterface<bool> {
protected:
  static bool Intersects(const Box& a, const Box& b) {
    return a.left < b.right && b.left < a.right && a.top < b.bottom && b.top < a.bottom;
  }
};

TEST_P(CallCardBothFloatTest, TheCallCardSitsUnderTheRingCardWithMuteAndEndReachable) {
  const bool pushed_page = GetParam();
  if (pushed_page) {
    Show("contact_detail", NavTab::Contacts);
    host_.PushTransient({.key = "blocked_people", .rml_path = "views/blocked_people.rml"});
  } else {
    Show("chat");
    host_.SetPrimaryPane("not_a_registered_pane");
    host_.SyncLayout();
  }
  Settle();
  CallChromeSnapshot both = Call();
  both.ring.active = true;
  both.ring.call_id = "r2";
  both.ring.conflict = true;
  both.ring.phone_title = "Carol";
  Apply(both);
  ui::Element* ring = Id("call-ring-card");
  ASSERT_NE(ring, nullptr);
  ASSERT_NE(Card(), nullptr);
  ASSERT_TRUE(Within(ring, Id("shell-call-ring-mount"))) << "the premise: the ring's card floats";
  ASSERT_TRUE(Within(Card(), Id("shell-call-in-progress-mount"))) << "the premise: the call's card floats";
  const Box ring_box = BoxOf(ring);
  const Box card = BoxOf(Card());
  EXPECT_GE(card.top, ring_box.bottom) << "the call's card under the ring's";
  EXPECT_LT(card.top - ring_box.bottom, 24.f) << "directly under it";
  for (const char* id : {"call-live-mute", "call-live-end"}) {
    SCOPED_TRACE(id);
    ui::Element* key = Id(id);
    ASSERT_NE(key, nullptr);
    const Box b = BoxOf(key);
    EXPECT_GE(b.left, 0.f);
    EXPECT_GE(b.top, 0.f);
    EXPECT_LE(b.right, 1280.f);
    EXPECT_LE(b.bottom, 800.f);
    EXPECT_FALSE(Intersects(b, ring_box)) << "not under the ring's card";
    EXPECT_TRUE(Reachable(key));
  }
  Click(Id("call-live-mute"));
  EXPECT_EQ(mutes_, 1) << "Mute reaches the call";
  Click(Id("call-live-end"));
  EXPECT_EQ(leaves_, 1) << "End reaches CallLeave";
  now_ += std::chrono::milliseconds(700);
  ShellHostRingCardAccess::Tick(host_);
  Settle();
  EXPECT_TRUE(Reachable(Id("call-ring-accept")));
  EXPECT_TRUE(Reachable(Id("call-ring-decline")));
  Click(Id("call-ring-decline"));
  EXPECT_EQ(declines_, 1);
  // The ring gone, the call's card goes back to the window's top.
  Apply(Call());
  ASSERT_NE(Card(), nullptr);
  EXPECT_LT(BoxOf(Card()).top, 40.f);
  if (pushed_page) {
    host_.PopTransient();
    Settle();
  }
}

INSTANTIATE_TEST_SUITE_P(PushedPageOrNoSlot, CallCardBothFloatTest, testing::Bool());

// Filling the chat column: the transcript and the composer go; Restore brings them back.
TEST_F(CallCardTest, FillingTheChatColumnHidesTheTranscriptAndComposerUntilRestored) {
  PaneHeight(776.f);
  Apply(Call("t1", /*video=*/true));
  Click(Id("call-picture-column"));
  EXPECT_EQ(host_.State().call_picture, CallPicture::FillColumn);
  ASSERT_NE(Picture(), nullptr);
  EXPECT_FALSE(First("chat-messages-wrap")->IsVisible(true));
  EXPECT_FALSE(Id("pane-composer-chat")->IsVisible(true));
  EXPECT_NEAR(BoxOf(Picture()).bottom, BoxOf(Id("pane-chat")).bottom, 1.f) << "down to the column's bottom";
  Click(Id("call-picture-column"));
  EXPECT_EQ(host_.State().call_picture, CallPicture::TwoThirds);
  EXPECT_TRUE(First("chat-messages-wrap")->IsVisible(true));
  EXPECT_TRUE(Id("pane-composer-chat")->IsVisible(true));
}

// Filling the window: the full-window layer with its own keys (End among them); Restore and Escape leave it.
TEST_F(CallCardTest, FillingTheWindowIsTheFullWindowLayerWithItsOwnKeys) {
  Show("chat");
  Apply(Call("t1", /*video=*/true));
  Click(Id("call-picture-window"));
  EXPECT_EQ(host_.State().call_picture, CallPicture::FillWindow);
  ui::Element* window = Id("call-window-picture");
  ASSERT_NE(window, nullptr);
  const Box w = BoxOf(window);
  EXPECT_NEAR(w.left, 0.f, 1.f);
  EXPECT_NEAR(w.top, 0.f, 1.f);
  EXPECT_NEAR(w.W(), 1280.f - kCallChatStripWidthDp, 1.f) << "over the rail and the list; the call's chat beside it";
  EXPECT_TRUE(Reachable(Id("call-window-end")));
  EXPECT_TRUE(host_.CallPictureOnScreen());
  EXPECT_EQ(Picture(), nullptr) << "one picture";
  EXPECT_EQ(Card(), nullptr) << "and no card in the chat strip (CallChatStripTest)";
  Click(Id("call-window-restore"));
  EXPECT_EQ(Id("call-window-picture"), nullptr);
  ASSERT_NE(Picture(), nullptr);
  Click(Id("call-picture-window"));
  ASSERT_NE(Id("call-window-picture"), nullptr);
  Escape();
  EXPECT_EQ(Id("call-window-picture"), nullptr) << "Escape leaves the full window";
  EXPECT_EQ(host_.State().call_picture, CallPicture::TwoThirds);
}

// Escape, one thing at a time: a group spotlight in the full window goes back to the grid first, then the window goes.
TEST_F(CallCardTest, EscapeLeavesTheSpotlightBeforeTheFullWindow) {
  Show("chat", NavTab::Sessions, "g1");
  Apply(GroupCall("g1", "11"));
  host_.SetCallPicture(CallPicture::FillWindow);
  Settle();
  ASSERT_NE(Id("call-window-picture"), nullptr);
  Escape();
  EXPECT_EQ(grids_, 1) << "first: back to the grid";
  EXPECT_EQ(host_.State().call_picture, CallPicture::FillWindow) << "and nothing else";
  Apply(GroupCall("g1", "")); // the controller's answer: the grid
  Escape();
  EXPECT_EQ(grids_, 1);
  EXPECT_EQ(host_.State().call_picture, CallPicture::TwoThirds) << "second: out of the full window";
  EXPECT_FALSE(host_.HandleDismiss()) << "third: nothing of the call's left to undo";
}

// A layer open over the chat column filled by the picture: Escape closes the layer first, then the column goes back.
TEST_F(CallCardTest, EscapeClosesAnOpenLayerBeforeTheFilledColumn) {
  Show("chat");
  Apply(Call("t1", /*video=*/true));
  host_.SetCallPicture(CallPicture::FillColumn);
  Settle();
  (void)host_.PushLayer({.key = "dialog", .rml_path = "views/dialog.rml"});
  Settle();
  Escape();
  EXPECT_TRUE(host_.State().overlay_stack.empty()) << "first the layer";
  EXPECT_EQ(host_.State().call_picture, CallPicture::FillColumn);
  Escape();
  EXPECT_EQ(host_.State().call_picture, CallPicture::TwoThirds);
}

// A video call this device has no chat for (a guest in a group): Show video on the card goes straight to the full window.
TEST_F(CallCardTest, AVideoCallWithNoChatOffersShowVideoStraightToTheFullWindow) {
  Show("chat", NavTab::Sessions, "t2");
  Apply(Call("", /*video=*/true));
  ASSERT_NE(Card(), nullptr);
  ASSERT_NE(Id("call-live-show-video"), nullptr);
  Click(Id("call-live-show-video"));
  EXPECT_EQ(host_.State().call_picture, CallPicture::FillWindow);
  ASSERT_NE(Id("call-window-picture"), nullptr);
  EXPECT_NE(Id("call-window-remote"), nullptr);
  // A voice call with no chat has nothing to show (the key is there for a camera coming on, hidden: review F4).
  Apply(Call("", /*video=*/false, "c2"));
  EXPECT_TRUE(Id("call-live-show-video") == nullptr || !Id("call-live-show-video")->IsVisible(true));
}

// Review F4: whether the call has video is bound, not written into the card's markup. A guest in a group (no chat here,
// so the card is never the picture and the slot's content never changes): someone's camera coming on shows Show video
// and the status line's camera icon with no other event and no remount; going off hides them again.
TEST_F(CallCardTest, AGuestsCardOffersShowVideoAsSoonAsACameraComesOnAndNotAfterItGoesOff) {
  Show("contact_detail", NavTab::Contacts);
  CallChromeSnapshot call = Call("", /*video=*/false);
  call.in_progress.show_roster = true;
  call.in_progress.phone_title = "Hikers";
  for (int i = 0; i < 3; ++i) {
    CallRosterParticipantState row;
    row.name = i == 0 ? "You" : ("P" + std::to_string(i)).c_str();
    row.stream_id = std::to_string(10 + i).c_str();
    row.is_local = i == 0;
    call.in_progress.roster.push_back(row);
  }
  call.in_progress.participant_count = 3;
  Apply(call);
  ASSERT_NE(Card(), nullptr);
  ui::Element* card = Card();
  const auto shown = [this](const char* id_or_class) {
    if (ui::Element* by_id = Id(id_or_class)) {
      return by_id->IsVisible(true);
    }
    return !ShownIn(Card(), id_or_class).empty();
  };
  EXPECT_FALSE(shown("call-live-show-video")) << "no camera on: nothing to show";
  EXPECT_FALSE(shown("call-live-status-video"));

  CallChromeSnapshot on = call;
  on.in_progress.roster[1].video_enabled = true;
  on.in_progress.roster[1].has_remote_video = true;
  host_.ApplyCallChromeSnapshot(on, CallChromeUpdate::DirtyOnly); // what a roster change is classified as
  Settle();
  EXPECT_EQ(Card(), card) << "no remount";
  EXPECT_TRUE(shown("call-live-show-video")) << "a camera came on: Show video, at once";
  EXPECT_TRUE(shown("call-live-status-video")) << "and the status line's camera icon";
  Click(Id("call-live-show-video"));
  EXPECT_EQ(host_.State().call_picture, CallPicture::FillWindow) << "to the full window (no chat here)";
  host_.SetCallPicture(CallPicture::TwoThirds);
  Settle();

  host_.ApplyCallChromeSnapshot(call, CallChromeUpdate::DirtyOnly);
  Settle();
  ASSERT_NE(Card(), nullptr);
  EXPECT_FALSE(shown("call-live-show-video")) << "the camera went off: gone again";
  EXPECT_FALSE(shown("call-live-status-video"));
}

// The picture's size is the call's: the next call starts at two thirds again.
TEST_F(CallCardTest, EachNewCallStartsAtTwoThirds) {
  Show("chat");
  Apply(Call("t1", true, "c1"));
  host_.SetCallPicture(CallPicture::Collapsed);
  Settle();
  Apply(Call("t1", true, "c1"));
  EXPECT_EQ(host_.State().call_picture, CallPicture::Collapsed) << "the same call keeps it";
  Apply(Call("t1", true, "c2"));
  EXPECT_EQ(host_.State().call_picture, CallPicture::TwoThirds);
  ASSERT_NE(Picture(), nullptr);
}

// A ring while the picture fills the window floats over it, and its keys take the click.
TEST_F(CallCardTest, ARingDuringTheFullWindowFloatsOverIt) {
  Show("chat");
  Apply(Call("t1", true));
  host_.SetCallPicture(CallPicture::FillWindow);
  Settle();
  CallChromeSnapshot ring = Call("t1", true);
  ring.ring.active = true;
  ring.ring.call_id = "r2";
  ring.ring.conflict = true;
  Apply(ring);
  ASSERT_NE(Id("call-ring-card"), nullptr);
  EXPECT_EQ(Holder(Id("call-ring-card")), "") << "floating, not in the slot under the layer";
  now_ += std::chrono::milliseconds(700);
  ShellHostRingCardAccess::Tick(host_);
  Settle();
  EXPECT_TRUE(Reachable(Id("call-ring-accept")));
}

// The phone layout's call page and chip are not touched by any of this.
TEST_F(CallCardTest, OnThePhoneLayoutThereIsNoCardAndNoPicture) {
  host_.State().layout_mode = LayoutMode::Compact;
  ShellLayout::SyncLayoutModeString(host_.State());
  host_.SelectNavTab(NavTab::Home);
  host_.SyncLayout();
  Settle();
  Apply(Call("t1", true));
  EXPECT_EQ(Card(), nullptr);
  EXPECT_EQ(Picture(), nullptr);
  EXPECT_NE(Id("call-phone-page"), nullptr);
  EXPECT_TRUE(host_.CallPictureOnScreen()) << "the phone page always draws its tiles";
}

// Step E (DEV/PLAN-desktop-call-ui.md): what the call marks outside the cards: the Chats list's rows (a callback the
// app binds to ChatController), the Chats icon's green dot, the status bar's one sentence.
CallChromeSnapshot RingFor(const char* thread, const bool video = false) {
  CallChromeSnapshot snapshot;
  CallRingState& ring = snapshot.ring;
  ring.active = true;
  ring.call_id = "r1";
  ring.thread_id = thread;
  ring.phone_title = "Li Xiaoming";
  ring.video_allowed = video;
  return snapshot;
}

TEST_F(CallCardTest, TheChatsListIsToldWhenTheRingOrTheCallOrItsClockChangesAndOnlyThen) {
  int told = 0;
  host_.SetOnCallRowsChanged([&told]() { ++told; });
  Show("chat");
  told = 0; // the first look at the layout is not a change of the call
  Apply(RingFor("t2"));
  EXPECT_EQ(told, 1) << "a ring for a chat";
  Apply(RingFor("t2"));
  EXPECT_EQ(told, 1) << "the same ring again: nothing to redo";
  CallChromeSnapshot levels = RingFor("t2");
  levels.ring.pulse = true;
  host_.ApplyCallChromeSnapshot(levels, CallChromeUpdate::DirtyOnly);
  EXPECT_EQ(told, 1) << "the animation and the meters leave the rows alone";
  Apply(RingFor("t2", /*video=*/true));
  EXPECT_EQ(told, 2) << "the ring turning video rewrites its words";
  End();
  EXPECT_EQ(told, 3) << "the ring is gone";
  Apply(Call("t1"));
  EXPECT_EQ(told, 4);
  CallChromeSnapshot tick = Call("t1");
  tick.in_progress.elapsed = "02:15";
  int clock = 0;
  host_.SetOnCallClockChanged([&clock]() { ++clock; });
  host_.ApplyCallChromeSnapshot(tick, CallChromeUpdate::PartsOnly);
  EXPECT_EQ(told, 4) << "the clock does not walk the rows (review F6(e))";
  EXPECT_EQ(clock, 1) << "it rewrites the call row's one text";
  CallChromeSnapshot meter = tick;
  meter.in_progress.mic_level = 3;
  host_.ApplyCallChromeSnapshot(meter, CallChromeUpdate::LevelsOnly);
  EXPECT_EQ(told, 4) << "a level meter does not touch the list";
  EXPECT_EQ(clock, 1);
  End();
  EXPECT_EQ(told, 5);
  host_.SetOnCallRowsChanged({});
  host_.SetOnCallClockChanged({});
}

// Review F6(e): the phone's Chats list has no call marks: its call's clock ticking walks no row and tells no one.
TEST_F(CallCardTest, OnThePhoneTheCallsClockTellsTheChatsListNothing) {
  host_.State().layout_mode = LayoutMode::Compact;
  ShellLayout::SyncLayoutModeString(host_.State());
  host_.SelectNavTab(NavTab::Home);
  host_.SyncLayout();
  Settle();
  int told = 0;
  int clock = 0;
  host_.SetOnCallRowsChanged([&told]() { ++told; });
  host_.SetOnCallClockChanged([&clock]() { ++clock; });
  Apply(Call("t1"));
  const int after_start = told;
  for (int second = 15; second < 25; ++second) {
    CallChromeSnapshot tick = Call("t1");
    tick.in_progress.elapsed = ("02:" + std::to_string(second)).c_str();
    host_.ApplyCallChromeSnapshot(tick, CallChromeUpdate::PartsOnly);
  }
  EXPECT_EQ(told, after_start) << "no walk of the rows for the clock";
  EXPECT_EQ(clock, 0);
  host_.SetOnCallRowsChanged({});
  host_.SetOnCallClockChanged({});
}

// Review F6(b): the open chat changing with nothing else (a chat opened straight through the messaging layer, as an AI
// tool or a restore does) moves the call's picture at the next frame, not at the next call update.
TEST_F(CallCardTest, TheOpenChatChangingAloneMovesThePictureAtTheNextFrame) {
  PaneHeight(776.f);
  Apply(Call("t1", /*video=*/true));
  ASSERT_NE(Picture(), nullptr);
  open_thread_ = "t2";
  host_.NotifyFrameEnd(context_);
  Settle();
  EXPECT_EQ(Picture(), nullptr) << "not left in another chat's slot";
  EXPECT_NE(Card(), nullptr);
  open_thread_ = "t1";
  host_.NotifyFrameEnd(context_);
  Settle();
  EXPECT_NE(Picture(), nullptr) << "back in the call's chat: the picture, at once";
}

TEST_F(CallCardTest, TheChatsListIsToldWhenTheLayoutCrossesBetweenPhoneAndDesktop) {
  int told = 0;
  host_.SetOnCallRowsChanged([&told]() { ++told; });
  Show("chat");
  Apply(Call("t1"));
  const int before = told;
  host_.State().layout_mode = LayoutMode::Compact;
  ShellLayout::SyncLayoutModeString(host_.State());
  host_.RefreshCallIndicators();
  EXPECT_EQ(told, before + 1) << "narrowed to the phone: the marks go";
  host_.RefreshCallIndicators();
  EXPECT_EQ(told, before + 1);
  host_.SetOnCallRowsChanged({});
}

TEST_F(CallCardTest, TheChatsIconWearsAGreenDotWhileARingOrACallIsUpAndAnotherTabShows) {
  EXPECT_FALSE(host_.State().nav_badges.sessions_call);
  Show("contact_detail", NavTab::Contacts);
  Apply(RingFor("t1"));
  EXPECT_TRUE(host_.State().nav_badges.sessions_call) << "ringing, on Contacts";
  EXPECT_EQ(Count("shell-nav-call-dot"), 1);
  Show("chat", NavTab::Sessions);
  EXPECT_FALSE(host_.State().nav_badges.sessions_call) << "on the Chats tab itself the dot is not needed";
  Show("settings_detail", NavTab::Me);
  EXPECT_TRUE(host_.State().nav_badges.sessions_call);
  Show("home", NavTab::Home);
  EXPECT_TRUE(host_.State().nav_badges.sessions_call) << "any other tab";
  End();
  EXPECT_FALSE(host_.State().nav_badges.sessions_call) << "the ring is over";
  Apply(Call("t1"));
  EXPECT_TRUE(host_.State().nav_badges.sessions_call) << "in a call, on the AI tab";
  Show("chat", NavTab::Sessions);
  EXPECT_FALSE(host_.State().nav_badges.sessions_call);
  Show("settings_detail", NavTab::Me);
  EXPECT_TRUE(host_.State().nav_badges.sessions_call);
  End();
  EXPECT_FALSE(host_.State().nav_badges.sessions_call);
}

TEST_F(CallCardTest, TheDotSitsOnTheChatsIconAndTheUnreadCountsAreStillSetByTheAggregator) {
  Show("contact_detail", NavTab::Contacts);
  host_.State().nav_badges.sessions_unread = 3;
  Apply(RingFor("t1"));
  NavBadgeState badges; // what BadgeAggregator::Refresh sends: it knows nothing of calls
  badges.sessions_unread = 5;
  badges.sessions_unread_display = "5";
  const ShellNavigationPorts navigation = MakeShellNavigationPorts(host_);
  navigation.set_nav_badges(badges);
  EXPECT_EQ(host_.State().nav_badges.sessions_unread, 5);
  EXPECT_TRUE(host_.State().nav_badges.sessions_call) << "the aggregator's copy does not clear the call dot";
  ui::Element* dot = First("shell-nav-call-dot");
  ASSERT_NE(dot, nullptr);
  ui::Element* wrap = dot->GetParentNode();
  ASSERT_NE(wrap, nullptr);
  EXPECT_TRUE(wrap->IsClassSet("shell-nav-tab-icon-wrap"));
  EXPECT_GT(BoxOf(dot).W(), 0.f);
  EXPECT_LE(BoxOf(dot).W(), 14.f);
  End();
}

TEST_F(CallCardTest, ThePhoneHasNoCallDot) {
  host_.State().layout_mode = LayoutMode::Compact;
  ShellLayout::SyncLayoutModeString(host_.State());
  host_.SelectNavTab(NavTab::Home);
  host_.SyncLayout();
  Settle();
  Apply(RingFor("t1"));
  EXPECT_FALSE(host_.State().nav_badges.sessions_call);
  End();
}

// The owner, 2026-12-02: the card already says what the call is doing; the status bar keeps the network status and
// nothing about a call goes into it or pushes it aside.
TEST_F(CallCardTest, TheStatusBarIsTheSameDuringARingAndACall) {
  host_.State().statusbar_visible = true;
  host_.State().statusbar_label = "Offline";
  DataModelHost::Instance().Dirty("window", "statusbar_visible");
  DataModelHost::Instance().Dirty("window", "statusbar_label");
  host_.SyncLayout();
  Settle();
  ui::Element* bar = Id("shell-statusbar");
  ASSERT_NE(bar, nullptr);
  ui::Element* label = First("shell-statusbar-label");
  ASSERT_NE(label, nullptr);
  const std::string before = bar->GetInnerRML().c_str();
  const Box label_before = BoxOf(label);
  EXPECT_EQ(Count("shell-statusbar-call"), 0) << "no call sentence in the status bar's markup";
  for (const CallChromeSnapshot& snapshot :
       {RingFor("t1"), RingFor("t1", /*video=*/true), Call("t1"), Call("t1", true)}) {
    Apply(snapshot);
    EXPECT_EQ(std::string(bar->GetInnerRML().c_str()), before);
    EXPECT_EQ(BoxOf(label).left, label_before.left);
    EXPECT_EQ(BoxOf(label).W(), label_before.W());
  }
  End();
  EXPECT_EQ(std::string(bar->GetInnerRML().c_str()), before);
}

// --- The picture's keys fade when the pointer is still (owner 2026-12-02; mockup: "半透明按键条几秒不动会淡出") ---------

/** The picture on screen: the one in the chat, or the full-window one. */
ui::Element* PictureOnScreen(ui::ElementDocument* doc) {
  ui::Element* window = doc->GetElementById("call-window-picture");
  return window ? window : doc->GetElementById("call-picture");
}

class CallPictureKeysTest : public CallCardTest {
protected:
  /** The pointer over the middle of the picture's top half (not a key, not a toggle). */
  void PointAtPicture(const int dx = 0) {
    const Box b = BoxOf(PictureOnScreen(document_));
    context_->ProcessMouseMove(static_cast<int>((b.left + b.right) / 2) + dx, static_cast<int>(b.top + b.H() / 3), 0);
    Settle();
  }
  void Wait(const std::chrono::milliseconds ms) {
    now_ += ms;
    ShellHostRingCardAccess::TickKeys(host_);
    Settle();
  }
  bool Idle() { return PictureOnScreen(document_)->IsClassSet("call-picture--idle"); }
};

TEST_F(CallPictureKeysTest, TheKeysFadeAfterTheDelayWithThePointerStillAndAMoveBringsThemBack) {
  Show("chat");
  Apply(Call("t1", true));
  for (const CallPicture picture : {CallPicture::TwoThirds, CallPicture::FillColumn, CallPicture::FillWindow}) {
    SCOPED_TRACE(static_cast<int>(picture));
    host_.SetCallPicture(picture);
    Settle();
    ui::Element* shown = PictureOnScreen(document_);
    ASSERT_NE(shown, nullptr);
    PointAtPicture();
    EXPECT_FALSE(Idle());
    Wait(kCallPictureKeysIdle - std::chrono::milliseconds(100));
    EXPECT_FALSE(Idle()) << "not yet";
    Wait(std::chrono::milliseconds(200));
    EXPECT_TRUE(Idle()) << "a few seconds still: the keys and the toggles fade";
    EXPECT_EQ(PictureOnScreen(document_), shown) << "fading is a class, not a remount";
    PointAtPicture(6);
    EXPECT_FALSE(Idle()) << "a move brings them back";
    EXPECT_EQ(PictureOnScreen(document_), shown);
  }
}

TEST_F(CallPictureKeysTest, TheyDoNotFadeWhileThePointerIsOverAKey) {
  Show("chat");
  Apply(Call("t1", true));
  ui::Element* mute = Id("call-picture-mute");
  ASSERT_NE(mute, nullptr);
  const Box b = BoxOf(mute);
  context_->ProcessMouseMove(static_cast<int>((b.left + b.right) / 2), static_cast<int>((b.top + b.bottom) / 2), 0);
  Settle();
  Wait(kCallPictureKeysIdle * 4);
  EXPECT_FALSE(Idle());
  ui::Element* toggle = Id("call-picture-window");
  const Box t = BoxOf(toggle);
  context_->ProcessMouseMove(static_cast<int>((t.left + t.right) / 2), static_cast<int>((t.top + t.bottom) / 2), 0);
  Settle();
  Wait(kCallPictureKeysIdle * 4);
  EXPECT_FALSE(Idle()) << "nor over a toggle";
}

TEST_F(CallPictureKeysTest, AClickOnAFadedKeyOnlyBringsTheKeysBack) {
  Show("chat");
  Apply(Call("t1", true));
  PointAtPicture();
  Wait(kCallPictureKeysIdle * 2);
  ASSERT_TRUE(Idle());
  // A tap (a touch screen: the move and the press come together) on where the hidden mute key is.
  Click(Id("call-picture-mute"));
  EXPECT_EQ(mutes_, 0) << "the faded key did not act";
  EXPECT_FALSE(Idle()) << "the keys are back";
  Wait(kCallPictureKeysWakeGuard + std::chrono::milliseconds(50));
  Click(Id("call-picture-mute"));
  EXPECT_EQ(mutes_, 1) << "shown, the key works";
}

// Review F3: a remount that leaves the picture in place (the same markup) must not leave its faded class behind while
// the keys' state says they show: the class and the state are one. After it the keys show; a move keeps them shown;
// faded again, a first click only brings them back.
TEST_F(CallPictureKeysTest, ARemountWithTheSameMarkupLeavesNoInvisibleKeyThatActs) {
  Show("chat");
  Apply(Call("t1", true));
  PointAtPicture();
  Wait(kCallPictureKeysIdle * 2);
  ASSERT_TRUE(Idle());
  ui::Element* picture = PictureOnScreen(document_);
  Apply(Call("t1", true)); // a remount; the picture's markup is the same, so it stays
  ASSERT_EQ(PictureOnScreen(document_), picture) << "the premise: the picture was left in place";
  EXPECT_EQ(Idle(), ShellHostRingCardAccess::KeysIdle(host_)) << "what shows is what the state says";
  EXPECT_FALSE(Idle()) << "a remount shows the keys";
  PointAtPicture(6);
  EXPECT_FALSE(Idle()) << "and a move keeps them shown";
  Wait(kCallPictureKeysIdle * 2);
  ASSERT_TRUE(Idle());
  Click(Id("call-picture-mute"));
  EXPECT_EQ(mutes_, 0) << "faded: the first click only brings them back";
  EXPECT_FALSE(Idle());
}

// The red line: the hang-up key is never faded and a press on it always hangs up.
TEST_F(CallPictureKeysTest, HangUpStaysAndWorksWhileTheOtherKeysAreFaded) {
  Show("chat");
  Apply(Call("t1", true));
  host_.SetCallPicture(CallPicture::FillWindow);
  Settle();
  PointAtPicture();
  Wait(kCallPictureKeysIdle * 2);
  ASSERT_TRUE(Idle());
  ui::Element* end = Id("call-window-end");
  ASSERT_NE(end, nullptr);
  EXPECT_TRUE(Reachable(end));
  Click(end);
  EXPECT_EQ(leaves_, 1) << "not swallowed";
}

TEST_F(CallPictureKeysTest, AnyKeyPressBringsThemBack) {
  Show("chat");
  Apply(Call("t1", true));
  PointAtPicture();
  Wait(kCallPictureKeysIdle * 2);
  ASSERT_TRUE(Idle());
  context_->ProcessKeyDown(ui::Input::KI_A, 0);
  context_->ProcessKeyUp(ui::Input::KI_A, 0);
  Settle();
  EXPECT_FALSE(Idle());
}

TEST_F(CallPictureKeysTest, WhatNeedsAttentionKeepsThemShown) {
  Show("chat");
  struct Case {
    const char* what;
    std::function<void(CallChromeSnapshot&)> set;
  };
  const std::vector<Case> cases = {
      {"our video paused", [](CallChromeSnapshot& s) { s.in_progress.video_paused = true; }},
      {"reconnecting",
       [](CallChromeSnapshot& s) {
         s.in_progress.reconnect_text = "Reconnecting\xE2\x80\xA6";
         s.in_progress.card_dim = true;
       }},
      {"a hint to act on", [](CallChromeSnapshot& s) { s.in_progress.status_hint = "They can't hear you"; }},
      {"a ring",
       [](CallChromeSnapshot& s) {
         s.ring.active = true;
         s.ring.call_id = "r9";
         s.ring.thread_id = "t9";
         s.ring.phone_title = "Li Xiaoming";
       }},
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(c.what);
    Apply(Call("t1", true));
    PointAtPicture();
    Wait(kCallPictureKeysIdle * 2);
    ASSERT_TRUE(Idle());
    CallChromeSnapshot attention = Call("t1", true);
    c.set(attention);
    Apply(attention);
    EXPECT_FALSE(Idle()) << "it comes up: the keys come back";
    Wait(kCallPictureKeysIdle * 3);
    EXPECT_FALSE(Idle()) << "and stay while it lasts";
    End();
  }
}

// --- Fill window keeps the call's own chat as a narrow strip on the right (mockup "铺满窗口") -------------------------

class CallChatStripTest : public CallCardTest {
protected:
  void FillWindow(const char* thread = "t1") {
    Show("chat", NavTab::Sessions, thread);
    Apply(Call(thread, true));
    host_.SetCallPicture(CallPicture::FillWindow);
    Settle();
  }
  ui::Element* Layer() { return Id("shell-call-chrome-root"); }
  bool StripShown() {
    ui::Element* pane = Id("pane-chat");
    return pane && pane->IsVisible(true) && std::fabs(BoxOf(pane).W() - kCallChatStripWidthDp) < 1.f;
  }
};

TEST_F(CallChatStripTest, FillingTheWindowLeavesTheCallsChatAsANarrowStripOnTheRight) {
  FillWindow();
  ui::Element* layer = Layer();
  ASSERT_NE(layer, nullptr);
  ui::Element* pane = Id("pane-chat");
  ASSERT_NE(pane, nullptr);
  const float window_w = static_cast<float>(context_->GetDimensions().x);
  EXPECT_TRUE(StripShown());
  EXPECT_NEAR(BoxOf(pane).right, window_w, 1.f) << "on the right edge";
  EXPECT_NEAR(BoxOf(layer).left, 0.f, 1.f);
  EXPECT_NEAR(BoxOf(layer).right, BoxOf(pane).left, 1.f) << "the picture takes the rest";
  EXPECT_FALSE(Id("shell-nav-rail-mount")->IsVisible(true)) << "no icon rail";
  ui::Element* list = Id("shell-nav-content-mount");
  EXPECT_TRUE(!list || !list->IsVisible(true)) << "no chat list: only this call's chat";
  EXPECT_EQ(Card(), nullptr) << "no card in the strip: the picture is the call";
  EXPECT_NE(ShellInterruption::Top(host_.State()), InterruptionKind::LiveSessionOn) << "the strip's chat is usable";
  EXPECT_TRUE(Reachable(Id("call-window-end"))) << "the hang-up key is on screen";
  ui::Element* toggle = Id("call-window-strip");
  ASSERT_NE(toggle, nullptr);
  EXPECT_NE(std::string(toggle->GetInnerRML().c_str()).find("Hide chat"), std::string::npos);
}

TEST_F(CallChatStripTest, HideChatGivesThePictureTheWholeWindowAndShowChatBringsTheStripBack) {
  FillWindow();
  Click(Id("call-window-strip"));
  EXPECT_FALSE(StripShown());
  const float window_w = static_cast<float>(context_->GetDimensions().x);
  EXPECT_NEAR(BoxOf(Layer()).W(), window_w, 1.f);
  EXPECT_EQ(ShellInterruption::Top(host_.State()), InterruptionKind::LiveSessionOn) << "the picture covers it all";
  EXPECT_TRUE(Reachable(Id("call-window-end")));
  ASSERT_NE(Id("call-window-strip"), nullptr);
  EXPECT_NE(std::string(Id("call-window-strip")->GetInnerRML().c_str()).find("Show chat"), std::string::npos);
  host_.SetCallPicture(CallPicture::TwoThirds);
  Settle();
  host_.SetCallPicture(CallPicture::FillWindow);
  Settle();
  EXPECT_FALSE(StripShown()) << "hidden stays hidden for this call";
  Click(Id("call-window-strip"));
  EXPECT_TRUE(StripShown());
  EXPECT_NEAR(BoxOf(Layer()).right, BoxOf(Id("pane-chat")).left, 1.f);
}

TEST_F(CallChatStripTest, EachNewCallStartsWithTheStripShown) {
  FillWindow();
  Click(Id("call-window-strip"));
  ASSERT_FALSE(StripShown());
  End();
  Apply(Call("t1", true, "c2"));
  host_.SetCallPicture(CallPicture::FillWindow);
  Settle();
  EXPECT_TRUE(StripShown());
}

TEST_F(CallChatStripTest, TheComposersFocusAndTextAndTheTranscriptsPlaceSurviveTheStrip) {
  MakeTranscript();
  ui::Element* mount = Id("pane-composer-chat");
  ASSERT_NE(mount, nullptr);
  mount->SetInnerRML("<textarea id=\"strip-composer\" style=\"width: 100%; height: 40dp;\"></textarea>");
  Settle();
  ui::Element* composer = Id("strip-composer");
  ASSERT_NE(composer, nullptr);
  composer->Focus();
  composer->SetAttribute("value", "half a sentence");
  Id("chat-messages")->SetScrollTop(MaxScroll());
  context_->Update();
  scroller_->OnMessagesScroll();
  Frames(2);
  Apply(Call("t1", true));
  Frames(4);
  host_.SetCallPicture(CallPicture::FillWindow);
  Frames(6);
  EXPECT_TRUE(StripShown());
  EXPECT_EQ(Id("strip-composer"), composer) << "the same composer, not a copy";
  EXPECT_EQ(context_->GetFocusElement(), composer);
  EXPECT_EQ(std::string(composer->GetAttribute<ui::String>("value", "").c_str()), "half a sentence");
  EXPECT_TRUE(Within(composer, Id("pane-chat")));
  EXPECT_NEAR(Id("chat-messages")->GetScrollTop(), MaxScroll(), 1.f) << "at the bottom it stays at the bottom";
  Escape();
  Frames(6);
  EXPECT_EQ(host_.State().call_picture, CallPicture::TwoThirds);
  EXPECT_FALSE(StripShown());
  EXPECT_EQ(context_->GetFocusElement(), composer);
  EXPECT_EQ(std::string(composer->GetAttribute<ui::String>("value", "").c_str()), "half a sentence");
  EXPECT_NEAR(Id("chat-messages")->GetScrollTop(), MaxScroll(), 1.f);
}

// Scrolled up, the first message in view stays the first in view as the chat narrows to the strip and widens back.
TEST_F(CallChatStripTest, ScrolledUpTheFirstMessageInViewStaysInViewThroughTheStrip) {
  MakeTranscript();
  Apply(Call("t1", true));
  Frames(4);
  Id("chat-messages")->SetScrollTop(600.f);
  context_->Update();
  scroller_->OnMessagesScroll();
  Frames(2);
  ui::ElementList rows;
  Id("chat-messages")->GetElementsByClassName(rows, "message-row");
  const auto first_row = [this, &rows]() -> ui::Element* {
    Id("chat-messages")->GetElementsByClassName(rows, "message-row");
    const float top = BoxOf(Id("chat-messages")).top;
    for (ui::Element* row : rows) {
      if (BoxOf(row).bottom > top + 1.f) {
        return row;
      }
    }
    return nullptr;
  };
  ui::Element* before = first_row();
  ASSERT_NE(before, nullptr);
  host_.SetCallPicture(CallPicture::FillWindow);
  Frames(6);
  ASSERT_TRUE(StripShown());
  const float view_top = BoxOf(Id("chat-messages")).top;
  EXPECT_LE(BoxOf(before).top, view_top + BoxOf(Id("chat-messages")).H()) << "the message read before is still in view";
  EXPECT_GE(BoxOf(before).bottom, view_top) << "the message read before is still in view";
  EXPECT_GT(Id("chat-messages")->GetScrollTop(), 1.f) << "not thrown to the top";
  EXPECT_LT(Id("chat-messages")->GetScrollTop(), MaxScroll() - 1.f) << "not thrown to the bottom";
  Escape();
  Frames(6);
  EXPECT_GE(BoxOf(before).bottom, BoxOf(Id("chat-messages")).top);
  EXPECT_LE(BoxOf(before).top, BoxOf(Id("chat-messages")).bottom);
}

TEST_F(CallChatStripTest, ACallWithNoChatHereHasNoStripAndNoToggle) {
  Show("contact_detail", NavTab::Contacts);
  Apply(Call("", true));
  host_.SetCallPicture(CallPicture::FillWindow);
  Settle();
  ASSERT_NE(Layer(), nullptr);
  EXPECT_NEAR(BoxOf(Layer()).W(), static_cast<float>(context_->GetDimensions().x), 1.f);
  EXPECT_EQ(Id("call-window-strip"), nullptr);
  EXPECT_TRUE(Id("shell-nav-rail-mount")->IsVisible(true)) << "the layout under the picture is not narrowed";
  EXPECT_EQ(opens_, 0);
}

TEST_F(CallChatStripTest, EscapeLeavesTheFullWindowAndTheStripWithIt) {
  FillWindow();
  ASSERT_TRUE(StripShown());
  Escape();
  EXPECT_EQ(host_.State().call_picture, CallPicture::TwoThirds);
  EXPECT_FALSE(StripShown());
  EXPECT_TRUE(Id("shell-nav-rail-mount")->IsVisible(true));
  EXPECT_NE(Picture(), nullptr) << "back to the picture in the chat";
}

TEST_F(CallChatStripTest, ARingDuringTheStripFloatsOverThePicture) {
  FillWindow();
  CallChromeSnapshot both = Call("t1", true);
  both.ring = RingFor("t2").ring;
  Apply(both);
  ui::Element* ring = Id("call-ring-card");
  ASSERT_NE(ring, nullptr);
  EXPECT_TRUE(Within(ring, Id("shell-call-ring-mount"))) << "floating, not in a pane";
  EXPECT_TRUE(Reachable(Id("call-ring-accept")));
  EXPECT_TRUE(StripShown());
}

TEST_F(CallChatStripTest, EnteringTheFullWindowFromAnotherPageOpensTheCallsChatFirst) {
  Show("contact_detail", NavTab::Contacts);
  Apply(Call("t1", true));
  host_.SetCallPicture(CallPicture::FillWindow);
  Settle();
  EXPECT_EQ(opens_, 1) << "the call's chat is opened, as the card's click does";
  Show("chat", NavTab::Sessions, "t1"); // what opening it does
  host_.SyncLayout();
  Settle();
  EXPECT_TRUE(StripShown());
}

// Another chat opening (a notification tap, a contact's Message) while the strip shows: the strip is the call's chat
// only, so with any other main pane the picture takes the whole window and the toggle says Show chat.
TEST_F(CallChatStripTest, AnotherChatOpeningLeavesThePictureFillingTheWindowAndTheToggleSaysShowChat) {
  FillWindow();
  ASSERT_TRUE(StripShown());
  Show("chat", NavTab::Sessions, "t2");
  EXPECT_FALSE(StripShown());
  EXPECT_NEAR(BoxOf(Layer()).W(), static_cast<float>(context_->GetDimensions().x), 1.f) << "the whole window";
  EXPECT_FALSE(host_.State().call_strip_shown);
  ASSERT_NE(Id("call-window-strip"), nullptr);
  EXPECT_NE(std::string(Id("call-window-strip")->GetInnerRML().c_str()).find("Show chat"), std::string::npos);
  EXPECT_EQ(std::string(Id("call-window-strip")->GetInnerRML().c_str()).find("Hide chat"), std::string::npos);
}

TEST_F(CallChatStripTest, AnotherPageOpeningGivesTheSameAndShowChatReturnsToTheCallsChat) {
  FillWindow();
  Show("contact_detail", NavTab::Contacts);
  EXPECT_FALSE(StripShown());
  ASSERT_NE(Id("call-window-strip"), nullptr);
  EXPECT_NE(std::string(Id("call-window-strip")->GetInnerRML().c_str()).find("Show chat"), std::string::npos);
  const int before = opens_;
  Click(Id("call-window-strip"));
  Settle();
  EXPECT_EQ(opens_, before + 1) << "Show chat opens the call's chat as the main pane";
  Show("chat", NavTab::Sessions, "t1"); // what opening it does
  EXPECT_TRUE(StripShown());
  ASSERT_NE(Id("call-window-strip"), nullptr);
  EXPECT_NE(std::string(Id("call-window-strip")->GetInnerRML().c_str()).find("Hide chat"), std::string::npos);
}

TEST_F(CallChatStripTest, TheToggleLabelAlwaysMatchesWhetherTheStripIsShown) {
  FillWindow();
  const auto label_ok = [this]() {
    const std::string rml = Id("call-window-strip")->GetInnerRML().c_str();
    const bool says_hide = rml.find("Hide chat") != std::string::npos;
    const bool says_show = rml.find("Show chat") != std::string::npos;
    return says_hide != says_show && says_hide == StripShown();
  };
  EXPECT_TRUE(label_ok());
  Show("chat", NavTab::Sessions, "t2");
  EXPECT_TRUE(label_ok());
  Show("chat", NavTab::Sessions, "t1");
  EXPECT_TRUE(label_ok());
  Click(Id("call-window-strip")); // hide
  EXPECT_TRUE(label_ok());
  Show("chat", NavTab::Sessions, "t2");
  EXPECT_TRUE(label_ok());
  Click(Id("call-window-strip")); // show, from another chat
  Show("chat", NavTab::Sessions, "t1");
  EXPECT_TRUE(label_ok());
  EXPECT_TRUE(StripShown());
}

// --- The keys under a flapping path (Mac, 2026-12-02 19:01) ----------------------------------------------------------

/** The layer fields the replay below changes or depends on (CallController's CaptureCallChrome takes them all). */
CallChromeLayer LayerOf(const CallChromeSnapshot& snapshot) {
  const CallInProgressState& call = snapshot.in_progress;
  CallChromeLayer layer;
  layer.in_call_active = call.active;
  layer.in_call_id = call.call_id.c_str();
  layer.in_call_thread_id = call.thread_id.c_str();
  layer.in_call_show_roster = call.show_roster;
  layer.in_call_show_camera = call.show_camera;
  layer.in_call_camera_on = call.camera_on;
  layer.in_call_stage_visible = call.stage_visible;
  layer.in_call_local_preview = call.local_preview;
  layer.in_call_remote_video = call.remote_video;
  layer.in_call_video_paused = call.video_paused;
  layer.in_call_subtitle = call.subtitle.c_str();
  layer.in_call_card_note = call.card_note.c_str();
  return layer;
}

/**
 * The device's sequence, replayed through the real presenter decision (CallMediaFrame), the real sync gate and the shell:
 * a 4-person group video call in its own chat, the picture at two thirds; our camera on, then the network pausing our
 * video (the camera stays on), then the user's click turning the camera off, while the path's verdict flips from one
 * read to the next (the log: pressure 1, 0.06, 1, ...). Each tick is one UI frame.
 */
class CallCardFlappingPathTest : public CallCardTest {
protected:
  void SetUp() override {
    CallCardTest::SetUp();
    PaneHeight(776.f);
    snapshot_ = GroupOf(3, 3);
    screen_.kind = CallScreen::Kind::InCall;
    screen_.call_id = "gc1";
    screen_.group = true;
    screen_.video = true;
    screen_.status = CallScreen::Status::Connected;
    screen_.media_connected = true;
    screen_.was_connected = true;
    screen_.connected_at_ms = 100'000;
    facts_.call_id = "gc1";
    facts_.now_ms = 200'000;
    facts_.video_allowed = true;
    facts_.media_chrome_live = true;
    facts_.media_status = CallMediaStatus::HopLive;
    facts_.live_since_ms = 100'000;
    facts_.media_active = true;
    facts_.have_peer_row = true;
    facts_.peer_camera_on = true;
    facts_.encoder_available = true;
    facts_.has_remote_video = true;
    facts_.peer_frames_live = true;
    facts_.ever_had_remote_video = true;
    facts_.camera_on = true;
    facts_.path_allows_video = true;
  }

  /** One frame: the presenter decides from the facts, the gate classifies, the shell applies, the UI turns once. */
  void Tick(const bool path_allows_video) {
    facts_.now_ms += 66;
    facts_.path_allows_video = path_allows_video;
    const CallMediaScreen& view = frame_.Step(screen_, facts_, LiveHealthView{});
    CallInProgressState& call = snapshot_.in_progress;
    call.camera_on = facts_.camera_on;
    call.local_preview = facts_.camera_on;
    call.show_camera = view.media.show_camera;
    call.video_paused = view.media.video_send_paused;
    const CallChromeUpdate update = gate_.Decide(LayerOf(snapshot_), Clock::now());
    if (update != CallChromeUpdate::None) {
      host_.ApplyCallChromeSnapshot(snapshot_, update);
    }
    Frames(1);
  }

  CallChromeSnapshot snapshot_;
  CallScreen screen_;
  CallMediaFacts facts_;
  CallMediaFrame frame_;
  CallChromeSyncGate gate_;
};

TEST_F(CallCardFlappingPathTest, AfterTheCameraGoesOffAFlappingPathRebuildsNoKey) {
  for (int tick = 0; tick < 6; ++tick) {
    Tick(tick % 2 == 0); // camera on: settles
  }
  ASSERT_NE(Picture(), nullptr) << "the group's picture at two thirds";
  facts_.engine.tx_video_held = 1;
  for (int tick = 0; tick < 20; ++tick) {
    facts_.engine.tx_video_held += 1; // the network holds our video back, the camera on (19:00:23)
    Tick(tick % 2 == 1);
  }
  facts_.camera_on = false; // the user's click (19:01:12)
  Tick(false);
  Tick(true);
  Settle();
  (void)UiCostCounters::Instance().TakeAndReset();
  ui::Element* mute = Id("call-picture-mute");
  ui::Element* camera = Id("call-picture-camera");
  ASSERT_NE(mute, nullptr);
  ASSERT_NE(camera, nullptr) << "the camera key stays so the camera can be turned back on";
  for (int tick = 0; tick < 60; ++tick) {
    Tick(tick % 2 == 0);
    ASSERT_EQ(Id("call-picture-mute"), mute) << "tick " << tick << ": the keys were rebuilt";
    ASSERT_EQ(Id("call-picture-camera"), camera) << "tick " << tick;
  }
  EXPECT_EQ(UiCostCounters::Instance().TakeAndReset().chrome_force_frames_remount, 0) << "no remount once settled";
}

// Review F6(c): CallMediaFrame is shared, so the phone's camera key also stays once offered while video is allowed,
// instead of coming and going with the path's per-frame pressure: the same fix, intended for the phone too (a key that
// vanishes under the finger is the bug). Pinned on the phone's call page.
TEST_F(CallCardFlappingPathTest, OnThePhoneTooTheCameraKeyStaysWhileThePathFlaps) {
  host_.State().layout_mode = LayoutMode::Compact;
  ShellLayout::SyncLayoutModeString(host_.State());
  host_.SelectNavTab(NavTab::Home);
  host_.SyncLayout();
  Settle();
  const auto camera_key_shown = [this]() {
    ui::ElementList buttons;
    document_->GetElementsByTagName(buttons, "button");
    for (ui::Element* button : buttons) {
      if (button->GetAttribute<ui::String>("data-event-click", "") == "call_camera()" && button->IsVisible(true)) {
        return true;
      }
    }
    return false;
  };
  for (int tick = 0; tick < 4; ++tick) {
    Tick(true);
  }
  ASSERT_NE(Id("call-phone-page"), nullptr);
  ASSERT_TRUE(camera_key_shown());
  facts_.camera_on = false; // the user turns the camera off
  for (int tick = 0; tick < 30; ++tick) {
    Tick(tick % 2 == 0);
    ASSERT_TRUE(snapshot_.in_progress.show_camera) << "tick " << tick;
    ASSERT_TRUE(camera_key_shown()) << "tick " << tick << ": the phone's camera key stays to turn it back on";
  }
}

TEST_F(CallCardFlappingPathTest, APressAndReleaseOnTheCameraKeyAcrossFlappingFramesTogglesOnce) {
  for (int tick = 0; tick < 4; ++tick) {
    Tick(true);
  }
  facts_.camera_on = false;
  Tick(true);
  Settle();
  ui::Element* camera = Id("call-picture-camera");
  ASSERT_NE(camera, nullptr);
  const Box b = BoxOf(camera);
  const int x = static_cast<int>((b.left + b.right) / 2);
  const int y = static_cast<int>((b.top + b.bottom) / 2);
  context_->ProcessMouseMove(x, y, 0);
  context_->ProcessMouseButtonDown(0, 0);
  for (int tick = 0; tick < 5; ++tick) {
    Tick(tick % 2 == 1); // the path flips while the button is held
  }
  context_->ProcessMouseButtonUp(0, 0);
  Settle();
  EXPECT_EQ(cameras_, 1) << "the press and the release land on the same key";
}

// Step B's protection, for the in-call card and the picture: a remount that leaves the markup as it is (here the status
// line's kind changed, which always remounts) keeps the keys, so a press before it and a release after it still click.
TEST_F(CallCardTest, AKeyPressedAcrossARemountOfTheSameMarkupStillClicks) {
  for (const bool video : {false, true}) {
    SCOPED_TRACE(video ? "the picture" : "the card");
    Show("chat");
    CallChromeSnapshot call = Call("t1", video);
    call.in_progress.subtitle = "Connecting…";
    Apply(call);
    ui::Element* mute = Id(video ? "call-picture-mute" : "call-live-mute");
    ASSERT_NE(mute, nullptr);
    const int before = mutes_;
    const Box b = BoxOf(mute);
    context_->ProcessMouseMove(static_cast<int>((b.left + b.right) / 2), static_cast<int>((b.top + b.bottom) / 2), 0);
    context_->ProcessMouseButtonDown(0, 0);
    call.in_progress.subtitle = "02:14"; // Connecting… → the clock: CallChromeStatusLabelChanged remounts
    host_.ApplyCallChromeSnapshot(call, CallChromeUpdate::Remount);
    Frames(3);
    EXPECT_EQ(Id(video ? "call-picture-mute" : "call-live-mute"), mute) << "not rebuilt";
    context_->ProcessMouseButtonUp(0, 0);
    Settle();
    EXPECT_EQ(mutes_, before + 1);
    End();
  }
}

// While the network holds our video back (the camera on), the picture says so next to our own small picture, in plain
// words; the camera key still shows the camera on ("Stop video").
TEST_F(CallCardTest, OurVideoPausedByTheNetworkIsSaidOnThePictureAndTheCameraKeyStaysOn) {
  PaneHeight(776.f);
  for (const bool group : {false, true}) {
    SCOPED_TRACE(group ? "group" : "1:1");
    CallChromeSnapshot call = group ? GroupOf(3, 3) : Call("t1", true);
    Apply(call);
    ASSERT_NE(Picture(), nullptr);
    ui::Element* note = Id("call-picture-paused");
    ASSERT_NE(note, nullptr);
    EXPECT_FALSE(note->IsVisible(true)) << "nothing paused";
    call.in_progress.video_paused = true;
    host_.ApplyCallChromeSnapshot(call, CallChromeUpdate::DirtyOnly);
    Settle();
    EXPECT_TRUE(Id("call-picture-paused")->IsVisible(true));
    EXPECT_NE(std::string(Id("call-picture-paused")->GetInnerRML().c_str()).find("can't see your video"),
              std::string::npos);
    ui::Element* camera = Id("call-picture-camera");
    ASSERT_NE(camera, nullptr);
    EXPECT_TRUE(camera->IsClassSet("call-live-btn--on")) << "the camera is on";
    End();
  }
}

// --- How a peer's frame sits in its tile (device screenshot 2026-12-02: an upright iPhone, its face cropped) --------

std::string FitOf(ui::Element* tile) {
  return tile ? tile->GetAttribute<ui::String>("fit", "").c_str() : "?";
}

// The desktop's peer tiles leave fit vs fill to the frame's shape (fit="auto", CallVideoFitFills) until the user chooses.
TEST_F(CallCardTest, TheDesktopsPeerTilesLeaveFitOrFillToTheFrameUntilTheUserChooses) {
  PaneHeight(776.f);
  CallChromeSnapshot call = Call("t1", /*video=*/true);
  Apply(call);
  ui::Element* remote = Id("call-remote-tile");
  ASSERT_NE(remote, nullptr);
  EXPECT_EQ(FitOf(remote), "auto");
  call.in_progress.spotlight_fit_auto = false; // the user's double click chose
  call.in_progress.spotlight_fill = true;
  Apply(call);
  EXPECT_EQ(FitOf(Id("call-remote-tile")), "fill");
  call.in_progress.spotlight_fill = false;
  Apply(call);
  EXPECT_EQ(FitOf(Id("call-remote-tile")), "fit");
  End();

  Apply(GroupOf(3, 3));
  ui::ElementList tiles;
  Id("call-picture-grid-area")->GetElementsByTagName(tiles, "call-video-tile");
  ASSERT_FALSE(tiles.empty());
  for (ui::Element* tile : tiles) {
    EXPECT_EQ(FitOf(tile), "auto") << "the grid's tiles";
  }
  End();
  Apply(GroupOf(3, 3, "11"));
  ui::ElementList spotlit;
  document_->GetElementsByClassName(spotlit, "shell-call-peer-card--spotlit");
  ASSERT_FALSE(spotlit.empty());
  ui::ElementList spot_tiles;
  spotlit[0]->GetElementsByTagName(spot_tiles, "call-video-tile");
  ASSERT_FALSE(spot_tiles.empty());
  EXPECT_EQ(FitOf(spot_tiles[0]), "auto") << "the spotlit tile";
}

// While the frame decides, the user's toggle picks the opposite of what the tile shows now (here no frame has come, so
// the tile shows it whole and the toggle chooses to cover); once chosen, it toggles as before.
TEST_F(CallCardTest, TheFirstToggleChoosesTheOppositeOfWhatTheFrameShowsThenTogglesAsBefore) {
  PaneHeight(776.f);
  CallChromeSnapshot call = Call("t1", /*video=*/true);
  Apply(call);
  host_.CallSpotlightFit();
  ASSERT_EQ(fill_choices_.size(), 1u);
  EXPECT_TRUE(fill_choices_[0]) << "no frame yet: shown whole, so the choice is to cover";
  EXPECT_EQ(fill_toggles_, 0);
  call.in_progress.spotlight_fit_auto = false;
  Apply(call);
  host_.CallSpotlightFit();
  EXPECT_EQ(fill_toggles_, 1) << "an explicit choice toggles";
  EXPECT_EQ(fill_choices_.size(), 1u);
}

// The phone's pages are not part of this: a phone tile keeps fill / fit as before.
TEST_F(CallCardTest, ThePhonesTilesKeepFillOrFitAsBefore) {
  host_.State().layout_mode = LayoutMode::Compact;
  ShellLayout::SyncLayoutModeString(host_.State());
  host_.SelectNavTab(NavTab::Home);
  host_.SyncLayout();
  Settle();
  Apply(GroupOf(3, 3, "11"));
  ui::ElementList tiles;
  document_->GetElementsByTagName(tiles, "call-video-tile");
  ASSERT_FALSE(tiles.empty());
  for (ui::Element* tile : tiles) {
    EXPECT_NE(FitOf(tile), "auto");
  }
}

// --- The phone's 1:1 video page: the connection pill on the timer's row (device screenshot 2026-12-02) -------------

TEST_F(CallCardTest, OnThePhonesCallPagesTheConnectionPillSitsOnTheTimersRowRightAfterIt) {
  host_.State().layout_mode = LayoutMode::Compact;
  ShellLayout::SyncLayoutModeString(host_.State());
  host_.SelectNavTab(NavTab::Home);
  host_.SyncLayout();
  Settle();
  struct Page {
    const char* what;
    CallChromeSnapshot call;
    const char* timer_class;
  };
  CallChromeSnapshot video = Call("t1", true);
  CallChromeSnapshot voice = Call("t1", false);
  CallChromeSnapshot group = GroupOf(3, 3);
  for (CallChromeSnapshot* s : {&video, &voice, &group}) {
    s->in_progress.signal_shown = true;
    s->in_progress.signal_bars = 3;
    s->in_progress.result_text = "";
  }
  for (const Page& page : {Page{"1:1 video", video, "call-phone-who-status"}, Page{"voice", voice, "call-phone-status"},
                           Page{"group", group, "call-phone-sub"}}) {
    SCOPED_TRACE(page.what);
    Apply(page.call);
    ui::Element* timer = First(page.timer_class);
    ui::Element* pill = First("call-phone-signal");
    ASSERT_NE(timer, nullptr);
    ASSERT_NE(pill, nullptr);
    ASSERT_TRUE(pill->IsVisible(true));
    const Box t = BoxOf(timer);
    const Box p = BoxOf(pill);
    EXPECT_NEAR((p.top + p.bottom) / 2, (t.top + t.bottom) / 2, 2.f) << "vertically centred with the timer";
    EXPECT_GT(p.left, t.right - 0.5f) << "right after the timer";
    End();
  }
}

// --- Review F2: the keys at every main-pane width ------------------------------------------------------------------
// The main pane can be 420dp (the list at its widest in the narrowest wide window) and 240dp with the side panel open
// (wide.rcss). Whatever the width, End and Mute (a call) and Decline and the answers (a ring) are wholly on the card,
// inside the pane, and take a click. The cards follow the PANE's width, not the window's: ShellHost measures the pane
// after each layout and sets a fit class on the slot's mounts (CallCardFitFor, with hysteresis): a class, never a
// remount, and no flapping when the width sits on a boundary.

class CallCardWidthTest : public CallCardTest {
protected:
  void SetUp() override {
    CallCardTest::SetUp();
    host_.RegisterPane({.key = "aux", .rml_path = "views/dialog.rml", .role = PaneRole::Auxiliary});
    host_.SetAuxiliaryAvailable(true); // PaneWidth opens it: its row lets the main pane down to 240dp
  }
  /** A layout pass and the shell's after-layout step (the app's frame loop: Context::Update, NotifyFrameEnd). */
  void Layout() {
    Settle();
    host_.NotifyFrameEnd(context_);
    Settle();
    host_.NotifyFrameEnd(context_);
    Settle();
  }
  float PaneDp() {
    const std::string key = ShellLayoutRml::CallSlotKey(host_.State());
    ui::Element* pane = Id(key == "empty" ? "shell-empty-chat" : ("pane-" + key).c_str());
    return pane ? BoxOf(pane).W() : 0.f;
  }
  /** The window resized so the main pane is `dp` wide; no SyncLayout (a window resize does not rebuild the shell). */
  void PaneWidth(const float dp) {
    if (!host_.State().auxiliary_open) {
      host_.OpenAuxiliary(); // a tab switch closes it
      host_.SyncLayout();
      Layout();
    }
    for (int i = 0; i < 6 && std::fabs(PaneDp() - dp) > 0.25f; ++i) {
      const ui::Vector2i dims = context_->GetDimensions();
      const int width =
          PaneDp() > 0.f ? dims.x + static_cast<int>(std::lround(dp - PaneDp())) : static_cast<int>(dp) + 704;
      context_->SetDimensions({width, dims.y});
      Layout();
    }
    ASSERT_NEAR(PaneDp(), dp, 0.25f);
  }
  float WindowDp() { return static_cast<float>(context_->GetDimensions().x); }
  ui::Element* Pane() {
    const std::string key = ShellLayoutRml::CallSlotKey(host_.State());
    return Id(key == "empty" ? "shell-empty-chat" : ("pane-" + key).c_str());
  }
  /** `element` is shown, wholly inside `card` and inside the pane, at least 44dp each way, and takes the click. */
  void ExpectUsable(const char* id, ui::Element* card) {
    SCOPED_TRACE(id);
    ui::Element* element = Id(id);
    ASSERT_NE(element, nullptr);
    ASSERT_TRUE(element->IsVisible(true));
    const Box b = BoxOf(element);
    const Box c = BoxOf(card);
    const Box p = BoxOf(Pane());
    EXPECT_GE(b.left, c.left - 0.5f);
    EXPECT_LE(b.right, c.right + 0.5f);
    EXPECT_GE(b.top, c.top - 0.5f);
    EXPECT_LE(b.bottom, c.bottom + 0.5f);
    EXPECT_GE(b.left, p.left - 0.5f);
    EXPECT_LE(b.right, p.right + 0.5f);
    EXPECT_GE(b.W(), 44.f - 0.5f);
    EXPECT_GE(b.H(), 44.f - 0.5f);
    EXPECT_TRUE(Reachable(element));
  }
  /** A connected 1:1 call with every key a desktop card can have: Show video (no chat here), Mute, Camera, Add people,
   *  More, End. */
  static CallChromeSnapshot Busiest() {
    CallChromeSnapshot call = Call("", /*video=*/true);
    call.in_progress.show_invite = true;
    call.in_progress.show_make_group = true;
    return call;
  }
  std::string FitClasses(const std::function<ui::Element*()>& find) {
    ui::Element* mount = find();
    if (!mount) {
      return "none";
    }
    std::string out;
    for (const char* cls : {"call-fit--no-avatars", "call-fit--icons", "call-fit--folded"}) {
      out += mount->IsClassSet(cls) ? "1" : "0";
    }
    return out;
  }
};

TEST_F(CallCardWidthTest, EndAndMuteAreOnTheCardAndWorkAtEveryPaneWidth) {
  Show("contact_detail", NavTab::Contacts);
  Apply(Busiest());
  std::vector<float> widths = {240, 300, 360, 420, 480};
  const CallCardWidths need = CallLiveSlotWidths(host_.State(), false, 1184.f);
  for (const int edge : {need.full, need.no_avatars, need.icon_keys}) {
    for (const int d : {-1, 0, 1}) {
      if (edge + d >= 240) {
        widths.push_back(static_cast<float>(edge + d));
      }
    }
  }
  for (const float w : widths) {
    SCOPED_TRACE(w);
    PaneWidth(w);
    ASSERT_NE(Card(), nullptr);
    ExpectUsable("call-live-end", Card());
    ExpectUsable("call-live-mute", Card());
    const int leaves = leaves_;
    const int mutes = mutes_;
    Click(Id("call-live-end"));
    Click(Id("call-live-mute"));
    EXPECT_EQ(leaves_, leaves + 1);
    EXPECT_EQ(mutes_, mutes + 1);
    EXPECT_FLOAT_EQ(BoxOf(Card()).H(), static_cast<float>(kCallCardHeightDp)) << "the height never changes";
  }
}

TEST_F(CallCardWidthTest, TheConnectingCardKeepsEndAndMuteAtEveryPaneWidth) {
  Show("contact_detail", NavTab::Contacts);
  CallChromeSnapshot connecting = Connecting(Busiest());
  Apply(connecting);
  for (const float w : {240.f, 300.f, 360.f, 420.f, 480.f, 560.f}) {
    SCOPED_TRACE(w);
    PaneWidth(w);
    ASSERT_NE(Card(), nullptr);
    ExpectUsable("call-live-end", Card());
    ExpectUsable("call-live-mute", Card());
    EXPECT_FLOAT_EQ(BoxOf(Card()).H(), static_cast<float>(kCallCardConnectingHeightDp));
    const std::vector<ui::Element*> names = ShownIn(Card(), "call-card-name");
    ASSERT_EQ(names.size(), 1u);
    EXPECT_LE(BoxOf(names[0]).right, BoxOf(Card()).right + 0.5f) << "the name stays on the card";
  }
}

// What gives way, in order: the avatars, then the keys' words (icon-only keys, still 44dp targets), then the secondary
// keys fold into More; Mute and End never go.
TEST_F(CallCardWidthTest, TheCardGivesWayAvatarsFirstThenWordsThenTheSecondaryKeys) {
  Show("contact_detail", NavTab::Contacts);
  Apply(Busiest());
  const CallCardWidths need = CallLiveSlotWidths(host_.State(), false, 1184.f);
  ASSERT_GT(need.full, need.no_avatars);
  ASSERT_GT(need.no_avatars, need.icon_keys);
  ASSERT_GT(need.icon_keys, 240);
  const auto live = [this]() { return Id("pane-call-live-contact_detail"); };
  PaneWidth(static_cast<float>(need.full + 2 * kCallCardFitHysteresisDp)); // from the wide side
  PaneWidth(static_cast<float>(need.full));
  ASSERT_NE(live(), nullptr);
  EXPECT_EQ(FitClasses(live), "000");
  EXPECT_EQ(ShownIn(Card(), "call-live-avatar").size(), 1u);
  EXPECT_FALSE(ShownIn(Card(), "call-live-key-label").empty());
  PaneWidth(static_cast<float>(need.full - 1));
  EXPECT_EQ(FitClasses(live), "100");
  EXPECT_TRUE(ShownIn(Card(), "call-live-avatar").empty()) << "the avatar went first";
  EXPECT_FALSE(ShownIn(Card(), "call-live-key-label").empty()) << "the words stay";
  PaneWidth(static_cast<float>(need.icon_keys));
  EXPECT_EQ(FitClasses(live), "110");
  EXPECT_TRUE(ShownIn(Card(), "call-live-key-label").empty()) << "icon-only keys";
  for (const char* id : {"call-live-show-video", "call-live-camera", "call-live-invite", "call-live-more"}) {
    EXPECT_TRUE(Id(id)->IsVisible(true)) << id;
  }
  PaneWidth(static_cast<float>(need.icon_keys - 1));
  EXPECT_EQ(FitClasses(live), "111");
  for (const char* id : {"call-live-show-video", "call-live-camera", "call-live-invite", "call-live-more"}) {
    EXPECT_FALSE(Id(id)->IsVisible(true)) << id << " folded";
  }
  ExpectUsable("call-live-overflow", Card());
  ExpectUsable("call-live-mute", Card());
  ExpectUsable("call-live-end", Card());
}

// The fit is a class on the slot's mount, never a remount; a width that sits on a boundary and jitters by 1dp moves
// the card across it once and then stays (the hysteresis), with the keys always usable.
TEST_F(CallCardWidthTest, AWidthJitteringOnABoundaryNeitherRemountsNorFlaps) {
  Show("contact_detail", NavTab::Contacts);
  Apply(Busiest());
  const CallCardWidths need = CallLiveSlotWidths(host_.State(), false, 1184.f);
  const auto live = [this]() { return Id("pane-call-live-contact_detail"); };
  PaneWidth(static_cast<float>(need.full + 2 * kCallCardFitHysteresisDp)); // the side panel opened (a rebuild) first
  for (const int edge : {need.full, need.no_avatars, need.icon_keys}) {
    SCOPED_TRACE(edge);
    PaneWidth(static_cast<float>(edge + 2 * kCallCardFitHysteresisDp)); // well on the wide side
    const std::string wide = FitClasses(live);
    ui::Element* card = Card();
    ui::Element* end = Id("call-live-end");
    PaneWidth(static_cast<float>(edge - 1));
    const std::string narrow = FitClasses(live);
    EXPECT_NE(narrow, wide) << "crossed the boundary";
    for (int i = 0; i < 4; ++i) {
      PaneWidth(static_cast<float>(edge));
      EXPECT_EQ(FitClasses(live), narrow) << "1dp back does not flap";
      PaneWidth(static_cast<float>(edge - 1));
      EXPECT_EQ(FitClasses(live), narrow);
      ExpectUsable("call-live-end", Card());
    }
    PaneWidth(static_cast<float>(edge + kCallCardFitHysteresisDp));
    EXPECT_EQ(FitClasses(live), wide) << "clearly wider again: back";
    EXPECT_EQ(Card(), card) << "never remounted";
    EXPECT_EQ(Id("call-live-end"), end);
  }
}

// The picture's own key strip (the call's chat, video): its hang-up and Mute at every width.
TEST_F(CallCardWidthTest, ThePicturesHangUpAndMuteWorkAtEveryPaneWidth) {
  Show("chat");
  CallChromeSnapshot call = Call("t1", /*video=*/true);
  call.in_progress.show_invite = true;
  call.in_progress.show_make_group = true;
  Apply(call);
  for (const float w : {240.f, 300.f, 360.f, 420.f, 480.f}) {
    SCOPED_TRACE(w);
    PaneWidth(w);
    ASSERT_NE(Picture(), nullptr);
    ExpectUsable("call-picture-end", Picture());
    ExpectUsable("call-picture-mute", Picture());
    const int leaves = leaves_;
    Click(Id("call-picture-end"));
    EXPECT_EQ(leaves_, leaves + 1);
  }
}

// A folded card's More holds what folded into it: Show video, the camera, Add people (and Make a group as before).
TEST_F(CallCardWidthTest, AFoldedCardsMoreHoldsTheFoldedKeys) {
  Show("contact_detail", NavTab::Contacts);
  Apply(Busiest());
  PaneWidth(600.f);
  const std::vector<std::string> unfolded = ShellHostRingCardAccess::MoreLabels(host_, Id("call-live-more"));
  EXPECT_EQ(unfolded, std::vector<std::string>{Tr("call.make_group")}) << "More's own item only";
  PaneWidth(240.f);
  ASSERT_TRUE(Id("call-live-overflow")->IsVisible(true));
  EXPECT_FALSE(Id("call-live-more")->IsVisible(true));
  EXPECT_EQ(ShellHostRingCardAccess::MoreLabels(host_, Id("call-live-overflow")),
            (std::vector<std::string>{Tr("call.card.show_video"), Tr("call.control.camera_off"),
                                      Tr("call.card.add_people"), Tr("call.make_group")}))
      << "what folded, in the keys' order, then More's own";
}

// Second review: the fold is remembered while the slot holds the card; a pushed page (the card floats) or the picture
// filling the window empties the slot and the old Folded stayed, so the card that is showing those keys listed them in
// More again. The menu follows the card whose key is opened, and a slot that empties forgets the fold.
TEST_F(CallCardWidthTest, AMoreOnAFloatingOrFullWindowCardNeverRepeatsTheKeysItShows) {
  const std::vector<std::string> folded = {Tr("call.card.show_video"), Tr("call.control.camera_off"),
                                           Tr("call.card.add_people"), Tr("call.make_group")};
  for (const bool fill_window : {false, true}) {
    SCOPED_TRACE(fill_window ? "the picture fills the window" : "a pushed page");
    Show("contact_detail", NavTab::Contacts);
    Apply(Busiest());
    PaneWidth(240.f);
    ASSERT_EQ(ShellHostRingCardAccess::MoreLabels(host_, Id("call-live-overflow")), folded) << "the premise";
    if (fill_window) {
      host_.SetCallPicture(CallPicture::FillWindow);
      Settle();
    } else {
      host_.PushTransient({.key = "blocked_people", .rml_path = "views/blocked_people.rml"});
      Settle();
    }
    ui::Element* more = Id(fill_window ? "call-window-more" : "call-live-more");
    ASSERT_NE(more, nullptr);
    EXPECT_EQ(ShellHostRingCardAccess::MoreLabels(host_, more), std::vector<std::string>{Tr("call.make_group")})
        << "Speaker, Camera and Add people are keys of that card";
    if (fill_window) {
      host_.SetCallPicture(CallPicture::TwoThirds);
    } else {
      host_.PopTransient();
    }
    Layout();
    ASSERT_NE(Id("call-live-overflow"), nullptr);
    EXPECT_EQ(ShellHostRingCardAccess::MoreLabels(host_, Id("call-live-overflow")), folded)
        << "back in the pane, folded again";
    End();
  }
}

// The ring's card: Decline and the answers at every width, a voice ring and a video ring.
TEST_F(CallCardWidthTest, TheRingsDeclineAndAnswersAreOnTheCardAndWorkAtEveryPaneWidth) {
  Show("contact_detail", NavTab::Contacts);
  for (const bool video : {false, true}) {
    CallChromeSnapshot ring;
    ring.ring.active = true;
    ring.ring.call_id = video ? "rv" : "ra";
    ring.ring.thread_id = "t1";
    ring.ring.phone_title = "Carol with a rather long name indeed";
    ring.ring.media_label = "Incoming call";
    ring.ring.video_allowed = video;
    ring.ring.accept_short = video ? "Video" : "Accept";
    ring.ring.voice_short = "Voice";
    ring.ring.show_steps = true;
    ring.ring.step1 = "Voice call received";
    ring.ring.step2 = "Verifying who is calling";
    ring.ring.step3 = "Joining the encrypted network";
    Apply(ring);
    now_ += std::chrono::milliseconds(700);
    ShellHostRingCardAccess::Tick(host_);
    std::vector<float> widths = {240, 300, 360, 420, 480};
    const CallCardWidths need = CallRingCardWidths(host_.State(), 1184.f);
    for (const int edge : {need.full, need.no_avatars, need.icon_keys}) {
      for (const int d : {-1, 0, 1}) {
        if (edge + d >= 240) {
          widths.push_back(static_cast<float>(edge + d));
        }
      }
    }
    for (const float w : widths) {
      SCOPED_TRACE(std::string(video ? "video " : "voice ") + std::to_string(w));
      PaneWidth(w);
      ui::Element* card = Id("call-ring-card");
      ASSERT_NE(card, nullptr);
      ExpectUsable("call-ring-decline", card);
      ExpectUsable("call-ring-accept", card);
      if (video) {
        ExpectUsable("call-ring-voice", card);
      }
      EXPECT_FLOAT_EQ(BoxOf(card).H(), static_cast<float>(kCallCardConnectingHeightDp));
      const std::vector<ui::Element*> names = ShownIn(card, "call-card-name");
      ASSERT_EQ(names.size(), 1u);
      EXPECT_GE(BoxOf(names[0]).W(), 60.f) << "who is calling stays readable";
      const int accepts = accepts_;
      const int declines = declines_;
      Click(Id("call-ring-accept"));
      Click(Id("call-ring-decline"));
      EXPECT_EQ(accepts_, accepts + 1);
      EXPECT_EQ(declines_, declines + 1);
    }
    End();
  }
}

} // namespace
} // namespace pbr
