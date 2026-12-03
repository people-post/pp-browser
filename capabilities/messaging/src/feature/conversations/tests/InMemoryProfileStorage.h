#pragma once

#include "lib/content/testing/InMemoryObjectIndex.h"
#include "lib/conversation/testing/InMemoryConversationStore.h"
#include "lib/delivery/testing/InMemoryDeliveryStores.h"
#include "lib/messaging/ProfileStores.h"
#include "lib/conversation/testing/InMemoryGroupStores.h"
#include "lib/messaging/testing/InMemoryMessagingStores.h"
#include "core/people/testing/InMemoryPeerCards.h"

#include <memory>
#include <string>
#include "common/PbrCompat.h"

namespace pp::core::test {
using namespace ::pbr;

/**
 * A profile's stores in memory, as the app's storage hands them out (OpenSqliteProfileStores): the peer sessions and
 * the rosters ride the thread store, as SQLite's ride profile.db. Nothing is kept between opens.
 */
inline Roe<ProfileStores> OpenInMemoryProfileStores(const std::string& /*profile_data_dir*/,
                                                    const std::string& /*profile_id*/) {
  ProfileStores stores;
  auto threads = std::make_unique<InMemoryConversationStore>();
  auto peer_sessions = std::make_unique<InMemoryPeerSessions>(*threads);
  stores.rosters = std::make_unique<InMemoryGroupRosterStore>(*threads);
  stores.at_rest = {threads.get(), peer_sessions.get()};
  stores.peer_sessions = std::move(peer_sessions);
  stores.threads = std::move(threads);
  stores.control_lane_seen = std::make_unique<InMemoryControlLaneSeenStore>();
  stores.relay_grants = std::make_unique<InMemoryRelayGrantStore>();
  stores.invite_links = std::make_unique<InMemoryGroupInviteLinkStore>();
  stores.thread_prefs = std::make_unique<InMemoryThreadLocalPrefsStore>();
  stores.thread_mentions = std::make_unique<InMemoryThreadMentionsStore>();
  stores.peer_cards = std::make_unique<InMemoryPeerCardStore>();
  stores.profile_db_path = "in-memory";
  stores.message_store_bytes = []() -> uint64_t { return 0; };
  return stores;
}

/** The content index of an in-memory profile. */
inline std::unique_ptr<IObjectIndex> OpenInMemoryObjectIndex(const std::string& /*profile_data_dir*/) {
  return std::make_unique<InMemoryObjectIndex>();
}

} // namespace pp::core::test
