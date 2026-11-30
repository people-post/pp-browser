// A contact card in the phone chat: the real chat.rml on the real stylesheets at 390dp, rows carrying the card in the
// markup ContactCardRml draws (keep the two in step). The time line sits right under the "Contact card" caption.
#include "gui/chat/ChatDataModel.h"
#include "gui/shell/DataModelHost.h"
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

std::string AssetPath(const char* relative) {
  return std::string(PP_BROWSER_ASSETS_DIR) + "/" + relative;
}

constexpr int kWidth = 390;
constexpr int kHeight = 844;

class ContactCardLayoutTest : public testing::Test {
protected:
  void SetUp() override {
    ui::SetRenderInterface(&renderer);
    initialized = ui::Initialise();
    ASSERT_TRUE(initialized);
    // Real glyph widths, so a long title or time takes its real room.
    ASSERT_TRUE(ui::LoadFontFace(AssetPath("fonts/Inter-Regular.ttf"), /*fallback_face=*/true));
    context = ui::CreateContext("contact-card-layout-test", {kWidth, kHeight});
    ASSERT_NE(context, nullptr);
    ASSERT_TRUE(DataModelHost::Instance().Register(
        context, "chat", [this](ui::DataModelConstructor& ctor) { BindChatScreenState(ctor, state); }));
  }
  void TearDown() override {
    DataModelHost::Instance().Clear();
    if (context) {
      ui::RemoveContext("contact-card-layout-test");
    }
    if (initialized) {
      ui::Shutdown();
    }
    ui::SetRenderInterface(nullptr);
  }
  /** The phone chat overlay (as ShellLayoutRml lays it out) with `rows` in its transcript. */
  void Show(std::vector<MessageDisplayRow> rows) {
    state.messages = std::move(rows);
    state.use_messages_layout = true;
    state.has_turns = true;
    const LocalizationService& i18n = LocalizationService::Instance();
    const std::string rml = "<rml><head><style>" + ReadAll(AssetPath("themes/components.rcss")) +
                            ReadAll(AssetPath("themes/colors-light.rcss")) +
                            "</style></head><body style=\"padding: 0; font-family: Inter; font-size: 15dp;\">"
                            "<div style=\"position: absolute; top: 0; left: 0; width: " +
                            std::to_string(kWidth) + "dp; height: " + std::to_string(kHeight) +
                            "dp;\">"
                            "<div class=\"shell-layer shell-layer-base shell-layer-compact\">"
                            "<div class=\"shell-chat-overlay\" id=\"shell-chat-overlay\">"
                            "<div class=\"shell-pane-body\" id=\"pane-body-chat\">" +
                            i18n.LocalizeText(ReadAll(AssetPath("views/chat.rml"))) +
                            "</div></div></div></div></body></rml>";
    document = context->LoadDocumentFromMemory(rml);
    ASSERT_NE(document, nullptr);
    document->Show();
    context->Update();
    context->Update();
  }
  struct Edges {
    float left, top, right, bottom;
  };
  static Edges BorderEdges(ui::Element* element) {
    const ui::Vector2f at = element->GetAbsoluteOffset(ui::BoxArea::Border);
    const ui::Vector2f size = element->GetBox().GetSize(ui::BoxArea::Border);
    return {at.x, at.y, at.x + size.x, at.y + size.y};
  }
  /** The `index`-th element with class `cls` (document order). */
  ui::Element* Nth(const char* cls, const size_t index) {
    ui::ElementList found;
    document->GetElementsByClassName(found, cls);
    return index < found.size() ? found[index] : nullptr;
  }
  static MessageDisplayRow Row(const std::string& id, const char* row_class, const std::string& content) {
    MessageDisplayRow row;
    row.message_id = id.c_str();
    row.row_class = row_class;
    row.content_rml = content.c_str();
    row.run_end = true;
    return row;
  }

  NullRender renderer;
  bool initialized = false;
  ui::Context* context = nullptr;
  ui::ElementDocument* document = nullptr;
  ChatScreenState state;
};

// The card as ContactCardRml draws it (a letter avatar, no photo), with a time in its clock slot.
std::string CardRml(const std::string& name) {
  return "<div class=\"chat-card chat-attachment-card chat-file-card chat-contact-card\"><div class=\"chat-file-row "
         "chat-contact-row\"><div class=\"chat-contact-avatar avatar-tone-1\"><p "
         "class=\"chat-contact-avatar-letter\">P</p></div><div class=\"chat-file-text\"><p class=\"chat-file-name "
         "chat-contact-name\">" +
         name +
         "</p><p class=\"chat-file-size\">Contact card</p></div></div><div "
         "class=\"chat-attachment-clock\">11:54</div></div>";
}

// Received and own: the time line starts within a few dp of the caption's bottom (no empty band), the row stays at
// least 56dp and holds the 44dp avatar, the card is compact and a short name does not stretch it.
TEST_F(ContactCardLayoutTest, TheTimeSitsUnderTheCaptionAndTheCardIsCompact) {
  Show({Row("a", "message-row-peer", CardRml("Bo")), Row("b", "message-row-user", CardRml("Bo")),
        Row("c", "message-row-peer",
            CardRml("A name that is much too long to fit on a single line of a phone bubble"))});
  for (size_t i = 0; i < 3; ++i) {
    SCOPED_TRACE(i);
    ui::Element* card = Nth("chat-contact-card", i);
    ui::Element* row = Nth("chat-contact-row", i);
    ui::Element* caption = Nth("chat-file-size", i);
    ui::Element* clock = Nth("chat-attachment-clock", i);
    ui::Element* avatar = Nth("chat-contact-avatar", i);
    ui::Element* name = Nth("chat-contact-name", i);
    ASSERT_NE(card, nullptr);
    ASSERT_NE(row, nullptr);
    ASSERT_NE(caption, nullptr);
    ASSERT_NE(clock, nullptr);
    ASSERT_NE(avatar, nullptr);
    ASSERT_NE(name, nullptr);
    const Edges c = BorderEdges(card);
    const Edges r = BorderEdges(row);
    const Edges cap = BorderEdges(caption);
    const Edges t = BorderEdges(clock);
    const Edges av = BorderEdges(avatar);
    EXPECT_LE(t.top - cap.bottom, 6.f) << "the time line is right under the caption";
    EXPECT_GE(t.top, cap.bottom);
    EXPECT_GE(r.bottom - r.top, 56.f) << "the whole row is a 56dp tap";
    EXPECT_NEAR(av.bottom - av.top, 44.f, 0.5f);
    EXPECT_NEAR(av.right - av.left, 44.f, 0.5f);
    EXPECT_LE(c.bottom - c.top, 78.f) << "compact: row 56dp + the time line";
    EXPECT_LE(c.right - c.left, 292.f + 0.5f) << "no wider than a file card";
    EXPECT_GE(c.right - c.left, 160.f - 0.5f);
    EXPECT_LE(BorderEdges(name).bottom - BorderEdges(name).top, 20.5f) << "the name is one line";
    if (i < 2) {
      EXPECT_LE(c.right - c.left, 165.f) << "a short name does not stretch the card";
    }
  }
}

} // namespace
} // namespace pbr
