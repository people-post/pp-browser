#pragma once

#include "common/chat/MessageRecordTypes.h"

#include <optional>
#include <string>

namespace pbr {

/** Options for outbound relay-visible messages (post-v6b shared @ai). */
struct SendRelayOptions {
  std::optional<std::string> sender_contact_id;
  std::optional<std::string> generation;
  std::optional<std::string> ai_invoke_mode;
  std::optional<std::string> seq_owner_contact_id;
  bool update_preview = true;
  /** When set (e.g. System + payload_json), encrypt full ChatPayload instead of text-only. */
  std::optional<ChatContentType> content_type;
  std::optional<std::string> payload_json;
  /**
   * What the transcript row keeps instead of `payload_json`, when the row should not hold everything
   * sent (a member_joined's cards: kept as cards, not as a copy in the chat). Direct sends only.
   */
  std::optional<std::string> stored_payload_json;
  /**
   * Route outbound send onto Critical workers (time-critical signaling: call control, charge_required).
   * Avoids Accept/MediaKey sitting behind PollInbox. Transport is still Amp-first when dialable,
   * then the Brief relay, to the peer's Account ID.
   */
  bool critical_lane = false;
  /**
   * Whether the send wakes the recipient (a `wake_hint`, what the relay pushes on), when the sender decides it
   * rather than the content (RaisesWakePush): a system-control row its owner counts as news for the recipient wakes
   * (true), a copy re-sent to a device that asked for it does not (false: an old message). None: by the content.
   */
  std::optional<bool> wake;
  /**
   * When set, attach this `key_init_b64` and encrypt with the **current** stored PSK
   * (E027 `psk_rotate`, or call AutoKey pre-warm before the first CallInvite send).
   */
  std::optional<std::string> key_init_b64;
  /**
   * The message's id and send time, when the caller fixed them before the send: an edit is stamped when the user taps
   * Send (its receivers judge that time), and a re-sent edit keeps its first time (DEV/PLAN-message-edit.md).
   */
  std::optional<std::string> message_id;
  std::optional<int64_t> timestamp_ms;
};

} // namespace pbr
