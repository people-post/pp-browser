#include "feature/conversations/ConversationsHub.h"
#include "feature/conversations/ProfileData.h"
#include "feature/conversations/SessionRuntimes.h"
#include "feature/conversations/tests/InMemoryProfileStorage.h"

#include "common/directory/DirectoryJson.h"
#include "common/tests/TeardownLikeTheApp.h"
#include "foundation/crypto/CryptoConstants.h"
#include "foundation/crypto/MlDsa.h"
#include "foundation/crypto/ProfileSecretsEngine.h"
#include "foundation/crypto/TypedBlob.h"
#include "lib/pricing/PaymentPromiseCodec.h"
#include "lib/pricing/PaymentPromiseWireCodec.h"
#include "lib/pricing/PricingControlFamilies.h"
#include "common/Utilities.h"

#include <gtest/gtest.h>
#include <filesystem>
#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {
namespace {

ProfileStorage InMemoryStorage() {
  return {.open_stores = &test::OpenInMemoryProfileStores, .open_content_index = &test::OpenInMemoryObjectIndex};
}

/** What the hub's listener (the session's stand-in) saw of the hub's borrowed stores at each step of the way down. */
class SeeingListener : public HubLifecycleListener {
public:
  explicit SeeingListener(ConversationsHub& hub) : hub_(hub) {}

  Roe<void> OnStoresOpened() override {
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

/**
 * A hub on an in-memory profile in a temp folder of its own (no backend: no clients reach out), on runtimes the test
 * holds as the session does (ProductStack).
 */
class HubProfileLifetimeTest : public ::testing::Test {
protected:
  HubProfileLifetimeTest()
      : data_dir_(std::filesystem::temp_directory_path() / ("pp_hub_profile_" + util::GenerateUuid())) {}
  ~HubProfileLifetimeTest() override {
    // The hub goes before the runtimes and the profile it borrowed (the session closes them after the hub's Shutdown).
    hub_.Free();
    runtimes_.CloseProfile();
    profile_.reset();
    std::error_code ec;
    std::filesystem::remove_all(data_dir_, ec);
  }

  /** As ProductStack::OpenProfile: the profile, then the runtimes' profile part on it, then the hub on them. */
  Roe<void> Open() {
    auto opened = ProfileData::Open(InMemoryStorage(), data_dir_.string(), "");
    if (!opened) {
      return opened.error();
    }
    runtimes_.CloseProfile();
    profile_ = std::move(*opened);
    runtimes_.OpenProfile(*profile_);
    return hub_->Initialize(HubSettings{}, *profile_);
  }
  /** As ProductStack::CloseProfile: the hub's Shutdown, then the runtimes' profile part, then the profile. */
  void Close() {
    hub_->Shutdown();
    runtimes_.CloseProfile();
    profile_.reset();
  }

  std::filesystem::path data_dir_;
  std::unique_ptr<ProfileData> profile_;
  SessionRuntimes runtimes_;
  test::TestOwner<ConversationsHub> hub_{runtimes_};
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

TEST_F(HubProfileLifetimeTest, TheListenerSeesTheStoresGoInTheOrderTheyAlwaysDid) {
  SeeingListener session(*hub_);
  hub_->SetLifecycleListener(&session);
  ASSERT_TRUE(Open());
  hub_->Shutdown();
  hub_->SetLifecycleListener(nullptr);
  // The rosters and the content store were let go of before the participants' OnShutdown; the peer sessions after.
  EXPECT_EQ(session.rosters_at_shutdown, nullptr);
  EXPECT_FALSE(session.content_at_shutdown);
  EXPECT_EQ(session.peer_sessions_at_shutdown, profile_->peer_sessions.get());
}

TEST_F(HubProfileLifetimeTest, ARosterChangeAfterShutdownNoLongerReachesTheHub) {
  SeeingListener session(*hub_);
  hub_->SetLifecycleListener(&session);
  ASSERT_TRUE(Open());
  GroupMetadata metadata;
  metadata.group_id = "g1";
  ASSERT_TRUE(profile_->rosters->UpsertMetadata(metadata));
  EXPECT_EQ(session.roster_changes, 1); // through the hub's hook on the rosters
  hub_->Shutdown();
  // The rosters outlive the hub's Shutdown now (the session closes them): the hub took its hook off them.
  ASSERT_TRUE(profile_->rosters->UpsertMetadata(metadata));
  EXPECT_EQ(session.roster_changes, 1);
  hub_->SetLifecycleListener(nullptr);
}

TEST_F(HubProfileLifetimeTest, AFailedInitializeKeepsTheProfileBorrowedAsTheHubKeptItsStores) {
  SeeingListener session(*hub_);
  session.refuse = true;
  hub_->SetLifecycleListener(&session);
  auto opened = Open();
  ASSERT_FALSE(opened);
  EXPECT_EQ(opened.error().message, "refused");
  EXPECT_FALSE(hub_->IsInitialized());
  EXPECT_EQ(&hub_->Store(), profile_->threads.get());
  EXPECT_EQ(hub_->GroupRosterOrNull(), profile_->rosters.get());
  hub_->SetLifecycleListener(nullptr);
}

// A failed Initialize leaves nothing of the runtimes open on the profile's identity: the next opening frees the old
// profile (its identity with it) before Initialize opens them again, so what Initialize opened closes before the error,
// in Shutdown's order (My relays, the other relays' registrations, the clients and pins) and the identity is let go of.
TEST_F(HubProfileLifetimeTest, AFailedInitializeLeavesNothingOfTheRuntimesOpenOnTheProfilesIdentity) {
  SeeingListener session(*hub_);
  session.refuse = true;
  hub_->SetLifecycleListener(&session);
  ASSERT_FALSE(Open());
  // The profile stays open (the session's); its identity registered, as a profile that ran before.
  ASSERT_TRUE(profile_->identity->SetDek(ByteVector(kDataEncryptionKeySize, 7)));
  auto identity = profile_->identity->LoadOrCreate();
  ASSERT_TRUE(identity);
  LocalIdentity registered = *identity;
  registered.registered = true;
  ASSERT_TRUE(profile_->identity->Update(registered));

  EXPECT_EQ(runtimes_.relays.MyRelays(), nullptr) << "My relays closed";
  EXPECT_EQ(runtimes_.registrations.OtherRelayRegistrations(), nullptr) << "the other relays' registrations closed";
  EXPECT_EQ(runtimes_.relays.Pins(), nullptr) << "the clients and the pins closed";
  EXPECT_EQ(runtimes_.registrations.RegisteredAccountId(), "") << "no runtime reads the identity any more";
  EXPECT_EQ(runtimes_.relays.RegisteredAccountId(), "");
  hub_->SetLifecycleListener(nullptr);
}

// The session opens the profile again after a failed Initialize, freeing the one the hub still borrows first: the next
// Initialize reads none of the freed profile's stores (its address disclosure read the old address book).
TEST_F(HubProfileLifetimeTest, AnInitializeAfterAFailedOneReadsNothingOfTheFreedProfile) {
  SeeingListener session(*hub_);
  session.refuse = true;
  hub_->SetLifecycleListener(&session);
  ASSERT_FALSE(Open());
  Contact contact;
  contact.id = "c1";
  contact.display_name = "Ann";
  ASSERT_TRUE(profile_->contacts->Upsert(contact)); // an address book with someone in it, freed with the profile
  session.refuse = false;
  ASSERT_TRUE(Open()); // frees the old profile, then initializes on the new one
  EXPECT_TRUE(hub_->IsInitialized());
  EXPECT_EQ(&hub_->Contacts(), profile_->contacts.get());
  hub_->Shutdown();
  hub_->SetLifecycleListener(nullptr);
}

TEST_F(HubProfileLifetimeTest, AResetReinitializesTheSameHubOnAProfileOpenedAgain) {
  ASSERT_TRUE(Open());
  Close(); // the session closes the profile after the hub's Shutdown
  ASSERT_TRUE(Open());
  EXPECT_TRUE(hub_->IsInitialized());
  EXPECT_EQ(&hub_->Store(), profile_->threads.get());
  EXPECT_EQ(hub_->InitiationBilling(), profile_->initiation_billing.get());
  EXPECT_TRUE(hub_->ListPaymentPromises());
  hub_->Shutdown();
}

/** What the listener saw of the session's runtimes, through the hub, at one step of the way down. */
struct RuntimesSeen {
  RelayAccess* relays = nullptr;
  SystemControlRegistry* system_controls = nullptr;
  PeerSigningKeyStore* signing_keys = nullptr;
  bool locker = false;
  size_t families = 0;
  bool resolver_open = false;
  bool shadows_open = false;
};

/** Notes the runtimes as the hub lends them at each step of its Shutdown (the hub's listener, the session's stand-in). */
class RuntimesListener : public HubLifecycleListener {
public:
  RuntimesListener(ConversationsHub& hub, SessionRuntimes& runtimes) : hub_(hub), runtimes_(runtimes) {}

  void OnTeardownStarting() override { teardown_starting = See(); }
  void OnMessagingDropped() override { messaging_dropped = See(); }
  void OnShutdown() override { shutdown = See(); }

  RuntimesSeen teardown_starting;
  RuntimesSeen messaging_dropped;
  RuntimesSeen shutdown;

private:
  RuntimesSeen See() {
    return {.relays = &hub_.Relays(),
            .system_controls = &hub_.SystemControls(),
            .signing_keys = &hub_.SigningKeys(),
            .locker = hub_.AccountLocker() != nullptr,
            .families = hub_.SystemControls().Snapshot()->size(),
            .resolver_open = runtimes_.account_keys != nullptr,
            .shadows_open = runtimes_.directory_shadows != nullptr};
  }

  ConversationsHub& hub_;
  SessionRuntimes& runtimes_;
};

PeerSigningKeyRecord AKey() {
  return {.signing_public_key_b64 = "key", .source = "test"};
}

TEST_F(HubProfileLifetimeTest, TheHubBorrowsTheSessionsRuntimesForItsWholeLife) {
  // From its construction: the session's objects, not copies.
  EXPECT_EQ(&hub_->Relays(), &runtimes_.relays);
  EXPECT_EQ(&hub_->SystemControls(), &runtimes_.system_controls);
  EXPECT_EQ(&hub_->SigningKeys(), &runtimes_.signing_keys);
  EXPECT_EQ(runtimes_.account_keys, nullptr) << "no profile open: no resolver";

  ASSERT_TRUE(Open());
  // The profile part is the session's, opened before Initialize; the hub borrows it.
  ASSERT_NE(runtimes_.account_keys, nullptr);
  ASSERT_NE(runtimes_.directory_shadows, nullptr);
  EXPECT_EQ(&hub_->DirectoryShadows(), runtimes_.directory_shadows.get());
  EXPECT_EQ(&hub_->Relays(), &runtimes_.relays);
  EXPECT_NE(hub_->AccountLocker(), nullptr);
  // The hub's families (and pricing's) are bound in the session's registry.
  EXPECT_TRUE(runtimes_.system_controls.Snapshot()->size() >= 2u);
  runtimes_.signing_keys.PutUncheckedForTest("account", "account:peer", AKey());

  hub_->Shutdown();
  // The hub let go of them; the session's runtimes, the profile part included, are all still there until it closes.
  EXPECT_EQ(&hub_->Relays(), &runtimes_.relays);
  EXPECT_EQ(hub_->AccountLocker(), nullptr);
  EXPECT_TRUE(runtimes_.system_controls.Snapshot()->empty()) << "every family the hub bound is unbound";
  EXPECT_NE(runtimes_.account_keys, nullptr);
  EXPECT_NE(runtimes_.directory_shadows, nullptr);
  EXPECT_TRUE(runtimes_.signing_keys.Get("account", "account:peer"));

  runtimes_.CloseProfile();
  EXPECT_EQ(runtimes_.account_keys, nullptr);
  EXPECT_EQ(runtimes_.directory_shadows, nullptr);
  EXPECT_FALSE(runtimes_.signing_keys.Get("account", "account:peer")) << "the closed profile's keys are forgotten";
  profile_.reset();
}

TEST_F(HubProfileLifetimeTest, TheListenerSeesTheSameRuntimesAtEveryStepDown) {
  RuntimesListener session(*hub_, runtimes_);
  hub_->SetLifecycleListener(&session);
  ASSERT_TRUE(Open());
  hub_->Shutdown();
  hub_->SetLifecycleListener(nullptr);
  for (const RuntimesSeen* seen : {&session.teardown_starting, &session.messaging_dropped, &session.shutdown}) {
    EXPECT_EQ(seen->relays, &runtimes_.relays);
    EXPECT_EQ(seen->system_controls, &runtimes_.system_controls);
    EXPECT_EQ(seen->signing_keys, &runtimes_.signing_keys);
    // The session's profile part outlives every step of the hub's Shutdown.
    EXPECT_TRUE(seen->resolver_open);
    EXPECT_TRUE(seen->shadows_open);
  }
  // The close points stay where they were: the families and the locker go after messaging is dropped, before the
  // participants' OnShutdown.
  EXPECT_TRUE(session.teardown_starting.locker);
  EXPECT_TRUE(session.messaging_dropped.locker);
  EXPECT_FALSE(session.shutdown.locker);
  EXPECT_GT(session.messaging_dropped.families, 0u);
  EXPECT_EQ(session.messaging_dropped.families, session.teardown_starting.families);
  EXPECT_EQ(session.shutdown.families, 0u);
}

TEST_F(HubProfileLifetimeTest, AResetClosesTheRuntimesProfilePartAndOpensItAgainOnTheSameRuntimes) {
  ASSERT_TRUE(Open());
  const size_t families = runtimes_.system_controls.Snapshot()->size();
  runtimes_.signing_keys.PutUncheckedForTest("account", "account:peer", AKey());
  Close();
  EXPECT_EQ(runtimes_.account_keys, nullptr);
  EXPECT_FALSE(runtimes_.signing_keys.Get("account", "account:peer"));

  ASSERT_TRUE(Open());
  // The same runtimes, opened again for the new profile: the hub binds its families in the same registry again.
  EXPECT_TRUE(hub_->IsInitialized());
  EXPECT_EQ(&hub_->Relays(), &runtimes_.relays);
  ASSERT_NE(runtimes_.directory_shadows, nullptr);
  EXPECT_EQ(&hub_->DirectoryShadows(), runtimes_.directory_shadows.get());
  EXPECT_EQ(runtimes_.system_controls.Snapshot()->size(), families);
  EXPECT_NE(hub_->AccountLocker(), nullptr);
  Close();
}

TEST_F(HubProfileLifetimeTest, TheHubsPortsComeOffTheRuntimesWhenItGoes) {
  ASSERT_TRUE(Open());
  Close();
  hub_.Free();
  // The runtimes outlive the hub: what they ask of it now answers no / nothing instead of reaching a freed hub.
  EXPECT_FALSE(runtimes_.relays.MessagingReady());
  EXPECT_EQ(runtimes_.relays.RegisteredAccountId(), "");
  EXPECT_EQ(runtimes_.registrations.RegisteredAccountId(), "");
  runtimes_.link_status.NewSession(); // its health port is the hub's: gone, nothing reset
  runtimes_.link_status.Stop();
}

TEST_F(HubProfileLifetimeTest, ThePaymentPromiseFamilyChecksSignaturesWithTheSessionsKeyResolver) {
  ASSERT_TRUE(Open());
  // We are the profile's account (its identity, unlocked); Bob's account key is known, as from his kept card.
  ASSERT_TRUE(profile_->identity->SetDek(ByteVector(kDataEncryptionKeySize, 7)));
  auto us = profile_->identity->LoadOrCreate();
  ASSERT_TRUE(us);
  const MlDsaKeyPair bob = *MlDsa::GenerateKeyPair();
  const std::string bob_id = "account:bob";
  auto bob_key = WriteTypedBlobB64(pp::BlobKind::kSignaturePublicKey, bob.public_key);
  ASSERT_TRUE(bob_key);
  runtimes_.signing_keys.PutUncheckedForTest(ContactIdKindToString(mesh::ContactIdKind::Account), bob_id,
                                             {.signing_public_key_b64 = *bob_key, .source = "test"});

  // Bob's signed offer to us, as it arrives in the chat stream.
  PaymentPromise promise;
  promise.promise_id = "promise:" + util::GenerateUuid();
  promise.payer_account_id = us->account_id;
  promise.payee_account_id = bob_id;
  promise.amount_minor = 100;
  promise.created_at_ms = 1700000000000;
  auto signature = PaymentPromiseCodec::SignPromise(bob.secret_key, promise);
  ASSERT_TRUE(signature);
  promise.payee_signature_b64 = *signature;
  auto message =
      PaymentPromiseWireCodec::BuildSystemMessage("t-1", PaymentPromiseControlType::PromiseOffer, promise, "x");
  ASSERT_TRUE(message);
  auto family = runtimes_.system_controls.Find(*message);
  ASSERT_TRUE(family);
  EXPECT_EQ(family->name, kPaymentPromiseFamily);

  // The family checks the signature with the session's key resolver (it was bound before the resolver existed and
  // refused every promise: "account signing keys unavailable").
  SystemControlContext from_bob;
  from_bob.sender_identity = bob_id;
  auto applied = family->apply(*message, from_bob);
  ASSERT_TRUE(applied) << applied.error().message;
  auto pending = hub_->ListPendingInboundPaymentPromises();
  ASSERT_TRUE(pending);
  EXPECT_EQ(pending->size(), 1u);
  Close();
}

// The status line (LinkStatus, any thread: the OS monitor's report) resets the orchestrator's relay health through its
// port. The port is bound to the orchestrator while it lives and taken off (under the status line's lock, which a
// report in progress holds) before it goes: it never reads the hub's orchestrator pointer from another thread.
TEST_F(HubProfileLifetimeTest, TheStatusLinesHealthPortIsBoundToTheOrchestratorOnlyWhileItLives) {
  EXPECT_FALSE(runtimes_.link_status.RelayHealthBound()) << "no messaging yet";
  ASSERT_TRUE(Open());
  EXPECT_TRUE(runtimes_.link_status.RelayHealthBound());
  runtimes_.link_status.NewSession(); // resets the orchestrator's copy through the port
  EXPECT_EQ(hub_->MeshMessaging().BriefRelayHealth(), MeshDeliveryOrchestrator::BriefRelayHealthState::Unknown);
  hub_->Shutdown();
  EXPECT_FALSE(runtimes_.link_status.RelayHealthBound()) << "taken off before the orchestrator went";
  runtimes_.link_status.NewSession(); // reaches nothing
  runtimes_.link_status.Stop();
  runtimes_.CloseProfile();
  profile_.reset();
}

// The same under load: the OS network flaps on another thread while the profile opens and closes (messaging built and
// dropped each time). Before, the port read the hub's orchestrator pointer unlocked while the hub's thread reset it.
TEST_F(HubProfileLifetimeTest, NetworkReportsOnAnotherThreadWhileMessagingIsBuiltAndDropped) {
  std::atomic<bool> stop{false};
  std::thread monitor([this, &stop]() {
    bool linked = false;
    while (!stop.load()) {
      runtimes_.link_status.OnNetwork(linked); // an outage resets the relay health through the port
      linked = !linked;
    }
  });
  for (int i = 0; i < 20; ++i) {
    ASSERT_TRUE(Open());
    Close();
  }
  stop.store(true);
  monitor.join();
  runtimes_.link_status.Stop();
  EXPECT_FALSE(runtimes_.link_status.RelayHealthBound());
}

// The relay signer (our relays' clients sign each request with the profile's identity, from any thread) is safe on its
// own: once the identity is gone (Shutdown, then the session frees the profile) a client still holding the signer gets
// the signer's error, whatever the teardown quiesce did, instead of reaching a null or freed identity.
TEST_F(HubProfileLifetimeTest, TheRelaySignerFailsCleanlyOnceTheIdentityIsGone) {
  std::filesystem::create_directories(data_dir_);
  ProfileSecretsEngine secrets;
  ASSERT_TRUE(secrets.Initialize(data_dir_.string()));
  hub_->BindSecrets(secrets);
  ASSERT_TRUE(Open());
  ASSERT_TRUE(secrets.Unlock(SecretText("1234"))); // a new vault: its key goes to the profile's stores
  auto ready = hub_->EnsureMessagingReady();       // the signer is wired with the local messaging stack
  ASSERT_TRUE(ready) << ready.error().message;
  const RelayAuthSigner signer = runtimes_.relays.Clients().Signer(); // what a client in flight holds
  const std::vector<uint8_t> request{1, 2, 3};
  EXPECT_TRUE(signer(request)) << "signs while the profile is open";

  Close(); // the hub's Shutdown, then the profile (and its identity) freed
  auto after = signer(request);
  ASSERT_FALSE(after);
  EXPECT_EQ(after.error().message, "Relay auth signer not configured");
  secrets.Shutdown();
}

TEST(HubAloneTest, AHubBuiltAloneOwnsItsRuntimesAndOpensTheirProfilePartItself) {
  const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("pp_hub_alone_" + util::GenerateUuid());
  auto opened = ProfileData::Open(InMemoryStorage(), dir.string(), "");
  ASSERT_TRUE(opened);
  std::unique_ptr<ProfileData> profile = std::move(*opened);
  {
    test::TestOwner<ConversationsHub> hub;
    ASSERT_TRUE(hub->Initialize(HubSettings{}, *profile));
    EXPECT_NE(hub->AccountLocker(), nullptr);
    hub->DirectoryShadows().Clear(); // its own runtimes' profile part, opened at Initialize
    hub->SigningKeys().PutUncheckedForTest("account", "account:peer", AKey());
    hub->Shutdown();
    EXPECT_FALSE(hub->SigningKeys().Get("account", "account:peer")) << "closed at Shutdown, as the session closes it";
    ASSERT_TRUE(hub->Initialize(HubSettings{}, *profile));
    EXPECT_TRUE(hub->IsInitialized());
  } // the hub shuts down and goes before the profile it borrowed
  profile.reset();
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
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
  auto threads = std::make_unique<Noted<InMemoryConversationStore>>("threads");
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
