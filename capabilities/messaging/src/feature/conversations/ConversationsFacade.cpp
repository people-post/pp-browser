#include "feature/conversations/ConversationsFacade.h"

#include "core/crypto/DataKeyVault.h"
#include "core/crypto/ProfileSecretsEngine.h"
#include "feature/conversations/GroupMentions.h"
#include "domain/content/AttachmentMetrics.h"
#include "common/chat/MessagingLimits.h"
#include "common/Utilities.h"

#include <algorithm>

#include "lib/pricing/PricingTypes.h"
#include "common/runtime/AppRuntime.h"
#include "lib/messaging/AttachmentCache.h"
#include "lib/voice/AudioContainerSniff.h"
#include "core/base/PathUtf8.h"
#include "lib/delivery/ChatPayloadCodec.h"
#include "lib/pricing/InitiationPricing.h"
#include "core/net/RegistrationClient.h"
#include "feature/account/PeopleSearch.h"
#include "core/crypto/RecoveryPhrase.h"
#include "domain/attachments/AttachmentContent.h"
#include "domain/attachments/AttachmentFetchWorkflow.h"
#include "feature/conversations/ConversationsHub.h"
#include "feature/account/ContactCardExchange.h"
#include "lib/account/ContactLocator.h"
#include "feature/delivery/PushDeviceCoordinator.h"
#include "common/Utilities.h"
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

ConversationsFacade::ConversationsFacade(ConversationsHub& hub) : hub_(hub) {}

// --- Core / lifecycle -------------------------------------------------------

MessagingView ConversationsFacade::Snapshot() {
  return ProjectMessagingView(hub_);
}

bool ConversationsFacade::HasRouter() {
  return hub_.HasRouter();
}

bool ConversationsFacade::IsInitialized() {
  return hub_.IsInitialized();
}

bool ConversationsFacade::IsMessagingReady() {
  return hub_.IsMessagingReady();
}

bool ConversationsFacade::IsMeshReady() {
  return hub_.IsMeshReady();
}

bool ConversationsFacade::DeviceOffline() {
  return hub_.NetworkOnline() == 0;
}

IThreadStore* ConversationsFacade::ThreadStore() {
  return &hub_.Store();
}

void ConversationsFacade::BindAgentInbound(AgentInboundPorts ports) {
  hub_.BindAgentInbound(std::move(ports));
}

std::string ConversationsFacade::RegistrationBackendUrl() {
  return hub_.Registration()->BaseUrl();
}

Roe<bool> ConversationsFacade::MaybeAutoRenewRegistration(const bool auto_renew_registration) {
  return pp::core::MaybeAutoRenewRegistration(*hub_.Registration(), hub_.Identity(), auto_renew_registration,
                                              hub_.RegistrationCard(), hub_.PreferredRegistrationHome());
}

Roe<std::optional<RegistrationResult>> ConversationsFacade::MaybeAutoRenewRegistrationNetworkOnly(
    const bool auto_renew_registration) {
  return pp::core::MaybeAutoRenewNetworkOnly(*hub_.Registration(), hub_.Identity(), auto_renew_registration,
                                             hub_.RegistrationCard());
}

Roe<LocalIdentity> ConversationsFacade::PersistRegistrationRenewal(const RegistrationResult& result,
                                                                   const std::string& expected_account_id) {
  return pp::core::PersistRenewal(hub_.Identity(), result, expected_account_id, hub_.PreferredRegistrationHome());
}

Roe<void> ConversationsFacade::SyncPushDevices() {
  return PushDeviceCoordinator::Register(hub_.Relays());
}

void ConversationsFacade::SetBackendSwitchPending(const bool pending) {
  PushDeviceCoordinator::OnBackendSwitchPending(hub_.Relays(), pending);
}

Roe<std::optional<SecretText>> ConversationsFacade::RecoveryPhrase(const SecretText& pin) {
  if (!hub_.IsInitialized() || hub_.Secrets() == nullptr || hub_.Secrets()->Vault() == nullptr) {
    return Error("Messaging is not ready");
  }
  // Holding the unlocked app is not enough: the phrase is the whole account. The PIN must open the vault again.
  DataKeyVault& vault = *hub_.Secrets()->Vault();
  auto vault_bytes = vault.ReadVaultFile();
  if (!vault_bytes) {
    return vault_bytes.error();
  }
  if (auto opened = DataKeyVault::UnwrapDekFromVaultBytes(*vault_bytes, vault.ProfileId(), pin.Reveal()); !opened) {
    return opened.error();
  }
  auto seed = hub_.Identity().RecoverySeed();
  if (!seed) {
    return seed.error();
  }
  if (!*seed) {
    return std::optional<SecretText>{};
  }
  auto phrase = EncodeRecoveryPhrase(**seed);
  if (!phrase) {
    return phrase.error();
  }
  return std::optional<SecretText>(std::move(*phrase));
}

bool ConversationsFacade::HasRecoveryPhrase() {
  if (!hub_.IsInitialized() || hub_.Secrets() == nullptr || !hub_.Secrets()->IsUnlocked()) {
    return false;
  }
  auto seed = hub_.Identity().RecoverySeed();
  return seed && seed->has_value();
}

Roe<LinkOffer::Shown> ConversationsFacade::BeginLinkOffer() {
  return hub_.BeginLinkOffer();
}

void ConversationsFacade::ForgetLinkOffer() {
  hub_.ForgetLinkOffer();
}

Roe<std::string> ConversationsFacade::LinkOfferCode(const std::string& scanned_or_pasted) {
  return hub_.LinkOfferCode(scanned_or_pasted);
}

Roe<ByteVector> ConversationsFacade::SealLinkReply(const std::string& scanned_or_pasted) {
  return hub_.SealLinkReply(scanned_or_pasted);
}

Roe<void> ConversationsFacade::ImportLinkDevice(const std::string& reply_scanned_or_pasted, const SecretText& pin) {
  return hub_.ImportLinkReply(reply_scanned_or_pasted, pin);
}

Roe<void> ConversationsFacade::RestoreFromRecoveryPhrase(const SecretText& phrase, const SecretText& pin,
                                                         const std::vector<std::string>& saved_copies) {
  return hub_.RestoreFromRecoveryPhrase(phrase, pin, saved_copies);
}

Roe<OwnDeviceList> ConversationsFacade::OwnDevices() {
  return hub_.OwnDevices();
}

std::vector<DeviceNameEntry> ConversationsFacade::OwnDeviceNames() {
  return hub_.OwnDeviceNames();
}

Roe<void> ConversationsFacade::RenameOwnDevice(const std::string& peer_id, const std::string& name) {
  return hub_.RenameOwnDevice(peer_id, name);
}

Roe<void> ConversationsFacade::RemoveOwnDevice(const std::string& peer_id) {
  return hub_.RemoveOwnDevice(peer_id);
}

Roe<void> ConversationsFacade::MakeMainDevice(const std::string& peer_id) {
  return hub_.MakeMainDevice(peer_id);
}

Roe<void> ConversationsFacade::StartNewDeviceList() {
  return hub_.StartNewDeviceList();
}

void ConversationsFacade::SetOnOwnDevicesChanged(std::function<void()> callback) {
  hub_.SetOnOwnDevicesChanged(std::move(callback));
}

void ConversationsFacade::SetDeviceRemovedWatch(std::function<void()> callback) {
  hub_.SetDeviceRemovedWatch(std::move(callback));
}

Roe<OurRelaysStatus> ConversationsFacade::OurRelays() {
  return hub_.OurRelays();
}

Roe<void> ConversationsFacade::AddOurRelay(const std::string& typed) {
  return hub_.AddOurRelay(typed);
}

Roe<void> ConversationsFacade::RemoveOurRelay(const std::string& origin) {
  return hub_.RemoveOurRelay(origin);
}

Roe<void> ConversationsFacade::MakeOurRelayPreferred(const std::string& origin) {
  return hub_.MakeOurRelayPreferred(origin);
}

std::vector<NodeRelayStatus> ConversationsFacade::NodeRelays() {
  return hub_.NodeRelays();
}

Roe<void> ConversationsFacade::AddNodeRelay(const std::string& text) {
  return hub_.AddNodeRelay(text);
}

Roe<void> ConversationsFacade::RemoveNodeRelay(const RelayId& relay_id) {
  return hub_.RemoveNodeRelay(relay_id);
}

DeliveryMode ConversationsFacade::Delivery() {
  return hub_.Delivery();
}

Roe<void> ConversationsFacade::SetDelivery(const DeliveryMode mode) {
  return hub_.SetDelivery(mode);
}

Roe<void> ConversationsFacade::InviteToMyRelay(const std::string& account_id, const RelayId& relay_id) {
  return hub_.InviteToMyRelay(account_id, relay_id);
}

Roe<void> ConversationsFacade::RevokeRelayInvites(const std::string& account_id, const bool delete_mail) {
  return hub_.RevokeRelayInvites(account_id, delete_mail);
}

std::vector<IssuedInvite> ConversationsFacade::RelayInvitesIssued(const RelayId& relay_id) {
  return hub_.RelayInvitesIssued(relay_id);
}

std::vector<ReceivedInvite> ConversationsFacade::PendingRelayInvites() {
  return hub_.PendingRelayInvites();
}

Roe<void> ConversationsFacade::AcceptRelayInvite(const RelayId& relay_id) {
  return hub_.AcceptRelayInvite(relay_id);
}

Roe<void> ConversationsFacade::DeclineRelayInvite(const RelayId& relay_id) {
  return hub_.DeclineRelayInvite(relay_id);
}

void ConversationsFacade::SetOnOurRelaysChanged(std::function<void()> callback) {
  hub_.SetOnOurRelaysChanged(std::move(callback));
}

Roe<std::string> ConversationsFacade::ExportAccountCopy() {
  AccountLockerWorkflow* locker = hub_.AccountLocker();
  if (!hub_.IsMessagingReady() || !locker) {
    return Error("Messaging is not ready");
  }
  return locker->ExportFileJson();
}

void ConversationsFacade::SuspendMeshColdPeers() {
  hub_.SuspendMeshColdPeers();
}

// --- Inbox ------------------------------------------------------------------

const std::string& ConversationsFacade::ActiveThreadId() {
  return hub_.Inbox().ActiveThreadId();
}

Roe<Thread> ConversationsFacade::GetActiveThread() {
  return hub_.Inbox().GetActiveThread();
}

void ConversationsFacade::IncrementUnread(const std::string& thread_id) {
  hub_.Inbox().IncrementUnread(thread_id, 1, /*even_if_active=*/true); // the caller checked it is not on screen
}

Roe<std::vector<Thread>> ConversationsFacade::ListThreads() {
  return hub_.Inbox().ListThreads();
}

void ConversationsFacade::KeepThreadListed(const std::string& thread_id) {
  hub_.Inbox().KeepListed(thread_id);
}

bool ConversationsFacade::ThreadHasLiveSession(const std::string& thread_id) {
  if (thread_id.empty() || !live_session_query_) {
    return false;
  }
  auto thread = GetThread(thread_id);
  if (!thread || !*thread) {
    return false;
  }
  return live_session_query_(**thread);
}

bool ConversationsFacade::AnySessionLive() {
  return any_session_live_query_ && any_session_live_query_();
}

void ConversationsFacade::SetAnySessionLiveQuery(std::function<bool()> query) {
  any_session_live_query_ = std::move(query);
}

void ConversationsFacade::SetLiveSessionQuery(std::function<bool(const Thread& thread)> query) {
  live_session_query_ = std::move(query);
}

Roe<Thread> ConversationsFacade::OpenThread(const std::string& thread_id) {
  auto opened = hub_.Inbox().OpenThread(thread_id);
  if (opened && opened->kind == ThreadKind::Direct) {
    // B142: opening a chat is when a changed photo or name should show; stale ones are looked up in the background.
    for (const std::string& contact_id : opened->participant_contact_ids) {
      hub_.RefreshContactProfileIfStale(contact_id);
    }
  }
  return opened;
}

Roe<void> ConversationsFacade::CloseThread(const std::string& thread_id) {
  auto closed = hub_.Inbox().CloseThread(thread_id);
  if (closed) {
    (void)hub_.ThreadPrefs().Delete(thread_id); // a deleted thread keeps no pin / mute / archive row
  }
  return closed;
}

void ConversationsFacade::ClearActiveThread() {
  hub_.Inbox().ClearActiveThread();
}

Roe<Thread> ConversationsFacade::CreateNewAiThread() {
  return hub_.Inbox().CreateNewAiThread();
}
Roe<Thread> ConversationsFacade::CreateAiThread() {
  return hub_.Inbox().CreateAiThread();
}

Roe<void> ConversationsFacade::UpdatePreview(const std::string& thread_id, const std::string& preview,
                                             const bool assistant_text) {
  return hub_.Inbox().UpdatePreview(thread_id, preview, assistant_text);
}

Roe<void> ConversationsFacade::DeleteMessageForMe(const std::string& thread_id, const std::string& message_id) {
  hub_.MeshMessaging().CancelPendingSend(message_id);
  return hub_.Inbox().DeleteMessageForMe(thread_id, message_id);
}

Roe<std::optional<ThreadMessage>> ConversationsFacade::GetMessage(const std::string& thread_id,
                                                                  const std::string& message_id) {
  return hub_.Store().GetMessage(thread_id, message_id);
}

Roe<std::vector<ThreadMessage>> ConversationsFacade::GetMessagesByGeneration(
    const std::string& thread_id, const std::vector<std::string>& generations) {
  return hub_.Store().GetMessagesByGeneration(thread_id, generations);
}

Roe<void> ConversationsFacade::DeleteMessageForEveryone(const std::string& thread_id, const std::string& message_id) {
  return hub_.DeleteMessageForEveryone(thread_id, message_id);
}

Roe<ThreadMessage> ConversationsFacade::EditMessage(const std::string& thread_id, const std::string& message_id,
                                                    const std::string& new_text, const int64_t tapped_at_ms) {
  return hub_.EditMessage(thread_id, message_id, new_text, tapped_at_ms);
}

Roe<ThreadMessage> ConversationsFacade::ResendEdit(const std::string& thread_id, const std::string& message_id) {
  return hub_.ResendEdit(thread_id, message_id);
}

bool ConversationsFacade::ChatSendHeld(const std::string& thread_id) {
  return hub_.IsMessagingReady() && hub_.MeshMessaging().ChatSendHeld(thread_id);
}

void ConversationsFacade::ResendMessageAsync(const std::string& thread_id, const std::string& message_id,
                                             std::function<void(Roe<StoredResendAnswer>)> on_done) {
  hub_.ResendMessageAsync(thread_id, message_id, std::move(on_done));
}

Roe<void> ConversationsFacade::ClearThreadHistory(const std::string& thread_id, const bool forget_memory) {
  if (auto cleared = hub_.Inbox().ClearThreadHistory(thread_id, forget_memory); !cleared) {
    return cleared.error();
  }
  // A cleared chat starts over: the next "@ai+" asks again.
  (void)ClearSharedAiConfirmed(thread_id);
  return {};
}

Roe<void> ConversationsFacade::ForgetThreadMemory(const std::string& thread_id) {
  return hub_.Inbox().ForgetThreadMemory(thread_id);
}

Roe<void> ConversationsFacade::SetThreadLocalTitle(const std::string& thread_id, const std::string& local_title) {
  return hub_.Inbox().SetThreadLocalTitle(thread_id, local_title);
}

Roe<void> ConversationsFacade::NameAiThreadFromFirstMessage(const std::string& thread_id,
                                                            const std::string& first_message) {
  return hub_.Inbox().NameAiThreadFromFirstMessage(thread_id, first_message);
}

Roe<Thread> ConversationsFacade::FindOrCreateDirectThread(const std::string& contact_id, const ThreadChannel channel) {
  return hub_.Inbox().FindOrCreateDirectThread(contact_id, channel);
}

Roe<std::vector<ThreadLocalPrefs>> ConversationsFacade::ListThreadLocalPrefs() {
  return hub_.ThreadPrefs().List();
}

Roe<ThreadLocalPrefs> ConversationsFacade::GetThreadLocalPrefs(const std::string& thread_id) {
  return hub_.ThreadPrefs().Get(thread_id);
}

Roe<void> ConversationsFacade::SetThreadLocalPrefs(const ThreadLocalPrefs& prefs) {
  return hub_.ThreadPrefs().Set(prefs);
}

void ConversationsFacade::MarkThreadRead(const std::string& thread_id) {
  hub_.Inbox().MarkThreadRead(thread_id);
}

void ConversationsFacade::NotifyThreadChanged() {
  hub_.Inbox().NotifyThreadChanged();
}

void ConversationsFacade::SetOnThreadChanged(std::function<void()> callback) {
  hub_.Inbox().SetOnThreadChanged(std::move(callback));
}

PeerDisplayLabel ConversationsFacade::ResolveThreadLabel(const Thread& thread) {
  return hub_.Inbox().ResolveThreadLabel(thread);
}

PeerDisplayLabel ConversationsFacade::ResolveSenderLabel(const std::string& sender_contact_id) {
  return hub_.Inbox().Labels().ResolveSender(sender_contact_id);
}

std::string ConversationsFacade::ContactIconPath(const std::string& contact_id) {
  if (contact_id.empty()) {
    return {};
  }
  auto contact = hub_.Contacts().Get(contact_id);
  if (!contact || !*contact) {
    return {};
  }
  if ((*contact)->remote.icon && !(*contact)->remote.icon->url.empty()) {
    hub_.EnsureContactIconCached(**contact);
  }
  return hub_.ContactIconLocalPath(**contact);
}

std::vector<TranscriptRow> ConversationsFacade::BuildTranscript(const std::string& thread_id,
                                                                const std::optional<int64_t> oldest_inclusive,
                                                                const std::optional<int64_t> newest_inclusive) {
  return hub_.Inbox().BuildTranscript(thread_id, oldest_inclusive, newest_inclusive);
}

TranscriptFacts ConversationsFacade::TranscriptFactsFor() {
  TranscriptFacts facts = hub_.Inbox().Facts();
  facts.member_name = [this](const std::string& account_id) { return MemberPublicNameOf(account_id); };
  if (auto identity = GetIdentity()) {
    facts.local_account = identity->account_id;
  }
  return facts;
}

std::string ConversationsFacade::MemberPublicNameOf(const std::string& account_id) {
  std::optional<Contact> contact;
  if (auto found = FindContactByIdentity(account_id, mesh::ContactIdKind::Account); found && *found) {
    contact = **found;
  }
  return MemberPublicName(account_id, KeptCardNickname(account_id), contact);
}

const std::string& ConversationsFacade::ProfileDataDir() const {
  return hub_.ProfileDataDir();
}

bool ConversationsFacade::HasLocalMessagesBefore(const std::string& thread_id, const int64_t before_display_order) {
  return hub_.Inbox().HasLocalMessagesBefore(thread_id, before_display_order);
}

int ConversationsFacade::SumUnread() {
  return hub_.Inbox().SumUnread();
}

std::optional<int> ConversationsFacade::SumUnreadIfKnown() {
  return hub_.Inbox().SumUnreadIfKnown();
}

// --- Store ------------------------------------------------------------------

Roe<std::optional<Thread>> ConversationsFacade::GetThread(const std::string& thread_id) {
  return hub_.Store().GetThread(thread_id);
}

Roe<std::vector<ThreadMessage>> ConversationsFacade::GetMessagesPage(const std::string& thread_id,
                                                                     const std::optional<int64_t> before,
                                                                     const int limit) {
  return hub_.Store().GetMessagesPage(thread_id, before, limit);
}

Roe<std::vector<ThreadMessage>> ConversationsFacade::GetMessages(const std::string& thread_id) {
  return hub_.Store().GetMessages(thread_id);
}

Roe<ThreadMessage> ConversationsFacade::AppendMessage(const ThreadMessage& message) {
  return hub_.Store().AppendMessage(message);
}

Roe<bool> ConversationsFacade::UpdateMessage(const ThreadMessage& message) {
  return hub_.Store().UpdateMessage(message);
}

Roe<uint32_t> ConversationsFacade::GetChatTargetSessionEpoch(const std::string& thread_id) {
  return hub_.Store().GetChatTargetSessionEpoch(thread_id);
}

Roe<PeerSyncState> ConversationsFacade::GetPeerSyncState(const std::string& thread_id, const uint32_t epoch) {
  return hub_.Store().GetPeerSyncState(thread_id, epoch);
}

// --- P2P --------------------------------------------------------------------

void ConversationsFacade::MaybeTailSync(const std::string& thread_id) {
  hub_.MeshMessaging().MaybeTailSync(thread_id);
}

Roe<ThreadMessage> ConversationsFacade::SendUserMessage(const std::string& thread_id, const std::string& text,
                                                        SendRelayOptions opts) {
  return hub_.MeshMessaging().SendUserMessage(thread_id, text, opts);
}

Roe<ThreadMessage> ConversationsFacade::SendGroupMessage(const std::string& thread_id, const std::string& text,
                                                         SendRelayOptions opts) {
  return hub_.MeshMessaging().SendGroupMessage(thread_id, text, opts);
}

Roe<ThreadMessage> ConversationsFacade::SendGroupText(const std::string& thread_id, const std::string& text,
                                                      std::vector<TextSpan> spans) {
  if (auto checked = text_spans::CheckStructure(spans); !checked) {
    return checked.error();
  }
  spans = text_spans::KeepValidRanges(text, std::move(spans));
  SendRelayOptions opts;
  if (!spans.empty()) {
    opts.payload_json = text_spans::ToPayloadJson(text, spans);
  }
  return hub_.MeshMessaging().SendGroupMessage(thread_id, text, opts);
}

std::set<std::string> ConversationsFacade::ThreadsWithMentions() {
  IThreadMentionsStore* mentions = hub_.ThreadMentions();
  if (!mentions) {
    return {};
  }
  auto threads = mentions->Threads();
  return threads ? std::move(*threads) : std::set<std::string>{};
}

std::map<std::string, int> ConversationsFacade::MentionCounts() {
  IThreadMentionsStore* mentions = hub_.ThreadMentions();
  if (!mentions) {
    return {};
  }
  auto counts = mentions->Counts();
  return counts ? std::move(*counts) : std::map<std::string, int>{};
}

std::optional<std::string> ConversationsFacade::OldestMention(const std::string& thread_id) {
  IThreadMentionsStore* mentions = hub_.ThreadMentions();
  if (!mentions) {
    return std::nullopt;
  }
  auto oldest = mentions->Oldest(thread_id);
  return oldest ? *oldest : std::nullopt;
}

std::optional<IThreadMentionsStore::Mention> ConversationsFacade::LatestMention() {
  IThreadMentionsStore* mentions = hub_.ThreadMentions();
  if (!mentions) {
    return std::nullopt;
  }
  auto latest = mentions->Latest();
  return latest ? *latest : std::nullopt;
}

Roe<ThreadMessage> ConversationsFacade::ShareContact(const std::string& thread_id, const std::string& contact_id) {
  return hub_.ShareContact(thread_id, contact_id);
}

ContactShareResult ConversationsFacade::ShareContactStaged(const std::string& thread_id,
                                                           const std::string& contact_id) {
  return hub_.ShareContactStaged(thread_id, contact_id);
}

Roe<std::string> ConversationsFacade::OwnContactLocator() {
  return hub_.OwnContactLocator();
}

void ConversationsFacade::AddContactFromLocator(const std::string& text,
                                                std::function<void(Roe<ContactCardExchange::LocatorAdded>)> done) {
  if (!hub_.IsInitialized()) {
    done(Error("Messaging not ready"));
    return;
  }
  auto locator = FindContactLocator(text);
  if (!locator) {
    done(locator.error());
    return;
  }
  hub_.ContactCards().AddFromLocator(*locator, std::move(done));
}

Roe<Contact> ConversationsFacade::AddContactFromCard(const std::string& thread_id, const std::string& message_id) {
  if (!hub_.IsInitialized()) {
    return Error("Messaging not ready");
  }
  auto message = GetMessage(thread_id, message_id);
  if (!message || !*message || (*message)->content_type != ChatContentType::ContactCard) {
    return Error("Not a contact card");
  }
  auto fields = ChatPayloadCodec::DecodeContactCardJson((*message)->payload_json);
  if (!fields) {
    return fields.error();
  }
  return hub_.ContactCards().Add(*fields, util::NowUnixMs());
}

Roe<std::string> ConversationsFacade::CheckContactCard(const ChatContactCardFields& card) {
  return ContactCardExchange::Check(card, util::NowUnixMs());
}

void ConversationsFacade::RefreshContactCard(const std::string& contact_id, std::function<void(bool kept)> done) {
  auto contact = hub_.IsInitialized() ? GetContact(contact_id) : Roe<std::optional<Contact>>(std::optional<Contact>());
  if (!contact || !*contact) {
    done(false);
    return;
  }
  hub_.ContactCards().RefreshIfMissing(**contact, std::move(done));
}

Roe<ThreadMessage> ConversationsFacade::SendReaction(const std::string& thread_id, const std::string& target_message_id,
                                                     const std::string& emoji) {
  return hub_.MeshMessaging().SendReaction(thread_id, target_message_id, emoji);
}

Roe<ThreadMessage> ConversationsFacade::ClearReaction(const std::string& thread_id,
                                                      const std::string& target_message_id, const std::string& emoji) {
  return hub_.MeshMessaging().ClearReaction(thread_id, target_message_id, emoji);
}

void ConversationsFacade::SetOnMessagesChanged(std::function<void()> callback) {
  hub_.MeshMessaging().SetOnMessagesChanged(std::move(callback));
}

void ConversationsFacade::SetOnDeliveryNotice(std::function<void(const DeliveryNotice&)> callback) {
  hub_.MeshMessaging().SetOnDeliveryNotice(std::move(callback));
}

void ConversationsFacade::SetOnInboundMessage(std::function<void(std::string, std::string)> callback) {
  hub_.MeshMessaging().SetOnInboundMessage(std::move(callback));
}

std::optional<std::string> ConversationsFacade::ThreadOfInbound(const std::string& id) const {
  return hub_.MeshMessaging().ThreadOfInbound(id);
}

void ConversationsFacade::SetOnBackgroundUnread(
    std::function<void(std::string, std::string, std::string, bool)> callback) {
  hub_.MeshMessaging().SetOnBackgroundUnread(std::move(callback));
}

void ConversationsFacade::SyncInboxFromWake(const bool force) {
  hub_.MeshMessaging().SyncInboxFromWake(force);
}

std::optional<int64_t> ConversationsFacade::SendStartedMs(const std::string& message_id) {
  return hub_.MeshMessaging().SendStartedMs(message_id);
}

void ConversationsFacade::TailSyncActiveE2eThread() {
  hub_.MeshMessaging().TailSyncActiveE2eThread();
}

void ConversationsFacade::WarmPeerForThread(const std::string& thread_id) {
  hub_.MeshMessaging().WarmPeerForThread(thread_id);
}

ThreadPeerLinkView ConversationsFacade::GetThreadPeerLink(const std::string& thread_id) {
  return hub_.MeshMessaging().GetThreadPeerLink(thread_id);
}

void ConversationsFacade::RetryPeerDial(const std::string& thread_id) {
  hub_.MeshMessaging().RetryPeerDial(thread_id);
}

void ConversationsFacade::ScrollBackfill(const std::string& thread_id,
                                         std::function<void(Roe<ChatSyncResult>)> on_done) {
  hub_.MeshMessaging().ScrollBackfill(thread_id, std::move(on_done));
}

void ConversationsFacade::SyncWithPeer(const std::string& thread_id, std::function<void(Roe<ChatSyncResult>)> on_done) {
  hub_.MeshMessaging().SyncWithPeer(thread_id, std::move(on_done));
}

void ConversationsFacade::RetryGapSync(const std::string& thread_id, std::function<void(Roe<ChatSyncResult>)> on_done) {
  hub_.MeshMessaging().RetryGapSync(thread_id, std::move(on_done));
}

Roe<uint32_t> ConversationsFacade::StartNewSecureChat(const std::string& thread_id) {
  return hub_.MeshMessaging().StartNewSecureChat(thread_id);
}

Roe<void> ConversationsFacade::PauseIntegrityOnly(const std::string& thread_id) {
  return hub_.MeshMessaging().PauseIntegrityOnly(thread_id);
}

Roe<PskExportView> ConversationsFacade::EnsurePskGenerated(const std::string& thread_id) {
  return hub_.MeshMessaging().EnsurePskGenerated(thread_id);
}

Roe<PskExportView> ConversationsFacade::GetPskExportView(const std::string& thread_id) {
  return hub_.MeshMessaging().GetPskExportView(thread_id);
}

Roe<PskSessionStatus> ConversationsFacade::GetPskStatus(const std::string& thread_id) {
  return hub_.MeshMessaging().GetPskStatus(thread_id);
}

Roe<void> ConversationsFacade::ImportPskBundleJson(const std::string& thread_id, const std::string& bundle_json) {
  return hub_.MeshMessaging().ImportPskBundleJson(thread_id, bundle_json);
}

Roe<void> ConversationsFacade::ImportPskRawBase64(const std::string& thread_id, const std::string& raw_b64) {
  return hub_.MeshMessaging().ImportPskRawBase64(thread_id, raw_b64);
}

Roe<void> ConversationsFacade::MarkPskVerified(const std::string& thread_id) {
  return hub_.MeshMessaging().MarkPskVerified(thread_id);
}

Roe<std::string> ConversationsFacade::RotatePskAndExportBundle(const std::string& thread_id) {
  return hub_.MeshMessaging().RotatePskAndExportBundle(thread_id);
}

Roe<void> ConversationsFacade::LockPublicThreadToThisDevice(const std::string& thread_id) {
  return hub_.MeshMessaging().LockPublicThreadToThisDevice(thread_id);
}

Roe<PublicKeyScope> ConversationsFacade::GetPublicKeyScope(const std::string& thread_id) {
  return hub_.MeshMessaging().GetPublicKeyScope(thread_id);
}

Roe<bool> ConversationsFacade::CanLockPublicToThisDevice(const std::string& thread_id) {
  return hub_.MeshMessaging().CanLockPublicToThisDevice(thread_id);
}

void ConversationsFacade::SetSupportAccountId(std::string account_id) {
  hub_.MeshMessaging().SetSupportAccountId(std::move(account_id));
}

std::string ConversationsFacade::SupportAccountId() {
  return hub_.MeshMessaging().SupportAccountId();
}

void ConversationsFacade::RegisterContactDirectEndpoints(const Contact& contact) {
  hub_.MeshMessaging().RegisterContactDirectEndpoints(contact);
}

void ConversationsFacade::RegisterPeerKeysFromDirectory(const mesh::DirectoryHit& hit) {
  hub_.MeshMessaging().RegisterPeerKeysFromDirectory(hit);
}

Roe<Contact> ConversationsFacade::AddContactFromDirectoryHit(const mesh::DirectoryHit& hit) {
  return hub_.Contacts().AddFromDirectoryHit(hit);
}

Roe<void> ConversationsFacade::SetContactTrust(const std::string& contact_id, const TrustLevel level) {
  auto contact = hub_.Contacts().Get(contact_id);
  if (!contact) {
    return contact.error();
  }
  if (!*contact) {
    return Error("Contact not found");
  }
  Contact updated = **contact;
  updated.local.trust = level;
  SyncContactMirrors(updated);
  if (auto saved = hub_.Contacts().Upsert(updated); !saved) {
    return saved.error();
  }
  return {};
}

Roe<RelayDeleteResult> ConversationsFacade::ClearUndeliveredOlderThan(const int older_than_days) {
  return hub_.MeshMessaging().ClearUndeliveredOlderThan(older_than_days);
}

// --- Groups -----------------------------------------------------------------

Roe<void> ConversationsFacade::DismissLocalGroup(const std::string& group_id) {
  return hub_.Groups().DismissLocalGroup(group_id);
}

Roe<void> ConversationsFacade::DissolveGroup(const std::string& group_id) {
  return hub_.Groups().DissolveGroup(group_id);
}

bool ConversationsFacade::IsGroupDissolved(const std::string& group_id) {
  return hub_.Groups().IsDissolved(group_id);
}

Roe<bool> ConversationsFacade::IsLocalOwner(const std::string& group_id) {
  return hub_.Groups().IsLocalOwner(group_id);
}

Roe<std::vector<GroupRosterMember>> ConversationsFacade::ListGroupRoster(const std::string& group_id) {
  return hub_.Groups().ListRoster(group_id);
}

bool ConversationsFacade::IsMemberUnreachable(const std::string& group_id, const std::string& member_identity) {
  return hub_.Groups().IsMemberUnreachable(group_id, member_identity);
}

Roe<void> ConversationsFacade::LeaveGroup(const std::string& group_id) {
  return hub_.Groups().LeaveGroup(group_id);
}

Roe<void> ConversationsFacade::LeaveAsOwner(const std::string& group_id, const std::string& new_owner_identity) {
  return hub_.Groups().LeaveAsOwner(group_id, new_owner_identity);
}

Roe<std::string> ConversationsFacade::OwnerIdentity(const std::string& group_id) {
  return hub_.Groups().OwnerIdentity(group_id);
}

std::string ConversationsFacade::KeptCardNickname(const std::string& account_id) {
  return hub_.KeptCardNickname(account_id);
}

bool ConversationsFacade::IsOwnerUnreachable(const std::string& group_id) {
  return hub_.Groups().IsOwnerUnreachable(group_id);
}

Roe<void> ConversationsFacade::RenameGroupShared(const std::string& group_id, const std::string& title) {
  return hub_.Groups().RenameGroupShared(group_id, title);
}

Roe<void> ConversationsFacade::RemoveMemberByIdentity(const std::string& group_id, const std::string& member_identity) {
  return hub_.Groups().RemoveMemberByIdentity(group_id, member_identity);
}

Roe<void> ConversationsFacade::SetMemberRole(const std::string& group_id, const std::string& member_identity,
                                             const MemberRole role) {
  return hub_.Groups().SetMemberRole(group_id, member_identity, role);
}

Roe<void> ConversationsFacade::SetGroupPreset(const std::string& group_id, const GroupPreset preset) {
  return hub_.Groups().SetGroupPreset(group_id, preset);
}

Roe<GroupPreset> ConversationsFacade::GroupPresetOf(const std::string& group_id) {
  return hub_.Groups().GroupPresetOf(group_id);
}

std::optional<MemberRole> ConversationsFacade::LocalGroupRole(const std::string& group_id) {
  return hub_.Groups().LocalRole(group_id);
}

std::vector<std::string> ConversationsFacade::GroupMembersAddedBy(const std::string& group_id,
                                                                  const std::string& account) {
  return hub_.Groups().MembersAddedBy(group_id, account);
}

std::vector<std::string> ConversationsFacade::GroupAccountsRemovedBy(const std::string& group_id,
                                                                     const std::string& account) {
  return hub_.Groups().AccountsRemovedBy(group_id, account);
}

Roe<size_t> ConversationsFacade::RemoveEveryoneAddedBy(const std::string& group_id, const std::string& account) {
  auto removed = hub_.Groups().RemoveEveryoneAddedBy(group_id, account);
  NotifyThreadChanged();
  return removed;
}

Roe<size_t> ConversationsFacade::ReinviteEveryoneRemovedBy(const std::string& group_id, const std::string& account) {
  return hub_.Groups().ReinviteEveryoneRemovedBy(group_id, account);
}

Roe<void> ConversationsFacade::InviteIdentity(const std::string& group_id, const std::string& account) {
  if (auto contact = FindContactByIdentity(account, mesh::ContactIdKind::Account); contact && *contact) {
    return InviteMember(group_id, (*contact)->id);
  }
  return hub_.Groups().InviteByIdentity(group_id, account);
}

namespace {

constexpr const char kLinksNotReady[] = "Messaging is not ready";

} // namespace

Roe<GroupInviteLinkWorkflow::MadeLink> ConversationsFacade::MakeInviteLink(const std::string& group_id,
                                                                           const uint64_t max_uses,
                                                                           const int64_t lifetime_ms) {
  GroupInviteLinkWorkflow* links = hub_.GroupLinksOrNull();
  if (!links) {
    return Error(kLinksNotReady);
  }
  return links->MakeLink(group_id, max_uses, lifetime_ms);
}

Roe<void> ConversationsFacade::RevokeInviteLink(const std::string& group_id, const std::string& link_id) {
  GroupInviteLinkWorkflow* links = hub_.GroupLinksOrNull();
  if (!links) {
    return Error(kLinksNotReady);
  }
  return links->RevokeLink(group_id, link_id);
}

std::vector<GroupLinkRow> ConversationsFacade::GroupInviteLinks(const std::string& group_id) {
  GroupInviteLinkWorkflow* links = hub_.GroupLinksOrNull();
  return links ? links->LiveLinks(group_id) : std::vector<GroupLinkRow>{};
}

std::optional<GroupLinkRow> ConversationsFacade::OwnInviteLink(const std::string& group_id) {
  GroupInviteLinkWorkflow* links = hub_.GroupLinksOrNull();
  return links ? links->OwnLiveLink(group_id) : std::nullopt;
}

Roe<std::string> ConversationsFacade::AskToJoinByLink(const std::string& link_text) {
  GroupInviteLinkWorkflow* links = hub_.GroupLinksOrNull();
  if (!links) {
    return Error(kLinksNotReady);
  }
  return links->AskToJoin(link_text);
}

Roe<Thread> ConversationsFacade::ConfirmJoinByLink(const std::string& request_id) {
  GroupInviteLinkWorkflow* links = hub_.GroupLinksOrNull();
  if (!links) {
    return Error(kLinksNotReady);
  }
  return links->ConfirmJoin(request_id);
}

void ConversationsFacade::CancelJoinByLink(const std::string& request_id) {
  if (GroupInviteLinkWorkflow* links = hub_.GroupLinksOrNull()) {
    links->CancelJoin(request_id);
  }
}

std::optional<GroupJoinState> ConversationsFacade::JoinByLinkState(const std::string& request_id) {
  GroupInviteLinkWorkflow* links = hub_.GroupLinksOrNull();
  return links ? links->JoinState(request_id) : std::nullopt;
}

std::vector<std::string> ConversationsFacade::ListUnreachableMembers(const std::string& group_id) {
  return hub_.Groups().ListUnreachable(group_id);
}

Roe<void> ConversationsFacade::InviteMember(const std::string& group_id, const std::string& contact_id) {
  auto roster = hub_.Groups().ListRoster(group_id);
  if (!roster) {
    return roster.error();
  }
  // A re-invite (already on the roster) takes no new seat.
  std::vector<std::string> contact_keys{contact_id};
  if (auto contact = GetContact(contact_id); contact && *contact) {
    for (const mesh::ContactId& id : (*contact)->ids) {
      contact_keys.push_back(id.value);
    }
  }
  const bool on_roster = std::any_of(roster->begin(), roster->end(), [&](const GroupRosterMember& member) {
    return std::find(contact_keys.begin(), contact_keys.end(), member.contact_id) != contact_keys.end() ||
           std::find(contact_keys.begin(), contact_keys.end(), member.member_identity) != contact_keys.end();
  });
  if (!on_roster) {
    if (auto room = CheckGroupHasRoom(roster->size()); !room) {
      return room.error();
    }
  }
  return hub_.Groups().InviteMember(group_id, contact_id);
}

void ConversationsFacade::InviteMembersAsync(const std::string& group_id, std::vector<std::string> contact_ids,
                                             std::function<void(GroupInviteBatchResult)> done) {
  AppRuntime::PostWorkerAndReplyOnUI<GroupInviteBatchResult>(
      WorkerLane::Normal,
      [this, group_id, contact_ids = std::move(contact_ids)]() {
        return InviteEach(contact_ids, [&](const std::string& contact_id) -> Roe<void> {
          // Locked or quitting while the batch runs: the rest are not sent.
          if (AppRuntime::IsShuttingDown() || !hub_.IsInitialized()) {
            return Error("Messaging not ready");
          }
          return InviteMember(group_id, contact_id);
        });
      },
      [done = std::move(done)](GroupInviteBatchResult result) {
        if (done) {
          done(std::move(result));
        }
      });
}

// --- Identity / contacts / directory ----------------------------------------

std::optional<LocalIdentity> ConversationsFacade::GetIdentity() {
  if (auto identity = hub_.Identity().Get()) {
    return *identity;
  }
  return std::nullopt;
}

Roe<std::optional<Contact>> ConversationsFacade::FindContactByIdentity(const std::string& identity,
                                                                       const mesh::ContactIdKind kind) {
  return hub_.Contacts().FindByIdentity(identity, kind);
}

Roe<std::optional<Contact>> ConversationsFacade::GetContact(const std::string& contact_id) {
  return hub_.Contacts().Get(contact_id);
}

std::optional<mesh::DirectoryHit> ConversationsFacade::GetDirectoryShadow(const std::string& peer_id) {
  return hub_.DirectoryShadows().Get(peer_id);
}

void ConversationsFacade::EnsureDirectoryLookup(const std::string& peer_id) {
  hub_.DirectoryShadows().EnsureLookup(peer_id);
}

// --- Actions ----------------------------------------------------------------

Roe<std::optional<std::string>> ConversationsFacade::DispatchAction(const std::string& payload_json) {
  return hub_.Actions().Dispatch(payload_json);
}

void ConversationsFacade::DispatchActionAsync(const std::string& payload_json,
                                              std::function<void(Roe<std::optional<std::string>>)> done) {
  hub_.Actions().DispatchAsync(payload_json, std::move(done));
}

void ConversationsFacade::SetOnActionMessage(std::function<void(const ActionNotice& notice)> callback) {
  hub_.Actions().SetOnActionMessage(std::move(callback));
}

// --- Router -----------------------------------------------------------------

Roe<void> ConversationsFacade::RouteMessage(const std::string& thread_id, const std::string& text,
                                            std::optional<std::string> user_payload) {
  if (!hub_.HasRouter()) {
    return Error("Messaging not ready");
  }
  return hub_.Router().Route(thread_id, text, std::move(user_payload));
}

bool ConversationsFacade::ExpectsAgentWork(const std::string& thread_id, const std::string& text,
                                           const std::optional<std::string>& user_payload) {
  return hub_.HasRouter() && hub_.Router().ExpectsAgentWork(thread_id, text, user_payload);
}

void ConversationsFacade::SetOnLocalAction(
    std::function<void(const std::string&, const std::optional<std::string>&)> callback) {
  hub_.Router().SetOnLocalAction(std::move(callback));
}

void ConversationsFacade::SetSharedAiConfirmCallback(MessageRouter::SharedAiConfirmCallback callback) {
  hub_.Router().SetSharedAiConfirmCallback(std::move(callback));
}

Roe<void> ConversationsFacade::RouteConfirmedSharedAi(const std::string& thread_id, const std::string& text) {
  if (!hub_.HasRouter()) {
    return Error("Router not ready");
  }
  return hub_.Router().RouteConfirmedSharedAi(thread_id, text);
}

bool ConversationsFacade::NeedsSharedAiConfirmFor(const std::string& thread_id, const std::string& text) const {
  return hub_.HasRouter() && hub_.Router().NeedsSharedAiConfirmFor(thread_id, text);
}

void ConversationsFacade::MarkSharedAiConfirmed(const std::string& thread_id) {
  hub_.Router().MarkSharedAiConfirmed(thread_id);
  // Kept per chat, so the next session does not ask again. A failed write leaves the tick for this session only.
  if (auto prefs = hub_.ThreadPrefs().Get(thread_id); prefs && !prefs->share_ai_confirmed) {
    prefs->share_ai_confirmed = true;
    (void)hub_.ThreadPrefs().Set(*prefs);
  }
}

Roe<void> ConversationsFacade::ClearSharedAiConfirmed(const std::string& thread_id) {
  hub_.Router().ClearSharedAiConfirmed(thread_id);
  auto prefs = hub_.ThreadPrefs().Get(thread_id);
  if (!prefs) {
    return prefs.error();
  }
  if (!prefs->share_ai_confirmed) {
    return {};
  }
  prefs->share_ai_confirmed = false;
  return hub_.ThreadPrefs().Set(*prefs);
}

bool ConversationsFacade::PeerNeedsNewerApp(const std::string& account) {
  auto* mesh = hub_.MeshMessagingOrNull();
  return mesh && !account.empty() && mesh->PeerNeedsNewerApp(account);
}

bool ConversationsFacade::IsInitiationOutboundBlocked(const std::string& peer_identity) {
  if (peer_identity.empty()) {
    return false;
  }
  auto* store = hub_.InitiationBilling();
  if (!store || store->IsOpen(peer_identity)) {
    return false;
  }
  const int64_t offer = InitiationPricing::DefaultOfferForFloor(store->Get(peer_identity).floor_minor);
  return !CanPayAmount(offer);
}

int64_t ConversationsFacade::InitiationFloorOf(const std::string& peer_identity) {
  auto* store = hub_.InitiationBilling();
  return store && !peer_identity.empty() ? store->Get(peer_identity).floor_minor : 0;
}

Roe<void> ConversationsFacade::SendChargeRequired(const std::string& peer_identity,
                                                  const std::optional<int64_t> floor_minor) {
  return hub_.SendChargeRequired(peer_identity, floor_minor);
}

Roe<PaymentPromise> ConversationsFacade::CreatePaymentPromiseOffer(const PaymentPromiseLifecycle::OfferParams& params) {
  return hub_.CreatePaymentPromiseOffer(params);
}

Roe<PaymentPromise> ConversationsFacade::CreatePaymentPromiseOfferForThread(
    const std::string& thread_id, PaymentPromiseLifecycle::OfferParams params) {
  return hub_.CreatePaymentPromiseOfferForThread(thread_id, std::move(params));
}

Roe<PaymentPromise> ConversationsFacade::AcceptPaymentPromise(const std::string& promise_id) {
  return hub_.AcceptPaymentPromise(promise_id);
}

Roe<PaymentPromise> ConversationsFacade::MarkPaymentPromiseDelivering(const std::string& promise_id) {
  return hub_.MarkPaymentPromiseDelivering(promise_id);
}

Roe<PaymentPromise> ConversationsFacade::RecordPaymentPromiseOutcome(const std::string& promise_id,
                                                                     const PaymentPromiseState outcome,
                                                                     const std::string& note) {
  return hub_.RecordPaymentPromiseOutcome(promise_id, outcome, note);
}

Roe<void> ConversationsFacade::AvoidPaymentPromiseCounterparty(const std::string& promise_id) {
  return hub_.AvoidPaymentPromiseCounterparty(promise_id);
}

Roe<std::vector<PaymentPromise>> ConversationsFacade::ListPaymentPromises() {
  return hub_.ListPaymentPromises();
}

Roe<std::optional<PaymentPromise>> ConversationsFacade::GetPaymentPromise(const std::string& promise_id) {
  return hub_.GetPaymentPromise(promise_id);
}

Roe<std::vector<PaymentPromise>> ConversationsFacade::ListPendingInboundPaymentPromises() {
  return hub_.ListPendingInboundPaymentPromises();
}

Roe<std::optional<PaymentPromise>> ConversationsFacade::GetPendingInboundPaymentPromise(const std::string& promise_id) {
  return hub_.GetPendingInboundPaymentPromise(promise_id);
}

Roe<PaymentPromise> ConversationsFacade::AcceptInboundPaymentPromise(const std::string& promise_id) {
  return hub_.AcceptInboundPaymentPromise(promise_id);
}

Roe<bool> ConversationsFacade::IgnoreInboundPaymentPromise(const std::string& promise_id) {
  return hub_.IgnoreInboundPaymentPromise(promise_id);
}

bool ConversationsFacade::ShouldAvoidPaymentCounterparty(const std::string& other_account_id) {
  return hub_.ShouldAvoidPaymentCounterparty(other_account_id);
}

Roe<ThreadMessage> ConversationsFacade::BuildPaymentPromiseControlMessage(const std::string& thread_id,
                                                                          const PaymentPromiseControlType type,
                                                                          const PaymentPromise& promise,
                                                                          const std::string& body_text) {
  return hub_.BuildPaymentPromiseControlMessage(thread_id, type, promise, body_text);
}

// --- Settings / profile helpers ---------------------------------------------

ProfileIdentityView ConversationsFacade::LoadProfileIdentityView() {
  return hub_.LoadProfileIdentityView();
}

Roe<void> ConversationsFacade::SaveProfileNickname(const std::string& nickname) {
  return hub_.SaveProfileNickname(nickname);
}

Roe<void> ConversationsFacade::RegisterIdentity(const std::string& nickname) {
  return hub_.RegisterIdentity(nickname);
}

Roe<RegistrationJob> ConversationsFacade::BeginRegistration(const std::string& nickname) {
  return hub_.BeginRegistration(nickname);
}

Roe<RegistrationResult> ConversationsFacade::RunRegistration(const RegistrationJob& job) {
  return ConversationsHub::RunRegistration(job);
}

Roe<void> ConversationsFacade::FinishRegistration(const RegistrationResult& result, const std::string& account_id) {
  return hub_.FinishRegistration(result, account_id);
}

Roe<void> ConversationsFacade::UploadProfileIcon(const PreparedProfileIcon& icon) {
  return hub_.UploadProfileIcon(icon);
}

Roe<void> ConversationsFacade::ClearProfileIcon() {
  return hub_.ClearProfileIcon();
}

Roe<BlobQuotaRecoveryPlan> ConversationsFacade::PlanRelayQuotaRecovery(const Error& quota_error) {
  return hub_.PlanRelayQuotaRecovery(quota_error);
}

Roe<void> ConversationsFacade::DeleteRelayFileById(const std::string& blob_id) {
  return hub_.DeleteRelayFileById(blob_id);
}

void ConversationsFacade::RequestAttachmentDownload(const std::string& thread_id, const std::string& message_id) {
  hub_.RequestAttachmentDownload(thread_id, message_id);
}

void ConversationsFacade::CancelAttachmentDownload(const std::string& thread_id, const std::string& message_id) {
  hub_.CancelAttachmentDownload(thread_id, message_id);
}

void ConversationsFacade::ListStoredAttachmentsAsync(std::function<void(std::vector<StoredAttachmentItem>)> done) {
  AppRuntime::PostWorkerAndReplyOnUI<std::vector<StoredAttachmentItem>>(
      WorkerLane::Normal,
      [this]() -> std::vector<StoredAttachmentItem> {
        if (AppRuntime::IsShuttingDown() || !hub_.IsInitialized()) {
          return {};
        }
        return hub_.ListStoredAttachments();
      },
      [done = std::move(done)](std::vector<StoredAttachmentItem> items) {
        if (done) {
          done(std::move(items));
        }
      });
}

void ConversationsFacade::ReleasableAttachmentBytesAsync(std::vector<StoredAttachmentRef> items,
                                                         std::function<void(uint64_t)> done) {
  AppRuntime::PostWorkerAndReplyOnUI<uint64_t>(
      WorkerLane::Normal,
      [this, items = std::move(items)]() -> uint64_t {
        if (AppRuntime::IsShuttingDown() || !hub_.IsInitialized()) {
          return 0;
        }
        return hub_.ReleasableAttachmentBytes(items);
      },
      [done = std::move(done)](const uint64_t bytes) {
        if (done) {
          done(bytes);
        }
      });
}

void ConversationsFacade::DeleteLocalAttachmentsAsync(std::vector<StoredAttachmentRef> items,
                                                      std::function<void(StoredAttachmentDeleteResult)> done) {
  AppRuntime::PostWorkerAndReplyOnUI<StoredAttachmentDeleteResult>(
      WorkerLane::Normal,
      [this, items = std::move(items)]() mutable -> StoredAttachmentDeleteResult {
        StoredAttachmentDeleteResult result;
        if (AppRuntime::IsShuttingDown() || !hub_.IsInitialized()) {
          return result;
        }
        hub_.DeleteLocalAttachments(std::move(items), [&result](StoredAttachmentDeleteResult done_result) {
          result = done_result; // called on this worker before DeleteLocalAttachments returns
        });
        return result;
      },
      [done = std::move(done)](StoredAttachmentDeleteResult result) {
        if (done) {
          done(result);
        }
      });
}

void ConversationsFacade::MessageStoreBytesAsync(std::function<void(uint64_t)> done) {
  AppRuntime::PostWorkerAndReplyOnUI<uint64_t>(
      WorkerLane::Normal,
      [this]() -> uint64_t {
        if (AppRuntime::IsShuttingDown() || !hub_.IsInitialized()) {
          return 0;
        }
        return hub_.MessageStoreBytes();
      },
      [done = std::move(done)](const uint64_t bytes) {
        if (done) {
          done(bytes);
        }
      });
}

void ConversationsFacade::SetOnStoredAttachmentsChanged(std::function<void()> callback) {
  hub_.SetOnStoredAttachmentsChanged(std::move(callback));
}

void ConversationsFacade::SetOnGridThumbnailReady(
    std::function<void(const std::string& thread_id, const std::vector<uint8_t>& content_hash)> callback) {
  hub_.SetOnGridThumbnailReady(std::move(callback));
}

void ConversationsFacade::RequestGridThumbnail(const std::string& thread_id, const std::vector<uint8_t>& content_hash,
                                               const std::string& mime, const uint64_t page_generation) {
  hub_.RequestGridThumbnail(thread_id, content_hash, mime, page_generation);
}

void ConversationsFacade::CancelGridThumbnails(const uint64_t page_generation) {
  hub_.CancelGridThumbnails(page_generation);
}

void ConversationsFacade::SetOnChatPreviewDone(
    std::function<void(const std::string& thread_id, const std::vector<uint8_t>& content_hash, bool made)> callback) {
  hub_.SetOnChatPreviewDone(std::move(callback));
}

void ConversationsFacade::SetOnAttachmentProgress(
    std::function<void(const std::map<std::string, int>& percents)> callback) {
  hub_.SetOnAttachmentProgress(std::move(callback));
}

int ConversationsFacade::AttachmentProgressForKey(const std::string& key) const {
  return hub_.AttachmentProgressForKey(key);
}

bool ConversationsFacade::TakeAttachmentChange() {
  return hub_.TakeAttachmentChange();
}

void ConversationsFacade::CancelChatPreviews() {
  hub_.CancelChatPreviews();
}

std::string ConversationsFacade::GridThumbnailPath(const std::string& thread_id,
                                                   const std::vector<uint8_t>& content_hash) {
  return hub_.GridThumbnailPath(thread_id, content_hash);
}

void ConversationsFacade::SendAttachmentAsync(const std::string& thread_id, OutgoingAttachment attachment,
                                              std::function<void(Roe<ThreadMessage>)> on_done,
                                              std::function<bool(uint64_t done, uint64_t total)> progress,
                                              std::shared_ptr<const std::atomic<bool>> cancelled) {
  hub_.SendAttachmentAsync(thread_id, std::move(attachment), std::move(on_done), std::move(progress),
                           std::move(cancelled));
}

void ConversationsFacade::ResumeAttachmentAsync(const std::string& thread_id, const std::string& record_id,
                                                std::function<void(Roe<ThreadMessage>)> on_done,
                                                std::function<bool(uint64_t done, uint64_t total)> progress,
                                                std::shared_ptr<const std::atomic<bool>> cancelled) {
  hub_.ResumeAttachmentAsync(thread_id, record_id, std::move(on_done), std::move(progress), std::move(cancelled));
}

std::vector<OutgoingAttachmentRecord> ConversationsFacade::PendingOutgoingAttachments(const std::string& thread_id) {
  return hub_.PendingOutgoingAttachments(thread_id);
}

std::optional<std::vector<OutgoingAttachmentRecord>> ConversationsFacade::PendingOutgoingAttachmentsChecked(
    const std::string& thread_id) {
  return hub_.PendingOutgoingAttachmentsChecked(thread_id);
}

void ConversationsFacade::DiscardOutgoingAttachment(const std::string& record_id) {
  hub_.DiscardOutgoingAttachment(record_id);
}

void ConversationsFacade::CleanStaleAttachmentFiles() {
  hub_.CleanStaleAttachmentFiles();
}

AttachmentLimits ConversationsFacade::CurrentAttachmentLimits() const {
  return hub_.CurrentAttachmentLimits();
}

void ConversationsFacade::SetOnBlobSpaceWarning(std::function<void(int percent)> callback) {
  hub_.SetOnBlobSpaceWarning(std::move(callback));
}

void ConversationsFacade::SetOnRelayRegistrationSignal(std::function<void(RelayRegistrationSignal)> callback) {
  hub_.SetOnRelayRegistrationSignal(std::move(callback));
}

void ConversationsFacade::PublishAccountLockerSoon() {
  hub_.PublishAccountLockerSoon();
}

void ConversationsFacade::EnsureThreadAttachments(const std::string& thread_id) {
  hub_.Attachments().EnsureThreadQueued(thread_id, hub_.Store());
}

void ConversationsFacade::RetryAttachmentDownload(const std::string& thread_id, const std::string& message_id) {
  hub_.Attachments().RetryDownload(thread_id, message_id, hub_.Store());
}

namespace {
std::optional<ContentRef> AttachmentFieldsOfMessage(ConversationsHub& hub, const std::string& thread_id,
                                                    const std::string& message_id) {
  auto found = hub.Store().GetMessage(thread_id, message_id); // by id: one row, not a 10000-row scan
  if (!found || !found->has_value() || (*found)->content_type != ChatContentType::Attachment) {
    return std::nullopt;
  }
  if (auto fields = ChatPayloadCodec::DecodeAttachmentJson((*found)->payload_json)) {
    return std::move(*fields);
  }
  return std::nullopt;
}
} // namespace

std::optional<ConversationsFacade::AttachmentInfo> ConversationsFacade::AttachmentInfoForMessage(
    const std::string& thread_id, const std::string& message_id) {
  if (auto fields = AttachmentFieldsOfMessage(hub_, thread_id, message_id)) {
    return AttachmentInfo{.mime = fields->mime, .byte_length = fields->byte_length};
  }
  return std::nullopt;
}

std::optional<std::string> ConversationsFacade::AttachmentLocalPathForMessage(const std::string& thread_id,
                                                                              const std::string& message_id,
                                                                              bool* made_view) {
  if (made_view) {
    *made_view = false;
  }
  auto fields = AttachmentFieldsOfMessage(hub_, thread_id, message_id);
  if (!fields) {
    return std::nullopt;
  }
  // A view made earlier this session is just used (no work, no metric line).
  if (const std::string existing =
          AttachmentLocalPath(hub_.ProfileDataDir(), thread_id, fields->content_hash, fields->mime, fields->filename);
      !existing.empty()) {
    return existing;
  }
  // Opening decrypts the stored copy into the session view: its time, memory and failure are measured.
  const int64_t open_started_ms = util::MonotonicNowMs();
  auto view = hub_.Attachments().EnsureLocalViewPath(thread_id, fields->content_hash, fields->mime, fields->filename);
  const bool ok = view && !view->empty();
  EmitAttachmentTransferMetric("open", fields->byte_length, util::MonotonicNowMs() - open_started_ms, ok);
  if (!ok) {
    return std::nullopt;
  }
  if (made_view) {
    *made_view = true;
  }
  if (fields->byte_length > kMaxDirectAttachmentBytes) {
    hub_.Attachments().MaybeBuildPoster(thread_id, *fields, /*after_open=*/true); // a large video's first poster
  }
  return *view;
}

uint64_t ConversationsFacade::AttachmentStoredBytes(const std::vector<uint8_t>& content_hash) {
  const std::shared_ptr<CasStore> content = hub_.Content();
  return content ? AttachmentLocalBytes(*content, content_hash) : 0;
}

Roe<ByteVector> ConversationsFacade::StoredAttachmentPlaintext(const std::vector<uint8_t>& content_hash) {
  const std::shared_ptr<CasStore> content = hub_.Content();
  if (!content) {
    return Error("No content store");
  }
  const ByteVector dek = hub_.Attachments().CopyDek();
  if (dek.empty()) {
    return Error("The profile is locked");
  }
  return LoadAttachmentPlaintext(*content, content_hash, dek);
}

std::optional<std::string> ConversationsFacade::AttachmentOpenPathForMessage(const std::string& thread_id,
                                                                             const std::string& message_id,
                                                                             bool* made_view) {
  auto view = AttachmentLocalPathForMessage(thread_id, message_id, made_view);
  auto fields = view ? AttachmentFieldsOfMessage(hub_, thread_id, message_id) : std::nullopt;
  if (!fields) {
    return view;
  }
  // A sound file's name may not say what it is (an MPEG-4 file named .mp3): the link gets the real extension.
  std::string content_ext;
  if (fields->mime.rfind("audio/", 0) == 0) {
    if (const char* ext = AudioContainerExtension(SniffAudioFile(PathFromUtf8(*view)))) {
      content_ext = ext;
    }
  }
  return AttachmentNamedOpenPath(hub_.ProfileDataDir(), thread_id, fields->content_hash, fields->mime, fields->filename,
                                 *view, content_ext);
}

Roe<ConversationsFacade::StoredAiImage> ConversationsFacade::StoreAiImage(const std::string& thread_id,
                                                                          const std::vector<uint8_t>& bytes,
                                                                          const std::string& mime) {
  auto stored = hub_.Attachments().StoreLocalImage(thread_id, bytes, mime);
  if (!stored) {
    return stored.error();
  }
  return StoredAiImage{.content_hash = std::move(stored->content_hash), .view_path = std::move(stored->view_path)};
}

std::optional<std::string> ConversationsFacade::AiImageViewPath(const std::string& thread_id,
                                                                const std::vector<uint8_t>& content_hash,
                                                                const std::string& mime) {
  auto view = hub_.Attachments().EnsureLocalViewPath(thread_id, content_hash, mime, std::string());
  if (!view || view->empty()) {
    return std::nullopt;
  }
  return *view;
}

bool ConversationsFacade::AttachmentOpenNeedsConfirmForMessage(const std::string& thread_id,
                                                               const std::string& message_id) {
  auto found = hub_.Store().GetMessage(thread_id, message_id);
  if (!found || !found->has_value() || (*found)->content_type != ChatContentType::Attachment) {
    return true;
  }
  if (auto fields = ChatPayloadCodec::DecodeAttachmentJson((*found)->payload_json)) {
    const std::string path =
        AttachmentLocalPath(hub_.ProfileDataDir(), thread_id, fields->content_hash, fields->mime, fields->filename);
    return !AttachmentSafeToAutoOpen(path, fields->mime);
  }
  return true;
}

mesh::ReachabilitySnapshot ConversationsFacade::Reachability() {
  return hub_.Reachability();
}

void ConversationsFacade::RunReachabilityProbe(const bool try_upnp) {
  hub_.RunReachabilityProbe(try_upnp);
}

void ConversationsFacade::TryUpnpPortMapping() {
  hub_.TryUpnpPortMapping();
}

std::string ConversationsFacade::LastMeshError() {
  return hub_.LastMeshError();
}

bool ConversationsFacade::IsHelpNetworkEnabled() {
  return hub_.IsHelpNetworkEnabled();
}

// --- Messaging tools helpers ------------------------------------------------

Roe<std::vector<mesh::DirectoryHit>> ConversationsFacade::SearchPeople(const std::string& query) {
  return SearchDirectoryPeople(hub_.PeopleSearch(), query);
}

Roe<std::vector<Contact>> ConversationsFacade::SearchLocalContacts(const std::string& query) {
  return hub_.Contacts().SearchLocal(query);
}

Roe<LocalIdentity> ConversationsFacade::GetLocalIdentity() {
  return hub_.Identity().Get();
}

Roe<LocalIdentity> ConversationsFacade::UpdateLocalIdentity(const LocalIdentity& identity) {
  return hub_.Identity().Update(identity);
}

Roe<LocalIdentity> ConversationsFacade::ModifyLocalIdentity(
    const std::function<bool(LocalIdentity& identity)>& change) {
  return hub_.Identity().Modify(change);
}

Roe<LocalIdentity> ConversationsFacade::FinishAndPersistRegistration(const std::string& nickname) {
  auto registered = pp::core::FinishAndPersistRegistration(*hub_.Registration(), hub_.Identity(), nickname, {},
                                                           hub_.RegistrationCard(), hub_.PreferredRegistrationHome());
  if (registered) {
    hub_.RegisterOnOtherRelaysSoon(); // our other relays follow the preferred one (multi-relay R2)
  }
  return registered;
}

Roe<RegistrationResult> ConversationsFacade::UpdateRegisteredNickname(const std::string& nickname) {
  return pp::core::UpdateRegisteredNickname(*hub_.Registration(), hub_.Identity(), nickname);
}

Roe<void> ConversationsFacade::LeaveRelaysOnReset() {
  if (!hub_.OnlyDeviceOnAccount()) {
    // A revoke would remove the account's registration for every device: the relay gives the next registration a new,
    // empty mailbox, and what was sent before it is lost.
    return PushDeviceCoordinator::UnregisterEverywhere(hub_.Relays());
  }
  // Our other relays first (best effort, multi-relay R2), while the identity still says it is registered.
  if (const auto others = hub_.OtherRelayRegistrations()) {
    others->RevokeAll();
  }
  auto identity = hub_.Identity().Get();
  const std::string registration_id = identity ? identity->registration_id : std::string();
  return pp::core::RevokeRegistrationWithIdentity(*hub_.Registration(), hub_.Identity(), registration_id);
}

} // namespace pbr
