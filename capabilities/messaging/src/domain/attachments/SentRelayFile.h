#pragma once

#include "domain/content/RelayFile.h"

#include <cstdint>
#include <string>

#include "common/PbrCompat.h"

namespace pbr {

/**
 * Whether the server copy a message of ours sent at `sent_at_ms` points at (its attachment payload's share link) is
 * known to be gone at `now_ms`, so sending the message again would give the recipient nothing to download (B236):
 * content's RelayFileGone on the payload's link. False when the payload is not an attachment's.
 */
bool SentRelayFileGone(const std::string& payload_json, int64_t sent_at_ms, int64_t now_ms,
                       const RelayFileListResult* our_files);

} // namespace pbr
