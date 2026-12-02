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
protected:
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
    document = context->LoadDocumentFromMemory(rml);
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

} // namespace
} // namespace pbr
