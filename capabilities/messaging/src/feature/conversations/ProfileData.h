#pragma once

#include "lib/content/CasStore.h"
#include "lib/content/IObjectIndex.h"
#include "lib/messaging/ProfileStores.h"
#include "core/people/ContactsStore.h"
#include "core/people/IdentityStore.h"
#include "core/people/PeerCards.h"
#include "lib/pricing/InitiationBillingStore.h"
#include "lib/pricing/PaymentPromiseStore.h"

#include "common/Error.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

/** Opens the content index the profile's content store is built on (the app's storage, or a test's). */
using OpenContentIndex = std::function<std::unique_ptr<IObjectIndex>(const std::string& profile_data_dir)>;

/** Where a profile's stores come from (CR024): the app's storage, or a test's in-memory ones. */
struct ProfileStorage {
  OpenProfileStores open_stores;
  OpenContentIndex open_content_index;
};

/**
 * A profile's stores and data objects (capability-repos CR029 move 2a): what the profile keeps, before anything runs
 * on it. The app's profile session (feature/product's ProductStack) opens and owns it; the hub borrows it from its
 * Initialize to its Shutdown and frees none of it. The session closes it after the hub's Shutdown, in the order the
 * hub let go of it, and keeps it when a quit's quiesce timed out (the session is leaked with it).
 */
struct ProfileData {
  ProfileData() = default;
  /** Closes what is still open, in the order the hub's Shutdown lets go of it (see Close). */
  ~ProfileData();
  ProfileData(const ProfileData&) = delete;
  ProfileData& operator=(const ProfileData&) = delete;

  /**
   * Opens the profile at `profile_data_dir` (made when missing) on `storage`. `backend_id`: the profile's backend
   * (profile-model PM004), whose folder the identity keeps its registration in; empty: none, the profile's folder.
   * Nothing is decrypted here: the stores encrypted at rest open when the profile's data key reaches them (unlock).
   */
  static Roe<std::unique_ptr<ProfileData>> Open(const ProfileStorage& storage, const std::string& profile_data_dir,
                                                const std::string& backend_id);
  /**
   * Frees the stores and data objects: the relay grants, the group rosters, the invite links, the thread prefs and
   * mentions, the kept cards and their rows, the content store, the peer sessions, the control lane's seen ids, the
   * identity, the address book, the thread store, then the pricing stores. Idempotent.
   */
  void Close();

  std::string data_dir;
  /** The profile folder's name ("default" for a folder with none). */
  std::string profile_id;
  /** `backends/{backend id}/` in the profile (profile-model PM004), or the profile's folder without a backend. */
  std::string backend_data_dir;

  std::unique_ptr<IThreadStore> threads;
  std::unique_ptr<IPeerSessionStore> peer_sessions;
  std::unique_ptr<IControlLaneSeenStore> control_lane_seen;
  /** The relay grants we hold and gave (MR005; profile.db). */
  std::unique_ptr<IRelayGrantStore> relay_grants;
  std::unique_ptr<IGroupRosterStore> rosters;
  /** The invite links this device made (G021); may be null (a test's stores). */
  std::unique_ptr<IGroupInviteLinkStore> invite_links;
  std::unique_ptr<IThreadLocalPrefsStore> thread_prefs;
  /** Unread mentions of this account (G015 marker). */
  std::unique_ptr<IThreadMentionsStore> thread_mentions;
  /** Account cards this device has checked and kept (profile.db). */
  std::unique_ptr<IPeerCardStore> peer_card_rows;
  /** The profile's content store, lent to attachments and the blob transport (they may outlive a teardown). */
  std::shared_ptr<CasStore> content;
  /** The stores encrypted at rest (the profile's data key goes to them). */
  std::vector<IDekConsumer*> at_rest;
  std::string profile_db_path;
  std::function<uint64_t()> message_store_bytes;
  std::unique_ptr<ContactsStore> contacts;
  std::unique_ptr<IdentityStore> identity;
  std::unique_ptr<InitiationBillingStore> initiation_billing;
  std::unique_ptr<PaymentPromiseStore> payment_promises;
  /** The kept cards' logic over their rows (people's PeerCards). */
  std::unique_ptr<PeerCards> peer_cards;
};

} // namespace pbr
