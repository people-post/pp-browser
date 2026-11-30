#pragma once

#include "domain/delivery/ControlLane.h"
#include "domain/delivery/DeliveryOutbox.h"
#include "domain/delivery/RecipientRelays.h"
#include "domain/delivery/RelayGrantCoordinator.h"
#include "domain/delivery/RelayInboxCoordinator.h"
#include "lib/delivery/ControlSend.h"
#include "lib/delivery/IRelayGrantStore.h"
#include "lib/delivery/RelayClients.h"
#include "lib/delivery/RelaySendCoordinator.h"
#include "common/Error.h"
#include "common/Module.h"
#include "common/WorkerPool.h"
#include "common/chat/IDirectMessageClient.h"
#include "common/chat/MessageRecordTypes.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

class AccountKeyResolver;
class E2ePublicSessionKeys;
class IdentityStore;
class OwnCards;

/**
 * Delivery's runtime for the records the products send and receive, on the records plane below them (capability-repos
 * CR029 move 2b, its second cut out of messaging's MeshDeliveryOrchestrator): the outbox every envelope leaves by
 * (DeliveryOutbox: Amp or the relay, the retries), the control lane (identified system messages: call signaling, the
 * account's notices to its other devices), this account's relay grants (MR005) and a recipient's relays from its kept
 * card (RecipientRelays, multi-relay R2), and our relay inboxes (RelayInboxCoordinator): their polls, the preferred
 * relay's health and what it says of our registration, clearing what they still hold.
 *
 * What is not delivery's reaches it through Ports its owner sets (the orchestrator, which owns one and delegates to
 * it): the mesh's direct-chat transport and the card exchange over it, where a contact added by QR is written, what a
 * poll's batch and a send's outcome do to the transcript (the receive pipeline, the rows' marks), and which threads'
 * sends are paused. Who gets a grant (contacts, group members) is the owner's too: it sets it on RelayGrants().
 *
 * Threads: sends and the control lane from any thread (they run on the workers); the relays are set on the owner's
 * thread (the hub's); the polls run on the background worker, their batches are taken on the critical worker and
 * their acks on the normal one. The hooks are read under locks, from any thread.
 */
class DeliveryHost : public Module {
public:
  /** Last HTTP Brief/relay poll outcome for ambient status chrome. */
  enum class BriefRelayHealthState {
    Unknown = 0,
    Ok = 1,
    Failed = 2,
  };

  /** Our relays' clients (multi-relay R2), as the owner's relay set gives them. */
  struct Relays {
    /** The preferred relay's: clearing the inbox. */
    std::shared_ptr<IRelayClient> preferred;
    /** Where the outbox sends: by the recipient's relay list (RelaySendCoordinator); null: `preferred`. */
    IRelayClient* sender = nullptr;
    /** Our inboxes, preferred first (polled). */
    std::vector<RelayInbox> inboxes;
  };

  /** What the owner answers for it. Set once (SetPorts), before anything is sent or polled; one not set: nothing. */
  struct Ports {
    /** The mesh's direct-chat transport while it is attached (null: none — the relay only). Any thread. */
    std::function<IDirectMessageClient*()> direct_chat;
    /**
     * Asks a device of `account_id` for its newest card (the card exchange over the mesh, RecipientRelays::DeviceAsk).
     * Not set: no device is asked (the directories are).
     */
    RecipientRelays::DeviceAsk ask_card;
    /** Where a recipient with no kept card is written (a contact added by QR: its locator's relay, multi-relay R4). */
    std::function<std::vector<std::string>(const std::string& account_id)> starting_relays;
    /** A poll's batch from one of our relays, taken in for `account_id` (the receive pipeline); the critical worker. */
    std::function<void(const RelayInboxCoordinator::Batch& batch, const std::string& account_id)> take;
    /** How a send (or its retry) ended, on the worker that finished it: its row is marked before the UI hears of it. */
    std::function<void(const DeliveryOutcome& outcome)> sent;
    /** A thread whose sends are paused (its E2E session compromised): its retries are dropped. Any thread. */
    std::function<bool(const std::string& thread_id)> thread_paused;
  };

  /**
   * `identity` signs and names us; `own_cards` our card and whether this device still speaks for the account (M021
   * d4); `account_keys` the peers' kept cards; `session_keys` the pairs' e2e_public sessions the control lane seals in.
   * `relay`: the preferred relay's message client until SetRelays gives the set.
   */
  DeliveryHost(IdentityStore& identity, OwnCards& own_cards, AccountKeyResolver& account_keys,
               E2ePublicSessionKeys& session_keys, std::shared_ptr<IRelayClient> relay);

  void SetPorts(Ports ports);

  // --- Our relays and their inboxes ----------------------------------------------------
  /** The relays' clients changed (the owner's thread): the outbox's sender, the preferred relay, the inboxes polled. */
  void SetRelays(Relays relays);
  /** The profile's folder: the inboxes' cursors live there. */
  void SetProfileDataDir(std::string profile_data_dir);
  /** The preferred relay's message client (replaced by SetRelays). Any thread. */
  std::shared_ptr<IRelayClient> PreferredRelay() const;
  /**
   * A sync: what the outbox holds is sent again (the relay is likely reachable), then our relay inboxes are polled
   * (RelayInboxCoordinator): the preferred one at every sync, the others at every fourth; `force` (a push, a wake)
   * polls every one.
   */
  void SyncInbox(bool force);
  /**
   * Holds every inbox poll (none goes until released): mail waits on the relays. The app lab's probe uses it to keep
   * messages on a relay while it replays requests (multi-relay MR007); nothing in the product holds. Any thread.
   */
  void HoldInboxSync(bool held) { inbox_sync_held_.store(held, std::memory_order_release); }
  /** Whether another relay of ours may be polled now (we are registered there); none: always. Any thread. */
  void SetInboxReady(std::function<bool(const std::string& origin)> ready);
  /**
   * The registration we hold at an inbox's relay now (RelayInboxCoordinator::Ports::mailbox: a cursor counts in that
   * mailbox); none, or empty: unknown. Any thread.
   */
  void SetInboxMailbox(std::function<std::string(const std::string& origin, bool preferred)> mailbox);
  /** Each poll of an inbox of ours (`ok`: it answered), on the poll lane (My relays' reachability). */
  void SetOnInboxPolled(std::function<void(const std::string& origin, bool ok)> polled);
  /** Me recovery: delete undelivered relay rows older than `older_than_days` (does not clear local chat). */
  Roe<RelayDeleteResult> ClearUndeliveredOlderThan(int older_than_days);

  // --- The preferred relay's health (its polls) ----------------------------------------
  BriefRelayHealthState BriefRelayHealth() const {
    return static_cast<BriefRelayHealthState>(brief_relay_health_.load(std::memory_order_relaxed));
  }
  /**
   * Forget the last poll result (back to Unknown) WITHOUT firing the callback: the owner just reset its own copy,
   * and the next result, Ok included, must count as a change or the owner never hears it.
   */
  void ResetBriefRelayHealth() {
    brief_relay_health_.store(static_cast<int>(BriefRelayHealthState::Unknown), std::memory_order_relaxed);
  }
  /**
   * The relay health changed (Unknown/Ok/Failed): fired only on a change, on the poll worker thread, so keep the
   * callback short and thread-safe. Set before messaging runs; pass nullptr to clear (any thread).
   */
  void SetOnBriefRelayHealthChanged(std::function<void(BriefRelayHealthState)> callback);
  /**
   * Our preferred relay answered a poll `not_registered` (IsRelayUserNotRegistered), after the health is marked
   * Failed: called on the poll worker on every such poll (each ~2 s in the foreground), so keep it short and
   * thread-safe. Set before messaging runs; pass nullptr to clear (any thread).
   */
  void SetOnRelayNotRegistered(std::function<void()> callback);

  // --- The outbox ----------------------------------------------------------------------------
  /** Amp-or-relay sends and their retries; outcomes come back to Ports::sent on a worker. */
  DeliveryOutbox& Outbox() { return outbox_; }
  const DeliveryOutbox& Outbox() const { return outbox_; }
  /** What the outbox holds is sent again (DeliveryOutbox::Retry). */
  void RetryFailedOutbound();

  // --- The control lane ----------------------------------------------------------------------
  /**
   * The lane itself, for what a device the account's newest list leaves out still sends (the card, copy and
   * device-list asks; M021 d4): everything that speaks for the account goes through SendControl.
   */
  ControlLane& Lane() { return control_lane_; }
  /**
   * Send `control` (an identified system message) to `peer_identity` on the control lane
   * (kRelayRouteControl): a copy per device on the peer's card, each E2E under that device pair's e2e_public
   * session (the account copy for a peer with no card, M024), not sequenced, never stored. Queued on the critical
   * lane — the relay first (retried while fresh), else Amp. Our card rides it when the peer may not hold it;
   * `with_card` when the caller knows it may hold none of ours (ControlLane::Send). Refused on a device the account's
   * newest list leaves out (M021 d4).
   */
  Roe<void> SendControl(const std::string& peer_identity, const ThreadMessage& control, bool urgent = false,
                        bool with_card = false);
  /** Each of `sends` on the control lane, sealed per pair and in parallel off this thread (ControlLane::SendToMany). */
  void SendControlToMany(std::vector<ControlSend> sends, ControlSendsDone done = {},
                         WorkerLane lane = WorkerLane::Critical);
  /**
   * A control notice to our own account's other devices (one record to our own mailbox, sealed to the account
   * KEM): applied there by its family (M021 d5: a call taken here). Nothing when our card lists only us.
   */
  Roe<void> NotifyOwnDevices(const ThreadMessage& control);

  // --- Relay grants and recipients' relays ------------------------------------------------
  /** This account's relay grants: issued to who we accept, held from who accepted us (MR005). */
  RelayGrantCoordinator& RelayGrants() { return relay_grants_; }
  /** Where the relay grants are kept (the profile's store); none: none are issued or attached. */
  void SetRelayGrantStore(IRelayGrantStore* store);
  /**
   * The participants of a live session (a call) we answered or are in get our relay grant (MR005), off the caller's
   * thread.
   */
  void GrantSessionPeers(std::vector<std::string> accounts);
  /** A grant from `grantor` was kept: what its stranger quota held back is sent at once (the outbox). Any thread. */
  void OnGrantReceived(const std::string& grantor);
  /** A recipient's relays from its kept card, and its newest card fetched when they are stale (multi-relay R2). */
  RecipientRelays& Recipients() { return recipient_relays_; }
  /** Whose directories a stale recipient's card is asked of: our relays, then our other directories. */
  void SetCardDirectories(std::vector<std::string> origins) { recipient_relays_.SetDirectories(std::move(origins)); }
  /** A recipient's relays for the sender, from the cards kept here (valid while this lives). */
  RelayRoutes RecipientRelayRoutes() { return recipient_relays_.Routes(); }
  /** The relay recipient for `account_id`: the Account ID itself (its inbox, MR001); none for another kind of id. */
  static std::optional<std::string> RelayRecipientFor(const std::string& account_id);

private:
  /** Ports::direct_chat (null when not set). */
  IDirectMessageClient* DirectChat() const;
  RelayInboxCoordinator::Ports InboxPorts();
  bool InboxReady(const std::string& origin) const;
  std::string InboxMailbox(const std::string& origin, bool preferred) const;
  void StoreBriefRelayHealth(BriefRelayHealthState state);

  IdentityStore& identity_;
  OwnCards& own_cards_;
  Ports ports_;
  /** Where the inboxes keep their cursors (SetProfileDataDir); the owner's thread. */
  std::string profile_data_dir_;
  /** The preferred relay's, replaced by SetRelays: read it with PreferredRelay (any thread). */
  mutable std::mutex relay_mu_;
  std::shared_ptr<IRelayClient> relay_;
  /** Amp-or-relay sends and their retries; outcomes come back to Ports::sent on a worker. */
  DeliveryOutbox outbox_;
  /** Identified system messages to a peer (call signaling): E2E, unsequenced, never stored. */
  ControlLane control_lane_;
  /** Relay grants issued and held (MR005); after the control lane, which carries them. */
  RelayGrantCoordinator relay_grants_;
  /** A recipient's relays from its kept card, and its newest card fetched when they are stale (multi-relay R2). */
  RecipientRelays recipient_relays_;
  uint64_t last_relay_poll_ms_ = 0;
  std::atomic<bool> inbox_sync_held_{false};
  /** 0 = Unknown, 1 = Ok, 2 = Failed — see BriefRelayHealthState. */
  std::atomic<int> brief_relay_health_{0};
  std::mutex brief_relay_health_cb_mu_;
  std::function<void(BriefRelayHealthState)> on_brief_relay_health_changed_;
  std::function<void()> on_relay_not_registered_; // under brief_relay_health_cb_mu_
  std::mutex inbox_polled_mu_;
  std::function<void(const std::string&, bool)> on_inbox_polled_;
  mutable std::mutex inbox_ready_mu_;
  std::function<bool(const std::string&)> inbox_ready_;
  std::function<std::string(const std::string&, bool)> inbox_mailbox_; // guarded by inbox_ready_mu_
  /** Our relay inboxes, polled (last: its posted polls capture this, and it reads the members above). */
  RelayInboxCoordinator inboxes_;
};

} // namespace pbr
