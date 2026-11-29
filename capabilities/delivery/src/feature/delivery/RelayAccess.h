#pragma once

#include "domain/delivery/RelayInboxCoordinator.h"
#include "domain/registration/RelayRegistrationsWorkflow.h"
#include "feature/delivery/MyRelaysWorkflow.h"
#include "feature/delivery/PushBindingGate.h"
#include "feature/delivery/RelayRegistrationSignal.h"
#include "lib/delivery/BackendClientSet.h"
#include "lib/net/IPushDeviceClient.h"
#include "lib/net/OurRelaysStore.h"
#include "lib/net/RelayPins.h"
#include "lib/net/SwitchableDirectoryClient.h"
#include "lib/people/AccountStateCodec.h"
#include "lib/people/IdentityStore.h"
#include "common/Module.h"
#include "common/ServiceEndpoints.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * Relay access: how this profile reaches relays and is reachable at them, on the records plane below the products
 * (capability-repos CR029 move 2b, its first cut out of messaging's hub). What goes through them is DeliveryHost's. It
 * holds the backend's clients for one profile (BackendClientSet, built from the settings and My relays' list), the list
 * itself (OurRelaysStore, changed through MyRelaysWorkflow), the identity each relay of ours and the org's origins are expected to prove (RelayPins, MR007 /
 * MR008), our account on our other relays (RelayRegistrationsWorkflow, multi-relay R2), the push bindings there
 * (PushBindingGate; PushDeviceCoordinator) and what the relay's polls say of our registration (B216).
 *
 * What is not delivery's reaches it through Ports its owner sets (the conversations hub, which owns one and delegates
 * to it): our account card (the registrations carry it; a pin change re-issues it), the preferred relay's registration
 * (the identity's), whether messaging is up, and the owner's shutdown. My relays' account-side ports (the main
 * device, `apply`, the preferred relay's registration, the announce) are the owner's too (Open).
 *
 * Threads as the owner's: the clients are applied, and the relays' identities expected and checked, on the owner's
 * thread (the hub's, UI); the accessors that say so are read from any thread (copies under a lock).
 */
class RelayAccess : public Module {
public:
  /** What it reads of the app's settings, as values (CR015): the owner projects them (HubSettings). */
  struct Settings {
    /** The org's relay (config `relay`): client compatibility, and the first of our relays by default. */
    ServiceEndpointConfig relay;
    /** Our other relays' base URLs (`relay.extra_base_urls`, multi-relay R2), after `relay`'s; read at start. */
    std::vector<std::string> relay_extra_base_urls;
    DirectoryConfig directory;
    ServiceEndpointConfig registration;
    /** The backend table's other services by their own addresses (profile-model PM002): **empty is absent**. */
    std::string account_locker_url;
    std::string client_compat_url;
    std::string llm_token_url;
    /** A developer build: a relay added may be plain `http://` or not on a public host; a bare origin of ours pins on first use. */
    bool developer_relays = false;
    /** The org's origins may be pinned on their first valid certificate when nothing names their relay id (MR008 item 4). */
    bool org_first_use = false;
    /** The build names a placeholder for the org relay's id: it fails closed (never used, never pinned on first use). */
    bool org_relay_pending = false;
    /** The build's certificate for the org's relay (standard base64; "" none): the floor its pins start from (Q10). */
    std::string org_relay_certificate_b64;
  };

  /** What the owner answers for it. Set once (SetPorts), before Open; a port not set answers no / nothing. */
  struct Ports {
    /** The owner shuts down (any thread): what is queued does nothing. */
    std::function<bool()> stopping;
    /** Messaging is up (any thread): the registrations, the pins' follow-ups and the push bindings wait for it. */
    std::function<bool()> messaging_ready;
    /** What register/finish carries on our other relays: our account card (RelayRegistrationsWorkflow::SetCard). */
    std::function<RegistrationPublishOpts()> registration_card;
    /**
     * The pins changed and no identity check is in progress (the owner's thread, messaging up): our card's relays
     * follow, and the card goes out when they changed. The page reads the list again after it.
     */
    std::function<void()> pins_settled;
    /** The preferred relay no longer holds our registration (a worker, messaging up): it is made again. */
    std::function<void(int64_t now_ms)> heal_preferred;
    /** The Account ID our relays know us by, once registered (empty: not registered). Any thread, messaging up. */
    std::function<std::string()> registered_account_id;
  };

  RelayAccess();

  void SetPorts(Ports ports) { ports_ = std::move(ports); }
  /** The endpoints an empty config entry falls back to (the app's platform defaults); before the clients are built. */
  void SetDefaults(BackendClientSet::Endpoints defaults) { clients_.SetDefaults(std::move(defaults)); }

  // --- The profile's lifetime (the owner's thread) ------------------------------
  /**
   * The profile opens (`data_dir`, the identity our registrations sign with): the pins, My relays (its list, seeded
   * once from the deployment's relay and the config) and our other relays' registrations. Before the clients are
   * built: each signs for its relay's pin (MR007). `my_relays`: My relays' ports the owner fills (main_device, apply,
   * register_preferred, preferred_registration, announce); the others are ours.
   */
  void Open(const Settings& settings, const std::string& data_dir, IdentityStore& identity,
            MyRelaysWorkflow::Ports my_relays);
  /** A relay the person added may be on a private address (Settings::developer_relays). Before ApplyClients. */
  void AllowLocalRelays(bool allowed) { clients_.SetLocalRelaysAllowed(allowed); }
  /** The clients follow `settings` and our list: built, rebuilt or kept (BackendClientSet::Apply). */
  void ApplyClients(const Settings& settings);
  /**
   * The relay ids every relay of ours and the org's origins are expected to prove (MR008): the org's from the build or
   * the config (`relay.relay_id`, `registration.relay_id`) with the build's certificate as its floor, ours from the
   * list. Before the card lists them.
   */
  void ExpectRelayIdentities(const Settings& settings);
  /**
   * Checks our relays' and the org's origins' identity answers against their addresses, once per run each, on a worker
   * (a developer build's bare origin is pinned on first use). On the owner's thread: it reads the clients.
   */
  void CheckRelayIdentitiesSoon();
  /** CheckRelayIdentitiesSoon from any thread (the network back, the app in front): whatever a fetch's backoff. */
  void RecheckRelayIdentitiesSoon();
  /** Signs the relay, push-device, blob and locker requests (the profile's identity). */
  void SetSigner(RelayAuthSigner signer) { clients_.SetSigner(std::move(signer)); }
  /**
   * Our other relays to their registrations (each with what it answered before this start); returns our relays'
   * inboxes, preferred first, for messaging to poll.
   */
  std::vector<RelayInbox> WireRegistrations();
  /**
   * Shutdown's first step: My relays (a change in progress ends; its ports stop at `stopping`), then the other relays'
   * registrations (a queued run, a revoke), before the identity they sign with goes.
   */
  void CloseWorkflows();
  /** Shutdown's: every client goes and the pins' hooks are cleared (a client in flight may hold the pins longer). */
  void CloseClients();

  // --- The clients ----------------------------------------------------------------
  BackendClientSet& Clients() { return clients_; }
  const BackendClientSet& Clients() const { return clients_; }
  /** The one directory client everything keeps; its backend follows the configuration (none: not configured). */
  SwitchableDirectoryClient& Directory() { return directory_; }
  /** False when no HTTP directory provider is configured. */
  bool HasDirectory() const { return directory_.Configured(); }
  /** The preferred relay's message client (shared: work in flight keeps the one it started with, MR006). Owner's thread. */
  std::shared_ptr<IRelayClient> Relay() const { return relay_; }
  /**
   * The preferred relay's registration client, shared: a registration in flight keeps the one it started with when a
   * preferred change replaces it (MR006). Never null (a stand-in that refuses when none is configured). Any thread.
   */
  std::shared_ptr<IRegistrationClient> Registration() const;
  /** The preferred relay's push-device client (shared, as Registration; none: not configured). Any thread. */
  std::shared_ptr<IPushDeviceClient> PushDevices() const;
  /** The org's client-compat client (shared, as Registration; none: not configured). Any thread. */
  std::shared_ptr<IClientCompatClient> ClientCompat() const;
  /** The preferred relay's blob client now (none: not configured); a send holds its copy until it ends. Any thread. */
  std::shared_ptr<IBlobClient> BlobClient() const;
  /** Our relays' origins, preferred first (multi-relay R2). */
  std::vector<std::string> OurRelayOrigins() const;
  /** The message client of our relay at `origin` (shared; none when it is not ours). */
  std::shared_ptr<IRelayClient> OurRelayClient(const std::string& origin) const;
  /** Our other relays that hold our registration, with their push-device clients (multi-relay R2). */
  std::vector<std::pair<std::string, std::shared_ptr<IPushDeviceClient>>> OtherRelayPushDevices();
  /** Keeps this device's push binding off the running backend while a switch to another one awaits restart. */
  PushBindingGate& PushGate() { return push_gate_; }

  // --- Our relays and their identities ---------------------------------------------
  /** My relays' list (MR006); null before the profile opens. */
  OurRelaysStore* Store() const { return our_relays_.get(); }
  /** The profile's relay pins (MR007); none before the profile opens and after CloseClients. Any thread. */
  std::shared_ptr<RelayPins> Pins() const;
  /** Our account on our other relays (multi-relay R2); none before Open and after CloseWorkflows. Any thread. */
  std::shared_ptr<RelayRegistrationsWorkflow> OtherRelayRegistrations() const;
  /** Changing the list (MR006); none before Open and after CloseWorkflows. Any thread (the page's worker). */
  std::shared_ptr<MyRelaysWorkflow> MyRelays() const;
  /** A pin the store keeps when full: ours and the org's origins (the only ones pinned). Any thread. */
  bool KeepsPin(const std::string& origin);
  /**
   * `client-compat` carried the org relay's certificate: offered to the relay pins (on a worker) for the relay id the
   * org's relay is expected to prove; kept when it verifies and is higher than the one held (SIGNED_FORMATS § 3.4).
   */
  void OfferOrgRelayCertificate(const std::string& certificate_b64);
  /** Registers on our other relays that are due, off the caller's thread. */
  void RegisterOnOtherRelaysSoon();
  /**
   * The preferred relay's lost registration (MR007 self-heal) may be made again at `now_ms`: at once, or after a
   * backoff when it was lost again soon after the last heal (RegistrationLossBackoff). Any thread.
   */
  bool PreferredHealDue(int64_t now_ms);

  // --- Me → My relays (multi-relay R3, MR006) ------------------------------------------
  /** Ours, preferred first, each with its state. */
  Roe<OurRelaysStatus> Status();
  /** Adds the relay `typed` links (MyRelaysWorkflow::Add); messaging up. Blocks (HTTP): a worker. */
  Roe<void> Add(const std::string& typed);
  /** Removes a relay of ours (not the preferred one); messaging up. Blocks: a worker. */
  Roe<void> Remove(const std::string& origin);
  /** Makes a relay of ours the preferred one; messaging up. Blocks: a worker. */
  Roe<void> MakePreferred(const std::string& origin);
  /** A restore: the locker's relays become ours before the restored device issues its first card. */
  void Restore(const AccountStateRelays& relays);
  /** Our relays for the account locker, by their relay ids (`card_issued_at` is the owner's: the card's). Any thread. */
  AccountStateRelays LockerRelays() const;
  /** My relays changed (a relay answered our registration, the list changed): read them again. Runs on any thread. */
  void SetOnOurRelaysChanged(std::function<void()> callback);
  /**
   * The org's relay (its origins: the relay, the locker home) answered a call `426 client_upgrade_required`: this app
   * is too old for it. Each time; any thread. nullptr: none.
   */
  void SetOnOrgRelayRequiresUpgrade(std::function<void()> callback);

  // --- What the relay's polls say of our registration (B216) -----------------------------
  /** Called on the UI thread with what the relay's polls say about this account's registration. */
  void SetOnRelayRegistrationSignal(std::function<void(RelayRegistrationSignal)> callback);
  /** A poll's answer (any thread: the poll worker): posted to the UI thread (NotRegistered coalesced). */
  void PostRelayRegistrationSignal(RelayRegistrationSignal signal);
  /** The messaging session ended or a new one starts: a registration signal already posted is dropped on the UI thread. */
  void InvalidateRelayRegistrationSignals();
  /**
   * A new messaging session: a NotRegistered post a teardown dropped no longer holds its signals back, and the old
   * session's are dropped.
   */
  void NewRelayRegistrationSession();

  // --- For PushDeviceCoordinator -----------------------------------------------------
  /** Messaging is up (Ports::messaging_ready). Any thread. */
  bool MessagingReady() const { return ports_.messaging_ready && ports_.messaging_ready(); }
  /** Ports::registered_account_id. */
  std::string RegisteredAccountId() const {
    return ports_.registered_account_id ? ports_.registered_account_id() : std::string();
  }

private:
  bool Stopping() const { return ports_.stopping && ports_.stopping(); }
  void OpenRelayPins();
  void CloseRelayPins();
  /** Takes my_relays_ away and closes it (waits for a change in progress; its ports stop at `stopping`). */
  void CloseMyRelays();
  /** Takes relay_registrations_ away and closes it (waits for a run or a revoke in progress). */
  void CloseRelayRegistrations();
  /** My relays' ports that are ours (the probe, leave, the identity ports, changed); `ports` has the owner's. */
  void FillMyRelaysPorts(MyRelaysWorkflow::Ports& ports);
  /**
   * An origin no address names a relay id for may be pinned on its first valid certificate (MR008 item 4): a developer
   * build's relays of ours, and the org's origins in a build or config that names none for them — never the org's
   * when the build names a placeholder (Settings::org_relay_pending: fails closed). Any thread.
   */
  bool FirstUseAllowed(const std::string& origin);
  /**
   * The org's `origin` names no relay id (`setting`) where first use is not allowed, a placeholder, or one not of the
   * form: logged as an error (not used).
   */
  void NoteOrgRelayWithoutId(const Settings& settings, const std::string& origin, const std::string& relay_id,
                             const char* setting);
  /** `origin` is one of the org's (the relay, the locker home). Any thread. */
  bool IsOrgOrigin(const std::string& origin);
  /**
   * A pin changed (any thread): our card's relays follow (Ports::pins_settled, once a pinning pass in progress ends),
   * the page reads again.
   */
  void OnRelayPinsChanged();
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
  void NotifyOurRelaysChanged();

  Ports ports_;
  /** Settings::developer_relays, org_first_use and org_relay_pending as the profile opened (they do not change). */
  bool developer_relays_ = false;
  bool org_first_use_ = false;
  bool org_relay_pending_ = false;
  std::string data_dir_;

  /** The preferred relay's (shared: work in flight keeps the client it started with, MR006). The owner's thread. */
  std::shared_ptr<IRelayClient> relay_;
  PushBindingGate push_gate_;
  /** The one directory client everything keeps; its backend follows the configuration (none: not configured). */
  SwitchableDirectoryClient directory_;
  /** The backend's clients, built from the config's endpoints (the app's defaults fill empty ones). */
  BackendClientSet clients_{directory_};
  /**
   * The clients handed to workers, replaced on the owner's thread (ApplyClients): read them with Registration,
   * PushDevices, ClientCompat and BlobClient (copies, under clients_mu_).
   */
  mutable std::mutex clients_mu_;
  std::shared_ptr<IRegistrationClient> registration_;
  std::shared_ptr<IPushDeviceClient> push_devices_;
  std::shared_ptr<IClientCompatClient> client_compat_;
  std::shared_ptr<IBlobClient> blob_;

  /**
   * Our account on our other relays (multi-relay R2); with the identity it signs with. Read with
   * OtherRelayRegistrations (a queued run, a worker); CloseWorkflows closes it before the identity goes.
   */
  std::shared_ptr<RelayRegistrationsWorkflow> relay_registrations_;
  mutable std::mutex relay_registrations_mu_;
  /** My relays (MR006): the profile's list and each relay's last registration. */
  std::unique_ptr<OurRelaysStore> our_relays_;
  /**
   * The profile's relay pins (multi-relay MR007): who every signed relay call is for. Opened with the profile, before
   * the clients are built; its hooks are cleared at CloseClients (a client in flight may hold it longer). Read by
   * workers (the My relays ports, the contact page): set and read under relay_pins_mu_.
   */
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
  /** CheckRelayIdentitiesSoon passes queued or running (the card waits for them). */
  std::atomic<int> checking_passes_{0};
  std::mutex org_upgrade_mu_;
  std::function<void()> on_org_upgrade_required_;
  std::mutex our_relays_changed_mu_;
  std::function<void()> on_our_relays_changed_;
  /** Read with MyRelays (any thread: the page's worker); CloseWorkflows closes it before what its ports touch goes. */
  std::shared_ptr<MyRelaysWorkflow> my_relays_;
  mutable std::mutex my_relays_mu_;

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
};

} // namespace pbr
