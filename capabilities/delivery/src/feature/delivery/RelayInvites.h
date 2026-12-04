#pragma once

#include "lib/delivery/OurNodeRelays.h"
#include "lib/delivery/RelayInviteNotice.h"

#include "core/net/certificate/NodeRelayRecords.h"
#include "core/net/certificate/RelayOwnership.h"

#include "common/Error.h"

#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * Invites to node relays (node-relay NR008, NR4 step 7), both ways, on the control lane (relay_invite notices):
 *
 * - **Ours to give:** the owner invites a contact to a relay we own: an invite signed with our account key (the
 *   provider's authority), 90 days, sent with the relay's link; kept in our node relays' list until it ends. The sweep
 *   renews one with less than 30 days left (RelayInviteDueForRenewal), sends again one its invitee has not confirmed
 *   (at most daily), and revokes those whose invitee is no longer invitable (removed or blocked). A revoke tells our
 *   relay (its signed `invite-revoke`: no new mail for the invitee; `delete_mail` deletes what waits) and the invitee.
 * - **Others' to us:** an invite from the relay's owner — signed by the sender's account key, naming us — is kept
 *   (the newest per relay) and confirmed; the person adds the relay from it (NodeRelaysWorkflow). An end from that
 *   owner drops the invite, and the relay when we added it.
 *
 * Any thread; one change at a time.
 */
class RelayInvites {
public:
  struct Ports {
    /** Our Account ID ("": none yet). */
    std::function<std::string()> account_id;
    /** Signs with our account key: the provider's authority over the relays we own. */
    ProviderBytesSigner sign;
    /** `account`'s account signing key (typed, standard base64) as its kept card holds it; none: not known. */
    std::function<std::optional<std::string>(const std::string& account)> account_key;
    /** Sends a notice to `account` over the control lane. */
    std::function<Roe<void>(const std::string& account, const ThreadMessage& notice)> send;
    /** Tells our relay `relay` the invite of `invitee` ended (its signed `invite-revoke`). */
    std::function<Roe<void>(const OurNodeRelay& relay, const std::string& invitee, bool delete_mail)> revoke_at_relay;
    /** `account` may hold our invites (a contact, not blocked). */
    std::function<bool(const std::string& account)> invitable;
    /** We added the relay `relay_id` from an invite that ended: it goes (the services follow). */
    std::function<void(const RelayId& relay_id)> drop_relay;
    /** The page reads the list again. */
    std::function<void()> changed;
    /** Unix ms; none: the wall clock. */
    std::function<int64_t()> now_ms;
  };

  RelayInvites(OurNodeRelaysStore& store, Ports ports);

  /** Invites `invitee` to our relay `relay_id` (one we own), or sends the current invite again. */
  Roe<void> Invite(const std::string& invitee, const RelayId& relay_id);
  /** Ends every invite of ours to `invitee`: our relays are told, then the invitee. */
  Roe<void> Revoke(const std::string& invitee, bool delete_mail);
  /** Renews, sends again, revokes: on messaging ready, on a contacts change, every six hours (the grants' sweep). */
  void Sweep();
  /** A notice off the control lane from `sender` (its verified account). */
  Roe<void> OnNotice(const relay_invite::Notice& notice, const std::string& sender);
  /**
   * Forgets our invite to `relay_id` (the person declined it; one to a relay we added stays: remove the relay). The
   * owner is not told: theirs ends on its day, and a renewal of it asks again.
   */
  Roe<void> Decline(const RelayId& relay_id);
  /** Invites we hold to relays we have not added. */
  std::vector<ReceivedInvite> Pending() const;
  /** Who holds an invite of ours to `relay_id`. */
  std::vector<IssuedInvite> IssuedTo(const RelayId& relay_id) const;

  /** An unconfirmed invite goes again at most this often. */
  static constexpr int64_t kResendUnconfirmedMs = 24LL * 60 * 60 * 1000;

private:
  int64_t Now() const;
  /** A fresh invite of ours: signed, `kMaxRelayInviteLifetimeMs` long. */
  Roe<RelayInvite> Issue(const RelayId& relay_id, const std::string& invitee) const;
  /** Sends `invite` with `relay`'s link; when it went, `issued` records it. */
  Roe<void> SendInvite(const OurNodeRelay& relay, const RelayInvite& invite);
  Roe<void> OnInvite(const relay_invite::Notice& notice, const std::string& sender);

  OurNodeRelaysStore& store_;
  Ports ports_;
  std::mutex mu_;
};

} // namespace pbr
