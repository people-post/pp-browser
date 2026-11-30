#include "feature/product/ProductStack.h"

#include "common/Diag.h"
#include "common/Utilities.h"
#include "common/runtime/AppRuntime.h"
#include "common/tests/TeardownLikeTheApp.h"
#include "feature/product/ProductOwners.h"
#include "feature/product/SessionParticipant.h"
#include "foundation/runtime/AppLifecycle.h"
#include "foundation/crypto/ProfileSecretsEngine.h"
#include "foundation/platform/PlatformOpenFile.h"
#include "lib/messaging/AttachmentPlatform.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <gtest/gtest.h>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {
namespace {

/** The participants' points, in the order they ran. Locked: the bring-up's points run on a worker. */
struct PointLog {
  std::vector<std::string> Take() {
    std::lock_guard lock(mu);
    return std::exchange(points, {});
  }
  std::mutex mu;
  std::vector<std::string> points;
};

/**
 * A participant registered after calls and broadcast: logs the session's mesh points it is run at, tagged with its
 * name. Network reports (the real OS monitor's too, on its thread) are kept apart.
 */
class MeshRecorder : public SessionParticipant {
public:
  MeshRecorder(std::string name, PointLog& log) : name_(std::move(name)), log_(log) {}

  void OnMeshMediaDetach() override { Note("detach"); }
  void OnMeshServicesStarted() override { Note("services"); }
  void OnMeshMediaRebound() override { Note("rebound"); }
  void OnMeshStopping(const std::function<void()>&) override { Note("mesh_stopping"); }
  void OnMeshStopped() override { Note("mesh_stopped"); }
  void OnShutdownRequested() override { Note("abort"); }
  void OnLocalNetworkChanged(const NetworkChange&, const mesh::LocalNetworkChange* local) override {
    std::lock_guard lock(mu_);
    network_.push_back(local ? (local->attachment_changed ? "moved" : "same") : "baseline");
  }
  bool WantsEphemeralListen() const override { return wants_listen.load(); }

  std::vector<std::string> TakeNetwork() {
    std::lock_guard lock(mu_);
    return std::exchange(network_, {});
  }

  std::atomic<bool> wants_listen{false};

private:
  void Note(const std::string& point) {
    std::lock_guard lock(log_.mu);
    log_.points.push_back(name_ + ":" + point);
  }

  std::string name_;
  PointLog& log_;
  std::mutex mu_;
  std::vector<std::string> network_;
};

/** Diag lines (the mesh's io lane writes them). It stays on the process-wide channel after the test: it only keeps. */
struct DiagLines : logging::Handler {
  void emit(logging::Level, const std::string&, const std::string& message) override {
    std::lock_guard lock(mu);
    lines.push_back(message);
  }
  bool Has(const std::string& text) {
    std::lock_guard lock(mu);
    return std::any_of(lines.begin(), lines.end(),
                       [&](const std::string& line) { return line.find(text) != std::string::npos; });
  }
  std::mutex mu;
  std::vector<std::string> lines;
};

Contact ContactWithDevice(const std::string& peer_id) {
  Contact contact;
  contact.local.display_name = "a contact";
  contact.remote.ids = {{mesh::ContactIdKind::PeerId, peer_id, true}};
  SyncContactMirrors(contact);
  return contact;
}

// The session's mesh part (capability-repos CR018, CR029 move 2a step 2a-4): the session brings the mesh up and down
// at the points messaging reports, and decides on it with the data it holds.
class ProductStackMeshTest : public ::testing::Test {
protected:
  void SetUp() override {
    AppRuntime::Initialize(ProductRuntimeConfig());
    dir_ = std::filesystem::temp_directory_path() / ("pp_browser_product_stack_mesh_" + util::GenerateUuid());
    std::filesystem::create_directories(dir_);
    stack_ = std::make_unique<ProductStack>();
    stack_->Mesh().SetLanDiscoveryAllowed(false); // no multicast in a test: the LAN's start is held
  }
  void TearDown() override {
    test::FreeLikeTheApp(stack_);
    SetAttachmentPlatform({});
    SetPlatformOpenFileSoundHooks({}, {});
    if (secrets_.IsInitialized()) {
      secrets_.Shutdown();
    }
    AppRuntime::Shutdown();
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }

  /**
   * A desktop client on an ephemeral UDP port whose only seed is a dead loopback port: the whole sequence runs and
   * nothing leaves the machine (an empty seed list would take the org's defaults).
   */
  static HubSettings Settings() {
    HubSettings settings;
    settings.mesh.mesh_enabled = true;
    settings.mesh.amp_udp_port = 0;
    settings.mesh.bootstrap_peers = {"/ip4/127.0.0.1/udp/9/adp/2/p2p/12D3KooWNoSeedHere"};
    settings.mesh.node_enabled = false;
    settings.mesh.direct_connections = mesh::DirectAudience::Contacts;
    return settings;
  }

  /** The profile opened and its vault unlocked (a new vault: its key goes to the profile's stores). */
  void OpenUnlocked(const HubSettings& settings = Settings()) {
    if (!secrets_.IsInitialized()) {
      ASSERT_TRUE(secrets_.Initialize(dir_.string()));
      stack_->Hub().BindSecrets(secrets_);
    }
    ASSERT_TRUE(stack_->OpenProfile(settings, dir_.string()));
    if (!secrets_.IsUnlocked()) {
      ASSERT_TRUE(secrets_.Unlock(SecretText("1234")));
    }
  }

  /** Runs the workers and the UI until `done`, within the budget. */
  static bool RunUntil(const std::function<bool()>& done,
                       const std::chrono::milliseconds budget = std::chrono::milliseconds(10000)) {
    const auto deadline = std::chrono::steady_clock::now() + budget;
    while (true) {
      AppRuntime::DrainWorkersThenUI();
      AppRuntime::RunUITasks();
      if (done()) {
        return true;
      }
      if (std::chrono::steady_clock::now() >= deadline) {
        return false;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }

  bool Allows(const std::string& peer_key) { return stack_->Mesh().AddressDisclosure().AllowsDirect(peer_key); }

  std::filesystem::path dir_;
  // What the stack's participants and messaging borrow outlives it (it is freed in TearDown, before these go).
  PointLog log_;
  MeshRecorder first_{"a", log_};
  MeshRecorder second_{"b", log_};
  ProfileSecretsEngine secrets_;
  std::unique_ptr<ProductStack> stack_;
};

// Who may learn our address is the session's to decide (the profile's contacts, the role); the mesh publishes it.
TEST_F(ProductStackMeshTest, WhoMayLearnOurAddressFollowsTheContactsAndTheRole) {
  OpenUnlocked();
  EXPECT_FALSE(Allows("QmFriend")) << "no contact yet";
  ASSERT_TRUE(stack_->Profile()->contacts->Upsert(ContactWithDevice("QmFriend")));
  ASSERT_TRUE(RunUntil([&] { return Allows("QmFriend"); })) << "a contact added is published again (posted to UI)";
  EXPECT_FALSE(Allows("QmStranger"));

  ConversationsHub::NetworkConfig node;
  node.mesh = Settings().mesh;
  node.node_enabled = true;
  node.direct_connections = mesh::DirectAudience::Contacts;
  stack_->Hub().Apply(node);
  EXPECT_TRUE(Allows("QmStranger")) << "a Node is reachable by role: everyone (P004)";
  EXPECT_TRUE(stack_->Mesh().MeshConfigSnapshot()->node_enabled) << "the slice is published again";

  node.node_enabled = false;
  node.direct_connections = mesh::DirectAudience::Nobody;
  stack_->Hub().Apply(node);
  EXPECT_FALSE(Allows("QmFriend")) << "the setting narrowed it";
  stack_->CloseProfile();
}

TEST_F(ProductStackMeshTest, APhoneIsNeverReachableByRole) {
  stack_->Hub().SetHost({.mobile = true, .desktop = false});
  HubSettings settings = Settings();
  settings.mesh.node_enabled = true; // ignored on a phone (N001)
  OpenUnlocked(settings);
  EXPECT_FALSE(Allows("QmStranger"));
  EXPECT_FALSE(stack_->Mesh().MeshConfigSnapshot()->node_enabled) << "published as it applies on the device";
  stack_->CloseProfile();
}

// The phone's link-scope listen (and its media relay for contacts) is a participant's want: a call.
TEST_F(ProductStackMeshTest, TheEphemeralListenIsAPhonesWhileAParticipantWantsIt) {
  stack_->AddParticipant(first_);
  stack_->AddParticipant(second_);
  second_.wants_listen = true;
  EXPECT_FALSE(stack_->MeshPart().WantsEphemeralListen()) << "a desktop listens anyway";
  stack_->Hub().SetHost({.mobile = true, .desktop = false});
  EXPECT_TRUE(stack_->MeshPart().WantsEphemeralListen());
  second_.wants_listen = false;
  EXPECT_FALSE(stack_->MeshPart().WantsEphemeralListen()) << "no participant wants it";
}

// k5: a network change reaches the mesh, then the participants with the mesh's view of it, then messaging.
TEST_F(ProductStackMeshTest, ANetworkChangeReachesTheParticipantsWithTheMeshsView) {
  stack_->AddParticipant(first_);
  ASSERT_TRUE(stack_->OpenProfile(Settings(), dir_.string()));
  NetworkChange baseline;
  baseline.current.online = true;
  stack_->Hub().OnLocalNetworkChanged(baseline);
  NetworkChange moved;
  moved.generation = 1;
  moved.previous.online = true;
  moved.previous.fingerprint = "wifi";
  moved.current.online = true;
  moved.current.fingerprint = "cellular";
  stack_->Hub().OnLocalNetworkChanged(moved);
  NetworkChange same = moved;
  same.generation = 2;
  same.previous.fingerprint = "cellular";
  stack_->Hub().OnLocalNetworkChanged(same);
  EXPECT_EQ(first_.TakeNetwork(), (std::vector<std::string>{"baseline", "moved", "same"}));
  EXPECT_EQ(stack_->Hub().NetworkOnline(), 1) << "messaging's part (the status line) follows";
  stack_->CloseProfile();
}

// The session brings the mesh up once messaging is ready and stops it where messaging goes, in the order the hub ran
// it; across the app's reset (stop asked, quiesce, close, reopen) the same session does it again on the new profile.
// #416: the app's return to the foreground checks the mesh's UDP socket (iOS may leave it dead across a suspend). The
// session's mesh part does it, where messaging hears the foreground (CR018: the mesh's glue is the mesh owner's).
TEST_F(ProductStackMeshTest, TheReturnToTheForegroundChecksTheMeshsUdpSocket) {
  auto diag = std::make_shared<DiagLines>();
  DiagLog().addHandler(diag);
  OpenUnlocked();
  auto ready = stack_->Hub().EnsureMessagingReady();
  ASSERT_TRUE(ready) << ready.error().message;
  ASSERT_TRUE(RunUntil([&] { return stack_->Hub().IsMeshReady(); }));
  EXPECT_FALSE(diag->Has("event=mesh.udp_socket reason=foreground"));

  AppLifecycle::OnWillEnterBackground();
  AppLifecycle::OnDidEnterForeground(); // the listeners run on the next UI turn
  EXPECT_TRUE(RunUntil([&] { return diag->Has("event=mesh.udp_socket reason=foreground"); }))
      << "the check is reported from the mesh's io lane";
  EXPECT_TRUE(AppLifecycle::IsForeground());
}

TEST_F(ProductStackMeshTest, TheSessionBringsTheMeshUpAndStopsItInOrderAcrossAReset) {
  stack_->AddParticipant(first_);
  stack_->AddParticipant(second_);
  for (int run = 0; run < 2; ++run) {
    SCOPED_TRACE("run " + std::to_string(run));
    OpenUnlocked();
    EXPECT_EQ(stack_->Mesh().Host(), nullptr) << "no mesh before messaging is ready";
    auto ready = stack_->Hub().EnsureMessagingReady();
    ASSERT_TRUE(ready) << ready.error().message;
    ASSERT_TRUE(RunUntil([&] { return stack_->Hub().IsMeshReady(); })) << "the bring-up worker, then the attach on UI";
    ASSERT_NE(stack_->Mesh().Host(), nullptr);
    EXPECT_EQ(stack_->Hub().Mesh(), stack_->Mesh().Host()) << "messaging reads the session's mesh";
    // Up: a start first stops what ran (a restart; none here, its points still come), then the media objects' detach
    // in reverse and the services in registration order.
    EXPECT_EQ(log_.Take(),
              (std::vector<std::string>{"b:mesh_stopping", "a:mesh_stopping", "b:mesh_stopped", "a:mesh_stopped",
                                        "b:detach", "a:detach", "a:services", "b:services"}));
    ASSERT_TRUE(stack_->Hub().EnsureMessagingReady()) << "again: nothing more is brought up";
    ASSERT_TRUE(RunUntil([] { return true; }));
    EXPECT_TRUE(log_.Take().empty());

    // The app's reset (THREADING.md § Teardown quiesce): stop asked, the quiesce, then the profile closes.
    stack_->RequestShutdown();
    EXPECT_EQ(log_.Take(), (std::vector<std::string>{"b:abort", "a:abort"}));
    ASSERT_TRUE(AppRuntime::QuiesceForTeardown(std::chrono::seconds(10)));
    stack_->CloseProfile();
    // Down, in reverse at each point: they let go, the host stops, they free what used it.
    EXPECT_EQ(log_.Take(),
              (std::vector<std::string>{"b:mesh_stopping", "a:mesh_stopping", "b:mesh_stopped", "a:mesh_stopped"}));
    EXPECT_EQ(stack_->Mesh().Host(), nullptr) << "the host is freed with the profile's close";
    EXPECT_FALSE(stack_->Hub().IsMeshReady());
    AppRuntime::ReopenAfterTeardown();
  }
}

} // namespace
} // namespace pbr
