#include "lib/ui/ContextMenuHost.h"

#include "foundation/i18n/LocalizationService.h"

#include <ui/base/SystemInterface.h>
#include <ui/core/Core.h>
#include <ui/dom/Context.h>
#include <ui/dom/ElementDocument.h>
#include <ui/paint/RenderInterface.h>
#include <ui/widgets/ElementFormControl.h>
#include <ui/widgets/ElementFormControlTextArea.h>
#include <gtest/gtest.h>

#include <functional>
#include <string>
#include <vector>

// DEV/PLAN-double-click-empty-input-menu.md (Kenneth 2026-11-29): a double click / double tap on an EMPTY text field
// opens the same edit menu a long press (phone) or a right click (desktop) opens; with text in the field the double
// click selects a word as before. Events go in the device's order, split across frames as the app's loop runs them.

namespace pbr {
namespace {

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

// A clock the test moves, a clipboard, and the on-screen keyboard.
class FakeSystem : public ui::SystemInterface {
public:
  double GetElapsedTime() override { return now; }
  void GetClipboardText(ui::String& text) override { text = clipboard; }
  void SetClipboardText(const ui::String& text) override { clipboard = text; }
  void ActivateKeyboard(ui::Vector2f, float, ui::KeyboardType) override { keyboard_up = true; }
  void DeactivateKeyboard() override { keyboard_up = false; }
  double now = 100.0;
  std::string clipboard = "pasted words";
  bool keyboard_up = false;
};

// The host keeps its providers for the whole process: these point at the running test's state, or nowhere.
std::function<std::vector<ContextMenuAction>(const ContextMenuRequest&)>* g_item_actions = nullptr;
int g_collects = 0;

class Counter : public ui::EventListener {
public:
  void ProcessEvent(ui::Event&) override { ++count; }
  int count = 0;
};

class ContextMenuDoubleClickTest : public testing::Test {
protected:
  void SetUp() override {
    ui::SetRenderInterface(&renderer_);
    ui::SetSystemInterface(&system_);
    initialized_ = ui::Initialise();
    ASSERT_TRUE(initialized_);
    // Real glyphs: a word can only be selected in text that has them.
    ASSERT_TRUE(
        ui::LoadFontFace(std::string(PP_BROWSER_ASSETS_DIR) + "/fonts/Inter-Regular.ttf", /*fallback_face=*/true));
    context_ = ui::CreateContext("context-menu-double-click-test", {400, 800});
    ASSERT_NE(context_, nullptr);
    document_ = context_->LoadDocumentFromMemory(
        "<rml><head><style>body { display: block; width: 400px; height: 800px; margin: 0; font-family: Inter; "
        "font-size: 16px; } div { display: block; } "
        "textarea, input { position: absolute; left: 0; width: 300px; height: 40px; } "
        "#msg { position: absolute; top: 20px; left: 0; width: 400px; height: 40px; } "
        "#draft { top: 100px; } #filled { top: 160px; } #space { top: 220px; } #pin { top: 280px; } "
        "#disabled { top: 340px; } #readonly { top: 400px; } #ask-ai-input { top: 460px; } #plain { top: 520px; } "
        "#check { top: 580px; } "
        "#modal { position: fixed; top: 0; left: 0; right: 0; bottom: 0; } "
        "button { display: block; width: 80px; height: 40px; } "
        ".context-menu-layer { position: fixed; top: 0; left: 0; right: 0; bottom: 0; } "
        ".context-menu-scrim { position: absolute; top: 0; left: 0; right: 0; bottom: 0; } "
        ".context-menu-panel { position: absolute; display: flex; flex-direction: row; } "
        ".context-menu-sheet { position: absolute; }</style></head>"
        "<body><div id='msg' message-id='m1'>hello</div>"
        "<textarea id='draft'></textarea>"
        "<textarea id='filled'>hello world</textarea>"
        "<input id='space' type='text' value=' '/>"
        "<input id='pin' type='password'/>"
        "<input id='disabled' type='text' disabled/>"
        "<input id='readonly' type='text' readonly/>"
        "<textarea id='ask-ai-input'></textarea>"
        "<input id='plain' type='text'/>"
        "<input id='check' type='checkbox'/>"
        "</body></rml>");
    ASSERT_NE(document_, nullptr);
    document_->Show();
    context_->Update();
    draft_ = document_->GetElementById("draft");
    ASSERT_NE(draft_, nullptr);

    ContextMenuHost& host = ContextMenuHost::Instance();
    host.Install(context_);
    host.SetCompactLayout(false);
    static const bool registered = [] {
      ContextMenuHost::Instance().RegisterProvider([](const ContextMenuRequest& request) {
        ++g_collects;
        return g_item_actions ? (*g_item_actions)(request) : std::vector<ContextMenuAction>{};
      });
      return true;
    }();
    (void)registered;
    g_collects = 0;
  }

  void TearDown() override {
    g_item_actions = nullptr;
    ContextMenuHost& host = ContextMenuHost::Instance();
    host.Dismiss();
    host.SetAnchorResolver(nullptr);
    host.SetTextMenuOverride(nullptr);
    host.SetCompactLayout(false);
    host.SetBottomInsetDp(0);
    host.Install(nullptr);
    if (context_) {
      ui::RemoveContext("context-menu-double-click-test");
    }
    if (initialized_) {
      ui::Shutdown();
    }
    ui::SetSystemInterface(nullptr);
    ui::SetRenderInterface(nullptr);
  }

  /** One UI turn in the app's order (Application's loop): the menu host first, then the context. */
  void Frame(const double seconds = 1.0 / 60.0) {
    system_.now += seconds;
    ContextMenuHost::Instance().Update();
    context_->Update();
  }

  ui::Element* El(const char* id) { return document_->GetElementById(id); }

  static ui::Vector2i Centre(ui::Element* element) {
    const ui::Vector2f at = element->GetAbsoluteOffset(ui::BoxArea::Border);
    const ui::Vector2f size = element->GetBox().GetSize(ui::BoxArea::Border);
    return {static_cast<int>(at.x + size.x / 2.f), static_cast<int>(at.y + size.y / 2.f)};
  }

  // Mouse: press, release (with its click), a frame, then the second press, on which the engine sends the double click.
  void MouseFirstClick(ui::Element* element) {
    const ui::Vector2i at = Centre(element);
    context_->ProcessMouseMove(at.x, at.y, 0);
    context_->ProcessMouseButtonDown(0, 0);
    context_->ProcessMouseButtonUp(0, 0);
    Frame();
  }
  void MouseSecondPress() {
    context_->ProcessMouseButtonDown(0, 0);
    Frame();
  }
  void MouseRelease() {
    context_->ProcessMouseButtonUp(0, 0);
    Frame();
    Frame();
  }
  void MouseDoubleClick(ui::Element* element) {
    MouseFirstClick(element);
    MouseSecondPress();
    MouseRelease();
  }
  void MouseTap(ui::Element* element) {
    const ui::Vector2i at = Centre(element);
    context_->ProcessMouseMove(at.x, at.y, 0);
    context_->ProcessMouseButtonDown(0, 0);
    context_->ProcessMouseButtonUp(0, 0);
    Frame();
  }

  // Touch: the same order with a finger (the app maps finger events to ProcessTouch*).
  ui::TouchList Finger(ui::Element* element) {
    const ui::Vector2i at = Centre(element);
    return ui::TouchList{ui::Touch{1, {static_cast<float>(at.x), static_cast<float>(at.y)}}};
  }
  void TouchDoubleTap(ui::Element* element) {
    const ui::TouchList finger = Finger(element);
    context_->ProcessTouchStart(finger, 0);
    context_->ProcessTouchEnd(finger, 0);
    Frame();
    context_->ProcessTouchStart(finger, 0);
    Frame();
    context_->ProcessTouchEnd(finger, 0);
    Frame();
    Frame();
  }
  void TouchTap(ui::Element* element) {
    const ui::TouchList finger = Finger(element);
    context_->ProcessTouchStart(finger, 0);
    Frame();
    context_->ProcessTouchEnd(finger, 0);
  }

  /** One finger tap at a point, a frame while it is down and one after it lifts. */
  void TapAt(ui::Vector2i at) {
    const ui::TouchList finger{ui::Touch{1, {static_cast<float>(at.x), static_cast<float>(at.y)}}};
    context_->ProcessTouchStart(finger, 0);
    Frame();
    context_->ProcessTouchEnd(finger, 0);
    Frame();
  }

  /** Two taps on `field`, 40 dp apart (far past the engine's 3 dp double-click distance), then a frame. */
  void TapTwiceApart(ui::Element* field) {
    const ui::Vector2i centre = Centre(field);
    TapAt({centre.x - 20, centre.y});
    TapAt({centre.x + 20, centre.y});
    Frame();
  }

  const ContextMenuHost::DoubleClickTrace& Trace() const { return ContextMenuHost::Instance().GetDoubleClickTrace(); }

  /** A negative test's control: the same double click on an eligible twin opens the menu, so the feature is there.
   * Then the menu goes and the double-click window passes. */
  void ExpectTwinOpensThenSettle(ui::Element* twin) {
    MouseDoubleClick(twin);
    EXPECT_TRUE(ContextMenuHost::Instance().IsOpen()) << "control: the eligible twin opens the menu";
    ContextMenuHost::Instance().Dismiss();
    Frame(1.0);
  }

  /** The touch control: two taps 40 dp apart on an eligible twin open the menu; then it goes and the window passes. */
  void ExpectTwinTapsOpenThenSettle(ui::Element* twin) {
    TapTwiceApart(twin);
    EXPECT_TRUE(ContextMenuHost::Instance().IsOpen()) << "control: taps on the eligible twin open the menu";
    ContextMenuHost::Instance().Dismiss();
    Frame(1.0);
  }

  /** An empty textarea from 300px down, 1000px tall, last in the document (over the fixture's other fields). */
  ui::Element* AppendTallField() {
    ui::ElementPtr field = document_->CreateElement("textarea");
    field->SetAttribute("id", "tall");
    field->SetProperty("top", "300px");
    field->SetProperty("height", "1000px");
    ui::Element* tall = document_->AppendChild(std::move(field));
    document_->UpdateDocument();
    return tall;
  }

  std::string LastDrop() const { return ContextMenuHost::Instance().GetDoubleClickTrace().last_drop; }

  void RightClick(ui::Element* element) {
    const ui::Vector2i at = Centre(element);
    ASSERT_TRUE(ContextMenuHost::Instance().OnContextPointer(context_, at.x, at.y));
    Frame();
  }

  /** The phone: the field already has the focus (its keyboard is up), so a second tap lands where the first did. */
  void PhoneTyping(ui::Element* field) {
    ContextMenuHost::Instance().SetCompactLayout(true);
    ASSERT_TRUE(field->Focus());
    Frame();
    ASSERT_EQ(context_->GetFocusElement(), field);
  }

  ui::Element* Layer() { return document_->GetElementById("context-menu-layer"); }

  int LayerCount() {
    ui::ElementList layers;
    document_->GetElementsByClassName(layers, "context-menu-layer");
    return static_cast<int>(layers.size());
  }

  /** The labels of the open menu's rows, in order: Tr(key), the key itself or its text once another test in this program has loaded the locale files. */
  std::vector<std::string> MenuLabels() {
    std::vector<std::string> labels;
    ui::Element* layer = Layer();
    if (!layer) {
      return labels;
    }
    ui::ElementList items;
    layer->GetElementsByClassName(items, "context-menu-item");
    for (ui::Element* item : items) {
      ui::ElementList spans;
      item->GetElementsByClassName(spans, "context-menu-item-label");
      labels.push_back(spans.empty() ? std::string() : std::string(spans[0]->GetInnerRML().c_str()));
    }
    return labels;
  }

  ui::Element* MenuItem(const std::string& label) {
    ui::Element* layer = Layer();
    if (!layer) {
      return nullptr;
    }
    ui::ElementList items;
    layer->GetElementsByClassName(items, "context-menu-item");
    for (ui::Element* item : items) {
      ui::ElementList spans;
      item->GetElementsByClassName(spans, "context-menu-item-label");
      if (!spans.empty() && std::string(spans[0]->GetInnerRML().c_str()) == label) {
        return item;
      }
    }
    return nullptr;
  }

  static std::string ValueOf(ui::Element* field) {
    auto* control = ui_dynamic_cast<ui::ElementFormControl*>(field);
    return control ? std::string(control->GetValue().c_str()) : std::string();
  }

  NullRender renderer_;
  FakeSystem system_;
  bool initialized_ = false;
  ui::Context* context_ = nullptr;
  ui::ElementDocument* document_ = nullptr;
  ui::Element* draft_ = nullptr;
};

ContextMenuHost& Host() {
  return ContextMenuHost::Instance();
}

// 1
TEST_F(ContextMenuDoubleClickTest, ADesktopDoubleClickOnAnEmptyFieldOpensTheRightClickMenu) {
  MouseDoubleClick(draft_);
  ASSERT_TRUE(Host().IsOpen());
  ASSERT_NE(Layer(), nullptr);
  EXPECT_TRUE(Layer()->IsClassSet("context-menu-layer--bar")) << "a text field's menu is the row above the field";
  const std::vector<std::string> by_double_click = MenuLabels();
  EXPECT_EQ(by_double_click, (std::vector<std::string>{Tr("common.paste"), Tr("common.select_all")}));

  Host().Dismiss();
  RightClick(draft_);
  ASSERT_TRUE(Host().IsOpen());
  EXPECT_EQ(MenuLabels(), by_double_click);
}

// 2
TEST_F(ContextMenuDoubleClickTest, ATouchDoubleTapOnAFocusedEmptyFieldOpensThePhoneMenu) {
  PhoneTyping(draft_);
  TouchDoubleTap(draft_);
  ASSERT_TRUE(Host().IsOpen());
  EXPECT_EQ(MenuLabels(), (std::vector<std::string>{Tr("common.paste"), Tr("common.select"), Tr("common.select_all")}))
      << "the phone's two-step menu: the request was a touch";
  EXPECT_EQ(context_->GetFocusElement(), draft_);
  EXPECT_TRUE(system_.keyboard_up);
}

TEST_F(ContextMenuDoubleClickTest, ADoubleTapOnAnUnfocusedEmptyFieldKeepsTheFocusThroughTheMenuAndPaste) {
  Host().SetCompactLayout(true);
  ASSERT_NE(context_->GetFocusElement(), draft_);
  TouchDoubleTap(draft_); // its first tap gives the field the focus
  ASSERT_TRUE(Host().IsOpen());
  EXPECT_EQ(MenuLabels(), (std::vector<std::string>{Tr("common.paste"), Tr("common.select"), Tr("common.select_all")}));
  EXPECT_EQ(context_->GetFocusElement(), draft_);
  for (int i = 0; i < 3; ++i) {
    Frame();
  }
  EXPECT_EQ(context_->GetFocusElement(), draft_);
  ui::Element* paste = MenuItem(Tr("common.paste"));
  ASSERT_NE(paste, nullptr);
  TouchTap(paste);
  Frame();
  Frame();
  EXPECT_FALSE(Host().IsOpen());
  EXPECT_EQ(ValueOf(draft_), "pasted words");
  EXPECT_EQ(context_->GetFocusElement(), draft_);
  EXPECT_TRUE(system_.keyboard_up);
}

// 3
TEST_F(ContextMenuDoubleClickTest, ADoubleClickOnAFieldWithTextSelectsAWordAndOpensNoMenu) {
  ExpectTwinOpensThenSettle(draft_);
  ui::Element* filled = El("filled");
  MouseDoubleClick(filled);
  EXPECT_FALSE(Host().IsOpen());
  EXPECT_FALSE(Host().HasPendingDoubleClick());
  int start = 0;
  int end = 0;
  ui::String selected;
  auto* textarea = ui_dynamic_cast<ui::ElementFormControlTextArea*>(filled);
  ASSERT_NE(textarea, nullptr);
  textarea->GetSelection(&start, &end, &selected);
  EXPECT_FALSE(selected.empty()) << "the engine selected a word as before";
  EXPECT_EQ(ValueOf(filled), "hello world");
}

TEST_F(ContextMenuDoubleClickTest, ADoubleClickOnAFieldHoldingOnlyASpaceOpensNoMenu) {
  ExpectTwinOpensThenSettle(El("plain"));
  MouseDoubleClick(El("space"));
  EXPECT_FALSE(Host().IsOpen());
  EXPECT_FALSE(Host().HasPendingDoubleClick());
}

// 4
TEST_F(ContextMenuDoubleClickTest, TheMenuStaysOpenAfterTheGestureEndsUntilTheScrimIsTapped) {
  MouseDoubleClick(draft_);
  ASSERT_TRUE(Host().IsOpen());
  EXPECT_EQ(context_->GetFocusElement(), draft_);
  for (int i = 0; i < 5; ++i) {
    Frame();
    EXPECT_TRUE(Host().IsOpen()) << "frame " << i;
  }
  EXPECT_EQ(context_->GetFocusElement(), draft_);

  // A tap on the scrim, away from the row: that closes it.
  context_->ProcessMouseMove(390, 790, 0);
  context_->ProcessMouseButtonDown(0, 0);
  context_->ProcessMouseButtonUp(0, 0);
  Frame();
  EXPECT_FALSE(Host().IsOpen());
}

TEST_F(ContextMenuDoubleClickTest, ATouchMenuStaysOpenAfterTheFingerLifts) {
  PhoneTyping(draft_);
  TouchDoubleTap(draft_);
  ASSERT_TRUE(Host().IsOpen());
  for (int i = 0; i < 5; ++i) {
    Frame();
    EXPECT_TRUE(Host().IsOpen()) << "frame " << i;
  }
  EXPECT_EQ(context_->GetFocusElement(), draft_);
}

// 5
TEST_F(ContextMenuDoubleClickTest, AFieldFilledBeforeTheReleaseOpensNoMenu) {
  MouseFirstClick(draft_);
  MouseSecondPress();
  ASSERT_TRUE(Host().HasPendingDoubleClick());
  ASSERT_FALSE(Host().IsOpen()) << "nothing opens before the release";
  ui_dynamic_cast<ui::ElementFormControl*>(draft_)->SetValue("x");
  MouseRelease();
  EXPECT_FALSE(Host().IsOpen());
  EXPECT_FALSE(Host().HasPendingDoubleClick());
  EXPECT_EQ(LastDrop(), "field no longer empty or no longer eligible");
}

TEST_F(ContextMenuDoubleClickTest, AFieldRemovedBeforeTheReleaseOpensNoMenuAndDoesNotCrash) {
  MouseFirstClick(draft_);
  MouseSecondPress();
  ASSERT_TRUE(Host().HasPendingDoubleClick());
  {
    ui::ElementPtr removed = draft_->GetParentNode()->RemoveChild(draft_);
  }
  draft_ = nullptr;
  MouseRelease();
  EXPECT_FALSE(Host().IsOpen());
  EXPECT_FALSE(Host().HasPendingDoubleClick());
  EXPECT_EQ(LastDrop(), "field gone");
}

// 6
TEST_F(ContextMenuDoubleClickTest, AMenuOpenedDuringTheGestureGetsNoSecondMenuOnTop) {
  MouseFirstClick(draft_);
  MouseSecondPress();
  ASSERT_TRUE(Host().HasPendingDoubleClick());
  ContextMenuAction noop;
  noop.id = "noop";
  noop.label = "Noop";
  noop.run = [] {};
  Host().ShowActions({10, 10}, {noop});
  ASSERT_TRUE(Host().IsOpen());
  MouseRelease();
  EXPECT_FALSE(Host().HasPendingDoubleClick());
  EXPECT_EQ(LastDrop(), "another menu is up");
  EXPECT_LE(LayerCount(), 1);
  if (ui::Element* layer = Layer()) {
    EXPECT_FALSE(layer->IsClassSet("context-menu-layer--bar")) << "the text menu opened over the other one";
  }
}

TEST_F(ContextMenuDoubleClickTest, ALayerThatCoversTheFieldBeforeTheReleaseGetsNoMenu) {
  MouseFirstClick(draft_);
  MouseSecondPress();
  ASSERT_TRUE(Host().HasPendingDoubleClick());
  ui::ElementPtr modal = document_->CreateElement("div");
  modal->SetAttribute("id", "modal");
  document_->AppendChild(std::move(modal));
  document_->UpdateDocument();
  MouseRelease();
  EXPECT_FALSE(Host().IsOpen());
  EXPECT_FALSE(Host().HasPendingDoubleClick());
  EXPECT_EQ(LastDrop(), "field covered by another layer") << "dropped for another reason than the cover";
  EXPECT_EQ(context_->GetFocusElement(), draft_);
}

TEST_F(ContextMenuDoubleClickTest, AFocusMovedOffTheFieldBeforeTheReleaseOpensNoMenu) {
  MouseFirstClick(draft_);
  MouseSecondPress();
  ASSERT_TRUE(Host().HasPendingDoubleClick());
  ASSERT_TRUE(El("plain")->Focus());
  MouseRelease();
  EXPECT_FALSE(Host().IsOpen());
  EXPECT_FALSE(Host().HasPendingDoubleClick());
  EXPECT_EQ(LastDrop(), "focus moved off the field");
}

TEST_F(ContextMenuDoubleClickTest, ARequestWithNoReleaseWithinASecondIsDroppedAndALateReleaseOpensNothing) {
  MouseFirstClick(draft_);
  MouseSecondPress();
  ASSERT_TRUE(Host().HasPendingDoubleClick());
  Frame(0.9);
  EXPECT_TRUE(Host().HasPendingDoubleClick()) << "still within the second";
  Frame(0.2);
  EXPECT_FALSE(Host().HasPendingDoubleClick());
  EXPECT_EQ(LastDrop(), "no release in time");
  MouseRelease();
  EXPECT_FALSE(Host().IsOpen());
}

TEST_F(ContextMenuDoubleClickTest, ASecondaryButtonReleaseDoesNotEndTheDoubleClickPress) {
  MouseFirstClick(draft_);
  MouseSecondPress();
  ASSERT_TRUE(Host().HasPendingDoubleClick());
  context_->ProcessMouseButtonDown(1, 0);
  context_->ProcessMouseButtonUp(1, 0);
  Frame();
  Frame();
  EXPECT_FALSE(Host().IsOpen()) << "the primary button is still down";
  EXPECT_TRUE(Host().HasPendingDoubleClick());
  MouseRelease();
  EXPECT_TRUE(Host().IsOpen());
}

TEST_F(ContextMenuDoubleClickTest, InstallingTwiceStillHearsOneDoubleClickAndOpensOneMenu) {
  Host().Install(context_);
  Host().Install(context_);
  const int seen = Host().GetDoubleClickTrace().seen;
  MouseDoubleClick(draft_);
  EXPECT_EQ(Host().GetDoubleClickTrace().seen, seen + 1);
  ASSERT_TRUE(Host().IsOpen());
  EXPECT_EQ(LayerCount(), 1);
  EXPECT_EQ(g_collects, 1) << "one menu built";
}

TEST_F(ContextMenuDoubleClickTest, AThirdClickRightAfterTheDoubleClickOpensNoSecondMenu) {
  MouseDoubleClick(draft_);
  ASSERT_TRUE(Host().IsOpen());
  const int seen = Host().GetDoubleClickTrace().seen;
  // The third press, still inside the double-click window and on the same spot.
  context_->ProcessMouseButtonDown(0, 0);
  context_->ProcessMouseButtonUp(0, 0);
  Frame();
  Frame();
  EXPECT_EQ(Host().GetDoubleClickTrace().seen, seen) << "a third click is no double click";
  EXPECT_FALSE(Host().HasPendingDoubleClick());
  EXPECT_LE(LayerCount(), 1);
  // It lands on the menu's scrim (the row sits clear of the field), which closes the menu like any tap outside it.
  EXPECT_FALSE(Host().IsOpen());
  EXPECT_EQ(context_->GetFocusElement(), draft_);
}

// 7
TEST_F(ContextMenuDoubleClickTest, PasteFromTheDoubleTapMenuPutsTheClipboardTextInTheField) {
  PhoneTyping(draft_);
  TouchDoubleTap(draft_);
  ASSERT_TRUE(Host().IsOpen());
  ui::Element* paste = MenuItem(Tr("common.paste"));
  ASSERT_NE(paste, nullptr);
  TouchTap(paste);
  Frame();
  Frame();
  EXPECT_FALSE(Host().IsOpen());
  EXPECT_EQ(ValueOf(draft_), "pasted words");
  EXPECT_EQ(context_->GetFocusElement(), draft_);
  EXPECT_TRUE(system_.keyboard_up);
}

TEST_F(ContextMenuDoubleClickTest, PasteFromTheDoubleClickMenuPutsTheClipboardTextInTheField) {
  MouseDoubleClick(draft_);
  ASSERT_TRUE(Host().IsOpen());
  ui::Element* paste = MenuItem(Tr("common.paste"));
  ASSERT_NE(paste, nullptr);
  MouseTap(paste);
  Frame();
  EXPECT_FALSE(Host().IsOpen());
  EXPECT_EQ(ValueOf(draft_), "pasted words");
  EXPECT_EQ(context_->GetFocusElement(), draft_);
}

// 8
TEST_F(ContextMenuDoubleClickTest, ADoubleClickEventWithoutAClickCountOpensNothing) {
  PhoneTyping(draft_);
  draft_->DispatchEvent(ui::EventId::Dblclick, ui::Dictionary()); // what the menu's Select sends
  EXPECT_FALSE(Host().HasPendingDoubleClick());
  for (int i = 0; i < 3; ++i) {
    Frame();
  }
  EXPECT_FALSE(Host().IsOpen());
}

TEST_F(ContextMenuDoubleClickTest, SelectInTheEmptyFieldMenuOnlyReopensTheMenuOnce) {
  PhoneTyping(draft_);
  TouchDoubleTap(draft_);
  ASSERT_TRUE(Host().IsOpen());
  const int opened = g_collects;
  ui::Element* select = MenuItem(Tr("common.select"));
  ASSERT_NE(select, nullptr);
  TouchTap(select);
  EXPECT_FALSE(Host().HasPendingDoubleClick()) << "Select's own double click was taken for the user's";
  for (int i = 0; i < 4; ++i) {
    Frame();
  }
  EXPECT_FALSE(Host().HasPendingDoubleClick());
  EXPECT_EQ(g_collects, opened + 1) << "only Select's own reopen, nothing from the double-click path";
  EXPECT_EQ(LayerCount(), 1);
}

namespace {
// Answers Select's parameter-less double click with one that carries a click count, while it is still dispatching.
class Redispatcher : public ui::EventListener {
public:
  void ProcessEvent(ui::Event& event) override {
    if (event.GetParameter<int>("click_count", 0) != 0) {
      return;
    }
    ++redispatched;
    ui::Dictionary parameters;
    parameters["click_count"] = 2;
    parameters["mouse_x"] = 150;
    parameters["mouse_y"] = 120;
    event.GetTargetElement()->DispatchEvent(ui::EventId::Dblclick, parameters);
    // Read at once: Select reopens its own menu next frame, and that alone would drop a request taken by mistake.
    pending_after = ContextMenuHost::Instance().HasPendingDoubleClick();
  }
  int redispatched = 0;
  bool pending_after = false;
};
} // namespace

TEST_F(ContextMenuDoubleClickTest, SelectsOwnDoubleClickIsIgnoredEvenWithAClickCount) {
  PhoneTyping(draft_);
  TouchDoubleTap(draft_);
  ASSERT_TRUE(Host().IsOpen());
  ui::Element* select = MenuItem(Tr("common.select"));
  ASSERT_NE(select, nullptr);
  Redispatcher redispatcher;
  draft_->AddEventListener(ui::EventId::Dblclick, &redispatcher);
  TouchTap(select);
  draft_->RemoveEventListener(ui::EventId::Dblclick, &redispatcher); // before any check: it lives on this stack
  EXPECT_EQ(redispatcher.redispatched, 1);
  EXPECT_FALSE(redispatcher.pending_after) << "selecting_word_ let a double click through";
  EXPECT_FALSE(Host().HasPendingDoubleClick());
}

// 9
TEST_F(ContextMenuDoubleClickTest, APasswordFieldGetsNoDoubleClickMenuButKeepsItsRightClickMenu) {
  ExpectTwinOpensThenSettle(El("plain"));
  ui::Element* pin = El("pin");
  MouseDoubleClick(pin);
  EXPECT_FALSE(Host().IsOpen());
  EXPECT_FALSE(Host().HasPendingDoubleClick());
  EXPECT_EQ(context_->GetFocusElement(), pin);

  RightClick(pin);
  EXPECT_TRUE(Host().IsOpen()) << "the right click menu on a password field is as it was";
}

// 10
TEST_F(ContextMenuDoubleClickTest, ADisabledOrReadOnlyFieldGetsNoDoubleClickMenu) {
  ExpectTwinOpensThenSettle(El("plain"));
  MouseDoubleClick(El("disabled"));
  EXPECT_FALSE(Host().IsOpen());
  EXPECT_FALSE(Host().HasPendingDoubleClick());
  MouseDoubleClick(El("readonly"));
  EXPECT_FALSE(Host().IsOpen());
  EXPECT_FALSE(Host().HasPendingDoubleClick());
}

TEST_F(ContextMenuDoubleClickTest, ANonTextInputTypeGetsNoDoubleClickMenu) {
  ExpectTwinOpensThenSettle(El("plain"));
  MouseDoubleClick(El("check"));
  EXPECT_FALSE(Host().IsOpen());
  EXPECT_FALSE(Host().HasPendingDoubleClick());
}

// 11
TEST_F(ContextMenuDoubleClickTest, AComposingFieldGetsNoDoubleClickMenu) {
  ExpectTwinOpensThenSettle(draft_); // the same field, not composing
  MouseFirstClick(draft_);
  draft_->SetPseudoClass("composing", true);
  MouseSecondPress();
  MouseRelease();
  EXPECT_FALSE(Host().IsOpen());
  EXPECT_FALSE(Host().HasPendingDoubleClick());
}

// 12
TEST_F(ContextMenuDoubleClickTest, TheAskAiFieldsDoubleClickMenuMatchesItsRightClickMenu) {
  Host().SetTextMenuOverride([](const ContextMenuRequest&) -> std::optional<std::vector<ContextMenuAction>> {
    std::vector<ContextMenuAction> actions;
    actions.push_back({"mine", "Mine", nullptr, [] {}});
    return actions;
  });
  ui::Element* field = El("ask-ai-input");
  MouseDoubleClick(field);
  ASSERT_TRUE(Host().IsOpen());
  const std::vector<std::string> by_double_click = MenuLabels();
  EXPECT_FALSE(by_double_click.empty());
  Host().Dismiss();
  RightClick(field);
  ASSERT_TRUE(Host().IsOpen());
  EXPECT_EQ(MenuLabels(), by_double_click);
}

// Touch double tap matched by field (iPhone / iPad 2026-12-01: "the menu only comes out now and then"): the engine wants
// the second touch within 3 dp of the first, and a first tap that brings the keyboard up moves the field.

// T1
TEST_F(ContextMenuDoubleClickTest, TwoTapsFarApartOnTheSameFocusedEmptyFieldOpenThePhoneMenuOnce) {
  PhoneTyping(draft_);
  const int opened = Trace().opened;
  TapTwiceApart(draft_);
  ASSERT_TRUE(Host().IsOpen());
  EXPECT_EQ(MenuLabels(), (std::vector<std::string>{Tr("common.paste"), Tr("common.select"), Tr("common.select_all")}));
  EXPECT_EQ(Trace().last_via, "taps");
  for (int i = 0; i < 3; ++i) {
    Frame();
  }
  EXPECT_EQ(Trace().opened, opened + 1);
  EXPECT_EQ(LayerCount(), 1);
}

// T2
TEST_F(ContextMenuDoubleClickTest, TheFieldMovedByTheKeyboardBetweenTheTapsStillOpensTheMenu) {
  Host().SetCompactLayout(true);
  ASSERT_NE(context_->GetFocusElement(), draft_);
  TapAt(Centre(draft_));
  ASSERT_EQ(context_->GetFocusElement(), draft_) << "the first tap focuses the field";
  // The keyboard came up and lifted the composer: the field moved far from the first tap (to a free spot here).
  draft_->SetProperty("top", "680px");
  document_->UpdateDocument();
  TapAt(Centre(draft_));
  Frame();
  ASSERT_TRUE(Host().IsOpen());
  EXPECT_EQ(Trace().last_via, "taps");
  EXPECT_EQ(context_->GetFocusElement(), draft_);
}

// T3
TEST_F(ContextMenuDoubleClickTest, ASecondTapAfterTheDoubleClickTimeOpensNothing) {
  PhoneTyping(draft_);
  const ui::Vector2i centre = Centre(draft_);
  TapAt({centre.x - 20, centre.y});
  Frame(0.6);
  TapAt({centre.x + 20, centre.y});
  Frame();
  Frame();
  EXPECT_FALSE(Host().IsOpen());
  EXPECT_FALSE(Host().HasPendingDoubleClick());
}

// T4
TEST_F(ContextMenuDoubleClickTest, TwoTapsOnTheSameSpotOpenOneMenuThroughTheEngineOnly) {
  PhoneTyping(draft_);
  const int opened = Trace().opened;
  TouchDoubleTap(draft_); // within 3 dp: the engine's own dblclick fires too
  ASSERT_TRUE(Host().IsOpen());
  for (int i = 0; i < 3; ++i) {
    Frame();
  }
  EXPECT_EQ(Trace().opened, opened + 1) << "one opened line";
  EXPECT_EQ(Trace().last_via, "engine");
  EXPECT_EQ(LayerCount(), 1);
  EXPECT_FALSE(Host().HasPendingDoubleClick());
}

// T5
TEST_F(ContextMenuDoubleClickTest, TapsOnTwoDifferentFieldsOpenNothing) {
  PhoneTyping(draft_);
  TapAt(Centre(draft_));
  TapAt(Centre(El("ask-ai-input")));
  Frame();
  EXPECT_FALSE(Host().IsOpen());
  EXPECT_FALSE(Host().HasPendingDoubleClick());
}

TEST_F(ContextMenuDoubleClickTest, ATapOnTheFieldThenElsewhereOpensNothing) {
  PhoneTyping(draft_);
  TapAt(Centre(draft_));
  TapAt(Centre(El("msg")));
  TapAt(Centre(draft_)); // the press elsewhere broke the pair
  Frame();
  EXPECT_FALSE(Host().IsOpen());
  EXPECT_FALSE(Host().HasPendingDoubleClick());
}

// T6
TEST_F(ContextMenuDoubleClickTest, TapsOnAFieldWithTextOpenNoMenuAndAnEngineDoubleTapStillSelectsAWord) {
  ExpectTwinTapsOpenThenSettle(draft_);
  ui::Element* filled = El("filled");
  TapTwiceApart(filled);
  EXPECT_FALSE(Host().IsOpen());
  EXPECT_FALSE(Host().HasPendingDoubleClick());
  Frame(1.0);
  TouchDoubleTap(filled);
  EXPECT_FALSE(Host().IsOpen());
  int start = 0;
  int end = 0;
  ui::String selected;
  auto* textarea = ui_dynamic_cast<ui::ElementFormControlTextArea*>(filled);
  ASSERT_NE(textarea, nullptr);
  textarea->GetSelection(&start, &end, &selected);
  EXPECT_FALSE(selected.empty()) << "the engine's double tap selected a word as before";
  EXPECT_EQ(ValueOf(filled), "hello world");
}

// T7
TEST_F(ContextMenuDoubleClickTest, TapsOnPasswordDisabledReadOnlyNonTextOrComposingFieldsOpenNothing) {
  ExpectTwinTapsOpenThenSettle(El("plain"));
  for (const char* id : {"pin", "disabled", "readonly", "check"}) {
    TapTwiceApart(El(id));
    EXPECT_FALSE(Host().IsOpen()) << id;
    EXPECT_FALSE(Host().HasPendingDoubleClick()) << id;
    Host().Dismiss();
    Frame(1.0);
  }
  ExpectTwinTapsOpenThenSettle(draft_); // the same field, not composing
  const ui::Vector2i centre = Centre(draft_);
  TapAt({centre.x - 20, centre.y});
  draft_->SetPseudoClass("composing", true);
  TapAt({centre.x + 20, centre.y});
  Frame();
  EXPECT_FALSE(Host().IsOpen());
  EXPECT_FALSE(Host().HasPendingDoubleClick());
}

// T8
TEST_F(ContextMenuDoubleClickTest, ATapThenAScrollStartingOnTheFieldOpensNothing) {
  PhoneTyping(draft_);
  const ui::Vector2i centre = Centre(draft_);
  TapAt(centre);
  const ui::TouchList down{ui::Touch{1, {static_cast<float>(centre.x), static_cast<float>(centre.y)}}};
  const ui::TouchList moved{ui::Touch{1, {static_cast<float>(centre.x), static_cast<float>(centre.y + 15)}}};
  context_->ProcessTouchStart(down, 0);
  Frame();
  context_->ProcessTouchMove(moved, 0);
  Frame();
  context_->ProcessTouchEnd(moved, 0);
  Frame();
  Frame();
  EXPECT_FALSE(Host().IsOpen());
  EXPECT_FALSE(Host().HasPendingDoubleClick());
  EXPECT_EQ(LastDrop(), "second touch was no tap") << "the engine's dblclick fired on the scroll's press";
}

// T9
TEST_F(ContextMenuDoubleClickTest, ALongPressOnTheEmptyFieldOpensItsMenuAndArmsNoDoubleTap) {
  PhoneTyping(draft_);
  const int taps = Trace().taps;
  const int opened = Trace().opened;
  const ui::TouchList finger = Finger(draft_);
  context_->ProcessTouchStart(finger, 0);
  Frame();
  Frame(0.6);
  context_->ProcessTouchEnd(finger, 0);
  ASSERT_TRUE(Host().IsOpen()) << "the long-press menu";
  EXPECT_EQ(MenuLabels(), (std::vector<std::string>{Tr("common.paste"), Tr("common.select"), Tr("common.select_all")}));
  EXPECT_EQ(Trace().taps, taps) << "a long press is no tap";
  EXPECT_EQ(Trace().opened, opened) << "opened by the long press, not the double-click path";
  Host().Dismiss();
  TapAt(Centre(draft_));
  Frame();
  EXPECT_FALSE(Host().IsOpen()) << "one tap after the long press is no double tap";
  EXPECT_EQ(Trace().taps, taps + 1);
}

// T10
TEST_F(ContextMenuDoubleClickTest, ThreeQuickTapsOpenOneMenuThatTheThirdTapCloses) {
  PhoneTyping(draft_);
  const int opened = Trace().opened;
  const ui::Vector2i centre = Centre(draft_);
  TapAt({centre.x - 20, centre.y});
  TapAt({centre.x + 20, centre.y});
  ASSERT_TRUE(Host().IsOpen());
  TapAt(centre); // lands on the menu's scrim
  Frame();
  Frame();
  EXPECT_FALSE(Host().IsOpen());
  EXPECT_EQ(Trace().opened, opened + 1) << "no second menu";
  EXPECT_EQ(LayerCount(), 0);
  EXPECT_FALSE(Host().HasPendingDoubleClick());
  EXPECT_EQ(context_->GetFocusElement(), draft_);
}

// T11
TEST_F(ContextMenuDoubleClickTest, TwoMouseClicksFarApartOnTheSameEmptyFieldOpenNoMenu) {
  const ui::Vector2i centre = Centre(draft_);
  context_->ProcessMouseMove(centre.x - 20, centre.y, 0);
  context_->ProcessMouseButtonDown(0, 0);
  context_->ProcessMouseButtonUp(0, 0);
  Frame();
  context_->ProcessMouseMove(centre.x + 20, centre.y, 0);
  context_->ProcessMouseButtonDown(0, 0);
  context_->ProcessMouseButtonUp(0, 0);
  Frame();
  Frame();
  EXPECT_FALSE(Host().IsOpen()) << "the mouse still needs the engine's double click";
  EXPECT_FALSE(Host().HasPendingDoubleClick());
}

// T12
TEST_F(ContextMenuDoubleClickTest, FocusStaysOnTheFieldAfterTheDoubleTapMenuAndPaste) {
  Host().SetCompactLayout(true);
  TapTwiceApart(draft_); // the first tap focuses the field
  ASSERT_TRUE(Host().IsOpen());
  EXPECT_EQ(Trace().last_via, "taps");
  EXPECT_EQ(context_->GetFocusElement(), draft_);
  ui::Element* paste = MenuItem(Tr("common.paste"));
  ASSERT_NE(paste, nullptr);
  TouchTap(paste);
  Frame();
  Frame();
  EXPECT_FALSE(Host().IsOpen());
  EXPECT_EQ(ValueOf(draft_), "pasted words");
  EXPECT_EQ(context_->GetFocusElement(), draft_);
  EXPECT_TRUE(system_.keyboard_up);
}

// The field slides while the keyboard rises (review of 32b29d4c0): the second tap often comes mid-slide.

/** A finger press at `at`, with a frame while it is down; ReleaseAt lifts it (no frame after). */
static ui::TouchList FingerAt(ui::Vector2i at) {
  return ui::TouchList{ui::Touch{1, {static_cast<float>(at.x), static_cast<float>(at.y)}}};
}

// R-a
TEST_F(ContextMenuDoubleClickTest, TheFieldMovingBetweenTheSecondPressAndReleaseIsStillATap) {
  PhoneTyping(draft_);
  const ui::Vector2i centre = Centre(draft_);
  TapAt({centre.x - 20, centre.y});
  const ui::Vector2i second{centre.x + 20, centre.y};
  context_->ProcessTouchStart(FingerAt(second), 0);
  Frame();
  draft_->SetProperty("top", "680px"); // slid away under the still finger
  document_->UpdateDocument();
  context_->ProcessTouchEnd(FingerAt(second), 0); // the release lands on the body now
  Frame();
  Frame();
  ASSERT_TRUE(Host().IsOpen()) << Trace().last_drop;
  EXPECT_EQ(Trace().last_via, "taps");
  EXPECT_EQ(context_->GetFocusElement(), draft_);
}

// R-b
TEST_F(ContextMenuDoubleClickTest, ATouchRequestChecksTheFieldWhereItIsNowNotTheTapPoint) {
  PhoneTyping(draft_);
  const ui::Vector2i centre = Centre(draft_);
  TapAt({centre.x - 20, centre.y});
  context_->ProcessTouchStart(FingerAt({centre.x + 20, centre.y}), 0);
  Frame();
  context_->ProcessTouchEnd(FingerAt({centre.x + 20, centre.y}), 0);
  draft_->SetProperty("top", "680px"); // still sliding when the menu would open
  document_->UpdateDocument();
  Frame();
  ASSERT_TRUE(Host().IsOpen()) << Trace().last_drop;
  EXPECT_NE(Trace().last_drop, "field covered by another layer");
}

TEST_F(ContextMenuDoubleClickTest, ALayerOverTheFieldsCurrentBoxStillDropsATouchRequest) {
  PhoneTyping(draft_);
  const ui::Vector2i centre = Centre(draft_);
  TapAt({centre.x - 20, centre.y});
  context_->ProcessTouchStart(FingerAt({centre.x + 20, centre.y}), 0);
  Frame();
  context_->ProcessTouchEnd(FingerAt({centre.x + 20, centre.y}), 0);
  draft_->SetProperty("top", "680px");
  ui::ElementPtr modal = document_->CreateElement("div");
  modal->SetAttribute("id", "modal");
  document_->AppendChild(std::move(modal));
  document_->UpdateDocument();
  Frame();
  EXPECT_FALSE(Host().IsOpen());
  EXPECT_EQ(LastDrop(), "field covered by another layer");
}

// R-c
TEST_F(ContextMenuDoubleClickTest, ComposingAtTheSecondPressButClearedBeforeTheOpenStillOpens) {
  PhoneTyping(draft_);
  const ui::Vector2i centre = Centre(draft_);
  TapAt({centre.x - 20, centre.y});
  draft_->SetPseudoClass("composing", true); // the IME marks the field right after the focus
  context_->ProcessTouchStart(FingerAt({centre.x + 20, centre.y}), 0);
  Frame();
  context_->ProcessTouchEnd(FingerAt({centre.x + 20, centre.y}), 0);
  draft_->SetPseudoClass("composing", false);
  Frame();
  ASSERT_TRUE(Host().IsOpen()) << Trace().last_drop;
  EXPECT_EQ(Trace().last_via, "taps");
}

TEST_F(ContextMenuDoubleClickTest, ComposingStillSetAtTheOpenDropsTheRequestWithItsReason) {
  PhoneTyping(draft_);
  const ui::Vector2i centre = Centre(draft_);
  TapAt({centre.x - 20, centre.y});
  draft_->SetPseudoClass("composing", true);
  context_->ProcessTouchStart(FingerAt({centre.x + 20, centre.y}), 0);
  Frame();
  context_->ProcessTouchEnd(FingerAt({centre.x + 20, centre.y}), 0);
  Frame();
  EXPECT_FALSE(Host().IsOpen());
  EXPECT_FALSE(Host().HasPendingDoubleClick());
  EXPECT_EQ(LastDrop(), "field no longer empty or no longer eligible");
}

TEST_F(ContextMenuDoubleClickTest, DisabledAtTheSecondPressButClearedBeforeTheOpenStillOpens) {
  ui::Element* plain = El("plain");
  Host().SetCompactLayout(true);
  const ui::Vector2i centre = Centre(plain);
  TapAt({centre.x - 20, centre.y}); // focuses the field
  ASSERT_EQ(context_->GetFocusElement(), plain);
  plain->SetAttribute("disabled", "");
  context_->ProcessTouchStart(FingerAt({centre.x + 20, centre.y}), 0);
  Frame();
  context_->ProcessTouchEnd(FingerAt({centre.x + 20, centre.y}), 0);
  plain->RemoveAttribute("disabled");
  Frame();
  EXPECT_TRUE(Host().IsOpen()) << Trace().last_drop;
}

// R-d
TEST_F(ContextMenuDoubleClickTest, APressWhoseReleaseNeverCameExpiresAndAFreshDoubleTapWorks) {
  PhoneTyping(draft_);
  const ui::TouchList finger = Finger(draft_);
  context_->ProcessTouchStart(finger, 0);
  Frame();
  Frame(0.6);                           // past the tap time: the press is no tap any more
  context_->ProcessTouchCancel(finger); // the engine's cancel: a bare release
  Frame(1.0);
  EXPECT_FALSE(Host().IsOpen());
  TapTwiceApart(draft_);
  EXPECT_TRUE(Host().IsOpen()) << Trace().last_drop;
}

TEST_F(ContextMenuDoubleClickTest, ASecondPressHeldPastTheTapTimeIsIgnoredWithItsReason) {
  PhoneTyping(draft_);
  const ui::Vector2i centre = Centre(draft_);
  TapAt({centre.x - 20, centre.y});
  context_->ProcessTouchStart(FingerAt({centre.x + 20, centre.y}), 0);
  Frame();
  Frame(0.6);
  EXPECT_EQ(LastDrop(), "second touch held too long (long press)") << "expired in Update() while still down";
  context_->ProcessTouchEnd(FingerAt({centre.x + 20, centre.y}), 0);
  Frame();
  Frame();
  EXPECT_FALSE(Host().HasPendingDoubleClick());
}

// R-e
TEST_F(ContextMenuDoubleClickTest, ASecondTouchThatTravelsPastTheSlopIsNoTapAndSaysSo) {
  PhoneTyping(draft_);
  const int opened = Trace().opened;
  const ui::Vector2i centre = Centre(draft_);
  TapAt({centre.x - 20, centre.y});
  const ui::Vector2i press{centre.x + 20, centre.y};
  const ui::Vector2i release{centre.x + 20, centre.y + 15};
  context_->ProcessTouchStart(FingerAt(press), 0);
  Frame();
  context_->ProcessTouchMove(FingerAt(release), 0);
  Frame();
  context_->ProcessTouchEnd(FingerAt(release), 0);
  Frame();
  Frame();
  // A drag of the caret opens the engine's own edit menu on the lift (the long-press callback, as before this work);
  // the double-tap path opens nothing.
  EXPECT_EQ(Trace().opened, opened);
  EXPECT_FALSE(Host().HasPendingDoubleClick());
  EXPECT_EQ(LastDrop(), "second touch moved past the slop (scroll)");
}

// /code-review of f65c6185d.

// 1: the visible part of a tall field
TEST_F(ContextMenuDoubleClickTest, ATallFieldRunningOffTheWindowOpensFromItsVisiblePart) {
  ui::Element* tall = AppendTallField(); // its centre is at the window's bottom edge
  PhoneTyping(tall);
  TapAt({130, 350});
  TapAt({170, 350});
  Frame();
  EXPECT_TRUE(Host().IsOpen()) << Trace().last_drop;
}

TEST_F(ContextMenuDoubleClickTest, ATallFieldRunningUnderTheKeyboardOpensFromItsVisiblePart) {
  ui::Element* tall = AppendTallField(); // its centre at 800px
  // What lies under the keyboard's inset (bottom chrome): over the field's centre.
  ui::ElementPtr bar = document_->CreateElement("div");
  bar->SetProperty("position", "fixed");
  bar->SetProperty("left", "0px");
  bar->SetProperty("right", "0px");
  bar->SetProperty("top", "500px");
  bar->SetProperty("bottom", "0px");
  document_->AppendChild(std::move(bar));
  document_->UpdateDocument();
  PhoneTyping(tall);
  Host().SetBottomInsetDp(300); // the keyboard's top at 500px
  TapAt({130, 350});
  TapAt({170, 350});
  Frame();
  EXPECT_TRUE(Host().IsOpen()) << Trace().last_drop;
}

TEST_F(ContextMenuDoubleClickTest, ATallFieldClippedByItsBoxOpensFromItsVisiblePart) {
  // A box showing 300..500px of a 1000px field (a scrolled pane): the field's own centre is outside it.
  ui::ElementPtr box = document_->CreateElement("div");
  box->SetProperty("position", "absolute");
  box->SetProperty("left", "0px");
  box->SetProperty("top", "300px");
  box->SetProperty("width", "300px");
  box->SetProperty("height", "200px");
  box->SetProperty("overflow", "hidden");
  ui::Element* clip = document_->AppendChild(std::move(box));
  ui::ElementPtr field = document_->CreateElement("textarea");
  field->SetProperty("top", "0px");
  field->SetProperty("height", "1000px");
  ui::Element* tall = clip->AppendChild(std::move(field));
  document_->UpdateDocument();
  PhoneTyping(tall);
  TapAt({130, 350});
  TapAt({170, 350});
  Frame();
  EXPECT_TRUE(Host().IsOpen()) << Trace().last_drop;
}

TEST_F(ContextMenuDoubleClickTest, AFieldWhollyUnderTheKeyboardAtTheOpenIsDroppedAsNotVisible) {
  PhoneTyping(draft_);
  const ui::Vector2i centre = Centre(draft_);
  TapAt({centre.x - 20, centre.y});
  context_->ProcessTouchStart(FingerAt({centre.x + 20, centre.y}), 0);
  Frame();
  context_->ProcessTouchEnd(FingerAt({centre.x + 20, centre.y}), 0);
  Host().SetBottomInsetDp(750); // the keyboard's top at 50px, above the field
  Frame();
  EXPECT_FALSE(Host().IsOpen());
  EXPECT_EQ(LastDrop(), "field not visible");
}

// 2: a close double tap (the engine's dblclick fires too) on a field composing / disabled at the second press
TEST_F(ContextMenuDoubleClickTest, ComposingAtTheSecondPressOfACloseDoubleTapClearedBeforeTheOpenStillOpens) {
  PhoneTyping(draft_);
  const ui::TouchList finger = Finger(draft_);
  context_->ProcessTouchStart(finger, 0);
  context_->ProcessTouchEnd(finger, 0);
  Frame();
  draft_->SetPseudoClass("composing", true);
  context_->ProcessTouchStart(finger, 0);
  Frame();
  context_->ProcessTouchEnd(finger, 0);
  draft_->SetPseudoClass("composing", false);
  Frame();
  EXPECT_TRUE(Host().IsOpen()) << Trace().last_drop;
}

TEST_F(ContextMenuDoubleClickTest, DisabledAtTheSecondPressOfACloseDoubleTapClearedBeforeTheOpenStillOpens) {
  ui::Element* plain = El("plain");
  Host().SetCompactLayout(true);
  const ui::TouchList finger = Finger(plain);
  context_->ProcessTouchStart(finger, 0);
  context_->ProcessTouchEnd(finger, 0);
  Frame();
  ASSERT_EQ(context_->GetFocusElement(), plain);
  plain->SetAttribute("disabled", "");
  context_->ProcessTouchStart(finger, 0);
  Frame();
  context_->ProcessTouchEnd(finger, 0);
  plain->RemoveAttribute("disabled");
  Frame();
  EXPECT_TRUE(Host().IsOpen()) << Trace().last_drop;
}

TEST_F(ContextMenuDoubleClickTest, AFirstPressOnAFieldComposingAtThatMomentStillPairs) {
  PhoneTyping(draft_);
  const ui::Vector2i centre = Centre(draft_);
  draft_->SetPseudoClass("composing", true);
  TapAt({centre.x - 20, centre.y});
  draft_->SetPseudoClass("composing", false);
  TapAt({centre.x + 20, centre.y});
  Frame();
  EXPECT_TRUE(Host().IsOpen()) << Trace().last_drop;
}

// 4: a first press held past the tap time pairs with nothing
TEST_F(ContextMenuDoubleClickTest, AFirstPressHeldPastTheTapTimeCannotPairWithTheNextTap) {
  PhoneTyping(draft_);
  const int opened = Trace().opened;
  const ui::Vector2i centre = Centre(draft_);
  context_->ProcessTouchStart(FingerAt(centre), 0);
  Frame();
  Frame(0.6);
  context_->ProcessTouchEnd(FingerAt(centre), 0); // the long press's own menu opens, as before
  Host().Dismiss();
  TapAt(centre); // within 0.5 s of the release
  Frame();
  EXPECT_FALSE(Host().IsOpen());
  EXPECT_FALSE(Host().HasPendingDoubleClick());
  EXPECT_EQ(Trace().opened, opened);
}

// 13: a long press on an item without a menu puts up the release guard (the document's Mousedown / Mouseup / Click
// listened by the host itself); it must not stand in the double click's way.
class ContextMenuDoubleClickGuardTest : public ContextMenuDoubleClickTest {
protected:
  void SetUp() override {
    ContextMenuDoubleClickTest::SetUp();
    Host().SetAnchorResolver([](ui::Element* target) -> ui::Element* {
      for (ui::Element* node = target; node; node = node->GetParentNode()) {
        if (node->HasAttribute("message-id")) {
          return node;
        }
      }
      return nullptr;
    });
    no_actions_ = [](const ContextMenuRequest&) { return std::vector<ContextMenuAction>{}; };
    g_item_actions = &no_actions_;
  }

  /** A finger held on the message past the long-press time: it has no menu, so nothing opens. */
  void LongPressMessageAndLift(const bool frame_after_lift) {
    const ui::TouchList finger = Finger(El("msg"));
    context_->ProcessTouchStart(finger, 0);
    Frame();
    Frame(0.6);
    ASSERT_FALSE(Host().IsOpen());
    context_->ProcessTouchEnd(finger, 0);
    if (frame_after_lift) {
      Frame();
    }
  }

  std::function<std::vector<ContextMenuAction>(const ContextMenuRequest&)> no_actions_;
};

TEST_F(ContextMenuDoubleClickGuardTest, AfterTheReleaseGuardEndsADoubleTapStillOpensTheMenu) {
  PhoneTyping(draft_);
  LongPressMessageAndLift(/*frame_after_lift=*/true);
  EXPECT_EQ(context_->GetFocusElement(), draft_);
  Frame();
  TouchDoubleTap(draft_);
  EXPECT_TRUE(Host().IsOpen());
}

TEST_F(ContextMenuDoubleClickGuardTest, ADoubleTapWhileTheReleaseGuardIsStillOnOpensTheMenuAfterTheLift) {
  PhoneTyping(draft_);
  LongPressMessageAndLift(/*frame_after_lift=*/false);
  // No frame yet: the guard still listens when both taps land.
  const ui::TouchList finger = Finger(draft_);
  context_->ProcessTouchStart(finger, 0);
  context_->ProcessTouchEnd(finger, 0);
  context_->ProcessTouchStart(finger, 0);
  ASSERT_TRUE(Host().HasPendingDoubleClick());
  Frame();
  EXPECT_FALSE(Host().IsOpen()) << "the finger is still down";
  context_->ProcessTouchEnd(finger, 0);
  Frame();
  Frame();
  EXPECT_TRUE(Host().IsOpen());
  EXPECT_EQ(context_->GetFocusElement(), draft_);
}

} // namespace
} // namespace pbr
