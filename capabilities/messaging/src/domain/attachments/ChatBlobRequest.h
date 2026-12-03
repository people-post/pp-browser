#pragma once

#include "common/thread/ThreadTypes.h"
#include "core/people/ContactsStore.h"
#include "core/people/IdentityStore.h"

#include "common/Error.h"

#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * Build a peer-direct chat-blob request for a direct E2E thread (M010 relay routing). Its `thread_id` is sent empty:
 * our thread ids are this device's own (D056), and the receiver finds its chat from who signed the request.
 */
Roe<ChatBlobRequest> BuildChatBlobRequest(const Thread& thread, ContactsStore& contacts, IdentityStore& identity,
                                          ChatBlobOp op, const std::vector<uint8_t>& content_hash);

} // namespace pbr
