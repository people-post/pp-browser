#include "feature/product/ProductStack.h"

#include "common/Utilities.h"
#include "common/runtime/AppRuntime.h"
#include "common/tests/TeardownLikeTheApp.h"
#include "feature/product/ProductOwners.h"
#include "feature/product/SessionParticipant.h"
#include "foundation/crypto/ProfileSecretsEngine.h"
#include "foundation/platform/PlatformOpenFile.h"
#include "lib/messaging/AttachmentPlatform.h"

#include <chrono>
#include <filesystem>
#include <gtest/gtest.h>
#include <memory>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {
namespace {

/** A participant registered after calls and broadcast: logs the points the session runs it at, tagged with its name. */
class RecordingParticipant : public SessionParticipant {
public:
  RecordingParticipant(std::string name, std::vector<std::string>& log) : name_(std::move(name)), log_(log) {}

  Roe<void> OnStoresOpened(ProfileData& profile) override {
    Note("stores");
    profile_seen = &profile;
    if (refuse) {
      return Error("refused");
    }
    return {};
  }
  std::vector<IDekConsumer*> DekConsumers() override {
    Note("dek");
    return {};
  }
  void OnMessagingBuilt() override { Note("built"); }
  void OnPolicyPrefs(const HubPolicyPrefs&) override { Note("prefs"); }
  void OnTeardownStarting() override { Note("teardown"); }
  void OnMessagingDropped() override { Note("dropped"); }
  void OnShutdown() override { Note("shutdown"); }
  void OnMeshMediaDetach() override { Note("detach"); }
  void OnMeshServicesStarted() override { Note("services"); }
  void OnMeshMediaRebound() override { Note("rebound"); }
  void OnMeshStopping(const std::function<void()>&) override { Note("mesh_stopping"); }
  void OnMeshStopped() override { Note("mesh_stopped"); }
  void OnObservedAddressChanged() override { Note("observed"); }
  void OnGroupRosterChanged(const GroupRosterChange&) override { Note("roster"); }
  void OnLocalNetworkChanged(const NetworkChange&, const mesh::LocalNetworkChange* local) override {
    Note(local ? "network" : "baseline");
  }
  void OnShutdownRequested() override { Note("abort"); }
  bool WantsEphemeralListen() const override { return false; }

  bool refuse = false;
  ProfileData* profile_seen = nullptr;

private:
  void Note(const std::string& point) { log_.push_back(name_ + ":" + point); }

  std::string name_;
  std::vector<std::string>& log_;
};

bool HasFamily(SystemControlRegistry& registry, const std::string& name) {
  for (const SystemControlFamily& family : *registry.Snapshot()) {
    if (family.name == name) {
      return true;
    }
  }
  return false;
}

// The profile session (capability-repos CR029 move 2a): ProductStack opens the profile's stores before the hub
// initializes on them and closes them after the hub's Shutdown; a reset closes and opens again on the same stack.
class ProductStackProfileTest : public ::testing::Test {
protected:
  void SetUp() override {
    AppRuntime::Initialize(ProductRuntimeConfig());
    dir_ = std::filesystem::temp_directory_path() / ("pp_browser_product_stack_" + util::GenerateUuid());
    stack_ = std::make_unique<ProductStack>();
  }
  void TearDown() override {
    test::FreeLikeTheApp(stack_);
    // What the stack set for the whole process (the attachment cache's OS hooks, the open-file sound hooks).
    SetAttachmentPlatform({});
    SetPlatformOpenFileSoundHooks({}, {});
    AppRuntime::Shutdown();
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }

  Roe<void> Open(const std::filesystem::path& dir) { return stack_->OpenProfile(HubSettings{}, dir.string()); }

  std::filesystem::path dir_;
  // What the stack's participants and messaging borrow outlives it (it is freed in TearDown, before these go).
  std::vector<std::string> log_;
  RecordingParticipant first_{"a", log_};
  RecordingParticipant second_{"b", log_};
  ProfileSecretsEngine secrets_;
  std::unique_ptr<ProductStack> stack_;
};

// 2a-3: the session runs the lifecycle. Messaging reports its points to the session (its one listener); the session
// runs its participants at each, in registration order (calls, broadcast, then these two), in reverse on the way down.
TEST_F(ProductStackProfileTest, TheSessionRunsItsParticipantsInOrderUpAndInReverseDown) {
  std::filesystem::create_directories(dir_);
  ASSERT_TRUE(secrets_.Initialize(dir_.string()));
  stack_->BindSecrets(secrets_); // the DEK consumers are registered at the hub's point (none without secrets)
  stack_->AddParticipant(first_);
  stack_->AddParticipant(second_);
  ASSERT_TRUE(Open(dir_));
  EXPECT_EQ(log_, (std::vector<std::string>{"a:stores", "b:stores", "a:dek", "b:dek", "a:built", "b:built", "a:prefs",
                                            "b:prefs"}));
  EXPECT_EQ(first_.profile_seen, stack_->Profile()) << "the session hands its own profile";
  EXPECT_TRUE(HasFamily(stack_->Runtimes().system_controls, "call")) << "calls ran before them, as registered";

  log_.clear();
  stack_->Hub().Apply(HubPolicyPrefs{});
  EXPECT_EQ(log_, (std::vector<std::string>{"a:prefs", "b:prefs"}));

  log_.clear();
  stack_->CloseProfile();
  // The hub's Shutdown, its points as they always were (no mesh ran: its stop points still come), each in reverse.
  EXPECT_EQ(log_, (std::vector<std::string>{"b:teardown", "a:teardown", "b:dek", "a:dek", "b:mesh_stopping",
                                            "a:mesh_stopping", "b:mesh_stopped", "a:mesh_stopped", "b:dropped",
                                            "a:dropped", "b:shutdown", "a:shutdown"}));
  secrets_.Shutdown();
}

TEST_F(ProductStackProfileTest, AParticipantRegisteredLaterRunsFromTheNextPointOn) {
  stack_->AddParticipant(first_);
  ASSERT_TRUE(Open(dir_));
  log_.clear();
  stack_->AddParticipant(second_); // after the profile opened: last up, first down
  NetworkChange baseline;
  baseline.current.online = true;
  stack_->Hub().OnLocalNetworkChanged(baseline); // any thread: the OS monitor's
  stack_->Hub().Apply(HubPolicyPrefs{});
  EXPECT_EQ(log_, (std::vector<std::string>{"a:baseline", "b:baseline", "a:prefs", "b:prefs"}));
  EXPECT_EQ(second_.profile_seen, nullptr) << "it never saw the stores open";

  log_.clear();
  stack_->CloseProfile();
  EXPECT_EQ(log_.front(), "b:teardown");
  EXPECT_EQ(log_.back(), "a:shutdown");
}

TEST_F(ProductStackProfileTest, AParticipantThatRefusesFailsTheOpeningAndTheNextOpeningRunsItAgain) {
  stack_->AddParticipant(first_);
  stack_->AddParticipant(second_);
  first_.refuse = true;
  auto opened = Open(dir_);
  ASSERT_FALSE(opened);
  EXPECT_EQ(opened.error().message, "refused");
  EXPECT_EQ(log_, (std::vector<std::string>{"a:stores"})) << "the first refusal stops the opening";
  EXPECT_FALSE(stack_->Hub().IsInitialized());
  EXPECT_NE(stack_->Profile(), nullptr) << "the profile stays open, as the hub kept it";

  log_.clear();
  first_.refuse = false;
  ASSERT_TRUE(Open(dir_));
  EXPECT_EQ(log_.front(), "a:stores");
  EXPECT_EQ(first_.profile_seen, stack_->Profile());
  stack_->CloseProfile();
}

// The app's quit and reset go through the session (THREADING.md § Shutdown order, § Teardown quiesce).
TEST_F(ProductStackProfileTest, AQuitAsksTheSessionToStopAndItsParticipantsUnblockInReverse) {
  stack_->AddParticipant(first_);
  stack_->AddParticipant(second_);
  ASSERT_TRUE(Open(dir_));
  log_.clear();
  stack_->RequestShutdown();
  EXPECT_EQ(log_, (std::vector<std::string>{"b:abort", "a:abort"}));
  auto refused = stack_->Hub().EnsureMessagingReady();
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().message, "shutdown in progress") << "messaging finishes no bring-up now";

  // The quiesce drained (2 s at quit): the session closes the profile.
  ASSERT_TRUE(AppRuntime::QuiesceForTeardown(std::chrono::seconds(2)));
  log_.clear();
  stack_->CloseProfile();
  EXPECT_EQ(log_.front(), "b:teardown");
  EXPECT_EQ(log_.back(), "a:shutdown");
  EXPECT_EQ(stack_->Profile(), nullptr);
  AppRuntime::ReopenAfterTeardown();
}

TEST_F(ProductStackProfileTest, AQuitWhoseQuiesceTimedOutFlushesThroughTheSessionAndFreesNothing) {
  stack_->AddParticipant(first_);
  ASSERT_TRUE(Open(dir_));
  ProfileData* profile = stack_->Profile();
  stack_->RequestShutdown();
  log_.clear();
  stack_->FlushForExit(); // the app then leaks the whole stack
  EXPECT_TRUE(log_.empty()) << "no participant is torn down";
  EXPECT_TRUE(stack_->Hub().IsInitialized());
  EXPECT_EQ(stack_->Profile(), profile);
  EXPECT_EQ(&stack_->Hub().Store(), profile->threads.get());
  stack_->CloseProfile(); // the test's own cleanup (the app would leak it)
}

TEST_F(ProductStackProfileTest, AQuitBeforeTheAppInitializedUnblocksTheParticipantsThroughTheSession) {
  stack_->AddParticipant(first_);
  stack_->AddParticipant(second_);
  stack_->RequestShutdown();
  stack_->AbortParticipantsForShutdown();
  EXPECT_EQ(log_, (std::vector<std::string>{"b:abort", "a:abort", "b:abort", "a:abort"}));
}

TEST_F(ProductStackProfileTest, AResetStopsClosesAndOpensTheSameSessionAndItsParticipantsOnTheNewProfile) {
  stack_->AddParticipant(first_);
  ASSERT_TRUE(Open(dir_));
  stack_->RequestShutdown();
  ASSERT_TRUE(AppRuntime::QuiesceForTeardown(std::chrono::seconds(10)));
  stack_->CloseProfile(); // before the files are wiped
  AppRuntime::ReopenAfterTeardown();
  std::error_code ec;
  std::filesystem::remove_all(dir_, ec);
  const std::filesystem::path new_dir = dir_.string() + "-new";
  log_.clear();
  ASSERT_TRUE(Open(new_dir));
  EXPECT_EQ(log_.front(), "a:stores");
  ASSERT_NE(stack_->Profile(), nullptr);
  EXPECT_EQ(first_.profile_seen, stack_->Profile());
  EXPECT_EQ(stack_->Profile()->data_dir, new_dir.string());
  auto ensured = stack_->Hub().EnsureMessagingReady();
  ASSERT_FALSE(ensured); // no vault in this test
  EXPECT_NE(ensured.error().message, "shutdown in progress") << "the new profile's messaging may come up";
  stack_->CloseProfile();
  std::filesystem::remove_all(new_dir, ec);
}

TEST_F(ProductStackProfileTest, AResetWhoseQuiesceTimedOutCancelsThroughTheSessionAndFreesNothing) {
  stack_->AddParticipant(first_);
  ASSERT_TRUE(Open(dir_));
  ProfileData* profile = stack_->Profile();
  stack_->RequestShutdown();
  log_.clear();
  stack_->CancelShutdownRequest(); // "try again": the same objects, all still open
  EXPECT_TRUE(log_.empty());
  EXPECT_TRUE(stack_->Hub().IsInitialized());
  EXPECT_EQ(stack_->Profile(), profile);
  auto ensured = stack_->Hub().EnsureMessagingReady();
  ASSERT_FALSE(ensured);
  EXPECT_NE(ensured.error().message, "shutdown in progress");
  stack_->CloseProfile();
}

// The session binds the profile's secrets engine (the app's) for every profile it opens; messaging registers with it.
TEST_F(ProductStackProfileTest, TheSessionBindsTheProfilesSecretsForItsMessaging) {
  EXPECT_EQ(stack_->Hub().Secrets(), nullptr);
  stack_->BindSecrets(secrets_);
  EXPECT_EQ(stack_->Hub().Secrets(), &secrets_);
}

TEST_F(ProductStackProfileTest, TheSessionOpensTheProfileAndTheHubBorrowsIt) {
  EXPECT_EQ(stack_->Profile(), nullptr);
  ASSERT_TRUE(Open(dir_));
  ProfileData* profile = stack_->Profile();
  ASSERT_NE(profile, nullptr);
  ConversationsHub& hub = stack_->Hub();
  EXPECT_TRUE(hub.IsInitialized());
  EXPECT_EQ(&hub.Store(), profile->threads.get());
  EXPECT_EQ(&hub.Contacts(), profile->contacts.get());
  EXPECT_EQ(&hub.Identity(), profile->identity.get());
  EXPECT_EQ(hub.GroupRosterOrNull(), profile->rosters.get());
  EXPECT_EQ(hub.Content(), profile->content);
  EXPECT_EQ(hub.ProfileDbPath(), profile->profile_db_path);
  EXPECT_EQ(hub.ProfileId(), dir_.filename().string());

  // Open again while the hub is up: nothing changes.
  ASSERT_TRUE(Open(dir_));
  EXPECT_EQ(stack_->Profile(), profile);
}

TEST_F(ProductStackProfileTest, CloseShutsTheHubDownThenClosesTheProfile) {
  ASSERT_TRUE(Open(dir_));
  stack_->CloseProfile();
  EXPECT_FALSE(stack_->Hub().IsInitialized());
  EXPECT_EQ(stack_->Profile(), nullptr);
  EXPECT_EQ(stack_->Hub().GroupRosterOrNull(), nullptr);
  EXPECT_EQ(stack_->Hub().PeerSessions(), nullptr);
  EXPECT_EQ(stack_->Hub().InitiationBilling(), nullptr);
  stack_->CloseProfile(); // no hub up: nothing to close
  EXPECT_EQ(stack_->Profile(), nullptr);
}

TEST_F(ProductStackProfileTest, AResetClosesTheProfileAndOpensANewOneOnTheSameStack) {
  ASSERT_TRUE(Open(dir_));
  stack_->CloseProfile();
  // The reset wipes the closed profile's folder (its stores are closed) and opens the new profile.
  std::error_code ec;
  std::filesystem::remove_all(dir_, ec);
  EXPECT_FALSE(ec) << ec.message();
  const std::filesystem::path new_dir = dir_.string() + "-new";
  ASSERT_TRUE(Open(new_dir));
  ASSERT_NE(stack_->Profile(), nullptr);
  EXPECT_EQ(stack_->Profile()->data_dir, new_dir.string());
  EXPECT_EQ(&stack_->Hub().Store(), stack_->Profile()->threads.get());
  EXPECT_EQ(stack_->Hub().ProfileId(), new_dir.filename().string());
  stack_->CloseProfile();
  std::filesystem::remove_all(new_dir, ec);
}

// 2a-2: the runtimes that run on each profile are the session's; the hub and calls borrow them.
TEST_F(ProductStackProfileTest, TheSessionOwnsTheRuntimesTheHubAndTheCallsBorrowThem) {
  SessionRuntimes& runtimes = stack_->Runtimes();
  ConversationsHub& hub = stack_->Hub();
  EXPECT_EQ(&hub.Relays(), &runtimes.relays);
  EXPECT_EQ(&hub.SystemControls(), &runtimes.system_controls);
  EXPECT_EQ(&stack_->SystemControls(), &runtimes.system_controls);
  EXPECT_EQ(&hub.SigningKeys(), &runtimes.signing_keys);
  EXPECT_EQ(runtimes.account_keys, nullptr);

  ASSERT_TRUE(Open(dir_));
  ASSERT_NE(runtimes.account_keys, nullptr);
  ASSERT_NE(runtimes.directory_shadows, nullptr);
  EXPECT_EQ(&hub.DirectoryShadows(), runtimes.directory_shadows.get());
  // The call stack, built with the messaging objects, binds its family in the session's registry.
  EXPECT_TRUE(HasFamily(runtimes.system_controls, "call"));
  EXPECT_NE(hub.AccountLocker(), nullptr);

  stack_->CloseProfile();
  // Closed in order: the hub (its families, the calls' too, unbound), then the runtimes' profile part, then the
  // profile; the runtimes themselves stay for the next profile.
  EXPECT_TRUE(runtimes.system_controls.Snapshot()->empty());
  EXPECT_EQ(runtimes.account_keys, nullptr);
  EXPECT_EQ(runtimes.directory_shadows, nullptr);
  EXPECT_EQ(stack_->Profile(), nullptr);
  EXPECT_EQ(hub.AccountLocker(), nullptr);
  EXPECT_EQ(&hub.Relays(), &runtimes.relays);
}

TEST_F(ProductStackProfileTest, AResetOpensTheSameRuntimesOnTheNewProfile) {
  SessionRuntimes& runtimes = stack_->Runtimes();
  ASSERT_TRUE(Open(dir_));
  runtimes.signing_keys.PutUncheckedForTest("account", "account:peer",
                                            {.signing_public_key_b64 = "key", .source = "test"});
  stack_->CloseProfile();
  EXPECT_FALSE(runtimes.signing_keys.Get("account", "account:peer")) << "the closed profile's keys are forgotten";
  std::error_code ec;
  std::filesystem::remove_all(dir_, ec);
  const std::filesystem::path new_dir = dir_.string() + "-new";
  ASSERT_TRUE(Open(new_dir));
  EXPECT_EQ(&stack_->Hub().Relays(), &runtimes.relays);
  ASSERT_NE(runtimes.directory_shadows, nullptr);
  EXPECT_EQ(&stack_->Hub().DirectoryShadows(), runtimes.directory_shadows.get());
  EXPECT_TRUE(HasFamily(runtimes.system_controls, "call"));
  stack_->CloseProfile();
  std::filesystem::remove_all(new_dir, ec);
}

} // namespace
} // namespace pbr
