#pragma once

#include "lib/messaging/ControlLaneHold.h"
#include "lib/messaging/SentCopy.h"

#include "common/directory/IContactTrustAccess.h"
#include "lib/conversation/E2eIngestClassifier.h"
#include "lib/delivery/IPeerSessionStore.h"
#include "lib/delivery/InboundSender.h"
#include "lib/people/AccountCard.h"
#include "lib/conversation/InboundMembership.h"
#include "lib/delivery/DeliveryNotice.h"
#include "lib/delivery/LocalKeys.h"
#include "lib/conversation/PublicPskLockCoordinator.h"
#include "lib/messaging/GroupE2ePayloadCodec.h"
#include "lib/conversation/IGroupRosterStore.h"
#include "common/thread/IThreadStore.h"
#include "lib/people/PeerSigningKeyStore.h"
#include "common/thread/ThreadTypes.h"
#include "common/chat/SystemControl.h"
#include "common/Module.h"

#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

class IControlLaneSeenStore;

class GroupInviteGate;

/**
 * How an envelope went: the membership step's part (MembershipOutcome: what it leaves to show and to send), then the
 * pipeline's own.
 */
struct RelayReceiveOutcome : public MembershipOutcome {
  bool persisted = false;
  bool thread_changed = false;
  /** The sender's signature verified (only then may its signed claims be acted on: its card, its grants). */
  bool sender_verified = false;
  IngestDecision decision = IngestDecision::HardReject;
  /** Set when `persisted` is true. */
  std::string thread_id;
  /** The stored (decrypted) message when `persisted` — previews and attachment downloads read this. */
  std::optional<ThreadMessage> persisted_message;
  /** A message another of our devices sent, filed here (M021 d3): no inbox chrome, but its attachment is fetched. */
  bool sibling_copy = false;
  /**
   * A chat record from another account with copies for our other devices but none for this one (M021 §9): the
   * sending device may not know this device yet — or sent our copy over a link. The caller waits, then asks.
   */
  struct MissingCopy {
    std::string sender_account;
    std::string sender_device;
    std::string message_id;
    std::string group_id;
  };
  std::optional<MissingCopy> missing_copy;
  /**
   * A verified control-lane message from this account that this device could not read (M024): a record with
   * copies for our other devices only, or an account copy that did not open. Its sender may hold an older list of
   * our devices: the caller tells it our card (rate-limited), so its next one has a copy for this device. The
   * message itself is not asked for again — signaling is stale by then.
   */
  std::optional<std::string> show_card_to;
  /**
   * A control-lane message that could not be checked for want of its sender's card (none kept, or the sending device
   * not on it): held for the card (ControlLaneHold), then checked again (ReplayHeldControl).
   */
  bool held_for_card = false;
  /**
   * The sender verified, and lane messages of its wait for its card (ControlLaneHold): the caller has them checked
   * again (ReplayHeldControl), off this ingest.
   */
  std::optional<std::string> replay_held_from;
  /**
   * A notice from another device of our own account verified (its card taken): the account's shared state may have
   * changed there — the locker is worth a sync (M023 §7).
   */
  bool from_sibling = false;
  /**
   * When an envelope from a known peer could not be read / applied: why (the GUI words it), with an
   * optional thread to attach a local system line. `receive_failure_detail` is for logs.
   */
  std::optional<ReceiveFailure> receive_failure;
  /** ApplyFailed: the system-control family whose update failed. */
  std::string receive_failure_family;
  /**
   * A "delete for everyone" from the sender: either the retract itself, or a message that arrived after its
   * retract and was stored as a tombstone. No preview / unread bump, no attachment download.
   */
  bool deleted_by_sender = false;
  std::optional<std::string> receive_failure_thread_id;
  std::optional<std::string> receive_failure_sender;
  std::string receive_failure_detail;
};

/**
 * How far a control-lane message's signed time may be from ours (devices' clocks drift); the
 * seen-store keeps ids at least this long, so a replay inside it is a duplicate.
 */
inline constexpr int64_t kControlLaneSignedSkewMs = 60 * 60 * 1000;

/**
 * Whether a control-lane message may still apply: within the signed-time bound and, when it came
 * through the relay, waiting there no longer than `max_age_ms` (relay clock).
 */
bool ControlLaneFresh(const RelayEnvelope& envelope, int64_t max_age_ms, int64_t now_ms);

/** v6 receive pipeline steps 0–12: an inbound envelope verified, decrypted, applied and stored. */
class RelayReceivePipeline : public Module {
public:
  RelayReceivePipeline(IThreadStore& store, AccountCardLookup account_cards, IPeerSessionStore& psk_store,
                       LocalKeys local_keys, IGroupRosterStore& group_roster, GroupInviteGate* invite_gate = nullptr);

  /** The system-control families features bind (call control, …). Not owned; null: none. */
  void SetSystemControls(const SystemControlRegistry* controls) { controls_ = controls; }
  /** Where control-lane ids are remembered (at most once per message); none: no dedupe. */
  void SetControlLaneSeen(IControlLaneSeenStore* seen) { control_lane_seen_ = seen; }
  /**
   * projects/privacy T3: direct messages (chat and call control) from a Blocked sender are dropped
   * on receipt. Not owned; null = no blocking.
   */
  void SetContactTrust(IContactTrustAccess* trust) { contact_trust_ = trust; }
  /** The sender check's hooks (InboundSender): a carried card to keep, a newer card to fetch, a card to ask for. */
  void SetOnSenderCard(std::function<void(const AccountCard&)> callback) {
    sender_.SetOnSenderCard(std::move(callback));
  }
  void SetOnSenderCardVersion(
      std::function<void(const std::string& account, const std::string& device, int64_t issued_at)> callback) {
    sender_.SetOnSenderCardVersion(std::move(callback));
  }
  void SetOnUnknownSenderDevice(
      std::function<void(const std::string& account, const std::string& device, int64_t issued_at)> callback) {
    sender_.SetOnUnknownSenderDevice(std::move(callback));
  }
  /** A carried card this app cannot read, and the floor a carried card must reach (InboundSender). */
  void SetOnUnreadableSenderCard(std::function<void(const std::string& account)> callback) {
    sender_.SetOnUnreadableSenderCard(std::move(callback));
  }
  void SetAccountCardFloor(std::function<int64_t(const std::string& account_id)> floor) {
    sender_.SetAccountCardFloor(std::move(floor));
  }
  /**
   * Another member as the group owner's roster (member_joined) gives them: their card — keep it if it
   * proves itself (docs/contracts/ACCOUNT_CARD.md).
   */
  void SetOnRosterMember(std::function<void(const GroupMembershipCodec::MemberJoinedEntry&)> callback) {
    membership_.SetOnRosterMember(std::move(callback));
  }
  /** Called after a sender's retract wiped one of their messages here (`original` = the row before). */
  void SetOnMessageRetracted(
      std::function<void(const std::string& thread_id, const ThreadMessage& original)> callback) {
    on_message_retracted_ = std::move(callback);
  }
  /**
   * Called after a sender's edit rewrote one of their messages here (`before` / `after` = the row before and after;
   * DEV/PLAN-message-edit.md). Not called for a message that arrives with its edit already applied.
   */
  void SetOnMessageEdited(
      std::function<void(const std::string& thread_id, const ThreadMessage& before, const ThreadMessage& after)>
          callback) {
    on_message_edited_ = std::move(callback);
  }
  /**
   * Drops a message's queued send (MeshDeliveryOrchestrator::CancelPendingSend): an edit of ours not sent yet is not
   * sent once something received here voids it (our delete or a newer edit, from another of our devices).
   */
  void SetCancelPendingSend(std::function<void(const std::string& message_id)> cancel) {
    cancel_pending_send_ = std::move(cancel);
  }

  RelayReceiveOutcome ProcessEnvelope(const RelayEnvelope& envelope, const std::string& local_account_id,
                                      bool authorized_older_backfill = false,
                                      MessageTransport transport = MessageTransport::Relay);

  /** A held lane message checked again (ReplayHeldControl): the envelope as received, and how it went now. */
  struct HeldControlReplay {
    RelayEnvelope envelope;
    RelayReceiveOutcome outcome;
  };
  /**
   * `sender`'s lane messages held for its card (ControlLaneHold), checked again now that a card of its may be kept
   * (`replay_held_from`, a card kept another way): each as on arrival — freshness counting its wait, first sight,
   * the family's own checks — oldest first. One still not checkable waits again until its time is up.
   */
  std::vector<HeldControlReplay> ReplayHeldControl(const std::string& sender, const std::string& local_account_id);
  /** Whether lane messages of `sender`'s wait for its card. */
  bool HoldsControlFrom(const std::string& sender) const;

private:
  /** A retract from the target's own sender tombstones the target (when it is here already). */
  void ApplyInboundRetract(const ThreadMessage& persisted, RelayReceiveOutcome& outcome);
  /** A message whose retract arrived first is stored as a tombstone straight away. */
  void TombstoneIfRetractedBeforeArrival(ThreadMessage& persisted, RelayReceiveOutcome& outcome);
  /** The edit rows a message found waiting when it arrived, and the one applied to it ("" none). */
  struct WaitingEdits {
    std::vector<ThreadMessage> rows;
    std::string applied_id;
  };
  /**
   * Before a row is stored (EditMessage.h). An edit: quiet (no unread, preview or notice); refused at once when its
   * message is here and it does not pass — stored blanked, its text never written. A message: the newest stored edit
   * of it that passes is applied to it as it is stored; the rows it found are returned, for SettleEdits once it is
   * stored (none changes before: a message not stored leaves its edits waiting as they were).
   */
  std::optional<WaitingEdits> PrepareEdits(ThreadMessage& persisted, RelayReceiveOutcome& outcome);
  /** After the message PrepareEdits saw was stored: every edit row it found but the applied one is blanked. */
  void SettleEdits(const std::string& thread_id, const std::optional<WaitingEdits>& waiting);
  /** After an edit is stored: applied to its message when that is here and it passes; refused ones are blanked. */
  void ApplyInboundEdit(const ThreadMessage& persisted, RelayReceiveOutcome& outcome);
  std::function<void(const std::string&, const ThreadMessage&)> on_message_retracted_;
  std::function<void(const std::string&, const ThreadMessage&, const ThreadMessage&)> on_message_edited_;
  std::function<void(const std::string&)> cancel_pending_send_;

  RelayReceiveOutcome ProcessDirectEnvelope(const RelayEnvelope& envelope, const std::string& local_account_id,
                                            bool authorized_older_backfill, MessageTransport transport);
  /**
   * The control lane: verified, decrypted under the pair's e2e_public session, handed to the family
   * that sends it on the lane while fresh and not seen before. Never stored.
   */
  RelayReceiveOutcome ProcessControlEnvelope(const RelayEnvelope& envelope, const std::string& local_account_id,
                                             std::optional<int64_t> held_since_ms = std::nullopt);
  /**
   * The lane message's sender check (InboundSender::Check). When it fails, the warning and the `control.unverified` line
   * say why; one that could not be checked for want of the sender's card is held for it (`held_since_ms`: a replayed
   * one's first hold) — a signature that does not verify is not.
   */
  bool CheckControlSender(const RelayEnvelope& envelope, const DirectChatTarget& target,
                          std::optional<int64_t> held_since_ms, RelayReceiveOutcome& outcome);
  /** The failed check's warning (developer log) and `control.unverified` line. */
  void ReportUnverifiedControl(const RelayEnvelope& envelope, const SenderSignatureCheck& check, bool held) const;
  /** Hold a lane message for its sender's card (ControlLaneHold); false when its time is up (held already: waits). */
  bool HoldForCard(const RelayEnvelope& envelope, std::optional<int64_t> held_since_ms);
  /**
   * A control record from another account with copies for our other devices only (M024): once it verifies, its
   * sender is told our card (`show_card_to`) — it may not know this device yet.
   */
  void NoteMissingControlCopy(const RelayEnvelope& received, const std::string& local_account,
                              RelayReceiveOutcome& outcome);
  /**
   * A verified lane copy that did not open under `target_key`: a shareable `control.unreadable` diag line and a
   * developer-log warning, both with the session we hold and the one the copy offers (AutoKeySessionId, epoch). An
   * account copy also tells the sender our card (`show_card_to`). The lane moves on: an unreadable copy will not
   * become readable, and the next message must not wait for it.
   */
  void ReportUnreadableControl(const RelayEnvelope& envelope, const PeerSessionKey& target_key, const Error& error,
                               RelayReceiveOutcome& outcome) const;
  /**
   * A sibling's control notice (M022: our own account writes to itself), signature already checked: a sent-message
   * copy (M021 d3) is opened and filed as a message we sent; anything else is only its card (the device list).
   */
  void ApplySiblingNotice(const RelayEnvelope& envelope, const std::string& local_account_id,
                          const DirectChatTarget& inbound_target, RelayReceiveOutcome& outcome);
  /** File a sibling's sent message in its chat (public direct, or group), once per message id. */
  void FileSentCopy(const SentCopy& copy, const RelayEnvelope& envelope, RelayReceiveOutcome& outcome);
  RelayReceiveOutcome ProcessGroupEnvelope(const RelayEnvelope& envelope, const std::string& local_account_id,
                                           bool authorized_older_backfill, MessageTransport transport);
  /**
   * A higher `envelope_version` (INVENTORY T2), read loosely (ParseRelayEnvelope): unverifiable, so nothing in it is
   * applied. Its seq in our copy's numbering is closed as empty (never a stored row at it: a genuine message there
   * would still be taken as a late fill), the chat gets one "update to view" row without a seq, and its sender is
   * marked — so the thread leaves Gap and no repair asks for it again. Only at the epoch the pair is at now.
   */
  RelayReceiveOutcome ProcessNewerEnvelope(const RelayEnvelope& received, const std::string& local_account_id,
                                           MessageTransport transport);
  /** The chat a newer envelope's copy files into, and whose numbering it is; none when this device has no such chat. */
  struct NewerTarget {
    std::string thread_id;
    std::string seq_owner;
    /** The epoch the pair's numbering is at here (a newer envelope never moves it). */
    std::optional<uint32_t> epoch;
  };
  std::optional<NewerTarget> NewerEnvelopeTarget(const RelayEnvelope& envelope, const std::string& local_account_id);
  /** A sender's numbering in a thread: a group thread holds one per member (and per pair epoch). */
  struct ReplayKey {
    std::string thread_id;
    uint32_t session_epoch = 0;
    std::string sender;

    bool operator==(const ReplayKey& other) const {
      return thread_id == other.thread_id && session_epoch == other.session_epoch && sender == other.sender;
    }
  };

  struct ReplayKeyHash {
    size_t operator()(const ReplayKey& key) const {
      return std::hash<std::string>{}(key.thread_id) ^ (static_cast<size_t>(key.session_epoch) << 1) ^
             (std::hash<std::string>{}(key.sender) << 2);
    }
  };

  std::optional<std::string> FindMessageIdAtSeq(const std::string& thread_id, const uint32_t session_epoch,
                                                const std::string& seq_owner_contact_id, const uint64_t sender_seq,
                                                const std::string& sender_device) const;
  ReplayWindow& ReplayWindowFor(const std::string& thread_id, uint32_t session_epoch, const std::string& sender);
  /** A bound family's side effects for `message` (none when no family owns it). */
  Roe<void> ApplyInboundControl(ThreadMessage& message, const RelayEnvelope& envelope,
                                RelayReceiveOutcome* outcome_on_failure = nullptr,
                                const std::string& thread_id = {}) const;
  /** Membership updates apply out of order: they run even when the ordered stream drops the message
   *  (authenticated, not in order). */
  bool AppliesOutOfOrder(const ThreadMessage& message) const;
  /** Apply what applies out of order; failures are logged, the message is not stored. */
  void ApplyOutOfOrderControls(ThreadMessage& message, const RelayEnvelope& envelope, IngestDecision decision,
                               RelayReceiveOutcome& outcome) const;
  /** A quiet control message bumps no unread count, preview or notice. */
  void MaybeSuppressInboxChrome(RelayReceiveOutcome& outcome, const ThreadMessage& message) const;
  /**
   * A message refused after its sender verified (a membership or control that did not apply, the annotation cap, a
   * psk_rotate refused): its seq is consumed — closed as empty in its numbering's sync state — so sync never stalls
   * on it (INVENTORY T5). Not at an epoch advance: the epoch moves with a stored message only.
   */
  void ConsumeRefusedSeq(const std::string& thread_id, const RelayEnvelope& envelope, const std::string& numbering,
                         const IngestClassifierResult& classified);
  Roe<void> ValidateInboundPskRotate(const RelayEnvelope& envelope, const ThreadMessage& message) const;
  Roe<void> ApplyInboundPskRotate(const std::string& thread_id, const RelayEnvelope& envelope,
                                  const ThreadMessage& message);

  IThreadStore& store_;
  /** The sender check (its kept cards and card hooks): the control lane's and the chat steps'. */
  InboundSender sender_;
  IPeerSessionStore& psk_store_;
  LocalKeys local_keys_;
  IGroupRosterStore& group_roster_;
  const SystemControlRegistry* controls_ = nullptr;
  IControlLaneSeenStore* control_lane_seen_ = nullptr;

  IContactTrustAccess* contact_trust_ = nullptr;
  bool SenderBlocked(const std::string& sender) const;
  PublicPskLockCoordinator public_lock_;
  /** The membership step (its own logger): over the stores, the sender check and the local keys above. */
  InboundMembership membership_;
  std::unordered_map<ReplayKey, ReplayWindow, ReplayKeyHash> replay_windows_;
  /** Lane messages waiting for their sender's card; ingest runs on more than one thread (relay poll, links). */
  mutable std::mutex control_hold_mutex_;
  ControlLaneHold control_hold_;
};

} // namespace pbr
