#include "feature/conversations/ConversationsHub.h"
#include "feature/conversations/ProfileData.h"
#include "feature/conversations/tests/InMemoryProfileStorage.h"

#include "common/tests/TeardownLikeTheApp.h"
#include "common/Utilities.h"

#include <gtest/gtest.h>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {
namespace {

ProfileStorage InMemoryStorage() {
  return {.open_stores = &test::OpenInMemoryProfileStores, .open_content_index = &test::OpenInMemoryObjectIndex};
}

/** What a participant saw of the hub's borrowed stores at each step of the way down. */
class SeeingParticipant : public HubParticipant {
public:
  explicit SeeingParticipant(ConversationsHub& hub) : hub_(hub) {}

  Roe<void> OnStoresOpened(ConversationsHub&) override {
    if (refuse) {
      return Error("refused");
    }
    return {};
  }
  void OnGroupRosterChanged(const GroupRosterChange&) override { ++roster_changes; }
  void OnShutdown() override {
    rosters_at_shutdown = hub_.GroupRosterOrNull();
    content_at_shutdown = hub_.Content() != nullptr;
    peer_sessions_at_shutdown = hub_.PeerSessions();
  }

  bool refuse = false;
  int roster_changes = 0;
  IGroupRosterStore* rosters_at_shutdown = nullptr;
  bool content_at_shutdown = true;
  IPeerSessionStore* peer_sessions_at_shutdown = nullptr;

private:
  ConversationsHub& hub_;
};

/** A hub on an in-memory profile in a temp folder of its own (no backend: no clients reach out). */
class HubProfileLifetimeTest : public ::testing::Test {
protected:
  HubProfileLifetimeTest()
      : data_dir_(std::filesystem::temp_directory_path() / ("pp_hub_profile_" + util::GenerateUuid())) {}
  ~HubProfileLifetimeTest() override {
    hub_.Free(); // the hub goes before the profile it borrowed (the session closes it after the hub's Shutdown)
    profile_.reset();
    std::error_code ec;
    std::filesystem::remove_all(data_dir_, ec);
  }

  /** As ProductStack::OpenProfile: the profile first, then the hub on it. */
  Roe<void> Open() {
    auto opened = ProfileData::Open(InMemoryStorage(), data_dir_.string(), "");
    if (!opened) {
      return opened.error();
    }
    profile_ = std::move(*opened);
    return hub_->Initialize(HubSettings{}, *profile_);
  }

  std::filesystem::path data_dir_;
  std::unique_ptr<ProfileData> profile_;
  test::TestOwner<ConversationsHub> hub_;
};

TEST_F(HubProfileLifetimeTest, TheHubBorrowsTheSessionsStoresAndFreesNoneOfThem) {
  ASSERT_TRUE(Open());
  EXPECT_EQ(&hub_->Store(), profile_->threads.get());
  EXPECT_EQ(&hub_->Contacts(), profile_->contacts.get());
  EXPECT_EQ(&hub_->Identity(), profile_->identity.get());
  EXPECT_EQ(hub_->PeerSessions(), profile_->peer_sessions.get());
  EXPECT_EQ(hub_->GroupRosterOrNull(), profile_->rosters.get());
  EXPECT_EQ(hub_->ThreadMentions(), profile_->thread_mentions.get());
  EXPECT_EQ(&hub_->ThreadPrefs(), profile_->thread_prefs.get());
  EXPECT_EQ(hub_->Content(), profile_->content);
  EXPECT_EQ(hub_->InitiationBilling(), profile_->initiation_billing.get());
  EXPECT_EQ(hub_->PaymentPromises(), profile_->payment_promises.get());
  EXPECT_EQ(hub_->ProfileId(), data_dir_.filename().string());
  EXPECT_EQ(hub_->ProfileDataDir(), data_dir_.string());
  EXPECT_EQ(hub_->BackendDataDir(), data_dir_.string()); // no backend: the profile's folder
  EXPECT_EQ(hub_->ProfileDbPath(), "in-memory");

  hub_->Shutdown();
  // The hub let go of every store of the profile; the session's are all still open, until it closes them.
  EXPECT_FALSE(hub_->IsInitialized());
  EXPECT_EQ(hub_->GroupRosterOrNull(), nullptr);
  EXPECT_EQ(hub_->Content(), nullptr);
  EXPECT_EQ(hub_->PeerSessions(), nullptr);
  EXPECT_EQ(hub_->ThreadMentions(), nullptr);
  EXPECT_NE(profile_->threads, nullptr);
  EXPECT_NE(profile_->rosters, nullptr);
  EXPECT_NE(profile_->contacts, nullptr);
  EXPECT_NE(profile_->identity, nullptr);
  EXPECT_NE(profile_->peer_cards, nullptr);
  EXPECT_NE(profile_->content, nullptr);
  EXPECT_NE(profile_->initiation_billing, nullptr);
}

TEST_F(HubProfileLifetimeTest, ShutdownLetsGoOfEveryStoreOfTheProfileThePricingStoresToo) {
  ASSERT_TRUE(Open());
  EXPECT_NE(hub_->InitiationBilling(), nullptr);
  EXPECT_NE(hub_->PaymentPromises(), nullptr);

  hub_->Shutdown();
  // The closed profile's pricing stores are not read after its teardown (a reset wipes its folder next).
  EXPECT_EQ(hub_->InitiationBilling(), nullptr);
  EXPECT_EQ(hub_->PaymentPromises(), nullptr);
  EXPECT_FALSE(hub_->ListPaymentPromises());
}

TEST_F(HubProfileLifetimeTest, ParticipantsSeeTheStoresGoInTheOrderTheyAlwaysDid) {
  SeeingParticipant participant(*hub_);
  hub_->AddParticipant(participant);
  ASSERT_TRUE(Open());
  hub_->Shutdown();
  hub_->ClearParticipants();
  // The rosters and the content store were let go of before the participants' OnShutdown; the peer sessions after.
  EXPECT_EQ(participant.rosters_at_shutdown, nullptr);
  EXPECT_FALSE(participant.content_at_shutdown);
  EXPECT_EQ(participant.peer_sessions_at_shutdown, profile_->peer_sessions.get());
}

TEST_F(HubProfileLifetimeTest, ARosterChangeAfterShutdownNoLongerReachesTheHub) {
  SeeingParticipant participant(*hub_);
  hub_->AddParticipant(participant);
  ASSERT_TRUE(Open());
  GroupMetadata metadata;
  metadata.group_id = "g1";
  ASSERT_TRUE(profile_->rosters->UpsertMetadata(metadata));
  EXPECT_EQ(participant.roster_changes, 1); // through the hub's hook on the rosters
  hub_->Shutdown();
  // The rosters outlive the hub's Shutdown now (the session closes them): the hub took its hook off them.
  ASSERT_TRUE(profile_->rosters->UpsertMetadata(metadata));
  EXPECT_EQ(participant.roster_changes, 1);
  hub_->ClearParticipants();
}

TEST_F(HubProfileLifetimeTest, AFailedInitializeKeepsTheProfileBorrowedAsTheHubKeptItsStores) {
  SeeingParticipant participant(*hub_);
  participant.refuse = true;
  hub_->AddParticipant(participant);
  auto opened = Open();
  ASSERT_FALSE(opened);
  EXPECT_EQ(opened.error().message, "refused");
  EXPECT_FALSE(hub_->IsInitialized());
  EXPECT_EQ(&hub_->Store(), profile_->threads.get());
  EXPECT_EQ(hub_->GroupRosterOrNull(), profile_->rosters.get());
  hub_->ClearParticipants();
}

TEST_F(HubProfileLifetimeTest, AResetReinitializesTheSameHubOnAProfileOpenedAgain) {
  ASSERT_TRUE(Open());
  hub_->Shutdown();
  profile_.reset(); // the session closes the profile after the hub's Shutdown
  ASSERT_TRUE(Open());
  EXPECT_TRUE(hub_->IsInitialized());
  EXPECT_EQ(&hub_->Store(), profile_->threads.get());
  EXPECT_EQ(hub_->InitiationBilling(), profile_->initiation_billing.get());
  EXPECT_TRUE(hub_->ListPaymentPromises());
  hub_->Shutdown();
}

TEST(ProfileDataTest, OpenRefusesWithoutStorage) {
  const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("pp_profile_" + util::GenerateUuid());
  auto opened = ProfileData::Open(ProfileStorage{}, dir.string(), "");
  ASSERT_FALSE(opened);
  EXPECT_EQ(opened.error().message, "No storage for the profile's stores");
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

TEST(ProfileDataTest, ABackendGivesTheIdentityItsFolder) {
  const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("pp_profile_" + util::GenerateUuid());
  auto opened = ProfileData::Open(InMemoryStorage(), dir.string(), "prod");
  ASSERT_TRUE(opened);
  EXPECT_TRUE(std::filesystem::is_directory(dir));
  EXPECT_EQ((*opened)->profile_id, dir.filename().string());
  EXPECT_EQ((*opened)->backend_data_dir, (dir / "backends" / "prod").string());
  opened->reset();
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

/** Stores that note when they go, to see the order a profile closes in. */
std::vector<std::string>* g_closed = nullptr;

template <typename Store>
class Noted : public Store {
public:
  template <typename... Args>
  explicit Noted(std::string name, Args&&... args) : Store(std::forward<Args>(args)...), name_(std::move(name)) {}
  ~Noted() override { g_closed->push_back(name_); }

private:
  std::string name_;
};

Roe<ProfileStores> OpenNotedStores(const std::string&, const std::string&) {
  ProfileStores stores;
  auto threads = std::make_unique<Noted<InMemoryDeliveryStore>>("threads");
  stores.peer_sessions = std::make_unique<Noted<InMemoryPeerSessions>>("peer_sessions", *threads);
  stores.rosters = std::make_unique<Noted<InMemoryGroupRosterStore>>("rosters", *threads);
  stores.threads = std::move(threads);
  stores.control_lane_seen = std::make_unique<Noted<InMemoryControlLaneSeenStore>>("control_lane_seen");
  stores.relay_grants = std::make_unique<Noted<InMemoryRelayGrantStore>>("relay_grants");
  stores.invite_links = std::make_unique<Noted<InMemoryGroupInviteLinkStore>>("invite_links");
  stores.thread_prefs = std::make_unique<Noted<InMemoryThreadLocalPrefsStore>>("thread_prefs");
  stores.thread_mentions = std::make_unique<Noted<InMemoryThreadMentionsStore>>("thread_mentions");
  stores.peer_cards = std::make_unique<Noted<InMemoryPeerCardStore>>("peer_card_rows");
  return stores;
}

TEST(ProfileDataTest, ClosesInTheOrderTheHubLetGoOfItsStores) {
  std::vector<std::string> closed;
  g_closed = &closed;
  const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("pp_profile_" + util::GenerateUuid());
  auto opened = ProfileData::Open({.open_stores = &OpenNotedStores,
                                   .open_content_index = [](const std::string&) -> std::unique_ptr<IObjectIndex> {
                                     return std::make_unique<Noted<InMemoryObjectIndex>>("content");
                                   }},
                                  dir.string(), "");
  ASSERT_TRUE(opened);
  (*opened)->Close();
  EXPECT_EQ(closed,
            (std::vector<std::string>{"relay_grants", "rosters", "invite_links", "thread_prefs", "thread_mentions",
                                      "peer_card_rows", "content", "peer_sessions", "control_lane_seen", "threads"}));
  (*opened)->Close(); // idempotent
  opened->reset();
  EXPECT_EQ(closed.size(), 10u);
  g_closed = nullptr;
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

} // namespace
} // namespace pbr
