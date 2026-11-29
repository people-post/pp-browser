#pragma once

#include "lib/content/CasStore.h"
#include "lib/delivery/HttpRelayClient.h"
#include "common/Secret.h"

#include "common/chat/SystemControl.h"

#include "common/MeshConfig.h"
#include "lib/messaging/GroupTypes.h"
#include "lib/people/AccountStateCodec.h"
#include "lib/net/HttpLockerClient.h"
#include "feature/conversations/AccountLockerWorkflow.h"
#include "lib/people/ContactsStore.h"
#include "lib/people/IdentityStore.h"
#include "lib/people/AccountCard.h"
#include "lib/people/LinkOffer.h"
#include "domain/registration/RegistrationClient.h"
#include "lib/people/ProfileIdentityView.h"
#include "common/Module.h"
#include "feature/conversations/ContactActionDispatcher.h"
#include "feature/conversations/ContactRefreshWorkflow.h"
#include "domain/peers/DirectoryShadowCache.h"
#include "feature/conversations/InboxController.h"
#include "feature/conversations/MeshConnectivityWiring.h"
#include "feature/conversations/PeerDisplaySources.h"
#include "lib/people/PeerKemKeyStore.h"
#include "lib/messaging/IGroupRosterStore.h"
#include "lib/people/PeerSigningKeyStore.h"
#include "lib/messaging/GroupInviteGate.h"
#include "feature/conversations/GroupInviteLinkWorkflow.h"
#include "feature/conversations/GroupMembershipWorkflow.h"
#include "feature/conversations/HubParticipant.h"
#include "feature/conversations/HubPolicyPrefs.h"
#include "feature/conversations/RelayGrantPeers.h"
#include "lib/messaging/ProfileStores.h"
#include "lib/messaging/IThreadMentionsStore.h"
#include "lib/messaging/IThreadLocalPrefsStore.h"
#include "lib/pricing/PaymentPromiseInbound.h"
#include "lib/pricing/InitiationBillingStore.h"
#include "common/Lifetime.h"
#include "mesh/connectivity/MeshConnectivity.h"
#include "common/NetworkChange.h"
#include "lib/messaging/AttachmentDownloadPolicy.h"
#include "mesh/types/AddressDisclosure.h"
#include "domain/content/LargeTransferLane.h"
#include "domain/attachments/OutgoingAttachmentStore.h"
#include "domain/attachments/StoredAttachments.h"
#include "lib/messaging/AttachmentLimits.h"
#include "lib/messaging/AttachmentSuppressionStore.h"
#include "lib/messaging/OutgoingAttachment.h"
#include "feature/conversations/AgentInboundPorts.h"
#include "feature/conversations/MessageRouter.h"
#include "feature/conversations/MeshDeliveryOrchestrator.h"
#include "feature/conversations/QueuedResend.h"
#include "feature/conversations/RelayRegistrationSignal.h"
#include "lib/net/BlobClient.h"
#include "lib/net/BlobQuota.h"
#include "lib/net/HttpBlobClient.h"
#include "lib/net/OrgBackendClientsImpl.h"
#include "lib/net/OurRelaysStore.h"
#include "lib/net/RelayPins.h"
#include "feature/conversations/MyRelaysWorkflow.h"
#include "lib/net/SwitchableDirectoryClient.h"
#include "lib/net/IPushDeviceClient.h"
#include "feature/conversations/PushBindingGate.h"
#include "mesh/l4/circuit/CircuitRelayTypes.h"
#include "mesh/reachability/LanMdnsDiscovery.h"
#include "mesh/reachability/Reachability.h"
#include "mesh/reachability/ReachabilityEngine.h"
#include "mesh/types/MeshConfigTypes.h"
#include "mesh/discovery/NameDirectory.h"
#include "mesh/dht/DhtTypes.h"
#include "mesh/host/MeshHost.h"
#include "feature/conversations/HubMeshOwner.h"
#include "feature/conversations/HubSettings.h"
#include "lib/delivery/BackendClientSet.h"
#include "domain/registration/RelayRegistrationsWorkflow.h"
#include "lib/net/ProfileIconClient.h"
#include "lib/people/MeshHopPolicy.h"
#include "lib/pricing/PaymentPromiseStore.h"
#include "lib/pricing/PaymentPromiseLifecycle.h"
#include "lib/pricing/PaymentPromiseWireCodec.h"

#include <atomic>
#include <unordered_map>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <unordered_set>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

class IPeerSessionStore;
class ProfileSecretsEngine;
class ContactProfileRefresh;
class OwnProfileIconSync;

/**
 * App-only messaging composition root (also known as ConversationsCore).
 *
 * Ownership planes:
 * - **ConversationsCore (this class):** stores, HTTP Brief clients, inbox/P2P/groups/router,
 *   LAN mDNS, policy timers, N025 ephemeral-listen *execution* glue.
 * - **MeshHost (`mesh_`):** borrowed from its owner (`HubMeshOwner`: feature/product's ProductMesh,
 *   which builds it for the profile's role) between start and stop — Amp stack + L4 + reachability.
 * - **Participants (`HubParticipant`):** features riding messaging and the mesh (calls, live
 *   broadcast), owned and wired at the feature level (feature/product/ProductStack). The hub drives
 *   their lifecycle and lends them its stores and messaging; the neutral mesh objects are the mesh
 *   owner's (ProductMesh, CR018). It never names them.
 *
 * UI/tools talk through ConversationsFacade / ports — not Hub accessors.
 * Profile secrets + identity DEK registration remain injected (`BindSecrets`).
 */
class ConversationsHub : public Module {
public:
  /** Hot-reloadable network / mesh slice, projected by the app from its config (feature/product). */
  struct NetworkConfig {
    /** The whole mesh slice as the app now has it (normalized): a mesh change applies all of it. */
    MeshConfig mesh;
    ServiceEndpointConfig relay;
    DirectoryConfig directory;
    ServiceEndpointConfig registration;
    bool node_enabled = true;
    bool circuit_relay = false;
    bool media_relay = true;
    bool dht = false;
    bool prefer_contacts_for_routing = true;
    mesh::DirectAudience direct_connections = mesh::DirectAudience::Contacts;
    bool trusted_relays_only = false;
    bool reachable_without_relay = false;

    bool operator==(const NetworkConfig& other) const {
      return relay.base_url == other.relay.base_url && directory == other.directory &&
             registration.base_url == other.registration.base_url && node_enabled == other.node_enabled &&
             circuit_relay == other.circuit_relay && media_relay == other.media_relay && dht == other.dht &&
             prefer_contacts_for_routing == other.prefer_contacts_for_routing &&
             direct_connections == other.direct_connections && trusted_relays_only == other.trusted_relays_only &&
             reachable_without_relay == other.reachable_without_relay;
    }
    bool operator!=(const NetworkConfig& other) const { return !(*this == other); }
  };

  using PolicyPrefs = HubPolicyPrefs;

  /** Push / OS notification preference projected from ProfilePreferences. */
  struct NotificationPrefs {
    bool show_notifications = true;
    /** P011 — stay connected in the background (opt-in). */
    bool stay_connected = false;

    bool operator==(const NotificationPrefs& other) const {
      return show_notifications == other.show_notifications && stay_connected == other.stay_connected;
    }
    bool operator!=(const NotificationPrefs& other) const { return !(*this == other); }
  };

  ConversationsHub();
  ~ConversationsHub();

  /** Core store/inbox/AI — profile vault unlock is separate (ProfileSecretsEngine). */
  Roe<void> Initialize(const HubSettings& settings, const std::string& profile_data_dir);
  void Shutdown();
  /**
   * Quit when the runtime teardown quiesce timed out: persist stores but free nothing
   * (running tasks may still touch them — THREADING.md § Teardown quiesce).
   */
  void FlushForExit();
  bool IsInitialized() const { return initialized_; }

  /**
   * Abort in-flight call-media Connect before joining the worker pool / destroying the hub.
   * Safe to call multiple times; no-op if media is not up.
   */
  /** Participants unblock their waits (shutdown requested). Any thread. */
  void AbortParticipantsForShutdown();

  /**
   * Mark app shutdown so an in-flight EnsureMessagingReady / StartMesh must not finish
   * bring-up (and must discard a partial stack). Call before AppRuntime::Shutdown joins
   * the unlock worker — otherwise mesh comes up during join and StopMesh runs with no pool.
   */
  void RequestShutdown();
  /** Undo RequestShutdown when the teardown was abandoned (profile reset quiesce timed out). */
  void CancelShutdownRequest();

  /** App-owned profile vault/DEK service. Bind before EnsureMessagingReady. */
  void BindSecrets(ProfileSecretsEngine& secrets);

  /**
   * Local messaging stack ready (vault unlocked, identity loaded, relay-capable
   * orchestrator). Does **not** imply Amp mesh is up — see IsMeshReady().
   */
  bool IsMessagingReady() const { return messaging_ready_; }

  /** Amp mesh underlay running and attached after async bring-up. */
  bool IsMeshReady() const { return mesh_ready_; }

  /**
   * Requires ProfileSecretsEngine unlocked; loads identity and builds the **local**
   * messaging stack, then schedules Amp mesh start off the critical path.
   * Returns once messaging_ready_ is set (cover / unlock_in_progress may clear).
   */
  Roe<void> EnsureMessagingReady();

  InboxController& Inbox();
  /** Per-thread local settings (pin / mute / archive); device-only, not part of the chat protocol. */
  IThreadLocalPrefsStore& ThreadPrefs();
  /** Unread mentions of this account per thread (G015); null until the stores open. */
  IThreadMentionsStore* ThreadMentions();
  MeshDeliveryOrchestrator& MeshMessaging();
  /**
   * Linking a device by the sealed QR handshake (multi-device M027; docs/contracts/LINK_DEVICE.md). New device: a fresh
   * one-time key and the offer it shows (LinkOffer::Begin; the one before is wiped). Held in memory only.
   */
  Roe<LinkOffer::Shown> BeginLinkOffer();
  /** New device: the person left the link page — the one-time key is wiped. */
  void ForgetLinkOffer();
  /**
   * Main device: whether it may link a device now (M021 d4: the main device, not signed out, with a card our relays
   * keep for the new device to fetch). Messaging up.
   */
  Roe<void> CheckCanLinkDevice();
  /** Main device: the 4 digits of the offer scanned or pasted (FindLinkPayload, ReadLinkOffer), once it may link. */
  Roe<std::string> LinkOfferCode(const std::string& scanned_or_pasted);
  /**
   * Main device, once the person saw the same digits on both: the reply sealing the account's seed to the offer, with
   * our preferred relay when it is not the deployment's. A device joining is expected for the link's window (OwnCards).
   */
  Roe<ByteVector> SealLinkReply(const std::string& scanned_or_pasted);
  /**
   * New device, before unlocking: the reply scanned or pasted, opened with the kept key; the account comes here from
   * its seed with a DEK of this device's (LinkDeviceCoordinator::ImportAccount, intent join), the bundle's relay becomes
   * ours, and our card is asked of our relays (it lists the main device: this device appends itself on its first card;
   * the nickname is the card's). A relay that does not answer now leaves the card to OwnCards' own asking. The key is
   * wiped once the account is here.
   */
  Roe<void> ImportLinkReply(const std::string& scanned_or_pasted, const SecretText& pin);
  GroupMembershipWorkflow& Groups();
  /** G021: invite links (making, answering joins, joining); null until messaging is up. */
  GroupInviteLinkWorkflow* GroupLinksOrNull() { return group_links_.get(); }
  /**
   * k5: the device's network changed (any thread; the OS monitor calls it, tests may too). The mesh
   * re-validates its links and addresses; calls re-anchor / retry their upgrade.
   */
  void OnLocalNetworkChanged(const NetworkChange& change);

  /**
   * Register a participant (non-owning) before Initialize; it must outlive the hub's Shutdown.
   * The owner clears them after Shutdown, before they go.
   */
  void AddParticipant(HubParticipant& participant);
  void ClearParticipants();

  // --- Lent to participants -------------------------------------------------
  /** Null until a messaging stack is built (and after it is dropped). */
  MeshDeliveryOrchestrator* MeshMessagingOrNull() { return mesh_messaging_.get(); }
  SystemControlRegistry& SystemControls() { return system_controls_; }
  /** The group rosters (from stores open to hub teardown; null outside that). */
  IGroupRosterStore* GroupRosterOrNull() { return group_roster_.get(); }
  std::string ProfileDbPath() const { return profile_db_path_; }
  /** The profile's content store (private and public objects; Me → Storage), from Initialize to teardown. */
  std::shared_ptr<CasStore> Content() const { return content_; }
  const std::string& ProfileId() const { return profile_id_; }
  const mesh::AddressDisclosureGate& AddressDisclosure() const { return address_disclosure_; }
  /** What the mesh's reach reads (the mesh, directory / DHT nodes, seed probe, LAN notes). */
  MeshConnectivityWiringInputs MeshInputs();
  /** The mesh config as last published (immutable snapshot — read from any thread). */
  std::shared_ptr<const MeshConfig> MeshConfigSnapshot() const;
  void PrefetchPeerReachability(const std::string& identity);
  /** Re-evaluate the mobile ephemeral listen (a participant's want changed). UI thread. */
  void SyncMobileEphemeralListen();
  MessageRouter& Router();
  ContactActionDispatcher& Actions();
  bool HasRouter() const { return router_ != nullptr; }
  IThreadStore& Store();
  ContactsStore& Contacts();
  IdentityStore& Identity();
  /** The peer sessions (null before messaging is ready). */
  IPeerSessionStore* PeerSessions();
  ProfileSecretsEngine* Secrets();
  mesh::IDirectoryClient& Directory();
  ContactCardExchange& ContactCards();
  /** This account's locator (ACCOUNT_CARD.md#locator-qr-code-invite-link): Account ID, nickname, devices. */
  Roe<std::string> OwnContactLocator();
  /** Share contact `contact_id` into chat `thread_id` as a contact card (ACCOUNT_CARD.md). */
  Roe<ThreadMessage> ShareContact(const std::string& thread_id, const std::string& contact_id);
  /** False when no HTTP directory provider is configured (Directory() must not be called then). */
  bool HasDirectory() const { return directory_.Configured(); }
  DirectoryShadowCache& DirectoryShadows();
  PeerDisplayResolver& PeerLabels();
  /**
   * The preferred relay's registration client, shared: a registration in flight keeps the one it started with when a
   * preferred change replaces it (MR006). Never null (a stand-in that refuses when none is configured). Any thread.
   */
  std::shared_ptr<IRegistrationClient> Registration() const;
  /** The profile's Account ID (empty before the identity reads). Any thread. */
  std::string OwnAccountId() const;
  /** Where the identity's registration belongs when a result is stored: the preferred relay now (PersistRenewal). */
  RegistrationHome PreferredRegistrationHome() const;
  /** register/finish's extras for this account: its current card (MR002 / MR005), when it has one to give. */
  RegistrationPublishOpts RegistrationCard();
  /** The preferred relay's push-device client (shared, as Registration; none: not configured). Any thread. */
  std::shared_ptr<IPushDeviceClient> PushDevices() const;
  /** Our other relays that hold our registration, with their push-device clients (multi-relay R2). */
  std::vector<std::pair<std::string, std::shared_ptr<IPushDeviceClient>>> OtherRelayPushDevices();
  /** Our relays' origins, preferred first (multi-relay R2). */
  std::vector<std::string> OurRelayOrigins() const;
  /** The message client of our relay at `origin` (shared; none when it is not ours). The app lab's probe. */
  std::shared_ptr<IRelayClient> OurRelayClient(const std::string& origin) const;
  /** The profile's relay pins (MR007); none before the stores open and after Shutdown. */
  std::shared_ptr<RelayPins> RelayIdentityPins() const {
    std::lock_guard lock(relay_pins_mu_);
    return relay_pins_;
  }
  /** Our account on our other relays (multi-relay R2); none before Initialize and after Shutdown. Any thread. */
  std::shared_ptr<RelayRegistrationsWorkflow> OtherRelayRegistrations() const;
  /** My relays changed (a relay answered our registration, the list changed): read them again. Runs on any thread. */
  void SetOnOurRelaysChanged(std::function<void()> callback);
  /**
   * The org's relay (its origins: the relay, the locker home) answered a call `426 client_upgrade_required`: this app
   * is too old for it (ClientCompatController shows the update screen). Each time; any thread. nullptr: none.
   */
  void SetOnOrgRelayRequiresUpgrade(std::function<void()> callback);
  /**
   * `client-compat` carried the org relay's certificate: offered to the relay pins (on a worker) for the relay id the
   * org's relay is expected to prove; kept when it verifies and is higher than the one held (SIGNED_FORMATS § 3.4).
   */
  void OfferOrgRelayCertificate(const std::string& certificate_b64);
  /** Registers on our other relays that are due, off the caller's thread (after the preferred one, on a timer). */
  void RegisterOnOtherRelaysSoon();
  PushBindingGate& PushGate() { return push_gate_; }
  /** The org's client-compat client (shared, as Registration; none: not configured). Any thread. */
  std::shared_ptr<IClientCompatClient> ClientCompat() const;
  /** Profile data directory used for stores and client-compat cache. */
  const std::string& ProfileDataDir() const { return data_dir_; }
  /** `backends/{backend id}/` in the profile (profile-model PM004): what this device keeps of its backend's services. */
  const std::string& BackendDataDir() const { return backend_data_dir_; }
  /** Last mesh start failure (empty if ok). For Network settings UX. */
  const std::string& LastMeshError() const { return mesh_last_error_; }

  /** Desktop Node "Help the network" posture (node_enabled → MeshRole::Node). */
  bool IsHelpNetworkEnabled() const;

  /** Me → Profile projection (no LocalIdentity leak to settings UI). */
  ProfileIdentityView LoadProfileIdentityView();
  Roe<void> SaveProfileNickname(const std::string& nickname);
  /**
   * Fresh install, before unlocking: the account back from its recovery phrase (multi-device M023 §8) — its locker
   * fetched by the phrase's keys (it holds the relay binding, so no locker: no restore), the account imported from the
   * seed as a link does (a fresh DEK under `pin`, a fresh device list), the contacts put back; groups, card floors and the announce
   * to contacts follow once messaging is up, as for any restore. `saved_copies`: exported locker files' text — the
   * newest valid copy among them and the provider's is used (M023 §6 amendment).
   */
  Roe<void> RestoreFromRecoveryPhrase(const SecretText& phrase, const SecretText& pin,
                                      const std::vector<std::string>& saved_copies = {});
  /** The account's devices as this device knows them (M021 d4); the first is the master. */
  Roe<OwnDeviceList> OwnDevices();
  /** The account's device names as this device has them (locker `device_names`); filter by OwnDevices() to show. */
  std::vector<DeviceNameEntry> OwnDeviceNames();
  /**
   * Name a device of the account: this one, or — on the main device — another on the list; any other asker is
   * refused. An empty name (after NormalizeDeviceName) is a cancel: Ok, nothing written. Publishes to the locker.
   */
  Roe<void> RenameOwnDevice(const std::string& peer_id, const std::string& name);
  /** On the master: take another device off the account (revoke) and tell siblings and contacts. */
  Roe<void> RemoveOwnDevice(const std::string& peer_id);
  /** On the master: hand the role to another device of the account and tell siblings and contacts. */
  Roe<void> MakeMainDevice(const std::string& peer_id);
  /** This device is the account's only one (OwnCards::OnlyDevice); false before messaging is up. */
  bool OnlyDeviceOnAccount();
  /**
   * The person chose a new device list (no card of ours was found on our relays, OwnCards::StartFreshList): this
   * device's card holds only itself, as the master, and goes to our contacts and relays — the account's other devices
   * are signed out. Blocks: a worker.
   */
  Roe<void> StartNewDeviceList();
  /** Our device list, or where getting it back stands, changed: read OwnDevices again. Runs on any thread. */
  void SetOnOwnDevicesChanged(std::function<void()> callback);
  /**
   * A second listener to the same change, for the Chats page's notice that this device was taken off its account
   * (Me → My devices keeps the first while it is open). Runs on any thread; null clears it.
   */
  void SetDeviceRemovedWatch(std::function<void()> callback);
  /**
   * The address book changed (a contact added, renamed, removed, blocked, or refreshed from its card or the
   * directory), whoever changed it: lists of people read it again. Runs on the thread that changed it.
   */
  void SetOnContactsChanged(std::function<void()> callback);
  /**
   * An account-locker sync (the account's contacts and groups across its devices) ended: Synced when it completed
   * (with changes or without), Failed when the locker could not be read or written, CannotSync when it can never run
   * in this state (no recovery seed, not registered, signed out). Not called when it did not run for now (messaging
   * not up yet). Runs on a worker thread.
   */
  void SetOnAccountSyncResult(std::function<void(AccountSyncResult)> callback);
  /** Me → My relays (multi-relay R3, MR006): ours, preferred first, each with its state. */
  Roe<OurRelaysStatus> OurRelays();
  /**
   * Adds the relay the user pasted: its relay link (`https://host#<PeerId>`, MR008; a bare origin, plain http:// or a
   * host that is not public only with the settings' developer_relays). It must answer and answer to the link's PeerId;
   * blocks (HTTP): a worker. The error's message is a code.
   */
  Roe<void> AddOurRelay(const std::string& typed);
  /** Removes a relay of ours (not the preferred one); blocks: a worker. */
  Roe<void> RemoveOurRelay(const std::string& origin);
  /** Makes a relay of ours the preferred one; blocks: a worker. */
  Roe<void> MakeOurRelayPreferred(const std::string& origin);
  /** The master gave out a transfer code valid until `until_ms`: a device joining with it is kept (OwnCards). */
  void ExpectDeviceJoin(int64_t until_ms);
  /** The account locker (M023 s3): publish this account's state; fetch a seed's. Null until messaging is built. */
  AccountLockerWorkflow* AccountLocker() { return account_locker_.get(); }
  /** Publish the account locker (M023) once a burst of changes settles; no-op before messaging or without a seed. */
  void PublishAccountLockerSoon();
  /**
   * Register (or renew) this account: BeginRegistration, RunRegistration, FinishRegistration in a row. Asynchronous
   * callers split them: Begin and Finish on the UI thread, Run on a worker.
   */
  Roe<void> RegisterIdentity(const std::string& nickname);
  /**
   * UI thread: saves a non-empty `nickname`, reads the addresses to advertise and the account card, and returns what
   * RunRegistration needs. Refused when not ready (PIN).
   */
  Roe<RegistrationJob> BeginRegistration(const std::string& nickname);
  /** Worker: the registration's two requests; touches neither the hub nor the stored identity. */
  static Roe<RegistrationResult> RunRegistration(const RegistrationJob& job);
  /**
   * UI thread: stores what RunRegistration brought (the registration fields only, refused when the stored account is
   * not `account_id`), then publishes the account locker and registers on the other relays.
   */
  Roe<void> FinishRegistration(const RegistrationResult& result, const std::string& account_id);
  /** Uploads an icon the app prepared (decoded, sized, encoded: PrepareProfileIconFromFile). */
  Roe<void> UploadProfileIcon(const PreparedProfileIcon& icon);
  Roe<void> ClearProfileIcon();
  /** The relay files to offer deleting for a full files relay (the only quota this device can free). */
  Roe<BlobQuotaRecoveryPlan> PlanRelayQuotaRecovery(const Error& quota_error);
  /** One file of a confirmed quota recovery (`/blob/delete`). */
  Roe<void> DeleteRelayFileById(const std::string& blob_id);
  void RequestAttachmentDownload(const std::string& thread_id, const std::string& message_id);
  /** Me → Storage → Manage storage (AttachmentFetchWorkflow): blocking, call on a worker. */
  std::vector<StoredAttachmentItem> ListStoredAttachments();
  uint64_t ReleasableAttachmentBytes(const std::vector<StoredAttachmentRef>& items);
  /** Runs the whole delete on the calling worker; `done` is called there. */
  void DeleteLocalAttachments(std::vector<StoredAttachmentRef> items,
                              std::function<void(StoredAttachmentDeleteResult)> done);
  /** Bytes the message databases take on disk (0: not known). Blocking: call on a worker. */
  uint64_t MessageStoreBytes() const;
  void RequestGridThumbnail(const std::string& thread_id, const std::vector<uint8_t>& content_hash,
                            const std::string& mime, uint64_t page_generation);
  void CancelGridThumbnails(uint64_t page_generation);
  std::string GridThumbnailPath(const std::string& thread_id, const std::vector<uint8_t>& content_hash);
  /** Me → Storage: an attachment arrived or went (or a chat made a thumbnail). Called on the UI thread. */
  void SetOnStoredAttachmentsChanged(std::function<void()> callback);
  /** Me → Storage: the thumbnail of a grid cell (RequestGridThumbnail) was made. Called on the UI thread. */
  void SetOnGridThumbnailReady(
      std::function<void(const std::string& thread_id, const std::vector<uint8_t>& content_hash)> callback);
  /** The chat: a picture's preview was made (`made`) or cannot be made. Called on the UI thread. */
  void SetOnChatPreviewDone(
      std::function<void(const std::string& thread_id, const std::vector<uint8_t>& content_hash, bool made)> callback);
  /** The chat page was left: its preview requests not started yet go (AttachmentFetchWorkflow::CancelChatPreviews). */
  void CancelChatPreviews();
  /**
   * "Delete for everyone": only our own message in a chat or group. Sends the retract, then deletes the
   * message here like "delete for me", then (best effort) the uploaded copy on the relay. Blocking: call
   * off the UI thread.
   */
  Roe<void> DeleteMessageForEveryone(const std::string& thread_id, const std::string& message_id);
  /**
   * Edit our message `message_id` to `new_text` (DEV/PLAN-message-edit.md), as tapped at `tapped_at_ms`: checked
   * (CanEditMessage at that time), sent as an `edit` annotation stamped no earlier than the tap (EditSendTime), then
   * applied here at once. Unchanged text sends nothing. Returns the message as it is now. The edit's row stays, marked
   * failed, when its send fails after it was stored (the message shows the red mark; ResendEdit sends it again).
   */
  Roe<ThreadMessage> EditMessage(const std::string& thread_id, const std::string& message_id,
                                 const std::string& new_text, int64_t tapped_at_ms);
  /**
   * The red mark on an edited message of ours, tapped: its edit that did not go out (the one it carries) is sent again
   * as a new edit with the same words and the same send time, and the unsent one goes. Returns the new edit's row.
   */
  Roe<ThreadMessage> ResendEdit(const std::string& thread_id, const std::string& message_id);
  /**
   * The red mark of our message `message_id` tapped (B236): it is sent again as itself
   * (MeshDeliveryOrchestrator::ResendStoredMessage), unless what it carries is known to be gone from the server (its
   * share link past the relay's file lifetime, or missing from our files there). Off the caller's thread; `on_done`
   * on a worker. An error: not sent (not one that can be, or its send failed).
   */
  void ResendMessageAsync(const std::string& thread_id, const std::string& message_id,
                          std::function<void(Roe<StoredResendAnswer>)> on_done);
  /**
   * Send prepared bytes. Checked here, before anything is encrypted: the size against CurrentAttachmentLimits(),
   * and the send pace (AttachmentLimits::send_max_per_minute).
   */
  void SendAttachmentAsync(const std::string& thread_id, OutgoingAttachment attachment,
                           std::function<void(Roe<ThreadMessage>)> on_done,
                           std::function<bool(uint64_t done, uint64_t total)> progress = {},
                           std::shared_ptr<const std::atomic<bool>> cancelled = {});
  /**
   * Send again an attachment whose send failed (also after the app was killed): the same staged ciphertext and
   * key, from the stage it stopped at. When nothing is left to send from, the error says to pick the file again.
   */
  void ResumeAttachmentAsync(const std::string& thread_id, const std::string& record_id,
                             std::function<void(Roe<ThreadMessage>)> on_done,
                             std::function<bool(uint64_t done, uint64_t total)> progress = {},
                             std::shared_ptr<const std::atomic<bool>> cancelled = {});
  /** Attachments of this thread whose send did not finish and whose staged ciphertext is still there. */
  std::vector<OutgoingAttachmentRecord> PendingOutgoingAttachments(const std::string& thread_id);
  /** The same list, or none when it cannot be told (locked, no profile, the folder or a record unreadable). Read-only. */
  std::optional<std::vector<OutgoingAttachmentRecord>> PendingOutgoingAttachmentsChecked(const std::string& thread_id);
  /** Drop a staged attachment (the person gave up on it). */
  void DiscardOutgoingAttachment(const std::string& record_id);
  /** At start: staged sends older than a day and half-finished downloads go. */
  void CleanStaleAttachmentFiles();
  /** Every size / pace / warning number for attachments; one source so a member tier can replace it later. */
  AttachmentLimits CurrentAttachmentLimits() const;
  /** Called (on the UI thread) with the level reached (80 / 90) when the server space is filling up. */
  void SetOnBlobSpaceWarning(std::function<void(int percent)> callback);
  /** Called on the UI thread with what the relay's polls say about this account's registration (B216). */
  void SetOnRelayRegistrationSignal(std::function<void(RelayRegistrationSignal)> callback);
  /** The messaging session ended or a new one starts: a registration signal already posted is dropped on the UI thread. */
  void InvalidateRelayRegistrationSignals();
  AttachmentFetchWorkflow& Attachments();
  /** Our uploaded relay copy of an attachment message, if any (DeleteRelayFileCopy); a failure is logged. */
  void DeleteUploadedCopy(const ThreadMessage& message);
  std::string ContactIconLocalPath(const Contact& contact);
  std::string IdentityIconLocalPath(const std::string& identity);
  void EnsureDirectoryHitIconCached(const mesh::DirectoryHit& hit);
  void EnsureContactIconCached(const Contact& contact);
  /**
   * B142: when the contact's last directory answer is older than ContactProfileRefresh::kStaleMs, looks it up
   * on a background worker and takes its new nickname and photo. Cheap and silent when fresh. Any thread.
   * `force` skips the staleness check (a contact just added by QR code, whose relay id is still missing); a
   * lookup made lately is still not repeated.
   */
  void RefreshContactProfileIfStale(const std::string& contact_id, bool force = false);
  /** The same for every contact, one lookup at a time, at most one every half second; fresh ones cost nothing. */
  void RefreshStaleContactProfiles();
  /**
   * The contact page's Refresh (ContactRefreshWorkflow): its devices, then its relays, then ours; the new routes are
   * registered and the photo fetched before `done`, on the UI thread. False (no `done`) when one already runs
   * for that contact or messaging is not up. UI thread.
   */
  bool RefreshContact(const std::string& contact_id, std::function<void(const ContactRefreshResult&)> done);
  /** The contact page's relay line: its preferred relay and what it answered at the last refresh (multi-relay R3). */
  ContactRelayView ContactRelay(const Contact& contact);
  void SetOnPeerIconsChanged(std::function<void()> callback);
  /**
   * Renews the account's Brief LLM token at the org's relay (`token/renew`, RC018 item 2:
   * RenewBriefLlmTokenWithIdentity) and tells SetOnBriefLlmTokenRenewed. Blocks (HTTP). Me's "Regenerate AI access
   * credential" asks it; the timer does before the token expires (RenewBriefLlmTokenSoon).
   */
  Roe<void> RenewBriefLlmToken();
  /** The registered Brief LLM token was renewed: the assistant takes the new one. Any thread; nullptr: none. */
  void SetOnBriefLlmTokenRenewed(std::function<void()> callback);

  /** P001: send `charge_required` and re-lock peer initiation billing. */
  Roe<void> SendChargeRequired(const std::string& peer_identity, std::optional<int64_t> floor_minor = std::nullopt);
  InitiationBillingStore* InitiationBilling() const { return initiation_billing_.get(); }
  PaymentPromiseStore* PaymentPromises() const { return payment_promises_.get(); }

  /** P002/P003: local signed payment-promise lifecycle (no settlement rails). */
  Roe<PaymentPromise> CreatePaymentPromiseOffer(const PaymentPromiseLifecycle::OfferParams& params);
  /** Peer-chat offer: forces `service_ref=thread:<id>` and payer-ack release (P003). */
  Roe<PaymentPromise> CreatePaymentPromiseOfferForThread(const std::string& thread_id,
                                                         PaymentPromiseLifecycle::OfferParams params);
  Roe<PaymentPromise> AcceptPaymentPromise(const std::string& promise_id);
  Roe<PaymentPromise> MarkPaymentPromiseDelivering(const std::string& promise_id);
  Roe<PaymentPromise> RecordPaymentPromiseOutcome(const std::string& promise_id, PaymentPromiseState outcome,
                                                  const std::string& note = {});
  Roe<void> AvoidPaymentPromiseCounterparty(const std::string& promise_id);
  Roe<std::vector<PaymentPromise>> ListPaymentPromises() const;
  Roe<std::optional<PaymentPromise>> GetPaymentPromise(const std::string& promise_id) const;
  Roe<std::vector<PaymentPromise>> ListPendingInboundPaymentPromises() const;
  Roe<std::optional<PaymentPromise>> GetPendingInboundPaymentPromise(const std::string& promise_id) const;
  /** Commit a staged inbound receipt into the local store (P003). */
  Roe<PaymentPromise> AcceptInboundPaymentPromise(const std::string& promise_id);
  /** Drop a staged inbound receipt without committing (P003). */
  Roe<bool> IgnoreInboundPaymentPromise(const std::string& promise_id);
  bool ShouldAvoidPaymentCounterparty(const std::string& other_account_id);
  Roe<ThreadMessage> BuildPaymentPromiseControlMessage(const std::string& thread_id, PaymentPromiseControlType type,
                                                       const PaymentPromise& promise, const std::string& body_text);

  mesh::ReachabilitySnapshot Reachability() const;
  void RunReachabilityProbe(bool try_upnp);
  void TryUpnpPortMapping();
  void TickReachabilityUx();
  /** The mesh slice changed in what it hosts / serves: take `mesh` and rewire the mesh objects. */
  void RefreshMeshCapabilities(const MeshConfig& mesh);
  void WireAttachmentDownloads();
  /** Tells the downloads whether "download everything" applies on the current network (policy_ and the network). */
  void FeedAttachmentNetwork();
  void Apply(const NetworkConfig& config);
  void Apply(const PolicyPrefs& prefs);
  void Apply(const NotificationPrefs& prefs);

  /**
   * Shared Amp mesh composition root. Mesh UX (status chrome, reachability, relay load) should
   * read through here. Null before the stack is up; callers must degrade gracefully.
   */
  mesh::MeshHost* Mesh() { return mesh_; }
  const mesh::MeshHost* Mesh() const { return mesh_; }
  /**
   * The mesh's link count as the io lane last published it (once a second, desktop: the status bar's traffic popover).
   * Never takes the io lock: the status bar is drawn inside SDL's event watch during a live resize, where waiting for
   * it can deadlock against the pump posting to the UI (#816). 0 before the mesh is up.
   */
  size_t MeshLinkCount() const { return mesh_link_count_->load(std::memory_order_relaxed); }
  /**
   * Who builds the mesh for the profile's role and frees it (ProductStack's ProductMesh); set before
   * Initialize, outlives the hub's Shutdown. None: no mesh, relay messaging only.
   */
  void SetMeshOwner(HubMeshOwner* owner) { mesh_owner_ = owner; }
  /** What the app runs on (the app's to know): a phone is always a mesh client and is reached by push. */
  struct Host {
    bool mobile = false;
    bool desktop = true;
  };
  /** Set before Initialize. */
  void SetHost(Host host) { host_ = host; }
  /** The endpoints an empty config entry falls back to (the app's platform defaults); set before Initialize. */
  void SetBackendDefaults(BackendClientSet::Endpoints defaults) { clients_.SetDefaults(std::move(defaults)); }
  /** Where the profile's stores come from (CR024): the app's storage, or a test's in-memory ones. */
  void SetStorage(OpenProfileStores open) { open_stores_ = std::move(open); }
  /** Opens the content index the profile's content store is built on (the app's storage, or a test's). */
  using OpenContentIndex = std::function<std::unique_ptr<IObjectIndex>(const std::string& profile_data_dir)>;
  void SetContentStorage(OpenContentIndex open) { open_content_index_ = std::move(open); }
  /**
   * G022: whether this device is in the live call `call_id` right now with `inviter` in it (the app's to say: calls
   * ride the hub, messaging never names them). A stranger's group invite made there may reach us. Set before
   * Initialize; any thread.
   */
  void SetInLiveCallQuery(GroupInviteGate::InLiveCallFn query) { in_live_call_ = std::move(query); }
  /** G022: the group invites made during the call `call_id` still waiting here, oldest first (none before unlock). */
  std::vector<GroupInviteGate::InviteInCall> GroupInvitesInCall(const std::string& call_id) const;

  void SetOnReachabilityUpdated(std::function<void()> callback);
  /**
   * The status line's state (#175): the OS network and the relay's last poll, combined.
   *   Offline    the OS network is down (or only a tunnel is up);
   *   Online     the OS network is up and the last relay poll was Ok;
   *   Connecting the OS network is up and the last poll Failed, or no poll result for kLinkUnknownGrace after the
   *              network came up / messaging was built.
   * Unknown is only the state before the first network report; inside the grace period the last state stays.
   * The callback fires on a change only (any thread: the OS monitor, the poll worker, the coordinator timer).
   * Set before StartNetworkWatch; nullptr clears it.
   */
  enum class LinkState { Unknown, Offline, Connecting, Online };
  static constexpr std::chrono::milliseconds kLinkUnknownGrace{5000};
  void SetOnLinkStateChanged(std::function<void(LinkState)> callback);
  LinkState CurrentLinkState() const;
  /** The relay health reported by the orchestrator's poll worker (public so a test can feed it). */
  void OnBriefRelayHealthChanged(MeshDeliveryOrchestrator::BriefRelayHealthState health);
  /** Test seam: how the 5 s "no poll result yet" timer is scheduled (default: AppRuntime coordinator one-shot). */
  void SetLinkGraceScheduler(std::function<void(std::chrono::milliseconds, std::function<void()>)> scheduler);
  /** -1 = no report yet, 0 = offline, 1 = online. */
  int NetworkOnline() const { return network_online_.load(); }

  void BindAgentInbound(AgentInboundPorts ports);
  PeerSigningKeyStore& SigningKeys();
  /** The nickname on the account card kept for `account_id` (a group roster carries members' cards); empty if none. */
  std::string KeptCardNickname(const std::string& account_id);

  /** Idle sweep / session policy tick (coordinator ~1s). Amp UDP is MeshHost MeshPump. */
  void TickMesh();
  /** Drop cold peer connections (Android background). */
  void SuspendMeshColdPeers();
  /** The app went to the background / came back (AppLifecycle): the mesh follows. */
  void OnAppBackground();
  void OnAppForeground();

  void SetOnMessagingReady(std::function<void()> callback);
  /** Fired on UI thread when async mesh bring-up finishes (success or soft-fail). */
  void SetOnMeshReady(std::function<void()> callback);
  /** FCM/opaque call_wake — hop to UI (CallController::OnCallWake). Set from Application. */
  void SetOnCallWake(std::function<void()> callback);

  /** L4: PeerId-only OK when Amp address book has a dial path (or relay / pasted ma). */
  bool IsContactReachable(const Contact& contact) const;

private:
  /** The router with its stored "don't ask again" port bound to the thread prefs. */
  std::unique_ptr<MessageRouter> MakeRouter();
  /** Bind the billing and payment-promise families (after the signing-key resolver exists). */
  void BindPricingFamilies();
  /** G013: the member check's request / reply on the control lane (bound once the workflow exists). */
  void BindGroupRosterSyncFamily();
  /** M021 §9: answers other accounts' devices asking for a copy they never got. */
  void BindCopyAskFamily();
  /** M021 d6: answers another account's ask for our newer card. */
  void BindCardAskFamily();
  /** The relay grants (MR005): their store, who is granted, the relay client's hooks, the lane family. */
  void WireRelayGrants();
  /** Issue or renew the grant of every granted peer that needs one; stop the blocked ones'. On a worker. */
  void SweepRelayGrantsSoon();
  /** G021: join requests, previews, refusals and confirms by invite link, on the control lane. */
  void BindGroupLinkJoinFamily();
  /** Account signing keys through the directory resolver (promise signatures). */
  AccountSigningKeyLookup AccountSigningKeys() const;
  void InstallOrgBackendClients(const HubSettings& settings);
  void UpdateOrgBackendClients(const HubSettings& settings);
  /** The kept cards' readers: the directory's lookup cards kept, a stranger's price read from its card. */
  void WireCardReaders();
  void UnwireCardReaders();
  /**
   * Our card's relay list: our relays, preferred first, each pinned and in force (MR007; OwnCards::SetRelays). True
   * when it changed.
   */
  bool SetCardRelays();
  /** Our relays to messaging: the inboxes it polls, the sender, the origins (multi-relay R2), and registration. */
  void WireOurRelays();
  /** Where an account's stored card is asked: our relays, preferred first, then our other http directories. */
  std::vector<std::string> CardDirectories() const;
  void WireRelayAuthSigner();
  Roe<void> StartMesh(const HubSettings& settings);
  void StopMesh();
  void PublishMeshConfig();
  /** App-only mesh glue (LAN mDNS / policies) after MeshHost start. */
  void StartMeshServices();
  /** Undo BuildMessagingStack / StartMesh without a full hub Shutdown (shutdown race). */
  void DiscardMessagingBringUp();
  void ApplyMeshAdmissionPolicies();
  /** Republish who may learn our address (setting + contacts; projects/privacy T1). UI thread. */
  void PublishAddressDisclosure();
  /** The audience in force: the setting, or everyone in the Node role (P004). */
  mesh::DirectAudience EffectiveDirectAudience() const;
  void PublishNodeAdvertisedAddrs();
  /** Point mesh connectivity and the hop-policy feed at the current messaging / mesh. */
  void WireMeshConnectivity();
  /** Start or stop renewing the seed reservation (mesh.reachable_without_relay, desktop, mesh up). UI thread. */
  void SyncStayReachable();
  void NoteLanMdnsPeerId(const std::string& peer_id);
  std::vector<HubParticipant*> Participants() const;
  /** Participants in reverse registration order (the way down). */
  std::vector<HubParticipant*> ParticipantsDown() const;
  bool ParticipantsWantEphemeralListen() const;
  void NotifyMessagingBuilt();
  void NotifyPolicyPrefs(const PolicyPrefs& prefs);
  void RegisterContactEndpoints();
  /** The directory cache's nodes with only the addresses worth dialling (DirectoryNodesForDial). */
  std::vector<mesh::MeshDirectoryNode> DirectoryNodes() const;
  void RegisterMeshDirectoryEndpoints();
  void RegisterDhtBootstrapEndpoints();
  /** The DHT and directory for the role (the mesh owner's), against the seeds and directory nodes as now. */
  void ConfigureMeshQueries();
  void ApplyDhtFindPeerResult(const std::string& peer_id, const mesh::PeerRoutingRecord& record);
  /** The messaging objects (orchestrator, groups, actions) over the open stores; participants told. */
  void BuildMessagingObjects();
  /** Unlock: the relay-capable stack ready to use (built at Initialize; rebuilt after a discard). */
  Roe<void> BuildLocalMessagingStack();
  /** Attach Amp links from a running mesh_ to the orchestrator. */
  Roe<void> AttachAmpMessagingStack();
  void ScheduleMeshBringUp();
  void NotifyMessagingReady();
  void NotifyMeshReady();

  void ScheduleDirectoryHitIconFetch(const mesh::DirectoryHit& hit);
  void ScheduleContactIconFetch(const Contact& contact);
  void NotifyPeerIconsChanged();
  /** After a locker sync: fetch our own photo when another device of the account set a new one (off the UI thread). */
  void RefreshOwnProfileIconSoon();
  /** Blocking (a worker): refreshes one contact; true when a directory lookup was made. */
  bool RefreshContactProfileNow(const std::string& contact_id, bool force = false);
  void ContinueContactProfileSweep(std::shared_ptr<const std::vector<std::string>> contact_ids, size_t index);

  void SyncLanMdnsAdvertisement();
  void OnLanMdnsPeerDiscovered(const mesh::LanMdnsDiscoveredPeer& peer);
  /** k5: the network watch (the mesh owner's OS monitor) lives with the mesh services (started / stopped with them). */
  void StartNetworkWatch();
  void StopNetworkWatch();
  /** k6: a reachability probe finished — a moved observed address is mobility churn. UI thread. */
  void NoteObservedAddress();
  void PublishMobileCallScopedAddrs();
  void StartCoordinatorTimers();
  void StopCoordinatorTimers();

  std::string data_dir_;
  std::string backend_data_dir_;
  std::string profile_id_;
  HubSettings config_; // UI (the hub's thread)
  /** The policies in force (from the settings, then Apply). */
  PolicyPrefs policy_;
  /** `config_.mesh` as owners read it (call stack, mesh media policy): republished on every write. */
  mutable std::mutex mesh_config_mu_;
  std::shared_ptr<const MeshConfig> mesh_config_snapshot_ = std::make_shared<const MeshConfig>();
  /** Who may learn our address; read by mesh and call paths on any thread (outlives them all). */
  mesh::AddressDisclosureGate address_disclosure_;
  /** System-control families features bind (call control): read by receive and delivery threads,
   *  bound by the call stack — declared early, so it outlives them all. */
  SystemControlRegistry system_controls_;
  AgentInboundPorts agent_inbound_;
  ProfileSecretsEngine* secrets_ = nullptr;

  // --- ConversationsCore stores / HTTP / inbox ---------------------------------
  /** Opens the profile's stores (the app's storage); set before Initialize. */
  OpenProfileStores open_stores_;
  OpenContentIndex open_content_index_;
  std::unique_ptr<IThreadStore> store_;
  std::unique_ptr<ContactsStore> contacts_;
  std::unique_ptr<IdentityStore> identity_;
  std::unique_ptr<InitiationBillingStore> initiation_billing_;
  std::unique_ptr<PaymentPromiseStore> payment_promises_;
  PeerSigningKeyStore signing_key_store_;
  PeerKemKeyStore kem_key_store_;
  std::unique_ptr<IPeerSessionStore> psk_store_;
  std::unique_ptr<IControlLaneSeenStore> control_lane_seen_;
  /** The relay grants we hold and gave (MR005; profile.db). */
  std::unique_ptr<IRelayGrantStore> relay_grants_;
  /** Who we give a grant: contacts not blocked, members of our groups. */
  std::unique_ptr<RelayGrantPeers> grant_peers_;
  /** Renews the grants in time (and issues missing ones) while messaging runs. */
  uint64_t relay_grant_timer_id_ = 0;
  static constexpr int64_t kRelayGrantSweepIntervalMs = 6LL * 60 * 60 * 1000;
  /**
   * Our account on our other relays (multi-relay R2); with the identity it signs with. Read with
   * OtherRelayRegistrations (a queued run, a worker); Shutdown closes it before the identity goes.
   */
  std::shared_ptr<RelayRegistrationsWorkflow> relay_registrations_;
  mutable std::mutex relay_registrations_mu_;
  /** Takes relay_registrations_ away and closes it (waits for a run or a revoke in progress). */
  void CloseRelayRegistrations();
  /** My relays (MR006): the profile's list and each relay's last registration. */
  std::unique_ptr<OurRelaysStore> our_relays_;
  /**
   * The profile's relay pins (multi-relay MR007): who every signed relay call is for. Opened with the stores, before
   * the clients are built; its hooks are cleared at Shutdown (a client in flight may hold it longer).
   */
  /** Read by workers (the My relays ports, the contact page): set and read under relay_pins_mu_. */
  mutable std::mutex relay_pins_mu_;
  std::shared_ptr<RelayPins> relay_pins_;
  /** The relays whose pins stay when the pin store is full: ours and the org's origins (read on any thread). */
  std::mutex kept_pins_mu_;
  std::vector<std::string> kept_pins_;
  /** The org's origins (its relay, its registration URL), under kept_pins_mu_: first use may pin them (MR008). */
  std::vector<std::string> org_origins_;
  /** The preferred relay's lost registration (MR007 self-heal): when it is made again. */
  std::mutex preferred_loss_mu_;
  RegistrationLossBackoff preferred_loss_;
  int64_t preferred_heal_due_ms_ = 0;
  void OpenRelayPins();
  void CloseRelayPins();
  /** A pin the store keeps when full: ours and the org's origins (the only ones pinned). Any thread. */
  bool KeepsPin(const std::string& origin);
  /**
   * An origin no address names a relay id for may be pinned on its first valid certificate (MR008 item 4): a developer
   * build's relays of ours, and the org's origins in a build or config that names none for them — never the org's
   * when the build names a placeholder (HubSettings::org_relay_pending: fails closed). Any thread.
   */
  bool FirstUseAllowed(const std::string& origin);
  /**
   * The org's `origin` names no relay id (`setting`) where first use is not allowed, a placeholder, or one not of the
   * form: logged as an error (not used).
   */
  void NoteOrgRelayWithoutId(const HubSettings& settings, const std::string& origin, const std::string& relay_id,
                             const char* setting);
  /**
   * The relay ids every relay of ours and the org's origins are expected to prove (MR008): the org's from the build or
   * the config (`relay.relay_id`, `registration.relay_id`) with the build's certificate as its floor, ours from the
   * list. Before the card lists them.
   */
  void ExpectRelayIdentities(const HubSettings& settings);
  /**
   * A pin changed (any thread): our card's relays follow, the card goes out when it changed (once a pinning pass in
   * progress ends), the page reads again.
   */
  void OnRelayPinsChanged();
  /** CheckRelayIdentitiesSoon passes queued or running (the card waits for them). */
  std::atomic<int> checking_passes_{0};
  /**
   * Checks our relays' and the org's origins' identity answers against their addresses, once per run each, on a
   * worker (a developer build's bare origin is pinned on first use).
   */
  void CheckRelayIdentitiesSoon();
  /** Initialize's step: the pins, My relays (its list, seeded once) and our other relays' registrations. */
  void OpenOurRelays(const HubSettings& settings);
  /** Initialize's step: the contact cards, the profile refresh and the contact page's Refresh, and their hooks. */
  void OpenContactCards();
  /** BuildMessagingObjects' steps: what the account locker reads and takes, and My relays' hooks on the orchestrator. */
  AccountLockerWorkflow::Sources LockerSources();
  void WireMyRelaysHooks();
  /** Shutdown's steps: the orchestrator's and the inbox's hooks into the hub go; the DEK consumers are unregistered. */
  void UnhookMessaging();
  void UnregisterDekConsumers();
  /** CheckRelayIdentitiesSoon from any thread (the network back, the app in front): whatever a fetch's backoff. */
  void RecheckRelayIdentitiesSoon();
  /** A relay of ours answered `not_registered` / `registration_expired` (any thread): register there again. */
  void HealRegistrationSoon(const std::string& origin);
  /**
   * A relay answered `426 client_upgrade_required` (any thread): the org's tells the app (SetOnOrgRelayRequiresUpgrade);
   * another relay of ours keeps it on its row (Me → My relays: needs a newer version of the app), blocking nothing.
   */
  void OnRelayRequiresUpgrade(const std::string& origin);
  /** A relay answered `400 relay_upgrade_required` (any thread): it is older than this app; its row says so (U11). */
  void OnRelayOutdated(const std::string& origin);
  /** That relay of ours shows a failed registration with `reason` (once: a row saying so already is left). */
  void MarkRelayRowFailed(const std::string& origin, const std::string& reason, const char* why);
  /** `origin` is one of the org's (the relay, the locker home). Any thread. */
  bool IsOrgOrigin(const std::string& origin);
  std::mutex org_upgrade_mu_;
  std::function<void()> on_org_upgrade_required_;
  /** The preferred relay's lost registration: made again whatever the auto-renew preference, with a backoff. */
  void HealPreferredRegistration(int64_t now_ms);
  /** Our card re-issued with what changed, sent to our contacts and siblings, and to our relays. Blocks (a worker). */
  void ReissueAndAnnounceCard();
  /**
   * BuildMessagingObjects' step: a device without a card of its own gets it back from our relays' directories (our
   * relays, preferred first, then the org's; a relay not answering to its address is not asked, MR008).
   */
  void WireOwnCardRecovery();
  /** Asks our relays' directories for `account_id`'s stored card (blocks: a worker). */
  OwnCardAnswers AskOurRelaysForOwnCard(const std::string& account_id) const;
  /** The network back, the app in front (any thread): a card of ours still to get back is asked for now. */
  void RetryOwnCardRecoverySoon();
  void NotifyOwnDevicesChanged();
  std::mutex own_devices_changed_mu_;
  std::function<void()> on_own_devices_changed_;
  std::function<void()> device_removed_watch_;
  std::mutex contacts_changed_mu_;
  std::function<void()> on_contacts_changed_;
  std::mutex account_sync_result_mu_;
  std::function<void(AccountSyncResult)> on_account_sync_result_;
  std::mutex our_relays_changed_mu_;
  std::function<void()> on_our_relays_changed_;
  /** Read with MyRelays (any thread: the page's worker); Shutdown closes it before what its ports touch goes. */
  std::shared_ptr<MyRelaysWorkflow> my_relays_;
  mutable std::mutex my_relays_mu_;
  std::shared_ptr<MyRelaysWorkflow> MyRelays() const;
  /** Takes my_relays_ away and closes it (waits for a change in progress; its ports stop at shutdown_requested_). */
  void CloseMyRelays();
  void NotifyOurRelaysChanged();
  MyRelaysWorkflow::Ports MyRelaysPorts();
  /** My relays' identity ports (MR007, MR008): Add's check, Remove's pin, the relays' and the org origin's state. */
  void WireMyRelaysIdentityPorts(MyRelaysWorkflow::Ports& ports);
  /** This device is the account's main one (or the account has no card yet). */
  bool IsMainDevice();
  /**
   * Runs `task` on the hub's thread (UI) and waits for it; inline when already there. False when it was not taken
   * within 10 s, or before the hub shuts down: it then never runs.
   */
  bool RunOnHubThread(std::function<void()> task);
  /** The identity's registration on the preferred relay, as a My relays record (none: not registered there). */
  std::optional<RelayRegistrationRecord> PreferredRegistrationRecord();
  /** Checks which other relays are due a registration while messaging runs. */
  uint64_t relay_registration_timer_id_ = 0;
  static constexpr int64_t kRelayRegistrationCheckIntervalMs = 60 * 1000;
  /** The registry that issued the account's Brief LLM token (the org's relay, MR006); none: not one of ours. */
  std::shared_ptr<IRegistrationClient> BriefLlmTokenRegistry() const;
  /** Renews the Brief LLM token off the caller's thread when it is due (BriefLlmTokenRenewDue); one at a time. */
  void RenewBriefLlmTokenSoon();
  /** Checks whether the Brief LLM token is due a renewal while messaging runs (it lasts 7 days). */
  uint64_t llm_token_timer_id_ = 0;
  static constexpr int64_t kLlmTokenCheckIntervalMs = 10 * 60 * 1000;
  /** After a failed renewal the next is not asked before this long (the token still holds until it expires). */
  static constexpr int64_t kLlmTokenRetryMs = 30 * 60 * 1000;
  std::atomic<bool> llm_token_renewing_{false};
  std::atomic<int64_t> llm_token_next_try_ms_{0};
  std::mutex llm_token_renewed_mu_;
  std::function<void()> on_llm_token_renewed_;
  /** The stores encrypted at rest (the profile's data key goes to them). */
  std::vector<IDekConsumer*> at_rest_;
  std::string profile_db_path_;
  std::function<uint64_t()> message_store_bytes_;
  std::unique_ptr<IGroupRosterStore> group_roster_;
  std::unique_ptr<IThreadLocalPrefsStore> thread_prefs_;
  /** Unread mentions of this account (G015 marker). */
  std::unique_ptr<IThreadMentionsStore> thread_mentions_;
  std::unique_ptr<GroupInviteGate> group_invite_gate_;
  GroupInviteGate::InLiveCallFn in_live_call_;
  std::unique_ptr<DirectoryShadowCache> directory_shadows_;
  std::unique_ptr<PeerDisplayResolver> peer_labels_;
  std::unique_ptr<GroupMembershipWorkflow> group_membership_;
  /** The invite links this device made (G021); may be null (a test's stores). */
  std::unique_ptr<IGroupInviteLinkStore> invite_links_;
  std::unique_ptr<GroupInviteLinkWorkflow> group_links_;
  /** Account cards this device has checked and kept (profile.db). */
  std::unique_ptr<IPeerCardStore> peer_card_rows_;
  std::unique_ptr<PeerCards> peer_cards_;
  /** The profile's content store, lent to attachments and the blob transport (they may outlive a teardown). */
  std::shared_ptr<CasStore> content_;
  /** Peers' signing and KEM keys: kept cards, else the directory when one is configured. */
  std::unique_ptr<AccountKeyResolver> account_keys_;
  /** Our card as our relays keep it, for a device just linked: kept, its nickname and floor this device's (M027). */
  Roe<void> KeepLinkedAccountCard(const AccountCard& card);
  /** Our preferred relay, for a link reply: none when it is the deployment's (the new device knows that one). */
  std::optional<RelayAddress> LinkRelayHint() const;
  /** The new device's one-time link key while it waits for the reply (M027). */
  LinkOffer link_offer_;
  /** Contacts passed hand to hand (contact cards). */
  std::unique_ptr<ContactCardExchange> contact_cards_;
  std::unique_ptr<ContactProfileRefresh> contact_profile_refresh_;
  /** Our own photo when it was set on another device of the account (after a locker sync). */
  std::unique_ptr<OwnProfileIconSync> own_icon_sync_;
  std::unique_ptr<ContactRefreshWorkflow> contact_refresh_;
  std::unique_ptr<InboxController> inbox_;
  std::unique_ptr<AttachmentSuppressionStore> attachment_suppressions_;
  std::unique_ptr<AttachmentFetchWorkflow> attachment_downloads_;
  /** The last known kind of network for automatic downloads (written on the network monitor's thread). */
  std::atomic<AutoDownloadNetwork> attachment_network_{AutoDownloadNetwork::Unknown};
  /** The 15 s "no network report yet" timer is pending (at most one). */
  std::atomic<bool> attachment_network_timer_armed_{false};
  /** Guards that timer and its UI post: invalidated at Shutdown and when the hub goes. */
  pp::Lifetime attachment_network_lifetime_;
  AttachmentSendLimiter attachment_send_limiter_;
  /** Server-space warnings: once per level and run, and at most one list call a day. */
  BlobSpaceMonitor blob_space_monitor_;
  std::mutex blob_space_mutex_;
  /**
   * Contact photo fetches (ScheduleContactIconFetch): one at a time per cache key, and a failed key waits
   * kIconFetchRetryAfter before the next try. The chats list asks on every refresh; without this every refresh
   * started a GET per row and duplicates wrote the same cache files at once (2026-11-05 review; Android crash).
   */
  std::mutex icon_fetch_mu_;
  std::unordered_set<std::string> icon_fetch_inflight_;
  std::unordered_map<std::string, std::chrono::steady_clock::time_point> icon_fetch_failed_at_;
  std::function<void(int percent)> on_blob_space_warning_;
  std::mutex relay_registration_mu_;
  std::function<void(RelayRegistrationSignal)> on_relay_registration_signal_;
  /** A NotRegistered signal waits on the UI thread: the next poll's is dropped (one per frame, not one per poll). */
  std::shared_ptr<std::atomic<bool>> relay_not_registered_posted_ = std::make_shared<std::atomic<bool>>(false);
  /**
   * The messaging session a posted registration signal belongs to: bumped at every setup and teardown. The signal
   * carries the value read when it was posted; on the UI thread a stale one is dropped (a new session must not act
   * on the old one's "not registered").
   */
  std::shared_ptr<std::atomic<uint64_t>> relay_registration_session_ = std::make_shared<std::atomic<uint64_t>>(0);
  void PostRelayRegistrationSignal(RelayRegistrationSignal signal);
  void CheckBlobSpace(bool after_quota_error);
  struct AttachmentSendJob {
    std::string thread_id;
    ThreadKind kind = ThreadKind::Direct;
    std::shared_ptr<OutgoingAttachmentStore> store;
    std::string record_id;
    std::shared_ptr<const ByteVector> plaintext;
    ByteVector dek;
    int64_t started_ms = 0;
    uint64_t bytes = 0;
  };
  Roe<Thread> AttachmentTargetThread(const std::string& thread_id);
  void ResumeAttachmentNow(const std::string& thread_id, const std::string& record_id,
                           std::function<void(Roe<ThreadMessage>)> on_done,
                           std::function<bool(uint64_t done, uint64_t total)> progress,
                           std::shared_ptr<const std::atomic<bool>> cancelled);
  /** The preferred relay's blob client now (none: not configured); a send holds its copy until it ends. */
  std::shared_ptr<IBlobClient> BlobClient() const;
  std::function<bool(uint64_t done, uint64_t total)> LaneAwareProgress(
      std::function<bool(uint64_t done, uint64_t total)> progress);
  void FinishAttachmentSend(const std::shared_ptr<AttachmentSendJob>& job, Roe<ContentRef> fields,
                            const std::function<void(Roe<ThreadMessage>)>& finish);
  /** The preferred relay's (shared: work in flight keeps the client it started with, MR006). */
  std::shared_ptr<IRelayClient> relay_;
  PushBindingGate push_gate_;
  /** The one directory client everything keeps; its backend follows the configuration (none: not configured). */
  SwitchableDirectoryClient directory_;
  /** The backend's clients, built from the config's endpoints (the app's defaults fill empty ones). */
  BackendClientSet clients_{directory_};
  /** The account locker (M023) on the backend's locker client (declared after the clients: goes first). */
  std::unique_ptr<AccountLockerWorkflow> account_locker_;
  /**
   * The clients the hub hands to workers, replaced on the hub's thread (UpdateOrgBackendClients): read them with
   * Registration, PushDevices, ClientCompat and BlobClient (copies, under clients_mu_).
   */
  mutable std::mutex clients_mu_;
  /** Messages whose tap-resend (ResendMessageAsync) is being started: a second tap meanwhile sends nothing. */
  std::mutex tap_resends_mu_;
  std::set<std::string> tap_resends_;
  std::shared_ptr<IRegistrationClient> registration_;
  std::shared_ptr<IPushDeviceClient> push_devices_;
  std::shared_ptr<IClientCompatClient> client_compat_;
  std::shared_ptr<IBlobClient> blob_;
  std::unique_ptr<MeshDeliveryOrchestrator> mesh_messaging_;
  std::unique_ptr<ContactActionDispatcher> actions_;
  std::unique_ptr<MessageRouter> router_;

  /** Registered participants (calls, broadcast); read from any thread. */
  mutable std::mutex participants_mu_;
  std::vector<HubParticipant*> participants_;

  // --- The mesh (borrowed from its owner between start and stop) + app mesh glue ----
  HubMeshOwner* mesh_owner_ = nullptr;
  Host host_;
  mesh::MeshHost* mesh_ = nullptr;
  /** The mesh's owner watches the device's network for us while the mesh services run. */
  bool watching_network_ = false;
  /** Last seed-observed public address (k6 churn). UI thread. */
  std::string last_observed_addr_;
  std::string mesh_last_error_;
  bool reachability_banner_shown_ = false;
  uint64_t reachability_outbound_since_ms_ = 0;
  std::function<void()> on_reachability_updated_;
  /** The status line state: network linked + relay health (see LinkState). All under link_mu_. */
  mutable std::mutex link_mu_;
  std::function<void(LinkState)> on_link_state_changed_;
  std::function<void(std::chrono::milliseconds, std::function<void()>)> link_grace_scheduler_;
  LinkState link_state_ = LinkState::Unknown;
  int link_net_ = -1; // -1 no report yet, 0 offline, 1 linked
  MeshDeliveryOrchestrator::BriefRelayHealthState link_health_ =
      MeshDeliveryOrchestrator::BriefRelayHealthState::Unknown;
  bool link_grace_over_ = false;
  uint64_t link_grace_gen_ = 0; // a timer carries the generation it was armed with; a stale one does nothing
  pp::Lifetime link_grace_lifetime_;
  void OnLinkNetwork(bool linked);
  /** Our copy of the relay health and the orchestrator's go back to Unknown together (no callback). link_mu_ held. */
  void ResetLinkHealthLocked();
  /** (Re)start the Unknown→Connecting timer when the network is up and no poll result is known. link_mu_ held. */
  void ArmLinkGraceLocked();
  void OnLinkGraceElapsed(uint64_t gen);
  /** Recompute the state; fires the callback after dropping link_mu_ when it changed. Takes link_mu_. */
  void ReevaluateLink(std::unique_lock<std::mutex> lock);
  std::atomic<int> network_online_{-1};
  std::function<void()> on_peer_icons_changed_;
  /** Me → Storage's callbacks: set on the UI thread, read (copied under the lock) where a change is reported. */
  std::mutex storage_callbacks_mu_;
  std::function<void()> on_stored_attachments_changed_;
  std::function<void(const std::string& thread_id, const std::vector<uint8_t>& content_hash)> on_grid_thumbnail_ready_;
  std::function<void(const std::string& thread_id, const std::vector<uint8_t>& content_hash, bool made)>
      on_chat_preview_done_;
  /** Guards the workflow's change reports and their UI posts: invalidated at Shutdown and when the hub goes. */
  pp::Lifetime storage_callbacks_lifetime_;
  std::function<void()> on_messaging_ready_;
  std::function<void()> on_mesh_ready_;
  std::function<void()> on_call_wake_;
  bool initialized_ = false;
  /** The kept account cards are read once, after unlock (they live in the chat store). */
  bool kept_cards_loaded_ = false;
  bool messaging_ready_ = false;
  /** AppLifecycle listeners (OnAppBackground / OnAppForeground), removed at Shutdown. */
  uint64_t lifecycle_background_id_ = 0;
  uint64_t lifecycle_foreground_id_ = 0;
  bool mesh_ready_ = false;
  std::atomic<bool> mesh_bringup_scheduled_{false};
  /** MeshLinkCount(): written on the lane at each link-state change (StartMeshLinkState), read from any thread. */
  std::shared_ptr<std::atomic<size_t>> mesh_link_count_ = std::make_shared<std::atomic<size_t>>(0);
  /** The lane's link-state listener (0: none). */
  std::atomic<uint64_t> mesh_link_state_listener_{0};
  /** Turns on the lane's link-state publishing (the UI's link reads) and follows it for MeshLinkCount. */
  void StartMeshLinkState();
  void StopMeshLinkState();
  /**
   * The mesh lane's guards (#816): a turn past kSlowMeshTurn is logged, at most once per 10 s, and each turn's posted
   * tasks and timers stop at kMeshTurnBudget (the rest run in the next turn).
   */
  void WatchMeshLaneTurns();
  std::atomic<bool> shutdown_requested_{false};
  /** What a restore brought back, until messaging is up to apply it. */
  struct PendingRestore {
    std::vector<AccountStateGroup> groups;
    std::vector<AccountCardFloor> card_floors;
    /** The grants given to the account (MR005): taken before the announce below, so its sends carry them. */
    std::vector<AccountStateGrant> grants;
    /** Tell the contacts this device's card (the restored phone is a new device of the account). */
    bool announce = false;
  };
  std::mutex restored_mutex_;
  PendingRestore restored_;
  /** What a restore brought back beyond the account: applied now, or once messaging is up. */
  void QueueRestoredState(AccountStateExtras extras);
  /** Our relays for the account locker, with the issue time of the card that lists them. Any thread. */
  AccountStateRelays LockerRelays() const;
  /** A restore: the locker's relays become ours (My relays) before the restored device issues its first card. */
  void RestoreOurRelays(const AccountStateRelays& relays);
  /**
   * The restored grants into the grant store (blocking: each is checked against its grantor's key), then, after a
   * restore, each contact hears this device's card on the control lane, so its next message opens a session with this
   * device (carrying its own card) instead of going to the account's earlier device. Both are taken under one lock: a
   * second run finds neither. Worker.
   */
  void ApplyRestoredGrantsThenAnnounce();
  /** Grants the locker carried (a sync, a restore) into the grant store, each checked (RelayGrantCoordinator). Worker. */
  void TakeLockerGrants(const std::vector<AccountStateGrant>& grants, bool look_up_keys);
  static constexpr int64_t kLockerPublishDelayMs = 5 * 1000;
  /** How often the locker is synced while running (another device's contact edits arrive this way). */
  static constexpr int64_t kLockerSyncIntervalMs = 10 * 60 * 1000;
  uint64_t locker_sync_timer_id_ = 0;
  std::atomic<bool> locker_publish_queued_{false};
  /** Before anything is received: no card older than the newest the locker knew speaks for its account. */
  void ApplyRestoredCardFloors();
  /** Recreate the groups a restore brought back, then check the members of every group still checking. */
  void ResumeGroupRosterChecks();
  /** Our newest card to every contact (the control lane's device_list notice): after a restore, a revoke. */
  void AnnounceOwnDevicesToContacts();
  /** After the list changed here: sync the account locker (it brings the contacts), then announce to them. */
  void SyncLockerThenAnnounceOwnDevices();
  uint64_t hub_policy_timer_id_ = 0;
  /** True while StartEphemeralListenAsync is in flight (avoid duplicate starts from UI tick). */
  bool mobile_ephemeral_start_inflight_ = false;
  int64_t mobile_ephemeral_start_inflight_at_ms_ = 0;
  /** True while StopEphemeralListen runs on IO (ListenOn/StopListening PostAndWait). */
  bool mobile_ephemeral_stop_inflight_ = false;
  std::unordered_set<std::string> lan_mdns_contact_peer_ids_;
  std::string mobile_ephemeral_last_start_error_;
  /**
   * Where large attachment transfers run (see LargeTransferLane): one upload thread and one download thread,
   * one job at a time each. Declared last so it is destroyed first, and stopped + joined in Shutdown() and the
   * destructor before anything a job uses goes away.
   */
  LargeTransferLane transfer_lane_;
};

/** Preferred name for the app messaging assembler (holds MeshHost; calls and broadcast participate). */
using ConversationsCore = ConversationsHub;

} // namespace pbr
