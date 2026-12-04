// The AI conversation's picture bubble (a question sent with a picture) next to a normal chat's picture bubble, with
// the real stylesheets, on the wide and on the phone layout: the bubble hugs the picture, a tall one is cropped to the
// same box a chat crops it to, the caption sits directly under it; a click on the picture asks for the big view with
// the same event a chat picture uses, a right click does not.
#include "foundation/data/SessionStore.h"
#include "gui/chat/AgentTurnController.h"
#include "gui/chat/AiImageAttach.h"
#include "gui/shell/DataModelHost.h"

#include <ui/core/Core.h>
#include <ui/dom/Context.h>
#include <ui/dom/ElementDocument.h>
#include <ui/paint/RenderInterface.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <fstream>
#include <map>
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
  /** Every picture loads, at the size of the test's picture (its natural ratio is what a height cap would keep). */
  ui::TextureHandle LoadTexture(ui::Vector2i& dimensions, const ui::String&) override {
    dimensions = natural;
    return 2;
  }
  ui::Vector2i natural{1, 1};
  ui::TextureHandle GenerateTexture(ui::Span<const ui::byte>, ui::Vector2i) override { return 1; }
  void ReleaseTexture(ui::TextureHandle) override {}
  void EnableScissorRegion(bool) override {}
  void SetScissorRegion(ui::Rectanglei) override {}
};

std::string Asset(const char* relative) {
  std::ifstream in(std::string(PP_BROWSER_ASSETS_DIR) + "/" + relative, std::ios::binary);
  std::ostringstream out;
  out << in.rdbuf();
  std::string text = out.str();
  text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
  return text;
}

struct Box {
  float left, top, right, bottom;
  float W() const { return right - left; }
  float H() const { return bottom - top; }
};

/** The chat screen as far as the open action goes: the stored picture of "ai1" and the viewer that gets its file. */
class ViewerHost : public AgentTurnHost {
public:
  std::string active_thread = "ai-thread";
  std::vector<std::string> viewed;    // files handed to the system viewer
  std::vector<std::string> looked_up; // message ids asked for
  ConversationsFacade* Facade() const override { return nullptr; }
  bool MessagingIsReady() const override { return true; }
  bool MessagingInitialized() const override { return true; }
  bool MessagingReady() const override { return true; }
  const std::string& ActiveThreadId() const override { return active_thread; }
  ShellChromeSnapshot ChromeSnapshot() const override { return {}; }
  bool InAiComposerContext() const override { return true; }
  void SyncDisplayFromThread() override {}
  void SyncShellSessions() override {}
  void SyncComposerInputState() override {}
  void UpdateSidebarPreview(const std::string&) override {}
  bool EnsureHomeOutboundSession(const std::string&) override { return true; }
  void SendUserText(const std::string&, std::optional<std::string>, bool) override {}
  void ShellSetActivity(bool, const ui::String&) override {}
  void ShowAttachChoice(std::function<void()>, std::function<void()>) override {}
  void RegisterMessagingTools(ToolRegistry&) override {}
  SessionStore& Store() override { return store; }
  void HandleLocalAction(const std::string&, const std::optional<std::string>&, const std::string&) override {}
  QueuedSendOutcome RunQueuedAgentSend(const QueuedAgentSend&) override { return QueuedSendOutcome::NotStarted; }
  void PutBackDraft(const std::string&, const std::string&) override {}
  std::optional<AiImageRef> StoredAiPictureOf(const std::string& message_id) override {
    looked_up.push_back(message_id);
    if (message_id != "ai1") {
      return std::nullopt; // a text message, or a chat's own picture
    }
    return AiImageRef{.content_hash = {1, 2, 3}, .mime = "image/jpeg", .width = 600, .height = 2400};
  }
  std::optional<std::string> StoredAiPictureFile(const std::string& thread_id, const AiImageRef& ref) override {
    EXPECT_EQ(thread_id, "ai-thread");
    EXPECT_EQ(ref.content_hash, (std::vector<uint8_t>{1, 2, 3}));
    return "/stored/ai-thread/ai1.jpg";
  }
  void OpenPictureFile(const std::string& path) override { viewed.push_back(path); }
  SessionStore store;
};

class AiPictureBubbleTest : public testing::TestWithParam<bool> { // true: the wide layout
protected:
  void SetUp() override {
    ui::SetRenderInterface(&renderer);
    initialized = ui::Initialise();
    ASSERT_TRUE(initialized);
    ASSERT_TRUE(ui::LoadFontFace(std::string(PP_BROWSER_ASSETS_DIR) + "/fonts/LatoLatin-Regular.ttf"));
    ASSERT_TRUE(ui::LoadFontFace(std::string(PP_BROWSER_ASSETS_DIR) + "/fonts/Inter-Regular.ttf", true));
    context = ui::CreateContext("ai-picture-bubble-test", {1280, 900});
    ASSERT_NE(context, nullptr);
    ASSERT_TRUE(DataModelHost::Instance().Register(context, "chat", [this](ui::DataModelConstructor& ctor) {
      ctor.BindEventCallback("open_picture", [this](ui::DataModelHandle, ui::Event&, const ui::VariantList& args) {
        const std::string id = args.empty() ? std::string() : std::string(args[0].Get<ui::String>().c_str());
        opened.push_back(id);
        // What ChatController::OpenPicture does first in an AI conversation.
        const auto inline_run = [](std::function<void()> work) { work(); };
        (void)agent.OpenAiPicture(id, inline_run, inline_run);
      });
    }));
  }
  void TearDown() override {
    DataModelHost::Instance().Clear();
    if (context) {
      ui::RemoveContext("ai-picture-bubble-test");
    }
    if (initialized) {
      ui::Shutdown();
    }
    ui::SetRenderInterface(nullptr);
  }

  /** The AI question bubble and the chat's picture card for a `w` x `h` picture, each with its caption. */
  void Load(const int w, const int h, const bool caption, const bool size_known = true) {
    renderer.natural = {w, h};
    const std::string question = caption ? "What is this?" : "";
    std::string ai = "<div class=\"bubble bubble-user\" selectable=\"text\"><p class=\"bubble-text\">" +
                     std::string(kAiImageTurnMarker) + question + "</p></div>";
    ai = DecorateAiImageBubble(ai, "/nonexistent/a.jpg", size_known ? w : 0, size_known ? h : 0, "[Image]", "ai1");
    const PictureBubbleSize fit = FitPictureInBubble(w, h);
    const std::string chat =
        "<div class=\"chat-card chat-attachment-card chat-attachment-card--image\"><div "
        "class=\"chat-attachment-clip\" style=\"width:" +
        std::to_string(fit.width_dp) + "dp;height:" + std::to_string(fit.height_dp) +
        "dp\" data-event-click=\"open_picture('c1')\"><img class=\"chat-attachment-image\" "
        "src=\"/nonexistent/c.jpg\" width=\"" +
        std::to_string(fit.width_dp) + "\" height=\"" + std::to_string(fit.image_height_dp) + "\"" +
        (fit.image_offset_dp > 0 ? " style=\"margin-top:-" + std::to_string(fit.image_offset_dp) + "dp\"" : "") +
        "/></div></div>";
    const bool wide = GetParam();
    const std::string rml =
        "<rml><head><style>" + Asset("themes/foundation.rcss") + Asset("themes/components.rcss") +
        Asset("themes/wide.rcss") + Asset("themes/colors-light.rcss") +
        "</style></head><body style=\"padding: 0; font-family: Inter; font-size: 15dp;\">"
        "<div class=\"" +
        std::string(wide ? "shell-body shell-body--wide" : "shell-chat-overlay") +
        "\" data-model=\"chat\" style=\"position: absolute; top: 0; left: 0; width: 700dp; height: 900dp;\">"
        "<div class=\"message-row message-row-user\" id=\"ai\">" +
        ai + "</div><div class=\"message-row message-row-user\" id=\"chat\">" + chat + "</div></div></body></rml>";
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
  ui::Element* In(const char* row, const char* cls) {
    ui::ElementList found;
    document->GetElementById(row)->GetElementsByClassName(found, cls);
    return found.empty() ? nullptr : found[0];
  }
  void ClickAt(ui::Element* element, const int button) {
    const Box b = BoxOf(element);
    context->ProcessMouseMove(static_cast<int>((b.left + b.right) / 2), static_cast<int>((b.top + b.bottom) / 2), 0);
    context->ProcessMouseButtonDown(button, 0);
    context->ProcessMouseButtonUp(button, 0);
  }

  void CheckSize(const int w, const int h, const bool caption) {
    Load(w, h, caption);
    const PictureBubbleSize fit = FitPictureInBubble(w, h);
    ui::Element* bubble = In("ai", "bubble");
    ui::Element* clip = In("ai", "chat-ai-image-clip");
    ui::Element* image = In("ai", "chat-ai-image");
    ASSERT_TRUE(bubble && clip && image);
    const Box b = BoxOf(bubble);
    const Box c = BoxOf(clip);
    const Box i = BoxOf(image);
    // The picture is drawn at the fitted width (a tall one is cropped by the clip, not shrunk).
    EXPECT_NEAR(i.W(), fit.width_dp, 1.f) << w << "x" << h;
    EXPECT_NEAR(c.W(), fit.width_dp, 1.f);
    EXPECT_NEAR(c.H(), fit.height_dp, 1.f);
    // The bubble is the picture's box plus the 3dp frame (and the caption's height under it).
    EXPECT_NEAR(b.W(), c.W() + 6.f, 2.f);
    EXPECT_NEAR(c.left - b.left, 3.f, 2.f);
    EXPECT_NEAR(c.top - b.top, 3.f, 2.f);
    if (caption) {
      ui::Element* text = In("ai", "bubble-text");
      ASSERT_NE(text, nullptr);
      const Box t = BoxOf(text);
      EXPECT_NEAR(t.top, c.bottom, 8.f) << "the caption is directly under the picture";
      EXPECT_GE(t.top, c.bottom - 1.f);
      EXPECT_LE(b.bottom, t.bottom + 12.f);
    } else {
      EXPECT_NEAR(b.H(), c.H() + 6.f + 5.f, 12.f) << "no caption: no empty area under the picture";
    }
    // The chat's own picture bubble measures the same picture box: the one rule.
    ui::Element* chat_clip = In("chat", "chat-attachment-clip");
    ASSERT_NE(chat_clip, nullptr);
    EXPECT_NEAR(BoxOf(In("chat", "chat-attachment-image")).W(), i.W(), 1.f);
    EXPECT_NEAR(BoxOf(chat_clip).W(), c.W(), 1.f);
    EXPECT_NEAR(BoxOf(chat_clip).H(), c.H(), 1.f);
  }

  NullRender renderer;
  bool initialized = false;
  ui::Context* context = nullptr;
  ui::ElementDocument* document = nullptr;
  std::vector<std::string> opened;
  ViewerHost host;
  ChatScreenState chat_state;
  std::map<std::string, std::vector<MarkdownLink>> chat_links;
  ChatWidgetHost widgets;
  bool ws_active = false;
  ui::String ws_title, ws_subtitle, ws_rml;
  TurnWidgetState ws_widget;
  WorkingSetController working_set{{ws_active, ws_title, ws_subtitle, ws_rml, ws_widget}};
  ShellFeedbackPorts feedback;
  AgentTurnController agent{host, chat_state, chat_links, widgets, working_set, feedback};
};

TEST_P(AiPictureBubbleTest, ATallPictureIsCroppedToTheChatsBoxAndTheBubbleHugsIt) {
  CheckSize(600, 2400, true);
}
TEST_P(AiPictureBubbleTest, ATallPictureWithoutACaptionHasNoEmptyArea) {
  CheckSize(600, 2400, false);
}
TEST_P(AiPictureBubbleTest, AWidePictureHugsItsBubbleWithAndWithoutACaption) {
  CheckSize(2400, 600, true);
  context->Update();
  document->Close();
  CheckSize(2400, 600, false);
}

TEST_P(AiPictureBubbleTest, APictureWithoutAStoredSizeIsCappedLikeAChatsAndNeverTallerThanItsBox) {
  // An older record has no width / height: the picture still lays out at its natural ratio (600 x 20000 would be a
  // 9,700dp bubble if nothing capped it), in the box a chat uses for a picture of unknown size.
  Load(600, 20000, true, false);
  ui::Element* bubble = In("ai", "bubble");
  ui::Element* clip = In("ai", "chat-ai-image-clip");
  ASSERT_TRUE(bubble && clip);
  EXPECT_LE(BoxOf(clip).H(), kPictureBubbleMaxHeightDp + 1.f);
  EXPECT_LE(BoxOf(clip).W(), kPictureBubbleMaxWidthDp + 1.f);
  EXPECT_LE(BoxOf(bubble).H(), kPictureBubbleMaxHeightDp + 60.f) << "the box plus the frame and the caption";
  EXPECT_GT(BoxOf(clip).H(), 100.f) << "the picture is still shown";
}

TEST_P(AiPictureBubbleTest, AClickOnTheAiPictureAsksForTheBigViewLikeAChatPictureAndARightClickDoesNot) {
  Load(600, 2400, true);
  ClickAt(In("chat", "chat-attachment-clip"), 0);
  ASSERT_EQ(opened.size(), 1u);
  EXPECT_EQ(opened[0], "c1");
  ClickAt(In("ai", "chat-ai-image-clip"), 0);
  ASSERT_EQ(opened.size(), 2u) << "the same open_picture event, with the message id";
  EXPECT_EQ(opened[1], "ai1");
  ClickAt(In("ai", "chat-ai-image-clip"), 1); // the menu gesture
  EXPECT_EQ(opened.size(), 2u);
  ClickAt(In("ai", "bubble-text"), 0); // the caption stays for selecting
  EXPECT_EQ(opened.size(), 2u);
}

TEST_P(AiPictureBubbleTest, AClickOnTheAiPictureOpensItsStoredFileInTheViewerAndAChatPictureIsNotItsBusiness) {
  Load(600, 2400, true);
  ClickAt(In("ai", "chat-ai-image-clip"), 0);
  ASSERT_EQ(host.viewed.size(), 1u);
  EXPECT_EQ(host.viewed[0], "/stored/ai-thread/ai1.jpg") << "the AI question's stored picture, from its message";
  ClickAt(In("chat", "chat-attachment-clip"), 0);
  EXPECT_EQ(host.viewed.size(), 1u) << "a chat picture's id is no AI question: the chat's own path opens it";
  ClickAt(In("ai", "chat-ai-image-clip"), 1);
  ClickAt(In("ai", "bubble-text"), 0);
  EXPECT_EQ(host.viewed.size(), 1u) << "the menu gesture and the caption open nothing";
}

INSTANTIATE_TEST_SUITE_P(Layouts, AiPictureBubbleTest, testing::Values(true, false),
                         [](const testing::TestParamInfo<bool>& info) { return info.param ? "Wide" : "Phone"; });

} // namespace
} // namespace pbr
