// Photo avatars on the call pages are round (the engine does not round an <img>, so the photo sits in a clip frame):
// the real markup of each avatar site (ShellCallChromeRml) on the real stylesheet, element boxes measured. The sites
// bind their photo with data-if / data-attr-src, which need the shell's data model, so the snippet is cut out of the
// generated page and its bindings are replaced by a plain src.
#include "gui/shell/ShellCallChromeRml.h"

#include <ui/core/Core.h>
#include <ui/dom/Context.h>
#include <ui/dom/ElementDocument.h>
#include <ui/paint/RenderInterface.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <map>
#include <regex>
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
  ui::TextureHandle LoadTexture(ui::Vector2i& size, const ui::String&) override {
    size = {200, 100}; // a wide photo: the frame, not the file, sets the size
    return 2;
  }
  ui::TextureHandle GenerateTexture(ui::Span<const ui::byte> data, ui::Vector2i size) override {
    generated.assign(data.begin(), data.end());
    generated_size = size;
    return 1;
  }
  void ReleaseTexture(ui::TextureHandle) override {}
  void EnableScissorRegion(bool) override {}
  void SetScissorRegion(ui::Rectanglei) override {}
  std::vector<ui::byte> generated; ///< the last texture an svg was drawn into (RGBA)
  ui::Vector2i generated_size{0, 0};
};

std::string ReadAll(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream out;
  out << in.rdbuf();
  std::string text = out.str();
  text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
  return text;
}

/** The `<div ...marker...>...</div>` (no nested div) of the first photo frame whose opening tag has `marker`; its
 * bindings become a plain photo. */
std::string Frame(const std::string& rml, const std::string& marker, const size_t from = 0) {
  const size_t at = rml.find(marker, from);
  if (at == std::string::npos) {
    return {};
  }
  const size_t open = rml.rfind("<div", at);
  const size_t close = rml.find("</div>", at);
  std::string frame = rml.substr(open, close + 6 - open);
  frame = std::regex_replace(frame, std::regex(" data-if=\"[^\"]*\""), "");
  frame = std::regex_replace(frame, std::regex("data-attr-src=\"[^\"]*\""), "src=\"photo.png\"");
  return frame;
}

/** The data-if expression of the first element whose opening tag has `marker`. */
std::string Condition(const std::string& rml, const std::string& marker) {
  const size_t at = rml.find(marker);
  if (at == std::string::npos) {
    return {};
  }
  const size_t open = rml.rfind('<', at);
  const size_t close = rml.find('>', at);
  const std::string tag = rml.substr(open, close - open);
  const size_t key = tag.find("data-if=\"");
  if (key == std::string::npos) {
    return {};
  }
  const size_t from = key + 9;
  return tag.substr(from, tag.find('"', from) - from);
}

/** Evaluates a data-if made of identifiers, `!`, `&&`, `||` and parentheses (what the call chrome uses). */
class Cond {
public:
  Cond(const std::string& text, const std::map<std::string, bool>& vars) : text_(text), vars_(vars) {}
  bool Value() {
    pos_ = 0;
    return Or();
  }

private:
  void Skip() {
    while (pos_ < text_.size() && text_[pos_] == ' ') {
      ++pos_;
    }
  }
  bool Eat(const char* token) {
    Skip();
    const std::string t = token;
    if (text_.compare(pos_, t.size(), t) == 0) {
      pos_ += t.size();
      return true;
    }
    return false;
  }
  bool Or() {
    bool v = And();
    while (Eat("||")) {
      const bool rhs = And();
      v = v || rhs;
    }
    return v;
  }
  bool And() {
    bool v = Not();
    while (Eat("&&")) {
      const bool rhs = Not();
      v = v && rhs;
    }
    return v;
  }
  bool Not() {
    if (Eat("!")) {
      return !Not();
    }
    if (Eat("(")) {
      const bool v = Or();
      Eat(")");
      return v;
    }
    Skip();
    const size_t start = pos_;
    while (pos_ < text_.size() &&
           (std::isalnum(static_cast<unsigned char>(text_[pos_])) || text_[pos_] == '_' || text_[pos_] == '.')) {
      ++pos_;
    }
    const std::string name = text_.substr(start, pos_ - start);
    const auto it = vars_.find(name);
    EXPECT_NE(it, vars_.end()) << "unknown variable " << name << " in " << text_;
    return it != vars_.end() && it->second;
  }
  std::string text_;
  std::map<std::string, bool> vars_;
  size_t pos_ = 0;
};

class CallAvatarLayoutTest : public testing::Test {
public: // the glyph helpers below measure through it
  void SetUp() override {
    ui::SetRenderInterface(&renderer);
    initialized = ui::Initialise();
    ASSERT_TRUE(initialized);
    context = ui::CreateContext("call-avatar-test", {800, 600});
    ASSERT_NE(context, nullptr);
  }
  void TearDown() override {
    if (context) {
      ui::RemoveContext("call-avatar-test");
    }
    if (initialized) {
      ui::Shutdown();
    }
    ui::SetRenderInterface(nullptr);
  }
  /** Shows `body` on the real stylesheets. */
  void Show(const std::string& body) {
    const std::string assets = PP_BROWSER_ASSETS_DIR;
    const std::string rml = "<rml><head><style>" + ReadAll(assets + "/themes/components.rcss") +
                            ReadAll(assets + "/themes/colors-light.rcss") +
                            "</style></head><body style=\"padding: 0;\">" + body + "</body></rml>";
    document =
        context->LoadDocumentFromMemory(rml, assets + "/views/call.rml"); // "../icons/" resolves to the real icons
    ASSERT_NE(document, nullptr);
    document->Show();
    context->Update();
    context->Update();
  }
  /** A round, square clip frame of `size`dp with its photo inside it. */
  void ExpectRoundPhoto(const char* frame_class, const float size, const char* what) {
    ui::ElementList frames;
    document->GetElementsByClassName(frames, frame_class);
    ASSERT_FALSE(frames.empty()) << what;
    ui::Element* frame = frames[0];
    const ui::Vector2f box = frame->GetBox().GetSize(ui::BoxArea::Border);
    EXPECT_FLOAT_EQ(box.x, size) << what;
    EXPECT_FLOAT_EQ(box.y, size) << what << ": square";
    EXPECT_NE(frame->GetComputedValues().overflow_x(), ui::Style::Overflow::Visible) << what << ": clips";
    EXPECT_FLOAT_EQ(frame->GetComputedValues().border_top_left_radius(), size / 2) << what;
    EXPECT_FLOAT_EQ(frame->GetComputedValues().border_bottom_right_radius(), size / 2) << what;
    ASSERT_EQ(frame->GetNumChildren(), 1) << what;
    ui::Element* img = frame->GetChild(0);
    EXPECT_EQ(img->GetTagName(), "img") << what;
    const ui::Vector2f photo = img->GetBox().GetSize(ui::BoxArea::Border);
    EXPECT_LE(photo.x, size) << what << ": the photo stays in its frame";
    EXPECT_LE(photo.y, size) << what;
    EXPECT_FLOAT_EQ(photo.x, size) << what << ": and fills it";
    EXPECT_FLOAT_EQ(photo.y, size) << what;
  }

  NullRender renderer;
  bool initialized = false;
  ui::Context* context = nullptr;
  ui::ElementDocument* document = nullptr;
};

ShellState PhonePage(const bool roster) {
  ShellState state;
  state.layout_mode = LayoutMode::Compact;
  state.call_in_progress.active = true;
  state.call_in_progress.peer_has_avatar = true;
  state.call_in_progress.peer_avatar_src = "photo.png";
  state.call_in_progress.show_roster = roster;
  state.call_in_progress.mode = roster ? CallChromeMode::Immersive : CallChromeMode::Expanded;
  return state;
}

/** The wide layout's picture in the call's chat (DEV/PLAN-desktop-call-ui.md C-2): the desktop's roster cards are there. */
std::string DesktopPicture(const bool roster) {
  ShellState state = PhonePage(roster);
  state.layout_mode = LayoutMode::Expanded;
  state.call_in_progress.thread_id = "t1";
  state.call_in_progress.stage_visible = true;
  return CallLiveSlotRml(state, /*in_call_chat=*/true);
}

TEST_F(CallAvatarLayoutTest, TheRingPairPhotosAreRoundFramesAtThePairSize) {
  ShellState state;
  state.layout_mode = LayoutMode::Compact;
  state.call_ring.active = true;
  const std::string rml = CallRingRml(state);
  const std::string me = Frame(rml, "call_ring_self_has_avatar");
  const std::string them = Frame(rml, "call_ring_has_avatar\"");
  ASSERT_FALSE(me.empty());
  ASSERT_FALSE(them.empty());
  Show(me + them);
  ui::ElementList frames;
  document->GetElementsByClassName(frames, "call-phone-avatar--pair");
  ASSERT_EQ(frames.size(), 2u) << "both of the pair";
  ExpectRoundPhoto("call-phone-avatar--pair", 76.f, "ring pair");
}

TEST_F(CallAvatarLayoutTest, TheInCallHeroPhotoIsARoundFrameAtTheBigSize) {
  const std::string rml = CallInProgressRml(PhonePage(false));
  const std::string hero = Frame(rml, "call-phone-avatar--photo call-phone-avatar--big");
  ASSERT_FALSE(hero.empty());
  Show(hero);
  ExpectRoundPhoto("call-phone-avatar--big", 120.f, "in-call hero");
}

TEST_F(CallAvatarLayoutTest, AGroupTilePhotoIsARoundFrameInTheGridTheSpotlightAndTheStrip) {
  const std::string rml = CallInProgressRml(PhonePage(true));
  const std::string tile = Frame(rml, "call-phone-avatar--photo call-phone-avatar--tile");
  ASSERT_FALSE(tile.empty());
  Show(tile);
  ExpectRoundPhoto("call-phone-avatar--tile", 72.f, "grid tile");
  Show("<div class=\"call-phone-tile call-phone-tile--spotlit\">" + tile + "</div>");
  ExpectRoundPhoto("call-phone-avatar--tile", 120.f, "spotlit tile");
  Show("<div class=\"call-phone-tile call-phone-tile--strip\">" + tile + "</div>");
  ExpectRoundPhoto("call-phone-avatar--tile", 44.f, "strip tile");
}

TEST_F(CallAvatarLayoutTest, ADesktopRosterPhotoIsARoundFrameInTheGridTheSpotlightAndTheStrip) {
  const std::string rml = DesktopPicture(true);
  const std::string card = Frame(rml, "shell-call-peer-avatar shell-call-peer-avatar--photo\" data-if=\"p.has_avatar");
  ASSERT_FALSE(card.empty());
  Show("<div class=\"shell-call-peer-card\">" + card + "</div>");
  ExpectRoundPhoto("shell-call-peer-avatar", 56.f, "desktop grid card");
  Show("<div class=\"shell-call-peer-card shell-call-peer-card--spotlit\">" + card + "</div>");
  ExpectRoundPhoto("shell-call-peer-avatar", 96.f, "desktop spotlit card");
  Show("<div class=\"shell-call-peer-card shell-call-peer-card--strip\">" + card + "</div>");
  ExpectRoundPhoto("shell-call-peer-avatar", 40.f, "desktop strip card");
}

// The wide in-call card's avatar and the 1:1 picture's "camera off" avatar: the peer's photo in a round frame (56 / 120dp),
// else their letter on their colour.
TEST_F(CallAvatarLayoutTest, TheDesktopCardAndPictureShowThePeersPhotoInARoundFrame) {
  ShellState state = PhonePage(false);
  state.layout_mode = LayoutMode::Expanded;
  state.call_in_progress.peer_avatar_letter = "B";
  const std::string card = CallLiveSlotRml(state, false);
  const std::string frame = Frame(card, "call-live-avatar--photo call-live-avatar--card");
  ASSERT_FALSE(frame.empty());
  Show(frame);
  ExpectRoundPhoto("call-live-avatar--card", 56.f, "desktop in-call card");
  const std::string big = Frame(DesktopPicture(false), "call-live-avatar--photo call-live-avatar--big");
  ASSERT_FALSE(big.empty());
  Show(big);
  ExpectRoundPhoto("call-live-avatar--big", 120.f, "desktop picture, their camera off");
  state.call_in_progress.peer_has_avatar = false;
  state.call_in_progress.peer_avatar_tone = 3;
  const std::string letter = CallLiveSlotRml(state, false);
  EXPECT_NE(letter.find("call-live-avatar avatar-tone-3 call-live-avatar--card\"><p class=\"avatar-letter\">B</p>"),
            std::string::npos);
}

// The letter and the photo of one participant are alternatives: never both (a local user with a photo and the camera
// off used to get both frames stacked), and exactly one while no video fills the card.
TEST_F(CallAvatarLayoutTest, ARosterCardShowsExactlyOneOfLetterAndPhotoOnTheDesktop) {
  const std::string rml = DesktopPicture(true);
  const std::string letter = Condition(rml, "class=\"shell-call-peer-avatar\" ");
  const std::string photo = Condition(rml, "shell-call-peer-avatar--photo\" data-if=");
  ASSERT_FALSE(letter.empty());
  ASSERT_FALSE(photo.empty());
  for (const bool local : {true, false}) {
    for (const bool has : {true, false}) {
      for (const bool video : {true, false}) { // the local preview, or the remote video
        const std::map<std::string, bool> vars = {{"p.is_local", local},
                                                  {"p.has_avatar", has},
                                                  {"p.has_remote_video", !local && video},
                                                  {"call_in_progress_local_preview", local && video}};
        const bool l = Cond(letter, vars).Value();
        const bool ph = Cond(photo, vars).Value();
        EXPECT_FALSE(l && ph) << "local=" << local << " photo=" << has << " video=" << video;
        EXPECT_EQ(l || ph, !video) << "local=" << local << " photo=" << has << " video=" << video;
        EXPECT_EQ(ph, !video && has);
      }
    }
  }
}

TEST_F(CallAvatarLayoutTest, APhoneTileShowsExactlyOneOfSilhouetteLetterAndPhoto) {
  const std::string rml = CallInProgressRml(PhonePage(true));
  const std::string unknown = Condition(rml, "call-phone-avatar--unknown avatar-tone-0 call-phone-avatar--tile");
  const std::string letter = Condition(rml, "class=\"call-phone-avatar call-phone-avatar--tile\"");
  const std::string photo = Condition(rml, "call-phone-avatar--photo call-phone-avatar--tile");
  ASSERT_FALSE(unknown.empty());
  ASSERT_FALSE(letter.empty());
  ASSERT_FALSE(photo.empty());
  for (const bool local : {true, false}) {
    for (const bool has : {true, false}) {
      for (const bool is_unknown : {true, false}) {
        if (has && is_unknown) {
          continue; // CallRosterCache: avatar_unknown = caller.unknown && !has_avatar
        }
        for (const bool video : {true, false}) {
          const std::map<std::string, bool> vars = {{"p.is_local", local},
                                                    {"p.has_avatar", has},
                                                    {"p.avatar_unknown", is_unknown},
                                                    {"p.has_remote_video", !local && video},
                                                    {"call_in_progress_local_preview", local && video}};
          const int shown = static_cast<int>(Cond(unknown, vars).Value()) +
                            static_cast<int>(Cond(letter, vars).Value()) + static_cast<int>(Cond(photo, vars).Value());
          EXPECT_EQ(shown, video ? 0 : 1) << "local=" << local << " photo=" << has << " unknown=" << is_unknown;
        }
      }
    }
  }
}

TEST_F(CallAvatarLayoutTest, TheRingAvatarsAreAlternativesToo) {
  ShellState state;
  state.layout_mode = LayoutMode::Compact;
  state.call_ring.active = true;
  const std::string rml = CallRingRml(state);
  const std::string self_photo = Condition(rml, "call-phone-avatar--photo call-phone-avatar--pair");
  const std::string self_letter = Condition(rml, "call-phone-avatar--pair\" data-if=\"!call_ring_self_has_avatar");
  EXPECT_EQ(self_photo, "call_ring_self_has_avatar");
  EXPECT_EQ(self_letter, "!call_ring_self_has_avatar");
  const std::string unknown = Condition(rml, "call-phone-avatar--unknown avatar-tone-0 call-phone-avatar--pair");
  const std::string photo =
      Condition(rml, "call-phone-avatar--photo call-phone-avatar--pair\" data-if=\"!call_ring_awaiting");
  const std::string letter = Condition(
      rml,
      "call-phone-avatar--pair\" data-if=\"!call_ring_awaiting_invite && !call_ring_caller_unknown && !call_ring_has");
  for (const bool awaiting : {true, false}) {
    for (const bool stranger : {true, false}) {
      for (const bool has : {true, false}) {
        const std::map<std::string, bool> vars = {{"call_ring_awaiting_invite", awaiting},
                                                  {"call_ring_caller_unknown", stranger},
                                                  {"call_ring_has_avatar", has}};
        EXPECT_EQ(static_cast<int>(Cond(unknown, vars).Value()) + static_cast<int>(Cond(photo, vars).Value()) +
                      static_cast<int>(Cond(letter, vars).Value()),
                  1);
      }
    }
  }
}

// A held or reconnecting card dims its avatar: `opacity` is an inherited property in this engine (ui
// StyleSheetSpecification.cpp: RegisterProperty(Opacity, "opacity", "1", inherited = true)) and the <img> paints with
// its own computed opacity (widgets/ElementImage.cpp), so the dimmed frame dims the photo inside it.
TEST_F(CallAvatarLayoutTest, ADimmedFrameDimsThePhotoInsideIt) {
  ShellState state = PhonePage(true);
  const std::string tile = Frame(CallInProgressRml(state), "call-phone-avatar--photo call-phone-avatar--tile");
  const std::string card = Frame(DesktopPicture(true), "shell-call-peer-avatar--photo\" data-if=\"p.has_avatar");
  ASSERT_FALSE(tile.empty());
  ASSERT_FALSE(card.empty());
  const auto photo_opacity = [&](const std::string& wrapper_class, const std::string& frame) {
    Show("<div class=\"" + wrapper_class + "\">" + frame + "</div>");
    ui::ElementList imgs;
    document->GetElementsByTagName(imgs, "img");
    return imgs.empty() ? -1.f : imgs[0]->GetComputedValues().opacity();
  };
  EXPECT_FLOAT_EQ(photo_opacity("shell-call-peer-card", card), 1.f);
  EXPECT_FLOAT_EQ(photo_opacity("shell-call-peer-card shell-call-peer-card--on-hold", card), 0.45f);
  EXPECT_FLOAT_EQ(photo_opacity("shell-call-peer-card shell-call-peer-card--reconnecting", card), 0.45f);
  EXPECT_FLOAT_EQ(photo_opacity("call-phone-tile", tile), 1.f);
  EXPECT_FLOAT_EQ(photo_opacity("call-phone-tile call-phone-tile--on-hold", tile), 0.45f);
  EXPECT_FLOAT_EQ(photo_opacity("call-phone-tile call-phone-tile--reconnecting", tile), 0.45f);
}

// ---- The hang-up glyph is centred in its round key (device screenshot 2026-12-03: it sat low and to the right). ----

/** Every `<button ...>...</button>` of `rml` whose opening tag has `marker`. */
std::vector<std::string> Buttons(const std::string& rml, const std::string& marker) {
  std::vector<std::string> found;
  size_t at = 0;
  while ((at = rml.find("<button", at)) != std::string::npos) {
    const size_t close = rml.find("</button>", at);
    const size_t tag_end = rml.find('>', at);
    if (close == std::string::npos) {
      break;
    }
    if (rml.substr(at, tag_end - at).find(marker) != std::string::npos) {
      found.push_back(rml.substr(at, close + 9 - at));
    }
    at = close + 9;
  }
  return found;
}

/** The markup with its bindings (data-if) dropped. */
std::string WithRealIcons(const std::string& rml) {
  return std::regex_replace(rml, std::regex(" data-if=\"[^\"]*\""), "");
}

ShellState WideState() {
  ShellState state;
  state.layout_mode = LayoutMode::Expanded;
  state.nav_tab = NavTab::Sessions;
  state.call_in_progress.active = true;
  state.call_in_progress.call_id = "c1";
  state.call_in_progress.thread_id = "t1";
  state.call_in_progress.stage_visible = true;
  state.call_in_progress.remote_video = true;
  return state;
}

/** Where the painted artwork of `svg`'s texture lands, as the offset of its centre from `circle`'s centre (dp). */
struct Off {
  float x, y;
};

TEST_F(CallAvatarLayoutTest, TheSharedHangUpHandsetIsCentredInsideItsOwnViewBox) {
  // The file the phone and the desktop both use, drawn at 96 px: the painted pixels' box is centred in the picture.
  Show("<svg src=\"../icons/v2/phone-hangup-fill.svg\" width=\"96\" height=\"96\"></svg>");
  context->Render();
  ASSERT_EQ(renderer.generated_size.x, 96);
  ASSERT_EQ(renderer.generated_size.y, 96);
  int x0 = 96, y0 = 96, x1 = -1, y1 = -1;
  for (int y = 0; y < 96; ++y) {
    for (int x = 0; x < 96; ++x) {
      if (renderer.generated[(static_cast<size_t>(y) * 96 + x) * 4 + 3] > 40) {
        x0 = std::min(x0, x), x1 = std::max(x1, x + 1), y0 = std::min(y0, y), y1 = std::max(y1, y + 1);
      }
    }
  }
  ASSERT_GT(x1, x0);
  // 96 px for the 24-unit box: 1 px here is a quarter of a unit, well under 1dp at any size the keys draw it at.
  EXPECT_NEAR((x0 + x1) / 2.f, 48.f, 1.f) << "x " << x0 << ".." << x1;
  EXPECT_NEAR((y0 + y1) / 2.f, 48.f, 1.f) << "y " << y0 << ".." << y1;
}

/** Shows one key (`circle_class`: the round element, "" when the key itself is the circle) and measures how far the
 * painted glyph's centre is from the circle's centre. */
Off GlyphOffset(CallAvatarLayoutTest& test, const std::string& button, const std::string& circle_class) {
  test.Show(WithRealIcons(button));
  test.context->Render();
  ui::ElementList svgs;
  test.document->GetElementsByTagName(svgs, "svg");
  ui::Element* circle = nullptr;
  if (circle_class.empty()) {
    ui::ElementList buttons;
    test.document->GetElementsByTagName(buttons, "button");
    circle = buttons.empty() ? nullptr : buttons[0];
  } else {
    ui::ElementList circles;
    test.document->GetElementsByClassName(circles, circle_class.c_str());
    circle = circles.empty() ? nullptr : circles[0];
  }
  if (svgs.empty() || !circle) {
    return {1000.f, 1000.f};
  }
  const ui::Vector2f at = svgs[0]->GetAbsoluteOffset(ui::BoxArea::Content);
  const ui::Vector2f size = svgs[0]->GetBox().GetSize(ui::BoxArea::Content);
  const ui::Vector2f c_at = circle->GetAbsoluteOffset(ui::BoxArea::Border);
  const ui::Vector2f c_size = circle->GetBox().GetSize(ui::BoxArea::Border);
  const ui::Vector2i tex = test.renderer.generated_size;
  int x0 = tex.x, y0 = tex.y, x1 = -1, y1 = -1;
  for (int y = 0; y < tex.y; ++y) {
    for (int x = 0; x < tex.x; ++x) {
      if (test.renderer.generated[(static_cast<size_t>(y) * tex.x + x) * 4 + 3] > 40) {
        x0 = std::min(x0, x), x1 = std::max(x1, x + 1), y0 = std::min(y0, y), y1 = std::max(y1, y + 1);
      }
    }
  }
  if (x1 < 0) {
    return {1000.f, 1000.f};
  }
  const float glyph_x = at.x + size.x * ((x0 + x1) / 2.f) / tex.x;
  const float glyph_y = at.y + size.y * ((y0 + y1) / 2.f) / tex.y;
  return {glyph_x - (c_at.x + c_size.x / 2), glyph_y - (c_at.y + c_size.y / 2)};
}

TEST_F(CallAvatarLayoutTest, ThePhonesHangUpGlyphIsCentredInItsCircleOnTheCallPageAndTheRingPage) {
  const std::string page = CallInProgressRml(PhonePage(false));
  const auto ends = Buttons(page, "call_leave()");
  // The page's own control row: Mute .. End; the end key's circle is the control's round span.
  const size_t control = page.find("call-phone-control call-phone-control--end");
  ASSERT_NE(control, std::string::npos);
  const size_t open = page.rfind("<button", control);
  const std::string end = page.substr(open, page.find("</button>", control) + 9 - open);
  const Off in_call = GlyphOffset(*this, end, "call-phone-control-circle");
  EXPECT_NEAR(in_call.x, 0.f, 1.f) << "in-call hang-up, horizontally";
  EXPECT_NEAR(in_call.y, 0.f, 1.f) << "in-call hang-up, vertically";
  ShellState ring;
  ring.layout_mode = LayoutMode::Compact;
  ring.call_ring.active = true;
  const auto declines = Buttons(CallRingRml(ring), "call_decline()");
  ASSERT_EQ(declines.size(), 1u);
  const Off decline = GlyphOffset(*this, declines[0], "");
  EXPECT_NEAR(decline.x, 0.f, 1.f) << "ring Decline, horizontally";
  EXPECT_NEAR(decline.y, 0.f, 1.f) << "ring Decline, vertically";
  (void)ends;
}

TEST_F(CallAvatarLayoutTest, EveryDesktopHangUpKeyDrawsTheGlyphCentredInItsCircle) {
  ShellState state = WideState();
  std::vector<std::pair<std::string, std::string>> markups; // what, markup
  markups.push_back({"in-call card", CallLiveSlotRml(state, false)});
  markups.push_back({"picture's key strip", CallLiveSlotRml(state, true)});
  ShellState group = state;
  group.call_in_progress.show_roster = true;
  markups.push_back({"group card", CallLiveSlotRml(group, false)});
  ShellState connecting = state;
  connecting.call_in_progress.calling = true;
  markups.push_back({"connecting card (Cancel)", CallLiveSlotRml(connecting, false)});
  ShellState window = state;
  window.call_picture = CallPicture::FillWindow;
  markups.push_back({"fill-window strip", CallInProgressRml(window)});
  ShellState ring = WideState();
  ring.call_in_progress.active = false;
  ring.call_ring.active = true;
  markups.push_back({"ring card", CallRingRml(ring)});
  markups.push_back({"ring card, floating", CallRingFloatRml(ring)});
  for (const auto& [what, rml] : markups) {
    auto keys = Buttons(rml, "call_leave()");
    for (const std::string& key : Buttons(rml, "call_decline()")) {
      keys.push_back(key);
    }
    ASSERT_FALSE(keys.empty()) << what;
    for (const std::string& key : keys) {
      EXPECT_NE(key.find("v2/phone-hangup-fill.svg"), std::string::npos) << what << ": the phone's file";
      const Off off = GlyphOffset(*this, key, "");
      EXPECT_NEAR(off.x, 0.f, 1.f) << what << ", horizontally";
      EXPECT_NEAR(off.y, 0.f, 1.f) << what << ", vertically";
    }
  }
}

} // namespace
} // namespace pbr
