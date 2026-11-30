#include "feature/conversations/ProfileData.h"

#include <filesystem>
#include <system_error>
#include <utility>
#include "common/PbrCompat.h"

namespace pbr {

ProfileData::~ProfileData() {
  Close();
}

Roe<std::unique_ptr<ProfileData>> ProfileData::Open(const ProfileStorage& storage, const std::string& profile_data_dir,
                                                    const std::string& backend_id) {
  auto profile = std::make_unique<ProfileData>();
  profile->data_dir = profile_data_dir;
  std::error_code ec;
  std::filesystem::create_directories(profile->data_dir, ec);

  profile->profile_id = std::filesystem::path(profile->data_dir).filename().string();
  if (profile->profile_id.empty()) {
    profile->profile_id = "default";
  }

  if (!storage.open_stores || !storage.open_content_index) {
    return Error("No storage for the profile's stores");
  }
  auto opened_stores = storage.open_stores(profile->data_dir, profile->profile_id);
  if (!opened_stores) {
    return opened_stores.error();
  }
  profile->threads = std::move(opened_stores->threads);
  profile->peer_sessions = std::move(opened_stores->peer_sessions);
  profile->control_lane_seen = std::move(opened_stores->control_lane_seen);
  profile->relay_grants = std::move(opened_stores->relay_grants);
  profile->rosters = std::move(opened_stores->rosters);
  profile->invite_links = std::move(opened_stores->invite_links);
  profile->thread_prefs = std::move(opened_stores->thread_prefs);
  profile->thread_mentions = std::move(opened_stores->thread_mentions);
  profile->peer_card_rows = std::move(opened_stores->peer_cards);
  profile->content =
      std::make_shared<CasStore>(profile->data_dir, profile->profile_id, storage.open_content_index(profile->data_dir));
  profile->at_rest = std::move(opened_stores->at_rest);
  profile->profile_db_path = std::move(opened_stores->profile_db_path);
  profile->message_store_bytes = std::move(opened_stores->message_store_bytes);
  profile->contacts = std::make_unique<ContactsStore>(profile->data_dir);
  profile->identity = std::make_unique<IdentityStore>(profile->data_dir, profile->profile_id);
  profile->backend_data_dir = backend_id.empty()
                                  ? profile->data_dir
                                  : (std::filesystem::path(profile->data_dir) / "backends" / backend_id).string();
  if (!backend_id.empty()) {
    profile->identity->SetBackend(profile->backend_data_dir, backend_id);
  }
  profile->initiation_billing = std::make_unique<InitiationBillingStore>(profile->data_dir);
  (void)profile->initiation_billing->Load();
  profile->payment_promises = std::make_unique<PaymentPromiseStore>(profile->data_dir);
  (void)profile->payment_promises->Load();
  profile->peer_cards = std::make_unique<PeerCards>(*profile->peer_card_rows);
  return profile;
}

void ProfileData::Close() {
  // The order the hub's Shutdown let go of them in when it owned them (a store a later one rides goes after it: the
  // thread store is the in-memory rosters' and peer sessions').
  relay_grants.reset();
  rosters.reset();
  invite_links.reset();
  thread_prefs.reset();
  thread_mentions.reset();
  peer_cards.reset(); // reads its rows: before them
  peer_card_rows.reset();
  content.reset(); // a worker still running keeps its own reference
  peer_sessions.reset();
  control_lane_seen.reset();
  identity.reset();
  contacts.reset();
  threads.reset();
  at_rest.clear();
  payment_promises.reset();
  initiation_billing.reset();
}

} // namespace pbr
