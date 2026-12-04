#pragma once

#include "core/crypto/RelayId.h"
#include "core/net/OurRelaysStore.h"
#include "core/net/RelayLink.h"
#include "core/net/certificate/NodeRelayRecords.h"
#include "core/people/internal/AmpRelays.h"

#include "common/Error.h"

#include <cstddef>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * Our node relays (pp-dude node-relay NR4, step 5): relays with no `https://` address, a pp-node-plus reached over Amp
 * at its PeerId, that we receive on. A list of their own beside My relays' (OurRelaysStore, keyed by origin): a node
 * relay is never the preferred relay — it serves no blobs, push, directory or LLM — and the card names it in
 * `amp_relays` (NR004), not `relays`.
 */
inline constexpr size_t kMaxOurNodeRelays = 4; // the card's amp_relays bound (pp-specs CARD_ENTRIES.md)

/** An invite we issued to our relay (we own it; NR008): to whom, for how long, and whether its invitee confirmed it. */
struct IssuedInvite {
  std::string invitee_account_id;
  int64_t issued_at = 0;
  int64_t expires_at = 0;
  /** The invitee said it kept this one (`relay_invite_ack`); unconfirmed, it goes again at most daily. */
  bool confirmed = false;
  /** When it last went (Unix ms). */
  int64_t sent_at = 0;

  bool operator==(const IssuedInvite&) const = default;
};

/** An invite another account gave us to its relay (NR008): pending until we add the relay, then its admission. */
struct ReceivedInvite {
  RelayInvite invite;
  NodeRelayLink link;

  bool operator==(const ReceivedInvite&) const = default;
};

struct OurNodeRelay {
  RelayId relay_id;
  /** The PeerId Amp dials: its certificate's transport key's. */
  std::string peer_id;
  /** Where to dial it (RelayDialHints): from its link. */
  std::vector<std::string> addrs;
  /** The account its certificate names as owner (`owner` entry); "" when none. */
  std::string owner;
  /** Its certificate as last accepted (standard base64): checked again on each connection, the sequence never lower. */
  std::string certificate_b64;
  RelayRegistrationRecord registration;
  /** Ours (we own it): the invites we issued to it, by invitee. */
  std::vector<IssuedInvite> invites;

  bool operator==(const OurNodeRelay&) const = default;
};

/**
 * The key a node relay goes by where relays are keyed by an origin-like string (inboxes and their cursors,
 * registrations, poll results): `node-relay:` and its relay id in lower-case hex, which RelayOriginKey leaves as it is
 * and no `https://` origin can equal.
 */
std::string NodeRelayKey(const RelayId& relay_id);
bool IsNodeRelayKey(const std::string& key);

struct OurNodeRelaysList {
  std::vector<OurNodeRelay> relays;
  /**
   * How contacts deliver to us (the card's `delivery`, node-relay NR009): `first` (the default) or `all`, the person's
   * choice. Kept here, with the relays it is about; it covers the https relays too.
   */
  DeliveryMode delivery = DeliveryMode::First;
  /** Invites to other accounts' relays (NR008), one per relay, the newest kept: pending, or the admission of one added. */
  std::vector<ReceivedInvite> received;

  const OurNodeRelay* Find(const RelayId& relay_id) const;
  /** By NodeRelayKey; null for any other key. */
  const OurNodeRelay* FindKey(const std::string& key) const;
  /** The card's `amp_relays`: each relay with its hints, in the list's order. */
  std::vector<AmpRelay> CardEntries() const;
  /** The card's `owned_relays`: those whose certificate names `account_id` as owner (NR011). */
  std::vector<RelayId> OwnedBy(const std::string& account_id) const;
  /** The invite we hold to `relay_id` (another account's relay); null when none. */
  const ReceivedInvite* InviteTo(const RelayId& relay_id) const;
  bool operator==(const OurNodeRelaysList&) const = default;
};

/**
 * `list` with `relay` added last. Refused (the code is the Error's message, RelayListProblemCode): one listed already
 * (`relay_already_listed`), a fifth (`relay_list_full`); no relay id or PeerId (an error).
 */
Roe<OurNodeRelaysList> WithNodeRelayAdded(const OurNodeRelaysList& list, OurNodeRelay relay);
/** `list` without `relay_id` (`relay_not_listed` when it is not there). */
Roe<OurNodeRelaysList> WithNodeRelayRemoved(const OurNodeRelaysList& list, const RelayId& relay_id);

/**
 * The profile's node relays and our delivery (`our_node_relays.json`, schema 1; docs/contracts/DATA_LAYOUT.md). None kept: an empty
 * list. A newer app's file (a newer schema) is refused and never written. Thread-safe (a registration answers on a
 * worker).
 */
class OurNodeRelaysStore {
public:
  explicit OurNodeRelaysStore(std::string profile_data_dir);

  OurNodeRelaysList Load();
  OurNodeRelaysList List() const;
  /** Keeps `list` (at most four; the first four kept); a relay listed before keeps a newer registration record. */
  Roe<void> Replace(const OurNodeRelaysList& list);
  /** Keeps what the relay of `key` (NodeRelayKey) answered our registration with; nothing when it is not ours. */
  void Record(const std::string& key, const RelayRegistrationRecord& record);
  /** Keeps a newer certificate the relay proved (a new transport key: a higher sequence). */
  void KeepCertificate(const RelayId& relay_id, const std::string& certificate_b64);

private:
  Roe<void> SaveLocked() const;

  std::string profile_data_dir_;
  mutable std::mutex mutex_;
  OurNodeRelaysList list_;
  bool newer_file_ = false;
};

/** The file's text for `list` (and back): tests and the store. */
std::string OurNodeRelaysToJson(const OurNodeRelaysList& list);
std::optional<OurNodeRelaysList> OurNodeRelaysFromJson(const std::string& text);

} // namespace pbr
