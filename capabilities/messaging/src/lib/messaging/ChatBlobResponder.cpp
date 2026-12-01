#include "lib/messaging/ChatBlobResponder.h"

#include "lib/content/AttachmentContentCipher.h"
#include "lib/conversation/PeerDirectRequestChat.h"
#include "foundation/crypto/AttachmentContentHash.h"
#include "foundation/crypto/CryptoUtil.h"
#include "lib/messaging/AttachmentCache.h"
#include "lib/delivery/ChatPayloadCodec.h"
#include "common/chat/MessagingLimits.h"
#include <unordered_set>
#include "common/PbrCompat.h"

namespace pbr {

namespace {

/** Hex content hashes of every attachment message in the thread (pending blobs they name are kept). */
std::unordered_set<std::string> ReferencedAttachmentHashes(IThreadStore& store, const std::string& thread_id) {
  std::unordered_set<std::string> hashes;
  auto page = store.GetMessagesPage(thread_id, std::nullopt, 10000);
  if (!page) {
    return hashes;
  }
  for (const ThreadMessage& message : *page) {
    if (message.content_type != ChatContentType::Attachment) {
      continue;
    }
    auto fields = ChatPayloadCodec::DecodeAttachmentJson(message.payload_json);
    if (fields && fields->content_hash.size() == kAttachmentContentHashSize) {
      hashes.insert(AttachmentHashHex(fields->content_hash));
    }
  }
  return hashes;
}

} // namespace

Roe<std::vector<uint8_t>> ChatBlobResponder::ServeFetch(IThreadStore& store, const ChatBlobRequest& request,
                                                        const std::string& local_account_id,
                                                        const std::string& profile_data_dir,
                                                        const ChatBlobContentSource& content,
                                                        const ChatBlobRequester& requester) {
  if (request.op == ChatBlobOp::FetchPublic) {
    if (local_account_id.empty()) {
      return Error("Local account identity missing");
    }
    if (request.peer_identity_value != local_account_id) {
      return Error("Chat-blob request targets a different peer stream");
    }
    if (request.requester_identity_value.empty()) {
      return Error("Public CAS fetch missing requester identity");
    }
    if (!content.pinned_public) {
      return Error("Public content is not served here");
    }
    auto content_id = HexToBytes(request.content_hash_hex);
    if (!content_id || content_id->size() != kAttachmentContentHashSize) {
      return Error("Invalid public CAS content id");
    }
    auto bytes = content.pinned_public(*content_id);
    if (!bytes) {
      return bytes.error();
    }
    if (bytes->size() > kMaxDirectAttachmentBytes) {
      return Error("Public CAS object too large");
    }
    return std::vector<uint8_t>(bytes->begin(), bytes->end());
  }

  if (request.op != ChatBlobOp::Fetch) {
    return Error("Expected fetch chat-blob request");
  }
  // The chat is the signer's with us (the conversation's); serving its content is ours.
  auto chat = PeerDirectRequestChat::AuthorizeBlobRequest(store, request, local_account_id, requester.remote_peer_id,
                                                          requester.signing_keys, requester.now_ms);
  if (!chat) {
    return chat.error();
  }

  auto hash = HexToBytes(request.content_hash_hex);
  if (!hash || hash->size() != kAttachmentContentHashSize) {
    return Error("Invalid attachment content hash");
  }

  auto fields = PeerDirectRequestChat::SentAttachmentInThread(store, chat->id, *hash);
  if (!fields) {
    return fields.error();
  }

  auto pending = LoadPendingAttachmentCiphertext(profile_data_dir, chat->id, *hash);
  if (pending) {
    return std::vector<uint8_t>(pending->begin(), pending->end());
  }

  if (!content.private_plaintext) {
    return Error("Attachment content unavailable (profile locked)");
  }
  auto plaintext = content.private_plaintext(fields->content_hash);
  if (!plaintext) {
    return plaintext.error();
  }

  auto encrypted = AttachmentContentCipher::EncryptWithNonce(fields->content_key, *plaintext, fields->blob_nonce);
  if (!encrypted) {
    return encrypted.error();
  }
  return std::vector<uint8_t>(encrypted->ciphertext.begin(), encrypted->ciphertext.end());
}

Roe<void> ChatBlobResponder::ServePush(IThreadStore& store, const ChatBlobRequest& request,
                                       const std::string& local_account_id, const std::string& profile_data_dir,
                                       const std::vector<uint8_t>& ciphertext, const ChatBlobRequester& requester,
                                       const ChatBlobPushGate& push_gate) {
  if (request.op != ChatBlobOp::Push) {
    return Error("Expected push chat-blob request");
  }
  auto chat = PeerDirectRequestChat::AuthorizeBlobRequest(store, request, local_account_id, requester.remote_peer_id,
                                                          requester.signing_keys, requester.now_ms);
  if (!chat) {
    return chat.error();
  }
  if (ciphertext.empty()) {
    return Error("Empty chat-blob push body");
  }
  if (ciphertext.size() > kMaxDirectAttachmentBytes + 64) {
    return Error("Chat-blob push body too large");
  }

  auto hash = HexToBytes(request.content_hash_hex);
  if (!hash || hash->size() != kAttachmentContentHashSize) {
    return Error("Invalid attachment content hash");
  }
  // A changed client can push as fast as it likes: the receiver's own pace and disk limits decide. Its budget is the
  // signer's (verified above): the body's requester_identity_value is bound to nobody, so it is never the key.
  if (push_gate && !push_gate(request.requester_account_id, ciphertext.size())) {
    return Error("Chat-blob push over the receive limits");
  }

  // Senders push before the attachment message itself arrives, so the hash cannot be required
  // to already be in thread history. SavePendingAttachmentCiphertext bounds orphan pushes (count
  // + TTL) per thread instead; blobs the thread's messages already name are exempt (they may sit
  // unopened for longer when auto-download deferred them).
  return SavePendingAttachmentCiphertext(profile_data_dir, chat->id, *hash, ciphertext,
                                         ReferencedAttachmentHashes(store, chat->id));
}

} // namespace pbr
