#include "lib/conversation/PeerDirectRequestChat.h"

#include "lib/conversation/testing/InMemoryConversationStore.h"
#include "lib/delivery/ChatPayloadCodec.h"
#include "lib/delivery/ChatPayloadValidator.h"
#include "common/chat/MessageRecordTypes.h"
#include "foundation/crypto/AttachmentContentHash.h"

#include <gtest/gtest.h>

namespace pbr {
namespace {

constexpr char kRequester[] = "account:requester";

class PeerDirectRequestChatTest : public ::testing::Test {
protected:
  Thread MakeDirectThread(const std::string& peer, const ThreadChannel channel) {
    DirectChatTarget target;
    target.peer_identity_kind = "account";
    target.peer_identity_value = peer;
    target.channel = channel;
    auto thread = store_.FindOrCreateDirectThread(target, "contact-" + peer, peer);
    EXPECT_TRUE(thread) << thread.error().message;
    return thread ? *thread : Thread{};
  }

  /** An attachment row in `thread`, sent by `sender`, carrying content hash `fill` repeated. */
  ContentRef AppendAttachment(const Thread& thread, const std::string& id, const std::string& sender,
                              const uint8_t fill) {
    ContentRef fields;
    fields.mime = "image/png";
    fields.filename = "photo.png";
    fields.byte_length = 5;
    fields.content_hash.assign(kAttachmentContentHashSize, fill);
    fields.content_key.assign(32, 0x55);
    fields.blob_nonce.assign(24, 0x66);
    auto encoded = ChatPayloadCodec::EncodeAttachment(fields, fields.filename);
    EXPECT_TRUE(encoded);
    auto message = ChatPayloadValidator::DecodeValidated(*encoded);
    EXPECT_TRUE(message);
    ThreadMessage row;
    row.id = id;
    row.thread_id = thread.id;
    row.sender_contact_id = sender;
    row.text = message->text;
    row.payload_json = message->payload_json;
    row.content_type = message->content_type;
    row.timestamp = 1;
    EXPECT_TRUE(store_.AppendMessage(row));
    return fields;
  }

  InMemoryConversationStore store_;
};

// The chat of a signed request is ours with the signer on its channel, whatever thread id the request names (D056).
TEST_F(PeerDirectRequestChatTest, TheRequestersChatIsOurDirectThreadWithItOnTheChannel) {
  const Thread e2e = MakeDirectThread(kRequester, ThreadChannel::E2e);
  MakeDirectThread("account:someone-else", ThreadChannel::E2e);

  auto chat = PeerDirectRequestChat::RequesterDirectThread(store_, kRequester, ThreadChannel::E2e);
  ASSERT_TRUE(chat) << chat.error().message;
  EXPECT_EQ(chat->id, e2e.id);

  EXPECT_FALSE(PeerDirectRequestChat::RequesterDirectThread(store_, "account:stranger", ThreadChannel::E2e))
      << "an account with no chat with us asks in none";
}

TEST_F(PeerDirectRequestChatTest, AChatThatIsNotEndToEndAnswersNoRequest) {
  MakeDirectThread(kRequester, ThreadChannel::None);
  EXPECT_FALSE(PeerDirectRequestChat::RequesterDirectThread(store_, kRequester, ThreadChannel::None));
}

// Only what this device sent the requester is served: a row the peer sent us names a key of the peer's choosing.
TEST_F(PeerDirectRequestChatTest, OnlyAnAttachmentWeSentInTheThreadIsFound) {
  const Thread thread = MakeDirectThread(kRequester, ThreadChannel::E2e);
  const ContentRef ours = AppendAttachment(thread, "ours", kLocalSelfContactId, 0x11);
  const ContentRef theirs = AppendAttachment(thread, "theirs", kRequester, 0x22);

  auto found = PeerDirectRequestChat::SentAttachmentInThread(store_, thread.id, ours.content_hash);
  ASSERT_TRUE(found) << found.error().message;
  EXPECT_EQ(found->content_hash, ours.content_hash);
  EXPECT_EQ(found->content_key, ours.content_key);

  EXPECT_FALSE(PeerDirectRequestChat::SentAttachmentInThread(store_, thread.id, theirs.content_hash))
      << "an attachment the peer sent us never authorizes serving";
  const Thread other = MakeDirectThread("account:someone-else", ThreadChannel::E2e);
  EXPECT_FALSE(PeerDirectRequestChat::SentAttachmentInThread(store_, other.id, ours.content_hash))
      << "what we sent in another chat is not this chat's";
}

} // namespace
} // namespace pbr
