#pragma once

#include "feature/conversations/ContactShareResult.h"

#include "lib/content/CasStore.h"
#include "lib/delivery/HttpRelayClient.h"
#include "core/base/Secret.h"

#include "common/chat/SystemControl.h"

#include "core/types/MeshConfig.h"
#include "lib/conversation/GroupTypes.h"
#include "core/people/AccountStateCodec.h"
#include "core/net/HttpLockerClient.h"
#include "feature/account/AccountLockerWorkflow.h"
#include "feature/account/KnownPeople.h"
#include "feature/account/OwnAccount.h"
#include "feature/account/ProviderRegistrations.h"
#include "core/people/ContactsStore.h"
#include "core/people/IdentityStore.h"
#include "core/people/AccountCard.h"
#include "core/people/LinkOffer.h"
#include "core/net/RegistrationClient.h"
#include "core/people/ProfileIdentityView.h"
#include "common/Module.h"
#include "feature/conversations/ContactActionDispatcher.h"
#include "feature/account/ContactRefreshWorkflow.h"
#include "feature/account/PeopleSearch.h"
#include "core/people/DirectoryShadowCache.h"
#include "feature/conversations/InboxController.h"
#include "feature/conversations/PeerDisplaySources.h"
#include "core/people/PeerKemKeyStore.h"
#include "lib/conversation/IGroupRosterStore.h"
#include "core/people/PeerSigningKeyStore.h"
#include "lib/conversation/GroupInviteGate.h"
#include "feature/conversation/GroupInviteLinkWorkflow.h"
#include "feature/conversation/GroupMembershipWorkflow.h"
#include "feature/conversations/HubGroupMembershipMessaging.h"
#include "feature/conversations/HubLifecycleListener.h"
#include "feature/conversations/HubPolicyPrefs.h"
#include "feature/conversation/RelayGrantPeers.h"
#include "feature/conversations/SessionRuntimes.h"
#include "lib/messaging/ProfileStores.h"
#include "lib/messaging/IThreadMentionsStore.h"
#include "lib/messaging/IThreadLocalPrefsStore.h"
#include "lib/pricing/PaymentPromiseInbound.h"
#include "lib/pricing/InitiationBillingStore.h"
#include "common/Lifetime.h"
#include "mesh/connectivity/MeshConnectivity.h"
#include "core/types/NetworkChange.h"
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
#include "feature/conversations/ProfileData.h"
#include "feature/conversations/QueuedResend.h"
#include "core/net/BlobClient.h"
#include "core/net/BlobQuota.h"
#include "core/net/HttpBlobClient.h"
#include "core/net/OrgBackendClientsImpl.h"
#include "core/net/OurRelaysStore.h"
#include "core/net/RelayPins.h"
#include "core/net/SwitchableDirectoryClient.h"
#include "core/net/IPushDeviceClient.h"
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
#include "feature/delivery/LinkStatus.h"
#include "feature/delivery/RelayAccess.h"
#include "core/net/RelayRegistrationsWorkflow.h"
#include "core/net/ProfileIconClient.h"
#include "core/people/MeshHopPolicy.h"
#include "lib/pricing/PaymentPromiseStore.h"
#include "lib/pricing/PaymentPromiseLifecycle.h"
#include "lib/pricing/PaymentPromiseWireCodec.h"

#include <atomic>
#include <unordered_map>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <shared_mutex>
#include <string>
#include <unordered_set>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

class AttachmentFetchWorkflow;
class IPeerSessionStore;

/**
 * The senders whose files download by themselves: every listed contact not blocked, by its id and its account id. A
 * sender in an earlier set and not in a later one was removed or blocked: its queued automatic downloads go
 * (AttachmentFetchWorkflow::CancelQueuedFromSender).
 */
std::unordered_set<std::string> AutoDownloadSenders(const std::vector<Contact>& contacts);
std::vector<std::string> SendersNoLongerAutoDownloaded(const std::unordered_set<std::string>& before,
                                                       const std::unordered_set<std::string>& after);

/**
 * The hub's look at who sends files that download by themselves (UI thread): taken at Initialize and again after every
 * contacts change; a sender removed or blocked in between has its queued automatic downloads dropped.
 */
class AutoDownloadSenderWatch {
public:
  /** The senders now. A contacts list that cannot be read leaves none known: the next change then drops nothing. */
  void Reset(const ContactsStore& contacts);
  /** After a contacts change (a list that cannot be read changes nothing). */
  void OnContactsChanged(const ContactsStore& contacts, AttachmentFetchWorkflow* downloads);

private:
  std::optional<std::unordered_set<std::string>> senders_;
};

/**
 * App-only messaging composition root (also known as ConversationsCore).
 *
 * Ownership planes:
 * - **ConversationsCore (this class):** inbox/P2P/groups/router, policy timers, messaging's part of the mesh (its
 *   transports, attached and detached when the session says: AttachToMesh / DetachFromMesh).
 * - **The profile's stores and data objects (`ProfileData`):** the app's profile session's (feature/product's
 *   ProductStack, CR029 move 2a) — the thread store, peer sessions, rosters, prefs, mentions, invite links, relay
 *   grants, kept cards, the content store, the address book, the identity, the pricing stores. The session opens them
 *   before Initialize and closes them after Shutdown; the hub borrows them in between (raw pointers, a share of the
 *   content store), hooks into them at Initialize and lets go of each at Shutdown where it once freed it. It frees
 *   none of them.
 * - **The session's runtimes (`SessionRuntimes`, CR029 move 2a step 2a-2):** the profile session's (ProductStack's) for
 *   its whole life; the hub borrows them (references, from its construction to its end), sets their ports (what they
 *   read of messaging), opens and closes them with each profile at the steps of Initialize and Shutdown where it always
 *   did, and forwards the accessors it had. Their profile part — the peers' key resolver and the directory nicknames
 *   — the session opens before Initialize and closes after Shutdown; the hub borrows it in between (pointers). A hub
 *   built alone (a test's) owns runtimes of its own and opens and closes their profile part itself. They are:
 *   - **Our relays (`relays_`):** delivery's `RelayAccess` (CR029 move 2b) — the backend's clients, the relays this
 *     account uses and their identity pins, My relays and the push bindings. The hub answers its ports (a pin change
 *     re-issuing our card, messaging up, shutdown).
 *   - **The account's registrations (`registrations_`):** account's `ProviderRegistrations` (CR029 2c, profile-model
 *     PM014; today at our relays) — the preferred relay's registration and our other relays'. RelayAccess asks it
 *     (AccountRegistrations); the hub answers its ports (our card, the identity, messaging up, the locker).
 *   - **Our own account (`own_account_`):** account's `OwnAccount` (CR029 2c) — our card (its relays, re-issuing and
 *     announcing it, getting it back from our relays), our devices (multi-device M021) and linking a device (M027), the
 *     account locker and a restore from the recovery phrase (M023), our profile. The hub answers its ports (the
 *     stores, the orchestrator's own card and sends, what the locker keeps of groups, cards and grants, the lifecycle).
 *   - **The people we know (`known_people_`):** account's `KnownPeople` (CR029 2c; it does not reach OwnAccount) — our
 *     contacts and the peers whose cards we hold, kept fresh: the profiles' refresh and the contact page's Refresh,
 *     their photos, contact cards, the directory's lookup cards, where cards are asked. The hub lends it the people's
 *     data it reads (the address book, the kept cards, the key resolver: the session's) and answers its ports (the
 *     stores, the settings' directories, the orchestrator's card fetch and routes, the pages' redraw).
 *   - **The status line (`link_status_`):** delivery's `LinkStatus`, told the network and the relay's polls.
 *   - **The system-control registry (`system_controls_`):** the hub binds messaging's and pricing's families; the
 *     session hands the same registry to calls.
 *   - **People's key stores and resolver, the directory nicknames** (`signing_key_store_`, `account_keys_`,
 *     `directory_shadows_`; the KEM keys reach the hub through the resolver).
 * - **The mesh (MeshHost):** its owner's (feature/product's ProductMesh, which builds it for the profile's role and
 *   holds its mechanics, CR018); the profile session brings it up and stops it (SessionMesh, CR029 move 2a step 2a-4)
 *   at the points the hub reports, and decides on it (who may learn our address, the LAN, the ephemeral listen). The
 *   hub reads it through `HubMeshOwner` (the running host, connectivity, reachability) and keeps the settings it
 *   publishes from (MeshSettings).
 * - **Its one listener (`HubLifecycleListener`, CR029 move 2a step 2a-3):** the profile session (ProductStack), which
 *   runs the features riding the profile as its participants, messaging being one of them. The
 *   hub reports the points of its lifecycle (stores opened, messaging built, the mesh's points, teardown) to it, at the
 *   points, threads and order it always drove its participants, and lends messaging (the orchestrator, the router, the
 *   groups, the inbox); the profile's stores and runtimes are the session's, the mesh and its neutral objects the mesh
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

  /** A hub built alone (a test's, a tool's): it owns runtimes of its own and stands in for the session for them. */
  ConversationsHub();
  /**
   * The app's: on the profile session's runtimes (ProductStack's), borrowed for the hub's life; they must outlive it.
   * The hub sets their ports here and takes them (and its other hooks on them) off when it goes.
   */
  explicit ConversationsHub(SessionRuntimes& runtimes);
  /** Shutdown, then the hub's ports and hooks come off the runtimes (they outlive it). */
  ~ConversationsHub();

  /**
   * Core inbox/AI on the profile's stores — profile vault unlock is separate (ProfileSecretsEngine). `profile`: opened
   * by the app's profile session (ProfileData::Open, then its runtimes' profile part: SessionRuntimes::OpenProfile),
   * borrowed until Shutdown; both must outlive Shutdown. When it fails (the listener refused the stores) the profile's
   * stores stay borrowed, but what it opened of the runtimes is closed again and the identity let go of.
   */
  Roe<void> Initialize(const HubSettings& settings, ProfileData& profile);
  /** Lets go of the profile's stores and the runtimes' profile part (the session closes them after this). */
  void Shutdown();
  /**
   * Quit when the runtime teardown quiesce timed out: persist stores but free nothing
   * (running tasks may still touch them — THREADING.md § Teardown quiesce).
   */
  void FlushForExit();
  bool IsInitialized() const { return initialized_; }

  /**
   * Mark app shutdown so an in-flight EnsureMessagingReady / StartMesh must not finish
   * bring-up (and must discard a partial stack). Call before AppRuntime::Shutdown joins
   * the unlock worker — otherwise mesh comes up during join and StopMesh runs with no pool.
   * The listener hears OnShutdownRequested (what rides the hub unblocks its waits) before the mesh is told to stop.
   * Any thread. The app asks it of the session (ProductStack::RequestShutdown).
   */
  void RequestShutdown();
  /** Undo RequestShutdown when the teardown was abandoned (profile reset quiesce timed out). */
  void CancelShutdownRequest();

  /**
   * App-owned profile vault/DEK service, bound by the session (ProductStack::BindSecrets). Bind before
   * EnsureMessagingReady. The DEK consumers are registered at Initialize and unregistered at Shutdown, at points whose
   * order matters (the peer blob service goes when the mesh stops).
   */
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
   * k5: the device's network changed (any thread; the session's network watch calls it, tests may too). The session
   * hears it first (the mesh re-validates its links and addresses; calls re-anchor / retry their upgrade), then
   * messaging: the status line, our relays and card, the downloads' kind of network.
   */
  void OnLocalNetworkChanged(const NetworkChange& change);

  /**
   * The hub's one listener (non-owning; the profile session): set before Initialize, cleared (nullptr) after Shutdown,
   * before it goes. It hears the hub's lifecycle points (HubLifecycleListener); read from any thread.
   */
  void SetLifecycleListener(HubLifecycleListener* listener);

  // --- Lent to what rides the hub (through the session) ---------------------
  /** Null until a messaging stack is built (and after it is dropped). */
  MeshDeliveryOrchestrator* MeshMessagingOrNull() { return mesh_messaging_.get(); }
  /** The session's system-control registry (SessionRuntimes): the hub binds its families there. */
  SystemControlRegistry& SystemControls() { return system_controls_; }
  /** The group rosters (from stores open to hub teardown; null outside that). */
  IGroupRosterStore* GroupRosterOrNull() { return group_roster_; }
  std::string ProfileDbPath() const { return profile_db_path_; }
  /** The profile's content store (private and public objects; Me → Storage), from Initialize to teardown. */
  std::shared_ptr<CasStore> Content() const { return content_; }
  const std::string& ProfileId() const { return profile_id_; }

  // --- The mesh: the session brings it up and stops it (CR018, CR029 move 2a step 2a-4) ---------------------
  /** The settings' mesh slice as the hub holds it (Initialize's, then Apply's). The hub's thread (and the bring-up's). */
  const MeshConfig& MeshSettings() const { return config_.mesh; }
  /** The settings' directory providers (Initialize's, then Apply's). */
  const DirectoryConfig& DirectorySettings() const { return config_.directory; }
  /** Shutdown was asked (RequestShutdown, Shutdown) and not undone: no bring-up may finish. Any thread. */
  bool ShutdownRequested() const { return shutdown_requested_.load(std::memory_order_acquire); }
  /**
   * The session's mesh bring-up finished (UI): unless shutdown was asked or messaging is not ready (false, nothing
   * done), messaging attaches its transports to the running mesh (AttachAmpMessagingStack), says whether the mesh is
   * ready (IsMeshReady) and tells the app (SetOnMeshReady).
   */
  bool AttachToMesh();
  /** The mesh is stopping (the session's StopMesh): messaging's Amp transports let go of it, before it stops. */
  void DetachFromMesh();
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
  /** ShareContact, saying where it stopped (the card could not be had, or the send failed). */
  ContactShareResult ShareContactStaged(const std::string& thread_id, const std::string& contact_id);
  /** False when no HTTP directory provider is configured (Directory() must not be called then). */
  bool HasDirectory() const { return relays_.HasDirectory(); }
  /** What the people search reads (PeopleSearch): the directory when one is configured, our identities. */
  PeopleSearchSources PeopleSearch() { return known_people_.PeopleSearch(); }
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
  std::shared_ptr<RelayPins> RelayIdentityPins() const { return relays_.Pins(); }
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
  PushBindingGate& PushGate() { return relays_.PushGate(); }
  /**
   * Our relays (delivery's, CR029 move 2b): the backend's clients, the relays this account uses and their pins, and
   * the push bindings (PushDeviceCoordinator takes it). The session's (SessionRuntimes), for the hub's whole life.
   */
  RelayAccess& Relays() { return relays_; }
  /** The org's client-compat client (shared, as Registration; none: not configured). Any thread. */
  std::shared_ptr<IClientCompatClient> ClientCompat() const;
  /** Profile data directory used for stores and client-compat cache. */
  const std::string& ProfileDataDir() const { return data_dir_; }
  /** `backends/{backend id}/` in the profile (profile-model PM004): what this device keeps of its backend's services. */
  const std::string& BackendDataDir() const { return backend_data_dir_; }
  /** Last mesh start failure (empty if ok; the mesh owner keeps it). For Network settings UX. */
  std::string LastMeshError() const;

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
  /**
   * Our node relays (node-relay NR4 step 5), beside My relays: adds the relay whose `pp-relay-v1:` link is in `text`,
   * checked over Amp (the mesh must be up), our own relays only for now. Blocks: a worker. The error's message is a code
   * (NodeRelaysWorkflow).
   */
  Roe<void> AddNodeRelay(const std::string& text);
  Roe<void> RemoveNodeRelay(const RelayId& relay_id);
  std::vector<NodeRelayStatus> NodeRelays();
  /** How contacts deliver to us (node-relay NR009): `first` or `all`, on our card. Blocks: a worker. */
  Roe<void> SetDelivery(DeliveryMode mode);
  /**
   * Invites to our node relays (node-relay NR008): `account_id` (a contact not blocked) to our relay `relay_id`, sent
   * with its link and renewed until revoked; revoking tells the relay (`delete_mail`: the invitee's waiting mail goes
   * now), then the invitee. Others' invites to us wait in PendingRelayInvites until accepted (the relay added). Block: a
   * worker.
   */
  Roe<void> InviteToMyRelay(const std::string& account_id, const RelayId& relay_id);
  Roe<void> RevokeRelayInvites(const std::string& account_id, bool delete_mail);
  std::vector<IssuedInvite> RelayInvitesIssued(const RelayId& relay_id);
  std::vector<ReceivedInvite> PendingRelayInvites();
  Roe<void> AcceptRelayInvite(const RelayId& relay_id);
  /** Forgets an invite to someone else's relay (the person declined it); a renewed one asks again. */
  Roe<void> DeclineRelayInvite(const RelayId& relay_id);
  DeliveryMode Delivery();
  /** Removes a relay of ours (not the preferred one); blocks: a worker. */
  Roe<void> RemoveOurRelay(const std::string& origin);
  /** Makes a relay of ours the preferred one; blocks: a worker. */
  Roe<void> MakeOurRelayPreferred(const std::string& origin);
  /** The account locker (M023 s3): publish this account's state; fetch a seed's. Null until messaging is built. */
  AccountLockerWorkflow* AccountLocker() { return own_account_.Locker(); }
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
  /** A tap on a download's ring: it stops and becomes a Download row (AttachmentFetchWorkflow::CancelDownload). */
  void CancelAttachmentDownload(const std::string& thread_id, const std::string& message_id);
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
  /**
   * The chat: download percents moved and nothing else did (JobKeyFor key -> percent, -1 waiting). Called on the UI
   * thread instead of the messages-changed callback.
   */
  void SetOnAttachmentProgress(std::function<void(const std::map<std::string, int>& percents)> callback);
  /** The percent of the download with JobKeyFor's `key` now (-1: waiting or none). */
  int AttachmentProgressForKey(const std::string& key) const;
  /** The chat: a picture's preview was made (`made`) or cannot be made. Called on the UI thread. */
  void SetOnChatPreviewDone(
      std::function<void(const std::string& thread_id, const std::vector<uint8_t>& content_hash, bool made)> callback);
  /** True once after an attachment download changed since the last call: the next chat sync's cause (metrics only). */
  bool TakeAttachmentChange() { return attachment_change_pending_.exchange(false); }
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
  /** P001: send `charge_required` and re-lock peer initiation billing. */
  Roe<void> SendChargeRequired(const std::string& peer_identity, std::optional<int64_t> floor_minor = std::nullopt);
  InitiationBillingStore* InitiationBilling() const { return initiation_billing_; }
  PaymentPromiseStore* PaymentPromises() const { return payment_promises_; }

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
  mesh::MeshHost* Mesh() { return MeshHostOrNull(); }
  const mesh::MeshHost* Mesh() const { return MeshHostOrNull(); }
  /**
   * The mesh's link count as the io lane last published it (once a second, desktop: the status bar's traffic popover).
   * Never takes the io lock: the status bar is drawn inside SDL's event watch during a live resize, where waiting for
   * it can deadlock against the pump posting to the UI (#816). 0 before the mesh is up.
   */
  size_t MeshLinkCount() const;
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
  const Host& HostKind() const { return host_; }
  /** The endpoints an empty config entry falls back to (the app's platform defaults); set before Initialize. */
  void SetBackendDefaults(BackendClientSet::Endpoints defaults) { relays_.SetDefaults(std::move(defaults)); }
  /**
   * G022: whether this device is in the live session `session_id` right now with `inviter` in it (the app's to say:
   * the session's participants ride the hub, messaging never names them). A stranger's group invite made there may
   * reach us. Set before Initialize; any thread.
   */
  void SetInLiveSessionQuery(GroupInviteGate::InLiveSessionFn query) { in_live_session_ = std::move(query); }
  /**
   * G022: the group invites made during the live session `session_id` still waiting here, oldest first (none before
   * unlock).
   */
  std::vector<GroupInviteGate::InviteInSession> GroupInvitesInSession(const std::string& session_id) const;

  void SetOnReachabilityUpdated(std::function<void()> callback);
  /**
   * The status line's state (#175): the OS network and the relay's last poll, combined — delivery's LinkStatus (CR029
   * move 2b), which the hub owns, tells the network and the relay's polls, and forwards to.
   * The callback fires on a change only (any thread: the OS monitor, the poll worker, the coordinator timer).
   * Set before StartNetworkWatch; nullptr clears it.
   */
  using LinkState = LinkStatus::State;
  static constexpr std::chrono::milliseconds kLinkUnknownGrace = LinkStatus::kUnknownGrace;
  void SetOnLinkStateChanged(std::function<void(LinkState)> callback) {
    link_status_.SetOnChanged(std::move(callback));
  }
  LinkState CurrentLinkState() const { return link_status_.Current(); }
  /** The relay health reported by the orchestrator's poll worker (public so a test can feed it). */
  void OnBriefRelayHealthChanged(MeshDeliveryOrchestrator::BriefRelayHealthState health);
  /** Test seam: how the 5 s "no poll result yet" timer is scheduled (default: AppRuntime coordinator one-shot). */
  void SetLinkGraceScheduler(std::function<void(std::chrono::milliseconds, std::function<void()>)> scheduler) {
    link_status_.SetGraceScheduler(std::move(scheduler));
  }
  /** -1 = no report yet, 0 = offline, 1 = online. */
  int NetworkOnline() const { return link_status_.NetworkOnline(); }

  void BindAgentInbound(AgentInboundPorts ports);
  PeerSigningKeyStore& SigningKeys();
  /** The nickname on the account card kept for `account_id` (a group roster carries members' cards); empty if none. */
  std::string KeptCardNickname(const std::string& account_id);

  /** Idle sweep / session policy tick (coordinator ~1s). Amp UDP is MeshHost MeshPump. */
  void TickMesh();
  /** Drop cold peer connections (Android background): the session re-evaluates the mobile ephemeral listen. */
  void SuspendMeshColdPeers();
  /** The app went to the background / came back (AppLifecycle): the mesh follows. */
  void OnAppBackground();
  void OnAppForeground();

  void SetOnMessagingReady(std::function<void()> callback);
  /** Fired on UI thread when async mesh bring-up finishes (success or soft-fail). */
  void SetOnMeshReady(std::function<void()> callback);
  /**
   * An urgent wake (an opaque push, BackgroundSyncScheduler::ConsumeUrgentWake) for a participant riding the hub: told
   * on the UI thread, before the inbox syncs. Set by the app (its calls' screen); nullptr clears it.
   */
  void SetOnParticipantWake(std::function<void()> callback);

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
  /**
   * The kept cards' readers: the directory's lookup cards kept (KnownPeople's), a stranger's price read from its card
   * (pricing's: messaging's).
   */
  void WireCardReaders();
  void UnwireCardReaders();
  /** Our relays to messaging: the inboxes it polls, the sender, the origins (multi-relay R2), and registration. */
  void WireOurRelays();
  void WireRelayAuthSigner();
  /** The identity the relay signer signs with (identity_'s: set with it, cleared before it goes). Waits for a signing. */
  void SetSigningIdentity(IdentityStore* identity);
  /** Undo BuildMessagingStack and the session's mesh start without a full hub Shutdown (shutdown race). */
  void DiscardMessagingBringUp();
  /** The listener now (null: none); any thread. */
  HubLifecycleListener* Listener() const { return listener_.load(std::memory_order_acquire); }
  /** The running mesh (the owner's), or null. Any thread. */
  mesh::MeshHost* MeshHostOrNull() const;
  /** A contact removed or blocked since the last look: its queued automatic downloads go. UI thread. */
  void DropDownloadsOfGoneContacts();
  void NotifyMessagingBuilt();
  void NotifyPolicyPrefs(const PolicyPrefs& prefs);
  /**
   * The status line's relay health port, bound to the orchestrator just built (its delivery's health) / taken off before
   * the orchestrator goes (under the status line's lock: a report on another thread in progress finishes first).
   */
  void BindLinkStatus();
  void UnbindLinkStatus();
  /** The messaging objects (orchestrator, groups, actions) over the open stores; the listener told. */
  void BuildMessagingObjects();
  /** Unlock: the relay-capable stack ready to use (built at Initialize; rebuilt after a discard). */
  Roe<void> BuildLocalMessagingStack();
  /** Attach Amp links from the running mesh to the orchestrator. */
  Roe<void> AttachAmpMessagingStack();
  void NotifyMessagingReady();
  void NotifyMeshReady();

  void NotifyPeerIconsChanged();

  void StartCoordinatorTimers();
  void StopCoordinatorTimers();
  /** Both constructors: `own` for a hub built alone, else `borrowed` (the session's). */
  ConversationsHub(std::unique_ptr<SessionRuntimes> own, SessionRuntimes* borrowed);
  /** ~ConversationsHub's: the ports and hooks the hub set on the runtimes come off (they outlive it). */
  void UnhookRuntimes();

  /** The runtimes of a hub built alone (first: they go after everything of the hub's); none: the session's. */
  std::unique_ptr<SessionRuntimes> own_runtimes_;
  /**
   * The session's runtimes (SessionRuntimes; or own_runtimes_), for the hub's whole life: they outlive it. The hub sets
   * their ports at construction and takes them off when it goes (~ConversationsHub).
   */
  SessionRuntimes& runtimes_;
  /** System-control families features bind (the hub's, pricing's, the call stack's): read by receive threads. */
  SystemControlRegistry& system_controls_;
  /** Peers' keys as last resolved; cleared when the session closes a profile. */
  PeerSigningKeyStore& signing_key_store_;
  /**
   * Our relays (delivery's RelayAccess, CR029 move 2b): the backend's clients (the preferred relay's, the directory, our
   * other relays'), My relays and the pins. Opened at Initialize (OpenOurRelays); its workflows close first at
   * Shutdown, its clients near the end (after what holds them: the locker, the orchestrator's sender, the actions'
   * directory, the directory nicknames).
   */
  RelayAccess& relays_;
  /**
   * The account's registrations (account's ProviderRegistrations, CR029 2c, PM014): the preferred relay's and our
   * other relays'. Opened at Initialize after our relays; closed at Shutdown, after My relays and before the identity
   * goes.
   */
  ProviderRegistrations& registrations_;
  /**
   * Our own account (account's OwnAccount, CR029 2c): our card, our devices and linking, the account locker (M023, on
   * the backend's locker client) and a restore, our profile. Its locker closes at Shutdown before the identity it seals
   * with goes; the rest after the people we know.
   */
  OwnAccount& own_account_;
  /**
   * The people we know (account's KnownPeople, CR029 2c): contacts and the peers whose cards we hold, kept fresh. Our
   * relays' directory card hook holds it from WireCardReaders to Shutdown's UnwireCardReaders; the people's data it
   * reads (the address book, the kept cards, the key resolver) are the session's, let go of at Shutdown after its Close.
   */
  KnownPeople& known_people_;
  /**
   * The status line state: the OS network + our preferred relay's health (delivery's LinkStatus, CR029 move 2b), across
   * messaging sessions; its port resets the orchestrator's health copy (bound to each orchestrator while it lives:
   * BindLinkStatus). Its grace timer stops at Shutdown.
   */
  LinkStatus& link_status_;

  std::string data_dir_;
  std::string backend_data_dir_;
  std::string profile_id_;
  HubSettings config_; // UI (the hub's thread)
  /** The policies in force (from the settings, then Apply). */
  PolicyPrefs policy_;
  AgentInboundPorts agent_inbound_;
  ProfileSecretsEngine* secrets_ = nullptr;

  // --- ConversationsCore stores (borrowed: the session's ProfileData) / HTTP / inbox -----------------
  // From Initialize to Shutdown; null outside that (each is let go of at Shutdown where the hub once freed it).
  IThreadStore* store_ = nullptr;
  ContactsStore* contacts_ = nullptr;
  IdentityStore* identity_ = nullptr;
  /**
   * What the relay signer signs with, shared with it (our relays' clients may hold it past the hub): the identity under a
   * lock each signing holds (shared), so clearing it waits for one in progress and none reaches it after.
   */
  struct SigningIdentity {
    std::shared_mutex mu;
    IdentityStore* identity = nullptr;
  };
  std::shared_ptr<SigningIdentity> signing_identity_ = std::make_shared<SigningIdentity>();
  InitiationBillingStore* initiation_billing_ = nullptr;
  PaymentPromiseStore* payment_promises_ = nullptr;
  IPeerSessionStore* psk_store_ = nullptr;
  IControlLaneSeenStore* control_lane_seen_ = nullptr;
  /** The relay grants we hold and gave (MR005; profile.db). */
  IRelayGrantStore* relay_grants_ = nullptr;
  /** Who we give a grant: contacts not blocked, members of our groups. */
  std::unique_ptr<RelayGrantPeers> grant_peers_;
  /** Renews the grants in time (and issues missing ones) while messaging runs. */
  uint64_t relay_grant_timer_id_ = 0;
  static constexpr int64_t kRelayGrantSweepIntervalMs = 6LL * 60 * 60 * 1000;
  /** Initialize's step: our relays (relays_.Open: the pins, My relays), then our other relays' registrations. */
  void OpenOurRelays(const HubSettings& settings);
  /**
   * Initialize failed (a listener refused the stores): what it opened of the runtimes closes, in Shutdown's order, and
   * the identity is let go of, so nothing of the runtimes holds the profile's identity until the next Initialize.
   */
  void CloseRuntimesOfAFailedInitialize();
  /** RelayAccess' ports: what of the hub (the pins settled, messaging up) it reads, and the account's registrations. */
  RelayAccess::Ports RelayAccessPorts();
  /** ProviderRegistrations' ports: what of the hub (our card, the identity, messaging up, the locker) it reads. */
  ProviderRegistrations::Ports ProviderRegistrationsPorts();
  /**
   * Initialize's step: the people we know open (the contact cards, the profile refresh and the contact page's Refresh,
   * and their hooks), and our own photo's sync.
   */
  void OpenContactCards();
  /**
   * BuildMessagingObjects' steps: what the account locker reads and takes of the hub's layers (groups, card floors,
   * relay grants; OwnAccount adds ours), and My relays' hooks on the orchestrator.
   */
  AccountLockerWorkflow::Sources LockerSources();
  void WireMyRelaysHooks();
  /** Shutdown's steps: the orchestrator's and the inbox's hooks into the hub go; the DEK consumers are unregistered. */
  void UnhookMessaging();
  void UnregisterDekConsumers();
  /** OwnAccount's ports: what of the hub (the stores, our own card and its sends, the locker, the lifecycle) it reads. */
  OwnAccount::Ports OwnAccountPorts();
  /** KnownPeople's ports: what of the hub (the stores, the directories, the card fetch and routes, the redraw) it reads. */
  KnownPeople::Ports KnownPeoplePorts();
  std::mutex contacts_changed_mu_;
  std::function<void()> on_contacts_changed_;
  /** UI thread: who sends files that download by themselves, at the last contacts change (taken at Initialize). */
  AutoDownloadSenderWatch auto_download_senders_;
  /** My relays' ports that are the account's (the main device, apply, the preferred registration, the announce). */
  MyRelaysWorkflow::Ports MyRelaysPorts();
  /**
   * Runs `task` on the hub's thread (UI) and waits for it; inline when already there. False when it was not taken
   * within 10 s, or before the hub shuts down: it then never runs.
   */
  bool RunOnHubThread(std::function<void()> task);
  /** Checks which other relays are due a registration while messaging runs. */
  uint64_t relay_registration_timer_id_ = 0;
  static constexpr int64_t kRelayRegistrationCheckIntervalMs = 60 * 1000;
  /** The stores encrypted at rest (the profile's data key goes to them). */
  std::vector<IDekConsumer*> at_rest_;
  /** The profile's (copies: they stay after Shutdown, as they always did). */
  std::string profile_db_path_;
  std::function<uint64_t()> message_store_bytes_;
  IGroupRosterStore* group_roster_ = nullptr;
  IThreadLocalPrefsStore* thread_prefs_ = nullptr;
  /** Unread mentions of this account (G015 marker). */
  IThreadMentionsStore* thread_mentions_ = nullptr;
  std::unique_ptr<GroupInviteGate> group_invite_gate_;
  GroupInviteGate::InLiveSessionFn in_live_session_;
  /** The directory nicknames of strangers (the session's runtimes' profile part), from Initialize to Shutdown. */
  DirectoryShadowCache* directory_shadows_ = nullptr;
  std::unique_ptr<PeerDisplayResolver> peer_labels_;
  /** What the membership workflows send through (the orchestrator's sends and inbox); made and dropped with them. */
  std::unique_ptr<HubGroupMembershipMessaging> group_messaging_;
  std::unique_ptr<GroupMembershipWorkflow> group_membership_;
  /** The invite links this device made (G021); may be null (a test's stores). */
  IGroupInviteLinkStore* invite_links_ = nullptr;
  std::unique_ptr<GroupInviteLinkWorkflow> group_links_;
  /** Account cards this device has checked and kept (people's PeerCards over profile.db's rows). */
  PeerCards* peer_cards_ = nullptr;
  /**
   * A share of the profile's content store (the session's), lent to attachments and the blob transport (they may
   * outlive a teardown); dropped at Shutdown.
   */
  std::shared_ptr<CasStore> content_;
  /**
   * Peers' signing and KEM keys: kept cards, else the directory when one is configured (the session's runtimes'
   * profile part), from Initialize to Shutdown.
   */
  AccountKeyResolver* account_keys_ = nullptr;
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
  std::function<void(int percent)> on_blob_space_warning_;
  void CheckBlobSpace(bool after_quota_error);
  struct AttachmentSendJob {
    std::string thread_id;
    ThreadKind kind = ThreadKind::Direct;
    std::shared_ptr<OutgoingAttachmentStore> store;
    std::string record_id;
    std::shared_ptr<const ByteVector> plaintext;
    ByteVector dek;
    int64_t started_ms = 0; // util::MonotonicNowMs: the transfer metric's duration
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
  /** Messages whose tap-resend (ResendMessageAsync) is being started: a second tap meanwhile sends nothing. */
  std::mutex tap_resends_mu_;
  std::set<std::string> tap_resends_;
  std::unique_ptr<MeshDeliveryOrchestrator> mesh_messaging_;
  std::unique_ptr<ContactActionDispatcher> actions_;
  std::unique_ptr<MessageRouter> router_;

  /** The one listener (the profile session), from before Initialize to after Shutdown; read from any thread. */
  std::atomic<HubLifecycleListener*> listener_{nullptr};

  // --- The mesh (the owner's; the session starts and stops it) ---------------------------------------------
  HubMeshOwner* mesh_owner_ = nullptr;
  Host host_;
  std::function<void()> on_peer_icons_changed_;
  /** Me → Storage's callbacks: set on the UI thread, read (copied under the lock) where a change is reported. */
  std::mutex storage_callbacks_mu_;
  std::function<void()> on_stored_attachments_changed_;
  std::atomic<bool> attachment_change_pending_{false};
  std::function<void(const std::map<std::string, int>& percents)> on_attachment_progress_;
  std::function<void(const std::string& thread_id, const std::vector<uint8_t>& content_hash)> on_grid_thumbnail_ready_;
  std::function<void(const std::string& thread_id, const std::vector<uint8_t>& content_hash, bool made)>
      on_chat_preview_done_;
  /** Guards the workflow's change reports and their UI posts: invalidated at Shutdown and when the hub goes. */
  pp::Lifetime storage_callbacks_lifetime_;
  std::function<void()> on_messaging_ready_;
  std::function<void()> on_mesh_ready_;
  std::function<void()> on_participant_wake_;
  bool initialized_ = false;
  /** The kept account cards are read once, after unlock (they live in the chat store). */
  bool kept_cards_loaded_ = false;
  bool messaging_ready_ = false;
  /** AppLifecycle listeners (OnAppBackground / OnAppForeground), removed at Shutdown. */
  uint64_t lifecycle_background_id_ = 0;
  uint64_t lifecycle_foreground_id_ = 0;
  /** Messaging's transports are attached to a running mesh (AttachToMesh); cleared when messaging goes. */
  bool mesh_ready_ = false;
  std::atomic<bool> shutdown_requested_{false};
  /** Grants the locker carried (a sync, a restore) into the grant store, each checked (RelayGrantCoordinator). Worker. */
  void TakeLockerGrants(const std::vector<AccountStateGrant>& grants, bool look_up_keys);
  /** How often the locker is synced while running (another device's contact edits arrive this way). */
  static constexpr int64_t kLockerSyncIntervalMs = 10 * 60 * 1000;
  uint64_t locker_sync_timer_id_ = 0;
  /**
   * Recreate the groups a restore brought back (OwnAccount keeps them), then check the members of every group still
   * checking.
   */
  void ResumeGroupRosterChecks();
  uint64_t hub_policy_timer_id_ = 0;
  /**
   * Where large attachment transfers run (see LargeTransferLane): one upload thread and one download thread,
   * one job at a time each. Declared last so it is destroyed first, and stopped + joined in Shutdown() and the
   * destructor before anything a job uses goes away.
   */
  LargeTransferLane transfer_lane_;
};

/** Preferred name for the app messaging assembler (borrows MeshHost; the profile session hears its lifecycle). */
using ConversationsCore = ConversationsHub;

} // namespace pbr
