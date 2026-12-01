#include "lib/conversation/PeerDirectRequestChat.h"

#include "common/chat/MessageRecordTypes.h"
#include "common/directory/DirectoryJson.h"
#include "foundation/crypto/AttachmentContentHash.h"
#include "lib/delivery/ChatPayloadCodec.h"
#include "lib/delivery/PeerRequestAuth.h"

#include <optional>
#include <utility>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr::PeerDirectRequestChat {

Roe<Thread> RequesterDirectThread(const IThreadCatalog& catalog, const std::string& requester_account_id,
                                  const ThreadChannel channel) {
  DirectChatTarget target;
  target.peer_identity_kind = ContactIdKindToString(mesh::ContactIdKind::Account);
  target.peer_identity_value = requester_account_id;
  target.channel = channel;

  auto thread = catalog.FindDirectThread(target);
  if (!thread || !*thread) {
    return Error("Requester is not a chat participant");
  }
  if (!ThreadChannelIsE2e((*thread)->channel)) {
    return Error("Peer-direct request requires E2E direct thread");
  }
  return std::move(**thread);
}

Roe<Thread> AuthorizeBlobRequest(const IThreadCatalog& catalog, const ChatBlobRequest& request,
                                 const std::string& local_account_id, const std::string& remote_peer_id,
                                 IPeerSigningKeyResolver* signing_keys, const int64_t now_ms) {
  if (local_account_id.empty()) {
    return Error("Local account identity missing");
  }
  if (request.peer_identity_value != local_account_id) {
    return Error("Chat-blob request targets a different peer stream");
  }
  if (request.requester_identity_value.empty()) {
    return Error("Chat-blob request missing auth fields");
  }
  // The requester is who signed the request, on the link it signed for — not who the body names.
  if (!signing_keys) {
    return Error("Request not authorized");
  }
  if (auto authorized = PeerRequestAuth::Verify(request, remote_peer_id, now_ms, *signing_keys); !authorized) {
    return authorized.error();
  }
  return RequesterDirectThread(catalog, request.requester_account_id, request.channel);
}

Roe<ContentRef> SentAttachmentInThread(const IThreadTranscript& transcript, const std::string& thread_id,
                                       const std::vector<uint8_t>& content_hash) {
  auto page = transcript.GetMessagesPage(thread_id, std::nullopt, 10000);
  if (!page) {
    return page.error();
  }
  for (const ThreadMessage& message : *page) {
    // Only what this device sent in the thread: the requester is the one it was sent to.
    if (message.content_type != ChatContentType::Attachment || message.sender_contact_id != kLocalSelfContactId) {
      continue;
    }
    auto fields = ChatPayloadCodec::DecodeAttachmentJson(message.payload_json);
    if (!fields || fields->content_hash.size() != kAttachmentContentHashSize) {
      continue;
    }
    if (fields->content_hash == content_hash) {
      return *fields;
    }
  }
  return Error("Attachment not found in thread history");
}

} // namespace pbr::PeerDirectRequestChat
