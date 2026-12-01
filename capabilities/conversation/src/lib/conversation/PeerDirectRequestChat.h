#pragma once

#include "common/Error.h"
#include "common/chat/ChatBlobTypes.h"
#include "common/chat/ThreadChannel.h"
#include "common/content/ContentRef.h"
#include "common/thread/IThreadCatalog.h"
#include "common/thread/IThreadTranscript.h"
#include "common/thread/ThreadTypes.h"

#include <cstdint>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

class IPeerSigningKeyResolver;

/**
 * The chat a peer-direct (Amp) request asks in, on this device. A thread id is local to each device (chat-storage
 * D056): the one a requester names is its own and never matches ours, so the chat is found from who signed the
 * request (delivery's PeerRequestAuth) and the channel. Serving what the request asks for is the product's.
 */
namespace PeerDirectRequestChat {

/**
 * Our direct thread with `requester_account_id` on `channel`, end-to-end only: the chat of a request that account
 * signed (its verified `requester_account_id`). An error when we have no such chat, or it is not end-to-end.
 */
Roe<Thread> RequesterDirectThread(const IThreadCatalog& catalog, const std::string& requester_account_id,
                                  ThreadChannel channel);

/**
 * A chat-blob request's chat (fetch or push): the request is for us (`local_account_id`), verified as signed by its
 * `requester_account_id` for the link it came on (`remote_peer_id`, PeerRequestAuth), and that account has an
 * end-to-end chat with us on the request's channel (RequesterDirectThread).
 */
Roe<Thread> AuthorizeBlobRequest(const IThreadCatalog& catalog, const ChatBlobRequest& request,
                                 const std::string& local_account_id, const std::string& remote_peer_id,
                                 IPeerSigningKeyResolver* signing_keys, int64_t now_ms);

/**
 * The attachment this device sent in the thread with `content_hash`, as its message carries it: only what we sent
 * the requester is ever served to it. A row the peer sent us names a key of the peer's choosing, so it never
 * authorizes serving our content. Reads the thread's latest 10000 messages.
 */
Roe<ContentRef> SentAttachmentInThread(const IThreadTranscript& transcript, const std::string& thread_id,
                                       const std::vector<uint8_t>& content_hash);

} // namespace PeerDirectRequestChat

} // namespace pbr
