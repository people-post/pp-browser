// DEV/PLAN-desktop-call-ui.md step B, through the real ShellHost on the real window document and stylesheets (the wide
// layout, 1280 x 800): the incoming-call card sits in the current main pane's call slot, pushing the page down, takes no
// focus, ignores clicks for the first 600 ms, floats at the window's top while the pane's top is covered, and leaves the
// phone's ring page alone. Measured from boxes, as chat_wide_layout_test does.
#include "common/runtime/AppRuntime.h"
#include "foundation/i18n/LocalizationService.h"
#include "foundation/platform/IAssetLocator.h"
#include "gui/CallActionsPorts.h"
#include "gui/chat/ChatDataModel.h"
#include "gui/chat/ChatScreenState.h"
#include "gui/chat/ChatTranscriptScroller.h"
#include "gui/chat/PhotoPreview.h"
#include "gui/shell/DataModelHost.h"
#include "gui/shell/DocumentLoader.h"
#include "gui/shell/ShellCallChromePorts.h"
#include "gui/shell/ShellCallChromeRml.h"
#include "gui/shell/ShellHost.h"
#include "lib/ui/ShellLayout.h"
#include "lib/ui/ViewCatalog.h"

#include <ui/core/Core.h>
#include <ui/dom/Context.h>
#include <ui/dom/Element.h>
#include <ui/dom/ElementDocument.h>
#include <ui/paint/RenderInterface.h>
#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>

namespace pbr {

/** Reaches ShellHost's private tap guard: its clock, its tick and the answer handlers. */
struct ShellHostRingCardAccess {
  static void SetClock(ShellHost& host, std::function<std::chrono::steady_clock::time_point()> now) {
    host.ring_guard_now_ = std::move(now);
  }
  static void Tick(ShellHost& host) { host.TickRingTapGuard(); }
  static bool Guarded(const ShellHost& host) { return host.RingTapGuarded(); }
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

CallChromeSnapshot Ring(const char* call_id = "c1", const bool video = false) {
  CallChromeSnapshot snapshot;
  CallRingState& ring = snapshot.ring;
  ring.active = true;
  ring.call_id = call_id;
  ring.thread_id = "t1";
  ring.caller_label = "Bob";
  ring.phone_title = "Bob";
  ring.media_label = video ? "Incoming video call" : "Incoming voice call";
  ring.phone_subtitle = "PP voice call";
  ring.video_allowed = video;
  ring.decline_label = "Decline";
  ring.accept_label = video ? "Video answer" : "Accept";
  ring.voice_answer_label = "Voice answer";
  ring.accept_short = video ? "Video" : "Accept";
  ring.voice_short = "Voice";
  ring.avatar_letter = "B";
  ring.avatar_tone = 3;
  ring.step1 = "Voice call received";
  ring.step2 = "Verifying who is calling";
  ring.step3 = "Joining the encrypted network…";
  ring.step2_current = true;
  ring.show_steps = true;
  return snapshot;
}

class CallRingCardTest : public testing::Test {
protected:
  void SetUp() override {
    ui::SetRenderInterface(&renderer_);
    initialized_ = ui::Initialise();
    ASSERT_TRUE(initialized_);
    ASSERT_TRUE(ui::LoadFontFace(Path("fonts/LatoLatin-Regular.ttf")));
    ASSERT_TRUE(ui::LoadFontFace(Path("fonts/Inter-Regular.ttf"), /*fallback_face=*/true));
    ASSERT_TRUE(LocalizationService::Instance().LoadFromAssets(PP_BROWSER_ASSETS_DIR));
    LocalizationService::Instance().SetPreferredLanguage("en");
    context_ = ui::CreateContext("call-ring-card-test", {1280, 800});
    ASSERT_NE(context_, nullptr);
    AppRuntime::ShutdownUI(); // a fresh UI queue: tasks other tests left behind hold objects that are gone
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
    // The wide chat page as a conversation shows it.
    chat_.use_messages_layout = true;
    chat_.has_turns = true;
    chat_.thread_title = "Bob";
    chat_.show_call_actions = true;
    chat_.search_open = true; // the header's search box is the text field the focus tests type into
    host_.RegisterPane({.key = "chat", .rml_path = "views/chat.rml"});
    host_.RegisterPane({.key = "contact_detail", .rml_path = "views/contact_detail.rml"});
    host_.RegisterPane({.key = "settings_detail", .rml_path = "views/settings_detail.rml"});
    host_.RegisterPane({.key = "home", .rml_path = "views/home.rml"});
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
    DataModelHost::Instance().Clear();
    ui::RemoveContext("call-ring-card-test");
    ui::Shutdown();
    ui::SetRenderInterface(nullptr);
  }

  static std::string Path(const char* relative) { return std::string(PP_BROWSER_ASSETS_DIR) + "/" + relative; }

  CallActionsPorts Actions() {
    CallActionsPorts ports;
    ports.accept_incoming = [this]() { ++accepts_; };
    ports.accept_incoming_voice_only = [this]() { ++voice_accepts_; };
    ports.decline_incoming = [this]() { ++declines_; };
    return ports;
  }

  /** The next UI turns (the deferred syncs and remounts), then a layout pass. */
  void Settle() {
    for (int i = 0; i < 4; ++i) {
      AppRuntime::RunUITasks();
      context_->Update();
    }
  }

  /** The wide window showing `key` as the main pane (or the nav tab's empty state for ""). */
  void Show(const std::string& key, const NavTab tab = NavTab::Sessions) {
    host_.SelectNavTab(tab);
    if (key.empty()) {
      host_.ClearPrimaryPane();
    } else {
      host_.SetPrimaryPane(key);
    }
    host_.SyncLayout();
    Settle();
  }

  void StartRing(const CallChromeSnapshot& snapshot = Ring()) {
    host_.ApplyCallChromeSnapshot(snapshot, CallChromeUpdate::Remount);
    Settle();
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
  /** `inner` is `outer` or inside it. */
  static bool Within(ui::Element* inner, ui::Element* outer) {
    for (ui::Element* up = inner; up; up = up->GetParentNode()) {
      if (up == outer) {
        return true;
      }
    }
    return false;
  }
  /** Whether a click at the middle of `element` would land on it (or inside it): nothing above takes the hit. */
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
  ui::Element* Card() { return Id("call-ring-card"); }
  /** The element that holds the card: the slot id it is in, "float" for the window-top mount, "" if it is nowhere. */
  std::string Holder() {
    ui::Element* card = Card();
    for (ui::Element* up = card ? card->GetParentNode() : nullptr; up; up = up->GetParentNode()) {
      const std::string id = up->GetId().c_str();
      if (id.rfind("pane-call-slot-", 0) == 0 || id == "shell-call-ring-mount") {
        return id == "shell-call-ring-mount" ? "float" : id.substr(std::string("pane-call-slot-").size());
      }
    }
    return {};
  }
  void Click(ui::Element* element) {
    ASSERT_NE(element, nullptr);
    const Box b = BoxOf(element);
    const int x = static_cast<int>((b.left + b.right) / 2);
    const int y = static_cast<int>((b.top + b.bottom) / 2);
    context_->ProcessMouseMove(x, y, 0);
    context_->ProcessMouseButtonDown(0, 0);
    context_->ProcessMouseButtonUp(0, 0);
    Settle();
  }
  void Later(const int ms) { now_ += std::chrono::milliseconds(ms); }

  /** A long transcript in the chat page and the scroller that keeps its place, as ChatController runs it. */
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
  /** Frames go by: a layout pass, then the scroll policy (ChatController::AfterLayout). */
  void Frames(const int n) {
    for (int frame = 0; frame < n; ++frame) {
      AppRuntime::RunUITasks();
      context_->Update();
      if (scroller_) {
        scroller_->ApplyPolicy();
      }
    }
  }
  /** The index of the first transcript row whose bottom is below the viewport's top. */
  int FirstVisibleRow() {
    ui::Element* messages = Id("chat-messages");
    const float viewport_top = BoxOf(messages).top + 64.f; // the header strip runs over the transcript's top 64dp
    ui::ElementList rows;
    messages->GetElementsByClassName(rows, "message-row");
    for (size_t i = 0; i < rows.size(); ++i) {
      if (BoxOf(rows[i]).bottom > viewport_top) {
        return static_cast<int>(i);
      }
    }
    return -1;
  }

  NullRender renderer_;
  bool initialized_ = false;
  ui::Context* context_ = nullptr;
  AssetsLocator locator_;
  ShellHost host_;
  ui::ElementDocument* document_ = nullptr;
  ChatScreenState chat_;
  ChatShellState shell_;
  Clock::time_point now_{};
  std::unique_ptr<ChatTranscriptScroller> scroller_;
  bool messaging_ready_ = true;
  int accepts_ = 0;
  int voice_accepts_ = 0;
  int declines_ = 0;
};

// --- Where the card is -------------------------------------------------------------------------------------------

// The slot has no height until a card is in it, and the card is under the chat's header, above the transcript, with no
// scrim and no centred dialog.
TEST_F(CallRingCardTest, InTheChatPageTheCardSitsUnderTheHeaderAndPushesTheTranscriptDown) {
  Show("chat");
  ui::Element* slot = Id("pane-call-slot-chat");
  ASSERT_NE(slot, nullptr) << "chat_wide.rml has a call slot";
  ui::Element* header = First("chat-header");
  ui::Element* wrap = First("chat-messages-wrap");
  ASSERT_NE(header, nullptr);
  ASSERT_NE(wrap, nullptr);
  const Box header_before = BoxOf(header);
  const float wrap_top_before = BoxOf(wrap).top;
  EXPECT_FLOAT_EQ(BoxOf(slot).H(), 0.f) << "empty: no height";

  StartRing();
  ASSERT_NE(Card(), nullptr);
  EXPECT_EQ(Holder(), "chat");
  const Box card = BoxOf(Card());
  const Box header_after = BoxOf(header);
  EXPECT_FLOAT_EQ(header_after.top, header_before.top) << "the title does not move";
  EXPECT_FLOAT_EQ(header_after.bottom, header_before.bottom);
  EXPECT_GE(card.top, header_after.bottom) << "under the header";
  EXPECT_FLOAT_EQ(card.H(), static_cast<float>(kCallCardHeightDp)) << "the named fixed height";
  EXPECT_GE(BoxOf(wrap).top, card.bottom) << "the transcript starts under the card";
  EXPECT_GT(BoxOf(wrap).top, wrap_top_before) << "and was pushed down by it";
  EXPECT_EQ(Count("shell-scrim"), 0) << "no scrim";
  EXPECT_EQ(Count("shell-call-ring"), 0) << "no centred dialog";
  EXPECT_EQ(Id("shell-call-ring-mount")->GetNumChildren(), 0) << "nothing floats over the window";

  host_.ApplyCallChromeSnapshot(CallChromeSnapshot{}, CallChromeUpdate::Remount);
  Settle();
  EXPECT_EQ(Card(), nullptr);
  EXPECT_FLOAT_EQ(BoxOf(slot).H(), 0.f) << "the ring over: the slot is empty again";
  EXPECT_FLOAT_EQ(BoxOf(wrap).top, wrap_top_before);
}

// Contacts, Settings, the AI page and an empty main pane each have the slot at the top of the page in its flow.
TEST_F(CallRingCardTest, EveryKindOfMainPaneShowsTheCardAtItsTop) {
  struct Case {
    const char* what;
    std::string key;
    NavTab tab;
    const char* holder;
  };
  for (const Case& c : {Case{"contact", "contact_detail", NavTab::Contacts, "contact_detail"},
                        Case{"settings", "settings_detail", NavTab::Me, "settings_detail"},
                        Case{"ai", "home", NavTab::Home, "home"}, Case{"empty", "", NavTab::Sessions, "empty"}}) {
    Show(c.key, c.tab);
    StartRing();
    SCOPED_TRACE(c.what);
    ASSERT_NE(Card(), nullptr);
    EXPECT_EQ(Holder(), c.holder);
    EXPECT_FLOAT_EQ(BoxOf(Card()).H(), static_cast<float>(kCallCardHeightDp));
    if (!c.key.empty()) {
      ui::Element* body = Id(("pane-body-" + c.key).c_str());
      ASSERT_NE(body, nullptr);
      EXPECT_GE(BoxOf(body).top, BoxOf(Card()).bottom) << "the page starts under the card: it was pushed down";
    }
    host_.ApplyCallChromeSnapshot(CallChromeSnapshot{}, CallChromeUpdate::Remount);
    Settle();
    EXPECT_EQ(Card(), nullptr);
  }
}

// A page switch moves the card: the same ring (same state, same tap guard), not a new one.
TEST_F(CallRingCardTest, SwitchingPagesMovesTheSameCardWithoutRestartingTheRing) {
  Show("chat");
  StartRing();
  ASSERT_EQ(Holder(), "chat");
  Later(400);
  Show("settings_detail", NavTab::Me);
  EXPECT_EQ(Holder(), "settings_detail");
  Show("contact_detail", NavTab::Contacts);
  EXPECT_EQ(Holder(), "contact_detail");
  EXPECT_TRUE(host_.State().call_ring.active);
  EXPECT_EQ(std::string(host_.State().call_ring.call_id.c_str()), "c1") << "the ring's state is the one it was";
  Later(250); // 650 ms after the card first showed; 250 after the last move
  EXPECT_FALSE(ShellHostRingCardAccess::Guarded(host_)) << "moving the card did not start its guard again";
}

// --- What it takes and what it leaves ----------------------------------------------------------------------------

// A ring arriving takes nothing of what is being typed: the search box in the header keeps the focus and its text.
TEST_F(CallRingCardTest, ARingKeepsTheFocusAndTheTextOfTheFieldBeingTypedIn) {
  Show("chat");
  ui::Element* input = Id("search-input");
  ASSERT_NE(input, nullptr) << "the header's search box is up";
  input->Focus();
  context_->ProcessTextInput("hello");
  Settle();
  ASSERT_EQ(context_->GetFocusElement(), input);
  const std::string typed = input->GetAttribute<std::string>("value", "");

  StartRing();
  ASSERT_NE(Card(), nullptr);
  EXPECT_EQ(context_->GetFocusElement(), input) << "the card did not take the focus";
  EXPECT_EQ(input->GetAttribute<std::string>("value", ""), typed) << "nor the text";
  Show("chat");
  Later(700);
  Click(Id("call-ring-decline"));
  EXPECT_EQ(declines_, 1);
}

// The keys take no keyboard focus (they can be clicked, never tabbed to or focused by a ring).
TEST_F(CallRingCardTest, TheKeysAreNotKeyboardFocusable) {
  Show("chat");
  StartRing(Ring("c1", /*video=*/true));
  for (const char* id : {"call-ring-decline", "call-ring-voice", "call-ring-accept"}) {
    ui::Element* key = Id(id);
    ASSERT_NE(key, nullptr) << id;
    EXPECT_EQ(key->GetProperty("focus")->ToString(), "none") << id;
  }
  // Nothing in the card is focused as it comes up.
  EXPECT_FALSE(Within(context_->GetFocusElement(), Card()));
}

// --- The tap guard -------------------------------------------------------------------------------------------------

TEST_F(CallRingCardTest, ForSixHundredMillisecondsTheKeysAreDimmedAndIgnoreClicks) {
  Show("chat");
  StartRing();
  ASSERT_NE(Card(), nullptr);
  EXPECT_TRUE(Card()->IsClassSet("call-card--locked")) << "dimmed from the first frame";
  Later(599);
  Click(Id("call-ring-accept"));
  Click(Id("call-ring-decline"));
  EXPECT_EQ(accepts_, 0);
  EXPECT_EQ(declines_, 0) << "a click in the first 600 ms does nothing";
  EXPECT_TRUE(Card()->IsClassSet("call-card--locked"));
  Later(1);
  ShellHostRingCardAccess::Tick(host_);
  Settle();
  EXPECT_FALSE(Card()->IsClassSet("call-card--locked")) << "alive again";
  Click(Id("call-ring-accept"));
  EXPECT_EQ(accepts_, 1);
  Click(Id("call-ring-decline"));
  EXPECT_EQ(declines_, 1);
}

// One guard per ring: a page switch, a layer opening or closing, the card moving to the window's top and back are none of
// them a new ring.
TEST_F(CallRingCardTest, PageSwitchesAndLayersDoNotStartTheGuardAgain) {
  Show("chat");
  StartRing();
  Later(400);
  Show("contact_detail", NavTab::Contacts);
  const int layer = host_.PushLayer({.key = "dialog", .rml_path = "views/dialog.rml"});
  Settle();
  ASSERT_EQ(Holder(), "float");
  host_.CloseLayer(layer);
  Settle();
  ASSERT_EQ(Holder(), "contact_detail");
  Later(250); // 650 ms after it first showed
  ShellHostRingCardAccess::Tick(host_);
  Settle();
  EXPECT_FALSE(Card()->IsClassSet("call-card--locked"));
  Click(Id("call-ring-accept"));
  EXPECT_EQ(accepts_, 1) << "a click 650 ms after the first showing counts, whatever moved since";
}

// A ring is one guard; the next ring is another.
TEST_F(CallRingCardTest, ANewRingGetsItsOwnGuard) {
  Show("chat");
  StartRing();
  Later(700);
  EXPECT_FALSE(ShellHostRingCardAccess::Guarded(host_));
  host_.ApplyCallChromeSnapshot(CallChromeSnapshot{}, CallChromeUpdate::Remount);
  Settle();
  StartRing(Ring("c2"));
  EXPECT_TRUE(ShellHostRingCardAccess::Guarded(host_));
}

// A step moving on, the name or the picture arriving: bound values only. The keys are the same elements, so a press
// before and a release after the change is one click.
TEST_F(CallRingCardTest, TheKeysAreNotRebuiltWhenWhatTheCardSaysChanges) {
  Show("chat");
  StartRing();
  Later(700);
  ShellHostRingCardAccess::Tick(host_);
  Settle();
  ui::Element* accept = Id("call-ring-accept");
  ui::Element* decline = Id("call-ring-decline");
  ASSERT_NE(accept, nullptr);
  const Box b = BoxOf(accept);
  context_->ProcessMouseMove(static_cast<int>((b.left + b.right) / 2), static_cast<int>((b.top + b.bottom) / 2), 0);
  context_->ProcessMouseButtonDown(0, 0);

  CallChromeSnapshot next = Ring();
  next.ring.step2_current = false;
  next.ring.step3_done = true;
  next.ring.phone_title = "Bob Marley";
  next.ring.has_avatar = true;
  next.ring.avatar_src = "icons/bob.png";
  next.ring.caller_label = "Bob Marley";
  next.ring.media_label = "Incoming video call";
  host_.ApplyCallChromeSnapshot(next, CallChromeUpdate::Remount);
  Settle();
  EXPECT_EQ(Id("call-ring-accept"), accept) << "same element after a Remount of changed fields";
  EXPECT_EQ(Id("call-ring-decline"), decline);
  next.ring.step1 = "Video call received";
  host_.ApplyCallChromeSnapshot(next, CallChromeUpdate::DirtyOnly);
  Settle();
  EXPECT_EQ(Id("call-ring-accept"), accept);

  context_->ProcessMouseButtonUp(0, 0);
  Settle();
  EXPECT_EQ(accepts_, 1) << "pressed before the change, released after it: one click";
}

// --- Covered pane tops ---------------------------------------------------------------------------------------------

TEST_F(CallRingCardTest, WhileALayerIsOpenTheCardFloatsAtTheWindowsTopAndComesBackWhenItCloses) {
  Show("chat");
  const int layer = host_.PushLayer({.key = "dialog", .rml_path = "views/dialog.rml"});
  Settle();
  StartRing();
  ASSERT_NE(Card(), nullptr);
  EXPECT_EQ(Holder(), "float");
  EXPECT_EQ(Id("pane-call-ring-chat")->GetNumChildren(), 0) << "the pane's slot has no ring card";
  const Box card = BoxOf(Card());
  EXPECT_LT(card.top, 40.f) << "at the top of the window";
  EXPECT_NEAR((card.left + card.right) / 2, 640.f, 2.f) << "centred";
  EXPECT_LE(card.W(), 740.f) << "limited in width";
  EXPECT_FLOAT_EQ(card.H(), static_cast<float>(kCallCardHeightDp)) << "the same card";
  EXPECT_EQ(Id("shell-call-ring-mount")->GetNumChildren(), 1);
  ui::ElementList scrims;
  Id("shell-call-ring-mount")->GetElementsByClassName(scrims, "shell-scrim");
  EXPECT_TRUE(scrims.empty()) << "no scrim";
  EXPECT_TRUE(Reachable(Id("call-ring-accept"))) << "above the layer: its keys take the click";
  EXPECT_GT(Id("shell-call-ring-mount")->GetProperty<float>("z-index"),
            Id("shell-dialog-mount")->GetProperty<float>("z-index"));

  host_.CloseLayer(layer);
  Settle();
  EXPECT_EQ(Holder(), "chat") << "back in the pane";
  EXPECT_EQ(Id("shell-call-ring-mount")->GetNumChildren(), 0);
  EXPECT_TRUE(host_.State().call_ring.active) << "the ring was never restarted";
}

TEST_F(CallRingCardTest, AnOpenDialogMovesTheCardToTheWindowTopToo) {
  Show("chat");
  StartRing();
  ASSERT_EQ(Holder(), "chat");
  host_.State().dialog.active = true;
  host_.State().dialog.title = "Delete?";
  host_.State().dialog.message = "Sure?";
  host_.RemountDialogChrome();
  Settle();
  EXPECT_EQ(Holder(), "float");
  host_.State().dialog.active = false;
  host_.RemountDialogChrome();
  Settle();
  EXPECT_EQ(Holder(), "chat");
}

TEST_F(CallRingCardTest, WhenTheCallPictureFillsTheWindowARingFloatsOverItAndCanBeAnswered) {
  Show("chat");
  CallChromeSnapshot snapshot = Ring();
  snapshot.in_progress.active = true;
  snapshot.in_progress.call_id = "c0";
  snapshot.in_progress.stage_visible = true;
  host_.ApplyCallChromeSnapshot(snapshot,
                                CallChromeUpdate::Remount); // the call's picture first, then filling the window
  host_.SetCallPicture(CallPicture::FillWindow);
  Settle();
  snapshot.ring.call_id = "c2"; // and a ring over it (a new ring for the card's tap guard)
  StartRing(snapshot);
  ASSERT_NE(Card(), nullptr);
  EXPECT_EQ(Holder(), "float");
  EXPECT_NE(Id("shell-call-chrome-root"), nullptr) << "the full-window call layer is there under it";
  Later(700);
  ShellHostRingCardAccess::Tick(host_);
  Settle();
  EXPECT_TRUE(Reachable(Id("call-ring-accept")));
  Click(Id("call-ring-accept"));
  EXPECT_EQ(accepts_, 1);
}

// The picture preview (z 56) sits over the ring's layer (z 53): a ring closes it, so the card is seen; a preview that
// comes up under a ring moves the card to the window's top.
TEST_F(CallRingCardTest, ARingClosesAPicturePreviewAndASlotCardIsSeen) {
  Show("chat");
  host_.MountOverlayBody(kPhotoPreviewMountId, PhotoPreviewRml());
  Settle();
  ASSERT_GT(Id("shell-photo-mount")->GetNumChildren(), 0);
  StartRing();
  EXPECT_EQ(Id("shell-photo-mount")->GetNumChildren(), 0) << "the preview went on the ring's start";
  EXPECT_EQ(Holder(), "chat");
  EXPECT_TRUE(Reachable(Id("call-ring-decline")));
}

// While a ring is up on the wide layout the in-app picture spinner is not mounted at all (it would sit over the ring's
// card: its mount is above the ring's). The system viewer still opens; the spinner's own clearing is not held back.
TEST_F(CallRingCardTest, APicturePreviewOpenedWhileARingIsUpIsNotMountedAndTheCardStaysReachable) {
  Show("chat");
  StartRing();
  ASSERT_NE(Card(), nullptr);
  host_.MountOverlayBody(kPhotoPreviewMountId, PhotoPreviewRml());
  Settle();
  EXPECT_EQ(Id("shell-photo-mount")->GetNumChildren(), 0) << "no spinner over the ring";
  EXPECT_EQ(Holder(), "chat") << "the card did not have to move";
  Later(700);
  ShellHostRingCardAccess::Tick(host_);
  Settle();
  EXPECT_TRUE(Reachable(Id("call-ring-decline")));
  Click(Id("call-ring-decline"));
  EXPECT_EQ(declines_, 1);
  host_.MountOverlayBody(kPhotoPreviewMountId, {}); // clearing still works
  Settle();
  EXPECT_EQ(Id("shell-photo-mount")->GetNumChildren(), 0);
}

// A notification tap (and a profile reset) closes the layers; the ring is not a layer and stays.
TEST_F(CallRingCardTest, ClosingEveryLayerDoesNotCloseTheCard) {
  Show("chat");
  (void)host_.PushLayer({.key = "dialog", .rml_path = "views/dialog.rml"});
  Settle();
  StartRing();
  ASSERT_EQ(Holder(), "float");
  host_.CloseAllLayers();
  Settle();
  EXPECT_TRUE(host_.State().overlay_stack.empty());
  ASSERT_NE(Card(), nullptr);
  EXPECT_EQ(Holder(), "chat");
  EXPECT_TRUE(host_.State().call_ring.active);
}

// The PIN gate is above every place the card can be: a ring while the launch gate is up shows no card over it.
TEST_F(CallRingCardTest, TheCardsMountsAreBelowThePinGate) {
  Show("chat");
  ASSERT_NE(Id("shell-pin-gate-mount"), nullptr);
  const float gate = Id("shell-pin-gate-mount")->GetProperty<float>("z-index");
  EXPECT_GT(gate, Id("shell-call-ring-mount")->GetProperty<float>("z-index"));
  EXPECT_GT(gate, Id("shell-dialog-mount")->GetProperty<float>("z-index"));
}

// --- The phone is as it was ---------------------------------------------------------------------------------------

TEST_F(CallRingCardTest, OnThePhoneLayoutTheRingIsTheRingPageWithNoCardAndNoGuard) {
  host_.State().layout_mode = LayoutMode::Compact;
  ShellLayout::SyncLayoutModeString(host_.State());
  host_.SelectNavTab(NavTab::Home);
  host_.SyncLayout();
  Settle();
  StartRing();
  EXPECT_EQ(Card(), nullptr);
  EXPECT_NE(Id("call-phone-ring"), nullptr);
  EXPECT_FALSE(ShellHostRingCardAccess::Guarded(host_)) << "the guard is the wide card's";
}

// --- The transcript when the card comes and goes ------------------------------------------------------------------

TEST_F(CallRingCardTest, ATranscriptAtTheBottomStaysAtTheBottomWhenTheCardComesAndGoes) {
  MakeTranscript();
  ui::Element* messages = Id("chat-messages");
  ASSERT_NE(messages, nullptr);
  ASSERT_GT(messages->GetScrollHeight() - messages->GetClientHeight(), 2000.f) << "enough rows to scroll";
  messages->SetScrollTop(messages->GetScrollHeight() - messages->GetClientHeight());
  context_->Update();
  scroller_->OnMessagesScroll();
  Frames(2);

  StartRing();
  Frames(6);
  float max_top = Id("chat-messages")->GetScrollHeight() - Id("chat-messages")->GetClientHeight();
  EXPECT_NEAR(Id("chat-messages")->GetScrollTop(), max_top, 1.f) << "the card appeared: still at the bottom";

  host_.ApplyCallChromeSnapshot(CallChromeSnapshot{}, CallChromeUpdate::Remount);
  Frames(6);
  max_top = Id("chat-messages")->GetScrollHeight() - Id("chat-messages")->GetClientHeight();
  EXPECT_NEAR(Id("chat-messages")->GetScrollTop(), max_top, 1.f) << "the card went: still at the bottom";
}

// Scrolled up, nothing under the card moves: the transcript's scroll position follows the viewport's top edge by the
// card's height (the scroller's re-anchoring), so a message in view stays exactly where it is on the screen while the
// card covers what was above it; when the card goes, the same again.
TEST_F(CallRingCardTest, AScrolledUpTranscriptDoesNotMoveWhenTheCardComesAndGoes) {
  MakeTranscript();
  Id("chat-messages")->SetScrollTop(900.f);
  context_->Update();
  scroller_->OnMessagesScroll();
  Frames(2);
  ASSERT_NEAR(Id("chat-messages")->GetScrollTop(), 900.f, 1.f);
  const int watched = FirstVisibleRow() + 3; // a message well inside the view, not under where the card will be
  ui::ElementList rows;
  Id("chat-messages")->GetElementsByClassName(rows, "message-row");
  ASSERT_GT(static_cast<int>(rows.size()), watched);
  const float before = BoxOf(rows[watched]).top;

  StartRing();
  Frames(6);
  Id("chat-messages")->GetElementsByClassName(rows, "message-row");
  EXPECT_NEAR(BoxOf(rows[watched]).top, before, 1.f) << "the card appeared: the message in view did not move";
  EXPECT_GT(Id("chat-messages")->GetScrollTop(), 900.f) << "it is the scroll position that took the card's height";

  host_.ApplyCallChromeSnapshot(CallChromeSnapshot{}, CallChromeUpdate::Remount);
  Frames(6);
  Id("chat-messages")->GetElementsByClassName(rows, "message-row");
  EXPECT_NEAR(BoxOf(rows[watched]).top, before, 1.f) << "the card went: still where it was";
  EXPECT_NEAR(Id("chat-messages")->GetScrollTop(), 900.f, 1.f);
}

// The one card shows a group, a stranger, a person with a photo or a letter, and a ring over a call, by bound switches.
TEST_F(CallRingCardTest, TheCardShowsAGroupAStrangerAndACallToEndByItsBoundParts) {
  Show("chat");
  auto shown = [this](const char* cls) {
    ui::Element* element = First(cls);
    return element && element->IsVisible(true);
  };
  StartRing();
  EXPECT_FALSE(shown("call-card-avatar--group"));
  EXPECT_FALSE(shown("call-card-avatar--unknown"));
  EXPECT_FALSE(shown("call-card-avatar--photo"));

  CallChromeSnapshot group = Ring();
  group.ring.group = true;
  group.ring.phone_title = "Hikers";
  group.ring.phone_subtitle = "Li started a voice call";
  host_.ApplyCallChromeSnapshot(group, CallChromeUpdate::Remount);
  Settle();
  EXPECT_TRUE(shown("call-card-avatar--group")) << "the group's icon, and its name and inviter in the lines";

  CallChromeSnapshot stranger = Ring();
  stranger.ring.caller_unknown = true;
  host_.ApplyCallChromeSnapshot(stranger, CallChromeUpdate::Remount);
  Settle();
  EXPECT_TRUE(shown("call-card-avatar--unknown")) << "a silhouette for a stranger";
  EXPECT_FALSE(shown("call-card-avatar--group"));

  CallChromeSnapshot photo = Ring();
  photo.ring.has_avatar = true;
  photo.ring.avatar_src = "icons/bob.png";
  host_.ApplyCallChromeSnapshot(photo, CallChromeUpdate::Remount);
  Settle();
  EXPECT_TRUE(shown("call-card-avatar--photo"));

  CallChromeSnapshot conflict = Ring();
  conflict.ring.conflict = true;
  conflict.ring.conflict_hint = "Accepting ends your call with Zhang Wei.";
  host_.ApplyCallChromeSnapshot(conflict, CallChromeUpdate::Remount);
  Settle();
  EXPECT_EQ(Holder(), "chat") << "a ring over a call is the same card in the same place";
  EXPECT_TRUE(Card()->IsVisible(true));
}

// Decline apart from the answers; the answer that matches the call is the right-most and the biggest.
TEST_F(CallRingCardTest, TheKeysRunDeclineThenTheAnswersWithTheMatchingAnswerLastAndBiggest) {
  Show("chat");
  StartRing(Ring("c1", /*video=*/false));
  ui::Element* decline = Id("call-ring-decline");
  ui::Element* accept = Id("call-ring-accept");
  ASSERT_NE(decline, nullptr);
  ASSERT_NE(accept, nullptr);
  EXPECT_LT(BoxOf(decline).right, BoxOf(accept).left) << "voice ring: Decline, then Answer";
  EXPECT_FALSE(Id("call-ring-voice")->IsVisible(true)) << "a voice ring has no voice-only key";
  EXPECT_NEAR(BoxOf(accept).right, BoxOf(Card()).right - 18.f - (68.f - BoxOf(accept).W()) / 2, 2.f)
      << "the answer is the right-most thing in the card";

  StartRing(Ring("c1", /*video=*/true));
  ui::Element* voice = Id("call-ring-voice");
  ASSERT_TRUE(voice->IsVisible(true));
  const Box d = BoxOf(Id("call-ring-decline"));
  const Box v = BoxOf(voice);
  const Box a = BoxOf(Id("call-ring-accept"));
  EXPECT_LT(d.right, v.left) << "video ring: Decline, Voice, Video";
  EXPECT_LT(v.right, a.left);
  EXPECT_GT(a.W(), v.W()) << "the matching answer is the biggest";
  EXPECT_GT(a.W(), d.W());
  EXPECT_GT(v.left - d.right, a.left - v.right) << "more room between Decline and the answers than between them";
}

} // namespace
} // namespace pbr
