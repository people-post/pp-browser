#pragma once

#include "common/Module.h"
#include "common/ServiceEndpoints.h"
#include "feature/account/ContactCardExchange.h"
#include "feature/account/ContactRefreshWorkflow.h"
#include "feature/account/PeopleSearch.h"
#include "lib/people/ContactTypes.h"
#include "lib/people/ContactsStore.h"
#include "lib/people/IdentityStore.h"
#include "mesh/types/DirectoryTypes.h"

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "common/MeshAlias.h"
#include "common/PbrCompat.h"

namespace pbr {

class AccountKeyResolver;
class ContactProfileRefresh;
class RelayAccess;

/**
 * The people this account knows (capability-repos CR029 2c, as agreed: one of account's two feature objects, which do
 * not reach each other; our own account, OwnAccount, is the first): our contacts and the peers whose cards we hold,
 * kept fresh. It never includes or reaches OwnAccount: what one needs of the other goes through their owner's ports.
 *
 * Contacts kept fresh: a contact's nickname and photo from the directory when its answer is stale (B142,
 * ContactProfileRefresh), one contact at a time or every contact in a sweep spaced out; the contact page's Refresh (its
 * devices, its relays, then ours: ContactRefreshWorkflow) and its relay line. Their photos: fetched off the UI thread,
 * one at a time per cache key, a failed one not asked again for a while; a directory hit's too. Other people's cards:
 * contacts passed hand to hand (ContactCardExchange), the directory's lookup cards kept once they verify, the nickname
 * a kept card carries, and where an account's stored card is asked (our relays, preferred first, then the other http
 * directories the settings name). The people search's sources.
 *
 * People's data objects stay its owner's (the conversations hub, which owns one for its lifetime and forwards its calls
 * to it): the address book, the identity, the kept cards and their key resolver reach it through Ports, as do the
 * owner's lifecycle (shutting down), the settings' directories, the orchestrator's card fetch and contact routes, and
 * the pages' redraw when a photo or a name changed. It reads our relays (delivery's RelayAccess) directly: their
 * directory, their origins and pins, the sender's audience refusals and the directory's card hook.
 *
 * Threads as the hub's: a method that blocks says so (a worker); what is posted goes to a worker or the UI (Runner) and
 * checks Ports::stopping when it runs; the photos' in-flight set and backoff are kept under one lock.
 */
class KnownPeople : public Module {
public:
  /**
   * What the owner answers for it. Set once (SetPorts), before the profile opens; a port not set answers no / none —
   * but the address book and the kept cards are read as open where the hub's code read them so (behind its checks).
   */
  struct Ports {
    /** The owner shuts down (any thread): what is queued does nothing. */
    std::function<bool()> stopping;
    /** The profile's identity (null: none open): our own card is not another's. Any thread. */
    std::function<IdentityStore*()> identity;
    /** The profile's address book (null: none open). Any thread. */
    std::function<ContactsStore*()> contacts;
    /** The kept account cards (null outside the profile's lifetime). Any thread. */
    std::function<AccountKeyResolver*()> account_keys;
    /** The directories the settings name (their http ones are asked for cards after our relays). */
    std::function<DirectoryConfig()> directories;
    /**
     * A card asked of a peer the address book lists (the orchestrator's account card service, on the owner's thread):
     * ContactCardExchange's fetcher, taken at Open.
     */
    ContactCardExchange::CardFetcher fetch_card;
    /** A refresh found new routes for `contact`: the orchestrator registers them. The UI thread. */
    std::function<void(const Contact& contact)> contact_routes_changed;
    /** A photo, a nickname or a relay id of someone changed: the pages showing it redraw. Called on the UI thread. */
    std::function<void()> peer_icons_changed;
  };

  /** Fetches a photo into the profile's cache (FetchProfileIcon). Blocks. */
  using FetchIcon = std::function<Roe<void>(const std::string& profile_dir, const std::string& key,
                                            const mesh::ProfileIconRef& icon)>;

  /**
   * Where its work runs, the clock its backoff reads and how a photo is fetched: AppRuntime (its workers' background
   * lane, the UI, the coordinator's one-shot timers), the steady clock and FetchProfileIcon unless set (a test runs
   * them when it says, TEST_STRATEGY § Deterministic tests).
   */
  struct Runner {
    std::function<bool()> running;
    std::function<void(std::function<void()>)> post_background;
    std::function<void(std::function<void()>)> post_ui;
    std::function<void(std::chrono::milliseconds, std::function<void()>)> run_after;
    std::function<std::chrono::steady_clock::time_point()> now;
    FetchIcon fetch_icon;
  };

  /** Between two lookups of a sweep (RefreshStaleContactProfiles): at most one every half second. */
  static constexpr std::chrono::milliseconds kSweepGap{500};
  /** A photo whose fetch failed is not asked again before this. */
  static constexpr std::chrono::minutes kIconFetchRetryAfter{5};

  /** `relays`: our relays. It outlives this. */
  explicit KnownPeople(RelayAccess& relays);

  ~KnownPeople();

  void SetPorts(Ports ports) { ports_ = std::move(ports); }
  /** Before the profile opens; a field not set keeps its default. */
  void SetRunner(Runner runner);

  // --- The profile's lifetime (the owner's thread) --------------------------------------
  /**
   * The profile opens (`profile_data_dir`: the photos' cache): the contact cards over `contacts` and `keys` (a QR
   * code's relay not on a public host only with `local_relays_allowed`), the profiles' refresh from our relays'
   * directory, the contact page's Refresh and its hooks.
   */
  void Open(ContactsStore& contacts, AccountKeyResolver& keys, const std::string& profile_data_dir,
            bool local_relays_allowed);
  /** Shutdown's: the Refresh, the contact cards and the profiles' refresh go (before the kept cards). */
  void Close();
  /** A directory lookup's card is kept once it verifies (our relays' directory card hook). Initialize's. */
  void WireCardReaders();
  /** Shutdown's, after Close: the directory's card hook goes. */
  void UnwireCardReaders();
  /** Our relays changed: the contact page's Refresh asks the new ones (after the contact's own). The owner's thread. */
  void UseOurRelays();

  // --- Other people's cards ------------------------------------------------------------
  /** Contacts passed hand to hand (contact cards). Null outside Open / Close. */
  ContactCardExchange* Cards() { return contact_cards_.get(); }
  /** The nickname on the account card kept for `account_id` (a group roster carries members' cards); empty if none. */
  std::string KeptCardNickname(const std::string& account_id);
  /** Where an account's stored card is asked: our relays, preferred first, then the other http directories. */
  std::vector<std::string> CardDirectories() const;
  /** What the people search reads (PeopleSearch): the directory when one is configured, our identities. */
  PeopleSearchSources PeopleSearch();

  // --- Contacts kept fresh ------------------------------------------------------------
  /**
   * B142: when the contact's last directory answer is older than ContactProfileRefresh::kStaleMs, looks it up on a
   * background worker and takes its new nickname and photo. Cheap and silent when fresh. Any thread. `force` skips the
   * staleness check (a contact just added by QR code, whose relay id is still missing); a lookup made lately is still
   * not repeated.
   */
  void RefreshContactProfileIfStale(const std::string& contact_id, bool force = false);
  /** The same for every contact, one lookup at a time, at most one every kSweepGap; fresh ones cost nothing. */
  void RefreshStaleContactProfiles();
  /**
   * The contact page's Refresh (ContactRefreshWorkflow): its devices, then its relays, then ours; the new routes are
   * registered and the photo fetched before `done`, on the UI thread. False (no `done`) when one already runs for that
   * contact or the profile is not open. UI thread.
   */
  bool RefreshContact(const std::string& contact_id, std::function<void(const ContactRefreshResult&)> done);
  /** The contact page's relay line: its preferred relay and what it answered at the last refresh (multi-relay R3). */
  ContactRelayView ContactRelay(const Contact& contact);
  /**
   * The directory cached a hit: its photo is fetched, and a contact added from a bare id (a stranger who wrote first)
   * takes the hit's nickname while it has none of its own (the user's own remark is never touched).
   */
  void OnDirectoryHitCached(const mesh::DirectoryHit& hit);

  // --- Photos ----------------------------------------------------------------------------
  std::string ContactIconLocalPath(const Contact& contact);
  /** A photo of someone known by `identity` (a contact's, else the cache entry for the identity); empty when none. */
  std::string IdentityIconLocalPath(const std::string& identity);
  void EnsureDirectoryHitIconCached(const mesh::DirectoryHit& hit);
  void EnsureContactIconCached(const Contact& contact);

private:
  bool Stopping() const { return ports_.stopping && ports_.stopping(); }
  ContactsStore* Contacts() const { return ports_.contacts ? ports_.contacts() : nullptr; }
  AccountKeyResolver* AccountKeys() const { return ports_.account_keys ? ports_.account_keys() : nullptr; }
  void PeerIconsChanged() const {
    if (ports_.peer_icons_changed) {
      ports_.peer_icons_changed();
    }
  }

  void ScheduleDirectoryHitIconFetch(const mesh::DirectoryHit& hit);
  void ScheduleContactIconFetch(const Contact& contact);
  /** Blocking (a worker): refreshes one contact; true when a directory lookup was made. */
  bool RefreshContactProfileNow(const std::string& contact_id, bool force = false);
  void ContinueContactProfileSweep(std::shared_ptr<const std::vector<std::string>> contact_ids, size_t index);

  RelayAccess& relays_;
  Ports ports_;
  Runner runner_;
  /** The profile's data directory (Open): the photos' cache. */
  std::string data_dir_;
  /** Contacts passed hand to hand (contact cards). From Open to Close, as the two below. */
  std::unique_ptr<ContactCardExchange> contact_cards_;
  std::unique_ptr<ContactProfileRefresh> contact_profile_refresh_;
  std::unique_ptr<ContactRefreshWorkflow> contact_refresh_;
  /**
   * Contact photo fetches (ScheduleContactIconFetch): one at a time per cache key, and a failed key waits
   * kIconFetchRetryAfter before the next try. The chats list asks on every refresh; without this every refresh
   * started a GET per row and duplicates wrote the same cache files at once (2026-11-05 review; Android crash).
   */
  std::mutex icon_fetch_mu_;
  std::unordered_set<std::string> icon_fetch_inflight_;
  std::unordered_map<std::string, std::chrono::steady_clock::time_point> icon_fetch_failed_at_;
};

} // namespace pbr
