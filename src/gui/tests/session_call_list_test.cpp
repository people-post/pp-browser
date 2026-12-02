// DEV/PLAN-desktop-call-ui.md step E, on the real Chats list (sidebar.rml, the real stylesheets, the real "shell"
// model): a ringing row and an in-call row of the wide layout, what a change of the call does to the rows and the
// scroll, the clock's tick touching one text, and the phone's rows left exactly as they were.
#include "foundation/i18n/LocalizationService.h"
#include "gui/chat/ChatDataModel.h"
#include "gui/chat/SessionCallRows.h"
#include "gui/shell/DataModelHost.h"
#include "lib/ui/ViewCatalog.h"

#include <ui/core/Core.h>
#include <ui/dom/Context.h>
#include <ui/dom/Element.h>
#include <ui/dom/ElementDocument.h>
#include <ui/paint/RenderInterface.h>
#include <ui/style/ComputedValues.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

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

std::string Asset(const std::string& relative) {
  std::ifstream in(std::string(PP_BROWSER_ASSETS_DIR) + "/" + relative, std::ios::binary);
  std::ostringstream out;
  out << in.rdbuf();
  return out.str();
}

SessionDisplayRow Row(const std::string& id, const std::string& title, const std::string& preview) {
  SessionDisplayRow row;
  row.id = id.c_str();
  row.title = title.c_str();
  row.preview = preview.c_str();
  row.kind = "private";
  row.avatar_letter = title.substr(0, 1).c_str();
  return row;
}

class SessionCallListTest : public testing::Test {
protected:
  void SetUp() override {
    ui::SetRenderInterface(&renderer);
    ASSERT_TRUE(ui::Initialise());
    ASSERT_TRUE(ui::LoadFontFace(Path("fonts/LatoLatin-Regular.ttf")));
    ASSERT_TRUE(ui::LoadFontFace(Path("fonts/Inter-Regular.ttf"), /*fallback_face=*/true));
    ASSERT_TRUE(LocalizationService::Instance().LoadFromAssets(PP_BROWSER_ASSETS_DIR));
    LocalizationService::Instance().SetPreferredLanguage("en");
    context = ui::CreateContext("session-call-list-test", {1280, 700});
    ASSERT_NE(context, nullptr);
    ASSERT_TRUE(DataModelHost::Instance().Register(
        context, "shell", [this](ui::DataModelConstructor& ctor) { BindChatShellState(ctor, shell); }));
    context->ActivateTheme("light", true);
    for (int i = 0; i < 30; ++i) {
      shell.sessions.push_back(Row("t" + std::to_string(i), std::string(1, static_cast<char>('A' + i % 26)) + "-person",
                                   "message " + std::to_string(i)));
    }
    shell.sessions[2].active = true; // the open chat
  }
  void TearDown() override {
    DataModelHost::Instance().Clear();
    ui::RemoveContext("session-call-list-test");
    ui::Shutdown();
    ui::SetRenderInterface(nullptr);
  }
  static std::string Path(const char* relative) { return std::string(PP_BROWSER_ASSETS_DIR) + "/" + relative; }

  void Load() {
    const std::string list = ViewCatalog::LoadBody(ViewCatalog::KeyForLayout("sidebar", /*wide=*/true));
    const std::string rml =
        "<rml><head><style>" + Asset("themes/foundation.rcss") + Asset("themes/components.rcss") +
        Asset("themes/wide.rcss") + Asset("themes/colors-light.rcss") +
        "</style></head><body style=\"padding: 0; font-family: Inter; font-size: 15dp;\">"
        "<div class=\"shell-body shell-body--wide\" style=\"position: absolute; width: 1280dp; height: 700dp;\">"
        "<div class=\"shell-layer shell-layer-base\"><div id=\"list\" class=\"shell-pane shell-pane-secondary\" "
        "style=\"position: absolute; left: 64dp; width: 320dp; height: 700dp;\"><div class=\"shell-pane-body\">" +
        LocalizationService::Instance().LocalizeText(list) + "</div></div></div></div></body></rml>";
    document = context->LoadDocumentFromMemory(rml);
    ASSERT_NE(document, nullptr);
    document->Show();
    Settle();
  }
  void Settle() {
    context->Update();
    context->Update();
  }
  /** The drawn rows (a data-for keeps its hidden template element first). */
  ui::ElementList Rows() {
    ui::ElementList found;
    document->QuerySelectorAll(found, ".sidebar-session");
    ui::ElementList drawn;
    for (ui::Element* element : found) {
      if (element->IsVisible(true)) {
        drawn.push_back(element);
      }
    }
    return drawn;
  }
  /** The shown element of class `cls` in the row, if any (the row has one hidden element per state of a binding). */
  static ui::Element* Shown(ui::Element* row, const char* cls) {
    ui::ElementList found;
    row->GetElementsByClassName(found, cls);
    for (ui::Element* element : found) {
      if (element->IsVisible(true) && Height(element) > 0.f) {
        return element;
      }
    }
    return nullptr;
  }
  static float Height(ui::Element* element) { return element->GetBox().GetSize(ui::BoxArea::Border).y; }
  static ui::Element* In(ui::Element* row, const char* selector) { return row->QuerySelector(selector); }
  std::string CallText(ui::Element* row) {
    ui::Element* element = Shown(row, "sidebar-session-call");
    return element ? std::string(element->GetInnerRML()) : std::string("<none>");
  }
  std::string Inner(ui::Element* row, const char* selector) {
    ui::Element* element = In(row, selector);
    return element ? std::string(element->GetInnerRML()) : std::string("<none>");
  }

  NullRender renderer;
  ui::Context* context = nullptr;
  ui::ElementDocument* document = nullptr;
  ChatShellState shell;
};

SessionCallInputs Wide() {
  SessionCallInputs in;
  in.wide = true;
  return in;
}

TEST_F(SessionCallListTest, ARingingRowIsHighlightedWithTheIncomingWordsInPlaceOfThePreviewAndADot) {
  SessionCallInputs in = Wide();
  in.ring_thread = "t5";
  ApplySessionCalls(shell.sessions, shell.call_row_text, in, false);
  Load();
  ui::ElementList rows = Rows();
  ASSERT_EQ(rows.size(), 30u);
  ui::Element* ringing = rows[5];
  EXPECT_TRUE(ringing->IsClassSet("sidebar-session--ringing"));
  EXPECT_TRUE(Shown(ringing, "sidebar-session-call") != nullptr);
  EXPECT_EQ(CallText(ringing), "Incoming \xC2\xB7 voice call");
  EXPECT_FALSE(Shown(ringing, "sidebar-session-preview") != nullptr) << "the call's words take the preview's place";
  EXPECT_TRUE(Shown(ringing, "chat-row-livedot") != nullptr);
  EXPECT_GT(ringing->GetComputedValues().background_color().alpha, 0) << "tinted";
  EXPECT_GT(Height(ringing), 60.f);
  // Every other row is as before: the preview shows, no call words, no dot.
  for (size_t i = 0; i < rows.size(); ++i) {
    if (i == 5) {
      continue;
    }
    EXPECT_FALSE(Shown(rows[i], "sidebar-session-call") != nullptr) << i;
    EXPECT_FALSE(Shown(rows[i], "chat-row-livedot") != nullptr) << i;
  }
  EXPECT_TRUE(Shown(rows[4], "sidebar-session-preview") != nullptr);
}

TEST_F(SessionCallListTest, ARingingVideoCallSaysVideo) {
  SessionCallInputs in = Wide();
  in.ring_thread = "t1";
  in.ring_video = true;
  ApplySessionCalls(shell.sessions, shell.call_row_text, in, false);
  Load();
  EXPECT_EQ(Inner(Rows()[1], ".sidebar-session-call"), "Incoming \xC2\xB7 video call");
}

TEST_F(SessionCallListTest, AnInCallRowShowsTheRunningTimeAndAGreenDotAndKeepsItsFill) {
  SessionCallInputs in = Wide();
  in.call_thread = "t7";
  in.call_elapsed = "02:14";
  ApplySessionCalls(shell.sessions, shell.call_row_text, in, false);
  Load();
  ui::Element* row = Rows()[7];
  EXPECT_TRUE(row->IsClassSet("sidebar-session--in-call"));
  EXPECT_EQ(CallText(row), "In call 02:14");
  EXPECT_TRUE(Shown(row, "sidebar-session-call") != nullptr);
  EXPECT_FALSE(Shown(row, "sidebar-session-preview") != nullptr);
  EXPECT_TRUE(Shown(row, "chat-row-livedot") != nullptr);
  EXPECT_EQ(row->GetComputedValues().background_color().alpha, 0) << "no tint: only a ringing row is filled";
  // The dot sits on the avatar's lower corner, inside the row.
  ui::Element* avatar = In(row, ".chat-row-avatar");
  ui::Element* dot = In(row, ".chat-row-livedot");
  ASSERT_NE(avatar, nullptr);
  const ui::Vector2f av = avatar->GetAbsoluteOffset(ui::BoxArea::Border);
  const ui::Vector2f dp = dot->GetAbsoluteOffset(ui::BoxArea::Border);
  EXPECT_GE(dp.x, av.x + 30.f);
  EXPECT_LE(dp.x + 14.f, av.x + 52.f);
  EXPECT_GE(dp.y, av.y + 30.f);
  EXPECT_LE(dp.y + 14.f, av.y + 52.f);
}

TEST_F(SessionCallListTest, TheClockTicksOneTextAndNeverDirtiesTheListOrMovesARow) {
  SessionCallInputs in = Wide();
  in.call_thread = "t7";
  in.call_elapsed = "02:14";
  ApplySessionCalls(shell.sessions, shell.call_row_text, in, true);
  Load();
  ui::Element* scroller = document->GetElementById("sidebar-sessions");
  ASSERT_NE(scroller, nullptr);
  scroller->SetScrollTop(300.f);
  Settle();
  const float scrolled = scroller->GetScrollTop();
  ASSERT_GT(scrolled, 100.f) << "the list scrolls";
  const ui::ElementList before = Rows();
  // A change the list's bindings would show if they were read again; only a dirty of `sessions` shows it.
  shell.sessions[0].title = "Changed behind the list's back";
  in.call_elapsed = "02:15";
  const SessionCallChange tick = ApplySessionCalls(shell.sessions, shell.call_row_text, in, true);
  Settle();
  EXPECT_TRUE(tick.state_rows.empty());
  EXPECT_TRUE(tick.clock_changed);
  EXPECT_EQ(CallText(before[7]), "In call 02:15") << "the one text moved on";
  EXPECT_EQ(Inner(before[0], ".sidebar-session-title"), "A-person") << "the list's bindings were not read again";
  const ui::ElementList after = Rows();
  ASSERT_EQ(after.size(), before.size());
  for (size_t i = 0; i < before.size(); ++i) {
    EXPECT_EQ(after[i], before[i]) << "row " << i << " is the same element";
  }
  EXPECT_FLOAT_EQ(scroller->GetScrollTop(), scrolled) << "the scroll position is untouched";
  EXPECT_TRUE(Rows()[2]->IsClassSet("sidebar-session-active")) << "so is the selection";
  // A state change does dirty the list, and then the same elements read their rows again.
  in.call_thread = "t9";
  const SessionCallChange moved = ApplySessionCalls(shell.sessions, shell.call_row_text, in, true);
  Settle();
  EXPECT_EQ(moved.state_rows, (std::vector<size_t>{7, 9}));
  EXPECT_EQ(Inner(before[0], ".sidebar-session-title"), "Changed behind the list's back");
  EXPECT_FALSE(Shown(before[7], "sidebar-session-call") != nullptr);
  EXPECT_EQ(CallText(before[9]), "In call 02:15");
  const ui::ElementList rebuilt = Rows();
  for (size_t i = 0; i < before.size(); ++i) {
    EXPECT_EQ(rebuilt[i], before[i]) << "row " << i << " survives the state change";
  }
  EXPECT_FLOAT_EQ(scroller->GetScrollTop(), scrolled);
  EXPECT_TRUE(rebuilt[2]->IsClassSet("sidebar-session-active"));
}

TEST_F(SessionCallListTest, TheMarkIsGoneWhenTheCallEndsOrTheRingStops) {
  SessionCallInputs in = Wide();
  in.ring_thread = "t3";
  in.call_thread = "t4";
  in.call_elapsed = "00:09";
  ApplySessionCalls(shell.sessions, shell.call_row_text, in, true);
  Load();
  ui::ElementList rows = Rows();
  EXPECT_TRUE(Shown(rows[3], "sidebar-session-call") != nullptr);
  EXPECT_TRUE(Shown(rows[4], "sidebar-session-call") != nullptr);
  ApplySessionCalls(shell.sessions, shell.call_row_text, Wide(), true); // declined / cancelled / ended
  Settle();
  for (ui::Element* row : rows) {
    EXPECT_FALSE(Shown(row, "sidebar-session-call") != nullptr);
    EXPECT_FALSE(Shown(row, "chat-row-livedot") != nullptr);
    EXPECT_FALSE(row->IsClassSet("sidebar-session--ringing"));
    EXPECT_FALSE(row->IsClassSet("sidebar-session--in-call"));
  }
  EXPECT_TRUE(Shown(rows[3], "sidebar-session-preview") != nullptr);
  EXPECT_TRUE(shell.call_row_text.empty());
}

// The phone's list: a ring or a call changes no row, and the list renders exactly as it did without the feature.
TEST_F(SessionCallListTest, ThePhoneListRendersTheSameWithARingAndACall) {
  Load();
  const auto drawn = [this]() {
    std::string all;
    for (ui::Element* row : Rows()) {
      all += row->GetInnerRML() + "|" + row->GetClassNames() + ";";
    }
    return all;
  };
  const std::string before = drawn();
  ASSERT_FALSE(before.empty());
  SessionCallInputs in; // wide = false: the Compact layout
  in.ring_thread = "t5";
  in.call_thread = "t7";
  in.call_elapsed = "02:14";
  const SessionCallChange change = ApplySessionCalls(shell.sessions, shell.call_row_text, in, true);
  Settle();
  EXPECT_TRUE(change.state_rows.empty());
  EXPECT_EQ(drawn(), before) << "every row's markup and classes are as they were";
  for (ui::Element* row : Rows()) {
    EXPECT_FALSE(Shown(row, "sidebar-session-call") != nullptr);
    EXPECT_FALSE(Shown(row, "chat-row-livedot") != nullptr);
  }
  for (const SessionDisplayRow& row : shell.sessions) {
    EXPECT_EQ(row.call_state, kSessionCallNone);
    EXPECT_TRUE(row.call_text.empty());
  }
}

} // namespace
} // namespace pbr
