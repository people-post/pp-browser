#include "lib/messaging/RelayReceivePipeline.h"

#include "lib/messaging/SentCopy.h"

#include "lib/delivery/DeliveryNotice.h"

#include <cstdlib>
#include <sstream>

#include "lib/delivery/AutoKeyEstablishment.h"
#include "common/chat/ChatPayloadTypes.h"
#include "lib/delivery/E2ePublicSessionLogic.h"
#include "lib/delivery/E2eRelayPayloadCodec.h"
#include "lib/delivery/EnvelopeSigner.h"
#include "lib/delivery/InboundCopy.h"
#include "common/chat/MessagingJson.h"
#include "core/people/types/ShortPersonId.h"
#include "common/chat/MessagingLimits.h"

#include "core/base/Diag.h"
#include "common/Logger.h"
#include "common/Utilities.h"
#include "lib/delivery/IControlLaneSeenStore.h"
#include "common/ValueJson.h"
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

namespace {

using thread_receive::IsEnvelopeFromPeer;
using thread_receive::MarkNeedsUpdate;
using thread_receive::TakeRowNotes;
using thread_receive::UnreadableDetail;
using thread_receive::UnreadablePlaceholder;

} // namespace

RelayReceivePipeline::RelayReceivePipeline(IThreadStore& store, AccountCardLookup account_cards,
                                           IPeerSessionStore& psk_store, LocalKeys local_keys,
                                           IGroupRosterStore& group_roster, GroupInviteGate* invite_gate)
    : store_(store),
      sender_(std::move(account_cards)),
      psk_store_(psk_store),
      local_keys_(std::move(local_keys)),
      group_roster_(group_roster),
      row_steps_(store),
      threads_(store, sender_, psk_store, local_keys_, group_roster, row_steps_, group_copies_, invite_gate) {
  redirectLogger("RelayReceivePipeline");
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
        group_id = InboundMembership::GroupOfStream(
                       received, threads_.Membership().GroupsSharedWith(received.sender_contact_id, local_account_id),
                       local_account_id)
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
    threads_.ProcessGroup(*selected, local_account_id, authorized_older_backfill, transport, outcome);
  } else if (selected->route.kind == kRelayRouteControl) {
    outcome = ProcessControlEnvelope(*selected, local_account_id);
  } else {
    threads_.ProcessDirect(*selected, local_account_id, authorized_older_backfill, transport, outcome);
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
  const int64_t mono_ms = util::MonotonicNowMs();
  std::vector<HeldControlEnvelope> held;
  ControlLaneHoldDrops drops;
  {
    std::lock_guard lock(control_hold_mutex_);
    held = control_hold_.Take(sender, mono_ms, &drops);
  }
  if (drops.expired > 0) {
    log().info << "control lane: " << drops.expired << " held message(s) waited past " << kControlLaneHoldMaxMs
               << " ms for a card and were dropped";
  }
  std::vector<HeldControlReplay> replayed;
  replayed.reserve(held.size());
  for (HeldControlEnvelope& entry : held) {
    log().info << "control lane: checking again message_id=" << entry.envelope.message_id << " sender=" << sender
               << " held_ms=" << (mono_ms - entry.since.mono_ms);
    RelayReceiveOutcome outcome = ProcessControlEnvelope(entry.envelope, local_account_id, entry.since);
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
                                                                 const std::optional<ControlHoldStart> held_since) {
  // Checked again after a wait for the sender's card: the wait counts in its age (ControlLaneHold).
  std::optional<RelayEnvelope> aged;
  if (held_since) {
    aged = AgedByHold(received, *held_since, util::MonotonicNowMs());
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
    outcome.sender_verified = CheckControlSender(received, inbound_target, held_since, outcome);
    outcome.from_sibling = outcome.sender_verified;
    outcome.decision = IngestDecision::SilentDiscard;
    if (outcome.sender_verified) {
      ApplySiblingNotice(envelope, local_account_id, inbound_target, outcome);
    }
    return outcome;
  }
  if (!CheckControlSender(received, inbound_target, held_since, outcome)) {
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
  const auto family = threads_.SystemControls() ? threads_.SystemControls()->Find(message) : std::nullopt;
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
  if (auto applied = threads_.ApplyInboundControl(message, envelope, &outcome); !applied) {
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
                                              const std::optional<ControlHoldStart> held_since,
                                              RelayReceiveOutcome& outcome) {
  const SenderSignatureCheck check = sender_.Check(envelope, target);
  if (check.result == SenderSignatureCheck::Result::Verified) {
    return true;
  }
  // Only a want of the card waits for it (#555): it is asked for (SetOnUnknownSenderDevice), and the message is
  // checked again once a card is kept. A signature that does not verify will not verify later.
  const bool wants_card = check.result == SenderSignatureCheck::Result::NoCard ||
                          check.result == SenderSignatureCheck::Result::DeviceNotOnCard;
  outcome.held_for_card = wants_card && HoldForCard(envelope, held_since);
  ReportUnverifiedControl(envelope, check, outcome.held_for_card);
  return false;
}

bool RelayReceivePipeline::HoldForCard(const RelayEnvelope& envelope,
                                       const std::optional<ControlHoldStart> held_since) {
  // A first hold starts now, on both clocks: the wait is timed on the monotonic one (ControlHoldStart).
  const int64_t mono_ms = util::MonotonicNowMs();
  const ControlHoldStart since = held_since.value_or(ControlHoldStart{.mono_ms = mono_ms, .at_ms = util::NowUnixMs()});
  ControlLaneHoldDrops drops;
  bool held = false;
  {
    std::lock_guard lock(control_hold_mutex_);
    held = control_hold_.Hold(envelope.sender_contact_id, envelope, since, mono_ms, &drops);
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
  const auto family = threads_.SystemControls() ? threads_.SystemControls()->Find(message) : std::nullopt;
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
  if (auto applied = threads_.ApplyInboundControl(message, envelope, &outcome); applied) {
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
  IInboundRowSteps::Pass row_pass;
  const Roe<void> row_ready = row_steps_.BeforeAppend(message, row_pass);
  TakeRowNotes(row_pass, outcome);
  if (!row_ready) {
    return;
  }
  auto stored = store_.AppendMessage(message);
  if (!stored) {
    log().warning << "sibling's sent copy not stored: " << stored.error().message;
    return;
  }
  row_steps_.AfterAppend(*stored, row_pass); // our delete for everyone or our edit, made on another device
  TakeRowNotes(row_pass, outcome);
  outcome.decision = IngestDecision::AcceptControl;
  outcome.persisted = true;
  outcome.thread_id = thread_id;
  outcome.persisted_message = *stored;
  outcome.suppress_inbox_chrome = true; // what we sent ourselves: no unread count, no notice
  outcome.sibling_copy = true;
}

std::optional<RelayReceivePipeline::NewerTarget> RelayReceivePipeline::NewerEnvelopeTarget(
    const RelayEnvelope& envelope, const std::string& local_account_id) {
  NewerTarget target;
  if (envelope.route.kind == kRelayRouteGroup) {
    const auto group_id = InboundMembership::GroupOfStream(
        envelope, threads_.Membership().GroupsSharedWith(envelope.sender_contact_id, local_account_id),
        local_account_id);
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
  if (target->epoch && *target->epoch == envelope.session_epoch && envelope.sender_seq > 0) {
    const std::unique_lock<std::mutex> turn = threads_.Timeline().Turn();
    threads_.Timeline().CloseNewerSeq({.thread_id = target->thread_id,
                                       .session_epoch = envelope.session_epoch,
                                       .sender_seq = envelope.sender_seq,
                                       .message_id = envelope.message_id,
                                       .sender = envelope.sender_contact_id,
                                       .seq_owner = target->seq_owner,
                                       .numbering = numbering});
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

} // namespace pbr
