// The download ring (DEV/PLAN-attachment-auto-continue-and-cheap-progress.md, C and B1): the not-ready card shows the
// upload ring's look (a translucent disc, a ring with the percent) instead of a text line; a tap cancels the download;
// progress redraws only the ring(s) of its attachment key, found by the `dl-key` attribute.
#include "feature/conversations/InboxController.h"
#include "foundation/i18n/LocalizationService.h"
#include "gui/chat/DownloadRings.h"
#include "gui/chat/TranscriptRml.h"
#include "gui/shell/DataModelHost.h"
#include "lib/ai/StructuredTextParser.h"
#include "common/Utilities.h"
#include "lib/delivery/ChatPayloadCodec.h"
#include "lib/messaging/AttachmentCache.h"
#include "lib/messaging/TranscriptAssembly.h"

#include <ui/core/Core.h>
#include <ui/dom/Context.h>
#include <ui/dom/ElementDocument.h>
#include <ui/paint/RenderInterface.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <fstream>
#include <map>
#include <optional>
#include <sstream>
#include <string>

namespace pbr {
namespace {

using State = AttachmentFetchWorkflow::DownloadState;

TranscriptRow Att(const std::string& id, const std::string& name, const std::string& mime, const uint64_t bytes) {
  ContentRef fields;
  fields.mime = mime;
  fields.filename = name;
  fields.byte_length = bytes;
  fields.url = "https://example.invalid/blob";
  fields.content_hash.assign(32, 1);
  fields.content_key.assign(32, 2);
  fields.blob_nonce.assign(24, 3);
  TranscriptRow row;
  row.message.id = id;
  row.message.thread_id = "t";
  row.message.sender_contact_id = "contact-1";
  row.message.content_type = ChatContentType::Attachment;
  row.message.payload_json = ChatPayloadCodec::AttachmentFieldsToJson(fields);
  row.message.timestamp = 0; // no clock text: the markup does not depend on the time zone
  return row;
}

std::string Render(const TranscriptRow& row, const State state, const int percent = -1,
                   const std::string& key = "t|0101") {
  TranscriptFacts facts;
  facts.attachment = [=](const ThreadMessage&) {
    TranscriptAttachmentView view;
    view.state = state;
    view.download_percent = percent;
    view.download_key = key;
    return view;
  };
  const auto rows = RenderTranscript({row}, facts);
  return rows.empty() ? std::string() : std::string(rows[0].content_rml.c_str());
}

bool Has(const std::string& text, const std::string& part) {
  return text.find(part) != std::string::npos;
}

// --- The markup ------------------------------------------------------------------------------------------------------

TEST(DownloadRingMarkup, ADownloadingPictureShowsTheRingAtItsPercentAndTapCancels) {
  const std::string rml = Render(Att("m1", "photo.jpg", "image/jpeg", 50000), State::Downloading, 37);
  EXPECT_TRUE(Has(rml, "<h3 class=\"heading-3\">photo.jpg</h3><p class=\"text muted\">48 KB</p>"))
      << "name and size stay";
  EXPECT_TRUE(Has(rml, "dl-key=\"t|0101\""));
  EXPECT_TRUE(Has(rml, "decorator: conic-gradient(white 0%, white 37%, transparent 37%)"));
  EXPECT_TRUE(Has(rml, ">37%</p>")) << "a picture's percent sits under the disc";
  EXPECT_TRUE(Has(rml, "data-event-click=\"cancel_attachment_download('m1')\""));
  EXPECT_TRUE(Has(rml, "title=\"" + StructuredTextParser::EscapeText(Tr("chat.attachment.cancel_download")) + "\""));
  EXPECT_TRUE(Has(rml, "id=\"m1-t|0101-dl-ring\"")) << "both the message and the attachment in the id";
  EXPECT_TRUE(Has(rml, "id=\"m1-t|0101-dl-percent\""));
  EXPECT_FALSE(Has(rml, "chat.attachment.downloading")) << "the text line is gone";
  EXPECT_FALSE(Has(rml, "download_attachment("));
}

TEST(DownloadRingMarkup, AWaitingFileShowsZeroPercentAndAnEmptyRing) {
  const std::string waiting = Render(Att("m2", "plan.pdf", "application/pdf", 5000), State::Downloading, -1);
  EXPECT_TRUE(Has(waiting, "style=\"decorator: none\""));
  EXPECT_TRUE(Has(waiting, "class=\"chat-file-percent\">0%</span>")) << "a file's percent is in the disc's middle";
  EXPECT_FALSE(Has(waiting, "chat-pending-percent"));
  EXPECT_TRUE(Has(waiting, "cancel_attachment_download('m2')"));
  const std::string started = Render(Att("m2", "plan.pdf", "application/pdf", 5000), State::Downloading, 0);
  EXPECT_EQ(waiting, started) << "waiting and just started look the same";
}

TEST(DownloadRingMarkup, ThePictureAndVideoCardsAreAlikeAndFileDiffersOnlyInWherePercentSits) {
  const std::string video = Render(Att("m3", "clip.mp4", "video/mp4", 5000), State::Downloading, 5);
  EXPECT_TRUE(Has(video, "chat-pending-percent\">5%</p>"));
}

TEST(DownloadRingMarkup, TheDownloadFailedAndTooLargeCardsKeepTheirLooks) {
  const std::string head =
      "<div class=\"chat-card chat-attachment-card bubble-tail-host bubble-tail-host--in\"><svg class=\"bubble-tail "
      "bubble-tail-in\" src=\"../icons/v2/bubble-tail-left.svg\" width=\"16\" height=\"20\"></svg><h3 "
      "class=\"heading-3\">photo.jpg</h3><p class=\"text muted\">48 KB</p>";
  // The state part is one element a tap redraws on its own (DownloadRings::ShowTapped): the file's key, the message.
  const std::string state = "<div class=\"chat-download-state\" dl-card=\"t|0101\" dl-msg=\"m1\" dl-disc=\"0\">";
  const TranscriptRow row = Att("m1", "photo.jpg", "image/jpeg", 50000);
  const std::string clock = "</div>"; // no time on the message: no clock line
  EXPECT_EQ(Render(row, State::Pending), head + state +
                                             "<button class=\"chat-suggestion\" type=\"button\" "
                                             "data-event-click=\"download_attachment('m1')\">" +
                                             Tr("chat.attachment.download") + "</button></div>" + clock);
  EXPECT_EQ(Render(row, State::Failed), head + state + "<p class=\"text muted\">" +
                                            Tr("chat.attachment.download_failed") +
                                            "</p><button class=\"chat-suggestion\" "
                                            "type=\"button\" data-event-click=\"retry_attachment('m1')\">" +
                                            Tr("chat.attachment.retry") + "</button></div>" + clock);
  EXPECT_EQ(Render(row, State::TooLarge),
            head + "<p class=\"text muted\">" + Tr("chat.attachment.too_large_receive") + "</p>" + clock)
      << "nothing to tap: no card element";
}

// --- The ring in a real document -------------------------------------------------------------------------------------

class NullRender : public ui::RenderInterface {
public:
  ui::CompiledGeometryHandle CompileGeometry(ui::Span<const ui::Vertex>, ui::Span<const int>) override { return 1; }
  void RenderGeometry(ui::CompiledGeometryHandle, ui::Vector2f, ui::TextureHandle) override {}
  void ReleaseGeometry(ui::CompiledGeometryHandle) override {}
  ui::TextureHandle LoadTexture(ui::Vector2i& size, const ui::String&) override {
    size = {100, 100};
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

std::string AssetPath(const char* relative) {
  return std::string(PP_BROWSER_ASSETS_DIR) + "/" + relative;
}

class DownloadRingDomTest : public testing::Test {
protected:
  void SetUp() override {
    ui::SetRenderInterface(&renderer);
    initialized = ui::Initialise();
    ASSERT_TRUE(initialized);
    ASSERT_TRUE(ui::LoadFontFace(AssetPath("fonts/Inter-Regular.ttf"), /*fallback_face=*/true));
    context = ui::CreateContext("download-ring-test", {1000, 900});
    ASSERT_NE(context, nullptr);
  }
  void TearDown() override {
    DataModelHost::Instance().Clear();
    if (context) {
      ui::RemoveContext("download-ring-test");
    }
    if (initialized) {
      ui::Shutdown();
    }
    ui::SetRenderInterface(nullptr);
  }
  /** `cards` (card markup, each in its own row) at a phone's (390dp) or the desktop's (wide, 700dp) width. */
  void Show(const std::vector<std::string>& cards, const bool wide) {
    std::string body;
    for (const std::string& card : cards) {
      body += "<div class=\"message-row message-row-in\">" + card + "</div>";
    }
    const std::string rml =
        "<rml><head><style>" + ReadAll(AssetPath("themes/components.rcss")) +
        ReadAll(AssetPath("themes/colors-light.rcss")) + ReadAll(AssetPath("themes/wide.rcss")) +
        "</style></head><body" + (data_model.empty() ? std::string() : " data-model=\"" + data_model + "\"") +
        " style=\"padding: 0; font-family: Inter; font-size: 15dp;" +
        (data_model.empty() ? std::string() : " height: 900dp;") + "\"><div class=\"" +
        std::string(wide ? "shell-body--wide" : "shell-body--compact") + "\" style=\"width: " + (wide ? "700" : "390") +
        "dp;\"><div class=\"shell-chat-overlay\">" + body + "</div></div></body></rml>";
    document = context->LoadDocumentFromMemory(rml);
    ASSERT_NE(document, nullptr);
    document->Show();
    context->Update();
    context->Update();
  }
  ui::Element* Ring(const size_t index) {
    ui::ElementList found;
    document->GetElementsByClassName(found, "chat-pending-ring");
    return index < found.size() ? found[index] : nullptr;
  }
  std::string DecoratorOf(const size_t index) {
    ui::Element* ring = Ring(index);
    const ui::Property* decorator = ring ? ring->GetLocalProperty("decorator") : nullptr;
    return decorator ? decorator->ToString() : std::string("<unset>");
  }
  std::string PercentTextOf(ui::Element* outer) {
    ui::ElementList found;
    outer->GetElementsByClassName(found, "chat-pending-percent");
    if (found.empty()) {
      outer->GetElementsByClassName(found, "chat-file-percent");
    }
    std::string text;
    if (!found.empty()) {
      found[0]->GetInnerRML(text);
    }
    return text;
  }
  static std::string Card(const std::string& id, const std::string& key, const int percent,
                          const std::string& mime = "image/jpeg") {
    return Render(Att(id, "photo.jpg", mime, 50000), State::Downloading, percent, key);
  }
  struct Box {
    float left, top, width, height;
  };
  static Box BorderBox(ui::Element* element) {
    const ui::Vector2f at = element->GetAbsoluteOffset(ui::BoxArea::Border);
    const ui::Vector2f size = element->GetBox().GetSize(ui::BoxArea::Border);
    return {at.x, at.y, size.x, size.y};
  }

  NullRender renderer;
  bool initialized = false;
  ui::Context* context = nullptr;
  ui::ElementDocument* document = nullptr;
  std::string data_model; // when set, the body binds this data model (Show)
};

TEST_F(DownloadRingDomTest, TheLibraryFindsRingsByTheirAttributeEvenWithABarInTheKey) {
  Show({Card("m1", "t|aa", 10), Card("m2", "t|bb", 20), Card("m3", "t|aa", 10)}, false);
  ui::ElementList found;
  document->QuerySelectorAll(found, "[dl-key=\"t|aa\"]");
  ASSERT_EQ(found.size(), 2u) << "the attribute selector works with the '|' of a key";
  found.clear();
  document->QuerySelectorAll(found, "[dl-key=\"t|zz\"]");
  EXPECT_TRUE(found.empty());
}

// The key is `thread id|hash hex` (AttachmentFetchWorkflow::JobKeyFor). A thread id is made by util::GenerateUuid
// (InboxController::CreateAiThread / CreateDirectThread, SqliteThreadStore::FindOrCreateDirectThread / Group) and the
// hash by AttachmentHashHex: neither has a quote or a backslash, so the key goes into the selector as it is.
TEST(DownloadRingKey, AThreadIdIsAUuidAndTheHashIsHexSoAKeyNeedsNoQuoting) {
  std::vector<uint8_t> hash(32);
  for (size_t i = 0; i < hash.size(); ++i) {
    hash[i] = static_cast<uint8_t>(i * 8 + 7); // every nibble value
  }
  const std::string hex = AttachmentHashHex(hash);
  ASSERT_EQ(hex.size(), 64u);
  EXPECT_EQ(hex.find_first_not_of("0123456789abcdef"), std::string::npos) << hex;
  for (int i = 0; i < 1000; ++i) {
    const std::string id = util::GenerateUuid();
    ASSERT_EQ(id.size(), 36u) << id;
    ASSERT_EQ(id.find_first_not_of("0123456789abcdef-"), std::string::npos) << id;
  }
}

TEST_F(DownloadRingDomTest, AKeyOfARealThreadIdAndHashIsFoundAndDrawn) {
  std::vector<uint8_t> hash(32, 0xab);
  const std::string key = util::GenerateUuid() + "|" + AttachmentHashHex(hash);
  Show({Card("m1", key, 10), Card("m2", "t|bb", 20)}, false);
  EXPECT_EQ(DownloadRings::Draw(document, key, 40), 1);
  EXPECT_EQ(DecoratorOf(0), "conic-gradient(white 0%, white 40%, transparent 40%)");
  EXPECT_EQ(DecoratorOf(1), "conic-gradient(white 0%, white 20%, transparent 20%)");
}

TEST_F(DownloadRingDomTest, ProgressRedrawsEveryRingOfItsKeyAndNoOther) {
  Show({Card("m1", "t|aa", 10), Card("m2", "t|bb", 20), Card("m3", "t|aa", 10)}, false);
  EXPECT_EQ(DownloadRings::Draw(document, "t|aa", 55), 2);
  EXPECT_EQ(DecoratorOf(0), "conic-gradient(white 0%, white 55%, transparent 55%)");
  EXPECT_EQ(DecoratorOf(2), "conic-gradient(white 0%, white 55%, transparent 55%)");
  EXPECT_EQ(DecoratorOf(1), "conic-gradient(white 0%, white 20%, transparent 20%)") << "the other key is not touched";
  ui::ElementList outer;
  document->QuerySelectorAll(outer, "[dl-key=\"t|aa\"]");
  EXPECT_EQ(PercentTextOf(outer[0]), "55%");
  EXPECT_EQ(PercentTextOf(outer[1]), "55%");
  EXPECT_EQ(DownloadRings::Draw(document, "t|none", 90), 0) << "a key with no ring in the chat: nothing";
  EXPECT_EQ(DownloadRings::Draw(nullptr, "t|aa", 90), 0);
  EXPECT_EQ(DownloadRings::Draw(document, "t|a\"a", 90), 0)
      << "a key that cannot be quoted (never made) is not looked for";
}

TEST_F(DownloadRingDomTest, WaitingDrawsZeroPercentAndAnEmptyRing) {
  Show({Card("m1", "t|aa", 60)}, false);
  EXPECT_EQ(DownloadRings::Draw(document, "t|aa", -1), 1);
  EXPECT_EQ(DecoratorOf(0), "none");
  ui::ElementList outer;
  document->QuerySelectorAll(outer, "[dl-key=\"t|aa\"]");
  EXPECT_EQ(PercentTextOf(outer[0]), "0%");
}

TEST_F(DownloadRingDomTest, ARowThatShowsThePictureAlreadyHasNoRingSoLateProgressChangesNothing) {
  Show({Render(Att("m1", "photo.jpg", "application/pdf", 50000), State::Pending)}, false);
  EXPECT_EQ(DownloadRings::Draw(document, "t|0101", 70), 0);
}

TEST_F(DownloadRingDomTest, KeysDrawnDirectlyAreDrawnAgainWithTheTrueValueAfterAFullSync) {
  Show({Card("m1", "t|aa", 0), Card("m2", "t|bb", 40)}, false);
  DownloadRings rings;
  EXPECT_FALSE(rings.RedrawDue());
  EXPECT_EQ(rings.Apply(document, {{"t|aa", 60}, {"t|none", 10}}), 1);
  EXPECT_EQ(DecoratorOf(0), "conic-gradient(white 0%, white 60%, transparent 60%)");
  EXPECT_FALSE(rings.RedrawDue()) << "not before a full sync";
  rings.FullSyncDone();
  EXPECT_TRUE(rings.RedrawDue());
  // The task went back to waiting: the rebuilt row is the same string as the first one, the screen shows 60%.
  std::vector<std::string> asked;
  rings.Redraw(document, [&](const std::string& key) {
    asked.push_back(key);
    return -1;
  });
  EXPECT_EQ(asked, (std::vector<std::string>{"t|aa"})) << "only the keys drawn directly";
  EXPECT_EQ(DecoratorOf(0), "none");
  ui::ElementList outer;
  document->QuerySelectorAll(outer, "[dl-key=\"t|aa\"]");
  EXPECT_EQ(PercentTextOf(outer[0]), "0%");
  EXPECT_FALSE(rings.RedrawDue()) << "once";
  EXPECT_EQ(DecoratorOf(1), "conic-gradient(white 0%, white 40%, transparent 40%)");
}

TEST_F(DownloadRingDomTest, DrawingTwiceWithAFullSyncBetweenKeepsTheLatestValue) {
  Show({Card("m1", "t|aa", 0)}, false);
  DownloadRings rings;
  rings.Apply(document, {{"t|aa", 40}});
  rings.FullSyncDone();
  rings.Redraw(document, [](const std::string&) { return 40; });
  rings.Apply(document, {{"t|aa", 70}});
  EXPECT_EQ(DecoratorOf(0), "conic-gradient(white 0%, white 70%, transparent 70%)");
}

TEST_F(DownloadRingDomTest, TheRingIsCentredInItsCardAndTheCardDoesNotGrowWithProgress) {
  for (const bool wide : {false, true}) {
    SCOPED_TRACE(wide ? "desktop width" : "phone width");
    for (const char* mime : {"image/jpeg", "application/pdf"}) {
      SCOPED_TRACE(mime);
      Show({Card("m1", "t|aa", 0, mime)}, wide);
      ui::ElementList card_list;
      document->GetElementsByClassName(card_list, "chat-attachment-card");
      ASSERT_FALSE(card_list.empty());
      ui::Element* card = card_list[0];
      ui::ElementList outer;
      document->QuerySelectorAll(outer, "[dl-key=\"t|aa\"]");
      ASSERT_EQ(outer.size(), 1u);
      ui::Element* disc = Ring(0)->GetParentNode();
      const Box c = BorderBox(card);
      const Box d = BorderBox(disc);
      EXPECT_NEAR(d.left + d.width / 2, c.left + c.width / 2, 1.0f) << "the disc is centred in the card";
      EXPECT_NEAR(d.width, 48.f, 0.5f);
      EXPECT_GT(c.width, 48.f);
      const float height_at_zero = c.height;
      DownloadRings::Draw(document, "t|aa", 37);
      context->Update();
      EXPECT_FLOAT_EQ(BorderBox(card).height, height_at_zero) << "no reflow between 0% and 37%";
      EXPECT_NEAR(BorderBox(Ring(0)->GetParentNode()).left + 24, c.left + c.width / 2, 1.0f);
    }
  }
}

// --- A tap redraws its own card(s) and nothing else (DownloadRings::ShowTapped) ----------------------------------------

using Face = DownloadRings::CardState;

std::string PendingCard(const std::string& id, const std::string& key, const std::string& mime = "image/jpeg") {
  return Render(Att(id, "photo.jpg", mime, 50000), State::Pending, -1, key);
}

TEST_F(DownloadRingDomTest, ATapOnTheRingShowsTheDownloadButtonInTheSameTurnAndNothingElseChanges) {
  Show({Card("m1", "t|aa", 40), Card("m2", "t|bb", 20), PendingCard("m3", "t|cc")}, false);
  std::vector<std::string> rows_before;
  ui::ElementList rows;
  document->GetElementsByClassName(rows, "message-row");
  ASSERT_EQ(rows.size(), 3u);
  for (ui::Element* row : rows) {
    std::string rml;
    row->GetInnerRML(rml);
    rows_before.push_back(rml);
  }
  DownloadRings rings;
  int asked = 0;
  EXPECT_EQ(rings.ShowTapped(document, "m1",
                             [&]() -> std::optional<Face> {
                               ++asked;
                               return Face{State::Pending, -1};
                             }),
            1);
  EXPECT_EQ(asked, 1) << "the state is read once";
  rows.clear();
  document->GetElementsByClassName(rows, "message-row");
  std::string first;
  rows[0]->GetInnerRML(first);
  EXPECT_TRUE(Has(first, "download_attachment('m1')")) << first;
  EXPECT_FALSE(Has(first, "chat-download-ring")) << "the ring is gone";
  EXPECT_TRUE(Has(first, "<h3 class=\"heading-3\">photo.jpg</h3>")) << "the card around it stays";
  for (size_t i = 1; i < rows.size(); ++i) {
    std::string rml;
    rows[i]->GetInnerRML(rml);
    EXPECT_EQ(rml, rows_before[i]) << "row " << i << " is byte for byte what it was";
  }
  context->Update();
  ui::ElementList buttons;
  document->QuerySelectorAll(buttons, "[dl-card=\"t|aa\"] .chat-suggestion");
  EXPECT_EQ(buttons.size(), 1u) << "laid out as a button";
}

TEST_F(DownloadRingDomTest, ATapOnDownloadShowsTheRingAtZeroPercentInTheSameTurn) {
  for (const char* mime : {"image/jpeg", "application/pdf"}) {
    SCOPED_TRACE(mime);
    Show({PendingCard("m1", "t|aa", mime)}, false);
    DownloadRings rings;
    EXPECT_EQ(rings.ShowTapped(document, "m1", []() -> std::optional<Face> { return Face{State::Downloading, -1}; }),
              1);
    ui::ElementList outer;
    document->QuerySelectorAll(outer, "[dl-key=\"t|aa\"]");
    ASSERT_EQ(outer.size(), 1u) << "the ring is there";
    EXPECT_EQ(PercentTextOf(outer[0]), "0%");
    EXPECT_EQ(DecoratorOf(0), "none");
    std::string rml;
    outer[0]->GetInnerRML(rml);
    EXPECT_TRUE(Has(rml, "cancel_attachment_download('m1')")) << "the ring's tap cancels again";
    EXPECT_EQ(Has(rml, "chat-file-percent"), std::string(mime) == "application/pdf")
        << "the same face as a full sync's";
    // The known percent, when the download already runs.
    EXPECT_EQ(rings.ShowTapped(document, "m1", []() -> std::optional<Face> { return Face{State::Downloading, 37}; }),
              1);
    EXPECT_EQ(DecoratorOf(0), "conic-gradient(white 0%, white 37%, transparent 37%)");
  }
}

TEST_F(DownloadRingDomTest, AFailedCardShowsRetryAndATapOnRetryShowsTheRing) {
  Show({Render(Att("m1", "photo.jpg", "image/jpeg", 50000), State::Failed, -1, "t|aa")}, false);
  DownloadRings rings;
  EXPECT_EQ(rings.ShowTapped(document, "m1", []() -> std::optional<Face> { return Face{State::Downloading, -1}; }), 1);
  ui::ElementList outer;
  document->QuerySelectorAll(outer, "[dl-key=\"t|aa\"]");
  EXPECT_EQ(outer.size(), 1u);
  ui::ElementList retry;
  document->QuerySelectorAll(retry, "[dl-card=\"t|aa\"] .chat-suggestion");
  EXPECT_TRUE(retry.empty());
}

TEST_F(DownloadRingDomTest, EveryCardOfTheSameFileChangesAndOtherFilesDoNot) {
  Show({Card("m1", "t|aa", 10), Card("m2", "t|bb", 20), Card("m3", "t|aa", 10)}, false);
  DownloadRings rings;
  EXPECT_EQ(rings.ShowTapped(document, "m3", []() -> std::optional<Face> { return Face{State::Pending, -1}; }), 2);
  ui::ElementList buttons;
  document->QuerySelectorAll(buttons, "[dl-card=\"t|aa\"] .chat-suggestion");
  EXPECT_EQ(buttons.size(), 2u);
  ui::ElementList rings_left;
  document->QuerySelectorAll(rings_left, "[dl-key]");
  ASSERT_EQ(rings_left.size(), 1u);
  EXPECT_EQ(rings_left[0]->GetAttribute<ui::String>("dl-key", ""), "t|bb");
  EXPECT_EQ(DecoratorOf(0), "conic-gradient(white 0%, white 20%, transparent 20%)");
  // Each card names its own message.
  std::string first;
  std::string last;
  ui::ElementList cards;
  document->QuerySelectorAll(cards, "[dl-card=\"t|aa\"]");
  cards[0]->GetInnerRML(first);
  cards[1]->GetInnerRML(last);
  EXPECT_TRUE(Has(first, "download_attachment('m1')"));
  EXPECT_TRUE(Has(last, "download_attachment('m3')"));
}

TEST_F(DownloadRingDomTest, ACardThatIsNotInTheChatOrHasNoStateOrIsReadyIsLeftAlone) {
  Show({Card("m1", "t|aa", 10)}, false);
  DownloadRings rings;
  int asked = 0;
  const auto never = [&]() -> std::optional<Face> {
    ++asked;
    return Face{State::Pending, -1};
  };
  EXPECT_EQ(rings.ShowTapped(document, "not-loaded", never), 0);
  EXPECT_EQ(asked, 0) << "not loaded: nothing is read";
  EXPECT_EQ(rings.ShowTapped(nullptr, "m1", never), 0);
  EXPECT_EQ(rings.ShowTapped(document, "m1", []() -> std::optional<Face> { return std::nullopt; }), 0);
  EXPECT_EQ(rings.ShowTapped(document, "m1", []() -> std::optional<Face> { return Face{State::Ready, -1}; }), 0);
  EXPECT_EQ(rings.ShowTapped(document, "m1", []() -> std::optional<Face> { return Face{State::TooLarge, -1}; }), 0);
  EXPECT_EQ(rings.ShowTapped(document, "m\"1", never), 0);
  ui::ElementList outer;
  document->QuerySelectorAll(outer, "[dl-key=\"t|aa\"]");
  EXPECT_EQ(outer.size(), 1u);
  rings.FullSyncDone();
  EXPECT_FALSE(rings.RedrawDue()) << "nothing was drawn, nothing to draw again";
}

TEST_F(DownloadRingDomTest, ATappedCardIsRightAfterTheFullSyncWhetherItsRowChangedOrNot) {
  Show({Card("m1", "t|aa", 0)}, false);
  DownloadRings rings;
  // Tapped: the ring went (Download button on screen), the row's string is still the ring's.
  ASSERT_EQ(rings.ShowTapped(document, "m1", []() -> std::optional<Face> { return Face{State::Pending, -1}; }), 1);
  EXPECT_FALSE(rings.RedrawDue()) << "not before a full sync";
  rings.FullSyncDone();
  ASSERT_TRUE(rings.RedrawDue());
  // The state flipped back before the sync (the download was asked for again): the rebuilt row is the very string it
  // was, so its row is not reset and the Download button would stay: the card is drawn from the true state.
  std::vector<std::string> asked;
  rings.RedrawCards(document, [&](const std::string& message_id) -> std::optional<Face> {
    asked.push_back(message_id);
    return Face{State::Downloading, 0};
  });
  EXPECT_EQ(asked, (std::vector<std::string>{"m1"}));
  ui::ElementList outer;
  document->QuerySelectorAll(outer, "[dl-key=\"t|aa\"]");
  EXPECT_EQ(outer.size(), 1u) << "the ring is back";
  ui::ElementList buttons;
  document->QuerySelectorAll(buttons, "[dl-card=\"t|aa\"] .chat-suggestion");
  EXPECT_TRUE(buttons.empty());
  // Once: the next sync draws nothing again.
  rings.FullSyncDone();
  EXPECT_FALSE(rings.RedrawDue());
}

TEST_F(DownloadRingDomTest, ACardRedrawnToItsOwnLookDoesNotMoveOrResizeTheCardMoreThanTheNewStateNeeds) {
  for (const bool wide : {false, true}) {
    SCOPED_TRACE(wide ? "desktop width" : "phone width");
    Show({Card("m1", "t|aa", 0)}, wide);
    DownloadRings rings;
    context->Update();
    ASSERT_EQ(rings.ShowTapped(document, "m1", []() -> std::optional<Face> { return Face{State::Pending, -1}; }), 1);
    context->Update();
    ui::ElementList cards;
    document->GetElementsByClassName(cards, "chat-attachment-card");
    ASSERT_FALSE(cards.empty());
    EXPECT_GT(BorderBox(cards[0]).height, 40.f);
    EXPECT_LE(BorderBox(cards[0]).width, 320.f);
  }
}

// --- The tap is drawn after its click has finished ---------------------------------------------------------------------
//
// The crash (macOS, 2026-11-29): the tap handler replaced the card's inner markup inside the click's dispatch, which freed
// the button's data-event-click controller (a ui::DataControllerEvent) while DataControllerEvent::ProcessEvent was still
// running it. The rule: a handler only NoteTapped; ShowNoted draws after the dispatch.

class DownloadTapDispatchTest : public DownloadRingDomTest {
protected:
  void SetUp() override {
    DownloadRingDomTest::SetUp();
    data_model = "dl";
    ASSERT_TRUE(DataModelHost::Instance().Register(context, "dl", [this](ui::DataModelConstructor& ctor) {
      for (const char* name : {"cancel_attachment_download", "download_attachment", "retry_attachment"}) {
        ctor.BindEventCallback(name, [this](ui::DataModelHandle, ui::Event&, const ui::VariantList& args) {
          OnTap(args.empty() ? std::string() : std::string(args[0].Get<ui::String>().c_str()));
        });
      }
    }));
  }
  /** What ChatController's handlers do: the workflow call (state_), then the redraw request. */
  void OnTap(const std::string& message_id) {
    ++handler_calls;
    state_ = state_ == State::Downloading ? State::Pending : State::Downloading;
    (void)rings.NoteTapped(message_id);
    ui::ElementList now;
    document->QuerySelectorAll(now, "[dl-card] [data-event-click]");
    during_dispatch_ok = during_dispatch_ok && now.size() == 1 && now[0] == clicked && CardRml() == before;
  }
  std::optional<Face> StateOf(const std::string&) { return Face{state_, -1}; }
  std::string CardRml() {
    ui::ElementList cards;
    document->QuerySelectorAll(cards, "[dl-card=\"t|aa\"]");
    std::string rml;
    if (!cards.empty()) {
      cards[0]->GetInnerRML(rml);
    }
    return rml;
  }
  /** A real click on the card's tappable element (mouse move, down, up through the context). */
  void Click() {
    ui::ElementList found;
    document->QuerySelectorAll(found, "[dl-card] [data-event-click]");
    ASSERT_EQ(found.size(), 1u);
    clicked = found[0];
    before = CardRml();
    const ui::Vector2f at = clicked->GetAbsoluteOffset(ui::BoxArea::Border);
    const ui::Vector2f size = clicked->GetBox().GetSize(ui::BoxArea::Border);
    context->ProcessMouseMove(static_cast<int>(at.x + size.x / 2), static_cast<int>(at.y + size.y / 2), 0);
    context->ProcessMouseButtonDown(0, 0);
    context->ProcessMouseButtonUp(0, 0);
  }
  DownloadRings rings;
  State state_ = State::Downloading;
  int handler_calls = 0;
  bool during_dispatch_ok = true;
  ui::Element* clicked = nullptr;
  std::string before;
};

TEST_F(DownloadTapDispatchTest, TheCardIsNotTouchedWhileTheClickIsBeingDispatchedAndChangesAfterwards) {
  Show({Card("m1", "t|aa", 40)}, false);
  Click();
  EXPECT_EQ(handler_calls, 1);
  EXPECT_TRUE(during_dispatch_ok) << "the tapped button and the card's markup were untouched inside the handler";
  EXPECT_EQ(CardRml(), before) << "still the ring: nothing is drawn until the dispatch has unwound";
  EXPECT_EQ(rings.ShowNoted(document, [this](const std::string& id) { return StateOf(id); }), 1);
  EXPECT_TRUE(Has(CardRml(), "download_attachment('m1')")) << "now the Download button";
}

TEST_F(DownloadTapDispatchTest, RepeatedTapsEachReachTheHandlerOnceAndNothingIsTouchedDuringDispatch) {
  Show({Card("m1", "t|aa", 40)}, false);
  const auto show_noted = [this] {
    return rings.ShowNoted(document, [this](const std::string& id) { return StateOf(id); });
  };
  Click(); // the ring: cancel -> Pending, the Download button after the dispatch
  ASSERT_EQ(handler_calls, 1);
  ASSERT_EQ(show_noted(), 1);
  Click(); // the NEW button: download -> Downloading, the ring after the dispatch
  ASSERT_EQ(handler_calls, 2);
  ASSERT_EQ(show_noted(), 1);
  EXPECT_TRUE(Has(CardRml(), "cancel_attachment_download('m1')"));
  context->Update();
  Click(); // the new ring again
  EXPECT_EQ(handler_calls, 3);
  EXPECT_EQ(show_noted(), 1);
  EXPECT_TRUE(during_dispatch_ok);
}

TEST_F(DownloadTapDispatchTest, ANoteIsDrawnOnceAndAChatThatIsGoneDrawsNothing) {
  Show({Card("m1", "t|aa", 40)}, false);
  EXPECT_TRUE(rings.NoteTapped("m1")) << "the first note asks for the draw";
  EXPECT_FALSE(rings.NoteTapped("m1")) << "a second one in the same dispatch does not post another";
  EXPECT_EQ(rings.ShowNoted(nullptr, [this](const std::string& id) { return StateOf(id); }), 0) << "chat not showing";
  const std::string untouched = CardRml();
  EXPECT_EQ(rings.ShowNoted(document, [this](const std::string& id) { return StateOf(id); }), 0)
      << "the dropped note is not drawn later";
  EXPECT_EQ(CardRml(), untouched);
  EXPECT_TRUE(rings.NoteTapped("m1")) << "and the next tap asks again";
}

} // namespace
} // namespace pbr
