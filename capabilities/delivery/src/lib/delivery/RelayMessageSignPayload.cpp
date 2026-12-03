#include "lib/delivery/RelayMessageSignPayload.h"

#include "common/chat/RelayStreamKey.h"
#include "core/net/RelayMailboxSignPayload.h"

namespace pbr {

// The bytes themselves are pp-cpp-core's (lib/net/RelayMailboxSignPayload.h), which a relay (pp-node-plus's mailbox)
// rebuilds from the same plain fields to check them; these adapt the app's records to them.

std::vector<uint8_t> BuildRelayApiSendSignBytes(const std::string& audience, const RelayWireSendRecord& record,
                                                const int64_t timestamp, const pp::ExtArea& ext) {
  return BuildMailboxSendSignBytes(audience, record.sender_account_id, record.recipient_account_id, record.stream_id,
                                   record.index_key, timestamp, ext);
}

std::vector<uint8_t> BuildRelayApiPollInboxSignBytes(const std::string& audience,
                                                     const std::string& requester_account_id, const std::string& cursor,
                                                     const int64_t timestamp, const pp::ExtArea& ext) {
  return BuildMailboxPollSignBytes(audience, requester_account_id, cursor, timestamp, ext);
}

std::vector<uint8_t> BuildRelayApiAckInboxSignBytes(const std::string& audience,
                                                    const std::string& requester_account_id, const std::string& cursor,
                                                    const int64_t timestamp, const pp::ExtArea& ext) {
  return BuildMailboxAckSignBytes(audience, requester_account_id, cursor, timestamp, ext);
}

std::vector<uint8_t> BuildRelayApiClearInboxSignBytes(const std::string& audience,
                                                      const std::string& requester_account_id,
                                                      const std::string& before_created_at, const int64_t timestamp,
                                                      const pp::ExtArea& ext) {
  return BuildMailboxClearSignBytes(audience, requester_account_id, before_created_at, timestamp, ext);
}

std::vector<uint8_t> BuildRelayApiStreamHistorySignBytes(const std::string& audience, const ChatHistoryRequest& request,
                                                         const int64_t timestamp, const pp::ExtArea& ext) {
  MailboxStreamHistoryFields fields;
  fields.requester_account_id = request.requester_identity_value;
  fields.sender_account_id = request.peer_identity_value;
  fields.stream_id = BuildCanonicalRelayStreamKey(request.requester_identity_value, request.peer_identity_value,
                                                  request.channel, request.session_epoch);
  fields.min_index_key = request.min_sender_seq;
  fields.max_index_key = request.max_sender_seq;
  fields.limit = request.limit;
  fields.descending = request.order == "desc";
  return BuildMailboxStreamHistorySignBytes(audience, fields, timestamp, ext);
}

} // namespace pbr
