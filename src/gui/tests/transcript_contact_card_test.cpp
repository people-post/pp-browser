// A contact card comes from the peer: its avatar_url is never used as a local image path.
#include "lib/storage/SqliteThreadStore.h"
#include "core/net/testing/MockOrgBackendClients.h"
#include "core/people/ContactsStore.h"
#include "core/people/DirectoryShadowCache.h"
#include "feature/conversations/InboxController.h"
#include "feature/conversations/PeerDisplaySources.h"
#include "gui/chat/TranscriptRml.h"
#include "common/Utilities.h"
#include "foundation/i18n/LocalizationService.h"
#include "lib/delivery/ChatPayloadCodec.h"

#include <algorithm>
#include <filesystem>
#include <gtest/gtest.h>
#include <memory>

namespace pbr {
namespace {

ByteVector TestDek() {
  ByteVector dek(32);
  for (size_t i = 0; i < dek.size(); ++i) {
    dek[i] = static_cast<uint8_t>(0xc0 + i);
  }
  return dek;
}

class TranscriptContactCardTest : public ::testing::Test {
protected:
  static void SetUpTestSuite() { ASSERT_TRUE(LocalizationService::Instance().LoadFromAssets(PP_BROWSER_ASSETS_DIR)); }

  void SetUp() override {
    LocalizationService::Instance().SetPreferredLanguage("en");
    data_dir_ = std::filesystem::temp_directory_path() / ("pp_contact_card_" + util::GenerateUuid());
    std::filesystem::remove_all(data_dir_);
    store_ = std::make_unique<SqliteThreadStore>(data_dir_.string());
    ASSERT_TRUE(store_->SetDek(TestDek()));
    contacts_ = std::make_unique<ContactsStore>(data_dir_.string());
    shadows_ = std::make_unique<DirectoryShadowCache>(directory_);
    labels_ = std::make_unique<PeerDisplayResolver>(*contacts_, PeerDisplaySourcesFrom(*shadows_));
    inbox_ = std::make_unique<InboxController>(*store_, *contacts_, *labels_, shadows_.get());
    Thread thread;
    thread.id = "thread-card";
    thread.kind = ThreadKind::Direct;
    thread.title = "Peer";
    thread.updated_at = 1;
    ASSERT_TRUE(store_->UpsertThread(thread));
  }

  void TearDown() override {
    inbox_.reset();
    labels_.reset();
    shadows_.reset();
    contacts_.reset();
    store_.reset();
    std::filesystem::remove_all(data_dir_);
  }

  // Appends a card carrying `avatar_url` and returns its rendered RML.
  std::string CardRml(const std::string& avatar_url) {
    const std::string id = "card-" + util::GenerateUuid();
    ThreadMessage message;
    message.id = id;
    message.thread_id = "thread-card";
    message.sender_contact_id = "account:peer";
    message.content_type = ChatContentType::ContactCard;
    message.text = "Alice";
    // Escape backslashes for JSON.
    std::string escaped;
    for (char c : avatar_url) {
      if (c == '\\') {
        escaped += "\\\\";
      } else {
        escaped += c;
      }
    }
    message.payload_json = R"({"contact_id":"contact:abc","display_name":"Alice","avatar_url":")" + escaped + R"("})";
    message.timestamp = util::NowUnixMs();
    EXPECT_TRUE(store_->AppendMessage(message));
    for (const MessageDisplayRow& row : RenderTranscript(inbox_->BuildTranscript("thread-card"), inbox_->Facts())) {
      if (std::string(row.message_id.c_str()) == id) {
        return row.content_rml.c_str();
      }
    }
    return "<no row>";
  }

  // Appends a card with exactly `payload_json` as message `id` and returns its rendered RML.
  std::string CardRmlOf(const std::string& id, const std::string& payload_json) {
    return RowOf(id, payload_json, "account:peer").content_rml.c_str();
  }

  // The same, the whole row, for a message from `sender`.
  MessageDisplayRow RowOf(const std::string& id, const std::string& payload_json, const std::string& sender) {
    ThreadMessage message;
    message.id = id;
    message.thread_id = "thread-card";
    message.sender_contact_id = sender;
    message.content_type = ChatContentType::ContactCard;
    message.text = "Alice";
    message.payload_json = payload_json;
    message.timestamp = util::NowUnixMs();
    EXPECT_TRUE(store_->AppendMessage(message));
    for (const MessageDisplayRow& row : RenderTranscript(inbox_->BuildTranscript("thread-card"), inbox_->Facts())) {
      if (std::string(row.message_id.c_str()) == id) {
        return row;
      }
    }
    ADD_FAILURE() << "no row for " << id;
    return {};
  }

  void ExpectNotRendered(const std::string& avatar_url) {
    const std::string rml = CardRml(avatar_url);
    EXPECT_EQ(rml.find(avatar_url), std::string::npos) << rml;
    EXPECT_EQ(rml.find("<img"), std::string::npos) << rml;
    EXPECT_NE(rml.find("Alice"), std::string::npos) << rml;
  }

  std::filesystem::path data_dir_;
  MockDirectoryClient directory_;
  std::unique_ptr<SqliteThreadStore> store_;
  std::unique_ptr<ContactsStore> contacts_;
  std::unique_ptr<DirectoryShadowCache> shadows_;
  std::unique_ptr<PeerDisplayResolver> labels_;
  std::unique_ptr<InboxController> inbox_;
};

TEST_F(TranscriptContactCardTest, AbsolutePathAvatarIsNotRendered) {
  ExpectNotRendered("/etc/hosts");
}

TEST_F(TranscriptContactCardTest, ParentDirectoryAvatarIsNotRendered) {
  ExpectNotRendered("../../../etc/hosts");
}

TEST_F(TranscriptContactCardTest, UncAvatarIsNotRendered) {
  ExpectNotRendered("\\\\attacker\\share\\a.png");
}

TEST_F(TranscriptContactCardTest, FileUrlAvatarIsNotRendered) {
  ExpectNotRendered("file:///etc/hosts");
}

TEST_F(TranscriptContactCardTest, NonRegularFileAvatarIsNotRendered) {
  ExpectNotRendered("/dev/zero");
}

// A tap on a card opens the person's page; the tap names the message, not the person.
TEST_F(TranscriptContactCardTest, ACardThatReadsCarriesTheTapToOpenIt) {
  ChatContactCardFields card;
  card.display_name = "Alice";
  card.card_json = R"({"account_id":"acct-alice"})";
  const std::string rml = CardRmlOf("card-tap-1", ChatPayloadCodec::ContactCardFieldsToJson(card));
  EXPECT_NE(rml.find("open_contact_card('card-tap-1')"), std::string::npos) << rml;
}

TEST_F(TranscriptContactCardTest, ACardThatDoesNotReadHasNoTap) {
  const std::string rml = CardRmlOf("card-tap-2", "this is not a card");
  EXPECT_EQ(rml.find("open_contact_card"), std::string::npos) << rml;
  EXPECT_NE(rml.find("Alice"), std::string::npos) << "its text still shows";
}

std::string AliceCard(const std::string& name) {
  ChatContactCardFields card;
  card.display_name = name;
  card.card_json = R"({"account_id":"account:utr-aljjJtUFbb_SGoGR0JABJ","nickname":"alice-nick"})";
  return ChatPayloadCodec::ContactCardFieldsToJson(card);
}

// A compact file-card look: the avatar, the name on one line, "Contact card" under it, and never the account id.
TEST_F(TranscriptContactCardTest, TheCardShowsTheNameAndCaptionButNeverTheAccountId) {
  const std::string rml = CardRmlOf("card-look-1", AliceCard("Alice"));
  EXPECT_EQ(rml.find("utr-"), std::string::npos) << rml;
  EXPECT_EQ(rml.find("account:"), std::string::npos) << rml;
  EXPECT_EQ(rml.find("alice-nick"), std::string::npos) << "only the sharer's name is shown";
  EXPECT_NE(rml.find("chat-file-card chat-contact-card"), std::string::npos) << "the file card's frame";
  EXPECT_NE(rml.find("<p class=\"chat-file-name chat-contact-name\">Alice</p>"), std::string::npos) << rml;
  EXPECT_NE(rml.find("<p class=\"chat-file-size\">Contact card</p>"), std::string::npos) << rml;
  EXPECT_NE(rml.find("chat-contact-avatar avatar-tone-"), std::string::npos) << "the initial on the list's colour";
  EXPECT_NE(rml.find("<p class=\"chat-contact-avatar-letter\">A</p>"), std::string::npos) << rml;
  EXPECT_NE(rml.find("chat-attachment-clock"), std::string::npos) << "the time slot sits in the card, as a file card's";
}

// The photo and colour come only from a card that passes the check (facts.card_account): the account it names, nobody
// for a card that fails or when nothing checks.
TEST_F(TranscriptContactCardTest, OnlyACardThatPassesTheCheckGetsAPhotoAndAColourByItsAccount) {
  auto facts = inbox_->Facts();
  std::vector<std::string> asked;
  std::vector<std::string> seeded;
  facts.sender_icon = [&asked](const std::string& id) {
    asked.push_back(id);
    return std::string();
  };
  facts.sender_stable_id = [&seeded](const std::string& id) {
    seeded.push_back(id);
    return id;
  };
  facts.card_account = [](const std::string& message_id, const ChatContactCardFields&) {
    return message_id == "card-acct-pass" ? std::string("acct-checked") : std::string();
  };
  const auto render = [&](const std::string& id) {
    // The JSON claims an account at its top level and in its keys: neither is read, only the checked answer is.
    ChatContactCardFields card{.display_name = "Alice",
                               .card_json = R"({"account_id":"acct-claimed","signing_public_key_b64":"a"})"};
    ThreadMessage message;
    message.id = id;
    message.thread_id = "thread-card";
    message.sender_contact_id = "account:peer";
    message.content_type = ChatContentType::ContactCard;
    message.payload_json = ChatPayloadCodec::ContactCardFieldsToJson(card);
    message.timestamp = util::NowUnixMs();
    EXPECT_TRUE(store_->AppendMessage(message));
    RenderTranscript(inbox_->BuildTranscript("thread-card"), facts);
  };
  render("card-acct-fail");
  EXPECT_EQ(std::count(asked.begin(), asked.end(), "acct-checked"), 0);
  EXPECT_EQ(std::count(asked.begin(), asked.end(), "acct-claimed"), 0) << "a failed card gets no photo lookup";
  EXPECT_EQ(std::count(seeded.begin(), seeded.end(), "acct-claimed"), 0);
  render("card-acct-pass");
  EXPECT_EQ(std::count(asked.begin(), asked.end(), "acct-checked"), 1) << "the checked account's photo is looked up";
  EXPECT_EQ(std::count(seeded.begin(), seeded.end(), "acct-checked"), 1) << "and its colour used";
  EXPECT_EQ(std::count(asked.begin(), asked.end(), "acct-claimed"), 0);
}

// Nothing checking at all (no facts.card_account) is a card that fails: the neutral look.
TEST_F(TranscriptContactCardTest, WithNoCheckTheCardGetsTheInitialOnTheDefaultColour) {
  auto facts = inbox_->Facts();
  facts.card_account = nullptr;
  int asked = 0;
  facts.sender_icon = [&asked](const std::string&) {
    ++asked;
    return std::string();
  };
  ChatContactCardFields card{.display_name = "Alice", .card_json = R"({"account_id":"acct-claimed"})"};
  ThreadMessage message;
  message.id = "card-nocheck";
  message.thread_id = "thread-card";
  message.sender_contact_id = "account:peer";
  message.content_type = ChatContentType::ContactCard;
  message.payload_json = ChatPayloadCodec::ContactCardFieldsToJson(card);
  message.timestamp = util::NowUnixMs();
  ASSERT_TRUE(store_->AppendMessage(message));
  std::string rml;
  for (const MessageDisplayRow& row : RenderTranscript(inbox_->BuildTranscript("thread-card"), facts)) {
    if (std::string(row.message_id.c_str()) == "card-nocheck") {
      rml = row.content_rml.c_str();
    }
  }
  EXPECT_EQ(asked, 0);
  EXPECT_NE(rml.find("<p class=\"chat-contact-avatar-letter\">A</p>"), std::string::npos) << rml;
}

TEST_F(TranscriptContactCardTest, TheNameIsEscaped) {
  const std::string rml = CardRmlOf("card-look-2", AliceCard("<b>Al</b> & co"));
  EXPECT_EQ(rml.find("<b>Al"), std::string::npos) << rml;
  EXPECT_NE(rml.find("&lt;b&gt;Al&lt;/b&gt; &amp; co"), std::string::npos) << rml;
}

TEST_F(TranscriptContactCardTest, OwnCardsSitOnTheRightAndReceivedOnesOnTheLeft) {
  const MessageDisplayRow own = RowOf("card-own", AliceCard("Alice"), kLocalSelfContactId);
  const MessageDisplayRow received = RowOf("card-recv", AliceCard("Alice"), "account:peer");
  EXPECT_NE(std::string(own.row_class.c_str()).find("message-row-user"), std::string::npos) << own.row_class.c_str();
  EXPECT_EQ(std::string(received.row_class.c_str()).find("message-row-user"), std::string::npos);
  // Both carry the file card's classes, which the stylesheet gives the outgoing look and the right alignment under
  // .message-row-user (and the incoming look elsewhere): there is no side logic of its own in the card.
  for (const MessageDisplayRow* row : {&own, &received}) {
    EXPECT_NE(std::string(row->content_rml.c_str()).find("chat-card chat-attachment-card chat-file-card"),
              std::string::npos);
  }
}

} // namespace
} // namespace pbr
