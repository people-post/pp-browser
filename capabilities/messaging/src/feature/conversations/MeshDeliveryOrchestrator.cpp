#include "lib/people/ContactTypes.h"
#include "lib/people/ContactIdentity.h"
#include "lib/people/CardKeys.h"
#include "lib/delivery/LocalKeysFromIdentity.h"
#include "feature/conversations/GroupMembershipWorkflow.h"
#include "domain/attachments/AttachmentFetchWorkflow.h"
#include "domain/attachments/AmpChatBlobTransport.h"
#include "feature/conversations/AmpChatHistoryTransport.h"
#include "domain/delivery/AmpDirectChatTransport.h"
#include "domain/delivery/DeliveryRowMark.h"
#include "feature/conversations/MeshDeliveryOrchestrator.h"
#include "feature/conversations/QueuedResend.h"
#include "feature/conversations/StrangerHold.h"
#include "lib/messaging/EditMessage.h"

#include "common/Localized.h"

#include "common/Diag.h"
#include "lib/delivery/TextSpans.h"
#include "lib/messaging/MentionAlert.h"
#include "lib/messaging/GroupRosterSync.h"
#include "lib/delivery/PublicPskLockCoordinator.h"

#include "foundation/crypto/CryptoTypes.h"
#include "foundation/crypto/CryptoUtil.h"
#include "common/Utilities.h"
#include "lib/delivery/DirectChatTargetFromContact.h"
#include "lib/people/PeerDisplayLabel.h"
#include "lib/pricing/InitiationBillingCodec.h"
#include "lib/pricing/InitiationPricing.h"
#include "lib/pricing/PricingTypes.h"
#include "lib/people/MeshHopPolicy.h"
#include "mesh/reachability/AmpObservedAddrs.h"
#include "mesh/reachability/Reachability.h"
#include "lib/delivery/ChatPayloadCodec.h"
#include "common/chat/ChatPayloadTypes.h"
#include "common/thread/E2eIntegrityUtil.h"
#include "lib/delivery/E2eRelayPayloadCodec.h"
#include "lib/delivery/E2ePublicSessionLogic.h"
#include "lib/messaging/GroupE2ePayloadCodec.h"
#include "lib/messaging/IGroupRosterStore.h"
#include "lib/delivery/ControlLaneEnvelope.h"
#include "lib/delivery/EnvelopeSigner.h"
#include "common/chat/MessagingJson.h"
#include "common/directory/DirectoryJson.h"
#include "lib/delivery/ReactionTypes.h"
#include "lib/delivery/PskRotateCodec.h"
#include "lib/delivery/OutboundMessage.h"
#include "lib/delivery/SendRelayOptions.h"
#include "common/chat/MessagingLimits.h"
#include "common/EmojiKey.h"
#include "common/chat/RelayStreamKey.h"
#include "lib/delivery/RelayWirePayload.h"
#include "common/thread/SyncStateTypes.h"
#include "mesh/host/MeshPorts.h"
#include "lib/people/ContactIdentity.h"
#include "foundation/runtime/AppLifecycle.h"
#include "common/runtime/AppRuntime.h"
#include "common/Logger.h"
#include "common/CivilTime.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <ctime>
#include <iomanip>
#include <mutex>
#include <optional>
#include <sstream>

#include "common/ValueJson.h"
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {
namespace {

/** Mark a message whose send could not even start as failed; returns the error to pass up. */
Error FailOutbound(IThreadStore& store, ThreadMessage& message, Error error) {
  message.delivery = MessageDelivery::Failed;
  (void)store.UpdateMessage(message);
  return error;
}

} // namespace

namespace {

DirectChatTarget InboundTargetFromEnvelope(const RelayEnvelope& envelope) {
  DirectChatTarget target;
  target.peer_identity_kind = ContactIdKindToString(mesh::ContactIdKind::Account);
  target.peer_identity_value = envelope.sender_contact_id;
  target.channel = envelope.route.channel;
  return target;
}

} // namespace

MeshDeliveryOrchestrator::MeshDeliveryOrchestrator(
    IThreadStore& store, ContactsStore& contacts, IdentityStore& identity, std::shared_ptr<IRelayClient> relay,
    InboxController& inbox, AccountKeyResolver& account_keys, IPeerSessionStore& psk_store,
    IGroupRosterStore& group_roster, GroupInviteGate* invite_gate, mesh::IChatPeerLinks* amp_links,
    std::function<void()> amp_io_pump, std::function<void(std::function<void()>)> amp_worker_post,
    std::function<void(std::function<void()>)> amp_post_io,
    std::function<void(std::chrono::milliseconds, std::function<void()>)> amp_post_after)
    : store_(store),
      contacts_(contacts),
      identity_(identity),
      relay_(std::move(relay)),
      inbox_(inbox),
      account_keys_(account_keys),
      psk_store_(psk_store),
      group_roster_(group_roster),
      transports_(store, identity, account_keys.Signing(), psk_store),
      outbox_([this]() { return transports_.DirectChat(); }),
      epoch_coordinator_(store),
      psk_coordinator_(store, psk_store),
      public_lock_(store, psk_store),
      session_keys_(psk_store, account_keys.Kem()),
      own_cards_(identity, account_keys),
      card_service_(identity, own_cards_, account_keys, contacts),
      control_lane_(
          identity, own_cards_, account_keys, session_keys_, [this]() { return transports_.DirectChat(); }, outbox_),
      relay_grants_(identity, account_keys, control_lane_),
      recipient_relays_(account_keys,
                        [this](const std::string& peer_id, const std::string& account_id,
                               std::function<void(Roe<PeerCardRecord>)> done) {
                          card_service_.Fetch(peer_id, account_id, std::move(done));
                        }),
      inboxes_(InboxPorts()) {
  redirectLogger("MeshDeliveryOrchestrator");
  WireCardHooks();
  WireReceivePipeline(invite_gate);
  WireOutbox();
  // Blob + chat/history: Amp single entry ([A020] / D10). May also AttachAmpTransports later.
  if (amp_links) {
    AttachAmpTransports(amp_links, std::move(amp_io_pump), std::move(amp_worker_post), std::move(amp_post_io),
                        std::move(amp_post_after));
  } else {
    log().warning << "direct chat/history/blob unavailable (Amp required)";
  }
  chat_sync_ =
      std::make_unique<ChatSyncWorkflow>(store_, identity_, relay_, *receive_pipeline_, inbox_, transports_.History());
  chat_sync_->SetOnMessagesChanged([this]() {
    if (on_messages_changed_) {
      AppRuntime::PostUI([this]() { on_messages_changed_(); });
    }
  });
}

void MeshDeliveryOrchestrator::WireCardHooks() {
  // A contact added by QR is written to its locator's relay until its card is kept (multi-relay R4).
  recipient_relays_.SetStartingRelays([this](const std::string& account_id) {
    auto contact = contacts_.FindByIdentity(account_id, mesh::ContactIdKind::Account);
    return contact && *contact ? ContactRelays(**contact, std::nullopt).origins : std::vector<std::string>{};
  });
  relay_grants_.SetOnGrantReceived([this](const std::string& grantor) { OnGrantReceived(grantor); });
  // Our device list changed here (a device linked in, a sibling's newer list, the nickname): our other devices
  // hear, through our own mailbox (M022).
  own_cards_.SetOnChanged([this](const AccountCard& card) {
    log().info << "own account card now lists " << card.devices.size() << " device(s)";
    AppRuntime::PostWorkerNormal([this]() { NotifySiblings(); });
    std::function<void(const AccountCard&)> changed;
    {
      std::lock_guard lock(own_hooks_mu_);
      changed = on_own_card_changed_;
    }
    if (changed) {
      changed(card);
    }
  });
}

void MeshDeliveryOrchestrator::WireReceivePipeline(GroupInviteGate* invite_gate) {
  receive_pipeline_ = std::make_unique<RelayReceivePipeline>(
      store_,
      [this](const std::string& account_id) -> std::optional<AccountCard> {
        auto kept = account_keys_.Kept(account_id);
        if (!kept || !kept->has_value()) {
          return std::nullopt;
        }
        return (*kept)->newest_card;
      },
      psk_store_, LocalKeysFromIdentity(identity_), group_roster_, invite_gate);
  receive_pipeline_->SetContactTrust(&contacts_);
  // A session opener's newer card that verified it: the sender's devices are answerable from now on. Our own
  // account's (a sibling's notice) is our device list (M021).
  receive_pipeline_->SetOnSenderCard([this](const AccountCard& card) {
    auto identity = identity_.Get();
    if (identity && card.keys.account_id == identity->account_id) {
      if (auto learned = own_cards_.Learn(card, util::NowUnixMs()); !learned) {
        log().warning << "a sibling's card not taken: " << learned.error().message;
      }
      return;
    }
    if (auto kept = account_keys_.AddAccountCard(card, util::NowUnixMs(), "envelope"); !kept) {
      log().warning << "sender's account card not kept: " << kept.error().message;
      return;
    }
    // G018: a change held for want of this card may count now.
    if (groups_) {
      AppRuntime::PostWorkerNormal([this, account = card.keys.account_id]() {
        if (groups_) {
          groups_->RecheckChangesBy(account);
        }
      });
    }
  });
  // M021 d6: a sender whose list is newer than ours (a device taken out): ask its device for the card.
  receive_pipeline_->SetOnSenderCardVersion(
      [this](const std::string& account, const std::string& device, const int64_t issued_at) {
        auto own = identity_.Get();
        if (own && account == own->account_id) {
          return; // our own list arrives by the device_list notice
        }
        AskForNewerCard(account, device, issued_at, CardAskGate::Source::Verified);
      });
  // A card in a newer card_version than ours (U2): the sender needs a newer app here, and asking its device again
  // would only bring the same card back — no asks for a while (CardAskGate::NoteUnreadable), before the one below.
  receive_pipeline_->SetOnUnreadableSenderCard([this](const std::string& account) {
    {
      std::lock_guard lock(card_asks_mutex_);
      card_ask_gate_.NoteUnreadable(account, util::NowUnixMs());
    }
    NotePeerNeedsUpdate(account, "account card of a newer card_version");
  });
  // An envelope we could not check (no card for its device; lane messages carry the card only when the peer may
  // lack it): ask that device. Unverified, so its hint counts for nothing and the asks are rate-limited (CardAskGate).
  receive_pipeline_->SetOnUnknownSenderDevice(
      [this](const std::string& account, const std::string& device, const int64_t issued_at) {
        auto own = identity_.Get();
        if (own && account == own->account_id) {
          return; // our own list arrives by the device_list notice
        }
        AskForNewerCard(account, device, issued_at, CardAskGate::Source::Unverified);
      });
  receive_pipeline_->SetAccountCardFloor(
      [this](const std::string& account_id) { return account_keys_.CardFloor(account_id); });
  receive_pipeline_->SetOnRosterMember([this](const GroupMembershipCodec::MemberJoinedEntry& member) {
    if (member.card) {
      if (auto kept =
              account_keys_.AddCarriedCard(*member.card, util::NowUnixMs(), "group_roster", member.member_identity);
          !kept) {
        log().warning << "roster card not kept: " << kept.error().message;
      } else {
        ReplayHeldControl(member.member_identity); // its lane messages that waited for a card (#555)
      }
    }
  });
  // A peer withdrew a message we hold: its bytes, summary and preview follow (the pipeline wiped the row).
  receive_pipeline_->SetOnMessageRetracted([this](const std::string& thread_id, const ThreadMessage& original) {
    inbox_.AfterMessageDeleted(thread_id, original);
  });
  // Our other device deleted or edited again a message whose edit is still queued here: that edit is not sent.
  receive_pipeline_->SetCancelPendingSend([this](const std::string& message_id) { outbox_.Cancel(message_id); });
  // A peer (or another of our devices) edited a message we hold: its preview, mention marker and summary follow.
  receive_pipeline_->SetOnMessageEdited(
      [this](const std::string& thread_id, const ThreadMessage& before, const ThreadMessage& after) {
        inbox_.AfterMessageEdited(thread_id, before, after);
      });
}

void MeshDeliveryOrchestrator::WireOutbox() {
  transports_.SetInboundHandler([this](RelayEnvelope envelope, std::string from_peer_id) {
    HandleDirectInbound(std::move(envelope), from_peer_id);
  });
  // Chat reaches an account over a live link to one of the devices its card lists.
  transports_.SetDevicesOf([this](const std::string& key) { return card_service_.DevicesOf(key); });
  outbox_.SetRelayClient(relay_.get()); // until SetRelayClients gives the sender (stable for the hub's life)
  // On the worker that finished the send: the row is marked before the UI hears of it.
  outbox_.SetOnOutcome([this](const DeliveryOutcome& outcome) {
    if (!outcome.ok && outcome.retrying) {
      // B236: the outbox tries again (a stranger quota's backoff, a relay that did not answer): the row stays queued,
      // nothing is told yet — only the outbox giving up fails it.
      log().info << "send not through yet message_id=" << outcome.message_id << " (" << outcome.detail
                 << "): it stays queued";
      if (outcome.stranger_quota && outcome.group_member.empty()) {
        NoteStrangerHeld(outcome.thread_id, outcome.message_id);
      }
      return;
    }
    if (!outcome.group_member.empty()) {
      ApplyGroupMemberOutcome(outcome);
    } else {
      ApplySendOutcome(outcome);
    }
    if (outcome.failure == SendFailure::PaymentRequired && !outcome.ok) {
      NotePaymentRequired(outcome.relay_recipient, outcome.initiation_floor);
    }
  });
  outbox_.SetThreadPaused([this](const std::string& thread_id) { return IsThreadCompromised(thread_id); });
}

std::optional<std::string> MeshDeliveryOrchestrator::RelayRecipientFor(const std::string& account_id) {
  // The relay delivers to the Account ID (its inbox, MR001): any account may be sent to; one not registered on our
  // relay is refused there (recipient_not_registered).
  if (!IsAccountIdentityValue(account_id)) {
    return std::nullopt;
  }
  return account_id;
}

void MeshDeliveryOrchestrator::NotePaymentRequired(const std::string& recipient, const int64_t floor) {
  if (!initiation_billing_ || recipient.empty()) {
    return;
  }
  // The relay refused a stranger's send to a recipient that charges (MR005): its price, as P001's charge_required
  // would say it — the chat shows it, and the outbound gate holds sends while no payment can be made.
  // The relay's answer is the authority (it reads the card the recipient registered): when our kept card says another
  // price, or we keep none, the card is fetched again — its devices, then the directories (RecipientRelays).
  log().info << "relay refused a stranger's send: " << recipient << " charges floor=" << floor;
  auto stale_card = initiation_billing_->SetRelayFloor(recipient, floor);
  (void)initiation_billing_->MarkClosed(recipient);
  if (stale_card && *stale_card) {
    AppRuntime::PostWorkerNormal([this, recipient]() {
      (void)recipient_relays_.Refresh(recipient);
      if (on_messages_changed_) {
        AppRuntime::PostUI([this]() { on_messages_changed_(); });
      }
    });
  }
  if (on_messages_changed_) {
    AppRuntime::PostUI([this]() { on_messages_changed_(); });
  }
}

std::optional<Object> MeshDeliveryOrchestrator::OwnCardJson() {
  auto card = own_cards_.Card(util::NowUnixMs());
  if (!card) {
    log().warning << "own account card unavailable: " << card.error().message;
    return std::nullopt;
  }
  return AccountCardToJson(*card);
}

namespace {

/** A system message the receiver takes nothing from but the card its envelope carries. */
ThreadMessage DeviceListNotice() {
  ThreadMessage notice;
  notice.id = util::GenerateUuid();
  notice.content_type = ChatContentType::System;
  notice.text = "Device list";
  notice.payload_json = R"({"control_type":"device_list"})";
  notice.timestamp = util::NowUnixMs();
  return notice;
}

} // namespace

void MeshDeliveryOrchestrator::NotifyContactsOfDevices(const std::vector<std::string>& accounts) {
  std::vector<ControlSend> sends;
  sends.reserve(accounts.size());
  const ThreadMessage notice = DeviceListNotice();
  for (const std::string& account : accounts) {
    sends.push_back(ControlSend{.peer_identity = account, .control = notice, .with_card = true});
  }
  // Background: every contact, nothing live — the critical lane stays for signaling.
  control_lane_.SendToMany(
      std::move(sends),
      [this](std::vector<ControlSendResult> results) {
        size_t told = 0;
        for (const ControlSendResult& result : results) {
          if (result.queued) {
            ++told;
          } else {
            log().info << "device list not sent to " << result.peer_identity << ": " << result.queued.error().message;
          }
        }
        log().info << "device list sent to " << told << " of " << results.size() << " contact(s)";
      },
      WorkerLane::Background);
}

void MeshDeliveryOrchestrator::NudgeSiblings() {
  // The device_list notice alone: nothing about our own devices changed, so no disclosure republish.
  if (auto card = own_cards_.Card(util::NowUnixMs()); !card || card->devices.size() < 2) {
    return;
  }
  if (auto sent = control_lane_.NotifySiblings(DeviceListNotice(), SiblingNotice::DeviceList); !sent) {
    log().info << "siblings not nudged: " << sent.error().message;
  }
}

void MeshDeliveryOrchestrator::MirrorDelivered(const std::string& thread_id, const std::string& message_id) {
  auto thread = store_.GetThread(thread_id);
  auto row = store_.GetMessage(thread_id, message_id);
  if (!thread || !*thread || !row || !*row || (*row)->sender_contact_id != kLocalSelfContactId ||
      (*row)->sender_device) {
    return; // ours, sent from this device (a sibling's copy is not mirrored back)
  }
  ThreadMessage sent = **row;
  sent.thread_id = thread_id;
  if ((*thread)->kind == ThreadKind::Group && (*thread)->group_id) {
    MirrorToSiblings(sent, SentCopyTarget{.group_id = *(*thread)->group_id});
  } else if ((*thread)->kind == ThreadKind::Direct && (*thread)->channel == ThreadChannel::E2ePublic) {
    // Public chats only: a private Secure chat stays on its device (M014).
    MirrorToSiblings(sent, SentCopyTarget{.peer_account = (*thread)->peer_identity_value});
  }
}

void MeshDeliveryOrchestrator::MirrorToSiblings(const ThreadMessage& sent, SentCopyTarget target) {
  if (!sent_copy::Mirrored(sent)) {
    return;
  }
  if (on_mirror_for_test_) {
    on_mirror_for_test_(sent, target);
  }
  AppRuntime::PostWorkerNormal([this, sent, target = std::move(target)]() {
    if (auto card = own_cards_.Card(util::NowUnixMs()); !card || card->devices.size() < 2) {
      return; // no other device, or signed out
    }
    auto notice = sent_copy::BuildNotice(sent, target);
    if (!notice) {
      log().warning << "sent copy not built message_id=" << sent.id << ": " << notice.error().message;
      return;
    }
    if (auto copied = control_lane_.NotifySiblings(*notice, SiblingNotice::SentCopy); !copied) {
      log().info << "sent copy not sent message_id=" << sent.id << ": " << copied.error().message;
    }
  });
}

Roe<void> MeshDeliveryOrchestrator::NotifyOwnDevices(const ThreadMessage& control) {
  if (auto card = own_cards_.Card(util::NowUnixMs()); !card || card->devices.size() < 2) {
    return {};
  }
  return control_lane_.NotifySiblings(control, SiblingNotice::Signal);
}

GroupCardLookup MeshDeliveryOrchestrator::GroupChangeCards() {
  return [this](const std::string& account) -> std::optional<AccountCard> {
    if (auto kept = account_keys_.Kept(account); kept && kept->has_value() && (*kept)->newest_card) {
      return (*kept)->newest_card;
    }
    if (auto own = identity_.Get(); own && own->account_id == account) {
      if (auto card = own_cards_.Card(util::NowUnixMs())) {
        return std::move(*card);
      }
    }
    return std::nullopt;
  };
}

void MeshDeliveryOrchestrator::AskForNewerCard(const std::string& account, const std::string& device,
                                               const int64_t issued_at, const CardAskGate::Source source) {
  {
    std::lock_guard lock(card_asks_mutex_);
    if (!card_ask_gate_.Allow(account, issued_at, source, util::NowUnixMs())) {
      return; // asked lately (or too many unverified asks just now)
    }
  }
  AppRuntime::PostWorkerNormal([this, account, device]() {
    auto notice = card_ask::BuildNotice(device);
    if (!notice) {
      return;
    }
    // Through the relay: a direct link may be refused by the peer's privacy gate (not a contact of theirs). With
    // our card: the device answering may not know ours either.
    if (auto asked = control_lane_.Send(account, *notice, false, true); !asked) {
      log().info << "newer card not asked of " << account << ": " << asked.error().message;
      return;
    }
    log().info << "newer card asked of " << account << " device=" << device;
  });
}

void MeshDeliveryOrchestrator::ShowCardTo(const std::string& account) {
  if (account.empty() || own_cards_.SignedOut()) {
    return;
  }
  {
    std::lock_guard lock(card_asks_mutex_);
    const int64_t now = util::NowUnixMs();
    auto [it, fresh] = cards_shown_.try_emplace(account, now);
    if (!fresh && now - it->second < kShowCardGapMs) {
      return;
    }
    it->second = now;
  }
  AppRuntime::PostWorkerNormal([this, account]() {
    if (auto sent = control_lane_.Send(account, DeviceListNotice(), false, true); !sent) {
      log().info << "card not shown to " << account << ": " << sent.error().message;
      return;
    }
    log().info << "card shown to " << account << " (its lane message had no copy this device could read)";
  });
}

void MeshDeliveryOrchestrator::AnswerCardAsk(const std::string& to_device, const std::string& asker_account) {
  auto self = own_cards_.DevicePeerId();
  if (!self || *self != to_device) {
    return; // the device named answers (its siblings hold the same list)
  }
  if (auto sent = control_lane_.Send(asker_account, DeviceListNotice(), false, true); !sent) {
    log().info << "card not sent to " << asker_account << ": " << sent.error().message;
    return;
  }
  log().info << "card sent to " << asker_account << " (it asked for the newer list)";
}

void MeshDeliveryOrchestrator::NoteMissingCopy(const RelayReceiveOutcome::MissingCopy& missing) {
  {
    std::lock_guard lock(asked_copies_mutex_);
    if (asked_copies_.size() > 1000) {
      asked_copies_.clear();
    }
    if (!asked_copies_.insert(missing.message_id).second) {
      return;
    }
  }
  AppRuntime::ScheduleCoordinatorOneShot(std::chrono::milliseconds(kMissingCopyWaitMs), [this, missing]() {
    AppRuntime::PostWorkerNormal([this, missing]() {
      // Arrived another way meanwhile (a copy over a link, or the sender learned of us): nothing to ask.
      Roe<std::optional<Thread>> thread = std::optional<Thread>{};
      if (!missing.group_id.empty()) {
        thread = store_.FindGroupThread(missing.group_id);
      } else {
        thread = store_.FindDirectThread(DirectChatTarget{.peer_identity_kind = "account",
                                                          .peer_identity_value = missing.sender_account,
                                                          .channel = ThreadChannel::E2ePublic});
      }
      if (thread && *thread) {
        if (auto seen = store_.HasMessageId((*thread)->id, missing.message_id); seen && *seen) {
          return;
        }
      }
      auto self = own_cards_.DevicePeerId();
      if (!self) {
        return;
      }
      auto notice = copy_ask::BuildNotice(CopyAsk{.message_id = missing.message_id,
                                                  .group_id = missing.group_id,
                                                  .to_device = missing.sender_device,
                                                  .from_device = *self});
      if (!notice) {
        return;
      }
      // With our card: the asker's device may be one the sender does not know yet (that is why it missed a copy).
      if (auto asked = control_lane_.Send(missing.sender_account, *notice, false, true); !asked) {
        log().info << "copy not asked for message_id=" << missing.message_id << ": " << asked.error().message;
        return;
      }
      log().info << "copy asked for message_id=" << missing.message_id << " from " << missing.sender_device;
    });
  });
}

void MeshDeliveryOrchestrator::AnswerCopyAsk(const CopyAsk& ask, const std::string& asker_account) {
  auto self = own_cards_.DevicePeerId();
  if (!self || *self != ask.to_device) {
    return; // another device of ours sent it (each holds its own sessions)
  }
  Roe<std::optional<Thread>> thread = std::optional<Thread>{};
  if (!ask.group_id.empty()) {
    thread = store_.FindGroupThread(ask.group_id);
  } else {
    thread = store_.FindDirectThread(DirectChatTarget{
        .peer_identity_kind = "account", .peer_identity_value = asker_account, .channel = ThreadChannel::E2ePublic});
  }
  if (!thread || !*thread) {
    return;
  }
  auto found = store_.GetMessage((*thread)->id, ask.message_id);
  if (!found || !*found) {
    return;
  }
  const ThreadMessage& message = **found;
  // Ours, sent from this device (not a sibling's copy), and chat content.
  if (message.sender_contact_id != kLocalSelfContactId || message.sender_device ||
      message.content_type == ChatContentType::System || message.content_type == ChatContentType::Deleted) {
    return;
  }
  if (!ask.group_id.empty()) {
    auto member = group_roster_.IsMember(ask.group_id, asker_account);
    if (!member || !*member) {
      return; // not one of the group's: no copy of its messages
    }
  }
  // The asking device as the asker's account card lists it (the ask carried the card: just learned).
  std::optional<AccountCardDevice> device;
  for (const AccountCardDevice& listed : PeerDevices(asker_account)) {
    if (listed.peer_id == ask.from_device) {
      device = listed;
    }
  }
  if (!device) {
    log().info << "copy ask from a device not on " << asker_account << "'s card: " << ask.from_device;
    return;
  }
  auto sent = ask.group_id.empty() ? ResendDirectCopy(**thread, message, asker_account, *device)
                                   : ResendGroupCopy(**thread, message, asker_account, *device);
  if (!sent) {
    log().warning << "copy not resent message_id=" << ask.message_id << ": " << sent.error().message;
    return;
  }
  log().info << "copy resent message_id=" << ask.message_id << " to " << device->peer_id;
}

Roe<void> MeshDeliveryOrchestrator::ResendDirectCopy(const Thread& thread, const ThreadMessage& message,
                                                     const std::string& asker, const AccountCardDevice& device) {
  auto identity = identity_.Get();
  if (!identity) {
    return identity.error();
  }
  auto sender = OwnSender(*identity);
  if (!sender) {
    return sender.error();
  }
  auto device_kem = RawKemPublicKey(device.kem_public_key_b64, "the device KEM key");
  if (!device_kem) {
    return device_kem.error();
  }
  const SendRelayOptions options = copy_ask::ResendOptions(message);
  const PeerSessionKey pair = GroupE2ePayloadCodec::PairTargetKey(asker, device.peer_id);
  auto copy = SealPairCopy(message, identity->account_id, options, psk_store_, pair, *device_kem);
  if (!copy) {
    return copy.error();
  }
  const std::optional<std::string> relay_recipient = RelayRecipientFor(asker);
  RelayEnvelope envelope = BuildDirectEnvelope(message, options, *sender, thread.channel, asker,
                                               {DeviceCopy(device.peer_id, std::move(*copy))}, NextRelayOrderKey());
  if (auto signed_ok = SignEnvelope(envelope); !signed_ok) {
    return signed_ok.error();
  }
  const bool linked = LinkedTo(device.peer_id);
  outbox_.Send(DeliveryRequest{.envelope = std::move(envelope),
                               .thread_id = thread.id,
                               .message_id = message.id,
                               .amp_peer_key = linked ? device.peer_id : std::string(),
                               .relay_recipient = relay_recipient,
                               .amp_fallback_key = asker,
                               .copy_device = device.peer_id});
  return {};
}

Roe<void> MeshDeliveryOrchestrator::ResendGroupCopy(const Thread& thread, const ThreadMessage& message,
                                                    const std::string& asker, const AccountCardDevice& device) {
  if (!thread.group_id) {
    return Error("Not a group thread");
  }
  const std::string& group_id = *thread.group_id;
  auto identity = identity_.Get();
  if (!identity) {
    return identity.error();
  }
  auto sender = OwnSender(*identity);
  if (!sender) {
    return sender.error();
  }
  GroupMemberTarget target;
  target.member_identity = asker;
  target.target_key = GroupE2ePayloadCodec::PairTargetKey(asker, device.peer_id);
  auto pair = psk_store_.Load(target.target_key);
  target.session_epoch = pair && pair->has_value() ? (*pair)->session_epoch : 1;
  auto seq = group_roster_.AllocateMemberSeq(group_id, asker, target.session_epoch, device.peer_id);
  if (!seq) {
    return seq.error();
  }
  target.sender_seq = *seq;
  std::optional<std::vector<uint8_t>> rich_plaintext;
  if (message.content_type != ChatContentType::Text || !text_spans::FromPayloadJson(message.payload_json).empty()) {
    auto plaintext = ChatPayloadCodec::EncodeToRow(message);
    if (!plaintext) {
      return plaintext.error();
    }
    rich_plaintext = std::move(*plaintext);
  }
  auto resolve_kem = [this](const PeerSessionKey& key) { return PeerKemPublicKey(key); };
  auto encrypted = GroupE2ePayloadCodec::EncryptForMembers(
      message.text, group_id, identity->account_id, message.id, message.timestamp, {target}, psk_store_, resolve_kem,
      rich_plaintext, group_roster_sync::CopyState(group_roster_, group_id));
  if (!encrypted) {
    return encrypted.error();
  }
  if (encrypted->copies.empty() || !encrypted->copies.front()) {
    return Error("No copy could be sealed");
  }
  RelayCopy copy;
  copy.recipient_device = device.peer_id;
  copy.session_epoch = target.session_epoch;
  copy.sender_seq = target.sender_seq;
  copy.key_init_b64 = encrypted->copies.front()->key_init_b64;
  copy.payload_b64 = encrypted->copies.front()->payload_b64;
  RelayEnvelope envelope = BuildGroupMemberEnvelope(message, copy_ask::ResendOptions(message), *sender, group_id, asker,
                                                    {std::move(copy)}, NextRelayOrderKey());
  if (auto signed_ok = SignEnvelope(envelope); !signed_ok) {
    return signed_ok.error();
  }
  outbox_.Send(DeliveryRequest{.envelope = std::move(envelope),
                               .thread_id = thread.id,
                               .message_id = message.id,
                               .amp_peer_key = LinkedTo(device.peer_id) ? device.peer_id : std::string(),
                               .relay_recipient = RelayRecipientFor(asker),
                               .amp_fallback_key = asker,
                               .group_member = asker});
  return {};
}

void MeshDeliveryOrchestrator::NotifySiblings() {
  if (auto card = own_cards_.Card(util::NowUnixMs())) {
    siblings_told_card_at_.store(card->issued_at);
  }
  if (auto sent = control_lane_.NotifySiblings(DeviceListNotice(), SiblingNotice::DeviceList); !sent) {
    log().info << "siblings not told of the device list: " << sent.error().message;
  }
  if (on_own_devices_changed_) {
    on_own_devices_changed_();
  }
}

bool MeshDeliveryOrchestrator::LinkedTo(const std::string& peer_id) const {
  IDirectMessageClient* chat = transports_.DirectChat();
  return chat && chat->IsPeerConnected(peer_id);
}

Roe<EnvelopeSender> MeshDeliveryOrchestrator::OwnSender(const LocalIdentity& identity) {
  if (own_cards_.SignedOut()) {
    return SignedOutSendError(); // M021 d4: the account's newest list leaves this device out
  }
  auto device = own_cards_.DevicePeerId();
  if (!device) {
    return device.error();
  }
  return EnvelopeSender{.account_id = identity.account_id, .device = *device, .card = OwnCardJson()};
}

std::vector<AccountCardDevice> MeshDeliveryOrchestrator::PeerDevices(const std::string& account_id) {
  auto kept = account_keys_.Kept(account_id);
  if (!kept || !kept->has_value() || !(*kept)->newest_card) {
    return {};
  }
  return (*kept)->newest_card->devices;
}

Roe<void> MeshDeliveryOrchestrator::SignEnvelope(RelayEnvelope& envelope) {
  return EnvelopeSigner::Sign(envelope,
                              [this](const std::vector<uint8_t>& bytes) { return identity_.SignDeviceBytes(bytes); });
}

void MeshDeliveryOrchestrator::RegisterPeerKeysFromDirectory(const mesh::DirectoryHit& hit) {
  if (auto kept = account_keys_.AddDirectoryHit(hit); !kept) {
    log().warning << "Directory entry's keys not kept: " << kept.error().message;
  }
}

void MeshDeliveryOrchestrator::SetRelayClients(RelayClients clients) {
  {
    std::lock_guard lock(relay_mu_);
    relay_ = clients.preferred;
  }
  outbox_.SetRelayClient(clients.sender ? clients.sender : clients.preferred.get());
  inboxes_.SetInboxes(std::move(clients.inboxes), profile_data_dir_);
  if (chat_sync_) {
    // The same workflow (its hooks and its attachment downloads stay); a sync in flight keeps the relay it asked.
    chat_sync_->SetHistoryRelay(clients.history ? std::move(clients.history) : std::move(clients.preferred));
  }
  TailSyncActiveE2eThread();
}

std::shared_ptr<IRelayClient> MeshDeliveryOrchestrator::PreferredRelay() const {
  std::lock_guard lock(relay_mu_);
  return relay_;
}

void MeshDeliveryOrchestrator::SetOnInboxPolled(std::function<void(const std::string& origin, bool ok)> polled) {
  std::lock_guard lock(own_hooks_mu_);
  on_inbox_polled_ = std::move(polled);
}

void MeshDeliveryOrchestrator::SetOnOwnCardChanged(std::function<void(const AccountCard& card)> changed) {
  std::lock_guard lock(own_hooks_mu_);
  on_own_card_changed_ = std::move(changed);
}

void MeshDeliveryOrchestrator::SetInboxReady(std::function<bool(const std::string& origin)> ready) {
  std::lock_guard lock(inbox_ready_mu_);
  inbox_ready_ = std::move(ready);
}

bool MeshDeliveryOrchestrator::InboxReady(const std::string& origin) const {
  std::lock_guard lock(inbox_ready_mu_);
  return !inbox_ready_ || inbox_ready_(origin);
}

void MeshDeliveryOrchestrator::SetInboxMailbox(
    std::function<std::string(const std::string& origin, bool preferred)> mailbox) {
  std::lock_guard lock(inbox_ready_mu_);
  inbox_mailbox_ = std::move(mailbox);
}

std::string MeshDeliveryOrchestrator::InboxMailbox(const std::string& origin, const bool preferred) const {
  std::lock_guard lock(inbox_ready_mu_);
  return inbox_mailbox_ ? inbox_mailbox_(origin, preferred) : std::string();
}

void MeshDeliveryOrchestrator::SetInitiationBillingStore(InitiationBillingStore* store) {
  initiation_billing_ = store;
}

void MeshDeliveryOrchestrator::SetSystemControls(const SystemControlRegistry* controls) {
  controls_ = controls;
  if (receive_pipeline_) {
    receive_pipeline_->SetSystemControls(controls_);
  }
}

void MeshDeliveryOrchestrator::SetGroupMembership(GroupMembershipWorkflow* groups) {
  groups_ = groups;
}

void MeshDeliveryOrchestrator::SetProfileDataDir(std::string profile_data_dir) {
  profile_data_dir_ = std::move(profile_data_dir);
  transports_.SetProfileDataDir(profile_data_dir_);
  inboxes_.SetInboxes(inboxes_.Inboxes(), profile_data_dir_); // the cursors live in the profile
}

void MeshDeliveryOrchestrator::SetContent(std::shared_ptr<CasStore> content) {
  transports_.SetContent(std::move(content));
}

void MeshDeliveryOrchestrator::SetControlLaneSeen(IControlLaneSeenStore* seen) {
  control_lane_seen_ = seen;
  if (receive_pipeline_) {
    receive_pipeline_->SetControlLaneSeen(control_lane_seen_);
  }
}

IChatBlobPeerClient* MeshDeliveryOrchestrator::PeerBlobClient() const {
  return transports_.BlobClient();
}

IChatBlobPeerService* MeshDeliveryOrchestrator::PeerBlobService() const {
  return transports_.BlobService();
}

void MeshDeliveryOrchestrator::RegisterPeerDirectEndpoint(const std::string& peer_account_id,
                                                          const std::string& multiaddr) {
  transports_.RegisterEndpoint(peer_account_id, multiaddr);
}

void MeshDeliveryOrchestrator::RegisterPeerDirectEndpoints(const std::string& peer_account_id,
                                                           const std::vector<std::string>& multiaddrs) {
  transports_.RegisterEndpoints(peer_account_id, multiaddrs);
}

void MeshDeliveryOrchestrator::RegisterContactDirectEndpoints(const Contact& contact) {
  transports_.RegisterContactEndpoints(contact);
}

void MeshDeliveryOrchestrator::SetRelayGrantStore(IRelayGrantStore* store) {
  relay_grants_.SetStore(store);
}

void MeshDeliveryOrchestrator::GrantCallPeers(std::vector<std::string> accounts) {
  if (accounts.empty()) {
    return;
  }
  // Signing and the lane sends block: not on the calls loop.
  AppRuntime::PostWorkerNormal([this, accounts = std::move(accounts)]() { relay_grants_.GrantCallPeers(accounts); });
}

void MeshDeliveryOrchestrator::NoteVerifiedSender(const RelayEnvelope& envelope, const bool sender_verified) {
  // A verified envelope: its sender is online now — a grant of ours it has not confirmed goes again, one of its we
  // lack is asked for (MR005).
  if (sender_verified) {
    relay_grants_.NoteHeardFrom(envelope.sender_contact_id);
  }
}

namespace {

/** What an applied membership message leaves this device to do (the pipeline decides; the workflow sends). */
void FollowUpMembershipAfterIngest(GroupMembershipWorkflow* groups, const RelayReceiveOutcome& outcome) {
  if (!groups) {
    return;
  }
  if (outcome.publish_member_joined_group_id && outcome.publish_member_joined_member_identity) {
    (void)groups->PublishMemberJoined(*outcome.publish_member_joined_group_id,
                                      *outcome.publish_member_joined_member_identity,
                                      outcome.publish_member_joined_epoch, outcome.publish_member_joined_invite_nonce);
  }
  if (outcome.admit_group_id) {
    // G019: we invited as a member or admin — our device signs the add and sends it.
    (void)groups->AdmitInvitee(*outcome.admit_group_id, outcome.admit_invite_nonce, outcome.admit_member);
  }
  if (outcome.fold_group_id) {
    groups->ScheduleFold(*outcome.fold_group_id); // G018 item 4: debounced, a burst of changes folds once
  }
  if (outcome.catch_up_group_id) {
    (void)groups->StartCatchUp(*outcome.catch_up_group_id, outcome.catch_up_ask);
  }
  if (outcome.refuse_invite_group_id) {
    (void)groups->RefuseInvite(*outcome.refuse_invite_group_id, outcome.refuse_invite_nonce,
                               outcome.refuse_invite_member, outcome.refuse_invite_reason);
  }
  if (outcome.took_ownership_group_id) {
    (void)groups->SignAndSendRoster(*outcome.took_ownership_group_id, outcome.took_ownership_transfer);
  }
  if (outcome.restart_roster_check_group_id) {
    (void)groups->StartRosterCheck(*outcome.restart_roster_check_group_id);
  }
  // G016: an invite to a group that was dissolved is void; its card in the DM says so instead of offering Accept.
  for (const auto& [inviter, nonce] : outcome.voided_invite_cards) {
    (void)groups->ResolveInviteCard(inviter, nonce, InviteStatus::Expired, "This group was dissolved");
  }
  // A newer invite from the same person to the same group replaced these.
  for (const auto& [inviter, nonce] : outcome.superseded_invite_cards) {
    (void)groups->ResolveInviteCard(inviter, nonce, InviteStatus::Expired, "Replaced by a newer invitation");
  }
}

} // namespace

void MeshDeliveryOrchestrator::ReplayHeldControl(const std::string& account) {
  if (account.empty() || !receive_pipeline_->HoldsControlFrom(account)) {
    return;
  }
  // Off the ingest that found the card (its envelope is still being read): signaling, so the critical lane.
  AppRuntime::PostWorkerCritical([this, account]() {
    auto identity = identity_.Get();
    if (!identity) {
      return;
    }
    for (const auto& replayed : receive_pipeline_->ReplayHeldControl(account, identity->account_id)) {
      const RelayReceiveOutcome& outcome = replayed.outcome;
      NoteVerifiedSender(replayed.envelope, outcome.sender_verified);
      FollowUpMembershipAfterIngest(groups_, outcome);
      if (outcome.from_sibling && on_sibling_notice_) {
        on_sibling_notice_();
      }
      MaybeSurfaceReceiveFailure(outcome);
      if (outcome.show_card_to) {
        ShowCardTo(*outcome.show_card_to);
      }
    }
  });
}

bool MeshDeliveryOrchestrator::PeerNeedsNewerApp(const std::string& account) const {
  std::lock_guard lock(receive_failure_mutex_);
  return peer_update_marks_.Marked(account);
}

void MeshDeliveryOrchestrator::NotePeerNeedsUpdate(const std::string& account, const std::string& detail) {
  auto own = identity_.Get();
  const bool own_device = own && account == own->account_id;
  bool tell = false;
  {
    std::lock_guard lock(receive_failure_mutex_);
    tell = peer_update_marks_.Note(account, util::NowUnixMs());
  }
  log().info << "needs a newer app: sender=" << account << " detail=" << detail << (tell ? " (told)" : "");
  if (!tell) {
    return;
  }
  DiagLine("chat.receive_failed")
      .Add("reason", ReceiveFailureWord(ReceiveFailure::NeedsUpdate))
      .Ref("sender", account)
      .Emit();
  DeliveryNotice notice;
  notice.kind = DeliveryNotice::Kind::ReceiveFailed;
  notice.receive = ReceiveFailure::NeedsUpdate;
  notice.peer = own_device ? std::string() : account; // none: "another device" (ours)
  notice.detail = detail;
  if (on_delivery_notice_) {
    AppRuntime::PostUI([this, notice]() {
      if (on_delivery_notice_) {
        on_delivery_notice_(notice);
      }
    });
  }
  if (on_messages_changed_) {
    AppRuntime::PostUI([this]() { on_messages_changed_(); }); // the chat header's line
  }
}

void MeshDeliveryOrchestrator::MaybeSurfaceReceiveFailure(const RelayReceiveOutcome& outcome) {
  if (!outcome.receive_failure) {
    return;
  }
  if (*outcome.receive_failure == ReceiveFailure::NeedsUpdate) {
    // Its own notice (one per sender a day, no line: the "update to view" row is the line).
    NotePeerNeedsUpdate(outcome.receive_failure_sender.value_or(""), outcome.receive_failure_detail);
    return;
  }
  DeliveryNotice notice;
  notice.kind = DeliveryNotice::Kind::ReceiveFailed;
  notice.receive = *outcome.receive_failure;
  notice.peer = outcome.receive_failure_sender.value_or("");
  notice.family = outcome.receive_failure_family;
  notice.detail = outcome.receive_failure_detail;
  log().warning << "Inbound receive failure sender=" << notice.peer << " reason=" << ReceiveFailureWire(notice.receive)
                << " family=" << notice.family << " detail=" << notice.detail;
  DiagLine("chat.receive_failed").Add("reason", ReceiveFailureWord(notice.receive)).Ref("sender", notice.peer).Emit();

  // One toast/system line per sender+reason within the cooldown — old relay backlog must not flood UI.
  const std::string rate_key = notice.peer + "|" + ReceiveFailureWire(notice.receive) + "|" + notice.family;
  const int64_t now_ms = util::NowUnixMs();
  {
    std::lock_guard lock(receive_failure_mutex_);
    const auto it = receive_failure_last_ms_.find(rate_key);
    if (it != receive_failure_last_ms_.end() && now_ms - it->second < kReceiveFailureNoticeCooldownMs) {
      return;
    }
    receive_failure_last_ms_[rate_key] = now_ms;
    if (receive_failure_last_ms_.size() > 64) {
      // Drop stale entries so the map cannot grow without bound.
      for (auto iter = receive_failure_last_ms_.begin(); iter != receive_failure_last_ms_.end();) {
        if (now_ms - iter->second >= kReceiveFailureNoticeCooldownMs) {
          iter = receive_failure_last_ms_.erase(iter);
        } else {
          ++iter;
        }
      }
    }
  }

  if (outcome.receive_failure_thread_id && !outcome.receive_failure_thread_id->empty()) {
    ThreadMessage local;
    local.id = util::GenerateUuid();
    local.thread_id = *outcome.receive_failure_thread_id;
    local.sender_contact_id = kLocalSelfContactId;
    local.content_type = ChatContentType::System;
    // No stored words: the transcript words the line from its payload, in the reader's language.
    Object detail;
    detail.set("sender", notice.peer);
    detail.set("reason", ReceiveFailureWire(notice.receive));
    detail.set("family", notice.family);
    detail.set("detail", notice.detail);
    Object payload;
    payload.set("control_type", "receive_failure");
    payload.set("detail", DumpJson(detail));
    local.payload_json = DumpJson(payload);
    local.timestamp = now_ms;
    local.delivery = MessageDelivery::Local;
    local.relay_visible = false;
    local.generation = "local";
    if (store_.AppendMessage(local)) {
      inbox_.OnInboundMessagePersisted(*outcome.receive_failure_thread_id, std::nullopt,
                                       AppLifecycle::IsUserAttentive());
      notice.thread_id = *outcome.receive_failure_thread_id; // the line is stored: the presenter adds no toast
    }
  }

  if (on_delivery_notice_) {
    AppRuntime::PostUI([this, notice]() {
      if (on_delivery_notice_) {
        on_delivery_notice_(notice);
      }
    });
  }
  if (on_messages_changed_) {
    AppRuntime::PostUI([this]() { on_messages_changed_(); });
  }
}

void MeshDeliveryOrchestrator::HandleDirectInbound(RelayEnvelope envelope, const std::string& from_peer_id) {
  auto identity = identity_.Get();
  if (!identity || RemovedHere(envelope, identity->account_id)) {
    return;
  }
  const RelayReceiveOutcome outcome =
      receive_pipeline_->ProcessEnvelope(envelope, identity->account_id, false, MessageTransport::Direct);
  NoteVerifiedSender(envelope, outcome.sender_verified);
  NoteMessageActivity(outcome.thread_id, from_peer_id);
  // A verified message over a link with a device its account's card does not list yet: ask that device
  // for the card (it proves the device is the account's; the envelope signature alone does not).
  if (outcome.sender_verified) {
    card_service_.NoteDevice(envelope.sender_contact_id, from_peer_id);
  }
  FollowUpMembershipAfterIngest(groups_, outcome);
  MaybeSurfaceReceiveFailure(outcome);
  if (outcome.show_card_to) {
    ShowCardTo(*outcome.show_card_to);
  }
  if (outcome.replay_held_from) {
    ReplayHeldControl(*outcome.replay_held_from);
  }
  if (outcome.decision == IngestDecision::AcceptGap) {
    auto thread = store_.FindDirectThread(InboundTargetFromEnvelope(envelope));
    if (thread && *thread) {
      MaybeRepairGap((*thread)->id, envelope);
    }
  }
  if (auto notice = NoticeGroupDissolved(outcome); notice && on_background_unread_) {
    AppRuntime::PostUI([this, notice = std::move(*notice)]() mutable {
      if (on_background_unread_) {
        on_background_unread_(std::move(notice.title), std::move(notice.body), std::move(notice.thread_id),
                              notice.mentions_us);
      }
    });
  }
  if (outcome.persisted && !outcome.thread_id.empty() && !outcome.deleted_by_sender && outcome.suppress_inbox_chrome) {
    // As from the relay (PollInbox): control bookkeeping bumps no unread count and raises no notice.
    if (outcome.sibling_copy) {
      MaybeEnqueueAttachmentDownload(outcome);
    }
  } else if (outcome.persisted && !outcome.thread_id.empty() && !outcome.deleted_by_sender) {
    std::optional<std::string> preview;
    if (outcome.persisted_message) {
      preview = outcome.persisted_message->text;
    }
    if (outcome.suppress_inbox_chrome) {
      // As on the relay path: apply side effects only, no unread count, preview or notice.
      if (outcome.sibling_copy) {
        MaybeEnqueueAttachmentDownload(outcome);
      }
      // Except an event about this account, which the GROUP thread shows as news.
      if (auto notice = NoteEventAboutUs(outcome); notice && on_background_unread_) {
        AppRuntime::PostUI([this, notice = std::move(*notice)]() mutable {
          if (on_background_unread_) {
            on_background_unread_(std::move(notice.title), std::move(notice.body), std::move(notice.thread_id), false);
          }
        });
      }
    } else {
      inbox_.OnInboundMessagePersisted(outcome.thread_id, preview, AppLifecycle::IsUserAttentive());
      AppRuntime::PostUI([this, ids = NoteInbound(envelope.message_id, outcome), thread_id = outcome.thread_id]() {
        if (on_inbound_message_) {
          for (const auto& id : ids) {
            on_inbound_message_(id, thread_id);
          }
        }
      });
      MaybeEnqueueAttachmentDownload(outcome);
      NoteMention(outcome, identity->account_id);
      // Over a link, as from the relay: the user away gets a notice (a mention alerts in a muted group, G015).
      if (auto notice = BackgroundNoticeFor(outcome, identity->account_id); notice && on_background_unread_) {
        AppRuntime::PostUI([this, notice = std::move(*notice)]() mutable {
          if (on_background_unread_) {
            on_background_unread_(std::move(notice.title), std::move(notice.body), std::move(notice.thread_id),
                                  notice.mentions_us);
          }
        });
      }
    }
  }
  if (outcome.persisted || outcome.thread_changed) {
    if (on_messages_changed_) {
      AppRuntime::PostUI([this]() { on_messages_changed_(); });
    }
  }
}

bool MeshDeliveryOrchestrator::AmpReaches(const std::string& peer_key) const {
  IDirectMessageClient* chat = transports_.DirectChat();
  return chat && chat->IsPeerReachable(peer_key);
}

void MeshDeliveryOrchestrator::TickMesh() {
  // Amp mesh pump is MeshHost::Tick via ConversationsHub; no PeerSessionManager. Peers quiet past
  // kRecentPeerWarmMs lose their warm mark.
  transports_.TickWarmth();
}

void MeshDeliveryOrchestrator::WarmPeerForThread(const std::string& thread_id) {
  if (!transports_.Attached()) {
    return;
  }
  auto thread = store_.GetThread(thread_id);
  if (!thread || !*thread || (*thread)->kind != ThreadKind::Direct) {
    return;
  }
  const std::string peer = (*thread)->peer_identity_value;
  if (peer.empty()) {
    return;
  }
  WarmPeerByKey(peer);
}

void MeshDeliveryOrchestrator::WarmPeerByKey(const std::string& peer_key) {
  transports_.WarmByKey(peer_key);
}

void MeshDeliveryOrchestrator::NoteMessageActivity(const std::string& thread_id, const std::string& device_peer_id) {
  // The mark sits on whichever key warmed it: the thread's peer (chat) or the device's PeerId (a call).
  transports_.NotePeerActivity(device_peer_id);
  if (thread_id.empty()) {
    return;
  }
  if (auto thread = store_.GetThread(thread_id); thread && *thread && (*thread)->kind == ThreadKind::Direct) {
    transports_.NotePeerActivity((*thread)->peer_identity_value);
  }
}

Roe<ByteVector> MeshDeliveryOrchestrator::PeerKemPublicKey(const PeerSessionKey& key) const {
  if (key.peer_device.empty()) {
    return session_keys_.PeerKemPublicKey(key); // the account's (an account copy)
  }
  // The device's own, as the peer's newest kept card lists it (M021).
  auto kept = account_keys_.Kept(key.peer_identity_value);
  if (!kept || !kept->has_value() || !(*kept)->newest_card) {
    return Error("No account card for the peer");
  }
  const AccountCardDevice* device = FindCardDevice(*(*kept)->newest_card, key.peer_device);
  if (!device) {
    return Error("The peer's card does not list that device");
  }
  return RawKemPublicKey(device->kem_public_key_b64, "the device KEM key");
}

Roe<void> MeshDeliveryOrchestrator::SendControl(const std::string& peer_identity, const ThreadMessage& control,
                                                const bool urgent, const bool with_card) {
  // M021 d4 (#777): a device the account's newest list leaves out does not speak for it, on the lane as in a chat.
  // Every caller here (calls, group invite-link and membership / roster controls) speaks for the account; the card,
  // copy and device-list asks a signed-out device still needs go to control_lane_ directly, not through here.
  if (own_cards_.SignedOut()) {
    return SignedOutSendError();
  }
  return control_lane_.Send(peer_identity, control, urgent, with_card);
}

void MeshDeliveryOrchestrator::SendControlToMany(std::vector<ControlSend> sends, ControlSendsDone done,
                                                 const WorkerLane lane) {
  if (own_cards_.SignedOut()) { // as SendControl: each caller is told, nothing is sealed or queued
    std::vector<ControlSendResult> results;
    results.reserve(sends.size());
    for (const ControlSend& send : sends) {
      results.push_back(ControlSendResult{.peer_identity = send.peer_identity, .queued = SignedOutSendError()});
    }
    if (done) {
      done(std::move(results));
    }
    return;
  }
  control_lane_.SendToMany(std::move(sends), std::move(done), lane);
}

ThreadPeerLinkView MeshDeliveryOrchestrator::GetThreadPeerLink(const std::string& thread_id) const {
  ThreadPeerLinkView view;
  auto thread = store_.GetThread(thread_id);
  if (!thread || !*thread || (*thread)->kind != ThreadKind::Direct) {
    return view;
  }
  const std::string& peer = (*thread)->peer_identity_value;
  // The relay delivers to the peer's Account ID (MR001).
  view.relay_available = PreferredRelay() != nullptr && IsAccountIdentityValue(peer);
  mesh::IChatPeerLinks* links = transports_.Links();
  if (peer.empty() || !links) {
    view.path_kind = view.relay_available && !peer.empty() ? ThreadPeerPathKind::ViaRelay : ThreadPeerPathKind::Failed;
    return view;
  }
  // The UI's read (the chat header every 400 ms, each new message, the call screen) never waits for the io lock, which
  // the pump holds for a whole turn (#816): the snapshot the lane read last, and a refresh posted for the next look.
  // Without a lane (no Amp: tests, the relay-only stack) the links are read in place, as before.
  mesh::MeshPeerLinkSnapshot snap;
  const bool refreshing = transports_.PostToLinks([cache = peer_link_cache_, peer](mesh::IChatPeerLinks& lane_links) {
    mesh::MeshPeerLinkSnapshot fresh = lane_links.GetLinkSnapshot(peer);
    std::lock_guard lock(cache->mu);
    cache->by_peer[peer] = std::move(fresh);
  });
  if (refreshing) {
    std::lock_guard lock(peer_link_cache_->mu);
    if (auto it = peer_link_cache_->by_peer.find(peer); it != peer_link_cache_->by_peer.end()) {
      snap = it->second; // none yet: "no link" until the lane's first read, the next look (one poll at most)
    }
  } else {
    snap = links->GetLinkSnapshot(peer);
  }
  view.phase = snap.phase;
  view.has_direct_endpoint = snap.has_endpoint;
  view.carrier_backed = snap.carrier_backed;
  view.backoff_seconds = static_cast<int>((snap.backoff_remaining.count() + 999) / 1000);
  view.detail = snap.detail;
  switch (snap.phase) {
    case mesh::MeshPeerLinkPhase::Connected:
      view.path_kind = snap.carrier_backed ? ThreadPeerPathKind::ViaHop : ThreadPeerPathKind::Direct;
      break;
    case mesh::MeshPeerLinkPhase::Dialing:
    case mesh::MeshPeerLinkPhase::Handshaking:
      view.path_kind = ThreadPeerPathKind::Connecting; // includes a punch burst: never a settled badge
      break;
    case mesh::MeshPeerLinkPhase::Backoff:
      view.path_kind = ThreadPeerPathKind::Degraded;
      view.show_retry = true;
      break;
    case mesh::MeshPeerLinkPhase::Idle:
      view.path_kind = ThreadPeerPathKind::Ready;
      break;
    case mesh::MeshPeerLinkPhase::Unavailable:
    default:
      view.path_kind = view.relay_available ? ThreadPeerPathKind::ViaRelay : ThreadPeerPathKind::Failed;
      break;
  }
  return view;
}

void MeshDeliveryOrchestrator::RetryPeerDial(const std::string& thread_id) {
  if (!transports_.Attached()) {
    return;
  }
  auto thread = store_.GetThread(thread_id);
  if (!thread || !*thread || (*thread)->kind != ThreadKind::Direct) {
    return;
  }
  const std::string peer = (*thread)->peer_identity_value;
  if (peer.empty()) {
    return;
  }
  WarmPeerByKey(peer);
}

bool MeshDeliveryOrchestrator::IsE2ePrivateThread(const std::string& thread_id) const {
  auto thread = store_.GetThread(thread_id);
  if (!thread || !*thread) {
    return false;
  }
  return (*thread)->kind == ThreadKind::Direct && (*thread)->channel == ThreadChannel::E2e;
}

bool MeshDeliveryOrchestrator::IsThreadCompromised(const std::string& thread_id) const {
  return IsE2ePrivateThread(thread_id) && IsE2eThreadCompromised(store_, thread_id);
}

bool MeshDeliveryOrchestrator::IsPskReadyToSend(const std::string& thread_id) const {
  if (!IsE2ePrivateThread(thread_id)) {
    return true;
  }
  auto status = psk_coordinator_.GetStatus(thread_id);
  return status && status->has_psk && status->verified;
}

std::optional<std::string> MeshDeliveryOrchestrator::LiveExchange() const {
  return controls_ ? controls_->LiveFamily() : std::nullopt;
}

Roe<void> MeshDeliveryOrchestrator::MaybeSendPublicAutoRekey(const std::string& thread_id) {
  if (LiveExchange()) {
    return {};
  }
  auto should = public_lock_.ShouldAutoRekey(thread_id, util::NowUnixMs());
  if (!should) {
    return should.error();
  }
  if (!*should) {
    return {};
  }
  auto sent = SendPublicPskRotate(thread_id, PublicPskRotateKind::Auto);
  if (!sent) {
    log().warning << "Public auto-rekey skipped: " << sent.error().message;
  }
  return {};
}

Roe<ThreadMessage> MeshDeliveryOrchestrator::SendPublicPskRotate(const std::string& thread_id,
                                                                 const PublicPskRotateKind kind) {
  if (const auto live = LiveExchange()) {
    return Error("Finish the " + *live + " first");
  }
  ByteVector peer_account_kem_pk;
  if (kind == PublicPskRotateKind::Lock) {
    auto thread = store_.GetThread(thread_id);
    if (!thread) {
      return thread.error();
    }
    if (!*thread) {
      return Error("Thread not found");
    }
    auto decoded = PeerKemPublicKey(E2eRelayPayloadCodec::ChatTargetFromThread(**thread));
    if (!decoded) {
      return decoded.error();
    }
    peer_account_kem_pk = std::move(*decoded);
  }
  auto plan = kind == PublicPskRotateKind::Lock
                  ? public_lock_.PrepareLock(thread_id, peer_account_kem_pk, util::NowUnixMs())
                  : public_lock_.PrepareAutoRekey(thread_id, util::NowUnixMs());
  if (!plan) {
    return plan.error();
  }
  auto payload = PskRotateCodec::EncodePayloadJson(plan->detail);
  if (!payload) {
    (void)public_lock_.AbortPrepare(*plan);
    return payload.error();
  }
  SendRelayOptions opts;
  opts.content_type = ChatContentType::System;
  opts.payload_json = *payload;
  opts.key_init_b64 = plan->key_init_b64;
  // Stored and sent as English: the chat's preview and a notice's text on both sides. The transcript words the
  // line from its payload (the peer's) or in the UI language (ours: StoredSystemLineText).
  const char* text = kind == PublicPskRotateKind::Lock ? "New messages stay on this device." : "Chat key updated.";
  auto sent = SendUserMessage(thread_id, text, opts);
  if (!sent) {
    (void)public_lock_.AbortPrepare(*plan);
    return sent.error();
  }
  if (auto committed = public_lock_.Commit(*plan, util::NowUnixMs()); !committed) {
    return committed.error();
  }
  PurgeRetryQueueForThread(thread_id);
  return sent;
}

Roe<void> MeshDeliveryOrchestrator::LockPublicThreadToThisDevice(const std::string& thread_id) {
  auto sent = SendPublicPskRotate(thread_id, PublicPskRotateKind::Lock);
  if (!sent) {
    return sent.error();
  }
  return {};
}

Roe<PublicKeyScope> MeshDeliveryOrchestrator::GetPublicKeyScope(const std::string& thread_id) const {
  return public_lock_.GetKeyScope(thread_id);
}

Roe<bool> MeshDeliveryOrchestrator::CanLockPublicToThisDevice(const std::string& thread_id) const {
  if (!support_account_id_.empty()) {
    auto thread = store_.GetThread(thread_id);
    if (thread && *thread && (*thread)->peer_identity_value == support_account_id_) {
      return false;
    }
  }
  return public_lock_.CanLockToThisDevice(thread_id);
}

void MeshDeliveryOrchestrator::SetSupportAccountId(std::string account_id) {
  support_account_id_ = std::move(account_id);
}

void MeshDeliveryOrchestrator::PurgeRetryQueueForThread(const std::string& thread_id) {
  outbox_.PurgeThread(thread_id);
}

Roe<uint32_t> MeshDeliveryOrchestrator::StartNewSecureChat(const std::string& thread_id) {
  if (!IsE2ePrivateThread(thread_id)) {
    return Error("Not a private E2E thread");
  }
  auto new_epoch = epoch_coordinator_.StartNewSecureChat(thread_id);
  if (!new_epoch) {
    return new_epoch.error();
  }
  PurgeRetryQueueForThread(thread_id);
  if (on_messages_changed_) {
    AppRuntime::PostUI([this]() { on_messages_changed_(); });
  }
  return *new_epoch;
}

Roe<void> MeshDeliveryOrchestrator::PauseIntegrityOnly(const std::string& thread_id) {
  if (!IsE2ePrivateThread(thread_id)) {
    return Error("Not a private E2E thread");
  }
  PurgeRetryQueueForThread(thread_id);
  return epoch_coordinator_.PauseOnly(thread_id);
}

Roe<std::string> MeshDeliveryOrchestrator::RotatePskAndExportBundle(const std::string& thread_id) {
  if (!IsE2ePrivateThread(thread_id)) {
    return Error("Not a private E2E thread");
  }
  auto bundle = psk_coordinator_.RotatePskAndExportBundle(thread_id, util::NowUnixMs());
  if (!bundle) {
    return bundle.error();
  }
  PurgeRetryQueueForThread(thread_id);
  if (on_messages_changed_) {
    AppRuntime::PostUI([this]() { on_messages_changed_(); });
  }
  return bundle;
}

Roe<PskSessionStatus> MeshDeliveryOrchestrator::GetPskStatus(const std::string& thread_id) const {
  return psk_coordinator_.GetStatus(thread_id);
}

Roe<PskExportView> MeshDeliveryOrchestrator::EnsurePskGenerated(const std::string& thread_id) {
  return psk_coordinator_.EnsureGenerated(thread_id);
}

Roe<PskExportView> MeshDeliveryOrchestrator::GetPskExportView(const std::string& thread_id) const {
  return psk_coordinator_.GetExportView(thread_id);
}

Roe<std::string> MeshDeliveryOrchestrator::ExportPskBundleJson(const std::string& thread_id) const {
  return psk_coordinator_.ExportBundleJson(thread_id);
}

Roe<void> MeshDeliveryOrchestrator::ImportPskRawBase64(const std::string& thread_id, const std::string& raw_b64) {
  return psk_coordinator_.ImportRawBase64(thread_id, raw_b64);
}

Roe<void> MeshDeliveryOrchestrator::ImportPskBundleJson(const std::string& thread_id, const std::string& bundle_json) {
  return psk_coordinator_.ImportBundleJson(thread_id, bundle_json);
}

Roe<void> MeshDeliveryOrchestrator::MarkPskVerified(const std::string& thread_id) {
  return psk_coordinator_.MarkVerified(thread_id, util::NowUnixMs());
}

void MeshDeliveryOrchestrator::ScrollBackfill(const std::string& thread_id,
                                              std::function<void(Roe<ChatSyncResult>)> on_complete) {
  RunSyncOnIo(
      thread_id,
      [this, thread_id](std::function<void(Roe<ChatSyncResult>)> done) {
        chat_sync_->ScrollBackfillAsync(thread_id, std::move(done));
      },
      std::move(on_complete));
}

void MeshDeliveryOrchestrator::TailSyncActiveE2eThread() {
  const std::string& active_id = inbox_.ActiveThreadId();
  if (active_id.empty() || !IsE2ePrivateThread(active_id)) {
    return;
  }
  MaybeTailSync(active_id);
}

void MeshDeliveryOrchestrator::RunSyncOnIo(const std::string& thread_id,
                                           std::function<void(std::function<void(Roe<ChatSyncResult>)>)> task,
                                           std::function<void(Roe<ChatSyncResult>)> on_complete) {
  if (!chat_sync_ || !IsE2ePrivateThread(thread_id)) {
    if (on_complete) {
      AppRuntime::PostUI([on_complete = std::move(on_complete)]() { on_complete(Error("Sync not available")); });
    }
    return;
  }

  bool expected = false;
  if (!sync_pending_.compare_exchange_strong(expected, true)) {
    if (on_complete) {
      AppRuntime::PostUI([on_complete = std::move(on_complete)]() { on_complete(Error("Sync already in progress")); });
    }
    return;
  }

  AppRuntime::PostWorkerNormal([this, task = std::move(task), on_complete = std::move(on_complete)]() mutable {
    task([this, on_complete = std::move(on_complete)](Roe<ChatSyncResult> result) mutable {
      sync_pending_.store(false, std::memory_order_release);
      if (result && on_messages_changed_) {
        AppRuntime::PostUI([this]() { on_messages_changed_(); });
      }
      if (on_complete) {
        AppRuntime::PostUI([on_complete = std::move(on_complete), result = std::move(result)]() mutable {
          on_complete(std::move(result));
        });
      }
    });
  });
}

void MeshDeliveryOrchestrator::SyncWithPeer(const std::string& thread_id,
                                            std::function<void(Roe<ChatSyncResult>)> on_complete) {
  RunSyncOnIo(
      thread_id,
      [this, thread_id](std::function<void(Roe<ChatSyncResult>)> done) {
        chat_sync_->UserInitiatedSyncAsync(thread_id, std::move(done));
      },
      std::move(on_complete));
}

void MeshDeliveryOrchestrator::RetryGapSync(const std::string& thread_id,
                                            std::function<void(Roe<ChatSyncResult>)> on_complete) {
  RunSyncOnIo(
      thread_id,
      [this, thread_id](std::function<void(Roe<ChatSyncResult>)> done) {
        chat_sync_->RetryGapSyncAsync(thread_id, std::move(done));
      },
      std::move(on_complete));
}

TrustLevel MeshDeliveryOrchestrator::ResolveThreadTrust(const Thread& thread) const {
  if (thread.participant_contact_ids.empty()) {
    return TrustLevel::Unknown;
  }
  const auto contact = contacts_.Get(thread.participant_contact_ids.front());
  if (!contact || !*contact) {
    return TrustLevel::Unknown;
  }
  return (*contact)->trust;
}

void MeshDeliveryOrchestrator::NotifyDeliveryIssue(const Thread& thread, const std::string& message_id,
                                                   const SendFailure failure, const std::string& detail) {
  if (!on_delivery_notice_) {
    return;
  }
  log().info << "send failed thread=" << thread.id << " detail=" << detail;
  DeliveryNotice notice;
  notice.kind = DeliveryNotice::Kind::SendFailed;
  notice.thread_id = thread.id;
  notice.message_id = message_id;
  notice.send = SendFailureForThread(failure, ResolveThreadTrust(thread) == TrustLevel::Friendly);
  DiagLine("chat.send_failed").Add("failure", SendFailureWord(notice.send)).Ref("thread", thread.id).Emit();
  notice.detail = detail;
  AppRuntime::PostUI([this, notice]() {
    if (on_delivery_notice_) {
      on_delivery_notice_(notice);
    }
  });
}

void MeshDeliveryOrchestrator::MaybeTailSync(const std::string& thread_id) {
  WarmPeerForThread(thread_id);
  if (!chat_sync_) {
    return;
  }
  // SoftMigrate / Accept must not sit behind history TailSync on the Normal worker + relay HTTP.
  if (const auto live = LiveExchange()) {
    log().info << "MaybeTailSync deferred (live " << *live << ") thread=" << thread_id;
    return;
  }
  AppRuntime::PostWorkerNormal([this, thread_id]() {
    chat_sync_->TailSyncAsync(thread_id, [this](Roe<ChatSyncResult> result) {
      if (result && on_messages_changed_) {
        AppRuntime::PostUI([this]() { on_messages_changed_(); });
      }
    });
  });
}

void MeshDeliveryOrchestrator::MaybeRepairGap(const std::string& thread_id, const RelayEnvelope& envelope) {
  if (!chat_sync_ || !envelope.session_epoch) {
    return;
  }
  if (const auto live = LiveExchange()) {
    log().info << "MaybeRepairGap deferred (live " << *live << ") thread=" << thread_id;
    return;
  }
  auto sync_state = store_.GetPeerSyncState(thread_id, envelope.session_epoch);
  if (!sync_state || sync_state->phase == PeerSyncPhase::Compromised) {
    return;
  }
  if (envelope.sender_seq <= sync_state->contiguous_peer_seq + 1) {
    return;
  }
  const uint64_t gap_min = sync_state->contiguous_peer_seq + 1;
  const uint64_t gap_max = envelope.sender_seq - 1;
  AppRuntime::PostWorkerNormal([this, thread_id, gap_min, gap_max]() {
    chat_sync_->RepairGapAsync(thread_id, gap_min, gap_max, [this](Roe<ChatSyncResult> result) {
      if (result && on_messages_changed_) {
        AppRuntime::PostUI([this]() { on_messages_changed_(); });
      }
    });
  });
}

void MeshDeliveryOrchestrator::OnGrantReceived(const std::string& grantor) {
  // The sends its stranger quota held back go at once (a held chat's probe among them: accepted, the chat is free).
  AppRuntime::PostWorkerNormal([this, grantor]() { outbox_.ReleaseHeldFor(grantor); });
}

void MeshDeliveryOrchestrator::NoteStrangerHeld(const std::string& thread_id, const std::string& message_id) {
  if (thread_id.empty() || message_id.empty()) {
    return;
  }
  auto thread = store_.GetThread(thread_id);
  auto row = store_.GetMessage(thread_id, message_id);
  if (!thread || !*thread || (*thread)->kind != ThreadKind::Direct || !row || !*row ||
      (*row)->sender_contact_id != kLocalSelfContactId) {
    return;
  }
  switch ((*row)->content_type) {
    case ChatContentType::Text:
    case ChatContentType::Attachment:
    case ChatContentType::ContactCard:
    case ChatContentType::CryptoTx:
      break;
    default:
      return; // a reaction, an edit, a deletion: it waits as before, the chat is not held for it
  }
  bool added = false;
  {
    // One line per held chat: a burst refused at once (several messages already on their way) makes one, for the
    // first; the others wait behind it and go with it.
    std::lock_guard lock(stranger_hold_mu_);
    if (!ActiveStrangerHold(store_, thread_id)) {
      added = static_cast<bool>(store_.AppendMessage(MakeStrangerHeldRow(thread_id, message_id, util::NowUnixMs())));
    }
  }
  if (added) {
    log().info << "chat held: the recipient has not added us yet (probe message_id=" << message_id << ")";
    if (on_messages_changed_) {
      AppRuntime::PostUI([this]() { on_messages_changed_(); });
    }
  }
}

bool MeshDeliveryOrchestrator::ChatSendHeld(const std::string& thread_id) const {
  return ActiveStrangerHold(store_, thread_id).has_value();
}

void MeshDeliveryOrchestrator::ApplySendOutcome(const DeliveryOutcome& outcome) {
  // The outbox ends a request before it reports it: anything of the message still known to it is another request
  // (another copy, M022), which then decides. The delivery state only is written: a whole row read earlier would write
  // back words blanked since (a voided edit of ours).
  const bool still_under_way = outbox_.SendStartedMs(outcome.message_id).has_value();
  const RowMarkResult row = ApplyOutcomeToRow(store_, outcome, still_under_way);
  if (row.delivered_now) {
    MirrorDelivered(outcome.thread_id, outcome.message_id);
  }
  if (row.failed) {
    if (auto thread = store_.GetThread(outcome.thread_id); thread && *thread) {
      NotifyDeliveryIssue(**thread, outcome.message_id, outcome.failure, outcome.detail);
    }
  }
  if (row.changed && on_messages_changed_) {
    AppRuntime::PostUI([this]() { on_messages_changed_(); });
  }
}

Roe<void> MeshDeliveryOrchestrator::StartNextEpochIfRestored(const Thread& thread) {
  return StartNextPairEpochIfRestored(E2eRelayPayloadCodec::ChatTargetFromThread(thread));
}

Roe<void> MeshDeliveryOrchestrator::StartNextPairEpochIfRestored(const PeerSessionKey& key) {
  auto loaded = psk_store_.Load(key);
  if (!loaded) {
    return loaded.error();
  }
  if (!loaded->has_value() || !(*loaded)->restart_pending) {
    return {};
  }
  // This device lost its numbering in the pair (its sessions kept through *Reset chats*): the pair moves to
  // its next epoch at seq 1 instead of rewinding in this one (D014, #378) — for the 1:1 chat and for every
  // group copy, which are numbered in the pair too (G010). A fresh session opens there with this send's
  // key_init, which is how the peer follows; the old one is kept retired.
  const uint32_t old_epoch = (*loaded)->session_epoch;
  uint32_t new_epoch = old_epoch + 1;
  DirectChatTarget direct{key.peer_identity_kind, key.peer_identity_value, ThreadChannel::E2ePublic};
  if (!key.peer_device.empty()) {
    // A device pair numbers on its own (M021): its session's next epoch, the thread's count untouched.
  } else if (auto thread = store_.FindDirectThread(direct); thread && thread->has_value()) {
    auto bumped = store_.BumpLocalChatTargetEpoch((**thread).id); // the 1:1 count starts over too
    if (!bumped) {
      return bumped.error();
    }
    new_epoch = *bumped;
  }
  if (auto restarted = RestartE2ePublicSession(psk_store_, key, old_epoch, new_epoch, util::NowUnixMs()); !restarted) {
    return restarted.error();
  }
  log().info << "restored pair restarts at epoch " << new_epoch << " (was " << old_epoch
             << ") peer=" << key.peer_identity_value;
  return {};
}

Roe<void> MeshDeliveryOrchestrator::PrepareDirectDispatch(const Thread& thread, const bool system_control) {
  // P001: first initiate blocked when peer floor > 0 and payment rails unavailable.
  if (!system_control && initiation_billing_ && !initiation_billing_->IsOpen(thread.peer_identity_value)) {
    const InitiationPeerBilling billing = initiation_billing_->Get(thread.peer_identity_value);
    const int64_t offer = InitiationPricing::DefaultOfferForFloor(billing.floor_minor);
    if (auto payable = InitiationPricing::CheckOutboundPayable(offer); !payable) {
      return payable.error();
    }
    if (auto floor_ok = InitiationPricing::CheckOfferAgainstFloor(offer, billing.floor_minor); !floor_ok) {
      return floor_ok.error();
    }
    if (offer > 0) {
      (void)initiation_billing_->MarkOffered(thread.peer_identity_value, offer, billing.floor_minor);
    } else {
      (void)initiation_billing_->MarkOpen(thread.peer_identity_value);
    }
  }
  if (thread.kind == ThreadKind::Direct && thread.channel == ThreadChannel::E2ePublic) {
    if (auto restarted = StartNextEpochIfRestored(thread); !restarted) {
      return restarted.error();
    }
  }
  return {};
}

Roe<ThreadMessage> MeshDeliveryOrchestrator::SendUserMessage(const std::string& thread_id, const std::string& text,
                                                             const SendRelayOptions& options) {
  auto thread = store_.GetThread(thread_id);
  if (!thread) {
    return thread.error();
  }
  DirectSendGate gate;
  gate.direct_thread = *thread && (*thread)->kind == ThreadKind::Direct;
  if (gate.direct_thread) {
    gate.channel = (*thread)->channel;
    gate.peer_known = !(*thread)->peer_identity_value.empty();
    if (gate.channel == ThreadChannel::E2e) {
      gate.compromised = IsThreadCompromised(thread_id);
      gate.psk_ready = IsPskReadyToSend(thread_id);
    } else if (gate.channel == ThreadChannel::E2ePublic) {
      auto scope = public_lock_.GetKeyScope(thread_id);
      if (!scope) {
        return scope.error();
      }
      gate.locked_out = *scope == PublicKeyScope::LockedOut;
    }
  }
  if (auto allowed = CheckDirectSendAllowed(gate); !allowed) {
    return allowed.error();
  }
  // P001: first initiate blocked when peer floor > 0 and payment rails unavailable.
  // System/control traffic (call invite, charge_required, …) must not hit this gate.
  const bool system_control = options.content_type && *options.content_type == ChatContentType::System;
  if (!system_control && (*thread)->channel == ThreadChannel::E2ePublic) {
    if (auto rotated = MaybeSendPublicAutoRekey(thread_id); !rotated) {
      return rotated.error();
    }
  }
  if (auto prepared = PrepareDirectDispatch(**thread, system_control); !prepared) {
    return prepared.error();
  }
  if (!system_control && (*thread)->kind == ThreadKind::Direct) {
    ResumeAwaitingIn(thread_id); // the chat's rows the start sends again go first: they were written first (B236)
  }
  ThreadMessage outbound = NewOutboundMessage(thread_id, text, options, util::GenerateUuid(), util::NowUnixMs());
  if (options.stored_payload_json) {
    outbound.payload_json = *options.stored_payload_json;
  }
  auto appended = AppendOutboundMessage(store_, std::move(outbound));
  if (!appended) {
    return appended.error();
  }
  // What goes on the wire: the row as numbered, with everything the send carries.
  ThreadMessage wire = *appended;
  if (options.payload_json) {
    wire.payload_json = *options.payload_json;
  }
  if (options.update_preview) {
    (void)inbox_.UpdatePreview(thread_id, text);
  }

  if (auto dispatched = DispatchDirect(**thread, *appended, wire, options); !dispatched) {
    return FailOutbound(store_, *appended, dispatched.error());
  }

  // Always hop to UI — SendUserMessage runs on IO during membership fan-out (PublishMemberJoined).
  if (on_messages_changed_) {
    AppRuntime::PostUI([this]() { on_messages_changed_(); });
  }
  if (!system_control && (*thread)->channel == ThreadChannel::E2ePublic) {
    (void)public_lock_.NoteTraffic(thread_id);
    // Our other devices get their copy once the recipient's is accepted (MirrorDelivered), not now (B236).
  }
  return *appended;
}

Roe<void> MeshDeliveryOrchestrator::DispatchDirect(const Thread& thread, const ThreadMessage& appended,
                                                   const ThreadMessage& wire, const SendRelayOptions& options) {
  auto identity = identity_.Get();
  if (!identity) {
    return identity.error();
  }
  const std::string amp_peer_key = thread.peer_identity_value;
  const std::optional<std::string> relay_recipient = RelayRecipientFor(amp_peer_key);
  const bool amp_reachable = AmpReaches(amp_peer_key);
  if (!relay_recipient && !amp_reachable) {
    return Error("Direct thread peer has no Account ID");
  }
  auto sender = OwnSender(*identity);
  if (!sender) {
    return sender.error();
  }
  // The relay delivers to the peer's Account ID (MR001), as Amp dials it.
  const std::string& route_party = amp_peer_key;
  // A public chat goes to each of the peer's devices on its card, each copy in its device pair (M021); with no
  // device known yet (a first contact), or a key rotation of the account-level session, as one account copy.
  const bool rotating = options.key_init_b64 && !options.key_init_b64->empty();
  const std::vector<AccountCardDevice> devices = thread.channel == ThreadChannel::E2ePublic && !rotating
                                                     ? PeerDevices(amp_peer_key)
                                                     : std::vector<AccountCardDevice>{};
  if (!devices.empty()) {
    // M022: a device we have a live link to gets its copy over it (the relay if that fails — a record of its
    // own); every other device's copy shares one relay record to the account.
    std::optional<Error> failure;
    bool any = false;
    std::vector<RelayCopy> relay_copies;
    for (const AccountCardDevice& device : devices) {
      const PeerSessionKey pair = GroupE2ePayloadCodec::PairTargetKey(amp_peer_key, device.peer_id);
      if (auto restarted = StartNextPairEpochIfRestored(pair); !restarted) {
        log().warning << "device pair restart failed peer=" << amp_peer_key << ": " << restarted.error().message;
      }
      auto device_kem = RawKemPublicKey(device.kem_public_key_b64, "the device KEM key");
      auto copy = device_kem ? SealPairCopy(wire, identity->account_id, options, psk_store_, pair, *device_kem)
                             : Roe<PairCopy>(device_kem.error());
      if (!copy) {
        log().warning << "copy for device " << device.peer_id << " not sealed: " << copy.error().message;
        failure = copy.error();
        continue;
      }
      RelayCopy sealed_copy = DeviceCopy(device.peer_id, std::move(*copy));
      const bool linked = LinkedTo(device.peer_id);
      log().info << "chat copy message_id=" << appended.id << " device=" << device.peer_id
                 << (linked ? " over its link" : " by relay");
      if (!linked) {
        relay_copies.push_back(std::move(sealed_copy));
        continue;
      }
      NoteMessageActivity(thread.id, device.peer_id);
      RelayEnvelope envelope = BuildDirectEnvelope(wire, options, *sender, thread.channel, route_party,
                                                   {std::move(sealed_copy)}, NextRelayOrderKey());
      if (auto signed_ok = SignEnvelope(envelope); !signed_ok) {
        failure = signed_ok.error();
        continue;
      }
      outbox_.Send(DeliveryRequest{.envelope = std::move(envelope),
                                   .thread_id = thread.id,
                                   .message_id = appended.id,
                                   .amp_peer_key = device.peer_id,
                                   .relay_recipient = relay_recipient,
                                   .critical_lane = options.critical_lane,
                                   .copy_device = device.peer_id});
      any = true;
    }
    if (!relay_copies.empty()) {
      RelayEnvelope envelope = BuildDirectEnvelope(wire, options, *sender, thread.channel, route_party,
                                                   std::move(relay_copies), NextRelayOrderKey());
      if (auto signed_ok = SignEnvelope(envelope); !signed_ok) {
        failure = signed_ok.error();
      } else {
        // The relay (it reaches every device); a peer not on our relay, over a link to one of its devices.
        outbox_.Send(DeliveryRequest{.envelope = std::move(envelope),
                                     .thread_id = thread.id,
                                     .message_id = appended.id,
                                     .amp_peer_key = relay_recipient ? std::string() : amp_peer_key,
                                     .relay_recipient = relay_recipient,
                                     .amp_fallback_key = amp_peer_key,
                                     .critical_lane = options.critical_lane,
                                     .copy_device = "relay"});
        any = true;
      }
    }
    if (!any) {
      return failure.value_or(Error("No copy could be sealed"));
    }
  } else {
    auto sealed = SealDirectPayload(wire, thread, identity->account_id, options, psk_store_,
                                    [this](const PeerSessionKey& key) { return PeerKemPublicKey(key); });
    if (!sealed) {
      return sealed.error();
    }
    RelayEnvelope envelope = BuildDirectEnvelope(appended, options, *sender, thread.channel, route_party,
                                                 {AccountCopy(appended, std::move(*sealed))}, NextRelayOrderKey());
    if (auto signed_ok = SignEnvelope(envelope); !signed_ok) {
      return signed_ok.error();
    }
    // Amp dials the Account ID (invite listen multiaddrs / contact endpoints); the relay delivers to it.
    outbox_.Send(DeliveryRequest{.envelope = std::move(envelope),
                                 .thread_id = thread.id,
                                 .message_id = appended.id,
                                 .amp_peer_key = amp_peer_key,
                                 .relay_recipient = relay_recipient,
                                 .critical_lane = options.critical_lane});
  }
  return {};
}

Roe<void> MeshDeliveryOrchestrator::SendChargeRequired(const std::string& peer_identity,
                                                       const std::optional<int64_t> floor_minor) {
  if (peer_identity.empty()) {
    return Error("Missing peer identity");
  }
  if (!initiation_billing_) {
    return Error("Initiation billing unavailable");
  }
  auto identity = identity_.Get();
  if (!identity) {
    return Error("Local identity unavailable");
  }
  const int64_t floor = floor_minor.value_or(identity->initiation_floor);

  DirectChatTarget direct_target;
  direct_target.peer_identity_kind = ContactIdKindToString(mesh::ContactIdKind::Account);
  direct_target.peer_identity_value = peer_identity;
  direct_target.channel = ThreadChannel::E2ePublic;

  std::string contact_id;
  std::string dm_title = peer_identity;
  if (auto contact = contacts_.FindByIdentity(peer_identity, mesh::ContactIdKind::Account)) {
    if (*contact) {
      contact_id = (*contact)->id;
      dm_title = (*contact)->display_name.empty() ? (*contact)->server_nickname : (*contact)->display_name;
      if (dm_title.empty()) {
        dm_title = peer_identity;
      }
    }
  }

  auto thread = store_.FindOrCreateDirectThread(direct_target, contact_id, dm_title);
  if (!thread) {
    return thread.error();
  }

  ChargeRequiredDetail detail;
  detail.peer_identity = identity->account_id;
  detail.floor_minor = floor;
  detail.currency = kPricingCurrencyId;
  auto detail_json = InitiationBillingCodec::EncodeChargeRequired(detail);
  if (!detail_json) {
    return detail_json.error();
  }

  SendRelayOptions opts;
  opts.content_type = ChatContentType::System;
  Object payload;
  payload.set("control_type", InitiationBillingCodec::ControlTypeToWire(InitiationBillingControlType::ChargeRequired));
  payload.set("detail", *detail_json);
  opts.payload_json = DumpJson(payload);
  opts.generation = "system";
  opts.update_preview = false;
  opts.critical_lane = true;
  opts.sender_contact_id = identity->account_id;

  auto sent = SendUserMessage(thread->id, "Charge required", opts);
  if (!sent) {
    return sent.error();
  }
  // Re-lock after send succeeds (send path skips initiation gate for system controls).
  (void)initiation_billing_->SetFloor(peer_identity, floor);
  (void)initiation_billing_->MarkClosed(peer_identity);
  log().info << "charge_required sent peer=" << peer_identity << " floor=" << floor;
  return {};
}

Roe<ThreadMessage> MeshDeliveryOrchestrator::SendGroupMessage(const std::string& thread_id, const std::string& text,
                                                              const SendRelayOptions& options) {
  auto thread = store_.GetThread(thread_id);
  if (!thread || !*thread || (*thread)->kind != ThreadKind::Group || !(*thread)->group_id) {
    return Error("Not a group thread");
  }
  // G013: a restored group checks its members before it sends (a stale roster would encrypt to someone
  // removed since); a group we were removed from is read-only. Refused before anything is stored.
  if (auto metadata = group_roster_.LoadMetadata(*(*thread)->group_id);
      metadata && *metadata && !group_roster_sync::MaySend(**metadata)) {
    switch ((*metadata)->sync_state) {
      case GroupSyncState::Removed:
        return Error(group_roster_sync::kGroupRemovedError);
      case GroupSyncState::Dissolved:
        return Error(group_roster_sync::kGroupDissolvedError);
      default:
        return Error(group_roster_sync::kGroupCheckingError);
    }
  }

  auto identity = identity_.Get();
  if (!identity || identity->account_id.empty()) {
    return Error("Local account identity unavailable");
  }

  auto members = group_roster_.ListMembers(*(*thread)->group_id);
  if (!members) {
    return members.error();
  }

  auto appended = AppendOutboundMessage(
      store_, NewOutboundMessage(thread_id, text, options, util::GenerateUuid(), util::NowUnixMs()));
  if (!appended) {
    return appended.error();
  }
  const ThreadMessage& message = *appended;
  if (options.update_preview) {
    (void)inbox_.UpdatePreview(thread_id, text);
  }

  if (auto dispatched = DispatchGroup(**thread, message, text, options, *members, *identity); !dispatched) {
    return FailOutbound(store_, *appended, dispatched.error());
  }
  if (on_messages_changed_) {
    AppRuntime::PostUI([this]() { on_messages_changed_(); });
  }
  // Our other devices get their copy once a member's is accepted (MirrorDelivered), not now (B236).
  return *appended;
}

Roe<void> MeshDeliveryOrchestrator::DispatchGroup(const Thread& thread, const ThreadMessage& message,
                                                  const std::string& text, const SendRelayOptions& options,
                                                  const std::vector<GroupRosterMember>& members,
                                                  const LocalIdentity& identity) {
  // One copy per member device on the member's card, each numbered in its device pair (M021, G010/G011); a
  // member we know no device of yet gets one account copy.
  std::vector<GroupMemberTarget> targets;
  for (const GroupRosterMember& member : members) {
    if (member.member_identity == identity.account_id) {
      continue;
    }
    std::vector<std::string> devices;
    for (const AccountCardDevice& device : PeerDevices(member.member_identity)) {
      devices.push_back(device.peer_id);
    }
    if (devices.empty()) {
      devices.emplace_back();
    }
    for (const std::string& device : devices) {
      GroupMemberTarget target;
      target.member_identity = member.member_identity;
      target.target_key = GroupE2ePayloadCodec::PairTargetKey(member.member_identity, device);
      // A pair this device lost its count in restarts first, as a 1:1 send does.
      if (auto restarted = StartNextPairEpochIfRestored(target.target_key); !restarted) {
        log().warning << "group send: pair restart failed peer=" << member.member_identity << ": "
                      << restarted.error().message;
      }
      auto pair = psk_store_.Load(target.target_key);
      target.session_epoch = pair && pair->has_value() ? (*pair)->session_epoch : 1;
      auto seq =
          group_roster_.AllocateMemberSeq(*thread.group_id, member.member_identity, target.session_epoch, device);
      if (!seq) {
        return seq.error();
      }
      target.sender_seq = *seq;
      targets.push_back(std::move(target));
    }
  }

  auto resolve_kem = [this](const PeerSessionKey& key) { return PeerKemPublicKey(key); };

  std::optional<std::vector<uint8_t>> rich_plaintext;
  // Rich content, or a text with marked ranges (mentions, G015): the whole ChatPayload, not the bare text.
  if ((options.content_type && *options.content_type != ChatContentType::Text) ||
      !text_spans::FromPayloadJson(message.payload_json).empty()) {
    auto plaintext = ChatPayloadCodec::EncodeToRow(message);
    if (!plaintext) {
      return plaintext.error();
    }
    rich_plaintext = std::move(*plaintext);
  }

  const std::string group_id = *thread.group_id;
  // G018 item 5: every copy says which roster we hold, so a member behind or ahead of us notices.
  auto encrypted = GroupE2ePayloadCodec::EncryptForMembers(
      text, group_id, identity.account_id, message.id, message.timestamp, targets, psk_store_, resolve_kem,
      rich_plaintext, group_roster_sync::CopyState(group_roster_, group_id));
  if (!encrypted) {
    if (groups_) {
      for (const GroupMemberTarget& target : targets) {
        groups_->MarkMemberUnreachable(group_id, target.member_identity);
      }
    }
    return encrypted.error();
  }

  if (groups_) {
    for (const std::string& failed_id : encrypted->failed_member_identities) {
      groups_->MarkMemberUnreachable(group_id, failed_id);
    }
  }

  // Each copy goes as a direct message does: over a link to its device (or one of the member's, for an account
  // copy), else the relay to the member's Account ID (DeliveryOutbox). The row is marked once a copy is out.
  auto sender = OwnSender(identity);
  if (!sender) {
    return sender.error();
  }
  bool any_missed = !encrypted->failed_member_identities.empty();
  // Per member (M022): copies for devices we have a live link to go over it, the rest in one relay record.
  std::map<std::string, std::vector<RelayCopy>> relay_copies;
  std::vector<std::string> members_in_order;
  for (size_t i = 0; i < targets.size() && i < encrypted->copies.size(); ++i) {
    if (!encrypted->copies[i]) {
      continue;
    }
    const GroupMemberTarget& target = targets[i];
    const std::string& recipient = target.member_identity;
    const std::string& device = target.target_key.peer_device;
    RelayCopy copy;
    copy.recipient_device = device;
    copy.session_epoch = target.session_epoch;
    copy.sender_seq = target.sender_seq;
    copy.key_init_b64 = encrypted->copies[i]->key_init_b64;
    copy.payload_b64 = encrypted->copies[i]->payload_b64;
    if (device.empty() || !LinkedTo(device)) {
      if (relay_copies.find(recipient) == relay_copies.end()) {
        members_in_order.push_back(recipient);
      }
      relay_copies[recipient].push_back(std::move(copy));
      continue;
    }
    RelayEnvelope envelope = BuildGroupMemberEnvelope(message, options, *sender, group_id, recipient, {std::move(copy)},
                                                      NextRelayOrderKey());
    if (auto signed_ok = SignEnvelope(envelope); !signed_ok) {
      MarkGroupMemberMissed(group_id, recipient);
      any_missed = true;
      continue;
    }
    outbox_.Send(DeliveryRequest{.envelope = std::move(envelope),
                                 .thread_id = thread.id,
                                 .message_id = message.id,
                                 .amp_peer_key = device,
                                 .relay_recipient = RelayRecipientFor(recipient),
                                 .group_member = recipient});
  }
  for (const std::string& recipient : members_in_order) {
    const std::optional<std::string> relay_recipient = RelayRecipientFor(recipient);
    if (!relay_recipient && !AmpReaches(recipient)) {
      MarkGroupMemberMissed(group_id, recipient);
      any_missed = true;
      continue;
    }
    RelayEnvelope envelope = BuildGroupMemberEnvelope(message, options, *sender, group_id, recipient,
                                                      std::move(relay_copies[recipient]), NextRelayOrderKey());
    if (auto signed_ok = SignEnvelope(envelope); !signed_ok) {
      MarkGroupMemberMissed(group_id, recipient);
      any_missed = true;
      continue;
    }
    outbox_.Send(DeliveryRequest{.envelope = std::move(envelope),
                                 .thread_id = thread.id,
                                 .message_id = message.id,
                                 .amp_peer_key = relay_recipient ? std::string() : recipient,
                                 .relay_recipient = relay_recipient,
                                 .amp_fallback_key = recipient,
                                 .group_member = recipient});
  }
  if (any_missed) {
    NotifyGroupMembersMissed(thread.id, message.id);
  }
  return {};
}

void MeshDeliveryOrchestrator::MarkGroupMemberMissed(const std::string& group_id, const std::string& member) {
  if (groups_) {
    groups_->MarkMemberUnreachable(group_id, member);
  }
}

void MeshDeliveryOrchestrator::NotifyGroupMembersMissed(const std::string& thread_id, const std::string& message_id) {
  DeliveryNotice notice;
  notice.kind = DeliveryNotice::Kind::GroupMembersMissed;
  notice.thread_id = thread_id;
  notice.message_id = message_id;
  AppRuntime::PostUI([this, notice]() {
    if (on_delivery_notice_) {
      on_delivery_notice_(notice);
    }
  });
}

void MeshDeliveryOrchestrator::ApplyGroupMemberOutcome(const DeliveryOutcome& outcome) {
  auto thread = store_.GetThread(outcome.thread_id);
  const std::optional<std::string> group_id =
      thread && *thread && (*thread)->group_id ? (*thread)->group_id : std::nullopt;
  if (!outcome.ok) {
    if (group_id) {
      MarkGroupMemberMissed(*group_id, outcome.group_member);
    }
    NotifyGroupMembersMissed(outcome.thread_id, outcome.message_id);
    // The last member's copy to end, with none out: the message failed (B236; a group's reason is not told per row).
    if (ApplyOutcomeToRow(store_, outcome, outbox_.SendStartedMs(outcome.message_id).has_value()).changed &&
        on_messages_changed_) {
      AppRuntime::PostUI([this]() { on_messages_changed_(); });
    }
    return;
  }
  if (groups_ && group_id) {
    groups_->ClearMemberUnreachable(*group_id, outcome.group_member);
  }
  // The first copy out marks the row; one member's failure does not unmark it.
  const RowMarkResult row = ApplyOutcomeToRow(store_, outcome, false);
  if (row.delivered_now) {
    MirrorDelivered(outcome.thread_id, outcome.message_id);
  }
  if (row.changed && on_messages_changed_) {
    AppRuntime::PostUI([this]() { on_messages_changed_(); });
  }
}

namespace {

Roe<ThreadMessage> SendAnnotationReaction(MeshDeliveryOrchestrator& mesh_messaging, IThreadStore& store,
                                          const std::string& thread_id, const std::string& target_message_id,
                                          const std::string& emoji, const char* annotation_type) {
  if (target_message_id.empty()) {
    return Error("Missing target message");
  }
  const bool retract = std::string(annotation_type) == kAnnotationTypeRetract;
  const std::string trimmed = retract ? std::string() : NormalizeEmojiKey(emoji);
  if (trimmed.empty() && !retract) {
    return Error("Empty reaction");
  }
  auto has_target = store.HasMessageId(thread_id, target_message_id);
  if (!has_target) {
    return has_target.error();
  }
  if (!*has_target) {
    return Error("Target message not found");
  }

  SendRelayOptions opts;
  opts.content_type = ChatContentType::Annotation;
  opts.payload_json = BuildReactionPayloadJson(annotation_type, target_message_id, trimmed);
  opts.update_preview = false;
  const std::string display_text = (annotation_type == kAnnotationTypeReactionClear) ? std::string{} : trimmed;

  auto thread = store.GetThread(thread_id);
  if (!thread) {
    return thread.error();
  }
  if (!*thread) {
    return Error("Thread not found");
  }
  if ((*thread)->kind == ThreadKind::Group) {
    return mesh_messaging.SendGroupMessage(thread_id, display_text, opts);
  }
  return mesh_messaging.SendUserMessage(thread_id, display_text, opts);
}

} // namespace

Roe<ThreadMessage> MeshDeliveryOrchestrator::SendReaction(const std::string& thread_id,
                                                          const std::string& target_message_id,
                                                          const std::string& emoji) {
  return SendAnnotationReaction(*this, store_, thread_id, target_message_id, emoji, kAnnotationTypeReaction);
}

Roe<ThreadMessage> MeshDeliveryOrchestrator::ClearReaction(const std::string& thread_id,
                                                           const std::string& target_message_id,
                                                           const std::string& emoji) {
  return SendAnnotationReaction(*this, store_, thread_id, target_message_id, emoji, kAnnotationTypeReactionClear);
}

Roe<ThreadMessage> MeshDeliveryOrchestrator::SendRetract(const std::string& thread_id,
                                                         const std::string& target_message_id) {
  return SendAnnotationReaction(*this, store_, thread_id, target_message_id, std::string(), kAnnotationTypeRetract);
}

Roe<ThreadMessage> MeshDeliveryOrchestrator::SendEdit(const std::string& thread_id,
                                                      const std::string& target_message_id, const std::string& text,
                                                      const std::string& message_id, const int64_t sent_at_ms) {
  if (target_message_id.empty() || text.empty()) {
    return Error("Nothing to edit");
  }
  auto thread = store_.GetThread(thread_id);
  if (!thread) {
    return thread.error();
  }
  if (!*thread) {
    return Error("Thread not found");
  }
  const SendRelayOptions options = EditSendOptions(target_message_id, text, message_id, sent_at_ms);
  if ((*thread)->kind == ThreadKind::Group) {
    return SendGroupMessage(thread_id, text, options);
  }
  return SendUserMessage(thread_id, text, options);
}

void MeshDeliveryOrchestrator::CancelPendingSend(const std::string& message_id) {
  outbox_.Cancel(message_id);
}

Roe<bool> MeshDeliveryOrchestrator::ResendStoredMessage(const std::string& thread_id, const std::string& message_id) {
  std::lock_guard resend_lock(stored_resend_mu_);
  if (outbox_.SendStartedMs(message_id)) {
    return false; // still being tried: never a second send beside it
  }
  auto thread = store_.GetThread(thread_id);
  if (!thread) {
    return thread.error();
  }
  if (!*thread) {
    return Error("Thread not found");
  }
  auto row = store_.GetMessage(thread_id, message_id);
  if (!row) {
    return row.error();
  }
  if (!*row) {
    return Error("Message not found");
  }
  ThreadMessage message = **row;
  message.thread_id = thread_id;
  if (!StoredResendAllowed(**thread, message)) {
    return Error("This message is not sent again");
  }
  if (message.delivery == MessageDelivery::Relayed) {
    return Error("Already delivered");
  }
  auto identity = identity_.Get();
  if (!identity || identity->account_id.empty()) {
    return Error("Local account identity unavailable");
  }
  std::vector<GroupRosterMember> members;
  if ((*thread)->kind == ThreadKind::Group) {
    // As a first send (G013): a group we were removed from, or one still being checked, sends nothing.
    if (auto metadata = group_roster_.LoadMetadata(*(*thread)->group_id);
        metadata && *metadata && !group_roster_sync::MaySend(**metadata)) {
      switch ((*metadata)->sync_state) {
        case GroupSyncState::Removed:
          return Error(group_roster_sync::kGroupRemovedError);
        case GroupSyncState::Dissolved:
          return Error(group_roster_sync::kGroupDissolvedError);
        default:
          return Error(group_roster_sync::kGroupCheckingError);
      }
    }
    auto listed = group_roster_.ListMembers(*(*thread)->group_id);
    if (!listed) {
      return listed.error();
    }
    members = std::move(*listed);
  } else {
    DirectSendGate gate;
    gate.direct_thread = true;
    gate.channel = (*thread)->channel;
    gate.peer_known = !(*thread)->peer_identity_value.empty();
    auto scope = public_lock_.GetKeyScope(thread_id);
    if (!scope) {
      return scope.error();
    }
    gate.locked_out = *scope == PublicKeyScope::LockedOut;
    if (auto allowed = CheckDirectSendAllowed(gate); !allowed) {
      return allowed.error();
    }
    // As a first send: the initiation billing gate (a recipient that charges, and no way to pay: refused here as a new
    // send is, never sent blindly), and a pair restored without our numbering starting its next epoch (D014).
    if (auto prepared = PrepareDirectDispatch(**thread, /*system_control=*/false); !prepared) {
      if (message.delivery == MessageDelivery::Pending) {
        (void)FailOutbound(store_, message, prepared.error()); // the start's resume: red, not left queued
      }
      return prepared.error();
    }
  }
  // Queued again before anything goes: the clock shows, and a restart before it is through finds it to send.
  auto queued = store_.UpdateMessageDelivery(thread_id, message_id, MessageDelivery::Pending, std::nullopt,
                                             /*unless_delivered=*/true);
  if (!queued) {
    return queued.error();
  }
  if (!*queued) {
    return Error("Already delivered");
  }
  message.delivery = MessageDelivery::Pending;
  // What the stored row's send carried (its content beyond the text), as a copy asked for is sealed again. It wakes
  // nobody (P022: a re-sent copy does not wake): a recipient that has it would get a second "new message" alert; one
  // that does not gets it at its next poll, when the app opens, or with the next message that wakes it.
  SendRelayOptions options = copy_ask::ResendOptions(message);
  options.update_preview = false;
  const Roe<void> dispatched = (*thread)->kind == ThreadKind::Group
                                   ? DispatchGroup(**thread, message, message.text, options, members, *identity)
                                   : DispatchDirect(**thread, message, message, options);
  if (!dispatched) {
    (void)FailOutbound(store_, message, dispatched.error());
    return dispatched.error();
  }
  log().info << "sent again as itself message_id=" << message_id << " thread=" << thread_id;
  if (on_messages_changed_) {
    AppRuntime::PostUI([this]() { on_messages_changed_(); });
  }
  return true;
}

std::optional<int64_t> MeshDeliveryOrchestrator::SendStartedMs(const std::string& message_id) const {
  if (auto started = outbox_.SendStartedMs(message_id)) {
    return started;
  }
  std::lock_guard lock(resume_mu_);
  for (const QueuedRow& row : awaiting_resume_) {
    if (row.message_id == message_id) {
      return created_ms_; // the start sends it again: queued, not red, before it is handed over
    }
  }
  return std::nullopt;
}

void MeshDeliveryOrchestrator::PrimeQueuedResume() {
  {
    std::lock_guard lock(resume_mu_);
    if (resume_primed_) {
      return;
    }
    resume_primed_ = true;
  }
  const QueuedResumePlan plan =
      PlanQueuedResume(store_, util::NowUnixMs(), created_ms_,
                       [this](const std::string& message_id) { return outbox_.SendStartedMs(message_id).has_value(); });
  size_t given_up = 0;
  for (const QueuedRow& row : plan.give_up) {
    // Too old to turn up by itself now: failed (the red mark; a tap sends it).
    if (auto failed = store_.UpdateMessageDelivery(row.thread_id, row.message_id, MessageDelivery::Failed, std::nullopt,
                                                   /*unless_delivered=*/true);
        failed && *failed) {
      ++given_up;
    }
  }
  {
    std::lock_guard lock(resume_mu_);
    awaiting_resume_ = plan.resend;
  }
  if (!plan.resend.empty() || given_up > 0) {
    log().info << "after the start: " << plan.resend.size() << " queued message(s) to send again, " << given_up
               << " too old (failed)";
  }
}

void MeshDeliveryOrchestrator::ResumeAwaitingIn(const std::string& thread_id) {
  std::vector<QueuedRow> rows;
  {
    std::lock_guard lock(resume_mu_);
    for (const QueuedRow& row : awaiting_resume_) {
      if (row.thread_id == thread_id) {
        rows.push_back(row);
      }
    }
  }
  for (const QueuedRow& row : rows) {
    // As ResumeQueuedSends, in its order (PlanQueuedResume: as written): handed over before the new send is.
    if (auto sent = ResendStoredMessage(row.thread_id, row.message_id); !sent) {
      log().info << "queued message not sent again message_id=" << row.message_id << ": " << sent.error().message;
    }
    std::lock_guard lock(resume_mu_);
    std::erase(awaiting_resume_, row);
  }
}

void MeshDeliveryOrchestrator::ResumeQueuedSends() {
  PrimeQueuedResume();
  std::vector<QueuedRow> rows;
  {
    std::lock_guard lock(resume_mu_);
    rows = awaiting_resume_;
  }
  size_t resent = 0;
  for (const QueuedRow& row : rows) {
    auto sent = ResendStoredMessage(row.thread_id, row.message_id);
    if (sent && *sent) {
      ++resent;
    } else if (!sent) {
      log().info << "queued message not sent again message_id=" << row.message_id << ": " << sent.error().message;
    }
    // Handed to the outbox (its own clock from now on), already under way, or not sent (red): no longer awaited.
    std::lock_guard lock(resume_mu_);
    std::erase(awaiting_resume_, row);
  }
  if (!rows.empty()) {
    log().info << "after the start: " << resent << " of " << rows.size() << " queued message(s) sent again";
    if (on_messages_changed_) {
      AppRuntime::PostUI([this]() { on_messages_changed_(); });
    }
  }
}

void MeshDeliveryOrchestrator::RetryFailedOutbound() {
  outbox_.Retry();
}

void MeshDeliveryOrchestrator::SetOnBriefRelayHealthChanged(std::function<void(BriefRelayHealthState)> callback) {
  std::lock_guard lock(brief_relay_health_cb_mu_);
  on_brief_relay_health_changed_ = std::move(callback);
}

void MeshDeliveryOrchestrator::SetOnRelayNotRegistered(std::function<void()> callback) {
  std::lock_guard lock(brief_relay_health_cb_mu_);
  on_relay_not_registered_ = std::move(callback);
}

void MeshDeliveryOrchestrator::StoreBriefRelayHealth(const BriefRelayHealthState state) {
  if (brief_relay_health_.exchange(static_cast<int>(state), std::memory_order_relaxed) == static_cast<int>(state)) {
    return;
  }
  std::function<void(BriefRelayHealthState)> callback;
  {
    std::lock_guard lock(brief_relay_health_cb_mu_); // the poll worker vs. the owner's reset
    callback = on_brief_relay_health_changed_;
  }
  if (callback) {
    callback(state);
  }
}

void MeshDeliveryOrchestrator::PollAndMerge() {
  SyncInboxFromWake(false);
}

namespace {

std::string FormatUnixMsIso8601Utc(const int64_t unix_ms) {
  const std::time_t seconds = static_cast<std::time_t>(unix_ms / 1000);
  std::tm tm_utc{};
  if (!civil_time::UtcTime(seconds, &tm_utc)) {
    return {};
  }
  std::ostringstream oss;
  oss << std::put_time(&tm_utc, "%Y-%m-%dT%H:%M:%S");
  oss << '.' << std::setw(3) << std::setfill('0') << (unix_ms % 1000) << 'Z';
  return oss.str();
}

} // namespace

Roe<RelayDeleteResult> MeshDeliveryOrchestrator::ClearUndeliveredOlderThan(const int older_than_days) {
  const std::shared_ptr<IRelayClient> relay = PreferredRelay();
  if (!relay) {
    return Error("Relay client unavailable");
  }
  if (older_than_days <= 0) {
    return Error("older_than_days must be positive");
  }
  auto identity = identity_.Get();
  if (!identity) {
    return Error("Identity unavailable");
  }
  const int64_t before_ms = util::NowUnixMs() - static_cast<int64_t>(older_than_days) * 24LL * 60 * 60 * 1000;
  const std::string before = FormatUnixMsIso8601Utc(before_ms);
  auto cleared = relay->ClearInbox(identity->account_id, before);
  if (!cleared) {
    return cleared;
  }
  // Our other relays' inboxes too (multi-relay R2), best effort: the preferred relay's answer is the one reported.
  for (const RelayInbox& inbox : inboxes_.Inboxes()) {
    if (inbox.client == relay || !InboxReady(inbox.origin)) {
      continue;
    }
    if (auto other = inbox.client->ClearInbox(identity->account_id, before)) {
      cleared->deleted += other->deleted;
    } else {
      log().warning << "clearing the inbox on another relay failed: " << other.error().message;
    }
  }
  return cleared;
}

void MeshDeliveryOrchestrator::SyncInboxFromWake(const bool force) {
  // The first sync with a relay after the start: what was queued when the app last stopped goes again (B236).
  if (PreferredRelay() && !queued_sends_resumed_.exchange(true)) {
    AppRuntime::PostWorkerNormal([this]() { ResumeQueuedSends(); });
  }
  RetryFailedOutbound();
  if (inbox_sync_held_.load(std::memory_order_acquire)) {
    return;
  }
  last_relay_poll_ms_ = util::NowUnixMs();
  auto identity = identity_.Get();
  if (!identity) {
    return;
  }
  // Every poll asked for is kept (RelayInboxCoordinator): one asked while another is in flight runs after it — a
  // call's MediaKey may land meanwhile. HTTP polls never run on Browser IO (a 30 s curl wait starved AcceptInvite).
  inboxes_.Sync(force, identity->account_id);
}

RelayInboxCoordinator::Ports MeshDeliveryOrchestrator::InboxPorts() {
  RelayInboxCoordinator::Ports ports;
  ports.poll = [](std::function<void()> fn) { AppRuntime::PostWorkerBackground(std::move(fn)); };
  // Front of IO so ingest is not stuck behind other long work; HTTP already finished.
  ports.ingest = [](std::function<void()> fn) { AppRuntime::PostWorkerCritical(std::move(fn)); };
  // Ack off Browser IO — another HTTP round-trip must not stall the queue.
  ports.ack = [](std::function<void()> fn) { AppRuntime::PostWorkerNormal(std::move(fn)); };
  ports.take = [this](const RelayInboxCoordinator::Batch& batch, const std::string& account_id) {
    TakeRelayBatch(batch, account_id);
  };
  ports.polled = [this](const std::string& origin, const bool preferred, const Error* failure) {
    std::function<void(const std::string&, bool)> polled;
    {
      std::lock_guard lock(own_hooks_mu_);
      polled = on_inbox_polled_;
    }
    if (polled) {
      polled(origin, failure == nullptr);
    }
    if (!preferred) {
      return; // another relay re-registers by itself (RelayRegistrationsWorkflow)
    }
    StoreBriefRelayHealth(failure ? BriefRelayHealthState::Failed : BriefRelayHealthState::Ok);
    if (failure && IsRelayUserNotRegistered(*failure)) {
      std::function<void()> callback;
      {
        std::lock_guard lock(brief_relay_health_cb_mu_); // the poll worker vs. the owner's reset
        callback = on_relay_not_registered_;
      }
      if (callback) {
        callback();
      }
    }
  };
  ports.ready = [this](const std::string& origin) { return InboxReady(origin); };
  ports.mailbox = [this](const std::string& origin, const bool preferred) { return InboxMailbox(origin, preferred); };
  return ports;
}

void MeshDeliveryOrchestrator::TakeRelayBatch(const RelayInboxCoordinator::Batch& batch,
                                              const std::string& local_account_id) {
  RelayIngestNotes notes;
  {
    // Two relays may carry the same message: one batch at a time, so the second copy finds the first one stored.
    std::lock_guard lock(relay_ingest_mu_);
    for (const RelayEnvelope& envelope : batch.messages) {
      IngestRelayEnvelope(envelope, local_account_id, notes);
    }
  }
  PostRelayIngestNotes(std::move(notes));
}

void MeshDeliveryOrchestrator::IngestRelayEnvelope(const RelayEnvelope& envelope, const std::string& local_account_id,
                                                   RelayIngestNotes& notes) {
  if (RemovedHere(envelope, local_account_id)) {
    return;
  }
  const RelayReceiveOutcome outcome = receive_pipeline_->ProcessEnvelope(envelope, local_account_id);
  NoteVerifiedSender(envelope, outcome.sender_verified);
  FollowUpMembershipAfterIngest(groups_, outcome);
  if (outcome.from_sibling && on_sibling_notice_) {
    on_sibling_notice_();
  }
  MaybeSurfaceReceiveFailure(outcome);
  if (outcome.missing_copy) {
    NoteMissingCopy(*outcome.missing_copy);
  }
  if (outcome.show_card_to) {
    ShowCardTo(*outcome.show_card_to);
  }
  if (outcome.replay_held_from) {
    ReplayHeldControl(*outcome.replay_held_from);
  }
  if (outcome.decision == IngestDecision::AcceptGap) {
    auto thread = store_.FindDirectThread(InboundTargetFromEnvelope(envelope));
    if (thread && *thread) {
      MaybeRepairGap((*thread)->id, envelope);
    }
  }
  if (auto notice = NoticeGroupDissolved(outcome)) {
    notes.background_notices.push_back(std::move(*notice));
  }
  if (!outcome.persisted) {
    return;
  }
  notes.changed = true;
  if (outcome.thread_id.empty()) {
    return;
  }
  if (outcome.suppress_inbox_chrome) {
    // Call MediaKey / SFU / roster — apply side effects only; do not bump sidebar/unread. A sibling's sent attachment
    // still has its bytes fetched, as a received one does.
    if (outcome.sibling_copy) {
      MaybeEnqueueAttachmentDownload(outcome);
    }
    if (auto notice = NoteEventAboutUs(outcome)) {
      notes.background_notices.push_back(std::move(*notice));
    }
    return;
  }
  std::optional<std::string> preview;
  if (outcome.persisted_message) {
    preview = outcome.persisted_message->text;
  }
  inbox_.OnInboundMessagePersisted(outcome.thread_id, preview, AppLifecycle::IsUserAttentive());
  for (auto& id : NoteInbound(envelope.message_id, outcome)) {
    notes.inbound_messages.emplace_back(std::move(id), outcome.thread_id);
  }
  MaybeEnqueueAttachmentDownload(outcome);
  NoteMention(outcome, local_account_id);
  if (auto notice = BackgroundNoticeFor(outcome, local_account_id)) {
    notes.background_notices.push_back(std::move(*notice));
  }
}

bool MeshDeliveryOrchestrator::RemovedHere(const RelayEnvelope& envelope, const std::string& local_account_id) const {
  auto removed =
      store_.WasMessageRemoved(RemovedMessageSender(envelope.sender_contact_id, local_account_id), envelope.message_id);
  if (!removed || !*removed) {
    return false;
  }
  log().info << "drop message_id=" << envelope.message_id << ": its chat was cleared or deleted here";
  return true;
}

void MeshDeliveryOrchestrator::PostRelayIngestNotes(RelayIngestNotes notes) {
  if (notes.changed && on_messages_changed_) {
    AppRuntime::PostUI([this]() { on_messages_changed_(); });
  }
  if (!notes.inbound_messages.empty()) {
    // The handler is checked on the UI thread: it may be wired (after unlock) between here and there.
    AppRuntime::PostUI([this, inbound = std::move(notes.inbound_messages)]() {
      if (!on_inbound_message_) {
        return;
      }
      for (const auto& [message_id, thread_id] : inbound) {
        on_inbound_message_(message_id, thread_id);
      }
    });
  }
  if (!notes.background_notices.empty() && on_background_unread_) {
    AppRuntime::PostUI([this, notices = std::move(notes.background_notices)]() mutable {
      for (auto& notice : notices) {
        on_background_unread_(std::move(notice.title), std::move(notice.body), std::move(notice.thread_id),
                              notice.mentions_us);
      }
    });
  }
}

void MeshDeliveryOrchestrator::SetAttachmentDownloads(AttachmentFetchWorkflow* downloads) {
  attachment_downloads_ = downloads;
  if (chat_sync_) {
    chat_sync_->SetAttachmentDownloads(downloads);
  }
}

void MeshDeliveryOrchestrator::AttachAmpTransports(
    mesh::IChatPeerLinks* amp_links, std::function<void()> amp_io_pump,
    std::function<void(std::function<void()>)> amp_worker_post, std::function<void(std::function<void()>)> amp_post_io,
    std::function<void(std::chrono::milliseconds, std::function<void()>)> amp_post_after) {
  if (!transports_.Attach(amp_links, std::move(amp_io_pump), std::move(amp_worker_post), std::move(amp_post_io),
                          std::move(amp_post_after))) {
    return;
  }
  if (chat_sync_) {
    chat_sync_->SetPeerHistoryClient(transports_.History());
  }
  card_service_.Attach(transports_.AccountCards());
  // Once a start, with other devices on our list: they hear our card again (a notice lost to a restart). A
  // mesh that comes up again later (network change, foreground) does not repeat it for the same card (#391:
  // one notice per bring-up, each refused and retried).
  AppRuntime::PostWorkerNormal([this]() {
    if (auto card = own_cards_.Card(util::NowUnixMs());
        card && card->devices.size() > 1 && siblings_told_card_at_.exchange(card->issued_at) != card->issued_at) {
      NotifySiblings();
    }
  });
}

void MeshDeliveryOrchestrator::DetachAmpTransports() {
  if (chat_sync_) {
    chat_sync_->SetPeerHistoryClient(nullptr);
  }
  card_service_.Attach(nullptr);
  {
    std::lock_guard lock(peer_link_cache_->mu);
    peer_link_cache_->by_peer.clear(); // the next links start from nothing known
  }
  transports_.Detach();
}

void MeshDeliveryOrchestrator::MaybeEnqueueAttachmentDownload(const RelayReceiveOutcome& outcome) {
  // The stored, decrypted message — never the wire payload (ciphertext on every chat channel).
  if (!attachment_downloads_ || !outcome.persisted_message ||
      outcome.persisted_message->content_type != ChatContentType::Attachment || outcome.thread_id.empty()) {
    return;
  }
  attachment_downloads_->EnqueueFromMessage(outcome.thread_id, *outcome.persisted_message);
}

void MeshDeliveryOrchestrator::NotifyMessagesChanged() {
  if (on_messages_changed_) {
    AppRuntime::PostUI([this]() {
      if (on_messages_changed_) {
        on_messages_changed_();
      }
    });
  }
}

void MeshDeliveryOrchestrator::SetOnMessagesChanged(std::function<void()> callback) {
  on_messages_changed_ = std::move(callback);
}

void MeshDeliveryOrchestrator::SetOnDeliveryNotice(std::function<void(const DeliveryNotice&)> callback) {
  on_delivery_notice_ = std::move(callback);
}

std::vector<std::string> MeshDeliveryOrchestrator::NoteInbound(const std::string& message_id,
                                                               const RelayReceiveOutcome& outcome) {
  std::vector<std::string> ids{message_id};
  inbound_threads_.Remember(message_id, outcome.thread_id);
  if (outcome.persisted_message) {
    // A missed 1:1 call reaches the callee as the caller's summary; the call alert's tap names the call id.
    const auto payload = TryParseObject(outcome.persisted_message->payload_json);
    if (payload && payload->getString("control_type") == std::optional<std::string>("call_summary")) {
      const auto detail = TryParseObject(payload->getString("detail").value_or(""));
      if (auto call_id = detail ? detail->getString("call_id") : std::nullopt; call_id && !call_id->empty()) {
        inbound_threads_.Remember(*call_id, outcome.thread_id);
        ids.push_back(std::move(*call_id));
      }
    }
  }
  return ids;
}

void MeshDeliveryOrchestrator::SetOnInboundMessage(std::function<void(std::string, std::string)> callback) {
  on_inbound_message_ = std::move(callback);
}

void MeshDeliveryOrchestrator::SetOnBackgroundUnread(
    std::function<void(std::string, std::string, std::string, bool)> callback) {
  on_background_unread_ = std::move(callback);
}

std::optional<MeshDeliveryOrchestrator::BackgroundNotice> MeshDeliveryOrchestrator::NoteEventAboutUs(
    const RelayReceiveOutcome& outcome) {
  if (outcome.about_us == RelayReceiveOutcome::AboutUs::None || outcome.about_us_group_thread_id.empty()) {
    return std::nullopt;
  }
  const std::string text =
      Localized(outcome.about_us == RelayReceiveOutcome::AboutUs::Removed ? "chat.group_event.you_removed"
                                                                          : "chat.group_event.full");
  inbox_.OnInboundMessagePersisted(outcome.about_us_group_thread_id, text, AppLifecycle::IsUserAttentive());
  if (AppLifecycle::IsUserAttentive()) {
    return std::nullopt;
  }
  BackgroundNotice notice;
  notice.title = Localized("notification.new_message");
  if (auto thread = store_.GetThread(outcome.about_us_group_thread_id); thread && *thread) {
    if (std::string label = inbox_.ResolveThreadLabel(**thread).title; !label.empty()) {
      notice.title = std::move(label);
    }
  }
  notice.body = text;
  notice.thread_id = outcome.about_us_group_thread_id;
  return notice;
}

std::optional<MeshDeliveryOrchestrator::BackgroundNotice> MeshDeliveryOrchestrator::BackgroundNoticeFor(
    const RelayReceiveOutcome& outcome, const std::string& local_account) {
  // The user is away (minimized, another window focused, a phone in the background): every chat notifies, the
  // one left open too — it is not being looked at.
  if (outcome.thread_id.empty() || AppLifecycle::IsUserAttentive()) {
    return std::nullopt;
  }
  BackgroundNotice notice;
  notice.title = Localized("notification.new_message");
  if (auto thread = store_.GetThread(outcome.thread_id); thread && *thread) {
    if (std::string label = inbox_.ResolveThreadLabel(**thread).title; !label.empty()) {
      notice.title = std::move(label);
    }
  }
  const std::string preview = outcome.persisted_message ? outcome.persisted_message->text : std::string();
  notice.body = preview.empty() ? Localized("notification.new_message_body") : preview;
  notice.thread_id = outcome.thread_id;
  notice.mentions_us =
      outcome.persisted_message && InboundMentionsUs(outcome.thread_id, *outcome.persisted_message, local_account);
  return notice;
}

std::optional<MeshDeliveryOrchestrator::BackgroundNotice> MeshDeliveryOrchestrator::NoticeGroupDissolved(
    const RelayReceiveOutcome& outcome) {
  if (!outcome.dissolved_group_thread_id) {
    return std::nullopt;
  }
  return NoticeGroupDissolvedIn(*outcome.dissolved_group_thread_id);
}

std::optional<MeshDeliveryOrchestrator::BackgroundNotice> MeshDeliveryOrchestrator::NoticeGroupDissolvedIn(
    const std::string& thread_id) {
  // In the reader's language: the preview is kept as written, the notice shown once.
  return NoticeLocalEvent(thread_id, Localized("chat.group.dissolved_preview"));
}

std::optional<MeshDeliveryOrchestrator::BackgroundNotice> MeshDeliveryOrchestrator::NoticeLocalEvent(
    const std::string& thread_id, const std::string& text) {
  inbox_.OnInboundMessagePersisted(thread_id, text, AppLifecycle::IsUserAttentive());
  if (AppLifecycle::IsUserAttentive()) {
    return std::nullopt;
  }
  BackgroundNotice notice;
  notice.title = Localized("notification.new_message");
  if (auto thread = store_.GetThread(thread_id); thread && *thread) {
    if (std::string label = inbox_.ResolveThreadLabel(**thread).title; !label.empty()) {
      notice.title = std::move(label);
    }
  }
  notice.body = text;
  notice.thread_id = thread_id;
  notice.mentions_us = false;
  return notice;
}

void MeshDeliveryOrchestrator::SurfaceGroupDissolved(const std::string& thread_id) {
  auto notice = NoticeGroupDissolvedIn(thread_id);
  if (on_messages_changed_) {
    AppRuntime::PostUI([this]() {
      if (on_messages_changed_) {
        on_messages_changed_();
      }
    });
  }
  if (notice && on_background_unread_) {
    AppRuntime::PostUI([this, notice = std::move(*notice)]() mutable {
      if (on_background_unread_) {
        on_background_unread_(std::move(notice.title), std::move(notice.body), std::move(notice.thread_id), false);
      }
    });
  }
}

void MeshDeliveryOrchestrator::SurfaceMissedGroupCall(const std::string& thread_id, const bool video) {
  auto notice = NoticeLocalEvent(
      thread_id, Localized(video ? "call.summary.group_missed_video" : "call.summary.group_missed_voice"));
  if (on_messages_changed_) {
    AppRuntime::PostUI([this]() {
      if (on_messages_changed_) {
        on_messages_changed_();
      }
    });
  }
  if (notice && on_background_unread_) {
    AppRuntime::PostUI([this, notice = std::move(*notice)]() mutable {
      if (on_background_unread_) {
        on_background_unread_(std::move(notice.title), std::move(notice.body), std::move(notice.thread_id), false);
      }
    });
  }
}

void MeshDeliveryOrchestrator::NoteMention(const RelayReceiveOutcome& outcome, const std::string& local_account) {
  if (!outcome.persisted_message || outcome.thread_id.empty()) {
    return;
  }
  auto thread = store_.GetThread(outcome.thread_id);
  if (!thread || !*thread || !(*thread)->group_id) {
    return;
  }
  const ThreadMessage& message = *outcome.persisted_message;
  const auto blocked = contacts_.IsAccountBlocked(message.sender_contact_id);
  const MentionVerdict verdict =
      MentionVerdictFor(message, *(*thread)->group_id, local_account, group_roster_, blocked && *blocked);
  if (verdict == MentionVerdict::Held) {
    std::lock_guard lock(held_mentions_mutex_);
    held_mentions_.push_back(HeldMention{.group_id = *(*thread)->group_id,
                                         .thread_id = outcome.thread_id,
                                         .message = message,
                                         .local_account = local_account,
                                         .held_at_ms = util::NowUnixMs()});
    return;
  }
  // Same rule as the unread count: the open chat counts too when nobody is looking at it.
  if (verdict == MentionVerdict::Us && mentions_ &&
      CountsAsUnread(outcome.thread_id, inbox_.ActiveThreadId(), AppLifecycle::IsUserAttentive())) {
    if (auto marked = mentions_->Add(outcome.thread_id, message.id, message.timestamp); !marked) {
      log().warning << "mention not marked: " << marked.error().message;
    }
  }
}

void MeshDeliveryOrchestrator::DecideHeldMentions(const std::string& group_id) {
  std::vector<HeldMention> deciding;
  {
    std::lock_guard lock(held_mentions_mutex_);
    auto split = std::stable_partition(held_mentions_.begin(), held_mentions_.end(),
                                       [&](const HeldMention& held) { return held.group_id != group_id; });
    deciding.assign(std::make_move_iterator(split), std::make_move_iterator(held_mentions_.end()));
    held_mentions_.erase(split, held_mentions_.end());
  }
  const int64_t now_ms = util::NowUnixMs();
  std::vector<HeldMention> still_held;
  for (HeldMention& held : deciding) {
    const auto blocked = contacts_.IsAccountBlocked(held.message.sender_contact_id);
    const MentionVerdict verdict =
        MentionVerdictFor(held.message, group_id, held.local_account, group_roster_, blocked && *blocked);
    if (verdict == MentionVerdict::Held) {
      if (now_ms - held.held_at_ms < kHeldMentionMaxAgeMs) {
        still_held.push_back(std::move(held));
      }
      continue;
    }
    if (verdict != MentionVerdict::Us || now_ms - held.held_at_ms >= kHeldMentionMaxAgeMs) {
      continue; // not ours after all, or too late to alert (G015 limit 3)
    }
    RelayReceiveOutcome decided;
    decided.persisted = true;
    decided.thread_id = held.thread_id;
    decided.persisted_message = held.message;
    NoteMention(decided, held.local_account);
    if (auto notice = BackgroundNoticeFor(decided, held.local_account); notice && on_background_unread_) {
      AppRuntime::PostUI([this, notice = std::move(*notice)]() mutable {
        if (on_background_unread_) {
          on_background_unread_(std::move(notice.title), std::move(notice.body), std::move(notice.thread_id),
                                notice.mentions_us);
        }
      });
    }
    log().info << "held mention decided group_id=" << group_id << " message_id=" << held.message.id;
  }
  if (!still_held.empty()) {
    std::lock_guard lock(held_mentions_mutex_);
    for (HeldMention& held : still_held) {
      held_mentions_.push_back(std::move(held));
    }
  }
}

bool MeshDeliveryOrchestrator::InboundMentionsUs(const std::string& thread_id, const ThreadMessage& message,
                                                 const std::string& local_account) {
  auto thread = store_.GetThread(thread_id);
  if (!thread || !*thread || !(*thread)->group_id) {
    return false;
  }
  const auto blocked = contacts_.IsAccountBlocked(message.sender_contact_id);
  return MessageMentionsUs(message, *(*thread)->group_id, local_account, group_roster_, blocked && *blocked);
}

} // namespace pbr
