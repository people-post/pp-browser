// The wide layout's ask-AI side panel (DEV/DESIGN-desktop-ui.md step 3) through the real ShellHost, the real window
// shell and the real stylesheets: beside the conversation while it keeps 420dp, else a drawer over it; the choice follows
// the window and the list column live, with a hysteresis, by classes only (no remount); Escape; focus; the phone's
// narrow layout takes it away. The decision itself is ShellLayout::AskSideIsDrawer.
#include "common/runtime/AppRuntime.h"
#include "foundation/platform/IAssetLocator.h"
#include "gui/chat/ChatDataModel.h"
#include "gui/chat/ChatScreenState.h"
#include "gui/shell/DataModelHost.h"
#include "gui/shell/DocumentLoader.h"
#include "gui/shell/ShellFeedback.h"
#include "gui/shell/ShellHost.h"
#include "lib/ui/ShellLayout.h"
#include "lib/ui/ViewCatalog.h"

#include <ui/core/Core.h>
#include <ui/dom/Context.h>
#include <ui/dom/Element.h>
#include <ui/dom/ElementDocument.h>
#include <ui/paint/RenderInterface.h>
#include <gtest/gtest.h>

#include <array>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace pbr {
namespace {

// --- the decision ----------------------------------------------------------------------------------------------

TEST(AskSideDecisionTest, OpeningGoesBesideFromTheBoundaryItself) {
  EXPECT_FALSE(ShellLayout::AskSideIsDrawer(420.f, std::nullopt)) << "exactly 420: beside";
  EXPECT_TRUE(ShellLayout::AskSideIsDrawer(419.f, std::nullopt));
  EXPECT_FALSE(ShellLayout::AskSideIsDrawer(900.f, std::nullopt));
  EXPECT_TRUE(ShellLayout::AskSideIsDrawer(100.f, std::nullopt));
}

TEST(AskSideDecisionTest, ShownBesideItStaysWhileTheRoomHolds) {
  EXPECT_FALSE(ShellLayout::AskSideIsDrawer(420.f, false));
  EXPECT_TRUE(ShellLayout::AskSideIsDrawer(419.9f, false));
}

TEST(AskSideDecisionTest, ShownAsADrawerItGoesBesideOnlyEightDpPastTheBoundary) {
  EXPECT_TRUE(ShellLayout::AskSideIsDrawer(420.f, true));
  EXPECT_TRUE(ShellLayout::AskSideIsDrawer(427.9f, true));
  EXPECT_FALSE(ShellLayout::AskSideIsDrawer(428.f, true));
}

TEST(AskSideDecisionTest, NoInputSequenceAroundTheBoundaryFlapsMoreThanItCrosses) {
  // Walk +-1dp around the boundary, from either side: the mode changes once per real crossing, not per step.
  for (const bool start_drawer : {false, true}) {
    bool drawer = start_drawer;
    int changes = 0;
    for (int round = 0; round < 20; ++round) {
      for (const float room : {419.f, 421.f, 420.f, 422.f, 419.f, 427.f, 421.f}) {
        const bool next = ShellLayout::AskSideIsDrawer(room, drawer);
        changes += next != drawer ? 1 : 0;
        drawer = next;
      }
    }
    EXPECT_LE(changes, 1) << "start_drawer=" << start_drawer;
  }
}

// --- the real shell --------------------------------------------------------------------------------------------

class NullRender : public ui::RenderInterface {
public:
  ui::CompiledGeometryHandle CompileGeometry(ui::Span<const ui::Vertex>, ui::Span<const int>) override { return 1; }
  void RenderGeometry(ui::CompiledGeometryHandle, ui::Vector2f, ui::TextureHandle) override {}
  void ReleaseGeometry(ui::CompiledGeometryHandle) override {}
  ui::TextureHandle LoadTexture(ui::Vector2i& dimensions, const ui::String&) override {
    dimensions = {24, 24};
    return 2;
  }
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

class AskSideLayoutTest : public testing::Test {
protected:
  void SetUp() override {
    ui::SetRenderInterface(&renderer_);
    ASSERT_TRUE(ui::Initialise());
    context_ = ui::CreateContext("ask-side-layout-test", {1280, 800});
    ASSERT_NE(context_, nullptr);
    AppRuntime::ShutdownUI(); // a fresh UI queue: tasks other tests left behind hold objects that are gone
    AppRuntime::InitializeUI();
    IAssetLocator::SetInstance(&locator_);
    ViewCatalog::ClearCache();
    ASSERT_TRUE(DataModelHost::Instance().Register(
        context_, "chat", [this](ui::DataModelConstructor& ctor) { BindChatScreenState(ctor, chat_state_); }));
    host_ = std::make_unique<ShellHost>();
    host_->Initialize(context_);
    ASSERT_TRUE(host_->RegisterWindowModel(context_));
    host_->SetOnAskSideChanged([this](const bool open) { changes_.push_back(open); });
    document_ = DocumentLoader::LoadFile(context_, locator_.Resolve("samples/window_shell.rml"));
    ASSERT_NE(document_, nullptr);
    document_->Show();
    host_->RegisterPane(
        {.key = "chat", .rml_path = "views/chat.rml", .role = PaneRole::Primary, .provides_composer = true});
    host_->State().nav_tab = NavTab::Sessions;
    SetWindow(1280);
    host_->SetPrimaryPane("chat");
    Frames();
  }

  void TearDown() override {
    host_.reset();
    AppRuntime::ShutdownUI();
    AppRuntime::InitializeUI();
    IAssetLocator::SetInstance(nullptr);
    ViewCatalog::ClearCache();
    DataModelHost::Instance().Clear();
    DocumentLoader::CloseActive(context_); // the loader keeps the last document: the next SetUp would close a freed one
    ui::RemoveContext("ask-side-layout-test");
    ui::Shutdown();
    ui::SetRenderInterface(nullptr);
  }

  void SetWindow(const int width_dp) { context_->SetDimensions({width_dp, 800}); }

  /** What the app does each frame: the shell's turn, the layout, the shell's frame end; then the deferred UI tasks. */
  void Frames(const int count = 4) {
    for (int i = 0; i < count; ++i) {
      AppRuntime::RunUITasks();
      host_->Update(context_);
      context_->Update();
      host_->NotifyFrameEnd(context_);
    }
  }

  ui::Element* Find(const char* id) { return document_->GetElementById(id); }
  float Width(const char* id) {
    ui::Element* element = Find(id);
    return element ? element->GetBox().GetSize(ui::BoxArea::Border).x : -1.f;
  }
  bool Has(const char* id, const char* cls) {
    ui::Element* element = Find(id);
    return element && element->IsClassSet(cls);
  }
  /** The border box of an element in the window's px: {left, top, right, bottom}. */
  std::array<float, 4> Box(ui::Element* element) {
    const ui::Vector2f at = element->GetAbsoluteOffset(ui::BoxArea::Border);
    const ui::Vector2f size = element->GetBox().GetSize(ui::BoxArea::Border);
    return {at.x, at.y, at.x + size.x, at.y + size.y};
  }
  ui::Element* ComposerBar() {
    ui::Element* chat = Find("pane-chat");
    for (int i = 0; chat && i < chat->GetNumChildren(); ++i) {
      if (chat->GetChild(i)->IsClassSet("shell-pane-composer-bar")) {
        return chat->GetChild(i);
      }
    }
    return nullptr;
  }
  /** The contact-detail pane opens on the right of the conversation (an auxiliary pane). */
  void OpenContactPane() {
    host_->RegisterPane({.key = "contact", .rml_path = "views/chat.rml", .role = PaneRole::Auxiliary});
    host_->SetAuxiliaryAvailable(true);
    Frames();
    ASSERT_TRUE(host_->State().auxiliary_open);
    ASSERT_NE(Find("pane-contact"), nullptr);
  }
  bool Drawer() { return Has("shell-ask-side", "shell-ask-side--drawer"); }
  bool Open() { return Has("shell-ask-side", "shell-ask-side--open"); }

  NullRender renderer_;
  AssetsLocator locator_;
  ui::Context* context_ = nullptr;
  ui::ElementDocument* document_ = nullptr;
  ChatScreenState chat_state_;
  std::unique_ptr<ShellHost> host_;
  std::vector<bool> changes_;
};

TEST_F(AskSideLayoutTest, TheSlotIsThereBesideAnOpenChatAndHiddenUntilOpened) {
  ASSERT_NE(Find("shell-ask-side"), nullptr);
  EXPECT_FALSE(Open());
  EXPECT_NE(Find("shell-ask-side-mount"), nullptr);
  EXPECT_EQ(Find("shell-ask-side-mount")->GetNumChildren(), 0) << "nothing is mounted while it is closed";
  EXPECT_EQ(Width("shell-ask-side"), 0.f) << "display none: no room taken";
}

TEST_F(AskSideLayoutTest, WideEnoughItSitsBesideTheConversationAndTheConversationKeepsFourHundredTwenty) {
  for (const int window : {1104, 1144, 1280, 1600}) {
    SetWindow(window);
    Frames();
    ASSERT_TRUE(host_->OpenAskSide()) << window;
    Frames();
    EXPECT_TRUE(Open()) << window;
    EXPECT_FALSE(Drawer()) << "beside at " << window;
    EXPECT_FLOAT_EQ(Width("shell-ask-side"), 340.f) << window;
    EXPECT_GE(Width("pane-chat"), 420.f) << "the conversation at " << window;
    host_->CloseAskSide();
    Frames();
  }
}

TEST_F(AskSideLayoutTest, TooNarrowForBothItIsADrawerAndClosingGivesTheConversationItsWidthBack) {
  SetWindow(900);
  Frames();
  const float before = Width("pane-chat");
  ASSERT_GT(before, 0.f);
  ASSERT_TRUE(host_->OpenAskSide());
  Frames();
  EXPECT_TRUE(Open());
  EXPECT_TRUE(Drawer()) << "900dp cannot hold the list, 420 of conversation and 340 of panel";
  EXPECT_FLOAT_EQ(Width("shell-ask-side"), 340.f);
  EXPECT_FLOAT_EQ(Width("pane-chat"), before) << "a drawer does not squeeze the conversation";
  host_->CloseAskSide();
  Frames();
  EXPECT_FALSE(Open());
  EXPECT_FLOAT_EQ(Width("pane-chat"), before) << "closing restores it";
  EXPECT_EQ(Find("shell-ask-side-mount")->GetNumChildren(), 0) << "the view is gone with the panel";
}

TEST_F(AskSideLayoutTest, ADrawerStartsBelowTheHeaderStripSoTheTopBarButtonStaysReachable) {
  SetWindow(900);
  Frames();
  ASSERT_TRUE(host_->OpenAskSide());
  Frames();
  ASSERT_TRUE(Drawer());
  EXPECT_GE(Find("shell-ask-side")->GetAbsoluteOffset(ui::BoxArea::Border).y -
                Find("pane-chat")->GetAbsoluteOffset(ui::BoxArea::Border).y,
            64.f);
}

// D1: the drawer overlays the CONVERSATION column only: its right edge is the conversation's, it starts below the 64dp
// header and ends above the composer bar (the Send button), and it never covers the contact-detail pane.
TEST_F(AskSideLayoutTest, ADrawerOverlaysTheConversationColumnOnlyAndLeavesTheComposerAndTheContactPaneClear) {
  for (const bool contact : {false, true}) {
    for (const int window : {900, 1000, 1103, 1110}) {
      SCOPED_TRACE("contact=" + std::to_string(contact) + " window=" + std::to_string(window));
      SetWindow(window);
      if (contact) {
        OpenContactPane();
      }
      Frames();
      ASSERT_TRUE(host_->OpenAskSide());
      Frames();
      ui::Element* chat = Find("pane-chat");
      ui::Element* bar = ComposerBar();
      ASSERT_NE(bar, nullptr);
      ASSERT_GT(bar->GetBox().GetSize(ui::BoxArea::Border).y, 0.f) << "the composer strip has a height";
      if (Drawer()) {
        const auto drawer = Box(Find("shell-ask-side"));
        const auto conversation = Box(chat);
        const auto composer = Box(bar);
        EXPECT_NEAR(drawer[2], conversation[2], 1.f) << "the drawer's right edge is the conversation's";
        EXPECT_GE(drawer[1] - conversation[1], 64.f * context_->GetDensityIndependentPixelRatio() - 1.f)
            << "below the header strip";
        EXPECT_LE(drawer[3], composer[1] + 1.f) << "above the composer bar, so Send stays clear";
        if (contact) {
          EXPECT_LE(drawer[2], Box(Find("pane-contact"))[0] + 1.f) << "not over the contact pane";
        }
      }
      if (contact) {
        ASSERT_TRUE(Drawer() || window >= 1110) << "narrow with the contact pane open is a drawer";
      }
      host_->CloseAskSide();
      Frames();
      if (contact) {
        host_->SetAuxiliaryAvailable(false);
        Frames();
      }
    }
  }
}

TEST_F(AskSideLayoutTest, ResizingAcrossTheBoundarySwitchesByClassWithoutARemount) {
  SetWindow(1280);
  Frames();
  ASSERT_TRUE(host_->OpenAskSide());
  Frames();
  ASSERT_FALSE(Drawer());
  ui::Element* slot = Find("shell-ask-side");
  ui::Element* mount = Find("shell-ask-side-mount");
  ui::Element* view_child = mount->GetNumChildren() > 0 ? mount->GetChild(0) : nullptr;
  ui::Element* conversation = Find("pane-chat");
  ASSERT_NE(view_child, nullptr) << "the panel's view is mounted";

  SetWindow(900);
  Frames();
  EXPECT_TRUE(Drawer());
  EXPECT_EQ(Find("shell-ask-side"), slot) << "the same elements: a class change, not a remount";
  EXPECT_EQ(Find("shell-ask-side-mount")->GetChild(0), view_child);
  EXPECT_EQ(Find("pane-chat"), conversation);

  SetWindow(1280);
  Frames();
  EXPECT_FALSE(Drawer());
  EXPECT_EQ(Find("shell-ask-side"), slot);
  EXPECT_EQ(Find("shell-ask-side-mount")->GetChild(0), view_child);
  EXPECT_EQ(Find("pane-chat"), conversation);
}

TEST_F(AskSideLayoutTest, JitterOfOneDpAroundTheBoundaryNeverFlapsTheMode) {
  // 64 rail + 280 list floor + 420 conversation + 340 panel = 1104: the boundary window width.
  SetWindow(1110);
  Frames();
  ASSERT_TRUE(host_->OpenAskSide());
  Frames();
  ASSERT_FALSE(Drawer()) << "opened beside";
  int switches = 0;
  bool drawer = Drawer();
  for (int round = 0; round < 10; ++round) {
    for (const int window : {1104, 1103, 1104, 1105, 1103, 1110, 1104, 1103}) {
      SetWindow(window);
      Frames(2);
      switches += Drawer() != drawer ? 1 : 0;
      drawer = Drawer();
    }
  }
  EXPECT_EQ(switches, 1) << "beside until the room is really gone (1103), then a drawer, and it stays one in the band";
  EXPECT_TRUE(drawer);
  // Going back: a drawer stays one until 8dp of room past the boundary.
  SetWindow(1111);
  Frames();
  EXPECT_TRUE(Drawer());
  SetWindow(1112);
  Frames();
  EXPECT_FALSE(Drawer());
}

TEST_F(AskSideLayoutTest, AWiderListColumnTakesTheRoomOnlyDownToItsFloor) {
  // The list may be dragged to 480: it gives way first (down to 280), so the panel still sits beside at 1104.
  host_->State().sidebar_width_dp = 480;
  host_->RequestSyncLayout();
  SetWindow(1104);
  Frames();
  ASSERT_TRUE(host_->OpenAskSide());
  Frames();
  EXPECT_FALSE(Drawer());
  EXPECT_GE(Width("pane-chat"), 420.f);
}

TEST_F(AskSideLayoutTest, EscapeClosesItAfterADialogAndBeforeTheRest) {
  ASSERT_TRUE(host_->OpenAskSide());
  Frames();
  ShellFeedback::ShowConfirm(host_->State(), "Title", "Message", [](bool) {});
  ASSERT_TRUE(host_->State().dialog.active);
  EXPECT_TRUE(host_->HandleDismiss()) << "the dialog first";
  EXPECT_FALSE(host_->State().dialog.active);
  EXPECT_TRUE(host_->AskSideOpen()) << "the panel stays";
  EXPECT_TRUE(host_->HandleDismiss()) << "then the panel";
  EXPECT_FALSE(host_->AskSideOpen());
  EXPECT_EQ(changes_, (std::vector<bool>{true, false})) << "whoever owns the panel hears both";
}

std::string FocusId(ui::Context* context) {
  return context->GetFocusElement() ? std::string(context->GetFocusElement()->GetId().c_str()) : std::string();
}

TEST_F(AskSideLayoutTest, FocusGoesToTheInputWhenItOpensAndBackToTheChatComposerWhenTheUserCloses) {
  ASSERT_TRUE(host_->OpenAskSide());
  Frames();
  EXPECT_EQ(FocusId(context_), "ask-ai-input");
  host_->CloseAskSide(/*by_user=*/true);
  Frames();
  EXPECT_EQ(FocusId(context_), "draft-input");
  // Escape is the user closing it too.
  ASSERT_TRUE(host_->OpenAskSide());
  Frames();
  EXPECT_TRUE(host_->HandleDismiss());
  Frames();
  EXPECT_EQ(FocusId(context_), "draft-input");
}

// D3: a close the user did not start leaves the focus alone (an iPad rotation would pop the keyboard).
TEST_F(AskSideLayoutTest, ACloseTheUserDidNotStartDoesNotMoveFocusToTheChatComposer) {
  ASSERT_TRUE(host_->OpenAskSide());
  Frames();
  host_->CloseAskSide(); // moving into an AI chat, "Open in AI chat"
  Frames();
  EXPECT_NE(FocusId(context_), "draft-input");

  ASSERT_TRUE(host_->OpenAskSide());
  Frames();
  SetWindow(600); // the layout switch to narrow
  Frames();
  EXPECT_FALSE(host_->AskSideOpen());
  EXPECT_NE(FocusId(context_), "draft-input");
}

// D2: the panel belongs to the chat pane. With Home, Contacts or Settings in its place it closes (and its owner hears
// it), so nothing treats it as on screen; showing a chat again does not bring it back.
TEST_F(AskSideLayoutTest, LeavingTheChatPaneClosesThePanelAndTellsItsOwner) {
  for (const char* other : {"home", "contact_detail", "settings_detail", ""}) {
    SCOPED_TRACE(other);
    ASSERT_TRUE(host_->OpenAskSide());
    Frames();
    changes_.clear();
    host_->SetPrimaryPane(other);
    Frames();
    EXPECT_FALSE(host_->AskSideOpen());
    EXPECT_EQ(changes_, (std::vector<bool>{false})) << "the owner hears it closed";
    host_->SetPrimaryPane("chat");
    Frames();
    EXPECT_FALSE(host_->AskSideOpen()) << "a chat shown again does not bring it back";
    EXPECT_FALSE(Open());
    EXPECT_EQ(Find("shell-ask-side-mount")->GetNumChildren(), 0) << "no view left to flash";
  }
}

TEST_F(AskSideLayoutTest, PickingAnotherTabClosesThePanelToo) {
  ASSERT_TRUE(host_->OpenAskSide());
  Frames();
  changes_.clear();
  host_->SelectNavTab(NavTab::Contacts);
  Frames();
  EXPECT_FALSE(host_->AskSideOpen());
  EXPECT_EQ(changes_, (std::vector<bool>{false}));
}

TEST_F(AskSideLayoutTest, SwitchingChatsKeepsItOpenWithItsView) {
  ASSERT_TRUE(host_->OpenAskSide());
  Frames();
  ASSERT_GT(Find("shell-ask-side-mount")->GetNumChildren(), 0);
  host_->SetPrimaryPane("chat"); // another chat opens in the same pane: the layout is built again
  Frames();
  EXPECT_TRUE(host_->AskSideOpen());
  EXPECT_TRUE(Open());
  EXPECT_GT(Find("shell-ask-side-mount")->GetNumChildren(), 0) << "the view is mounted again";
}

TEST_F(AskSideLayoutTest, ThePhonesNarrowLayoutHasNoSidePanelAndTakesItAway) {
  ASSERT_TRUE(host_->OpenAskSide());
  Frames();
  SetWindow(600);
  Frames();
  EXPECT_FALSE(host_->AskSideOpen());
  EXPECT_EQ(changes_.back(), false);
  EXPECT_EQ(Find("shell-ask-side"), nullptr) << "the narrow layout draws no slot";
  EXPECT_FALSE(host_->OpenAskSide());
}

TEST_F(AskSideLayoutTest, NoChatOpenMeansNoPanel) {
  host_->ClearPrimaryPane();
  Frames();
  EXPECT_EQ(Find("shell-ask-side"), nullptr);
  EXPECT_FALSE(host_->OpenAskSide());
}

} // namespace
} // namespace pbr
