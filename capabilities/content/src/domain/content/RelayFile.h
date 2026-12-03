#pragma once

#include "core/net/BlobClient.h"

#include <cstddef>
#include <cstdint>
#include <string>

#include "common/PbrCompat.h"

namespace pbr {

/** How long the relay keeps a file after its upload completed (RelayFileUrl: 7 days after `complete`). */
inline constexpr int64_t kRelayFileLifetimeMs = 7LL * 24 * 60 * 60 * 1000;
/** The most files one `blob/list` answer names (the relay's cap): a longer list may leave ours out. */
inline constexpr size_t kRelayFileListCap = 500;

/**
 * Whether the relay file a share link `url` names, uploaded by us at about `sent_at_ms`, is known to be gone at
 * `now_ms`. From `our_files` (our completed files on the relay we upload to; null when not known): listed — gone once
 * its `expires_at` has passed; missing from a complete list — gone (deleted or expired). Not known from the relay —
 * gone past kRelayFileLifetimeMs after the send. False when it cannot tell otherwise (no link, or not a relay file
 * link). The link's download count (WIRE_SCHEMAS: 10) is not known here.
 */
bool RelayFileGone(const std::string& url, int64_t sent_at_ms, int64_t now_ms, const RelayFileListResult* our_files);

} // namespace pbr
