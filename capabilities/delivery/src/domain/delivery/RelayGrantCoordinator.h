#pragma once

#include "common/Module.h"
#include "common/directory/RelayGrant.h"
#include "common/chat/SystemControl.h"
#include "lib/delivery/HttpRelayClient.h"
#include "lib/delivery/IRelayGrantStore.h"
#include "lib/delivery/RelayGrantNotice.h"

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "common/PbrCompat.h"

namespace pbr {

class AccountKeyResolver;
class ControlLane;
class IdentityStore;

/**
 * This account's relay grants (multi-relay MR005). A relay cannot see contact lists: it takes a send as a contact's
 * when it carries the recipient's grant, else as a stranger's (the recipient's price, or a small quota and no push).
 *
 * - **Issue:** each granted peer (a contact not blocked, a member of a group we are in — the hub says who) gets a
 *   grant, 30 days long, renewed once less than kRelayGrantRenewBeforeMs is left; none for a peer no longer granted
 *   (Stop: blocked, removed). It goes over the control lane, peer to peer; the grantee confirms it (`relay_grant_ack`).
 *   One not confirmed goes again when its grantee is heard from (it is online then), at most once an hour; one
 *   asked for (`relay_grant_ask`) goes at once; a current one goes again when the grantee's card lists a new device
 *   (NoteNewDevices).
 * - **Hold:** grants given to us, checked with the grantor's account key, attached to each relay send to its inbox
 *   (SendHooks); one the relay refuses is dropped and asked for again, the send going once as a stranger's meanwhile.
 *   A granted peer we have held no usable grant from for a few minutes is asked for one when heard from, at most
 *   every six hours (not on a send: an ask is a stranger's send too, and the relay allows strangers few). When a grant
 *   arrives, sends to its grantor held back by the stranger quota go at once.
 * - **Calls:** answering a call grants the caller; joining one, or someone joining a call we are in, grants each
 *   participant we are in it with (GrantSessionPeers), so a call with a stranger, or a call grown past contacts, is not
 *   held to the stranger quota. These are ordinary 30-day grants, but nobody renews them: only a contact or a group
 *   member is renewed (EnsureGranted). A blocked account gets none.
 * - Self-sends need none.
 * - **A grant this app cannot read** (a newer `grant_version`, algorithm or critical extension, SIGNED_FORMATS § 2.4)
 *   is none: its grantor runs a newer app (NeedsNewerApp), and is not asked for a grant again while this app runs (it
 *   would only send the same one).
 *
 * Any thread.
 */
class RelayGrantCoordinator : public Module {
public:
  RelayGrantCoordinator(IdentityStore& identity, AccountKeyResolver& peer_keys, ControlLane& lane);

  /** Where the grants are kept (profile.db); none: nothing is issued or attached. */
  void SetStore(IRelayGrantStore* store);
  /** Who we grant: a contact not blocked, a member of a group we are in. None: nobody. */
  void SetGrantedPeer(std::function<bool(const std::string& account_id)> granted);
  /** Who we never grant, whatever brings them (a blocked contact). None: nobody is blocked. */
  void SetBlockedPeer(std::function<bool(const std::string& account_id)> blocked);
  /** Called with the grantor once a grant from it is kept (the outbox sends what the stranger quota held back). */
  void SetOnGrantReceived(std::function<void(const std::string& grantor)> on_received);
  /** The wall clock (Unix ms) a grant's issue, expiry and renewal are judged on. */
  void SetClockForTest(std::function<int64_t()> now) { now_ = std::move(now); }
  /** The monotonic clock (util::MonotonicNowMs) the in-memory rate windows count on (Due, lacking_since_). */
  void SetMonotonicClockForTest(std::function<int64_t()> now) { mono_now_ = std::move(now); }

  /** For the relay client: the grant to attach, the refusal to meet, our key (HttpRelayClient). */
  RelaySendHooks SendHooks();
  /** The lane family taking `relay_grant` / `relay_grant_ack` / `relay_grant_ask` off the control lane. */
  SystemControlFamily Family();

  /** Grant each of `accounts` that is a granted peer and holds no current grant of ours: issue, or renew. Blocking. */
  void EnsureGranted(const std::vector<std::string>& accounts);
  /**
   * Grant each of `accounts`, the participants of a live session (a call) we answered or are in, that holds no current
   * grant of ours and is not blocked (whether or not it is a granted peer). Blocking.
   */
  void GrantSessionPeers(const std::vector<std::string>& accounts);
  /** Stop renewing the grant to `account` (blocked, removed from our groups); the one it holds runs out. */
  void Stop(const std::string& account);
  /** An envelope from `account` verified: it is online, so an unconfirmed grant goes again and a missing one is asked for. */
  void NoteHeardFrom(const std::string& account);

  /**
   * `account`'s card lists a device it did not before (one it linked, or restored): the grant we issued it, while it
   * lasts, goes again (to every device its card lists now), so the new device holds it too; at most every few
   * minutes per account. Blocking.
   */
  void NoteNewDevices(const std::string& account);
  /** The usable grant `recipient` gave us, if any. SendHooks' `grant_for`. */
  std::optional<RelayGrant> GrantFor(const std::string& recipient);
  /** The relay refused the grant `recipient` gave us. SendHooks' `grant_refused`. */
  void GrantRefused(const std::string& recipient);
  /** The grants given to us that we hold, for the account locker (our other and restored devices take them). */
  Roe<std::vector<RelayGrant>> ReceivedForLocker();
  /**
   * Grants the account locker carried from another device of ours: each is kept only when it is to us, newer than
   * the one held from its grantor, and checks against the grantor's account key; then sends its stranger quota held
   * back go, as on a grant received. The rest is dropped (logged). `look_up_keys`: a grantor whose key is not kept is
   * looked up (a restore: nothing is kept yet; blocking, a worker); else kept keys only (a locker sync, under its lock).
   */
  void TakeFromLocker(const std::vector<RelayGrant>& grants, bool look_up_keys);
  /** A notice from `sender` (the lane's verified sender). Family's `apply`. */
  Roe<void> OnNotice(const relay_grant::Notice& notice, const std::string& sender);
  /** `account` gave us a grant this app cannot read: it runs a newer app, and we do not ask it for one. */
  bool NeedsNewerApp(const std::string& account) const;

private:
  /** Wall clock: a grant's issued_at / expires_at and its checks. */
  int64_t Now() const;
  /** Monotonic clock: the rate windows below; never compared with a grant's times. */
  int64_t MonoNow() const;
  bool Granted(const std::string& account) const;
  bool Blocked(const std::string& account) const;
  /** Issue to each of `accounts` passing `wanted` that holds no current grant of ours, and send them. */
  void IssueWhereDue(const std::vector<std::string>& accounts, const std::function<bool(const std::string&)>& wanted);
  std::string OwnAccount() const;
  /** A new grant to `account`, kept as issued (unconfirmed); none when it could not be signed or kept. */
  std::optional<RelayGrant> IssueTo(const std::string& own, const std::string& account);
  /** Send `grants` over the control lane, each to its grantee. */
  void SendGrants(std::vector<RelayGrant> grants);
  /** Ask `account` for a grant, unless asked lately (`refused`: the relay just refused ours — a shorter wait). */
  void Ask(const std::string& account, bool refused);
  /** `grantor`'s grant is one this app cannot read (`why`): noted, so it is not asked for again. */
  void NoteNewerGrant(const std::string& grantor, const std::string& why);
  /** True (and noted) when `key` was not acted on in the last `every_ms` in `when`. */
  bool Due(std::unordered_map<std::string, int64_t>& when, const std::string& key, int64_t every_ms);

  IdentityStore& identity_;
  AccountKeyResolver& peer_keys_;
  ControlLane& lane_;
  IRelayGrantStore* store_ = nullptr;
  std::function<bool(const std::string&)> granted_;
  std::function<bool(const std::string&)> blocked_;
  std::function<int64_t()> now_;
  std::function<int64_t()> mono_now_;
  mutable std::mutex mutex_;
  /** Per account (MonoNow): when we last asked it for a grant, sent it ours again, looked at it on hearing from it. */
  std::unordered_map<std::string, int64_t> asked_at_;
  std::unordered_map<std::string, int64_t> resent_at_;
  /** Per grantee: when its grant last went again for a new device (NoteNewDevices). */
  std::unordered_map<std::string, int64_t> new_device_at_;
  std::unordered_map<std::string, int64_t> heard_at_;
  /** Per granted peer: since when we have held no usable grant from it (noted when heard from). */
  std::unordered_map<std::string, int64_t> lacking_since_;
  std::function<void(const std::string&)> on_grant_received_;
  /** Grantors whose grant this app cannot read (a newer app's): never asked for one. */
  std::unordered_set<std::string> newer_app_;
};

} // namespace pbr
