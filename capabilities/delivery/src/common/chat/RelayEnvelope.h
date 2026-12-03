#pragma once

#include "common/ExtArea.h"
#include "common/Value.h"
#include "core/people/types/RelayGrant.h"
#include "common/chat/ThreadChannel.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * 4: the signed-format cutover (release-compatibility SIGNED_FORMATS § 2.1, RC020): one version, outside
 * (`envelope_version`) and inside (the byte after the domain); typed `signature` and `key_init_b64`; the signed
 * extension area (`ext_b64`). Release 1's floor and only version: an older one is refused, a newer one is a newer
 * app's (INVENTORY T2).
 */
inline constexpr int kRelayEnvelopeVersion = 4;

/** Route kinds: a 1:1 chat stream, a group stream, the control lane (signaling off the stream). */
inline constexpr const char* kRelayRouteDirect = "direct";
inline constexpr const char* kRelayRouteGroup = "group";
/**
 * The control lane: system-control messages a feature sends a peer outside the ordered chat stream
 * (call signaling) — E2E under the e2e_public session, not sequenced, never a transcript row.
 */
inline constexpr const char* kRelayRouteControl = "control";

/**
 * Where the message goes: its kind, and a direct chat's channel. A group copy names no group (group-chat G018
 * item 7): its group id is inside the copy's ciphertext, so the relay cannot tell which group it is for.
 */
struct RelayRoute {
  std::string kind = "direct";
  ThreadChannel channel = ThreadChannel::E2e;
};

/**
 * One device's copy of a message (M022): sealed in that device pair's session and numbered there — or, with
 * no recipient device, the account copy every device of the account reads (M021).
 */
struct RelayCopy {
  std::string recipient_device;
  uint32_t session_epoch = 1;
  uint64_t sender_seq = 0;
  std::optional<std::string> key_init_b64;
  std::string payload_b64;

  bool operator==(const RelayCopy&) const = default;
};

/** At most this many copies in one envelope: the account's devices (M021: 5) and some slack. */
inline constexpr size_t kMaxRelayCopies = 8;

struct RelayE2eBody {
  /** On the wire: the copies, one per recipient device (or the one account copy), signed together. */
  std::vector<RelayCopy> copies;
  /**
   * The sender's account card (JSON; docs/contracts/ACCOUNT_CARD.md), when a copy carries a key_init or is an
   * account copy: the account's device list, which lists the sending device — the receiver verifies the
   * envelope and answers every device with no lookup. Signed by the account it names, not by the envelope
   * signature.
   */
  std::optional<Object> sender_card;
  /**
   * The `issued_at` of the sender's newest account card (M021 d6), on every envelope: a receiver whose kept
   * card is older fetches the newer one from the sending device (a device taken out stops getting copies sooner).
   * Not signed — a false value costs one card fetch; the card proves itself.
   */
  std::optional<int64_t> sender_card_at;
  /** The copy this device reads (SelectRelayCopy): its payload and key_init. Not on the wire. */
  std::string payload_b64;
  std::optional<std::string> key_init_b64;
};

struct RelayMessageBody {
  RelayE2eBody e2e;
};

struct RelayEnvelope {
  int envelope_version = kRelayEnvelopeVersion;
  std::string message_id;
  /** The sender's Account ID: who sent it, and (on the relay) the sending account (multi-relay MR001). */
  std::string sender_contact_id;
  /** The sending device's PeerId (M021): its key signs the envelope; numbering is per sending device. */
  std::string sender_device;
  /**
   * The copy this device reads (SelectRelayCopy; not on the wire): the device it is for — a copy in that
   * device pair's session — or empty for an account copy, in the account-level session (a first contact,
   * the control lane); with its numbering.
   */
  std::string recipient_device;
  RelayRoute route;
  RelayMessageBody body;
  uint64_t sender_seq = 0;
  uint32_t session_epoch = 1;
  int64_t timestamp = 0;
  std::string signature;
  /** Opaque conversation scope for relay indexing (unsigned). */
  std::string stream_key;
  /** Per-sender monotonic key for relay range fetch (= sender_seq in v1). */
  uint64_t order_key = 0;
  /** The recipient's Account ID, its relay inbox — relay routing only (unsigned). */
  std::optional<std::string> recipient_account_id;
  /** Unix ms relay store time from inbox poll (unsigned transport metadata). */
  std::optional<int64_t> relay_created_at_ms;
  /** Unix ms relay clock from the poll response that delivered this envelope. */
  std::optional<int64_t> relay_server_time_ms;
  /**
   * The signed extension area (docs/contracts/SIGNED_EXTENSIONS.md): `ext_b64` on the wire, the last field of the
   * signed bytes. Empty at release 1; a received one is kept as it came (unknown non-critical entries included).
   */
  pp::ExtArea ext;
  /**
   * Not on the wire: why this build cannot read the envelope, set as it is read — empty for one it reads; else a
   * newer `envelope_version` (ParseRelayEnvelope), an unknown algorithm id (the receiver, before verifying) or, once
   * the signature verified, an unknown critical extension. Such an envelope is a newer app's (INVENTORY T2): only its routing and
   * numbering are read, nothing in it is decrypted or acted on.
   */
  std::string needs_update;
  /**
   * P012 — a hint to the relay, not part of the envelope (neither its wire form nor its
   * signature): wake the recipient at once, the platform's most urgent push (an incoming call's).
   */
  bool relay_wake_urgent = false;
  /**
   * A hint to the relay, like `relay_wake_urgent`: keep the record only this many seconds (`ttl_s`); 0 keeps it
   * the relay's full retention window. The control lane sets it by tier (kLiveSessionSignalRelayTtlS, kDeviceListRelayTtlS, else an hour).
   */
  int64_t relay_ttl_s = 0;
  /**
   * A hint to the relay, like `relay_wake_urgent`: an opaque id (<= 64 chars of [A-Za-z0-9-]) the relay copies
   * into the push so a tap can be matched to this message or call after sync. Empty: none.
   */
  std::string relay_wake_hint;
};

/** A newer app's envelope (INVENTORY T2): a newer version, or something in it this build cannot read. */
inline bool RelayEnvelopeNeedsUpdate(const RelayEnvelope& envelope) {
  return envelope.envelope_version > kRelayEnvelopeVersion || !envelope.needs_update.empty();
}

/**
 * The copies `envelope` carries: its copy list, or — none listed — its read view as its one copy (an
 * envelope built for one recipient).
 */
inline std::vector<RelayCopy> RelayCopiesOf(const RelayEnvelope& envelope) {
  if (!envelope.body.e2e.copies.empty()) {
    return envelope.body.e2e.copies;
  }
  if (envelope.body.e2e.payload_b64.empty()) {
    return {};
  }
  return {RelayCopy{.recipient_device = envelope.recipient_device,
                    .session_epoch = envelope.session_epoch,
                    .sender_seq = envelope.sender_seq,
                    .key_init_b64 = envelope.body.e2e.key_init_b64,
                    .payload_b64 = envelope.body.e2e.payload_b64}};
}

/** `envelope` as read in `copy` (one of its copies): its device, numbering, payload and key_init. */
inline RelayEnvelope ViewRelayCopy(RelayEnvelope envelope, const RelayCopy& copy) {
  envelope.recipient_device = copy.recipient_device;
  envelope.session_epoch = copy.session_epoch;
  envelope.sender_seq = copy.sender_seq;
  envelope.body.e2e.payload_b64 = copy.payload_b64;
  envelope.body.e2e.key_init_b64 = copy.key_init_b64;
  return envelope;
}

/**
 * The copy device `device` reads (M022): its own, else the account copy; none when the envelope has copies
 * for other devices only (a sibling's — or one missing for us).
 */
inline std::optional<RelayEnvelope> SelectRelayCopy(const RelayEnvelope& envelope, const std::string& device) {
  const std::vector<RelayCopy> copies = RelayCopiesOf(envelope);
  const RelayCopy* account_copy = nullptr;
  for (const RelayCopy& copy : copies) {
    if (!device.empty() && copy.recipient_device == device) {
      return ViewRelayCopy(envelope, copy);
    }
    if (copy.recipient_device.empty()) {
      account_copy = &copy;
    }
  }
  if (account_copy) {
    return ViewRelayCopy(envelope, *account_copy);
  }
  return std::nullopt;
}

/** An envelope with one copy, viewed as it (a control-lane message, a copy sent over a link). */
inline RelayEnvelope WithSingleRelayCopy(RelayEnvelope envelope, RelayCopy copy) {
  envelope.body.e2e.copies = {copy};
  return ViewRelayCopy(std::move(envelope), copy);
}

/** Opaque relay HTTP wire record for send (routing + blob): `POST /v1/messages`, by Account IDs (MR001). */
struct RelayWireSendRecord {
  std::string sender_account_id;
  std::string recipient_account_id;
  std::string stream_id;
  uint64_t index_key = 0;
  std::string blob_b64;
  /** The version byte the send was signed with (`sign_version`, 4; set as it is signed). */
  int sign_version = 0;
  /** The PeerId of the relay the send is signed for (multi-relay MR007; set as it is signed). */
  std::string audience;
  int64_t timestamp = 0;
  std::string signature;
  /** P012 — wake the recipient at once, the most urgent push (unsigned hint; older relays ignore it). */
  bool urgent = false;
  /** Keep the record only this many seconds (`ttl_s`; unsigned hint; 0: the relay's retention window). */
  int64_t ttl_s = 0;
  /** Opaque id the relay copies into the push (`wake_hint`; unsigned hint; empty: none). */
  std::string wake_hint;
  /** The recipient's grant to us (MR005; unsigned by us, signed by the recipient): none — a stranger's send. */
  std::optional<RelayGrant> grant;
  /**
   * Our account's typed ML-DSA public key (`sender_public_key_b64`, SIGNED_FORMATS § 2.8), sent when the relay asked
   * for it (`sender_key_required`: it does not hold our key — not registered there). Unsigned: its raw key must hash
   * to `sender_account_id`.
   */
  std::string sender_public_key_b64;
};

/** `id` if it is a valid wake hint (1..64 chars of [A-Za-z0-9-]), else empty; the relay drops anything else. */
inline std::string SanitizeWakeHint(const std::string& id) {
  if (id.empty() || id.size() > 64) {
    return {};
  }
  for (const char c : id) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-';
    if (!ok) {
      return {};
    }
  }
  return id;
}

/** Opaque relay HTTP wire record returned on poll/history. */
struct RelayInboundRecord {
  std::string sender_account_id;
  std::string stream_id;
  uint64_t index_key = 0;
  std::string blob_b64;
  /** Unix ms when the relay stored this row (unsigned transport metadata). */
  std::optional<int64_t> created_at_ms;
};

} // namespace pbr
