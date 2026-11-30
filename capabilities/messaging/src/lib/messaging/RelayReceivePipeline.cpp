#include "lib/messaging/RelayReceivePipeline.h"

#include <algorithm>

#include "lib/messaging/ChatSyncLogic.h"
#include "lib/messaging/EditMessage.h"
#include "lib/messaging/SentCopy.h"

#include "lib/delivery/DeliveryNotice.h"
#include "lib/conversation/GroupRosterSync.h"

#include <cstdlib>
#include <sstream>

#include "lib/delivery/ChatPayloadCodec.h"
#include "lib/delivery/ReactionTypes.h"

#include "lib/delivery/AutoKeyEstablishment.h"
#include "foundation/crypto/CryptoUtil.h"
#include "foundation/error/AppError.h"
#include "common/chat/ChatPayloadTypes.h"
#include "lib/delivery/ChatPayloadValidator.h"
#include "lib/delivery/E2ePublicSessionLogic.h"
#include "lib/delivery/E2eRelayPayloadCodec.h"
#include "lib/delivery/EnvelopeSigner.h"
#include "lib/delivery/InboundCopy.h"
#include "lib/delivery/OutboundMessage.h"
#include "lib/conversation/GroupMembershipCodec.h"
#include "common/chat/MessagingJson.h"
#include "common/directory/DirectoryJson.h"
#include "common/directory/ShortPersonId.h"
#include "common/chat/MessagingLimits.h"
#include "lib/messaging/GroupE2ePayloadCodec.h"
#include "lib/conversation/IGroupRosterStore.h"
#include "lib/delivery/PskRotateCodec.h"
#include "lib/delivery/RelayWirePayload.h"
#include "lib/messaging/SyncStateCodec.h"
#include "lib/conversation/PublicPskLockCoordinator.h"

#include "common/Diag.h"
#include "common/Logger.h"
#include "common/Utilities.h"
#include "lib/delivery/IControlLaneSeenStore.h"
#include "common/ValueJson.h"
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

namespace {

Roe<void> RejectIfAnnotationCapExceeded(IThreadStore& store, const ThreadMessage& persisted) {
  if (persisted.content_type != ChatContentType::Annotation) {
    return {};
  }
  const std::string target_id = persisted.target_message_id.value_or("");
  if (target_id.empty()) {
    return {};
  }
  if (auto fields = ChatPayloadCodec::DecodeAnnotationJson(persisted.payload_json);
      fields && (fields->annotation_type == kAnnotationTypeRetract || fields->annotation_type == kAnnotationTypeEdit)) {
    return {}; // the cap guards against reaction floods; it must never stop a delete or an edit (only one is kept)
  }
  auto reached = AnnotationCapReached(store, persisted.thread_id, target_id); // deletes and edits do not count
  if (!reached) {
    return reached.error();
  }
  if (*reached) {
    return Error("Annotation cap exceeded for target");
  }
  return {};
}

bool IsEnvelopeFromPeer(const Thread& thread, const RelayEnvelope& envelope) {
  if (!thread.peer_identity_value.empty()) {
    return envelope.sender_contact_id == thread.peer_identity_value;
  }
  return false;
}

void MarkReceiveFailure(RelayReceiveOutcome& outcome, const std::string& sender, const ReceiveFailure reason,
                        const std::string& detail, const std::optional<std::string>& thread_id = std::nullopt,
                        const std::string& family = {}) {
  outcome.receive_failure = reason;
  outcome.receive_failure_family = family;
  outcome.receive_failure_detail = detail.empty() ? std::string(ReceiveFailureWire(reason)) : detail;
  if (!sender.empty()) {
    outcome.receive_failure_sender = sender;
  }
  if (thread_id && !thread_id->empty()) {
    outcome.receive_failure_thread_id = *thread_id;
  }
}

/**
 * A newer app's message, read as Unsupported (or stood in for): "update needed" for its sender. No failure line in
 * the chat: the stored "update to view" row is the line (INVENTORY U1).
 */
void MarkNeedsUpdate(RelayReceiveOutcome& outcome, const std::string& sender, const std::string& detail) {
  MarkReceiveFailure(outcome, sender, ReceiveFailure::NeedsUpdate, detail);
}

/** What an Unsupported message is, for the log: its payload's facts without the kept bytes. */
std::string UnreadableDetail(const ThreadMessage& message) {
  auto facts = TryParseObject(message.payload_json);
  if (!facts) {
    return "unsupported content";
  }
  facts->erase("raw_b64");
  return "unsupported content " + DumpJson(*facts);
}

/**
 * The row for a newer app's message nothing readable was kept of (a newer blob or group copy: NewerFormat after a
 * good verify): "update to view", stored so its seq is consumed (INVENTORY T3).
 */
ThreadMessage UnreadablePlaceholder(const Error& error) {
  ThreadMessage message;
  message.content_type = ChatContentType::Unsupported;
  Object facts;
  facts.set("needs_update", error.message);
  message.payload_json = DumpJson(facts);
  return message;
}

/**
 * The seq of a refused message closed as empty: a resend is then a late fill (refused or applied again), never a
 * stall, a repair loop or, in a private chat, a compromise.
 */
void CloseRefusedSeq(PeerSyncState& state, const uint64_t seq) {
  if (std::find(state.empty_closed_seqs.begin(), state.empty_closed_seqs.end(), seq) == state.empty_closed_seqs.end()) {
    state.empty_closed_seqs.push_back(seq);
  }
}

} // namespace

RelayReceivePipeline::RelayReceivePipeline(IThreadStore& store, AccountCardLookup account_cards,
                                           IPeerSessionStore& psk_store, LocalKeys local_keys,
                                           IGroupRosterStore& group_roster, GroupInviteGate* invite_gate)
    : store_(store),
      sender_(std::move(account_cards)),
      psk_store_(psk_store),
      local_keys_(std::move(local_keys)),
      group_roster_(group_roster),
      public_lock_(store, psk_store),
      membership_(store, group_roster, sender_, local_keys_, invite_gate) {
  redirectLogger("RelayReceivePipeline");
}

Roe<void> RelayReceivePipeline::ApplyInboundControl(ThreadMessage& message, const RelayEnvelope& envelope,
                                                    RelayReceiveOutcome* outcome_on_failure,
                                                    const std::string& thread_id) const {
  if (!controls_) {
    return {};
  }
  const auto family = controls_->Find(message);
  if (!family || !family->apply) {
    return {};
  }
  SystemControlContext context{envelope.sender_contact_id, envelope.relay_created_at_ms, envelope.relay_server_time_ms};
  auto applied = family->apply(message, context);
  if (!applied && outcome_on_failure) {
    MarkReceiveFailure(*outcome_on_failure, envelope.sender_contact_id, ReceiveFailure::ApplyFailed,
                       applied.error().message, thread_id, family->name);
  }
  return applied;
}

bool RelayReceivePipeline::AppliesOutOfOrder(const ThreadMessage& message) const {
  return InboundMembership::Applies(message);
}

void RelayReceivePipeline::ApplyOutOfOrderControls(ThreadMessage& message, const RelayEnvelope& envelope,
                                                   const IngestDecision decision, RelayReceiveOutcome& outcome) const {
  if (InboundMembership::Applies(message)) {
    log().info << "Apply membership out of order (" << static_cast<int>(decision)
               << ") message_id=" << envelope.message_id;
    (void)membership_.Apply(message, envelope.sender_contact_id, &outcome);
  }
}

void RelayReceivePipeline::MaybeSuppressInboxChrome(RelayReceiveOutcome& outcome, const ThreadMessage& message) const {
  if (controls_ && controls_->Quiet(message)) {
    outcome.suppress_inbox_chrome = true;
  }
  // A membership event arrives in the direct chat with its sender (the group thread has its own line): no unread
  // count, preview or notice for it there. Only the invitation is news in that chat.
  if (GroupMembershipCodec::IsHiddenInDirectThread(message)) {
    outcome.suppress_inbox_chrome = true;
  }
}

ReplayWindow& RelayReceivePipeline::ReplayWindowFor(const std::string& thread_id, const uint32_t session_epoch,
                                                    const std::string& sender) {
  const ReplayKey key{thread_id, session_epoch, sender};
  return replay_windows_[key];
}

Roe<void> RelayReceivePipeline::ValidateInboundPskRotate(const RelayEnvelope& envelope,
                                                         const ThreadMessage& message) const {
  if (!PskRotateCodec::IsPskRotateMessage(message)) {
    return {};
  }
  auto detail = PskRotateCodec::Decode(message);
  if (!detail) {
    return detail.error();
  }
  if (!envelope.body.e2e.key_init_b64 || envelope.body.e2e.key_init_b64->empty()) {
    return Error("psk_rotate missing key_init_b64");
  }
  auto hash = AutoKeyEstablishment::HashKeyInitB64(*envelope.body.e2e.key_init_b64);
  if (!hash) {
    return hash.error();
  }
  if (*hash != detail->key_init_hash) {
    return Error("psk_rotate key_init_hash mismatch");
  }
  return {};
}

Roe<void> RelayReceivePipeline::ApplyInboundPskRotate(const std::string& thread_id, const RelayEnvelope& envelope,
                                                      const ThreadMessage& message) {
  if (!PskRotateCodec::IsPskRotateMessage(message)) {
    return {};
  }
  auto kem = local_keys_.kem_private_key();
  if (!kem) {
    return kem.error();
  }
  auto account = local_keys_.account_id();
  if (!account) {
    return account.error();
  }
  auto applied = public_lock_.ApplyInbound(thread_id, envelope, message, *kem, *account, util::NowUnixMs());
  if (!applied) {
    return applied.error();
  }
  return {};
}

std::optional<std::string> RelayReceivePipeline::FindMessageIdAtSeq(const std::string& thread_id,
                                                                    const uint32_t session_epoch,
                                                                    const std::string& seq_owner_contact_id,
                                                                    const uint64_t sender_seq,
                                                                    const std::string& sender_device) const {
  SeqRangeQuery query;
  query.session_epoch = session_epoch;
  query.seq_owner_contact_id = seq_owner_contact_id;
  query.sender_device = sender_device;
  query.min_sender_seq = sender_seq;
  query.max_sender_seq = sender_seq;
  query.limit = 1;
  auto rows = store_.GetMessagesBySeqRange(thread_id, query);
  if (!rows || rows->empty()) {
    return std::nullopt;
  }
  return rows->front().id;
}

bool RelayReceivePipeline::SenderBlocked(const std::string& sender) const {
  if (!contact_trust_ || sender.empty()) {
    return false;
  }
  const auto blocked = contact_trust_->IsAccountBlocked(sender);
  return blocked && *blocked;
}

RelayReceiveOutcome RelayReceivePipeline::ProcessEnvelope(const RelayEnvelope& received,
                                                          const std::string& local_account_id,
                                                          const bool authorized_older_backfill,
                                                          const MessageTransport transport) {
  if (RelayEnvelopeNeedsUpdate(received)) {
    return ProcessNewerEnvelope(received, local_account_id, transport); // a newer app's (T2)
  }
  // The typed blobs' algorithm ids, before anything is verified (SIGNED_FORMATS § 1.1 step 3): one this build does not
  // know is a newer app's, read as a higher version is; a malformed one is refused.
  if (auto unknown = EnvelopeSigner::UnknownAlgorithm(received); !unknown) {
    RelayReceiveOutcome refused;
    refused.decision = IngestDecision::HardReject;
    return refused;
  } else if (*unknown) {
    RelayEnvelope newer = received;
    newer.needs_update = **unknown;
    return ProcessNewerEnvelope(newer, local_account_id, transport);
  }
  if (received.ext.HasUnknownCritical({})) {
    // A critical extension this build does not understand (SIGNED_FORMATS § 2.1): a newer app's like a newer
    // version — but only once the signature verified (step 5: an unsigned envelope must not raise "update needed").
    const SenderSignatureCheck check = sender_.Check(received, InboundTargetFromEnvelope(received));
    if (check.result != SenderSignatureCheck::Result::NeedsUpdate) {
      RelayReceiveOutcome refused;
      refused.decision = IngestDecision::HardReject;
      return refused;
    }
    RelayEnvelope newer = received;
    newer.needs_update = check.error;
    return ProcessNewerEnvelope(newer, local_account_id, transport);
  }
  // The copy this device reads (M022): its own, else the account copy. With copies for our other devices
  // only, the message is theirs (or one is missing for us).
  auto self = local_keys_.device_peer_id ? local_keys_.device_peer_id() : Roe<std::string>(Error("no device"));
  const std::optional<RelayEnvelope> selected = SelectRelayCopy(received, self ? *self : std::string());
  RelayReceiveOutcome outcome;
  if (!selected) {
    outcome.decision = IngestDecision::SilentDiscard;
    const bool chat = received.route.kind == kRelayRouteGroup || received.route.kind == kRelayRouteDirect;
    if (chat && self && !received.sender_contact_id.empty() && received.sender_contact_id != local_account_id &&
        !received.sender_device.empty() && !received.message_id.empty()) {
      // A group record names no group (G018 item 7): its stream id, computed for the groups we share, tells.
      std::string group_id;
      if (received.route.kind == kRelayRouteGroup) {
        group_id =
            InboundMembership::GroupOfStream(
                received, membership_.GroupsSharedWith(received.sender_contact_id, local_account_id), local_account_id)
                .value_or("");
      }
      if (received.route.kind != kRelayRouteGroup || !group_id.empty()) {
        outcome.missing_copy = RelayReceiveOutcome::MissingCopy{.sender_account = received.sender_contact_id,
                                                                .sender_device = received.sender_device,
                                                                .message_id = received.message_id,
                                                                .group_id = group_id};
      }
    }
    if (received.route.kind == kRelayRouteControl && self) {
      NoteMissingControlCopy(received, local_account_id, outcome);
    }
  } else if (selected->route.kind == kRelayRouteGroup) {
    outcome = ProcessGroupEnvelope(*selected, local_account_id, authorized_older_backfill, transport);
  } else if (selected->route.kind == kRelayRouteControl) {
    outcome = ProcessControlEnvelope(*selected, local_account_id);
  } else {
    outcome = ProcessDirectEnvelope(*selected, local_account_id, authorized_older_backfill, transport);
  }
  // A sender that verified has a card kept now: what of its waited for one may be checked (#555).
  if (outcome.sender_verified && HoldsControlFrom(received.sender_contact_id)) {
    outcome.replay_held_from = received.sender_contact_id;
  }
  return outcome;
}

bool RelayReceivePipeline::HoldsControlFrom(const std::string& sender) const {
  std::lock_guard lock(control_hold_mutex_);
  return control_hold_.Holds(sender);
}

std::vector<RelayReceivePipeline::HeldControlReplay> RelayReceivePipeline::ReplayHeldControl(
    const std::string& sender, const std::string& local_account_id) {
  const int64_t now_ms = util::NowUnixMs();
  std::vector<HeldControlEnvelope> held;
  ControlLaneHoldDrops drops;
  {
    std::lock_guard lock(control_hold_mutex_);
    held = control_hold_.Take(sender, now_ms, &drops);
  }
  if (drops.expired > 0) {
    log().info << "control lane: " << drops.expired << " held message(s) waited past " << kControlLaneHoldMaxMs
               << " ms for a card and were dropped";
  }
  std::vector<HeldControlReplay> replayed;
  replayed.reserve(held.size());
  for (HeldControlEnvelope& entry : held) {
    log().info << "control lane: checking again message_id=" << entry.envelope.message_id << " sender=" << sender
               << " held_ms=" << (now_ms - entry.held_since_ms);
    RelayReceiveOutcome outcome = ProcessControlEnvelope(entry.envelope, local_account_id, entry.held_since_ms);
    replayed.push_back(HeldControlReplay{std::move(entry.envelope), std::move(outcome)});
  }
  return replayed;
}

bool ControlLaneFresh(const RelayEnvelope& envelope, const int64_t max_age_ms, const int64_t now_ms) {
  // The sender's signed time, against ours: bounds a replay whatever the transport claims (devices'
  // clocks may drift, so the bound is generous; the seen-store covers it).
  if (envelope.timestamp <= 0 || std::llabs(now_ms - envelope.timestamp) > kControlLaneSignedSkewMs) {
    return false;
  }
  // Through the relay: how long it waited there, on the relay's own clock (no skew between devices).
  if (envelope.relay_created_at_ms && envelope.relay_server_time_ms) {
    return *envelope.relay_server_time_ms - *envelope.relay_created_at_ms <= max_age_ms;
  }
  return true; // direct (Amp): delivered as sent
}

RelayReceiveOutcome RelayReceivePipeline::ProcessControlEnvelope(const RelayEnvelope& received,
                                                                 const std::string& local_account_id,
                                                                 const std::optional<int64_t> held_since_ms) {
  // Checked again after a wait for the sender's card: the wait counts in its age (ControlLaneHold).
  std::optional<RelayEnvelope> aged;
  if (held_since_ms) {
    aged = AgedByHold(received, *held_since_ms, util::NowUnixMs());
  }
  const RelayEnvelope& envelope = aged ? *aged : received;
  RelayReceiveOutcome outcome;
  outcome.decision = IngestDecision::HardReject;
  if (envelope.envelope_version != kRelayEnvelopeVersion ||
      DumpJson(RelayEnvelopeToJson(envelope)).size() > kMaxRelayEnvelopeBytes) {
    return outcome;
  }
  if (envelope.route.channel != ThreadChannel::E2ePublic || envelope.sender_seq != 0 || envelope.message_id.empty() ||
      envelope.sender_contact_id.empty()) {
    return outcome;
  }
  if (SenderBlocked(envelope.sender_contact_id)) {
    outcome.decision = IngestDecision::SilentDiscard;
    return outcome;
  }
  if (WhoseCopy(envelope, local_keys_) == CopyTo::Sibling) {
    outcome.decision = IngestDecision::SilentDiscard; // another device's copy, in the shared mailbox (M013)
    return outcome;
  }
  const DirectChatTarget inbound_target = InboundTargetFromEnvelope(envelope);
  if (envelope.sender_contact_id == local_account_id) {
    // A sibling's notice (M022): the account card it carries — the device list — is what counts, taken once
    // the envelope verifies with it (SetOnSenderCard). Nothing else to apply.
    outcome.sender_verified = CheckControlSender(received, inbound_target, held_since_ms, outcome);
    outcome.from_sibling = outcome.sender_verified;
    outcome.decision = IngestDecision::SilentDiscard;
    if (outcome.sender_verified) {
      ApplySiblingNotice(envelope, local_account_id, inbound_target, outcome);
    }
    return outcome;
  }
  if (!CheckControlSender(received, inbound_target, held_since_ms, outcome)) {
    return outcome;
  }
  outcome.sender_verified = true;
  if (local_account_id.empty()) {
    return outcome;
  }
  auto kem_private = CopyKemPrivateKey(envelope, local_keys_);
  if (!kem_private) {
    return outcome;
  }
  // A device's copy is read in our pair with the sending device (the chat stream's session); the account copy in
  // the account pair's (M024).
  const PeerSessionKey target_key = CopyTargetKey(envelope, inbound_target, CryptoChannel::E2ePublic);
  AutoKeyRead read;
  auto decrypted =
      E2eRelayPayloadCodec::DecryptEnvelope(envelope, local_account_id, target_key, psk_store_, *kem_private, &read);
  if (!decrypted) {
    ReportUnreadableControl(envelope, target_key, decrypted.error(), outcome);
    return outcome;
  }
  ThreadMessage message = std::move(*decrypted);
  const auto family = controls_ ? controls_->Find(message) : std::nullopt;
  if (message.content_type != ChatContentType::System || !family || !family->on_lane || !family->on_lane(message)) {
    // Only a bound family's lane signaling rides the lane; anything else is not ours to apply.
    outcome.decision = IngestDecision::SilentDiscard;
    return outcome;
  }
  const int64_t now_ms = util::NowUnixMs();
  if (!ControlLaneFresh(envelope, family->lane_max_age_ms, now_ms)) {
    log().info << "control lane: stale message dropped family=" << family->name << " message_id=" << envelope.message_id
               << " sent_ms=" << envelope.timestamp << " now_ms=" << now_ms;
    outcome.decision = IngestDecision::SilentDiscard;
    return outcome;
  }
  if (control_lane_seen_) {
    auto first = control_lane_seen_->FirstSight(envelope.sender_contact_id, envelope.message_id, now_ms);
    if (!first) {
      log().warning << "control lane: seen-check failed: " << first.error().message;
      return outcome;
    }
    if (!*first) {
      outcome.decision = IngestDecision::BenignDuplicate;
      return outcome;
    }
  }
  // Signed by the peer, read, fresh and first seen: what that proves about the pair's session is kept.
  if (auto kept = ReconcileE2ePublicSession(psk_store_, target_key, envelope.session_epoch, read,
                                            envelope.body.e2e.key_init_b64, envelope.timestamp);
      !kept) {
    log().warning << "control lane: session not updated: " << kept.error().message;
  }

  message.id = envelope.message_id;
  message.thread_id.clear();
  message.sender_contact_id = envelope.sender_contact_id;
  message.timestamp = envelope.timestamp;
  if (auto applied = ApplyInboundControl(message, envelope, &outcome); !applied) {
    if (control_lane_seen_) {
      control_lane_seen_->Forget(envelope.sender_contact_id, envelope.message_id); // a redelivery may still apply
    }
    return outcome;
  }
  outcome.decision = IngestDecision::AcceptControl;
  return outcome;
}

namespace {

/** A lane copy's kind, for the diag lines. */
constexpr ShareWord kCopyAccount = "account";
constexpr ShareWord kCopyDevice = "device";

} // namespace

bool RelayReceivePipeline::CheckControlSender(const RelayEnvelope& envelope, const DirectChatTarget& target,
                                              const std::optional<int64_t> held_since_ms,
                                              RelayReceiveOutcome& outcome) {
  const SenderSignatureCheck check = sender_.Check(envelope, target);
  if (check.result == SenderSignatureCheck::Result::Verified) {
    return true;
  }
  // Only a want of the card waits for it (#555): it is asked for (SetOnUnknownSenderDevice), and the message is
  // checked again once a card is kept. A signature that does not verify will not verify later.
  const bool wants_card = check.result == SenderSignatureCheck::Result::NoCard ||
                          check.result == SenderSignatureCheck::Result::DeviceNotOnCard;
  outcome.held_for_card = wants_card && HoldForCard(envelope, held_since_ms);
  ReportUnverifiedControl(envelope, check, outcome.held_for_card);
  return false;
}

bool RelayReceivePipeline::HoldForCard(const RelayEnvelope& envelope, const std::optional<int64_t> held_since_ms) {
  const int64_t now_ms = util::NowUnixMs();
  ControlLaneHoldDrops drops;
  bool held = false;
  {
    std::lock_guard lock(control_hold_mutex_);
    held = control_hold_.Hold(envelope.sender_contact_id, envelope, held_since_ms.value_or(now_ms), now_ms, &drops);
  }
  if (drops.expired + drops.over_sender + drops.over_total > 0) {
    log().info << "control lane: held messages dropped expired=" << drops.expired
               << " over_sender=" << drops.over_sender << " over_total=" << drops.over_total;
  }
  return held;
}

namespace {

/** Why a lane message's sender did not check, for the diag line. */
ShareWord UnverifiedReasonWord(const SenderSignatureCheck::Result result) {
  switch (result) {
    case SenderSignatureCheck::Result::NoCard:
      return "no_card";
    case SenderSignatureCheck::Result::DeviceNotOnCard:
      return "device_not_on_card";
    case SenderSignatureCheck::Result::Mismatch:
      return "signature_mismatch";
    case SenderSignatureCheck::Result::NeedsUpdate:
      return "needs_update";
    case SenderSignatureCheck::Result::Verified:
    case SenderSignatureCheck::Result::Invalid:
      break;
  }
  return "invalid";
}

/** Which card a check used, for the diag line: the one riding, the one kept, none. */
ShareWord CheckedCardWord(const SenderSignatureCheck& check) {
  if (!check.card_at) {
    return "none";
  }
  if (check.card_carried) {
    return "carried";
  }
  return "kept";
}

std::string OptionalMs(const std::optional<int64_t>& value) {
  return value ? std::to_string(*value) : std::string("-");
}

/** The start of a device id, for the developer log: enough to tell the sender's devices apart. */
std::string DevicePrefix(const std::string& device) {
  constexpr size_t kPrefix = 16;
  return device.size() > kPrefix ? device.substr(0, kPrefix) : device;
}

} // namespace

void RelayReceivePipeline::ReportUnverifiedControl(const RelayEnvelope& envelope, const SenderSignatureCheck& check,
                                                   const bool held) const {
  const ShareWord reason = UnverifiedReasonWord(check.result);
  const bool account_copy = envelope.recipient_device.empty();
  std::ostringstream text;
  text << "control lane: signature check failed reason=" << reason.view() << " message_id=" << envelope.message_id
       << " sender=" << envelope.sender_contact_id << " sender_device=" << DevicePrefix(envelope.sender_device)
       << " card=" << CheckedCardWord(check).view() << " card_issued_at=" << OptionalMs(check.card_at)
       << " sender_card_at=" << OptionalMs(envelope.body.e2e.sender_card_at)
       << " card_rode=" << (envelope.body.e2e.sender_card ? (check.carried_refused ? "refused" : "taken") : "no")
       << " route=" << envelope.route.kind << " channel=" << ThreadChannelToString(envelope.route.channel)
       << " copy=" << (account_copy ? "account" : "device") << " held_for_card=" << (held ? 1 : 0);
  if (check.result == SenderSignatureCheck::Result::Mismatch) {
    // The key of the sending device, from the card, does not verify it: a forgery, a record changed on its way — or
    // a sender on a build before sign v4 (2026-11-06), whose signed bytes differ. Not held: it will not verify later.
    text << " — the signature does not verify with that device's key (a sender on a build before sign v4, "
            "2026-11-06, shows so)";
  } else if (check.result == SenderSignatureCheck::Result::Invalid) {
    text << " err=" << check.error;
  }
  log().warning << text.str();
  DiagLine("control.unverified")
      .Add("reason", reason)
      .Add("card", CheckedCardWord(check))
      .Add("card_refused", check.carried_refused)
      .Add("copy", account_copy ? kCopyAccount : kCopyDevice)
      .Add("held", held)
      .Ref("sender", envelope.sender_contact_id)
      .Emit();
}

void RelayReceivePipeline::NoteMissingControlCopy(const RelayEnvelope& received, const std::string& local_account,
                                                  RelayReceiveOutcome& outcome) {
  if (received.sender_contact_id.empty() || received.sender_contact_id == local_account ||
      SenderBlocked(received.sender_contact_id)) {
    return; // our own account's notices are account copies; a blocked sender learns nothing of us
  }
  // Only a sender that proves itself is told our card: it lists our devices.
  auto verified = sender_.Verify(received, InboundTargetFromEnvelope(received));
  if (!verified || !*verified) {
    return;
  }
  outcome.sender_verified = true;
  log().info << "control lane: no copy for this device message_id=" << received.message_id
             << " sender=" << received.sender_contact_id << " device=" << received.sender_device
             << " copies=" << received.body.e2e.copies.size();
  outcome.show_card_to = received.sender_contact_id;
}

void RelayReceivePipeline::ReportUnreadableControl(const RelayEnvelope& envelope, const PeerSessionKey& target_key,
                                                   const Error& error, RelayReceiveOutcome& outcome) const {
  const bool account_copy = envelope.recipient_device.empty();
  std::string held_session;
  uint32_t held_epoch = 0;
  if (auto record = psk_store_.Load(target_key); record && record->has_value()) {
    held_session = (*record)->auto_key_session_id.value_or("");
    held_epoch = (*record)->session_epoch;
  }
  const std::string offered_session = envelope.body.e2e.key_init_b64 && !envelope.body.e2e.key_init_b64->empty()
                                          ? AutoKeySessionId(*envelope.body.e2e.key_init_b64)
                                          : std::string();
  log().warning << "control lane: couldn't decrypt message_id=" << envelope.message_id
                << " sender=" << envelope.sender_contact_id << " sender_device=" << envelope.sender_device
                << " copy=" << (account_copy ? "account" : "device") << " epoch=" << envelope.session_epoch
                << " held_epoch=" << held_epoch << " held_session=" << (held_session.empty() ? "-" : held_session)
                << " offered_session=" << (offered_session.empty() ? "-" : offered_session) << " err=" << error.message;
  DiagLine line("control.unreadable");
  line.Add("copy", account_copy ? kCopyAccount : kCopyDevice)
      .Add("epoch", envelope.session_epoch)
      .Add("held_epoch", held_epoch);
  if (held_session.empty()) {
    line.Add("held", "-");
  } else {
    line.RandomId("held", held_session);
  }
  if (offered_session.empty()) {
    line.Add("offered", "-");
  } else {
    line.RandomId("offered", offered_session);
  }
  line.Ref("sender", envelope.sender_contact_id).Fail("error", error).Emit();
  if (account_copy) {
    // An account copy goes to a peer whose devices the sender does not know (or, for a while, one with a single
    // device): our card shows it this device, so its next message has a copy under our device pair (M024).
    outcome.show_card_to = envelope.sender_contact_id;
  }
}

void RelayReceivePipeline::ApplySiblingNotice(const RelayEnvelope& envelope, const std::string& local_account_id,
                                              const DirectChatTarget& inbound_target, RelayReceiveOutcome& outcome) {
  if (local_keys_.device_peer_id) {
    if (auto self = local_keys_.device_peer_id(); self && envelope.sender_device == *self) {
      return; // our own notice, back from the shared mailbox
    }
  }
  auto kem_private = CopyKemPrivateKey(envelope, local_keys_);
  if (!kem_private) {
    return;
  }
  // A one-off opener to our account KEM (ControlLane::NotifySiblings): read, no session kept between siblings.
  const PeerSessionKey target_key = CopyTargetKey(envelope, inbound_target, CryptoChannel::E2ePublic);
  AutoKeyRead read;
  auto decrypted =
      E2eRelayPayloadCodec::DecryptEnvelope(envelope, local_account_id, target_key, psk_store_, *kem_private, &read);
  if (!decrypted) {
    log().info << "sibling notice not read message_id=" << envelope.message_id << ": " << decrypted.error().message;
    return;
  }
  auto copy = sent_copy::Parse(*decrypted);
  if (!copy) {
    log().warning << "sibling's sent copy refused message_id=" << envelope.message_id << ": " << copy.error().message;
    return;
  }
  if (*copy) {
    outcome.from_sibling = false; // a sent message, not news about the account's state (no locker sync)
    FileSentCopy(**copy, envelope, outcome);
    return;
  }
  // Another lane notice of ours (M021 d5: a call taken on a sibling): its family applies it, fresh and once,
  // as any lane message — the family knows it is from our own account (the context's sender).
  ThreadMessage message = std::move(*decrypted);
  const auto family = controls_ ? controls_->Find(message) : std::nullopt;
  if (!family || !family->on_lane || !family->on_lane(message)) {
    return; // the device list notice: its card is what counts (taken above)
  }
  const int64_t now_ms = util::NowUnixMs();
  if (!ControlLaneFresh(envelope, family->lane_max_age_ms, now_ms)) {
    return;
  }
  if (control_lane_seen_) {
    auto first = control_lane_seen_->FirstSight(envelope.sender_contact_id, envelope.message_id, now_ms);
    if (!first || !*first) {
      return;
    }
  }
  outcome.from_sibling = false; // not a nudge to sync the locker
  message.id = envelope.message_id;
  message.thread_id.clear();
  message.sender_contact_id = envelope.sender_contact_id;
  message.timestamp = envelope.timestamp;
  if (auto applied = ApplyInboundControl(message, envelope, &outcome); applied) {
    outcome.decision = IngestDecision::AcceptControl;
  }
}

void RelayReceivePipeline::FileSentCopy(const SentCopy& copy, const RelayEnvelope& envelope,
                                        RelayReceiveOutcome& outcome) {
  std::string thread_id;
  if (!copy.target.group_id.empty()) {
    auto thread = store_.FindGroupThread(copy.target.group_id);
    if (!thread || !*thread) {
      return; // a group this device does not hold
    }
    if (auto metadata = group_roster_.LoadMetadata(copy.target.group_id);
        metadata && *metadata && (*metadata)->sync_state == GroupSyncState::Dissolved) {
      return; // G016: nothing more is filed in a group that ended
    }
    thread_id = (*thread)->id;
  } else {
    // Public chats only (private Secure stays on one device, M014). A chat this device has not opened yet is.
    const DirectChatTarget target{.peer_identity_kind = "account",
                                  .peer_identity_value = copy.target.peer_account,
                                  .channel = ThreadChannel::E2ePublic};
    const std::string title = ShortPersonId(copy.target.peer_account);
    auto thread = store_.FindOrCreateDirectThread(target, "", title.empty() ? copy.target.peer_account : title);
    if (!thread) {
      log().warning << "sibling's sent copy: no chat: " << thread.error().message;
      return;
    }
    thread_id = thread->id;
    outcome.thread_changed = true;
  }
  if (auto seen = store_.HasMessageId(thread_id, copy.message.id); !seen || *seen) {
    outcome.decision = IngestDecision::BenignDuplicate;
    return;
  }
  ThreadMessage message = copy.message;
  if (message.content_type == ChatContentType::Unsupported) {
    // Our other device runs a newer app (T1): its message is filed as "update to view", stored as it came.
    MarkNeedsUpdate(outcome, envelope.sender_contact_id, UnreadableDetail(message));
  }
  message.thread_id = thread_id;
  message.sender_contact_id = kLocalSelfContactId; // ours, from another of our devices
  message.sender_device = envelope.sender_device;
  message.delivery = MessageDelivery::Relayed;
  message.transport = MessageTransport::Relay;
  message.relay_visible = true;
  // As a peer's message is taken: one we deleted before its copy came stays deleted; reactions are capped.
  TombstoneIfRetractedBeforeArrival(message, outcome);
  const std::optional<WaitingEdits> waiting_edits = PrepareEdits(message, outcome);
  if (auto cap = RejectIfAnnotationCapExceeded(store_, message); !cap) {
    return;
  }
  auto stored = store_.AppendMessage(message);
  if (!stored) {
    log().warning << "sibling's sent copy not stored: " << stored.error().message;
    return;
  }
  SettleEdits(message.thread_id, waiting_edits);
  ApplyInboundRetract(*stored, outcome); // our delete for everyone, made on another device
  ApplyInboundEdit(*stored, outcome);    // our edit, made on another device
  outcome.decision = IngestDecision::AcceptControl;
  outcome.persisted = true;
  outcome.thread_id = thread_id;
  outcome.persisted_message = *stored;
  outcome.suppress_inbox_chrome = true; // what we sent ourselves: no unread count, no notice
  outcome.sibling_copy = true;
}

RelayReceiveOutcome RelayReceivePipeline::ProcessDirectEnvelope(const RelayEnvelope& envelope,
                                                                const std::string& local_account_id,
                                                                const bool authorized_older_backfill,
                                                                const MessageTransport transport) {
  RelayReceiveOutcome outcome;

  const std::string serialized = DumpJson(RelayEnvelopeToJson(envelope));
  if (serialized.size() > kMaxRelayEnvelopeBytes) {
    outcome.decision = IngestDecision::HardReject;
    return outcome;
  }

  if (envelope.envelope_version != kRelayEnvelopeVersion) {
    outcome.decision = IngestDecision::HardReject;
    return outcome;
  }

  if (envelope.route.kind != "direct" || !ThreadChannelIsE2e(envelope.route.channel)) {
    outcome.decision = IngestDecision::HardReject;
    return outcome;
  }
  // Early, on the claimed sender: a spoofed Blocked id only drops the spoofer's own message.
  if (SenderBlocked(envelope.sender_contact_id)) {
    log().info << "drop direct envelope from a Blocked sender message_id=" << envelope.message_id;
    outcome.decision = IngestDecision::SilentDiscard;
    return outcome;
  }
  // The shared mailbox (M013) holds every device's copies: another device's is not ours to read; our own
  // account's siblings do not write to us yet (M021 d3).
  if (WhoseCopy(envelope, local_keys_) == CopyTo::Sibling || envelope.sender_contact_id == local_account_id) {
    outcome.decision = IngestDecision::SilentDiscard;
    return outcome;
  }
  const std::string numbering = CopyNumbering(envelope);

  const DirectChatTarget inbound_target = InboundTargetFromEnvelope(envelope);
  auto thread = store_.FindDirectThread(inbound_target);
  if (!thread) {
    outcome.decision = IngestDecision::HardReject;
    MarkReceiveFailure(outcome, envelope.sender_contact_id, ReceiveFailure::ThreadLookupFailed, thread.error().message);
    return outcome;
  }

  const bool auto_create = !*thread && envelope.route.channel == ThreadChannel::E2ePublic;
  if (!*thread && !auto_create) {
    // Private e2e with no local thread — expected for unknown/stale peers; silent.
    outcome.decision = IngestDecision::HardReject;
    return outcome;
  }

  if (!auto_create && !IsEnvelopeFromPeer(**thread, envelope)) {
    outcome.decision = IngestDecision::HardReject;
    MarkReceiveFailure(outcome, envelope.sender_contact_id, ReceiveFailure::SenderMismatch,
                       "Envelope sender is not the thread peer", (*thread)->id);
    return outcome;
  }

  std::string resolved_thread_id;
  if (!auto_create) {
    resolved_thread_id = (*thread)->id;
    auto has_message_id = store_.HasMessageId(resolved_thread_id, envelope.message_id);
    if (!has_message_id) {
      outcome.decision = IngestDecision::HardReject;
      MarkReceiveFailure(outcome, envelope.sender_contact_id, ReceiveFailure::StoreError,
                         has_message_id.error().message, resolved_thread_id);
      return outcome;
    }
    if (*has_message_id) {
      outcome.decision = IngestDecision::BenignDuplicate;
      // Message body may never have run call-control (history sync / prior drop). Decrypt and
      // apply idempotent CallMediaKey/Accept side effects before returning.
      auto verified_dup = sender_.Verify(envelope, inbound_target);
      outcome.sender_verified = verified_dup && *verified_dup;
      if (verified_dup && *verified_dup && E2eRelayPayloadCodec::RequiresEncryption(envelope.route.channel)) {
        const PeerSessionKey target_key =
            CopyTargetKey(envelope, inbound_target, E2eRelayPayloadCodec::ChannelFromThread(envelope.route.channel));
        std::optional<ByteVector> local_kem_private_key;
        if (envelope.route.channel == ThreadChannel::E2ePublic) {
          if (auto kem_private = CopyKemPrivateKey(envelope, local_keys_)) {
            local_kem_private_key = std::move(*kem_private);
          }
        }
        if (auto decrypted = E2eRelayPayloadCodec::DecryptEnvelope(envelope, local_account_id, target_key, psk_store_,
                                                                   local_kem_private_key)) {
          if (AppliesOutOfOrder(*decrypted)) {
            ThreadMessage side = std::move(*decrypted);
            side.id = envelope.message_id;
            side.thread_id = resolved_thread_id;
            side.sender_contact_id = envelope.sender_contact_id;
            side.timestamp = envelope.timestamp;
            side.delivery = MessageDelivery::Relayed;
            side.relay_visible = true;
            side.transport = transport;
            side.sender_seq = envelope.sender_seq;
            side.session_epoch = envelope.session_epoch;
            side.sender_device = RowDevice(numbering);
            ApplyOutOfOrderControls(side, envelope, IngestDecision::BenignDuplicate, outcome);
          }
        }
      }
      return outcome;
    }
  }

  auto verified = sender_.Verify(envelope, inbound_target);
  if (!verified) {
    outcome.decision = IngestDecision::HardReject;
    MarkReceiveFailure(outcome, envelope.sender_contact_id, ReceiveFailure::SignatureCheckFailed,
                       verified.error().message,
                       resolved_thread_id.empty() ? std::nullopt : std::optional(resolved_thread_id));
    return outcome;
  }
  if (!*verified) {
    outcome.decision = IngestDecision::HardReject;
    MarkReceiveFailure(outcome, envelope.sender_contact_id, ReceiveFailure::BadSignature,
                       "Envelope signature did not verify",
                       resolved_thread_id.empty() ? std::nullopt : std::optional(resolved_thread_id));
    return outcome;
  }
  outcome.sender_verified = true;

  // The pair's epoch as it stood before this envelope: reading it may move the session to a later epoch
  // the peer restarted at (ReconcileE2ePublicSession), and that is still an advance to classify.
  const bool device_copy = !envelope.recipient_device.empty();
  const PeerSessionKey copy_key =
      CopyTargetKey(envelope, inbound_target, E2eRelayPayloadCodec::ChannelFromThread(envelope.route.channel));
  std::optional<uint32_t> epoch_before;
  if (device_copy) {
    // A device pair's epoch is its session's (M021), not the thread's.
    if (auto loaded = psk_store_.Load(copy_key); loaded && loaded->has_value()) {
      epoch_before = (*loaded)->session_epoch;
    }
  } else if (!auto_create) {
    if (auto loaded = store_.GetChatTargetSessionEpoch(resolved_thread_id); loaded) {
      epoch_before = *loaded;
    }
  }

  ThreadMessage message;
  if (E2eRelayPayloadCodec::RequiresEncryption(envelope.route.channel)) {
    if (local_account_id.empty()) {
      outcome.decision = IngestDecision::HardReject;
      MarkReceiveFailure(outcome, envelope.sender_contact_id, ReceiveFailure::MissingLocalIdentity,
                         "Local account identity unavailable for decrypt",
                         resolved_thread_id.empty() ? std::nullopt : std::optional(resolved_thread_id));
      return outcome;
    }
    const std::string& local_aad_id = local_account_id;

    const PeerSessionKey& target_key = copy_key;

    std::optional<ByteVector> local_kem_private_key;
    if (envelope.route.channel == ThreadChannel::E2ePublic) {
      auto kem_private = CopyKemPrivateKey(envelope, local_keys_);
      if (!kem_private) {
        outcome.decision = IngestDecision::HardReject;
        MarkReceiveFailure(outcome, envelope.sender_contact_id, ReceiveFailure::MissingKey, kem_private.error().message,
                           resolved_thread_id.empty() ? std::nullopt : std::optional(resolved_thread_id));
        return outcome;
      }
      local_kem_private_key = std::move(*kem_private);
    }

    AutoKeyRead read;
    auto decrypted = E2eRelayPayloadCodec::DecryptEnvelope(envelope, local_aad_id, target_key, psk_store_,
                                                           local_kem_private_key, &read);
    if (!decrypted && !AppError::IsNewerFormat(decrypted.error())) {
      outcome.decision = IngestDecision::HardReject;
      MarkReceiveFailure(outcome, envelope.sender_contact_id, ReceiveFailure::DecryptFailed, decrypted.error().message,
                         resolved_thread_id.empty() ? std::nullopt : std::optional(resolved_thread_id));
      return outcome;
    }
    // A newer blob byte, after a good verify: stood in for by "update to view", its seq consumed (INVENTORY T3).
    message = decrypted ? std::move(*decrypted) : UnreadablePlaceholder(decrypted.error());

    if (decrypted && envelope.route.channel == ThreadChannel::E2ePublic && local_kem_private_key.has_value() &&
        !PskRotateCodec::IsPskRotateMessage(message)) {
      // Signed by the peer (checked above) and read: keep what that proves about the pair's session.
      if (auto kept = ReconcileE2ePublicSession(psk_store_, target_key, envelope.session_epoch, read,
                                                envelope.body.e2e.key_init_b64, envelope.timestamp);
          !kept) {
        log().warning << "e2e_public session not updated: " << kept.error().message;
      }
    }
  } else {
    auto decoded = RelayWirePayload::DecodeInboundPayload(envelope.body.e2e.payload_b64);
    if (!decoded) {
      outcome.decision = IngestDecision::HardReject;
      MarkReceiveFailure(outcome, envelope.sender_contact_id, ReceiveFailure::DecodeFailed, decoded.error().message,
                         resolved_thread_id.empty() ? std::nullopt : std::optional(resolved_thread_id));
      return outcome;
    }
    if (decoded->content_type != ChatContentType::Text && decoded->content_type != ChatContentType::System &&
        decoded->content_type != ChatContentType::Annotation && decoded->content_type != ChatContentType::ContactCard &&
        decoded->content_type != ChatContentType::CryptoTx && decoded->content_type != ChatContentType::Attachment &&
        decoded->content_type != ChatContentType::Unsupported) {
      outcome.decision = IngestDecision::HardReject;
      MarkReceiveFailure(outcome, envelope.sender_contact_id, ReceiveFailure::Unsupported,
                         "Inbound payload content type not supported",
                         resolved_thread_id.empty() ? std::nullopt : std::optional(resolved_thread_id));
      return outcome;
    }
    ChatPayloadValidator::SanitizeInboundFields(*decoded);
    message = std::move(*decoded);
  }

  if (message.content_type != ChatContentType::Text && message.content_type != ChatContentType::System &&
      message.content_type != ChatContentType::Annotation && message.content_type != ChatContentType::ContactCard &&
      message.content_type != ChatContentType::CryptoTx && message.content_type != ChatContentType::Attachment &&
      message.content_type != ChatContentType::Unsupported) {
    outcome.decision = IngestDecision::HardReject;
    MarkReceiveFailure(outcome, envelope.sender_contact_id, ReceiveFailure::Unsupported,
                       "Decoded message content type not supported",
                       resolved_thread_id.empty() ? std::nullopt : std::optional(resolved_thread_id));
    return outcome;
  }

  if (controls_ && controls_->OnLane(message)) {
    // Lane-only signaling has no place in the chat stream: never applied, never stored here.
    log().info << "drop control-lane message sent in the chat stream message_id=" << envelope.message_id;
    outcome.decision = IngestDecision::SilentDiscard;
    return outcome;
  }
  if (message.content_type == ChatContentType::Unsupported) {
    // A newer app's message (T1, T3): stored as "update to view" below, its seq consumed like any other.
    MarkNeedsUpdate(outcome, envelope.sender_contact_id, UnreadableDetail(message));
  }

  if (auto_create) {
    const std::string fallback_title = ShortPersonId(envelope.sender_contact_id);
    auto created = store_.FindOrCreateDirectThread(
        inbound_target, "", fallback_title.empty() ? envelope.sender_contact_id : fallback_title);
    if (!created) {
      outcome.decision = IngestDecision::HardReject;
      MarkReceiveFailure(outcome, envelope.sender_contact_id, ReceiveFailure::OpenChatFailed, created.error().message);
      return outcome;
    }
    resolved_thread_id = created->id;
    outcome.thread_changed = true;
  }

  const std::string seq_owner = [&]() -> std::string {
    if (auto_create) {
      return envelope.sender_contact_id;
    }
    if (!(*thread)->participant_contact_ids.empty()) {
      const std::string& participant = (*thread)->participant_contact_ids.front();
      if (!participant.empty()) {
        return participant;
      }
    }
    return envelope.sender_contact_id;
  }();

  // Refused only once the seq is classified, so a refused rotate consumes its seq (T5).
  const Roe<void> rotate_checked = ValidateInboundPskRotate(envelope, message);

  PeerSyncState sync_state;
  uint32_t chat_target_epoch = envelope.session_epoch;
  if (auto_create) {
    sync_state = DefaultPeerSyncState();
  } else if (device_copy) {
    // The device pair's numbering (M021): its own receive state, from scratch for a pair new to us.
    chat_target_epoch = epoch_before.value_or(envelope.session_epoch);
    auto loaded_sync_state = store_.GetPeerSyncState(resolved_thread_id, envelope.session_epoch, numbering);
    sync_state = loaded_sync_state ? *loaded_sync_state : DefaultPeerSyncState();
  } else {
    auto loaded_epoch = store_.GetChatTargetSessionEpoch(resolved_thread_id);
    if (!loaded_epoch) {
      outcome.decision = IngestDecision::HardReject;
      log().info << "refuse message_id=" << envelope.message_id << ": chat target epoch unreadable";
      return outcome;
    }
    chat_target_epoch = epoch_before.value_or(*loaded_epoch);

    auto loaded_sync_state = store_.GetPeerSyncState(resolved_thread_id, envelope.session_epoch, numbering);
    if (loaded_sync_state) {
      sync_state = *loaded_sync_state;
    } else if (!numbering.empty()) {
      sync_state = DefaultPeerSyncState(); // a sending device's account copies, new to us (M021)
    } else if (envelope.session_epoch > chat_target_epoch) {
      sync_state = DefaultPeerSyncState(); // the peer moved the pair to an epoch nothing is held in yet
    } else {
      outcome.decision = IngestDecision::HardReject;
      log().info << "refuse message_id=" << envelope.message_id << " epoch=" << envelope.session_epoch
                 << ": no sync state (" << loaded_sync_state.error().message << ")";
      return outcome;
    }
  }

  IngestClassifierInput classifier_input;
  classifier_input.sender_seq = envelope.sender_seq;
  classifier_input.session_epoch = envelope.session_epoch;
  classifier_input.message_id = envelope.message_id;
  classifier_input.sync_state = sync_state;
  classifier_input.chat_target_epoch = chat_target_epoch;
  classifier_input.strict_mode = envelope.route.channel == ThreadChannel::E2e;
  classifier_input.authorized_older_backfill = authorized_older_backfill;
  classifier_input.has_message_id = false;
  classifier_input.existing_message_id_at_seq =
      FindMessageIdAtSeq(resolved_thread_id, envelope.session_epoch, seq_owner, envelope.sender_seq, numbering);

  const std::string replay_owner = envelope.sender_contact_id + "/" + numbering;
  auto& replay_window = ReplayWindowFor(resolved_thread_id, envelope.session_epoch, replay_owner);
  const IngestClassifierResult classified = E2eIngestClassifier::Classify(classifier_input, replay_window);
  outcome.decision = classified.decision;

  auto apply_out_of_order = [&](IngestDecision decision_label) {
    if (!AppliesOutOfOrder(message)) {
      return;
    }
    ThreadMessage side = message;
    side.id = envelope.message_id;
    side.thread_id = resolved_thread_id;
    side.sender_contact_id = seq_owner;
    side.timestamp = envelope.timestamp;
    side.delivery = MessageDelivery::Relayed;
    side.relay_visible = true;
    side.transport = transport;
    side.sender_seq = envelope.sender_seq;
    side.session_epoch = envelope.session_epoch;
    side.sender_device = RowDevice(numbering);
    ApplyOutOfOrderControls(side, envelope, decision_label, outcome);
  };

  if (classified.decision == IngestDecision::SilentDiscard || classified.decision == IngestDecision::BenignDuplicate) {
    if (classified.decision == IngestDecision::SilentDiscard) {
      log().info << "drop message_id=" << envelope.message_id << " sender=" << envelope.sender_contact_id
                 << " epoch=" << envelope.session_epoch << " seq=" << envelope.sender_seq << ": " << classified.reason;
    }
    // Out-of-order controls (call media keys, accepts, membership) are idempotent — do not skip when
    // the classifier drops a resent seq/id.
    apply_out_of_order(classified.decision);
    return outcome;
  }
  const bool strict_channel = envelope.route.channel == ThreadChannel::E2e;
  if (classified.decision == IngestDecision::SoftCompromised || classified.decision == IngestDecision::HardReject) {
    log().info << "refuse message_id=" << envelope.message_id << " sender=" << envelope.sender_contact_id
               << " epoch=" << envelope.session_epoch << " seq=" << envelope.sender_seq << ": " << classified.reason;
    if (classified.decision == IngestDecision::SoftCompromised && strict_channel) {
      // D038: private e2e latches compromised until rotate/pause.
      PeerSyncState compromised_state = classified.sync_state;
      compromised_state.phase = PeerSyncPhase::Compromised;
      (void)store_.SetPeerSyncState(resolved_thread_id, envelope.session_epoch, compromised_state, numbering);
      // Defense-in-depth: membership DMs still apply on a frozen private stream.
      if (AppliesOutOfOrder(message)) {
        ThreadMessage persisted = message;
        persisted.id = envelope.message_id;
        persisted.thread_id = resolved_thread_id;
        persisted.sender_contact_id = seq_owner;
        persisted.timestamp = envelope.timestamp;
        persisted.delivery = MessageDelivery::Relayed;
        persisted.relay_visible = true;
        persisted.transport = transport;
        persisted.sender_seq = envelope.sender_seq;
        persisted.session_epoch = envelope.session_epoch;
        persisted.sender_device = RowDevice(numbering);
        if (auto membership = membership_.Apply(persisted, envelope.sender_contact_id, &outcome); !membership) {
          MarkReceiveFailure(outcome, envelope.sender_contact_id, InboundMembership::FailureOf(membership.error()),
                             membership.error().message, resolved_thread_id);
          return outcome;
        }
        if (auto control = ApplyInboundControl(persisted, envelope, &outcome, resolved_thread_id); !control) {
          return outcome;
        }
        MaybeSuppressInboxChrome(outcome, persisted);
        auto has_id = store_.HasMessageId(resolved_thread_id, envelope.message_id);
        if (has_id && !*has_id && store_.AppendMessage(persisted)) {
          outcome.persisted = true;
          outcome.persisted_message = persisted;
          outcome.thread_changed = true;
          outcome.thread_id = resolved_thread_id;
        } else if (has_id && *has_id) {
          outcome.thread_changed = true;
          outcome.thread_id = resolved_thread_id;
        }
      }
      outcome.decision = IngestDecision::SoftCompromised;
      return outcome;
    }
    // e2e_public SoftCompromised: membership still applies out of order.
    if (classified.decision == IngestDecision::SoftCompromised) {
      apply_out_of_order(classified.decision);
    }
    return outcome;
  }
  if (!classified.persist_message) {
    return outcome;
  }
  if (!rotate_checked) {
    outcome.decision = IngestDecision::HardReject;
    MarkReceiveFailure(
        outcome, envelope.sender_contact_id,
        AppError::IsNewerFormat(rotate_checked.error()) ? ReceiveFailure::NeedsUpdate : ReceiveFailure::KeyUpdateFailed,
        rotate_checked.error().message, resolved_thread_id);
    ConsumeRefusedSeq(resolved_thread_id, envelope, numbering, classified);
    return outcome;
  }

  ThreadMessage persisted = message;
  persisted.id = envelope.message_id;
  persisted.thread_id = resolved_thread_id;
  persisted.sender_contact_id = seq_owner;
  persisted.timestamp = envelope.timestamp;
  persisted.delivery = MessageDelivery::Relayed;
  persisted.relay_visible = true;
  persisted.transport = transport;
  persisted.sender_seq = envelope.sender_seq;
  persisted.session_epoch = envelope.session_epoch;
  persisted.sender_device = RowDevice(numbering);

  if (auto membership = membership_.Apply(persisted, envelope.sender_contact_id, &outcome); !membership) {
    outcome.decision = IngestDecision::HardReject;
    MarkReceiveFailure(outcome, envelope.sender_contact_id, InboundMembership::FailureOf(membership.error()),
                       membership.error().message, resolved_thread_id);
    ConsumeRefusedSeq(resolved_thread_id, envelope, numbering, classified);
    return outcome;
  }
  if (auto control = ApplyInboundControl(persisted, envelope, &outcome, resolved_thread_id); !control) {
    outcome.decision = IngestDecision::HardReject;
    ConsumeRefusedSeq(resolved_thread_id, envelope, numbering, classified);
    return outcome;
  }
  MaybeSuppressInboxChrome(outcome, persisted);

  TombstoneIfRetractedBeforeArrival(persisted, outcome);
  const std::optional<WaitingEdits> waiting_edits = PrepareEdits(persisted, outcome);
  if (auto cap = RejectIfAnnotationCapExceeded(store_, persisted); !cap) {
    outcome.decision = IngestDecision::HardReject;
    MarkReceiveFailure(outcome, envelope.sender_contact_id, ReceiveFailure::ReactionRejected, cap.error().message,
                       resolved_thread_id);
    ConsumeRefusedSeq(resolved_thread_id, envelope, numbering, classified);
    return outcome;
  }

  if (classified.decision == IngestDecision::AcceptEpochAdvance && !device_copy) {
    // The account-level pair moved on: the thread's epoch follows (a device pair's epoch is its session's,
    // moved by ReconcileE2ePublicSession).
    const uint32_t old_epoch = chat_target_epoch;
    if (!store_.AppendMessageWithPassiveEpochAdopt(persisted, old_epoch, envelope.session_epoch,
                                                   classified.sync_state)) {
      outcome.decision = IngestDecision::HardReject;
      return outcome;
    }
    replay_windows_.erase(ReplayKey{resolved_thread_id, old_epoch, replay_owner});
    outcome.persisted = true;
    outcome.persisted_message = persisted;
    outcome.thread_changed = true;
    outcome.thread_id = resolved_thread_id;
    SettleEdits(persisted.thread_id, waiting_edits);
    ApplyInboundRetract(persisted, outcome);
    ApplyInboundEdit(persisted, outcome);
    if (auto rotate = ApplyInboundPskRotate(resolved_thread_id, envelope, persisted); !rotate) {
      log().warning << "psk_rotate apply failed after persist: " << rotate.error().message;
    }
    return outcome;
  }

  if (!store_.AppendMessage(persisted)) {
    outcome.decision = IngestDecision::HardReject;
    return outcome;
  }

  (void)store_.SetPeerSyncState(resolved_thread_id, envelope.session_epoch, classified.sync_state, numbering);
  if (classified.decision == IngestDecision::AcceptEpochAdvance) {
    replay_windows_.erase(ReplayKey{resolved_thread_id, chat_target_epoch, replay_owner});
  }
  outcome.persisted = true;
  outcome.persisted_message = persisted;
  outcome.thread_changed = true;
  outcome.thread_id = resolved_thread_id;
  SettleEdits(persisted.thread_id, waiting_edits);
  ApplyInboundRetract(persisted, outcome);
  ApplyInboundEdit(persisted, outcome);
  if (auto rotate = ApplyInboundPskRotate(resolved_thread_id, envelope, persisted); !rotate) {
    log().warning << "psk_rotate apply failed after persist: " << rotate.error().message;
  }
  return outcome;
}

void RelayReceivePipeline::ConsumeRefusedSeq(const std::string& thread_id, const RelayEnvelope& envelope,
                                             const std::string& numbering, const IngestClassifierResult& classified) {
  if (thread_id.empty() || classified.decision == IngestDecision::AcceptEpochAdvance) {
    return; // the next message at the new epoch advances it; nothing waits on this seq
  }
  PeerSyncState state = classified.sync_state;
  CloseRefusedSeq(state, envelope.sender_seq);
  if (auto kept = store_.SetPeerSyncState(thread_id, envelope.session_epoch, state, numbering); !kept) {
    log().warning << "refused message_id=" << envelope.message_id << ": seq not consumed: " << kept.error().message;
    return;
  }
  log().info << "refused message_id=" << envelope.message_id << " seq=" << envelope.sender_seq << " consumed";
}

std::optional<RelayReceivePipeline::NewerTarget> RelayReceivePipeline::NewerEnvelopeTarget(
    const RelayEnvelope& envelope, const std::string& local_account_id) {
  NewerTarget target;
  if (envelope.route.kind == kRelayRouteGroup) {
    const auto group_id = InboundMembership::GroupOfStream(
        envelope, membership_.GroupsSharedWith(envelope.sender_contact_id, local_account_id), local_account_id);
    if (!group_id) {
      return std::nullopt;
    }
    auto thread = store_.FindGroupThread(*group_id);
    if (!thread || !*thread) {
      return std::nullopt;
    }
    target.thread_id = (**thread).id;
    target.seq_owner = envelope.sender_contact_id;
    target.epoch = envelope.session_epoch; // a group copy is numbered at its pair's epoch, as sent
    return target;
  }
  auto thread = store_.FindDirectThread(InboundTargetFromEnvelope(envelope));
  if (!thread || !*thread || !IsEnvelopeFromPeer(**thread, envelope)) {
    return std::nullopt; // no chat is opened for what this app cannot read
  }
  target.thread_id = (**thread).id;
  const auto& participants = (**thread).participant_contact_ids;
  target.seq_owner =
      !participants.empty() && !participants.front().empty() ? participants.front() : envelope.sender_contact_id;
  if (!envelope.recipient_device.empty()) {
    const PeerSessionKey key = CopyTargetKey(envelope, InboundTargetFromEnvelope(envelope),
                                             E2eRelayPayloadCodec::ChannelFromThread(envelope.route.channel));
    if (auto loaded = psk_store_.Load(key); loaded && loaded->has_value()) {
      target.epoch = (*loaded)->session_epoch;
    }
  } else if (auto loaded = store_.GetChatTargetSessionEpoch(target.thread_id)) {
    target.epoch = *loaded;
  }
  return target;
}

RelayReceiveOutcome RelayReceivePipeline::ProcessNewerEnvelope(const RelayEnvelope& received,
                                                               const std::string& local_account_id,
                                                               const MessageTransport transport) {
  RelayReceiveOutcome outcome;
  outcome.decision = IngestDecision::SilentDiscard;
  if (received.sender_contact_id == local_account_id || SenderBlocked(received.sender_contact_id)) {
    return outcome;
  }
  const std::string detail = !received.needs_update.empty()
                                 ? received.needs_update
                                 : "envelope_version " + std::to_string(received.envelope_version);
  auto self = local_keys_.device_peer_id ? local_keys_.device_peer_id() : Roe<std::string>(Error("no device"));
  const std::optional<RelayEnvelope> selected = SelectRelayCopy(received, self ? *self : std::string());
  if (!selected || selected->route.kind == kRelayRouteControl) {
    // Another device's copy, or signaling (no seq): only who needs the update. Never a copy or card ask.
    if (selected) {
      MarkNeedsUpdate(outcome, received.sender_contact_id, detail);
    }
    return outcome;
  }
  const RelayEnvelope& envelope = *selected;
  MarkNeedsUpdate(outcome, envelope.sender_contact_id, detail);
  const std::optional<NewerTarget> target = NewerEnvelopeTarget(envelope, local_account_id);
  if (!target) {
    return outcome;
  }
  auto seen = store_.HasMessageId(target->thread_id, envelope.message_id);
  if (!seen || *seen) {
    outcome.decision = IngestDecision::BenignDuplicate;
    return outcome; // closed and shown when it first came
  }
  const std::string numbering = CopyNumbering(envelope);
  if (target->epoch && *target->epoch == envelope.session_epoch && envelope.sender_seq > 0 &&
      !FindMessageIdAtSeq(target->thread_id, envelope.session_epoch, target->seq_owner, envelope.sender_seq,
                          numbering)) {
    PeerSyncState state = DefaultPeerSyncState();
    if (auto loaded = store_.GetPeerSyncState(target->thread_id, envelope.session_epoch, numbering)) {
      state = *loaded;
    }
    if (envelope.sender_seq > state.history_floor_seq) {
      const bool fresh = state.contiguous_peer_seq == 0 && state.loaded_max_seq == 0;
      CloseRefusedSeq(state, envelope.sender_seq);
      if (envelope.sender_seq > state.loaded_max_seq) {
        state.loaded_max_seq = envelope.sender_seq;
      }
      if (state.loaded_min_seq == 0 || envelope.sender_seq < state.loaded_min_seq) {
        state.loaded_min_seq = envelope.sender_seq;
      }
      if (fresh) {
        state.contiguous_peer_seq = envelope.sender_seq; // the first seen starts the numbering, as a bootstrap does
      } else if (envelope.sender_seq > state.contiguous_peer_seq + 1) {
        state.phase = PeerSyncPhase::Gap; // the seqs before it are real messages still to come
      }
      // The tail moves through it and whatever was held after it: the thread leaves Gap, no repair asks again.
      (void)chat_sync::AdvanceContiguous(state, [&](const uint64_t seq) {
        return FindMessageIdAtSeq(target->thread_id, envelope.session_epoch, target->seq_owner, seq, numbering)
            .has_value();
      });
      if (auto kept = store_.SetPeerSyncState(target->thread_id, envelope.session_epoch, state, numbering); !kept) {
        log().warning << "newer envelope message_id=" << envelope.message_id
                      << ": seq not closed: " << kept.error().message;
      }
    }
  }
  // The one row the user sees: "update to view", at the message's time, with no seq (it holds none).
  ThreadMessage placeholder = UnreadablePlaceholder(Error(detail));
  placeholder.id = envelope.message_id;
  placeholder.thread_id = target->thread_id;
  placeholder.sender_contact_id = target->seq_owner;
  placeholder.timestamp = envelope.timestamp;
  placeholder.delivery = MessageDelivery::Relayed;
  placeholder.relay_visible = true;
  placeholder.transport = transport;
  auto stored = store_.AppendMessage(placeholder);
  if (!stored) {
    log().warning << "newer envelope message_id=" << envelope.message_id << " not shown: " << stored.error().message;
    return outcome;
  }
  log().info << "newer envelope message_id=" << envelope.message_id << " sender=" << envelope.sender_contact_id << " ("
             << detail << ") seq=" << envelope.sender_seq << ": closed, shown as update to view";
  outcome.decision = IngestDecision::AcceptControl;
  outcome.persisted = true;
  outcome.thread_changed = true;
  outcome.thread_id = target->thread_id;
  outcome.persisted_message = *stored;
  return outcome;
}

RelayReceiveOutcome RelayReceivePipeline::ProcessGroupEnvelope(const RelayEnvelope& envelope,
                                                               const std::string& local_account_id,
                                                               const bool authorized_older_backfill,
                                                               const MessageTransport transport) {
  RelayReceiveOutcome outcome;
  if (local_account_id.empty()) {
    outcome.decision = IngestDecision::HardReject;
    return outcome;
  }
  // The same envelope bounds as the direct path: known version, bounded size.
  if (envelope.envelope_version != kRelayEnvelopeVersion ||
      DumpJson(RelayEnvelopeToJson(envelope)).size() > kMaxRelayEnvelopeBytes) {
    outcome.decision = IngestDecision::HardReject;
    return outcome;
  }
  // The copy names its group only inside its ciphertext (G018 item 7). Unread, it is refused from a blocked
  // sender, or one in no group with us; once read, the group it names must be one of those (below).
  if (SenderBlocked(envelope.sender_contact_id)) {
    outcome.decision = IngestDecision::HardReject;
    return outcome;
  }
  const std::vector<std::string> shared = membership_.GroupsSharedWith(envelope.sender_contact_id, local_account_id);
  if (shared.empty()) {
    outcome.decision = IngestDecision::HardReject;
    return outcome;
  }
  // Another device's copy in the shared mailbox (M013); our own account's siblings do not write yet (M021 d3).
  if (WhoseCopy(envelope, local_keys_) == CopyTo::Sibling || envelope.sender_contact_id == local_account_id) {
    outcome.decision = IngestDecision::SilentDiscard;
    return outcome;
  }
  const std::string numbering = CopyNumbering(envelope);

  DirectChatTarget inbound_target;
  inbound_target.peer_identity_kind = ContactIdKindToString(mesh::ContactIdKind::Account);
  inbound_target.peer_identity_value = envelope.sender_contact_id;
  inbound_target.channel = ThreadChannel::E2ePublic;

  auto verified = sender_.Verify(envelope, inbound_target);
  if (!verified) {
    outcome.decision = IngestDecision::HardReject;
    MarkReceiveFailure(outcome, envelope.sender_contact_id, ReceiveFailure::SignatureCheckFailed,
                       verified.error().message);
    return outcome;
  }
  if (!*verified) {
    outcome.decision = IngestDecision::HardReject;
    MarkReceiveFailure(outcome, envelope.sender_contact_id, ReceiveFailure::BadSignature,
                       "Group envelope signature did not verify");
    return outcome;
  }
  outcome.sender_verified = true;

  auto kem_private = CopyKemPrivateKey(envelope, local_keys_);
  if (!kem_private) {
    outcome.decision = IngestDecision::HardReject;
    MarkReceiveFailure(outcome, envelope.sender_contact_id, ReceiveFailure::MissingKey, kem_private.error().message);
    return outcome;
  }

  const PeerSessionKey pair_key = CopyTargetKey(envelope, inbound_target, CryptoChannel::E2ePublic);
  AutoKeyRead read;
  auto decrypted = GroupE2ePayloadCodec::DecryptForLocalMember(envelope, local_account_id, pair_key, psk_store_,
                                                               *kem_private, &read);
  // A newer copy or blob version, after a good verify (T3): the group the stream id shows (a hint, unsigned, but
  // only a group both share) gets the "update to view" row, so the member's seq there is consumed.
  const std::optional<std::string> newer_in_group =
      !decrypted && AppError::IsNewerFormat(decrypted.error())
          ? InboundMembership::GroupOfStream(envelope, shared, local_account_id)
          : std::nullopt;
  if (!decrypted && !newer_in_group) {
    outcome.decision = IngestDecision::HardReject;
    std::optional<std::string> tid; // the chat to tell, when the stream id shows which group (a hint, unsigned)
    if (auto group_id = InboundMembership::GroupOfStream(envelope, shared, local_account_id)) {
      if (auto existing = store_.FindGroupThread(*group_id); existing && *existing) {
        tid = (**existing).id;
      }
    }
    MarkReceiveFailure(
        outcome, envelope.sender_contact_id,
        AppError::IsNewerFormat(decrypted.error()) ? ReceiveFailure::NeedsUpdate : ReceiveFailure::DecryptFailed,
        decrypted.error().message, tid);
    return outcome;
  }
  const std::string group_id = decrypted ? std::move(decrypted->group_id) : *newer_in_group;
  // Right after reading it: both ends must be on this device's roster for the group it names — us (after leave /
  // dismiss / removal peers may still fan out), and the sender (a member, not blocked: checked above).
  if (std::find(shared.begin(), shared.end(), group_id) == shared.end()) {
    outcome.decision = IngestDecision::HardReject;
    return outcome;
  }
  ThreadMessage message;
  if (decrypted) {
    membership_.NoteCopyState(group_id, decrypted->state, envelope.sender_contact_id, outcome); // G018 item 5
    // G013: while our check of a restored group goes unanswered, a member's message shows it is online.
    if (auto metadata = group_roster_.LoadMetadata(group_id);
        metadata && *metadata && (*metadata)->sync_state == GroupSyncState::Checking &&
        util::NowUnixMs() - (*metadata)->sync_requested_at >= group_roster_sync::kCheckRetryMs) {
      outcome.restart_roster_check_group_id = group_id;
    }
    message = std::move(decrypted->message);
    // Signed by the member (checked above) and read: what that proves about the pair's session is kept,
    // at the pair's epoch, as for a 1:1 message — so the next copy, without the key_init, is read too (G011).
    if (auto kept = ReconcileE2ePublicSession(psk_store_, pair_key, envelope.session_epoch, read,
                                              envelope.body.e2e.key_init_b64, envelope.timestamp);
        !kept) {
      log().warning << "group: pair session not updated: " << kept.error().message;
    }
  } else {
    message = UnreadablePlaceholder(decrypted.error());
  }
  if (message.content_type == ChatContentType::Unsupported) {
    MarkNeedsUpdate(outcome, envelope.sender_contact_id, UnreadableDetail(message));
  }
  if (controls_ && controls_->OnLane(message)) {
    log().info << "drop control-lane message sent in a group stream message_id=" << envelope.message_id;
    outcome.decision = IngestDecision::SilentDiscard;
    return outcome;
  }

  auto thread = store_.FindGroupThread(group_id);
  if (!thread) {
    outcome.decision = IngestDecision::HardReject;
    MarkReceiveFailure(outcome, envelope.sender_contact_id, ReceiveFailure::ThreadLookupFailed, thread.error().message);
    return outcome;
  }
  if (!*thread) {
    // Expected: dismissed/deleted locally while older group envelopes remain on relay/peers.
    outcome.decision = IngestDecision::HardReject;
    return outcome;
  }
  const std::string resolved_thread_id = (**thread).id;

  auto has_message_id = store_.HasMessageId(resolved_thread_id, envelope.message_id);
  if (!has_message_id) {
    outcome.decision = IngestDecision::HardReject;
    MarkReceiveFailure(outcome, envelope.sender_contact_id, ReceiveFailure::StoreError, has_message_id.error().message,
                       resolved_thread_id);
    return outcome;
  }
  if (*has_message_id) {
    outcome.decision = IngestDecision::BenignDuplicate;
    return outcome;
  }

  PeerSyncState sync_state = DefaultPeerSyncState();
  if (auto loaded = store_.GetPeerSyncState(resolved_thread_id, envelope.session_epoch, numbering)) {
    sync_state = *loaded;
  }

  IngestClassifierInput classifier_input;
  classifier_input.sender_seq = envelope.sender_seq;
  classifier_input.session_epoch = envelope.session_epoch;
  classifier_input.message_id = envelope.message_id;
  classifier_input.sync_state = sync_state;
  classifier_input.chat_target_epoch = envelope.session_epoch;
  classifier_input.strict_mode = false;
  classifier_input.authorized_older_backfill = authorized_older_backfill;
  classifier_input.has_message_id = false;
  classifier_input.existing_message_id_at_seq = FindMessageIdAtSeq(
      resolved_thread_id, envelope.session_epoch, envelope.sender_contact_id, envelope.sender_seq, numbering);

  auto& replay_window =
      ReplayWindowFor(resolved_thread_id, envelope.session_epoch, envelope.sender_contact_id + "/" + numbering);
  const IngestClassifierResult classified = E2eIngestClassifier::Classify(classifier_input, replay_window);
  outcome.decision = classified.decision;
  if (classified.decision == IngestDecision::SilentDiscard || classified.decision == IngestDecision::BenignDuplicate) {
    return outcome;
  }
  if (classified.decision == IngestDecision::SoftCompromised || classified.decision == IngestDecision::HardReject) {
    // Compromised/reject from seq checks — silent here (banner / gap UX elsewhere).
    return outcome;
  }
  if (!classified.persist_message) {
    return outcome;
  }

  ThreadMessage persisted = message;
  persisted.id = envelope.message_id;
  persisted.thread_id = resolved_thread_id;
  persisted.sender_contact_id = envelope.sender_contact_id;
  persisted.timestamp = envelope.timestamp;
  persisted.delivery = MessageDelivery::Relayed;
  persisted.relay_visible = true;
  persisted.transport = transport;
  persisted.sender_seq = envelope.sender_seq;
  persisted.session_epoch = envelope.session_epoch;
  persisted.sender_device = RowDevice(numbering);

  if (auto membership = membership_.Apply(persisted, envelope.sender_contact_id, &outcome); !membership) {
    outcome.decision = IngestDecision::HardReject;
    MarkReceiveFailure(outcome, envelope.sender_contact_id, InboundMembership::FailureOf(membership.error()),
                       membership.error().message, resolved_thread_id);
    ConsumeRefusedSeq(resolved_thread_id, envelope, numbering, classified);
    return outcome;
  }

  MaybeSuppressInboxChrome(outcome, persisted); // a family's quiet line (a group call summary)
  TombstoneIfRetractedBeforeArrival(persisted, outcome);
  const std::optional<WaitingEdits> waiting_edits = PrepareEdits(persisted, outcome);
  if (auto cap = RejectIfAnnotationCapExceeded(store_, persisted); !cap) {
    outcome.decision = IngestDecision::HardReject;
    MarkReceiveFailure(outcome, envelope.sender_contact_id, ReceiveFailure::ReactionRejected, cap.error().message,
                       resolved_thread_id);
    ConsumeRefusedSeq(resolved_thread_id, envelope, numbering, classified);
    return outcome;
  }

  if (!store_.AppendMessage(persisted)) {
    outcome.decision = IngestDecision::HardReject;
    return outcome;
  }
  (void)store_.SetPeerSyncState(resolved_thread_id, envelope.session_epoch, classified.sync_state, numbering);
  outcome.persisted = true;
  outcome.persisted_message = persisted;
  outcome.thread_changed = true;
  outcome.thread_id = resolved_thread_id;
  SettleEdits(persisted.thread_id, waiting_edits);
  ApplyInboundRetract(persisted, outcome);
  ApplyInboundEdit(persisted, outcome);
  return outcome;
}

namespace {

/** `annotation` withdraws `target`: a retract, aimed at it, from the target's own sender. */
bool IsRetractOf(const ThreadMessage& annotation, const ThreadMessage& target) {
  if (annotation.content_type != ChatContentType::Annotation || annotation.target_message_id != target.id ||
      annotation.sender_contact_id != target.sender_contact_id) {
    return false;
  }
  auto fields = ChatPayloadCodec::DecodeAnnotationJson(annotation.payload_json);
  return fields && fields->annotation_type == kAnnotationTypeRetract;
}

} // namespace

void RelayReceivePipeline::ApplyInboundRetract(const ThreadMessage& persisted, RelayReceiveOutcome& outcome) {
  if (persisted.content_type != ChatContentType::Annotation || !persisted.target_message_id) {
    return;
  }
  auto fields = ChatPayloadCodec::DecodeAnnotationJson(persisted.payload_json);
  if (!fields || fields->annotation_type != kAnnotationTypeRetract) {
    return;
  }
  outcome.deleted_by_sender = true;
  outcome.suppress_inbox_chrome = true;
  if (*persisted.target_message_id == persisted.id) {
    // History placeholder for a message its sender deleted (ChatHistoryResponder): it fills the seq, and
    // shows as "This message was deleted".
    (void)store_.DeleteMessageContent(persisted.thread_id, persisted.id);
    (void)BlankEditRowsFor(store_, persisted.thread_id, persisted.id, {}, cancel_pending_send_);
    return;
  }
  auto found = store_.GetMessage(persisted.thread_id, *persisted.target_message_id);
  if (!found || !found->has_value()) {
    return; // target not here yet: the stored retract tombstones it on arrival
  }
  const ThreadMessage target = **found;
  if (target.content_type == ChatContentType::Deleted || target.content_type == ChatContentType::Annotation ||
      target.content_type == ChatContentType::System) {
    return; // only a message can be withdrawn, not a reaction or a system line
  }
  if (!IsRetractOf(persisted, target)) {
    log().warning << "retract ignored: not from the message's sender";
    return;
  }
  auto deleted = store_.DeleteMessageContent(persisted.thread_id, target.id);
  if (deleted && *deleted) {
    // No edited words outlive the message; an edit of ours still queued is not sent (our delete, from another device).
    (void)BlankEditRowsFor(store_, persisted.thread_id, target.id, {}, cancel_pending_send_);
  }
  if (deleted && *deleted && on_message_retracted_) {
    on_message_retracted_(persisted.thread_id, target);
  }
}

std::optional<RelayReceivePipeline::WaitingEdits> RelayReceivePipeline::PrepareEdits(ThreadMessage& persisted,
                                                                                     RelayReceiveOutcome& outcome) {
  if (persisted.content_type == ChatContentType::Annotation) {
    if (!IsEditAnnotation(persisted) || !persisted.target_message_id) {
      return std::nullopt;
    }
    outcome.suppress_inbox_chrome = true; // an edit is no news: no unread count, preview or notice
    if (EditTextOf(persisted).value_or("").empty()) {
      return std::nullopt; // blanked already (a superseded edit served by history)
    }
    auto found = store_.GetMessage(persisted.thread_id, *persisted.target_message_id);
    if (!found || !found->has_value()) {
      return std::nullopt; // its message is not here yet: judged when it arrives
    }
    if (const EditRefusal refusal = CheckEdit(persisted, **found); refusal != EditRefusal::None) {
      log().info << "edit ignored: " << EditRefusalName(refusal);
      persisted = BlankedEdit(std::move(persisted)); // kept for its id and seq; the words are not stored
    }
    return std::nullopt;
  }
  if (persisted.content_type == ChatContentType::System) {
    return std::nullopt; // never a target; checked often (calls), so not even counted
  }
  auto count = store_.CountAnnotationsForTarget(persisted.thread_id, persisted.id); // cheap, no decrypt
  if (!count || *count == 0) {
    return std::nullopt;
  }
  auto annotations = store_.GetAnnotationsForTarget(persisted.thread_id, persisted.id);
  if (!annotations) {
    return std::nullopt;
  }
  // An edit can overtake its message: judged now against it, each one; the newest that passes is applied.
  const std::optional<ThreadMessage> newest =
      persisted.content_type == ChatContentType::Deleted ? std::nullopt : NewestPassingEdit(*annotations, persisted);
  if (newest) {
    persisted = WithEdit(std::move(persisted), *newest);
  }
  return WaitingEdits{.rows = std::move(*annotations), .applied_id = newest ? newest->id : std::string()};
}

void RelayReceivePipeline::SettleEdits(const std::string& thread_id, const std::optional<WaitingEdits>& waiting) {
  if (waiting) {
    // Every other edit row read by PrepareEdits goes blank (the one full read of them, once per message).
    (void)BlankEditRows(store_, thread_id, waiting->rows, waiting->applied_id, cancel_pending_send_);
  }
}

void RelayReceivePipeline::ApplyInboundEdit(const ThreadMessage& persisted, RelayReceiveOutcome& outcome) {
  if (!IsEditAnnotation(persisted) || !persisted.target_message_id) {
    return;
  }
  outcome.suppress_inbox_chrome = true;
  if (EditTextOf(persisted).value_or("").empty()) {
    return;
  }
  auto found = store_.GetMessage(persisted.thread_id, *persisted.target_message_id);
  if (!found || !found->has_value()) {
    return; // waits for its message (PrepareEdits applies it then)
  }
  const ThreadMessage target = **found;
  if (const EditRefusal refusal = CheckEdit(persisted, target); refusal != EditRefusal::None) {
    log().info << "edit ignored: " << EditRefusalName(refusal);
    ThreadMessage blank = BlankedEdit(persisted);
    (void)store_.UpdateMessage(blank);
    return;
  }
  ThreadMessage edited = WithEdit(target, persisted);
  edited.thread_id = persisted.thread_id;
  auto updated = store_.UpdateMessage(edited);
  if (!updated || !*updated) {
    log().warning << "edit not applied: the message row was not updated";
    (void)store_.UpdateMessage(BlankedEdit(persisted)); // only the applied edit row keeps its words
    return;
  }
  // Only the edit the message carried had words left: blanking it is all (no read of every edit row).
  (void)BlankReplacedEdit(store_, persisted.thread_id, target, persisted.id, cancel_pending_send_);
  if (on_message_edited_) {
    on_message_edited_(persisted.thread_id, target, edited);
  }
}

void RelayReceivePipeline::TombstoneIfRetractedBeforeArrival(ThreadMessage& persisted, RelayReceiveOutcome& outcome) {
  if (persisted.content_type == ChatContentType::Annotation || persisted.content_type == ChatContentType::System ||
      persisted.content_type == ChatContentType::Deleted) {
    return;
  }
  auto count = store_.CountAnnotationsForTarget(persisted.thread_id, persisted.id); // cheap, no decrypt
  if (!count || *count == 0) {
    return;
  }
  auto annotations = store_.GetAnnotationsForTarget(persisted.thread_id, persisted.id);
  if (!annotations) {
    return;
  }
  for (const ThreadMessage& annotation : *annotations) {
    if (IsRetractOf(annotation, persisted)) {
      persisted.content_type = ChatContentType::Deleted;
      persisted.text.clear();
      persisted.payload_json.clear();
      persisted.content_rml.reset();
      outcome.deleted_by_sender = true;
      outcome.suppress_inbox_chrome = true;
      return;
    }
  }
}

} // namespace pbr
