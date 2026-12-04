#pragma once

#include "lib/delivery/OurNodeRelays.h"

#include "core/net/RelayLink.h"
#include "core/net/certificate/RelayCertificate.h"

#include "common/Error.h"

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

/** A node relay as the page shows it (My relays, beside the https relays). */
struct NodeRelayStatus {
  std::string key; // NodeRelayKey: what NotePolled and the registrations name it by
  RelayId relay_id;
  std::string peer_id;
  /** Its certificate names this account as owner (the card's owned_relays). */
  bool ours = false;
  /** The Account ID its certificate names as owner (a friend's relay: whose it is). */
  std::string owner;
  RelayRegistrationRecord registration;
  /** Polled since the app started (`reachable` says how the last poll went). */
  bool polled = false;
  /** Polled lately and it answered; false: not polled yet, or its last poll failed. */
  bool reachable = false;
};

/**
 * Our node relays: adding one by its link (pp-specs contracts/relay/LINK.md) and removing it (pp-dude node-relay NR4,
 * step 5). A node relay is checked before it is kept — reached over Amp at the link's PeerId, its certificate proving
 * the link's relay id, serving Amp and certifying that PeerId (FetchAmpRelayIdentity) — and the services follow the
 * list (the ports): its inbox polled and watched, our registration there, the card's `amp_relays` / `owned_relays`.
 *
 * Only the main device changes the list, as My relays'. Our own relays, and another account's that invited us (we hold
 * its owner's invite: RelayInvites; NR008); one whose certificate names another owner, or none, is refused (kNotOurs).
 *
 * Calls block (Amp, the file): a worker thread. One change at a time.
 */
class NodeRelaysWorkflow {
public:
  struct Ports {
    /** This device is the account's main device (the card's list is the master's). */
    std::function<bool()> main_device;
    /** Our Account ID. */
    std::function<std::string()> account_id;
    /** The relay `link` names, asked over Amp and checked (FetchAmpRelayIdentity, `pinned`: the link's relay id). */
    std::function<Roe<RelayCertificate>(const NodeRelayLink& link)> identity;
    /** The services follow the list now (the clients, inboxes, registrations and the card). */
    std::function<Roe<void>()> apply;
    /** Before a relay goes: our registration there is revoked (best effort; the relay may be off). */
    std::function<void(const OurNodeRelay& relay)> leave;
    /** The page reads the list again. */
    std::function<void()> changed;
  };

  NodeRelaysWorkflow(OurNodeRelaysStore& store, Ports ports);

  /**
   * Adds the relay whose link is in `text` (a chat line may wrap it). The error's message is a code: RelayListProblem's
   * (relay_list_full, relay_already_listed, relay_not_main_device), or one below.
   */
  Roe<void> Add(const std::string& text);
  /** Adds the relay of an invite we hold (RelayInvites): as Add, by the link the invite came with. */
  Roe<void> AcceptInvite(const RelayId& relay_id);
  Roe<void> Remove(const RelayId& relay_id);
  /** How contacts deliver to us (NR009): kept, then on our card (the services follow, as for a change of relays). */
  Roe<void> SetDelivery(DeliveryMode mode);
  DeliveryMode Delivery() const;
  /** An inbox of a node relay was polled (`key`: NodeRelayKey). Any thread. */
  void NotePolled(const std::string& key, bool ok);
  std::vector<NodeRelayStatus> Status() const;
  /** The profile closes: changes from now on are refused (kClosed); waits for one in progress. */
  void Close();

  /** No `pp-relay-v1:` link in the text, or one that names no relay. */
  static constexpr const char* kLinkUnreadable = "relay_link_unreadable";
  /** Its PeerId did not answer over Amp (not reachable now, or not a relay). */
  static constexpr const char* kUnreachable = "relay_unreachable";
  /** It answered, but did not prove the relay its link names, or does not serve Amp at that PeerId. */
  static constexpr const char* kIdentityUnavailable = "relay_identity_unavailable";
  /** Its certificate is newer than this app reads. */
  static constexpr const char* kUpgrade = "relay_needs_app_upgrade";
  /** Its certificate names another owner (or none), and we hold no invite of that owner's to it. */
  static constexpr const char* kNotOurs = "relay_not_ours";
  /** AcceptInvite: no invite to that relay is held. */
  static constexpr const char* kNoInvite = "relay_invite_none";
  /** The services did not follow the change (it was undone). */
  static constexpr const char* kNotApplied = "relay_list_not_applied";
  static constexpr const char* kClosed = "Messaging is not ready";

private:
  /** Keeps `next`, then the services follow; undone when they do not. */
  Roe<void> Commit(const OurNodeRelaysList& next);

  OurNodeRelaysStore& store_;
  Ports ports_;
  std::mutex change_mutex_;
  std::atomic<bool> closed_{false};
  mutable std::mutex reach_mutex_;
  std::vector<std::pair<std::string, bool>> reach_; // guarded by reach_mutex_: key, last poll ok
};

} // namespace pbr
