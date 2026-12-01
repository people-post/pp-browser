#include "lib/content/testing/InMemoryObjectIndex.h"
#include "lib/people/DevicePeerId.h"
#include "lib/people/CardKeys.h"
#include "lib/content/AttachmentContentCipher.h"
#include "domain/attachments/AttachmentContent.h"
#include "foundation/crypto/AttachmentContentHash.h"
#include "foundation/crypto/CryptoConstants.h"
#include "foundation/crypto/CryptoUtil.h"
#include "lib/messaging/AttachmentCache.h"
#include "lib/messaging/ChatBlobResponder.h"
#include "common/chat/MessagingJson.h"
#include "common/ValueJson.h"
#include "lib/delivery/ChatPayloadCodec.h"
#include "lib/delivery/ChatPayloadValidator.h"
#include "lib/conversation/testing/InMemoryConversationStore.h"
#include "lib/people/IdentityStore.h"
#include "lib/delivery/PeerRequestAuth.h"
#include "lib/people/PeerSigningKeyStore.h"
#include "common/Utilities.h"

#include <filesystem>
#include <gtest/gtest.h>

namespace {

using namespace pbr;

ByteVector TestDek() {
  ByteVector dek(kDataEncryptionKeySize);
  for (size_t i = 0; i < dek.size(); ++i) {
    dek[i] = static_cast<uint8_t>(0xa0 + i);
  }
  return dek;
}

class ChatBlobResponderHarness {
public:
  explicit ChatBlobResponderHarness(const std::string& suffix)
      : data_dir(std::filesystem::temp_directory_path() /
                 ("pp_browser_chat_blob_" + suffix + "_" + util::GenerateUuid())),
        store(),
        identity(data_dir.string(), "test"),
        requester((data_dir / "requester").string(), "requester"),
        keys_resolver(keys) {
    std::filesystem::remove_all(data_dir);
    std::filesystem::create_directories(data_dir / "requester");
    if (!identity.SetDek(TestDek()) || !store.SetDek(TestDek()) || !requester.SetDek(TestDek())) {
      throw std::runtime_error("dek setup failed");
    }
    if (!identity.LoadOrCreate() || !requester.LoadOrCreate()) {
      throw std::runtime_error("identity load failed");
    }
    requester_account = requester.Get()->account_id;
    requester_peer = *DevicePeerIdFromKey(requester.Get()->public_key_b64);
    PeerSigningKeyRecord key;
    key.signing_public_key_b64 =
        TypedKeyB64(pp::BlobKind::kSignaturePublicKey, requester.Get()->account_signing_public_key_b64).value();
    key.source = "test";
    keys.Put("account", requester_account, key);
    {
      LocalIdentity updated = *identity.Get();
      updated.registered = true;
      if (!identity.Update(updated)) {
        throw std::runtime_error("Failed to set test relay id");
      }
    }
    local_relay_id = identity.Get()->account_id;
    profile_data_dir = data_dir.string();
    content = MakeInMemoryIndexedCasStore(profile_data_dir, "profile-a");

    DirectChatTarget target;
    target.peer_identity_kind = "account";
    target.peer_identity_value = requester_account;
    target.channel = ThreadChannel::E2e;
    auto created = store.FindOrCreateDirectThread(target, "contact-peer", "Peer");
    if (!created) {
      throw std::runtime_error("thread create failed");
    }
    thread = *created;
  }

  ContentRef MakeAttachmentFields() {
    auto hash = AttachmentContentHash(plain);
    if (!hash) {
      throw std::runtime_error("attachment hash failed");
    }
    ContentRef fields;
    fields.url = "https://cdn.example/blobs/peer-only";
    fields.mime = "image/png";
    fields.filename = "photo.png";
    fields.byte_length = plain.size();
    fields.content_hash.assign(hash->begin(), hash->end());
    fields.content_key.assign(kSessionKeySize, 0x55);
    fields.blob_nonce.assign(kAeadNonceSize, 0x66);
    return fields;
  }

  void SeedAttachmentMessage(const ContentRef& fields, const std::string& sender = kLocalSelfContactId) {
    auto encoded = ChatPayloadCodec::EncodeAttachment(fields, fields.filename);
    if (!encoded) {
      throw std::runtime_error("encode attachment failed");
    }
    auto message = ChatPayloadValidator::DecodeValidated(*encoded);
    if (!message) {
      throw std::runtime_error("validate attachment failed");
    }
    ThreadMessage row;
    row.id = "att-1";
    row.thread_id = thread.id;
    row.sender_contact_id = sender;
    row.text = message->text;
    row.payload_json = message->payload_json;
    row.content_type = message->content_type;
    row.timestamp = 1;
    row.delivery = MessageDelivery::Relayed;
    row.relay_visible = true;
    row.transport = MessageTransport::Local;
    if (!store.AppendMessage(row)) {
      throw std::runtime_error("append attachment failed");
    }
  }

  ChatBlobRequest MakeFetchRequest(const ContentRef& fields) {
    ChatBlobRequest request;
    request.op = ChatBlobOp::Fetch;
    request.requester_identity_kind = "account";
    request.requester_identity_value = "account:peer";
    request.peer_identity_kind = "account";
    request.peer_identity_value = local_relay_id;
    request.thread_id = thread.id;
    request.channel = ThreadChannel::E2e;
    request.content_hash_hex = AttachmentHashHex(fields.content_hash);
    return Signed(request);
  }

  ChatBlobRequest MakePushRequest(const ContentRef& fields) {
    ChatBlobRequest request = MakeFetchRequest(fields);
    request.op = ChatBlobOp::Push;
    return Signed(request);
  }

  ChatBlobRequest Signed(ChatBlobRequest request) {
    if (!PeerRequestAuth::Sign(request, requester_account, requester_peer, util::NowUnixMs(),
                               [this](const std::vector<uint8_t>& bytes) { return requester.SignBytes(bytes); })) {
      throw std::runtime_error("sign request");
    }
    return request;
  }

  /** The request arrived on the requester's own link. */
  ChatBlobRequester OnItsLink() { return ChatBlobRequester{requester_peer, &keys_resolver, util::NowUnixMs()}; }

  std::filesystem::path data_dir;
  InMemoryConversationStore store;
  IdentityStore identity;
  IdentityStore requester;
  PeerSigningKeyStore keys;
  PeerSigningKeyResolver keys_resolver;
  std::string requester_account;
  std::string requester_peer;
  Thread thread;
  std::string local_relay_id;
  std::string profile_data_dir;
  std::shared_ptr<CasStore> content;
  ByteVector plain{'h', 'e', 'l', 'l', 'o'};
};

} // namespace

TEST(ChatBlobResponderTest, RejectsNonParticipantRequester) {
  ChatBlobResponderHarness harness("reject");
  const auto fields = harness.MakeAttachmentFields();
  harness.SeedAttachmentMessage(fields);

  ChatBlobRequest request = harness.MakeFetchRequest(fields);
  auto deleted = harness.store.DeleteThread(harness.thread.id); // the signer has no thread with us
  ASSERT_TRUE(deleted && *deleted);

  auto response = ChatBlobResponder::ServeFetch(harness.store, request, harness.local_relay_id,
                                                harness.profile_data_dir, ChatBlobContentSource{}, harness.OnItsLink());
  EXPECT_FALSE(static_cast<bool>(response));
}

TEST(ChatBlobResponderTest, ServeFetchReturnsCiphertextForCachedPlaintext) {
  ChatBlobResponderHarness harness("serve");
  const auto fields = harness.MakeAttachmentFields();
  harness.SeedAttachmentMessage(fields);
  const ByteVector dek = TestDek();
  ASSERT_TRUE(static_cast<bool>(SaveAttachmentPlaintext(*harness.content, fields.content_hash, fields.mime,
                                                        harness.plain, fields.filename, dek)));

  ChatBlobContentSource content;
  content.private_plaintext = [&](const std::vector<uint8_t>& content_hash) {
    return LoadAttachmentPlaintext(*harness.content, content_hash, dek);
  };
  auto response = ChatBlobResponder::ServeFetch(harness.store, harness.MakeFetchRequest(fields), harness.local_relay_id,
                                                harness.profile_data_dir, content, harness.OnItsLink());
  ASSERT_TRUE(static_cast<bool>(response));

  const ByteVector cipher_bytes(response->begin(), response->end());
  auto decrypted =
      AttachmentContentCipher::Decrypt(fields.content_key, fields.blob_nonce, cipher_bytes, fields.content_hash);
  ASSERT_TRUE(static_cast<bool>(decrypted));
  EXPECT_EQ(*decrypted, harness.plain);
}

TEST(ChatBlobResponderTest, ServePushAcceptsHashBeforeAttachmentMessageArrives) {
  // Real wire order: the sender pushes the ciphertext first, then the attachment message
  // itself follows separately. ServePush must not require the hash to already be in history.
  ChatBlobResponderHarness harness("push-before-message");
  const auto fields = harness.MakeAttachmentFields();
  const ByteVector ciphertext{'c', 'i', 'p', 'h', 'e', 'r'};

  auto result = ChatBlobResponder::ServePush(harness.store, harness.MakePushRequest(fields), harness.local_relay_id,
                                             harness.profile_data_dir, ciphertext, harness.OnItsLink());
  ASSERT_TRUE(static_cast<bool>(result)) << result.error().message;

  auto loaded = LoadPendingAttachmentCiphertext(harness.profile_data_dir, harness.thread.id, fields.content_hash);
  ASSERT_TRUE(static_cast<bool>(loaded));
  EXPECT_EQ(*loaded, ciphertext);

  harness.SeedAttachmentMessage(fields);
}

// A thread id is local to each device (chat-storage D056): the requester names its own chat, never ours. The
// responder finds its chat with the requester from who signed the request (both devices mint their ids apart).
TEST(ChatBlobResponderTest, AFetchNamingTheRequestersOwnThreadIdIsServedFromOurs) {
  ChatBlobResponderHarness harness("fetch-own-thread-id");
  const auto fields = harness.MakeAttachmentFields();
  harness.SeedAttachmentMessage(fields);
  const ByteVector dek = TestDek();
  ASSERT_TRUE(static_cast<bool>(SaveAttachmentPlaintext(*harness.content, fields.content_hash, fields.mime,
                                                        harness.plain, fields.filename, dek)));
  ChatBlobContentSource content;
  content.private_plaintext = [&](const std::vector<uint8_t>& content_hash) {
    return LoadAttachmentPlaintext(*harness.content, content_hash, dek);
  };
  ChatBlobRequest request = harness.MakeFetchRequest(fields);
  request.thread_id = "the-requesters-own-thread-id";
  ASSERT_NE(request.thread_id, harness.thread.id);
  request = harness.Signed(request);

  auto response = ChatBlobResponder::ServeFetch(harness.store, request, harness.local_relay_id,
                                                harness.profile_data_dir, content, harness.OnItsLink());
  ASSERT_TRUE(static_cast<bool>(response)) << response.error().message;
  const ByteVector cipher_bytes(response->begin(), response->end());
  auto decrypted =
      AttachmentContentCipher::Decrypt(fields.content_key, fields.blob_nonce, cipher_bytes, fields.content_hash);
  ASSERT_TRUE(static_cast<bool>(decrypted));
  EXPECT_EQ(*decrypted, harness.plain);
}

TEST(ChatBlobResponderTest, APushNamingTheSendersOwnThreadIdIsKeptUnderOurs) {
  ChatBlobResponderHarness harness("push-own-thread-id");
  const auto fields = harness.MakeAttachmentFields();
  const ByteVector ciphertext{'c', 'i', 'p', 'h', 'e', 'r'};
  ChatBlobRequest request = harness.MakePushRequest(fields);
  request.thread_id = "the-senders-own-thread-id";
  request = harness.Signed(request);

  auto result = ChatBlobResponder::ServePush(harness.store, request, harness.local_relay_id, harness.profile_data_dir,
                                             ciphertext, harness.OnItsLink());
  ASSERT_TRUE(static_cast<bool>(result)) << result.error().message;
  auto ours = LoadPendingAttachmentCiphertext(harness.profile_data_dir, harness.thread.id, fields.content_hash);
  ASSERT_TRUE(static_cast<bool>(ours)) << "our chat with the sender finds the pushed copy when the message arrives";
  EXPECT_EQ(*ours, ciphertext);
  EXPECT_FALSE(static_cast<bool>(
      LoadPendingAttachmentCiphertext(harness.profile_data_dir, request.thread_id, fields.content_hash)))
      << "nothing is kept under an id that names no chat of ours";
}

// A request is sent with an empty thread id (our local ids stay ours; the field goes at the next auth version): read
// off the wire and signed over "", it is served from our chat with the signer.
TEST(ChatBlobResponderTest, ARequestSentWithNoThreadIdIsServed) {
  ChatBlobResponderHarness harness("no-thread-id");
  const auto fields = harness.MakeAttachmentFields();
  harness.SeedAttachmentMessage(fields);
  const ByteVector dek = TestDek();
  ASSERT_TRUE(static_cast<bool>(SaveAttachmentPlaintext(*harness.content, fields.content_hash, fields.mime,
                                                        harness.plain, fields.filename, dek)));
  ChatBlobContentSource content;
  content.private_plaintext = [&](const std::vector<uint8_t>& content_hash) {
    return LoadAttachmentPlaintext(*harness.content, content_hash, dek);
  };
  const auto as_received = [&harness](ChatBlobRequest request) {
    request.thread_id.clear();
    auto root = TryParseObject(DumpJson(ChatBlobRequestToJson(harness.Signed(request))));
    EXPECT_TRUE(root);
    auto received = ChatBlobRequestFromJson(*root);
    EXPECT_TRUE(received) << received.error().message;
    return *received;
  };

  auto fetched =
      ChatBlobResponder::ServeFetch(harness.store, as_received(harness.MakeFetchRequest(fields)),
                                    harness.local_relay_id, harness.profile_data_dir, content, harness.OnItsLink());
  ASSERT_TRUE(static_cast<bool>(fetched)) << fetched.error().message;

  ContentRef pushed = fields;
  pushed.content_hash.assign(kAttachmentContentHashSize, 0x7e);
  const ByteVector ciphertext{'c', 'i', 'p', 'h', 'e', 'r'};
  auto kept =
      ChatBlobResponder::ServePush(harness.store, as_received(harness.MakePushRequest(pushed)), harness.local_relay_id,
                                   harness.profile_data_dir, ciphertext, harness.OnItsLink());
  ASSERT_TRUE(static_cast<bool>(kept)) << kept.error().message;
  EXPECT_TRUE(AttachmentPendingCiphertextExists(harness.profile_data_dir, harness.thread.id, pushed.content_hash));
}

TEST(ChatBlobResponderTest, ServePushAsksTheGateAndAKeptPushIsOnlyWhatTheGateAdmits) {
  ChatBlobResponderHarness harness("push-gate");
  const auto fields = harness.MakeAttachmentFields();
  const ByteVector ciphertext{'c', 'i', 'p', 'h', 'e', 'r'};

  std::string seen_sender;
  uint64_t seen_bytes = 0;
  bool admit = false;
  const ChatBlobPushGate gate = [&](const std::string& sender, const uint64_t bytes) {
    seen_sender = sender;
    seen_bytes = bytes;
    return admit;
  };

  auto refused = ChatBlobResponder::ServePush(harness.store, harness.MakePushRequest(fields), harness.local_relay_id,
                                              harness.profile_data_dir, ciphertext, harness.OnItsLink(), gate);
  ASSERT_FALSE(static_cast<bool>(refused)) << "over the receiver's limits: refused, the sender uses the server";
  EXPECT_EQ(seen_sender, harness.requester_account) << "the account that signed the push";
  EXPECT_EQ(seen_bytes, ciphertext.size());
  EXPECT_FALSE(AttachmentPendingCiphertextExists(harness.profile_data_dir, harness.thread.id, fields.content_hash))
      << "a refused push leaves nothing on disk";

  admit = true;
  auto kept = ChatBlobResponder::ServePush(harness.store, harness.MakePushRequest(fields), harness.local_relay_id,
                                           harness.profile_data_dir, ciphertext, harness.OnItsLink(), gate);
  ASSERT_TRUE(static_cast<bool>(kept)) << kept.error().message;
  EXPECT_TRUE(AttachmentPendingCiphertextExists(harness.profile_data_dir, harness.thread.id, fields.content_hash));
}

// The gate's per-sender budget is the signer's: the body's requester_identity_value is signed, but nothing binds it to
// the account that signed, so a participant naming another account there neither dodges its own budget nor spends
// another's.
TEST(ChatBlobResponderTest, ThePushGateCountsThePushAgainstTheAccountThatSignedIt) {
  ChatBlobResponderHarness harness("push-gate-signer");
  const auto fields = harness.MakeAttachmentFields();
  const ByteVector ciphertext{'c', 'i', 'p', 'h', 'e', 'r'};
  std::vector<std::string> charged;
  const ChatBlobPushGate gate = [&](const std::string& sender, uint64_t /*bytes*/) {
    charged.push_back(sender);
    return true;
  };

  for (const std::string named : {"account:someone-else", "account:another-one"}) {
    ChatBlobRequest request = harness.MakePushRequest(fields);
    request.requester_identity_value = named; // rotated by the sender, then signed as it would send it
    request = harness.Signed(request);
    auto kept = ChatBlobResponder::ServePush(harness.store, request, harness.local_relay_id, harness.profile_data_dir,
                                             ciphertext, harness.OnItsLink(), gate);
    ASSERT_TRUE(static_cast<bool>(kept)) << kept.error().message;
  }
  EXPECT_EQ(charged, (std::vector<std::string>{harness.requester_account, harness.requester_account}));
}

TEST(ChatBlobResponderTest, ServePushRejectsPastPerThreadPendingCap) {
  ChatBlobResponderHarness harness("push-cap");
  const ByteVector ciphertext{'c', 'i', 'p', 'h', 'e', 'r'};

  Roe<void> last_result;
  for (int i = 0; i < 65; ++i) {
    ContentRef fields = harness.MakeAttachmentFields();
    fields.content_hash.assign(kAttachmentContentHashSize, static_cast<uint8_t>(i));
    last_result = ChatBlobResponder::ServePush(harness.store, harness.MakePushRequest(fields), harness.local_relay_id,
                                               harness.profile_data_dir, ciphertext, harness.OnItsLink());
  }
  EXPECT_FALSE(static_cast<bool>(last_result));
}

// Fetch serves only what this device sent in the requester's thread: an attachment row the peer
// sent us (its key, our content's hash) never authorizes serving our content.
TEST(ChatBlobResponderTest, FetchServesOnlyAttachmentsWeSent) {
  ChatBlobResponderHarness harness("ours-only");
  const auto fields = harness.MakeAttachmentFields();
  harness.SeedAttachmentMessage(fields, harness.requester_account); // a row the peer sent us
  const ByteVector dek = TestDek();
  ASSERT_TRUE(static_cast<bool>(SaveAttachmentPlaintext(*harness.content, fields.content_hash, fields.mime,
                                                        harness.plain, fields.filename, dek)));
  ChatBlobContentSource content;
  content.private_plaintext = [&](const std::vector<uint8_t>& content_hash) {
    return LoadAttachmentPlaintext(*harness.content, content_hash, dek);
  };
  auto response = ChatBlobResponder::ServeFetch(harness.store, harness.MakeFetchRequest(fields), harness.local_relay_id,
                                                harness.profile_data_dir, content, harness.OnItsLink());
  EXPECT_FALSE(static_cast<bool>(response));
}

// The requester is who signed the request, on the link it signed for.
TEST(ChatBlobResponderTest, FetchNeedsARequestSignedForItsLink) {
  ChatBlobResponderHarness harness("signed");
  const auto fields = harness.MakeAttachmentFields();
  harness.SeedAttachmentMessage(fields);
  const ChatBlobRequest request = harness.MakeFetchRequest(fields);

  ChatBlobRequester other_link = harness.OnItsLink();
  other_link.remote_peer_id = "QmSomeOtherPeer";
  EXPECT_FALSE(ChatBlobResponder::ServeFetch(harness.store, request, harness.local_relay_id, harness.profile_data_dir,
                                             ChatBlobContentSource{}, other_link));
  ChatBlobRequest unsigned_request = request;
  unsigned_request.signature.clear();
  EXPECT_FALSE(ChatBlobResponder::ServeFetch(harness.store, unsigned_request, harness.local_relay_id,
                                             harness.profile_data_dir, ChatBlobContentSource{}, harness.OnItsLink()));
}
