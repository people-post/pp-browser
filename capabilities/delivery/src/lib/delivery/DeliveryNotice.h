#pragma once

#include "common/Error.h"
#include "core/base/ShareableLine.h"
#include "common/chat/IDirectMessageClient.h"
#include "common/chat/MessageRecordTypes.h"

#include <optional>
#include <string>

namespace pbr {

/**
 * What the user is told when a message of ours did not go out, or one sent to us could not be read.
 * Kinds, not words: the GUI words them in the user's language. The transport's own text stays
 * `detail`, for the log.
 */

/** Why a send failed, by the transports' codes. */
enum class SendFailure {
  Unknown,
  /** Direct messaging (the mesh) is off on this device. */
  MeshOff,
  /** The contact has no usable connection details. */
  NoAddress,
  /** Waiting out a backoff before dialing the peer again. */
  BackingOff,
  /** Too many dials in flight. */
  DialBusy,
  /** The peer did not answer (offline, or the address is stale). */
  PeerNoAnswer,
  /** Reached the peer, but the chat stream did not open. */
  HandshakeFailed,
  /** The direct send was not acknowledged (the relay carries it when it can). */
  DirectUnconfirmed,
  RelayNotConfigured,
  /** The relay limited us; for a trusted peer that reads as busy (it retries). */
  RelayBusy,
  RelayRateLimited,
  /** The relay could not be reached (offline, DNS, connect, TLS, timeout). */
  RelayUnreachable,
  /** The relay answered, and did not take the message. */
  RelayRejected,
  /** The recipient is not registered on our relay (it left it): nothing there to deliver to (MR003). */
  RecipientNotOnRelay,
  /** The recipient charges strangers to open a conversation, and payment is not available yet (P001 / MR005). */
  PaymentRequired,
  /**
   * The relay has no registration for us (IsRelayUserNotRegistered). Kept for the chat's "update my card" fix; a relay
   * since multi-relay R1 takes a send from an account it does not know (as a foreign sender's), so no send fails so.
   */
  SenderNotRegistered,
  /** The peer's app speaks another version of the mesh's link: one of the two needs an update (DirectSendErr). */
  VersionMismatch,
  /**
   * The recipient has not added us (no grant from it): the relay took the few messages a stranger may send and
   * refused the rest (MR005 stranger quota), until the outbox gave up on it.
   */
  NotAddedYet,
};

/** `failure` as a word for a shareable line (common/Diag.h). */
ShareWord SendFailureWord(SendFailure failure);
std::optional<SendFailure> SendFailureFromWire(const std::string& wire);

/** A direct send's failure, by its code. */
SendFailure SendFailureFromDirect(DirectSendErr code);

/**
 * A relay send's failure, by its app error category and code (foundation/error/AppError). A rate
 * limit reads `RelayRateLimited` (`SendFailureForThread` turns it into `RelayBusy` for a trusted peer); the stranger
 * quota reads `NotAddedYet` (B236: the recipient has not added us yet).
 */
SendFailure SendFailureFromRelay(const Error& error);

/** `failure` as the notice for a thread with this peer: a trusted contact's rate limit is the relay being busy. */
SendFailure SendFailureForThread(SendFailure failure, bool trusted_peer);

/** Why an inbound message could not be read or applied. */
enum class ReceiveFailure {
  ApplyFailed,
  ThreadLookupFailed,
  SenderMismatch,
  StoreError,
  SignatureCheckFailed,
  BadSignature,
  MissingLocalIdentity,
  MissingKey,
  DecryptFailed,
  DecodeFailed,
  Unsupported,
  OpenChatFailed,
  KeyUpdateFailed,
  MembershipUpdateFailed,
  ReactionRejected,
  /** A group invite from someone this device has not added as a contact (the default receiver setting). */
  GroupInviteNeedsContact,
  /**
   * The sender's app is newer than this one: what it sent is a version or kind this app does not read (a content
   * type, a payload, sub, group-copy or blob version, an account card). Not a forgery and not "couldn't decrypt":
   * this app needs an update. The message is kept as "update to view", its seq consumed (INVENTORY U1).
   */
  NeedsUpdate,
};

/** Stable names (stored in a local receive-failure line's payload). */
const char* ReceiveFailureWire(ReceiveFailure reason);
/** The same name as a word for a shareable line (common/Diag.h). */
ShareWord ReceiveFailureWord(ReceiveFailure reason);
std::optional<ReceiveFailure> ReceiveFailureFromWire(const std::string& wire);

struct DeliveryNotice {
  enum class Kind {
    SendFailed,
    /** A group send reached some members only. */
    GroupMembersMissed,
    ReceiveFailed,
  };
  Kind kind = Kind::SendFailed;
  SendFailure send = SendFailure::Unknown;
  ReceiveFailure receive = ReceiveFailure::DecodeFailed;
  /** ReceiveFailed: who sent it. */
  std::string peer;
  /** ReceiveFailed / ApplyFailed: the system-control family whose update failed. */
  std::string family;
  /** SendFailed / GroupMembersMissed: the chat and the message that did not go out (empty: not known). */
  std::string thread_id;
  std::string message_id;
  /** The transport's or pipeline's own text, for the log. */
  std::string detail;
};

/**
 * A local transcript line saying a message did not go out (or reached part of a group only): a stored System
 * row with no words, its `payload_json` naming `control_type` `send_failure` and the reason, which the
 * transcript words in the reader's language (like a receive failure's line). One per failed message.
 */
inline constexpr const char* kSendFailureControlType = "send_failure";
/** The reason of a row for a group send that reached some members only (else a SendFailureWord). */
inline constexpr const char* kGroupMembersMissedWire = "group_members_missed";

/** The row's id for `message_id`: a second notice for the same message finds it already there. */
std::string SendFailureRowId(const std::string& message_id, const std::string& reason_wire);
ThreadMessage MakeSendFailureRow(const std::string& thread_id, const std::string& message_id,
                                 const std::string& reason_wire, int64_t timestamp_ms);
/** The reason of a send-failure row; none for any other message. */
std::optional<std::string> SendFailureRowReason(const ThreadMessage& message);
/** The message a send-failure row is about; none for any other message. */
std::optional<std::string> SendFailureRowMessageId(const ThreadMessage& message);

/**
 * A local transcript line saying the chat is held (B236): the recipient has not added us, the relay refused a send of
 * ours for its stranger quota, and that message (the probe) is still being tried. A stored System row, never sent or
 * mirrored (local, not relay_visible), with no words — the transcript words it — naming its probe; one per probe.
 */
inline constexpr const char* kStrangerHeldControlType = "stranger_held";
std::string StrangerHeldRowId(const std::string& probe_message_id);
ThreadMessage MakeStrangerHeldRow(const std::string& thread_id, const std::string& probe_message_id,
                                  int64_t timestamp_ms);
/** The probe a "held" line is about; none for any other message. */
std::optional<std::string> StrangerHeldRowProbe(const ThreadMessage& message);

} // namespace pbr
