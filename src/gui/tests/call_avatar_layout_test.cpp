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
#include <fstream>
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
  ShellState state = PhonePage(true);
  state.layout_mode = LayoutMode::Expanded;
  const std::string rml = CallInProgressRml(state);
  const std::string card = Frame(rml, "shell-call-peer-avatar shell-call-peer-avatar--photo\" data-if=\"p.has_avatar");
  ASSERT_FALSE(card.empty());
  Show("<div class=\"shell-call-peer-card\">" + card + "</div>");
  ExpectRoundPhoto("shell-call-peer-avatar", 56.f, "desktop grid card");
  Show("<div class=\"shell-call-peer-card shell-call-peer-card--spotlit\">" + card + "</div>");
  ExpectRoundPhoto("shell-call-peer-avatar", 96.f, "desktop spotlit card");
  Show("<div class=\"shell-call-peer-card shell-call-peer-card--strip\">" + card + "</div>");
  ExpectRoundPhoto("shell-call-peer-avatar", 40.f, "desktop strip card");
}

TEST_F(CallAvatarLayoutTest, TheDesktopOneToOneCardShowsThePeersPhotoInARoundFrame) {
  ShellState state = PhonePage(false);
  state.layout_mode = LayoutMode::Expanded;
  state.call_in_progress.mode = CallChromeMode::Immersive;
  state.call_in_progress.peer_avatar_letter = "B";
  const std::string with_photo = CallInProgressRml(state);
  const std::string card = Frame(with_photo, "shell-call-peer-avatar--photo\"><img");
  ASSERT_FALSE(card.empty());
  Show("<div class=\"shell-call-peer-card\">" + card + "</div>");
  ExpectRoundPhoto("shell-call-peer-avatar", 56.f, "desktop 1:1 card");
  state.call_in_progress.peer_has_avatar = false;
  state.call_in_progress.peer_avatar_tone = 3;
  const std::string letter = CallInProgressRml(state);
  EXPECT_NE(letter.find("shell-call-peer-avatar avatar-tone-3\"><p class=\"avatar-letter\">B</p>"), std::string::npos);
}

} // namespace
} // namespace pbr
