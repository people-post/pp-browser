#pragma once

#include "feature/conversations/QueuedResend.h"
#include "core/base/Secret.h"

#include "core/crypto/CryptoTypes.h"
#include "lib/delivery/TextSpans.h"
#include "lib/messaging/AtAiParser.h"
#include "domain/attachments/OutgoingAttachmentStore.h"
#include "domain/attachments/StoredAttachments.h"
#include "lib/messaging/AttachmentLimits.h"
#include "lib/messaging/OutgoingAttachment.h"
#include "lib/conversation/GroupTypes.h"
#include "feature/conversation/GroupInviteLinkWorkflow.h"
#include "feature/delivery/NodeRelaysWorkflow.h"
#include "feature/delivery/RelayRegistrationSignal.h"
#include "lib/delivery/OurNodeRelays.h"
#include "common/thread/IThreadStore.h"
#include "lib/delivery/SendRelayOptions.h"
#include "lib/messaging/IThreadLocalPrefsStore.h"
#include "lib/messaging/IThreadMentionsStore.h"
#include "common/chat/SyncStateTypes.h"
#include "common/thread/ThreadTypes.h"
#include "core/net/OrgBackendClients.h"
#include "core/net/RegistrationClient.h"
#include "core/net/BlobQuota.h"
#include "core/net/ProfileIconClient.h"
#include "core/people/ContactTypes.h"
#include "core/people/types/IdentityTypes.h"
#include "core/people/ProfileIdentityView.h"
#include "lib/pricing/PaymentPromiseLifecycle.h"
#include "lib/pricing/PaymentPromiseWireCodec.h"
#include "lib/pricing/PaymentPromiseTypes.h"
#include "common/Error.h"
#include "feature/conversations/ActionNotice.h"
#include "feature/account/ContactCardExchange.h"
#include "feature/conversations/ContactShareResult.h"
#include "feature/conversation/GroupInviteBatch.h"
#include "feature/conversations/AgentInboundPorts.h"
#include "feature/conversations/ChatSyncWorkflow.h"
#include "feature/conversations/MessageRouter.h"
#include "feature/conversations/MessagingUiPorts.h"
#include "feature/conversations/MeshDeliveryOrchestrator.h"
#include "feature/conversations/PeerDisplaySources.h"
#include "lib/conversation/PskSessionCoordinator.h"
#include "mesh/reachability/Reachability.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

class ConversationsHub;

/**
 * Non-owning wrapper around ConversationsHub&, held by Application and handed to
 * ChatController / chat sub-presenters and messaging tools. Replaces the
 * MessagingChatPorts mega-struct: imperative ops are real methods, event
 * subscriptions keep std::function params. Feature/chat depends only on this
 * facade, never on ConversationsHub directly.
 */
class ConversationsFacade {
public:
  explicit ConversationsFacade(ConversationsHub& hub);

  // --- Core / lifecycle -----------------------------------------------------
  MessagingView Snapshot();
  bool HasRouter();
  bool IsInitialized();
  bool IsMessagingReady();
  bool IsMeshReady();
  /** The OS reports no usable network right now (airplane mode, no route); false while unknown. */
  bool DeviceOffline();
  IThreadStore* ThreadStore();
  void BindAgentInbound(AgentInboundPorts ports);
  /** The registration base URL in use (empty when none is configured): what a registration is bound to. */
  std::string RegistrationBackendUrl();
  Roe<bool> MaybeAutoRenewRegistration(bool auto_renew_registration);
  /**
   * MaybeAutoRenewRegistration in two halves, so the network half can run off the UI thread: nullopt when nothing is
   * due, else the finished registration; nothing stored. PersistRegistrationRenewal then reads the identity again and
   * saves only the registration fields.
   */
  Roe<std::optional<RegistrationResult>> MaybeAutoRenewRegistrationNetworkOnly(bool auto_renew_registration);
  /** `expected_account_id`: the account the network half ran for; another one stored now is refused. */
  Roe<LocalIdentity> PersistRegistrationRenewal(const RegistrationResult& result,
                                                const std::string& expected_account_id);
  /** Blocking (HTTP): binds this device's push tokens. Called off the UI thread (gui MessagingReadyTasks). */
  Roe<void> SyncPushDevices();
  /** Whether the saved backend differs from the running one: push is unbound from the running backend meanwhile. */
  void SetBackendSwitchPending(bool pending);
  /** Linking a device (M027; ConversationsHub::BeginLinkOffer and the rest): the new device's offer, kept in memory. */
  Roe<LinkOffer::Shown> BeginLinkOffer();
  void ForgetLinkOffer();
  /** Main device: the 4 digits of a new device's offer, scanned or pasted. */
  Roe<std::string> LinkOfferCode(const std::string& scanned_or_pasted);
  /** Main device, after the digits matched: the sealed reply's bytes (its QR code; LinkPayloadText for the text). */
  Roe<ByteVector> SealLinkReply(const std::string& scanned_or_pasted);
  /**
   * The account's recovery phrase (multi-device M023 §2), once `pin` proves to be this profile's PIN; nullopt when the
   * account has no recovery seed (minted before M023). A wrong PIN is a Pin-category error.
   */
  Roe<std::optional<SecretText>> RecoveryPhrase(const SecretText& pin);
  /** Whether the account has a recovery phrase to show (needs the vault unlocked; false otherwise). */
  bool HasRecoveryPhrase();
  /** New device: the main device's reply, scanned or pasted; the account comes here (ConversationsHub::ImportLinkReply). */
  Roe<void> ImportLinkDevice(const std::string& reply_scanned_or_pasted, const SecretText& pin);
  /** Fresh install: the account back from its recovery phrase (M023; ConversationsHub::RestoreFromRecoveryPhrase). */
  Roe<void> RestoreFromRecoveryPhrase(const SecretText& phrase, const SecretText& pin,
                                      const std::vector<std::string>& saved_copies = {});
  /** The account's state sealed as an exported locker file's text (M023 §6 amendment; the user keeps it). */
  Roe<std::string> ExportAccountCopy();
  /** The account's devices (M021 d4): the newest list, its first the main device; whether this one is signed out. */
  Roe<OwnDeviceList> OwnDevices();
  /** The account's device names (locker `device_names`), unfiltered: show only those on OwnDevices(). */
  std::vector<DeviceNameEntry> OwnDeviceNames();
  /** Name this device, or (on the main device) another one; empty after normalising = cancel (Ok, nothing written). */
  Roe<void> RenameOwnDevice(const std::string& peer_id, const std::string& name);
  /** On the main device: take another device off the account. */
  Roe<void> RemoveOwnDevice(const std::string& peer_id);
  /** On the main device: make another device the main one. */
  Roe<void> MakeMainDevice(const std::string& peer_id);
  /** No card of ours found on our relays: start a new device list (signs the account's other devices out). */
  Roe<void> StartNewDeviceList();
  /** Our device list changed, or where getting it back stands (read OwnDevices again); runs on any thread. */
  void SetOnOwnDevicesChanged(std::function<void()> callback);
  /** The same change, to the Chats page's removed-device notice (ConversationsHub::SetDeviceRemovedWatch). */
  void SetDeviceRemovedWatch(std::function<void()> callback);
  /** Me → My relays (multi-relay R3): ours with their state; the changes block (call on a worker). */
  Roe<OurRelaysStatus> OurRelays();
  /** Adds the relay a relay link names (MR008: `https://host#<PeerId>`). */
  Roe<void> AddOurRelay(const std::string& typed);
  Roe<void> RemoveOurRelay(const std::string& origin);
  Roe<void> MakeOurRelayPreferred(const std::string& origin);
  /**
   * Me → My relays, its node relays (node-relay NR4; ConversationsHub's, which says more): ours and friends' we were
   * invited to, the delivery choice, our invites and others' to us. A change to any of them is an our-relays change
   * (SetOnOurRelaysChanged). The calls block: a worker.
   */
  std::vector<NodeRelayStatus> NodeRelays();
  /** Adds the node relay a `pp-relay-v1:` link in `text` names (ours, or one we hold its owner's invite to). */
  Roe<void> AddNodeRelay(const std::string& text);
  Roe<void> RemoveNodeRelay(const RelayId& relay_id);
  DeliveryMode Delivery();
  Roe<void> SetDelivery(DeliveryMode mode);
  Roe<void> InviteToMyRelay(const std::string& account_id, const RelayId& relay_id);
  /** Ends every invite of ours to `account_id` (`delete_mail`: their waiting mail goes too). */
  Roe<void> RevokeRelayInvites(const std::string& account_id, bool delete_mail);
  std::vector<IssuedInvite> RelayInvitesIssued(const RelayId& relay_id);
  std::vector<ReceivedInvite> PendingRelayInvites();
  Roe<void> AcceptRelayInvite(const RelayId& relay_id);
  Roe<void> DeclineRelayInvite(const RelayId& relay_id);
  /** My relays changed (read them again); runs on any thread. */
  void SetOnOurRelaysChanged(std::function<void()> callback);
  void SuspendMeshColdPeers();

  // --- Inbox ----------------------------------------------------------------
  const std::string& ActiveThreadId();
  Roe<Thread> GetActiveThread();
  /** One more unread in `thread_id` (an AI answer that arrived while its page was not shown). */
  void IncrementUnread(const std::string& thread_id);
  Roe<std::vector<Thread>> ListThreads();
  void KeepThreadListed(const std::string& thread_id);
  /** True when this device's live session is for this thread (a participant's: a call's origin, peer or group). */
  bool ThreadHasLiveSession(const std::string& thread_id);
  /** The session's participants answer ThreadHasLiveSession (feature-level wiring sets it; none: never). */
  void SetLiveSessionQuery(std::function<bool(const Thread& thread)> query);
  /**
   * A live session is starting here or this device is in one (a call ringing or in progress; any thread). False when
   * no participant is wired.
   */
  bool AnySessionLive();
  void SetAnySessionLiveQuery(std::function<bool()> query);
  Roe<Thread> OpenThread(const std::string& thread_id);
  Roe<void> CloseThread(const std::string& thread_id);
  void ClearActiveThread();
  Roe<Thread> CreateNewAiThread();
  /** A new AI thread, stored but not opened (the ask-AI panel's conversation when there is none yet). */
  Roe<Thread> CreateAiThread();
  Roe<void> UpdatePreview(const std::string& thread_id, const std::string& preview, bool assistant_text = false);
  Roe<void> ClearThreadHistory(const std::string& thread_id, bool forget_memory);
  Roe<void> DeleteMessageForMe(const std::string& thread_id, const std::string& message_id);
  Roe<std::optional<ThreadMessage>> GetMessage(const std::string& thread_id, const std::string& message_id);
  /** The rows of `thread_id` whose `generation` is one of `generations`, oldest first (IThreadTranscript). */
  Roe<std::vector<ThreadMessage>> GetMessagesByGeneration(const std::string& thread_id,
                                                          const std::vector<std::string>& generations);
  /** Our own message, for everyone in the chat / group. Blocking (network): call off the UI thread. */
  Roe<void> DeleteMessageForEveryone(const std::string& thread_id, const std::string& message_id);
  /** Edit our message (ConversationsHub::EditMessage); `tapped_at_ms`: when Send was tapped. */
  Roe<ThreadMessage> EditMessage(const std::string& thread_id, const std::string& message_id,
                                 const std::string& new_text, int64_t tapped_at_ms);
  /** Send again the edit of our message that did not go out (ConversationsHub::ResendEdit). */
  Roe<ThreadMessage> ResendEdit(const std::string& thread_id, const std::string& message_id);
  /**
   * B236: whether the 1:1 chat `thread_id` is held — the recipient has not added us and a refused message of ours is
   * still queued — so nothing more is sent for now (MeshDeliveryOrchestrator::ChatSendHeld). Blocking (the store).
   */
  bool ChatSendHeld(const std::string& thread_id);
  /** Send our failed message again as itself, after a tap on its red mark (ConversationsHub::ResendMessageAsync). */
  void ResendMessageAsync(const std::string& thread_id, const std::string& message_id,
                          std::function<void(Roe<StoredResendAnswer>)> on_done);
  void MarkThreadRead(const std::string& thread_id);
  /** Per-thread local settings (pin / mute / archive); rows that differ from the defaults. */
  Roe<std::vector<ThreadLocalPrefs>> ListThreadLocalPrefs();
  Roe<ThreadLocalPrefs> GetThreadLocalPrefs(const std::string& thread_id);
  Roe<void> SetThreadLocalPrefs(const ThreadLocalPrefs& prefs);
  Roe<void> ForgetThreadMemory(const std::string& thread_id);
  Roe<void> SetThreadLocalTitle(const std::string& thread_id, const std::string& local_title);
  /** Names an AI thread after its first question; a no-op once it has any other title. No thread-changed notify. */
  Roe<void> NameAiThreadFromFirstMessage(const std::string& thread_id, const std::string& first_message);
  Roe<Thread> FindOrCreateDirectThread(const std::string& contact_id, ThreadChannel channel);
  void NotifyThreadChanged();
  void SetOnThreadChanged(std::function<void()> callback);
  PeerDisplayLabel ResolveThreadLabel(const Thread& thread);
  /** The name a message's sender (a contact id, or a group member's account id) shows; `trust` says how sure it is. */
  PeerDisplayLabel ResolveSenderLabel(const std::string& sender_contact_id);
  /**
   * Local file of a saved contact's cached profile photo, empty when none is cached yet (the letter avatar shows).
   * Starts the photo fetch when the contact has one that is not cached, like the Contacts list does.
   */
  std::string ContactIconPath(const std::string& contact_id);
  /** The thread's transcript (D031 window); the GUI draws it with TranscriptFactsFor(). */
  std::vector<TranscriptRow> BuildTranscript(const std::string& thread_id, std::optional<int64_t> oldest_inclusive,
                                             std::optional<int64_t> newest_inclusive = std::nullopt);
  TranscriptFacts TranscriptFactsFor();
  /** Active profile data directory (stores, session plaintext views). */
  const std::string& ProfileDataDir() const;
  bool HasLocalMessagesBefore(const std::string& thread_id, int64_t before_display_order);
  int SumUnread();
  /** SumUnread(), or empty when the chats could not be listed (the app icon is then left alone). */
  std::optional<int> SumUnreadIfKnown();

  // --- Store ----------------------------------------------------------------
  Roe<std::optional<Thread>> GetThread(const std::string& thread_id);
  Roe<std::vector<ThreadMessage>> GetMessagesPage(const std::string& thread_id, std::optional<int64_t> before,
                                                  int limit);
  /** Every message of the thread, oldest first (search inside a chat). Reads and decrypts it all: off the UI thread. */
  Roe<std::vector<ThreadMessage>> GetMessages(const std::string& thread_id);
  Roe<ThreadMessage> AppendMessage(const ThreadMessage& message);
  Roe<bool> UpdateMessage(const ThreadMessage& message);
  Roe<uint32_t> GetChatTargetSessionEpoch(const std::string& thread_id);
  Roe<PeerSyncState> GetPeerSyncState(const std::string& thread_id, uint32_t epoch);

  // --- P2P ------------------------------------------------------------------
  void MaybeTailSync(const std::string& thread_id);
  Roe<ThreadMessage> SendUserMessage(const std::string& thread_id, const std::string& text, SendRelayOptions opts);
  Roe<ThreadMessage> SendGroupMessage(const std::string& thread_id, const std::string& text, SendRelayOptions opts);
  /**
   * A group text with marked ranges (mentions, `@everyone` — G015): spans checked (structure, ranges; a bad range
   * is dropped, the text stays) and sent in the ChatPayload (type 6); the row keeps them in `payload_json`.
   */
  Roe<ThreadMessage> SendGroupText(const std::string& thread_id, const std::string& text, std::vector<TextSpan> spans);
  /** The chats with an unread message that mentions us (G015 marker); empty when unknown. */
  std::set<std::string> ThreadsWithMentions();
  /** Those chats with how many unread mentions each has; empty when unknown. */
  std::map<std::string, int> MentionCounts();
  /** The oldest unread mention in a chat — where opening it can jump to; none when it has none. */
  std::optional<std::string> OldestMention(const std::string& thread_id);
  /** The newest mention over every chat, read or not (Home's Mentions widget); none when none or unknown. */
  std::optional<IThreadMentionsStore::Mention> LatestMention();
  /** Share contact `contact_id` into a chat as a contact card (ACCOUNT_CARD.md): its account's card, its name. */
  Roe<ThreadMessage> ShareContact(const std::string& thread_id, const std::string& contact_id);
  /** The same, saying where it stopped (see ContactShareResult). */
  ContactShareResult ShareContactStaged(const std::string& thread_id, const std::string& contact_id);
  /** This account's locator, for a QR code or an invite line. */
  Roe<std::string> OwnContactLocator();
  /**
   * Adds the person a locator in `text` names (an invite line, a scanned code): the contact, then the
   * account's card from a listed device or the directory. `done` once, on a worker or I/O thread.
   */
  void AddContactFromLocator(const std::string& text, std::function<void(Roe<ContactCardExchange::LocatorAdded>)> done);
  /** *Add* on a contact card in a chat: checks the card, keeps the account's keys, adds (or finds) the contact. */
  Roe<Contact> AddContactFromCard(const std::string& thread_id, const std::string& message_id);
  /** Whose card `card` is (the Account ID), checked like *Add* checks it but kept nowhere; why not, if it is not good. */
  Roe<std::string> CheckContactCard(const ChatContactCardFields& card);
  /**
   * The contact's account card is asked for again when none is kept (#409), `done(kept)` once, on any thread. Nothing
   * is asked, and `done(false)`, when the contact is gone.
   */
  void RefreshContactCard(const std::string& contact_id, std::function<void(bool kept)> done);
  Roe<ThreadMessage> SendReaction(const std::string& thread_id, const std::string& target_message_id,
                                  const std::string& emoji);
  Roe<ThreadMessage> ClearReaction(const std::string& thread_id, const std::string& target_message_id,
                                   const std::string& emoji);
  void SetOnMessagesChanged(std::function<void()> callback);
  void SetOnDeliveryNotice(std::function<void(const DeliveryNotice&)> callback);
  /** title, body, thread id, and whether the message mentions us (G015: alerts even in a muted group). */
  void SetOnBackgroundUnread(std::function<void(std::string, std::string, std::string, bool)> callback);
  /** (message id, thread id) of each inbound message stored, on the UI thread. */
  void SetOnInboundMessage(std::function<void(std::string, std::string)> callback);
  /** The chat a recent inbound message (or, by call id, a call summary) was stored in. */
  std::optional<std::string> ThreadOfInbound(const std::string& id) const;
  void SyncInboxFromWake(bool force);
  /** When the send of our message `message_id` still under way started; none when nothing of it is under way (#210). */
  std::optional<int64_t> SendStartedMs(const std::string& message_id);
  void TailSyncActiveE2eThread();
  void WarmPeerForThread(const std::string& thread_id);
  ThreadPeerLinkView GetThreadPeerLink(const std::string& thread_id);
  void RetryPeerDial(const std::string& thread_id);
  void ScrollBackfill(const std::string& thread_id, std::function<void(Roe<ChatSyncResult>)> on_done);
  void SyncWithPeer(const std::string& thread_id, std::function<void(Roe<ChatSyncResult>)> on_done);
  void RetryGapSync(const std::string& thread_id, std::function<void(Roe<ChatSyncResult>)> on_done);
  Roe<uint32_t> StartNewSecureChat(const std::string& thread_id);
  Roe<void> PauseIntegrityOnly(const std::string& thread_id);
  Roe<PskExportView> EnsurePskGenerated(const std::string& thread_id);
  Roe<PskExportView> GetPskExportView(const std::string& thread_id);
  Roe<PskSessionStatus> GetPskStatus(const std::string& thread_id);
  Roe<void> ImportPskBundleJson(const std::string& thread_id, const std::string& bundle_json);
  Roe<void> ImportPskRawBase64(const std::string& thread_id, const std::string& raw_b64);
  Roe<void> MarkPskVerified(const std::string& thread_id);
  Roe<std::string> RotatePskAndExportBundle(const std::string& thread_id);
  Roe<void> LockPublicThreadToThisDevice(const std::string& thread_id);
  Roe<PublicKeyScope> GetPublicKeyScope(const std::string& thread_id);
  Roe<bool> CanLockPublicToThisDevice(const std::string& thread_id);
  void SetSupportAccountId(std::string account_id);
  /** The PP support account's id as last set (empty: none); read-only, for what must keep that chat out (forward targets). */
  std::string SupportAccountId();
  void RegisterContactDirectEndpoints(const Contact& contact);
  /** The keys a directory entry carries for its account, each kept only when it proves to be the account's. */
  void RegisterPeerKeysFromDirectory(const mesh::DirectoryHit& hit);
  Roe<Contact> AddContactFromDirectoryHit(const mesh::DirectoryHit& hit);
  /** Block / unblock / trust from wherever the person is shown (chat row menu, contact detail). */
  Roe<void> SetContactTrust(const std::string& contact_id, TrustLevel level);
  Roe<RelayDeleteResult> ClearUndeliveredOlderThan(int older_than_days);

  // --- Groups ---------------------------------------------------------------
  Roe<void> DismissLocalGroup(const std::string& group_id);
  /** G016: the owner ends the group for everyone; its chat stays here, read-only. */
  Roe<void> DissolveGroup(const std::string& group_id);
  bool IsGroupDissolved(const std::string& group_id);
  Roe<bool> IsLocalOwner(const std::string& group_id);
  Roe<std::vector<GroupRosterMember>> ListGroupRoster(const std::string& group_id);
  bool IsMemberUnreachable(const std::string& group_id, const std::string& member_identity);
  Roe<void> LeaveGroup(const std::string& group_id);
  Roe<void> LeaveAsOwner(const std::string& group_id, const std::string& new_owner_identity);
  Roe<std::string> OwnerIdentity(const std::string& group_id);
  /** The nickname on the account card kept for `account_id` (a member's own, public); empty if none. */
  std::string KeptCardNickname(const std::string& account_id);
  bool IsOwnerUnreachable(const std::string& group_id);
  /**
   * Something `account` sent needs a newer app here (a message kept as "update to view", a newer account card): the
   * chat with it says so (release-compatibility INVENTORY U1, U2).
   */
  bool PeerNeedsNewerApp(const std::string& account);
  Roe<void> RenameGroupShared(const std::string& group_id, const std::string& title);
  Roe<void> RemoveMemberByIdentity(const std::string& group_id, const std::string& member_identity);
  /** G017, owner-only: make a member an admin, or a member again (GroupMembershipWorkflow::SetMemberRole). */
  Roe<void> SetMemberRole(const std::string& group_id, const std::string& member_identity, MemberRole role);
  /** G017, owner-only: set the group Open or Managed. */
  Roe<void> SetGroupPreset(const std::string& group_id, GroupPreset preset);
  Roe<GroupPreset> GroupPresetOf(const std::string& group_id);
  /** Our role in the group (Owner by its recorded owner); none when we are not in it. */
  std::optional<MemberRole> LocalGroupRole(const std::string& group_id);
  /** G019 5: the members `account` brought in, as the roster holds it now. */
  std::vector<std::string> GroupMembersAddedBy(const std::string& group_id, const std::string& account);
  /** G020 6: the accounts `account` removed who are still out. */
  std::vector<std::string> GroupAccountsRemovedBy(const std::string& group_id, const std::string& account);
  /** G020 6, owner and admins: remove everyone `account` added who is ours to remove; how many removals went out. */
  Roe<size_t> RemoveEveryoneAddedBy(const std::string& group_id, const std::string& account);
  /** G020 6, the owner: invite again everyone `account` removed; how many invites went out. */
  Roe<size_t> ReinviteEveryoneRemovedBy(const std::string& group_id, const std::string& account);
  /** G019: invite by account (someone not a contact, e.g. met in the group), per the preset. */
  Roe<void> InviteIdentity(const std::string& group_id, const std::string& account);
  // G021, invite links (GroupInviteLinkWorkflow).
  /** A new link to the group (per the preset); `lifetime_ms` 0: 7 days; `max_uses` 0: no limit. Blocking. */
  Roe<GroupInviteLinkWorkflow::MadeLink> MakeInviteLink(const std::string& group_id, uint64_t max_uses = 0,
                                                        int64_t lifetime_ms = 0);
  Roe<void> RevokeInviteLink(const std::string& group_id, const std::string& link_id);
  /** The group's live links (ours with their text). */
  std::vector<GroupLinkRow> GroupInviteLinks(const std::string& group_id);
  /** Our newest live link to the group whose text we keep. */
  std::optional<GroupLinkRow> OwnInviteLink(const std::string& group_id);
  /** Ask to join by a pasted, scanned or opened `pp://join/…`: the request id (JoinByLinkState follows it). */
  Roe<std::string> AskToJoinByLink(const std::string& link_text);
  /** The preview's Join: the group's chat. */
  Roe<Thread> ConfirmJoinByLink(const std::string& request_id);
  void CancelJoinByLink(const std::string& request_id);
  std::optional<GroupJoinState> JoinByLinkState(const std::string& request_id);
  std::vector<std::string> ListUnreachableMembers(const std::string& group_id);
  /**
   * Whoever the preset lets invite (G019): send `contact_id` a normal group invite. Refuses when the roster already holds kGroupMemberLimit
   * members. Resolves the invitee, seals and writes on the calling thread: the UI thread uses InviteMembersAsync.
   */
  Roe<void> InviteMember(const std::string& group_id, const std::string& contact_id);
  /** UI thread: one InviteMember per contact on a worker (a failure does not stop the rest); `done` runs on the UI thread. */
  void InviteMembersAsync(const std::string& group_id, std::vector<std::string> contact_ids,
                          std::function<void(GroupInviteBatchResult)> done);

  // --- Identity / contacts / directory --------------------------------------
  std::optional<LocalIdentity> GetIdentity();
  /** A group member's public name — what a mention inserts and a group line shows (GroupMentions.h). */
  std::string MemberPublicNameOf(const std::string& account_id);
  Roe<std::optional<Contact>> FindContactByIdentity(const std::string& identity, mesh::ContactIdKind kind);
  Roe<std::optional<Contact>> GetContact(const std::string& contact_id);
  std::optional<mesh::DirectoryHit> GetDirectoryShadow(const std::string& peer_id);
  /** Start a directory lookup for `peer_id` if none is cached or in flight; the result lands in the shadow cache. */
  void EnsureDirectoryLookup(const std::string& peer_id);

  // --- Actions --------------------------------------------------------------
  Roe<std::optional<std::string>> DispatchAction(const std::string& payload_json);
  /** UI thread: Add / Message on a directory row look the person up first (HTTP), so `done` may run later. */
  void DispatchActionAsync(const std::string& payload_json, std::function<void(Roe<std::optional<std::string>>)> done);
  void SetOnActionMessage(std::function<void(const ActionNotice& notice)> callback);

  // --- Router ---------------------------------------------------------------
  Roe<void> RouteMessage(const std::string& thread_id, const std::string& text,
                         std::optional<std::string> user_payload);
  bool ExpectsAgentWork(const std::string& thread_id, const std::string& text,
                        const std::optional<std::string>& user_payload);

  // --- Pricing (P001) -------------------------------------------------------
  /** True when peer initiation floor > 0, relationship not open, and payment rails unavailable. */
  bool IsInitiationOutboundBlocked(const std::string& peer_identity);
  /** The peer's initiation floor as last heard (its directory row, a `payment_required`), pp_credit minor units. */
  int64_t InitiationFloorOf(const std::string& peer_identity);
  Roe<void> SendChargeRequired(const std::string& peer_identity, std::optional<int64_t> floor_minor = std::nullopt);

  // --- Payment promises (P002 / P003) ----------------------------------------
  Roe<PaymentPromise> CreatePaymentPromiseOffer(const PaymentPromiseLifecycle::OfferParams& params);
  Roe<PaymentPromise> CreatePaymentPromiseOfferForThread(const std::string& thread_id,
                                                         PaymentPromiseLifecycle::OfferParams params);
  Roe<PaymentPromise> AcceptPaymentPromise(const std::string& promise_id);
  Roe<PaymentPromise> MarkPaymentPromiseDelivering(const std::string& promise_id);
  Roe<PaymentPromise> RecordPaymentPromiseOutcome(const std::string& promise_id, PaymentPromiseState outcome,
                                                  const std::string& note = {});
  Roe<void> AvoidPaymentPromiseCounterparty(const std::string& promise_id);
  Roe<std::vector<PaymentPromise>> ListPaymentPromises();
  Roe<std::optional<PaymentPromise>> GetPaymentPromise(const std::string& promise_id);
  Roe<std::vector<PaymentPromise>> ListPendingInboundPaymentPromises();
  Roe<std::optional<PaymentPromise>> GetPendingInboundPaymentPromise(const std::string& promise_id);
  Roe<PaymentPromise> AcceptInboundPaymentPromise(const std::string& promise_id);
  Roe<bool> IgnoreInboundPaymentPromise(const std::string& promise_id);
  bool ShouldAvoidPaymentCounterparty(const std::string& other_account_id);
  Roe<ThreadMessage> BuildPaymentPromiseControlMessage(const std::string& thread_id, PaymentPromiseControlType type,
                                                       const PaymentPromise& promise, const std::string& body_text);
  void SetOnLocalAction(std::function<void(const std::string&, const std::optional<std::string>&)> callback);
  void SetSharedAiConfirmCallback(MessageRouter::SharedAiConfirmCallback callback);
  /** "Don't ask again" before sharing with the AI: kept for the chat across restarts. */
  void MarkSharedAiConfirmed(const std::string& thread_id);
  /** Undoes it: the next "@ai+" / "@ai++" in this chat asks again. */
  Roe<void> ClearSharedAiConfirmed(const std::string& thread_id);
  Roe<void> RouteConfirmedSharedAi(const std::string& thread_id, const std::string& text);
  bool NeedsSharedAiConfirmFor(const std::string& thread_id, const std::string& text) const;

  // --- Settings / profile helpers (former Application hub peeks) -------------
  ProfileIdentityView LoadProfileIdentityView();
  Roe<void> SaveProfileNickname(const std::string& nickname);
  Roe<void> RegisterIdentity(const std::string& nickname);
  /** The asynchronous registration's three steps (ConversationsHub): Begin and Finish on UI, Run on a worker. */
  Roe<RegistrationJob> BeginRegistration(const std::string& nickname);
  static Roe<RegistrationResult> RunRegistration(const RegistrationJob& job);
  Roe<void> FinishRegistration(const RegistrationResult& result, const std::string& account_id);
  Roe<void> UploadProfileIcon(const PreparedProfileIcon& icon);
  Roe<void> ClearProfileIcon();
  Roe<BlobQuotaRecoveryPlan> PlanRelayQuotaRecovery(const Error& quota_error);
  Roe<void> DeleteRelayFileById(const std::string& blob_id);
  void RequestAttachmentDownload(const std::string& thread_id, const std::string& message_id);
  /** A tap on a download's ring: it stops and becomes a Download row. */
  void CancelAttachmentDownload(const std::string& thread_id, const std::string& message_id);
  /**
   * Me → Storage → Manage storage. Each runs on a worker and calls `done` on the UI thread: the attachments this
   * device holds, one per (chat, hash); the bytes deleting `items` would free; the delete itself (see
   * AttachmentFetchWorkflow::DeleteLocalAttachments); the bytes the message databases take.
   */
  void ListStoredAttachmentsAsync(std::function<void(std::vector<StoredAttachmentItem>)> done);
  void ReleasableAttachmentBytesAsync(std::vector<StoredAttachmentRef> items, std::function<void(uint64_t)> done);
  void DeleteLocalAttachmentsAsync(std::vector<StoredAttachmentRef> items,
                                   std::function<void(StoredAttachmentDeleteResult)> done);
  void MessageStoreBytesAsync(std::function<void(uint64_t)> done);
  /** A storage-grid cell's thumbnail, made on a background worker (returns at once; SetOnGridThumbnailReady). */
  void RequestGridThumbnail(const std::string& thread_id, const std::vector<uint8_t>& content_hash,
                            const std::string& mime, uint64_t page_generation);
  /** The page `page_generation` is left: its thumbnails not started yet are dropped. */
  void CancelGridThumbnails(uint64_t page_generation);
  /** The cell's thumbnail or video poster, when one exists (empty: none). A stat only. */
  std::string GridThumbnailPath(const std::string& thread_id, const std::vector<uint8_t>& content_hash);
  /** Called on the UI thread when an attachment arrives or goes. */
  void SetOnStoredAttachmentsChanged(std::function<void()> callback);
  /** Called on the UI thread when a storage-grid cell's thumbnail (RequestGridThumbnail) is made. */
  void SetOnGridThumbnailReady(
      std::function<void(const std::string& thread_id, const std::vector<uint8_t>& content_hash)> callback);
  /**
   * Called on the UI thread when a chat picture's preview (asked for by drawing its placeholder) is made (`made`) or
   * cannot be made (its row is then a file card).
   */
  void SetOnChatPreviewDone(
      std::function<void(const std::string& thread_id, const std::vector<uint8_t>& content_hash, bool made)> callback);
  /** Download percents moved and nothing else (see ConversationsHub::SetOnAttachmentProgress). UI thread. */
  void SetOnAttachmentProgress(std::function<void(const std::map<std::string, int>& percents)> callback);
  /** The percent of the download with the key (AttachmentFetchWorkflow::JobKeyFor) now; -1 when waiting or none. */
  int AttachmentProgressForKey(const std::string& key) const;
  /** True once after an attachment download changed state since the last call (chat.sync_slow's `cause`). */
  bool TakeAttachmentChange();
  /** The chat page was left: its preview requests not started yet are dropped. */
  void CancelChatPreviews();
  /** Send bytes the picker already prepared (a shrunk picture, an original with its location removed). */
  void SendAttachmentAsync(const std::string& thread_id, OutgoingAttachment attachment,
                           std::function<void(Roe<ThreadMessage>)> on_done,
                           std::function<bool(uint64_t done, uint64_t total)> progress = {},
                           std::shared_ptr<const std::atomic<bool>> cancelled = {});
  void ResumeAttachmentAsync(const std::string& thread_id, const std::string& record_id,
                             std::function<void(Roe<ThreadMessage>)> on_done,
                             std::function<bool(uint64_t done, uint64_t total)> progress = {},
                             std::shared_ptr<const std::atomic<bool>> cancelled = {});
  std::vector<OutgoingAttachmentRecord> PendingOutgoingAttachments(const std::string& thread_id);
  /** The same list, or none when it cannot be told (locked, no profile, a folder or record unreadable). */
  std::optional<std::vector<OutgoingAttachmentRecord>> PendingOutgoingAttachmentsChecked(const std::string& thread_id);
  void DiscardOutgoingAttachment(const std::string& record_id);
  void CleanStaleAttachmentFiles();
  /** The one source of every attachment size / pace / warning number (today the defaults). */
  AttachmentLimits CurrentAttachmentLimits() const;
  /** The server space is filling up: called on the UI thread with the percent used (said once per 80 / 90). */
  void SetOnBlobSpaceWarning(std::function<void(int percent)> callback);
  /** What the relay's polls say about this account's registration (B216): called on the UI thread. */
  void SetOnRelayRegistrationSignal(std::function<void(RelayRegistrationSignal)> callback);
  void EnsureThreadAttachments(const std::string& thread_id);
  void RetryAttachmentDownload(const std::string& thread_id, const std::string& message_id);
  struct AttachmentInfo {
    std::string mime;
    uint64_t byte_length = 0;
  };
  /** Declared type and size of an attachment message (none: not an attachment). */
  std::optional<AttachmentInfo> AttachmentInfoForMessage(const std::string& thread_id, const std::string& message_id);
  /** `made_view` (optional) is set when this call had to create the view file (it did not exist yet). */
  std::optional<std::string> AttachmentLocalPathForMessage(const std::string& thread_id, const std::string& message_id,
                                                           bool* made_view = nullptr);
  /**
   * The size on disk of this device's stored copy of an attachment's bytes (encrypted, as held here); 0 when it has none
   * (never downloaded, cleaned away). A stat of the content store: nothing is read or decrypted.
   */
  uint64_t AttachmentStoredBytes(const std::vector<uint8_t>& content_hash);
  /**
   * The whole plaintext of a stored attachment, decrypted into memory (not written anywhere); fails when it is not
   * stored, cannot be read, or the profile is locked. For sending the same bytes on (a forward).
   */
  Roe<ByteVector> StoredAttachmentPlaintext(const std::vector<uint8_t>& content_hash);
  /** The same file under the sender's name (AttachmentNamedOpenPath): what the system viewer is handed. */
  std::optional<std::string> AttachmentOpenPathForMessage(const std::string& thread_id, const std::string& message_id,
                                                          bool* made_view = nullptr);
  bool AttachmentOpenNeedsConfirmForMessage(const std::string& thread_id, const std::string& message_id);
  struct StoredAiImage {
    std::vector<uint8_t> content_hash;
    std::string view_path;
  };
  /** An image the user sends to the AI: private CAS + this thread's view file. Fails while locked. */
  Roe<StoredAiImage> StoreAiImage(const std::string& thread_id, const std::vector<uint8_t>& bytes,
                                  const std::string& mime);
  /** View file of a stored AI image, materialized from the CAS when missing; nullopt while locked or gone. */
  std::optional<std::string> AiImageViewPath(const std::string& thread_id, const std::vector<uint8_t>& content_hash,
                                             const std::string& mime);
  mesh::ReachabilitySnapshot Reachability();
  void RunReachabilityProbe(bool try_upnp);
  void TryUpnpPortMapping();
  std::string LastMeshError();
  /** Desktop Node "Help the network" posture (for mesh UX projections). */
  bool IsHelpNetworkEnabled();

  // --- Messaging tools helpers ----------------------------------------------
  Roe<std::vector<mesh::DirectoryHit>> SearchPeople(const std::string& query);
  Roe<std::vector<Contact>> SearchLocalContacts(const std::string& query);
  Roe<LocalIdentity> GetLocalIdentity();
  Roe<LocalIdentity> UpdateLocalIdentity(const LocalIdentity& identity);
  /** Publish the account locker soon (it keeps the relay binding), as a registration from Me → Profile does. */
  void PublishAccountLockerSoon();
  /** One read-modify-write under the identity store's lock (IdentityStore::Modify); for writers off the UI thread. */
  Roe<LocalIdentity> ModifyLocalIdentity(const std::function<bool(LocalIdentity& identity)>& change);
  Roe<LocalIdentity> FinishAndPersistRegistration(const std::string& nickname);
  Roe<RegistrationResult> UpdateRegisteredNickname(const std::string& nickname);
  /**
   * A profile reset leaves our relays (#328). On the account's only device (OwnCards::OnlyDevice) the account's
   * registration goes — off the directory, with every push binding; its mailbox is gone. While another device is on
   * the account (or that cannot be told) the registration stays, for the others: only this device's push bindings go
   * (M019 phase 1). It stays on the account's device list until the main device takes it off (no device can take
   * itself off, OwnCards::RemoveDevice).
   */
  Roe<void> LeaveRelaysOnReset();

  /**
   * Escape hatch for lifecycle / bridges that legitimately need the hub
   * (e.g. ConfigApplyBridge Apply slices). Prefer facade methods otherwise.
   */

  ConversationsHub& Hub() { return hub_; }

private:
  ConversationsHub& hub_;
  std::function<bool(const Thread& thread)> live_session_query_;
  std::function<bool()> any_session_live_query_;
};

} // namespace pbr
