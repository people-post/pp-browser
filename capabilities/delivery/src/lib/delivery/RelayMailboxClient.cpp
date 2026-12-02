#include "lib/delivery/RelayMailboxClient.h"
#include "lib/people/RelayGrantSigner.h"

#include "common/Diag.h"
#include "common/Utilities.h"
#include "common/ValueJson.h"
#include "common/chat/MessagingJson.h"
#include "foundation/crypto/CryptoUtil.h"
#include "foundation/crypto/SignedBytes.h"
#include "foundation/error/AppError.h"
#include "lib/delivery/RelayMessageSignPayload.h"
#include "lib/people/CardKeys.h"

#include "common/Logger.h"
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

namespace {

std::string TruncateForLog(const std::string& text, const size_t max_chars) {
  if (text.size() <= max_chars) {
    return text;
  }
  return text.substr(0, max_chars) + "...";
}

Error RelayHttpStatusError(const ShareWord action, long status_code, const std::string& body) {
  DiagLine("relay.http_failed").Add("action", action).Add("status", status_code).Emit();
  std::string detail = std::string("Relay ") + action.c_str() + " failed with status " + std::to_string(status_code);
  std::string api_message;
  if (auto json = TryParseObject(body)) {
    if (auto err = json->getString("error")) {
      api_message = *err;
    } else if (auto message = json->getString("message")) {
      api_message = *message;
    }
  }
  if (!api_message.empty()) {
    detail += ": " + api_message;
  } else if (!body.empty()) {
    detail += " body=" + TruncateForLog(body, 200);
  }
  logging::getLogger("RelayMailboxClient").warning << detail;
  // A 4xx (but a timeout or a rate limit) is the relay refusing this request: final, not a hiccup.
  const bool refused = status_code >= 400 && status_code < 500 && status_code != 408 && status_code != 429;
  return AppError::Network(refused ? Err::Network::HttpRejected : Err::Network::HttpError, detail);
}

/** A refused call: the audience hears the codes it acts on (MR007); else the status says it, as before. */
Error RelayCallRefusal(IRelayAudience* audience, const ShareWord action, const long status, const std::string& body) {
  if (auto typed = NoteRelayRefusal(audience, status, body)) {
    return *typed;
  }
  return RelayHttpStatusError(action, status, body);
}

/** A send's refusal the client meets itself (its key, its grant) or the caller handles by kind (MR003 / MR005 / MR007). */
Error RelaySendRefusal(IRelayAudience* audience, const long status, const std::string& code, const std::string& body) {
  if (auto typed = NoteRelayRefusal(audience, status, body)) {
    return *typed; // wrong_audience: the sender tries the recipient's next relay
  }
  if (status == 404 && code == "recipient_not_registered") {
    return AppError::Network(Err::Network::RecipientNotRegistered, "Relay send: the recipient is not registered here");
  }
  if (status == 402 && code == "payment_required") {
    int64_t floor = 0;
    if (auto json = TryParseObject(body)) {
      floor = json->getIf<int64_t>("initiation_floor").value_or(0);
    }
    return AppError::Network(Err::Network::PaymentRequired,
                             "Relay send: the recipient charges strangers initiation_floor=" + std::to_string(floor));
  }
  if (status == 429 && code == "stranger_quota_exceeded") {
    return AppError::Auth(Err::Auth::StrangerQuota, "Relay send: the recipient's quota for strangers is spent");
  }
  if (status == 429) {
    return AppError::Auth(Err::Auth::RateLimited, "Relay rate limit exceeded");
  }
  return RelayHttpStatusError("send", status, body);
}

} // namespace

Error RelayPollHttpError(const long status_code, const std::string& body) {
  Error error = RelayHttpStatusError("poll", status_code, body);
  // The relay has no (active) registration for our account: told apart so we register again.
  if (status_code == 403 && RelayRefusalCode(body) == "not_registered") {
    return AppError::Auth(Err::Auth::NotRegistered, error.message);
  }
  return error;
}

bool IsRelayUserNotRegistered(const Error& error) {
  return AppError::CategoryOf(error) == ErrorCategory::Auth &&
         error.code == static_cast<int32_t>(Err::Auth::NotRegistered);
}

Roe<SignedRelayCommand> RelayMailboxClient::Sign(const int64_t timestamp, const RelayCommandBytes& build) const {
  return SignRelayCommand(audience_.get(), auth_signer_, timestamp, build);
}

RelayMailboxClient::RelayMailboxClient(std::shared_ptr<IRelayTransport> transport) : transport_(std::move(transport)) {}

void RelayMailboxClient::SetSendHooks(RelaySendHooks hooks) {
  std::lock_guard lock(hooks_mutex_);
  send_hooks_ = std::move(hooks);
}

RelaySendHooks RelayMailboxClient::SendHooks() const {
  std::lock_guard lock(hooks_mutex_);
  return send_hooks_;
}

Roe<void> RelayMailboxClient::PostSend(RelayWireSendRecord& record, const RelayEnvelope& envelope, SendRetry& retry) {
  retry = SendRetry::None;
  const int64_t timestamp = util::NowUnixMs();
  auto signed_send = Sign(timestamp, [&record, timestamp](const std::string& audience, const pp::ExtArea& ext) {
    return BuildRelayApiSendSignBytes(audience, record, timestamp, ext);
  });
  if (!signed_send) {
    return signed_send.error();
  }
  record.sign_version = signed_send->sign_version;
  record.audience = signed_send->audience;
  record.timestamp = signed_send->timestamp;
  record.signature = signed_send->signature;

  Object send_body = RelayWireSendRecordToJson(record);
  WriteExtB64(send_body, signed_send->ext); // the area it signed (SIGNED_FORMATS § 2.8)
  if (record.grant) {
    send_body.set("grant", RelayGrantToJson(*record.grant)); // grant v2 (SIGNED_FORMATS § 2.4)
  }
  const auto answer = transport_->Call(relay_op::kSend, send_body);
  if (!answer) {
    return answer.error();
  }
  const long status = answer->status;
  if (status >= 200 && status < 300) {
    return {};
  }
  const std::string& body = answer->body;
  const std::string code = RelayRefusalCode(body);
  // Which recipient the relay refused (a group fan-out sends one envelope per member).
  logging::getLogger("RelayMailboxClient").warning
      << "relay send refused status=" << status << " code=" << code << " recipient=" << record.recipient_account_id
      << " route=" << envelope.route.kind << " grant=" << (record.grant ? "yes" : "no");
  if (status == 401 && code == "sender_key_required" && record.sender_public_key_b64.empty()) {
    retry = SendRetry::WithKey; // the relay does not hold our key (we are not registered there): it hashes to us
  } else if (status == 401 && (code == "grant_expired" || code == "invalid_grant") && record.grant) {
    retry = SendRetry::WithoutGrant;
  }
  return RelaySendRefusal(audience_.get(), status, code, body);
}

Roe<void> RelayMailboxClient::Send(const RelayEnvelope& envelope) {
  auto record = RelayWireSendRecordFromEnvelope(envelope);
  if (!record) {
    return record.error();
  }
  const RelaySendHooks hooks = SendHooks();
  // A contact's send carries the recipient's grant (MR005); a send to our own mailbox needs none.
  if (record->recipient_account_id != record->sender_account_id && hooks.grant_for) {
    record->grant = hooks.grant_for(record->recipient_account_id);
  }
  // At most one change of each kind: our key once, the grant dropped once.
  for (int attempt = 0; attempt < 3; ++attempt) {
    SendRetry retry = SendRetry::None;
    auto sent = PostSend(*record, envelope, retry);
    if (sent || retry == SendRetry::None) {
      return sent;
    }
    if (retry == SendRetry::WithKey) {
      const std::string held = hooks.sender_public_key ? hooks.sender_public_key() : std::string();
      auto typed = held.empty() ? Roe<std::string>(Error("no account key"))
                                : TypedKeyB64(pp::BlobKind::kSignaturePublicKey, held);
      if (!typed) {
        return sent;
      }
      record->sender_public_key_b64 = std::move(*typed);
    } else {
      // A grant the relay does not take: ask for a new one, and send this once as a stranger meanwhile.
      if (hooks.grant_refused) {
        hooks.grant_refused(record->recipient_account_id);
      }
      record->grant.reset();
    }
  }
  return Error("Relay send: refused after its retries");
}

Roe<Object> RelayMailboxClient::SignedPollInboxBody(const std::string& requester_account_id,
                                                    const std::string& cursor) const {
  const int64_t timestamp = util::NowUnixMs();
  auto signed_poll = Sign(timestamp, [&](const std::string& audience, const pp::ExtArea& ext) {
    return BuildRelayApiPollInboxSignBytes(audience, requester_account_id, cursor, timestamp, ext);
  });
  if (!signed_poll) {
    return signed_poll.error();
  }
  Object body;
  body.set("requester_account_id", requester_account_id);
  body.set("cursor", cursor);
  PutSignedRelayCommand(body, *signed_poll);
  return body;
}

Roe<RelayPollResult> RelayMailboxClient::PollInbox(const std::string& requester_account_id, const std::string& cursor) {
  auto body = SignedPollInboxBody(requester_account_id, cursor);
  if (!body) {
    return body.error();
  }
  const auto answer = transport_->Call(relay_op::kPollInbox, *body);
  if (!answer) {
    return answer.error();
  }
  if (answer->status < 200 || answer->status >= 300) {
    if (auto typed = NoteRelayRefusal(audience_.get(), answer->status, answer->body)) {
      return *typed; // wrong_audience: the pin is checked again (MR007)
    }
    return RelayPollHttpError(answer->status, answer->body);
  }

  auto root = TryParseObject(answer->body);
  if (!root) {
    return Error("Invalid relay inbox JSON");
  }

  RelayPollResult result;
  if (auto next_cursor = root->getString("next_cursor")) {
    result.next_cursor = *next_cursor;
  }
  if (auto server_time = root->getIf<int64_t>("server_time")) {
    result.server_time_ms = *server_time;
  }
  if (const Array* messages = root->getArray("messages")) {
    for (const Value& item_value : messages->elements) {
      const Object* item = asObject(item_value);
      if (!item) {
        continue;
      }
      if (item->contains("blob_b64")) {
        auto inbound = ParseRelayInboundRecord(*item);
        if (!inbound) {
          logging::getLogger("RelayMailboxClient").warning << "inbox record skipped: " << inbound.error().message;
          continue;
        }
        auto envelope = RelayEnvelopeFromInboundRecord(*inbound);
        if (!envelope) {
          // The cursor moves past it: an envelope we cannot read is never seen again.
          logging::getLogger("RelayMailboxClient").warning
              << "inbox record skipped sender=" << inbound->sender_account_id << " stream=" << inbound->stream_id
              << ": " << envelope.error().message;
          continue;
        }
        if (result.server_time_ms) {
          envelope->relay_server_time_ms = result.server_time_ms;
        }
        result.messages.push_back(*envelope);
      } else {
        auto envelope = ParseRelayEnvelope(*item);
        if (envelope) {
          if (result.server_time_ms) {
            envelope->relay_server_time_ms = result.server_time_ms;
          }
          result.messages.push_back(*envelope);
        }
      }
    }
  }
  return result;
}

Roe<RelayDeleteResult> RelayMailboxClient::AckInbox(const std::string& requester_account_id,
                                                    const std::string& cursor) {
  if (cursor.empty()) {
    return Error("Missing inbox cursor");
  }
  const int64_t timestamp = util::NowUnixMs();
  auto signed_ack = Sign(timestamp, [&](const std::string& audience, const pp::ExtArea& ext) {
    return BuildRelayApiAckInboxSignBytes(audience, requester_account_id, cursor, timestamp, ext);
  });
  if (!signed_ack) {
    return signed_ack.error();
  }

  Object body;
  body.set("requester_account_id", requester_account_id);
  body.set("cursor", cursor);
  PutSignedRelayCommand(body, *signed_ack);
  const auto answer = transport_->Call(relay_op::kAckInbox, body);
  if (!answer) {
    return answer.error();
  }
  if (answer->status < 200 || answer->status >= 300) {
    return RelayCallRefusal(audience_.get(), "ack", answer->status, answer->body);
  }

  auto root = TryParseObject(answer->body);
  if (!root) {
    return Error("Invalid relay ack JSON");
  }
  RelayDeleteResult result;
  if (auto deleted = root->getIf<int64_t>("deleted")) {
    result.deleted = *deleted;
  }
  return result;
}

Roe<RelayDeleteResult> RelayMailboxClient::ClearInbox(const std::string& requester_account_id,
                                                      const std::string& before_created_at) {
  if (before_created_at.empty()) {
    return Error("Missing before_created_at");
  }
  const int64_t timestamp = util::NowUnixMs();
  auto signed_clear = Sign(timestamp, [&](const std::string& audience, const pp::ExtArea& ext) {
    return BuildRelayApiClearInboxSignBytes(audience, requester_account_id, before_created_at, timestamp, ext);
  });
  if (!signed_clear) {
    return signed_clear.error();
  }

  Object body;
  body.set("requester_account_id", requester_account_id);
  body.set("before_created_at", before_created_at);
  PutSignedRelayCommand(body, *signed_clear);
  const auto answer = transport_->Call(relay_op::kClearInbox, body);
  if (!answer) {
    return answer.error();
  }
  if (answer->status < 200 || answer->status >= 300) {
    return RelayCallRefusal(audience_.get(), "clear", answer->status, answer->body);
  }

  auto root = TryParseObject(answer->body);
  if (!root) {
    return Error("Invalid relay clear JSON");
  }
  RelayDeleteResult result;
  if (auto deleted = root->getIf<int64_t>("deleted")) {
    result.deleted = *deleted;
  }
  return result;
}

Roe<ChatHistoryResponse> RelayMailboxClient::FetchChatHistory(const ChatHistoryRequest& request) {
  const int64_t timestamp = util::NowUnixMs();
  auto signed_query = Sign(timestamp, [&](const std::string& audience, const pp::ExtArea& ext) {
    return BuildRelayApiStreamHistorySignBytes(audience, request, timestamp, ext);
  });
  if (!signed_query) {
    return signed_query.error();
  }

  Object body = ChatHistoryRequestToStreamHistoryJson(request);
  PutSignedRelayCommand(body, *signed_query);
  const auto answer = transport_->Call(relay_op::kStreamHistory, body);
  if (!answer) {
    return answer.error();
  }
  if (answer->status < 200 || answer->status >= 300) {
    return RelayCallRefusal(audience_.get(), "history", answer->status, answer->body);
  }

  auto root = TryParseObject(answer->body);
  if (!root) {
    return Error("Invalid relay history JSON");
  }
  auto parsed = ChatHistoryResponseFromJson(*root);
  if (!parsed) {
    return parsed.error();
  }
  if (parsed->peer_identity_kind.empty()) {
    parsed->peer_identity_kind = request.peer_identity_kind;
    parsed->peer_identity_value = request.peer_identity_value;
    parsed->channel = request.channel;
    parsed->session_epoch = request.session_epoch;
  }
  return *parsed;
}

} // namespace pbr
