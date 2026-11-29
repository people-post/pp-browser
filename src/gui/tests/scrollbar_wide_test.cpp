// The desktop scrollbars (wide.rcss "Scrollbars (desktop)"): the thin bar has to be grabbable. Real stylesheets, the
// real wide chat view, a mouse driven through the context (move, press on the bar, move down, release).
#include "gui/chat/ChatController.h"
#include "gui/chat/ChatDataModel.h"
#include "gui/shell/DataModelHost.h"
#include "gui/shell/ShellLayoutRml.h"
#include "foundation/i18n/LocalizationService.h"

#include <ui/core/Core.h>
#include <ui/dom/Context.h>
#include <ui/dom/ElementDocument.h>
#include <ui/paint/RenderInterface.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <fstream>
#include <sstream>
#include <string>

namespace pbr {
namespace {

/** The window-resize band at the window's edges: ShellHost.cpp passes 5.f to DesktopWindowChrome::SetLayout, and the
 *  SDL hit-test callback (DesktopWindowChrome.cpp HitTestCallback) answers SDL_HITTEST_RESIZE_* for it before the
 *  UI library sees the press. */
constexpr float kResizeBandDp = 5.f;

/** Where the drawn part of a desktop thumb ends, counted from its scroller's right edge: just outside the resize band. */
constexpr float kThumbFromEdgeDp = 5.f;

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

std::string ReadAll(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream out;
  out << in.rdbuf();
  std::string text = out.str();
  text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
  return text;
}

std::string Asset(const char* relative) {
  return ReadAll(std::string(PP_BROWSER_ASSETS_DIR) + "/" + relative);
}

struct Box {
  float left, top, right, bottom;
  float W() const { return right - left; }
  float H() const { return bottom - top; }
  float CenterX() const { return (left + right) / 2.f; }
  float CenterY() const { return (top + bottom) / 2.f; }
};

class ScrollbarWideTest : public testing::Test {
protected:
  void SetUp() override {
    ui::SetRenderInterface(&renderer);
    initialized = ui::Initialise();
    ASSERT_TRUE(initialized);
    ASSERT_TRUE(ui::LoadFontFace(Path("fonts/LatoLatin-Regular.ttf")));
    ASSERT_TRUE(ui::LoadFontFace(Path("fonts/Inter-Regular.ttf"), /*fallback_face=*/true));
    context = ui::CreateContext("scrollbar-wide-test", {1280, 800});
    ASSERT_NE(context, nullptr);
    ASSERT_TRUE(DataModelHost::Instance().Register(
        context, "chat", [this](ui::DataModelConstructor& ctor) { BindChatScreenState(ctor, state); }));
  }
  void TearDown() override {
    DataModelHost::Instance().Clear();
    if (context) {
      ui::RemoveContext("scrollbar-wide-test");
    }
    if (initialized) {
      ui::Shutdown();
    }
    ui::SetRenderInterface(nullptr);
  }
  static std::string Path(const char* relative) { return std::string(PP_BROWSER_ASSETS_DIR) + "/" + relative; }

  static std::string Sheets() {
    return Asset("themes/foundation.rcss") + Asset("themes/components.rcss") + Asset("themes/wide.rcss") +
           Asset("themes/colors-light.rcss");
  }

  /** The wide chat page, `rows` messages long, in a column `column_dp` wide at the window's right edge. */
  void LoadChat(const int column_dp, const int rows) {
    state.use_messages_layout = true;
    state.has_turns = true;
    state.thread_title = "Ann Lee";
    state.show_call_actions = true;
    state.show_search = true;
    state.show_thread_menu = true;
    for (int i = 0; i < rows; ++i) {
      MessageDisplayRow row;
      row.message_id = "m" + std::to_string(i);
      row.row_class = i % 2 ? "message-row-user" : "message-row-peer";
      row.content_rml = "<div class=\"bubble bubble-user\"><p class=\"bubble-text\">Message number " +
                        std::to_string(i) + " with a little text in it</p></div>";
      row.has_actions = true;
      state.messages.push_back(row);
    }
    const std::string page = LocalizationService::Instance().LocalizeText(Asset("views/chat_wide.rml"));
    const std::string rml =
        "<rml><head><style>" + Sheets() +
        "</style></head><body style=\"padding: 0; font-family: Inter; font-size: 15dp;\">"
        "<div class=\"shell-body shell-body--wide\" style=\"position: absolute; top: 0; left: 0; width: " +
        std::to_string(column_dp) +
        "dp; height: 700dp;\"><div class=\"shell-layer shell-layer-base\">"
        "<div id=\"col\" class=\"shell-pane shell-pane-primary\" style=\"width: " +
        std::to_string(column_dp) + "dp; height: 700dp;\"><div class=\"shell-pane-body\">" + page +
        "</div></div></div></div></body></rml>";
    Show(rml);
  }

  /** A list in the wide layout: the real class (a sidebar list), enough rows to scroll, at the window's right edge. */
  void LoadList(const char* css_class, const int width_dp, const int rows) {
    std::string items;
    for (int i = 0; i < rows; ++i) {
      items += "<div style=\"height: 56dp;\">Row " + std::to_string(i) + "</div>";
    }
    const std::string rml = "<rml><head><style>" + Sheets() +
                            "</style></head><body style=\"padding: 0; font-family: Inter; font-size: 15dp;\">"
                            "<div class=\"shell-body shell-body--wide\" style=\"position: absolute; top: 0; left: 0; "
                            "width: " +
                            std::to_string(width_dp) + "dp; height: 600dp;\"><div class=\"" + css_class +
                            "\" style=\"width: " + std::to_string(width_dp) + "dp; height: 600dp;\">" + items +
                            "</div></div></body></rml>";
    Show(rml);
  }

  /** A list on the phone: the real class inside a compact layer, enough rows to scroll. */
  void LoadCompactList(const char* css_class, const int width_dp, const int rows) {
    std::string items;
    for (int i = 0; i < rows; ++i) {
      items += "<div style=\"height: 56dp;\">Row " + std::to_string(i) + "</div>";
    }
    Show("<rml><head><style>" + Sheets() +
         "</style></head><body style=\"padding: 0; font-family: Inter; font-size: 15dp;\">"
         "<div class=\"shell-body\" style=\"position: absolute; top: 0; left: 0; width: " +
         std::to_string(width_dp) +
         "dp; height: 600dp;\"><div class=\"shell-layer shell-layer-compact\"><div class=\"" + css_class +
         "\" style=\"width: " + std::to_string(width_dp) + "dp; height: 600dp;\">" + items +
         "</div></div></div></body></rml>");
  }

  static bool IsScrollbarPart(ui::Element* e) {
    if (!e) {
      return false;
    }
    const std::string tag = e->GetTagName();
    return tag.rfind("scrollbar", 0) == 0 || tag.rfind("slider", 0) == 0;
  }

  /** The scroller's right-hand 8dp strip takes no pointer input as a scrollbar: not under the thumb, nor under the
   *  track below it; a tap on the track and a press-drag from the thumb leave the content where it is. */
  void ExpectInertStrip(ui::Element* scroller) {
    ASSERT_NE(scroller, nullptr);
    ASSERT_GT(scroller->Scroll().GetScrollHeight(), scroller->GetClientHeight()) << "the scroller has to overflow";
    const Bar bar = BarOf(scroller);
    ASSERT_NE(bar.slider, nullptr);
    const Box s = BoxOf(scroller);
    const float x = s.right - 4.f;
    const Box thumb = BoxOf(bar.slider);
    for (const float y : {thumb.CenterY(), s.bottom - 20.f}) {
      ui::Element* hit = context->GetElementAtPoint({x, y});
      EXPECT_FALSE(IsScrollbarPart(hit)) << "under (" << x << ", " << y
                                         << "): " << (hit ? hit->GetTagName() + "." + hit->GetClassNames() : "nothing");
    }
    const float before = scroller->Scroll().GetScrollTop();
    Drag(x, s.bottom - 20.f, 0.f); // a tap on the track below the thumb
    EXPECT_FLOAT_EQ(scroller->Scroll().GetScrollTop(), before) << "a tap in the right strip pages the list";
    Drag(x, thumb.CenterY(), 60.f); // a press-drag that starts on the thumb
    EXPECT_FLOAT_EQ(scroller->Scroll().GetScrollTop(), before) << "a drag from the right strip drags the thumb";
  }

  void Show(const std::string& rml) {
    document = context->LoadDocumentFromMemory(rml);
    ASSERT_NE(document, nullptr);
    document->Show();
    context->Update();
    context->Update();
  }

  static Box BoxOf(ui::Element* element) {
    const ui::Vector2f at = element->GetAbsoluteOffset(ui::BoxArea::Border);
    const ui::Vector2f size = element->GetBox().GetSize(ui::BoxArea::Border);
    return {at.x, at.y, at.x + size.x, at.y + size.y};
  }

  /** The painted part of a slider: its padding box, inside the transparent side borders that only widen the grab area. */
  static Box PillOf(ui::Element* slider) {
    Box b = BoxOf(slider);
    b.left += slider->GetBox().GetEdge(ui::BoxArea::Border, ui::BoxEdge::Left);
    b.right -= slider->GetBox().GetEdge(ui::BoxArea::Border, ui::BoxEdge::Right);
    return b;
  }

  ui::Element* First(const char* cls) {
    ui::ElementList found;
    document->GetElementsByClassName(found, cls);
    return found.empty() ? nullptr : found[0];
  }

  /** The vertical scrollbar's parts of a scroller; fails the test if the scroller has none. */
  struct Bar {
    ui::Element* scrollbar = nullptr;
    ui::Element* slider = nullptr;
  };
  Bar BarOf(ui::Element* scroller) {
    Bar bar;
    bar.scrollbar = scroller->Scroll().GetScrollbar(ui::ElementScroll::VERTICAL);
    if (bar.scrollbar) {
      for (int i = 0; i < bar.scrollbar->GetNumChildren(true); ++i) {
        if (bar.scrollbar->GetChild(i)->GetTagName() == "sliderbar") {
          bar.slider = bar.scrollbar->GetChild(i);
        }
      }
    }
    return bar;
  }

  /** Mouse: move onto (x, y), press, move to (x, y + dy), release. */
  void Drag(const float x, const float y, const float dy) {
    context->ProcessMouseMove(static_cast<int>(x), static_cast<int>(y), 0);
    context->Update();
    context->ProcessMouseButtonDown(0, 0);
    context->Update();
    for (float step = 1.f; step <= 4.f; step += 1.f) {
      context->ProcessMouseMove(static_cast<int>(x), static_cast<int>(y + dy * step / 4.f), 0);
      context->Update();
    }
    context->ProcessMouseButtonUp(0, 0);
    context->Update();
  }

  NullRender renderer;
  bool initialized = false;
  ui::Context* context = nullptr;
  ui::ElementDocument* document = nullptr;
  ChatScreenState state;
};

TEST_F(ScrollbarWideTest, TranscriptBarHasItsBoxAndDragsTheTranscript) {
  LoadChat(900, 80);
  ui::Element* messages = First("messages");
  ASSERT_NE(messages, nullptr);
  ASSERT_GT(messages->Scroll().GetScrollHeight(), messages->GetClientHeight()) << "the transcript has to overflow";
  const Bar bar = BarOf(messages);
  ASSERT_NE(bar.scrollbar, nullptr);
  ASSERT_NE(bar.slider, nullptr);
  const Box b = BoxOf(bar.slider);
  EXPECT_FLOAT_EQ(PillOf(bar.slider).W(), 6.f) << "the drawn thumb is 6dp wide";
  EXPECT_FLOAT_EQ(b.W(), 14.f) << "and the sliderbar that takes the press is 14dp wide";
  EXPECT_GT(b.H(), 20.f);
  EXPECT_FLOAT_EQ(BoxOf(messages).right - PillOf(bar.slider).right, kThumbFromEdgeDp)
      << "the drawn thumb ends 5dp from the transcript's right edge";
  EXPECT_FLOAT_EQ(BoxOf(messages).right, b.right) << "and the grab area runs on to the edge";

  // Mid-transcript, so the thumb is clear of the header and the composer strips.
  messages->Scroll().SetScrollTop(messages->Scroll().GetScrollHeight() / 4.f);
  context->Update();
  const Box t = BoxOf(bar.slider);
  ui::Element* hit = context->GetElementAtPoint({t.CenterX(), t.CenterY()});
  EXPECT_EQ(hit, bar.slider) << "what is under the middle of the thumb: "
                             << (hit ? hit->GetTagName() + "." + hit->GetClassNames() : "nothing");

  const float before = messages->Scroll().GetScrollTop();
  Drag(t.CenterX(), t.CenterY(), 60.f);
  EXPECT_GT(messages->Scroll().GetScrollTop(), before) << "dragging the thumb 60px down scrolls the transcript";
}

TEST_F(ScrollbarWideTest, ListBarHasItsBoxAndDragsTheList) {
  LoadList("sidebar-sessions", 320, 40);
  ui::Element* list = First("sidebar-sessions");
  ASSERT_NE(list, nullptr);
  ASSERT_GT(list->Scroll().GetScrollHeight(), list->GetClientHeight());
  const Bar bar = BarOf(list);
  ASSERT_NE(bar.slider, nullptr);
  const Box t = BoxOf(bar.slider);
  EXPECT_FLOAT_EQ(PillOf(bar.slider).W(), 3.f) << "the drawn thumb is 3dp wide";
  EXPECT_FLOAT_EQ(t.W(), 12.f) << "and the sliderbar that takes the press is 12dp wide";
  EXPECT_FLOAT_EQ(BoxOf(list).right - PillOf(bar.slider).right, kThumbFromEdgeDp)
      << "the drawn thumb ends 5dp from the list's right edge";
  EXPECT_FLOAT_EQ(BoxOf(list).right, t.right) << "and the grab area runs on to the edge";
  ui::Element* hit = context->GetElementAtPoint({t.CenterX(), t.CenterY()});
  EXPECT_EQ(hit, bar.slider);
  const float before = list->Scroll().GetScrollTop();
  Drag(t.CenterX(), t.CenterY(), 60.f);
  EXPECT_GT(list->Scroll().GetScrollTop(), before);
}

// Root cause of "the mouse cannot select the bar": Context::UpdateHoverChain runs the hit through
// PreferContentOverScrollbar (pp-cpp-ui src/dom/Context.cpp), which hands the press to whatever lies under the bar when
// the bar is ignored. A scrollbar sits inside its scroller, so that is always the scroller itself: no press ever
// lands on the bar, whatever its width, so the thumb never gets the drag. Checked on the engine's own 16dp bar.
TEST_F(ScrollbarWideTest, EngineHoverNeverLandsOnAScrollbarEvenTheDefaultOne) {
  std::string items;
  for (int i = 0; i < 40; ++i) {
    items += "<div style=\"height: 56dp;\">Row " + std::to_string(i) + "</div>";
  }
  Show("<rml><head><style>" + Asset("themes/foundation.rcss") +
       "scrollbarvertical { pointer-events: auto; } #l { width: 300dp; height: 600dp; overflow-y: auto; }"
       "</style></head><body style=\"padding: 0; font-family: Inter; font-size: 15dp;\"><div id=\"l\">" +
       items + "</div></body></rml>");
  ui::Element* list = document->GetElementById("l");
  ASSERT_NE(list, nullptr);
  const Bar bar = BarOf(list);
  ASSERT_NE(bar.slider, nullptr);
  const Box t = BoxOf(bar.slider);
  ASSERT_EQ(context->GetElementAtPoint({t.CenterX(), t.CenterY()}), bar.slider) << "the plain hit test finds the thumb";
  context->ProcessMouseMove(static_cast<int>(t.CenterX()), static_cast<int>(t.CenterY()), 0);
  context->Update();
  ui::Element* hover = context->GetHoverElement();
  EXPECT_EQ(hover, bar.slider) << "a mouse over the thumb hovers: "
                               << (hover ? hover->GetTagName() + "#" + hover->GetId() : "nothing");
  ui::Element* under = context->GetElementAtPoint({t.CenterX(), t.CenterY()}, bar.scrollbar);
  EXPECT_EQ(under, list)
      << "(fact, not a failure) with the bar ignored, what is left under the thumb is the scroller itself";
}

// Control (opted in to pointer input, since foundation.rcss makes bars inert): the same mouse sequence on the engine's default 16dp bar (no wide.rcss) and on a 3dp bar made by hand.
TEST_F(ScrollbarWideTest, ControlDefaultAndHandMadeBarsDrag) {
  for (const char* style :
       {"",
        "scrollbarvertical { width: 3dp; } scrollbarvertical sliderbar { width: 3dp; } "
        "scrollbarvertical sliderarrowdec, scrollbarvertical sliderarrowinc { width: 0; height: 0; }"}) {
    std::string items;
    for (int i = 0; i < 40; ++i) {
      items += "<div style=\"height: 56dp;\">Row " + std::to_string(i) + "</div>";
    }
    Show(std::string("<rml><head><style>") + Asset("themes/foundation.rcss") +
         "scrollbarvertical { pointer-events: auto; } #l { width: 300dp; height: 600dp; overflow-y: auto; } " + style +
         "</style></head><body style=\"padding: 0; font-family: Inter; font-size: 15dp;\"><div id=\"l\">" + items +
         "</div></body></rml>");
    ui::Element* list = document->GetElementById("l");
    ASSERT_NE(list, nullptr);
    const Bar bar = BarOf(list);
    ASSERT_NE(bar.slider, nullptr);
    const Box t = BoxOf(bar.slider);
    const float before = list->Scroll().GetScrollTop();
    Drag(t.CenterX(), t.CenterY(), 60.f);
    EXPECT_GT(list->Scroll().GetScrollTop(), before) << "bar width " << t.W() << " style '" << style << "'";
    document->Close();
    context->Update();
  }
}

// A transcript opens scrolled to the newest message and the track runs under the 64dp header (top: -64dp) and the
// composer strip: what is under the thumb there?
TEST_F(ScrollbarWideTest, TranscriptThumbAtTheTwoEndsIsNotCoveredBySomethingElse) {
  LoadChat(900, 80);
  ui::Element* messages = First("messages");
  ASSERT_NE(messages, nullptr);
  const Bar bar = BarOf(messages);
  ASSERT_NE(bar.slider, nullptr);
  for (const bool bottom : {true, false}) {
    messages->Scroll().SetScrollTop(bottom ? messages->Scroll().GetScrollHeight() : 0.f);
    context->Update();
    const Box t = BoxOf(bar.slider);
    ui::Element* hit = context->GetElementAtPoint({t.CenterX(), t.CenterY()});
    EXPECT_EQ(hit, bar.slider) << (bottom ? "scrolled to the newest" : "scrolled to the oldest") << ": thumb y "
                               << t.top << ".." << t.bottom << ", under its middle: "
                               << (hit ? hit->GetTagName() + "." + hit->GetClassNames() : "nothing");
  }
}

// The window's right edge is a resize handle (DesktopWindowChrome's SDL hit test, 5dp): a press there never reaches
// the UI. A scroller that is the right-most thing in the window must keep its whole sliderbar (the part that takes a
// press) of its DRAWN part outside that band (the transparent grab area may run on into it), and the rows must not
// slide under the bar.
TEST_F(ScrollbarWideTest, TranscriptBarAtTheWindowEdgeIsOutsideTheResizeBand) {
  constexpr int kWindowRight = 900; // the chat column is the right-most pane and ends at the window edge
  LoadChat(kWindowRight, 80);
  ui::Element* messages = First("messages");
  ASSERT_NE(messages, nullptr);
  const Bar bar = BarOf(messages);
  ASSERT_NE(bar.slider, nullptr);
  const Box t = BoxOf(bar.slider);
  const Box pill = PillOf(bar.slider);
  EXPECT_LE(pill.right, kWindowRight - kResizeBandDp)
      << "the drawn thumb spans " << pill.left << ".." << pill.right << " dp, the resize band starts at "
      << kWindowRight - kResizeBandDp;
  // The rows stop where the bar's gutter starts: the bar overlaps no row.
  ui::Element* row = First("message-row");
  ASSERT_NE(row, nullptr);
  EXPECT_LE(BoxOf(row).right, t.left) << "a row reaches " << BoxOf(row).right << ", the bar starts at " << t.left;
  EXPECT_FLOAT_EQ(kWindowRight - pill.right, kThumbFromEdgeDp) << "the drawn thumb is 5dp from the window edge";
}

TEST_F(ScrollbarWideTest, ListBarAtTheWindowEdgeIsOutsideTheResizeBand) {
  constexpr int kWindowRight = 600;
  LoadList("settings-wide-scroll", kWindowRight, 40);
  ui::Element* list = First("settings-wide-scroll");
  ASSERT_NE(list, nullptr);
  const Bar bar = BarOf(list);
  ASSERT_NE(bar.slider, nullptr);
  const Box t = BoxOf(bar.slider);
  const Box pill = PillOf(bar.slider);
  EXPECT_LE(pill.right, kWindowRight - kResizeBandDp)
      << "the drawn thumb spans " << pill.left << ".." << pill.right << " dp, the resize band starts at "
      << kWindowRight - kResizeBandDp;
  EXPECT_FLOAT_EQ(kWindowRight - pill.right, kThumbFromEdgeDp);
  ui::Element* row = list->GetChild(0);
  ASSERT_NE(row, nullptr);
  EXPECT_LE(BoxOf(row).right, t.left) << "a row reaches " << BoxOf(row).right << ", the bar starts at " << t.left;
}

// The top end of the transcript: the track runs under the 64dp header unless the bar starts below it. At the oldest
// message the thumb's top must be clear of the header and what is under its middle must be the sliderbar.
TEST_F(ScrollbarWideTest, TranscriptThumbAtTheOldestEndIsBelowTheHeader) {
  LoadChat(900, 80);
  ui::Element* messages = First("messages");
  ASSERT_NE(messages, nullptr);
  const Bar bar = BarOf(messages);
  ASSERT_NE(bar.slider, nullptr);
  messages->Scroll().SetScrollTop(0.f);
  context->Update();
  const Box t = BoxOf(bar.slider);
  ui::Element* header = First("bar-material");
  ASSERT_NE(header, nullptr);
  const Box h = BoxOf(header);
  EXPECT_GE(t.top, h.bottom - 0.5f) << "thumb top " << t.top << ", header bottom " << h.bottom;
  ui::Element* hit = context->GetElementAtPoint({t.CenterX(), t.CenterY()});
  EXPECT_EQ(hit, bar.slider) << "under the thumb's middle: "
                             << (hit ? hit->GetTagName() + "." + hit->GetClassNames() : "nothing");
  // And it drags from there.
  const float before = messages->Scroll().GetScrollTop();
  Drag(t.CenterX(), t.CenterY(), 60.f);
  EXPECT_GT(messages->Scroll().GetScrollTop(), before);
}

// Grab area: only the sliderbar itself is draggable, so it is wider than the painted thumb: a press left of the
// painted part (still inside the sliderbar) drags.
TEST_F(ScrollbarWideTest, ListThumbDragsFromBesideThePaintedPart) {
  LoadList("sidebar-sessions", 320, 40);
  ui::Element* list = First("sidebar-sessions");
  ASSERT_NE(list, nullptr);
  const Bar bar = BarOf(list);
  ASSERT_NE(bar.slider, nullptr);
  const Box pill = PillOf(bar.slider);
  const float before = list->Scroll().GetScrollTop();
  Drag(pill.left - 3.f, pill.CenterY(), 60.f);
  EXPECT_GT(list->Scroll().GetScrollTop(), before) << "pressed 3dp left of the painted thumb (" << pill.left << ")";
}

TEST_F(ScrollbarWideTest, TranscriptThumbDragsFromBesideThePaintedPart) {
  LoadChat(900, 80);
  ui::Element* messages = First("messages");
  ASSERT_NE(messages, nullptr);
  const Bar bar = BarOf(messages);
  ASSERT_NE(bar.slider, nullptr);
  messages->Scroll().SetScrollTop(messages->Scroll().GetScrollHeight() / 4.f);
  context->Update();
  const Box pill = PillOf(bar.slider);
  const float before = messages->Scroll().GetScrollTop();
  Drag(pill.left - 2.5f, pill.CenterY(), 60.f);
  EXPECT_GT(messages->Scroll().GetScrollTop(), before)
      << "pressed 2.5dp left of the painted thumb (" << pill.left << ")";
}

// Feedback: the A-Z index and the contacts list's scrollbar crowded each other. A list with the index has no bar (the
// index is the way around): nothing in its right-hand strip takes a press, no gutter is reserved, a letter takes its
// own presses, and the list still scrolls (wheel, programmatic offset).
TEST_F(ScrollbarWideTest, ContactsListWithTheIndexHasNoScrollbar) {
  std::string rows;
  for (int i = 0; i < 40; ++i) {
    rows += "<div class=\"contacts-row\">Contact " + std::to_string(i) + "</div>";
  }
  std::string letters;
  for (char c = 'A'; c <= 'Z'; ++c) {
    letters += std::string("<p class=\"contacts-index-letter\">") + c + "</p>";
  }
  Show("<rml><head><style>" + Sheets() +
       "</style></head><body style=\"padding: 0; font-family: Inter; font-size: 15dp;\">"
       "<div class=\"shell-body shell-body--wide\" style=\"position: absolute; top: 0; left: 0; width: 320dp; "
       "height: 700dp;\"><div class=\"contacts-panel contacts-panel--wide\">"
       "<div class=\"contacts-list-view contacts-wide-scroll root-scroll\">" +
       rows + "</div><div class=\"contacts-index\">" + letters + "</div></div></div></body></rml>");
  ui::Element* scroller = First("contacts-wide-scroll");
  ASSERT_NE(scroller, nullptr);
  ASSERT_GT(scroller->Scroll().GetScrollHeight(), scroller->GetClientHeight()) << "the list has to overflow";
  const Box s = BoxOf(scroller);
  const Box row = BoxOf(First("contacts-row"));
  // 8dp of the scroller's padding, and no reserved bar lane (it was 12dp more with the styled bar).
  EXPECT_FLOAT_EQ(s.right - row.right, 8.f) << "rows end at " << row.right << ", the list at " << s.right;
  for (const float y : {50.f, 300.f, 650.f}) {
    for (const float dx : {1.f, 4.f, 8.f}) {
      ui::Element* hit = context->GetElementAtPoint({s.right - dx, y});
      EXPECT_FALSE(IsScrollbarPart(hit)) << "(" << s.right - dx << ", " << y
                                         << "): " << (hit ? hit->GetTagName() + "." + hit->GetClassNames() : "nothing");
    }
  }
  const float before = scroller->Scroll().GetScrollTop();
  Drag(s.right - 4.f, 200.f, 60.f);
  EXPECT_FLOAT_EQ(scroller->Scroll().GetScrollTop(), before) << "a drag in the right strip scrolled the list";
  scroller->Scroll().SetScrollTop(120.f);
  context->Update();
  EXPECT_FLOAT_EQ(scroller->Scroll().GetScrollTop(), 120.f);
  context->ProcessMouseMove(100, 300, 0);
  context->ProcessMouseWheel({0.f, 1.f}, 0);
  context->Update();
  EXPECT_GT(scroller->Scroll().GetScrollTop(), 120.f) << "the wheel no longer scrolls the list";

  ui::ElementList found;
  document->GetElementsByClassName(found, "contacts-index-letter");
  ASSERT_EQ(found.size(), 26u);
  const Box m = BoxOf(found[12]);
  ui::Element* hit = context->GetElementAtPoint({m.CenterX(), m.CenterY()});
  EXPECT_EQ(hit, found[12]) << "a press on a letter lands on "
                            << (hit ? hit->GetTagName() + "." + hit->GetClassNames() : "nothing");
}

// The thumb takes a slightly stronger colour while the pointer is over it (sliderbar:hover in colors.rcss.tmpl).
TEST_F(ScrollbarWideTest, ThumbIsStrongerWhileHovered) {
  context->ActivateTheme("light", true); // the colour file's rules sit under @media (theme: light)
  LoadList("sidebar-sessions", 320, 40);
  ui::Element* list = First("sidebar-sessions");
  ASSERT_NE(list, nullptr);
  const Bar bar = BarOf(list);
  ASSERT_NE(bar.slider, nullptr);
  const auto alpha = [&] { return static_cast<int>(bar.slider->GetComputedValues().background_color().alpha); };
  const int rest = alpha();
  const Box t = BoxOf(bar.slider);
  context->ProcessMouseMove(static_cast<int>(t.CenterX()), static_cast<int>(t.CenterY()), 0);
  context->Update();
  EXPECT_GT(rest, 0) << "the thumb has a colour at rest";
  EXPECT_GT(alpha(), rest) << "alpha at rest " << rest << ", hovered " << alpha();
}

// pp-cpp-ui lets scrollbars take hover, click and drag. Only the deliberately styled desktop bars may: every other
// bar (the engine's invisible 16dp default, and the phone's width-0 ones the engine forces back to 16dp) stays inert.
TEST_F(ScrollbarWideTest, PhoneChatListScrollbarTakesNoPointerInput) {
  LoadCompactList("sidebar-sessions", 360, 40);
  ExpectInertStrip(First("sidebar-sessions"));
}

TEST_F(ScrollbarWideTest, PhoneZeroedPageScrollbarTakesNoPointerInput) {
  LoadCompactList("settings-list-view", 360, 40);
  ExpectInertStrip(First("settings-list-view"));
}

TEST_F(ScrollbarWideTest, UnstyledDesktopListScrollbarTakesNoPointerInput) {
  LoadList("ai-list-sessions", 320, 40);
  ExpectInertStrip(First("ai-list-sessions"));
}

TEST_F(ScrollbarWideTest, ComposerBarStillTakesHover) {
  std::string items;
  for (int i = 0; i < 30; ++i) {
    items += "<div style=\"height: 20dp;\">Line " + std::to_string(i) + "</div>";
  }
  Show("<rml><head><style>" + Sheets() +
       "</style></head><body style=\"padding: 0; font-family: Inter; font-size: 15dp;\">"
       "<div class=\"prompt-composer-input\" style=\"width: 300dp; height: 100dp; overflow-y: auto;\">" +
       items + "</div></body></rml>");
  ui::Element* box = First("prompt-composer-input");
  ASSERT_NE(box, nullptr);
  const Bar bar = BarOf(box);
  ASSERT_NE(bar.slider, nullptr);
  const Box t = BoxOf(bar.slider);
  ASSERT_EQ(context->GetElementAtPoint({t.CenterX(), t.CenterY()}), bar.slider);
  context->ProcessMouseMove(static_cast<int>(t.CenterX()), static_cast<int>(t.CenterY()), 0);
  context->Update();
  EXPECT_EQ(context->GetHoverElement(), bar.slider);
}

/** The whole wide shell (ShellLayoutRml's root: the chat pane, its floating composer strip, the real views), as the
 *  desktop shows a conversation, in a window `window_w` dp wide. */
class ScrollbarShellTest : public ScrollbarWideTest {
protected:
  static bool Intersects(const Box& a, const Box& b) {
    return a.left < b.right && b.left < a.right && a.top < b.bottom && b.top < a.bottom;
  }

  static void Fill(std::string& root, const std::string& id, const std::string& body) {
    const std::string empty = "id=\"" + id + "\"></div>";
    const size_t at = root.find(empty);
    ASSERT_NE(at, std::string::npos) << id;
    root.replace(at, empty.size(), "id=\"" + id + "\">" + body + "</div>");
  }

  void LoadShell(const int window_w, const bool ai, const int rows = 60, const bool all_keys = false) {
    state.use_messages_layout = true;
    state.has_turns = true;
    state.thread_title = "Ann Lee";
    state.thread_is_ai = ai;
    state.show_jump_to_latest = true;
    state.jump_to_latest_count = "3";
    for (int i = 0; i < rows; ++i) {
      MessageDisplayRow row;
      row.message_id = "m" + std::to_string(i);
      row.row_class = i % 2 ? "message-row-user" : "message-row-peer";
      row.content_rml = "<div class=\"bubble bubble-user\"><p class=\"bubble-text\">Message " + std::to_string(i) +
                        " with a little text in it</p></div>";
      state.messages.push_back(row);
    }
    ShellState shell;
    shell.layout_mode = LayoutMode::Expanded;
    shell.nav_tab = ai ? NavTab::Home : NavTab::Sessions;
    shell.panes.push_back({.spec = {.key = "chat", .rml_path = "views/chat.rml", .provides_composer = true}, .id = 1});
    shell.primary_pane_key = "chat";
    std::string root = ShellLayoutRml(shell, false, "").ShellRoot();
    Fill(root, "pane-body-chat", Asset("views/chat_wide.rml"));
    std::string composer = Asset("views/composer_wide.rml");
    if (all_keys) { // no data model here: the keys that show only on a bound flag (+, camera, microphone) are made plain
      for (const char* gate : {"data-if=\"show_attach_button && !voice_recording && !voice_finishing\"",
                               "data-if=\"show_capture && !voice_recording\"",
                               "data-if=\"(show_voice || voice_entry_off) && (draft == '' || voice_recording)\""}) {
        const size_t at = composer.find(gate);
        ASSERT_NE(at, std::string::npos) << gate;
        composer.erase(at, std::string(gate).size());
      }
    }
    Fill(root, "pane-composer-chat", composer);
    const std::string rml =
        "<rml><head><style>" + Sheets() +
        "</style></head><body style=\"padding: 0; font-family: Inter; font-size: 15dp;\">"
        "<div class=\"shell-body shell-body--wide\" style=\"position: absolute; top: 0; left: 0; width: " +
        std::to_string(window_w) + "dp; height: 800dp;\">" + LocalizationService::Instance().LocalizeText(root) +
        "</div></body></rml>";
    Show(rml);
    for (int i = 0; i < 4; ++i) { // the frames of the real loop: the spacer and the jump button follow the panel
      ChatController::KeepClearOfComposer(document->QuerySelector("#pane-chat"), "pane-composer-chat");
      context->Update();
    }
  }
};

// Feedback: the composer covered the scrollbar. The transcript is an absolute scroller over the whole chat pane and the
// composer strip floats over the pane's bottom, so the track's lower end ran behind the card. The card, its strip and
// the scroll-to-latest button leave the scrollbar's lane clear, and the track runs down beside the card.
TEST_F(ScrollbarShellTest, ComposerAndJumpButtonLeaveTheTranscriptScrollbarLaneClear) {
  for (const int width : {900, 1280}) {
    for (const bool ai : {false, true}) {
      SCOPED_TRACE("window " + std::to_string(width) + (ai ? " AI chat" : " peer chat"));
      state = ChatScreenState{};
      LoadShell(width, ai);
      ui::Element* messages = First("messages");
      ASSERT_NE(messages, nullptr);
      ASSERT_GT(messages->Scroll().GetScrollHeight(), messages->GetClientHeight());
      const Bar bar = BarOf(messages);
      ASSERT_NE(bar.scrollbar, nullptr);
      const Box lane = BoxOf(bar.scrollbar);
      ui::Element* card = document->QuerySelector(".shell-pane-composer-bar > .bar-material");
      ui::Element* strip = document->QuerySelector(".shell-pane-composer-bar");
      ui::Element* jump = First("chat-jump-latest");
      ASSERT_NE(card, nullptr);
      ASSERT_NE(strip, nullptr);
      ASSERT_NE(jump, nullptr);
      EXPECT_FALSE(Intersects(BoxOf(card), lane)) << "card " << BoxOf(card).left << ".." << BoxOf(card).right
                                                  << ", scrollbar " << lane.left << ".." << lane.right;
      EXPECT_FALSE(Intersects(BoxOf(strip), lane)) << "the strip's box takes the press, so it stays off the lane too";
      EXPECT_FALSE(Intersects(BoxOf(jump), lane)) << "jump button " << BoxOf(jump).left << ".." << BoxOf(jump).right;
      EXPECT_GE(lane.bottom, BoxOf(card).bottom) << "the track runs down beside the card";
      // The thumb at the newest end sits beside the card and is what a press there lands on.
      messages->Scroll().SetScrollTop(messages->Scroll().GetScrollHeight());
      context->Update();
      const Box t = BoxOf(bar.slider ? bar.slider : BarOf(messages).slider);
      EXPECT_GT(t.bottom, BoxOf(card).top) << "at the newest end the thumb reaches down beside the card";
      ui::Element* hit = context->GetElementAtPoint({t.CenterX(), t.bottom - 4.f});
      EXPECT_EQ(hit, BarOf(messages).slider)
          << "under the thumb's lower end: " << (hit ? hit->GetTagName() + "." + hit->GetClassNames() : "nothing");
    }
  }
}

// Feedback: the desktop emoji button should be like the phone's (composer.rml): the accent-tinted round key, right of the
// text field. The phone's key carries the .prompt-icon-home-emoji icon (components.rcss, tinted in colors.rcss.tmpl).
TEST_F(ScrollbarShellTest, WideComposerEmojiButtonIsRightOfTheFieldAndWearsThePhonesLook) {
  context->ActivateTheme("light", true);
  LoadShell(1280, false);
  ui::Element* emoji = document->QuerySelector(".prompt-composer--wide .prompt-emoji-btn");
  ui::Element* input = document->QuerySelector("#draft-input");
  ui::Element* pill = document->QuerySelector(".prompt-composer--wide .prompt-composer-pill");
  ASSERT_NE(emoji, nullptr);
  ASSERT_NE(input, nullptr);
  ASSERT_NE(pill, nullptr);
  EXPECT_GE(BoxOf(emoji).left, BoxOf(input).right) << "the emoji key is to the right of the text field";
  EXPECT_GE(BoxOf(emoji).left, BoxOf(pill).right) << "and of its pill";
  // The same icon class as the phone's key: it is in composer.rml's emoji button, and the wide one has an element of it.
  const std::string phone = Asset("views/composer.rml");
  const size_t button = phone.find("class=\"prompt-emoji-btn\"");
  ASSERT_NE(button, std::string::npos);
  const size_t end = phone.find("</button>", button);
  ASSERT_NE(phone.substr(button, end - button).find("prompt-icon-home-emoji"), std::string::npos)
      << "the phone's key wears prompt-icon-home-emoji";
  ui::Element* icon = emoji->QuerySelector(".prompt-icon-home-emoji");
  ASSERT_NE(icon, nullptr) << "the wide key has the phone's icon element";
  EXPECT_NE(icon->GetComputedValues().display(), ui::Style::Display::None);
  EXPECT_GT(static_cast<int>(icon->GetComputedValues().background_color().alpha), 0) << "tinted round fill";
  EXPECT_FLOAT_EQ(icon->GetBox().GetSize(ui::BoxArea::Border).x, 32.f) << "the phone's 32dp circle";
}

// Feedback: the desktop microphone icon felt small (18dp glyph in the 40dp key; the emoji key's glyph is 24dp), and the
// "+" and the microphone gave no sign under the mouse. The icon is 24dp now, the key keeps its 40dp box, and the composer
// keys fill with the header buttons' hover fill (fill-2) under the pointer; the emoji key's tint gets stronger.
TEST_F(ScrollbarShellTest, WideComposerMicIconIsLargerAndKeysShowAHoverFill) {
  context->ActivateTheme("light", true);
  LoadShell(1280, false, 60, true);
  const auto find = [&](const char* selector) {
    ui::Element* e = document->QuerySelector(selector);
    EXPECT_NE(e, nullptr) << selector;
    return e;
  };
  ui::Element* mic = find(".prompt-composer--wide .prompt-mic-btn");
  ui::Element* micIcon = find(".prompt-composer--wide .prompt-mic-btn svg");
  ui::Element* emoji = find(".prompt-composer--wide .prompt-emoji-btn");
  ui::Element* emojiIcon = find(".prompt-composer--wide .prompt-emoji-btn .prompt-icon-home-emoji");
  ui::Element* plus = find(".prompt-composer--wide .prompt-attach-btn");
  ui::Element* camera = find(".prompt-composer--wide .prompt-capture-btn");
  ASSERT_TRUE(mic && micIcon && emoji && emojiIcon && plus && camera);
  EXPECT_FLOAT_EQ(micIcon->GetBox().GetSize(ui::BoxArea::Content).y, 24.f) << "as large as the emoji key's glyph";
  EXPECT_FLOAT_EQ(mic->GetBox().GetSize(ui::BoxArea::Border).x, 40.f) << "the key's hit box is unchanged";
  EXPECT_FLOAT_EQ(mic->GetBox().GetSize(ui::BoxArea::Border).y, 40.f);

  const auto fillAlpha = [](ui::Element* e) {
    return static_cast<int>(e->GetComputedValues().background_color().alpha);
  };
  const auto overIt = [&](ui::Element* e) {
    const Box b = BoxOf(e);
    context->ProcessMouseMove(static_cast<int>(b.CenterX()), static_cast<int>(b.CenterY()), 0);
    context->Update();
  };
  const auto away = [&] {
    context->ProcessMouseMove(2, 2, 0);
    context->Update();
  };
  for (ui::Element* key : {plus, mic, camera}) {
    away();
    const int rest = fillAlpha(key);
    overIt(key);
    EXPECT_GT(fillAlpha(key), rest) << key->GetClassNames() << ": hover fill " << fillAlpha(key) << " vs rest " << rest;
  }
  away();
  const int emojiRest = fillAlpha(emojiIcon);
  overIt(emoji);
  EXPECT_GT(fillAlpha(emojiIcon), emojiRest) << "the emoji tint is stronger under the pointer";
  // A greyed key (attach_disabled) shows no hover.
  away();
  plus->SetClass("prompt-entry-off", true);
  context->Update();
  const int offRest = fillAlpha(plus);
  overIt(plus);
  EXPECT_EQ(fillAlpha(plus), offRest) << "a disabled key takes no hover fill";
}

} // namespace
} // namespace pbr
