#include "domain/attachments/SentRelayFile.h"

#include "lib/delivery/ChatPayloadCodec.h"

namespace pbr {

bool SentRelayFileGone(const std::string& payload_json, const int64_t sent_at_ms, const int64_t now_ms,
                       const RelayFileListResult* our_files) {
  auto fields = ChatPayloadCodec::DecodeAttachmentJson(payload_json);
  return fields && RelayFileGone(fields->url, sent_at_ms, now_ms, our_files);
}

} // namespace pbr
