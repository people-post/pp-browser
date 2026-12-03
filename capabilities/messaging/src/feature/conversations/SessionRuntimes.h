#pragma once

#include "common/chat/SystemControl.h"
#include "core/people/AccountKeyResolver.h"
#include "core/people/DirectoryShadowCache.h"
#include "feature/account/KnownPeople.h"
#include "feature/account/OwnAccount.h"
#include "feature/account/ProviderRegistrations.h"
#include "feature/delivery/LinkStatus.h"
#include "feature/delivery/RelayAccess.h"
#include "core/people/PeerKemKeyStore.h"
#include "core/people/PeerSigningKeyStore.h"

#include <memory>
#include "common/PbrCompat.h"

namespace pbr {

struct ProfileData;

/**
 * The profile session's runtimes (capability-repos CR029 move 2a, step 2a-2): what runs on each profile the session
 * opens, below messaging — delivery's relays (RelayAccess) and status line (LinkStatus), the account's registrations
 * with providers (ProviderRegistrations), our own account (OwnAccount) and the people we know (KnownPeople), the
 * system-control families messaging routes to (SystemControlRegistry: the hub, pricing and calls bind theirs), and
 * people's key stores. The app's profile session (feature/product's ProductStack) owns one for its whole life; the hub
 * borrows it from its construction to its end, sets the runtimes' ports (they read messaging) and opens and closes
 * them with each profile at the steps of its Initialize and Shutdown where it always did. A hub built alone (a test's)
 * owns one of its own.
 *
 * The profile part (OpenProfile / CloseProfile) is the session's to open and close around the hub, as ProfileData is:
 * the peers' key resolver over the profile's kept cards and the directory nicknames of strangers, both on our relays'
 * directory. The hub borrows them from its Initialize to its Shutdown.
 *
 * Declared in the order they reach each other: one goes before what it reads. The session's objects outlive the hub
 * and its participants (the session declares this before them); a quit whose quiesce timed out leaks it with the
 * session.
 */
struct SessionRuntimes {
  SessionRuntimes() = default;
  /** Closes the profile part when it is still open (CloseProfile). */
  ~SessionRuntimes();
  SessionRuntimes(const SessionRuntimes&) = delete;
  SessionRuntimes& operator=(const SessionRuntimes&) = delete;

  /**
   * The profile `profile` opens: the key resolver over its kept cards and the directory nicknames, on our relays'
   * directory. One a failed Initialize left open goes first. Before the hub's Initialize; `profile` outlives
   * CloseProfile.
   */
  void OpenProfile(ProfileData& profile);
  /**
   * After the hub's Shutdown, before the profile closes: the key resolver (it reads the kept cards), the directory
   * nicknames, then the key stores forget the profile's keys. Idempotent.
   */
  void CloseProfile();

  // --- For the session's life (opened and closed with each profile by the hub) ----------
  /**
   * The system-control families messaging routes to (call control, billing, the control lane's): read by receive and
   * delivery threads, bound by the hub, pricing and the call stack. First: it outlives everything that binds it.
   */
  SystemControlRegistry system_controls;
  /** Peers' signing and KEM keys as last resolved (kept cards, the directory); cleared when a profile closes. */
  PeerSigningKeyStore signing_keys;
  PeerKemKeyStore kem_keys;
  /**
   * Our relays (delivery's, CR029 move 2b): the backend's clients, the relays this account uses and their pins, My
   * relays and the push bindings. Before what reads it (the account's objects below, the hub's sender and locker).
   */
  RelayAccess relays;
  /** The account's registrations with providers (account's, CR029 2c, PM014): RelayAccess asks it. */
  ProviderRegistrations registrations{relays};
  /** Our own account (account's, CR029 2c): our card, devices and linking, the locker and a restore, our profile. */
  OwnAccount own_account{relays, registrations};
  /** The people we know (account's, CR029 2c; it does not reach OwnAccount): contacts and kept cards, kept fresh. */
  KnownPeople known_people{relays};
  /** The status line's state (delivery's, CR029 move 2b): the OS network and our relay's polls, across profiles. */
  LinkStatus link_status;

  // --- For each profile (OpenProfile to CloseProfile) -----------------------------------
  /** In-memory directory nicknames of strangers (people's), on our relays' directory. */
  std::unique_ptr<DirectoryShadowCache> directory_shadows;
  /** Peers' signing and KEM keys: the profile's kept cards, else our relays' directory when one is configured. */
  std::unique_ptr<AccountKeyResolver> account_keys;
};

} // namespace pbr
