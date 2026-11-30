#include "feature/product/ProductMesh.h"

#include "common/Utilities.h"
#include "common/runtime/AppRuntime.h"
#include "foundation/crypto/CryptoConstants.h"
#include "feature/product/ProductOwners.h"
#include "mesh/l4/circuit/serve/CircuitRelayServer.h"
#include "mesh/l4/media_relay/serve/MediaRelayServer.h"
#include "lib/people/MeshHopPolicy.h"
#include "mesh/types/RelayScope.h"

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <gtest/gtest.h>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {
namespace {

ByteVector TestDek() {
  ByteVector dek(kDataEncryptionKeySize);
  for (size_t i = 0; i < dek.size(); ++i) {
    dek[i] = static_cast<uint8_t>(0x5a + i);
  }
  return dek;
}

// The app's mesh is built for the profile's role (capability-repos P1, messaging -> node): a client
// serves nothing inbound; a node serves what its capabilities say, and follows them when they change.
class ProductMeshTest : public ::testing::Test {
protected:
  void SetUp() override {
    AppRuntime::Initialize(ProductRuntimeConfig());
    dir_ = std::filesystem::temp_directory_path() / ("pp_browser_product_mesh_" + util::GenerateUuid());
    identity_ = std::make_unique<IdentityStore>(dir_.string(), "test");
    ASSERT_TRUE(identity_->SetDek(TestDek()));
    ASSERT_TRUE(identity_->LoadOrCreate());
  }
  void TearDown() override {
    mesh_.Stop();
    mesh_.Release();
    identity_.reset();
    AppRuntime::Shutdown();
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }

  /** Starts the mesh on an ephemeral UDP port with no seeds: `node` with a circuit relay, no media relay. */
  mesh::MeshHost* Start(bool node) {
    ProductMesh::StartRequest request;
    request.mesh.mesh_enabled = true;
    request.mesh.amp_udp_port = 0;
    request.mesh.node_enabled = node;
    request.mesh.capabilities.circuit_relay = true;
    request.mesh.capabilities.media_relay = false;
    request.identity = identity_.get();
    auto started = mesh_.Start(std::move(request));
    EXPECT_TRUE(started) << (started ? "" : started.error().message);
    return started ? *started : nullptr;
  }

  std::filesystem::path dir_;
  std::unique_ptr<IdentityStore> identity_;
  ProductMesh mesh_;
};

TEST_F(ProductMeshTest, AClientServesNothingInbound) {
  mesh::MeshHost* mesh = Start(false);
  ASSERT_NE(mesh, nullptr);
  ASSERT_NE(mesh->Amp(), nullptr);
  if (auto* circuit = mesh->AmpCircuitServer()) {
    EXPECT_FALSE(circuit->ServeInbound());
  }
  MeshConfig config;
  config.node_enabled = false;
  config.capabilities.circuit_relay = true;
  mesh_.ApplyServing(config);
  if (auto* circuit = mesh->AmpCircuitServer()) {
    EXPECT_FALSE(circuit->ServeInbound()) << "a client serves nothing, whatever its capabilities say";
  }
}

TEST_F(ProductMeshTest, ANodeServesWhatItsCapabilitiesSay) {
  mesh::MeshHost* mesh = Start(true);
  ASSERT_NE(mesh, nullptr);
  ASSERT_NE(mesh->AmpCircuitServer(), nullptr) << "a node with a circuit relay hosts it";
  MeshConfig config;
  config.node_enabled = true;
  config.capabilities.circuit_relay = true;
  mesh_.ApplyServing(config);
  EXPECT_TRUE(mesh->AmpCircuitServer()->ServeInbound());

  config.capabilities.circuit_relay = false;
  mesh_.ApplyServing(config);
  EXPECT_FALSE(mesh->AmpCircuitServer()->ServeInbound()) << "the capability turned off: no new circuits";
}

// K015 (#577): the relays the last run's circuits used are read at the mesh's start, from the profile, and the hop
// policy hands them to the park from its first push — those it may still park on.
TEST_F(ProductMeshTest, TheLastRunsGoodRelaysReachTheParkFromTheStart) {
  constexpr const char* kSeed = "12D3KooWLastGoodSeed";
  {
    LastGoodRelayStore last_run(MeshLastGoodRelaysPath(dir_.string()));
    last_run.Note("12D3KooWNoLongerListed");
    last_run.Note(kSeed);
    last_run.Save();
  }
  ProductMesh::StartRequest request;
  request.mesh.mesh_enabled = true;
  request.mesh.amp_udp_port = 0;
  request.identity = identity_.get();
  request.profile_data_dir = dir_.string();
  auto started = mesh_.Start(std::move(request));
  ASSERT_TRUE(started) << started.error().message;
  EXPECT_EQ(mesh_.LastGoodRelays(), (std::vector<std::string>{kSeed, "12D3KooWNoLongerListed"}));

  MeshConfig cfg;
  cfg.bootstrap_peers = {std::string("/ip4/203.0.113.1/udp/443/adp/2/p2p/") + kSeed};
  MeshConnectivityWiringInputs inputs;
  inputs.mesh = [mesh = *started]() { return mesh; };
  inputs.mesh_config = [cfg]() { return std::make_shared<const MeshConfig>(cfg); };
  mesh_.SetMeshInputs(inputs);
  mesh_.WireMeshObjects(); // pushes the policy on this thread, before connectivity wires
  EXPECT_EQ(mesh_.Connectivity().HopPolicy()->last_good_relays, std::vector<std::string>{kSeed});
  mesh_.BeginMeshStop();
  mesh_.ClearMeshObjects();
}

TEST_F(ProductMeshTest, AFailedStartIsKeptAsTheLastErrorAndTheNextStartClearsIt) {
  ProductMesh::StartRequest none; // no identity
  EXPECT_FALSE(mesh_.Start(std::move(none)));
  EXPECT_EQ(mesh_.LastError(), "no identity for the mesh") << "for Network settings (the hub forwards it)";
  ASSERT_NE(Start(false), nullptr);
  EXPECT_EQ(mesh_.LastError(), "");
}

// nf / N014: what the relays admit, from the role, the reachability and our contacts.
TEST(ProductMeshAdmissionTest, AClientServesItsScopeOnlyAndAPhoneInACallRelaysForItsContactsOnTheLink) {
  const std::unordered_set<std::string> contacts{"QmFriend"};
  const MeshAdmission client = ComputeMeshAdmission(mesh::ReachabilityStatus::Reachable, false, true, false, contacts);
  EXPECT_EQ(client.circuit.serve_scope_mask, ProviderServeScopeMask(mesh::MeshReachabilityClass::Reachable, false));
  EXPECT_FALSE(client.media_relay.prefer_contacts_only);
  EXPECT_EQ(client.media_relay.contact_peer_ids, contacts);

  const MeshAdmission phone = ComputeMeshAdmission(mesh::ReachabilityStatus::Unknown, false, true, true, contacts);
  EXPECT_TRUE(phone.media_relay.prefer_contacts_only) << "a call on a phone: its contacts only";
  EXPECT_EQ(phone.media_relay.serve_scope_mask, mesh::kRelayScopeLinkSiteSocial);
  EXPECT_EQ(phone.circuit.contact_peer_ids, contacts);
}

TEST(ProductMeshAdmissionTest, ANodeServesThePublicUnlessItPrefersItsContactsOrCannotBeReached) {
  const auto public_bit = static_cast<mesh::RelayScopeMask>(mesh::RelayScope::Public);
  const MeshAdmission open = ComputeMeshAdmission(mesh::ReachabilityStatus::Reachable, true, true, false, {});
  EXPECT_NE(open.circuit.serve_scope_mask & public_bit, 0u) << "no contacts to prefer: strangers too";
  EXPECT_FALSE(open.media_relay.prefer_contacts_only);

  const MeshAdmission prefers =
      ComputeMeshAdmission(mesh::ReachabilityStatus::Reachable, true, true, false, {"QmFriend"});
  EXPECT_EQ(prefers.circuit.serve_scope_mask & public_bit, 0u);
  EXPECT_TRUE(prefers.media_relay.prefer_contacts_only);

  const MeshAdmission outbound = ComputeMeshAdmission(mesh::ReachabilityStatus::OutboundOnly, true, false, false, {});
  EXPECT_EQ(outbound.circuit.serve_scope_mask & public_bit, 0u) << "an outbound-only Node limits strangers";
  EXPECT_TRUE(outbound.media_relay.prefer_contacts_only);
}

TEST(ProductMeshAdmissionTest, ANodeIsReachableByEveryoneAndAPhoneNeverIsANode) {
  MeshConfig mesh;
  mesh.node_enabled = true;
  mesh.direct_connections = mesh::DirectAudience::Friendly;
  EXPECT_EQ(EffectiveDirectAudience(mesh, false), mesh::DirectAudience::Everyone) << "P004";
  EXPECT_EQ(EffectiveDirectAudience(mesh, true), mesh::DirectAudience::Friendly) << "N001: a phone is a client";
  mesh.node_enabled = false;
  EXPECT_EQ(EffectiveDirectAudience(mesh, false), mesh::DirectAudience::Friendly);
}

// The relay memory lives in the profile, like the directory nodes: one backend's relays never lead another's park.
TEST(ProductMeshPathTest, LastGoodRelaysFileIsPerProfile) {
  const std::filesystem::path a = MeshLastGoodRelaysPath("data/profiles/prod");
  EXPECT_EQ(a.filename(), "mesh_last_good_relays.json");
  EXPECT_EQ(a.parent_path(), std::filesystem::path("data/profiles/prod"));
}

// The app's reachability callback is set and cleared on UI (the hub's Shutdown clears it) while the coordinator's tick
// may run it (a Node's banner, TickReachabilityUx): a callback cleared never runs after the clear returns.
TEST_F(ProductMeshTest, AReachabilityCallbackClearedNeverRunsAfterTheClearReturns) {
  std::mutex mu;
  std::condition_variable cv;
  bool entered = false;
  bool release = false;
  std::vector<std::string> order; // mu
  std::atomic<int> calls{0};
  mesh_.SetOnReachabilityUpdated([&] {
    ++calls;
    std::unique_lock lock(mu);
    entered = true;
    cv.notify_all();
    cv.wait(lock, [&] { return release; });
    order.push_back("call_ended");
  });
  std::thread tick([&] { mesh_.ReachabilityUpdated(); }); // the coordinator's tick
  {
    std::unique_lock lock(mu);
    cv.wait(lock, [&] { return entered; });
  }
  std::thread ui([&] {
    mesh_.SetOnReachabilityUpdated(nullptr); // the hub's Shutdown
    std::lock_guard lock(mu);
    order.push_back("cleared");
  });
  {
    std::lock_guard lock(mu);
    release = true;
  }
  cv.notify_all();
  tick.join();
  ui.join();
  EXPECT_EQ(order, (std::vector<std::string>{"call_ended", "cleared"})) << "the clear waits for the call it races";
  mesh_.ReachabilityUpdated();
  EXPECT_EQ(calls.load(), 1);
}

// The same from two threads many times over: no torn callback (a data race on it before; a sanitizer build says so).
TEST_F(ProductMeshTest, AReachabilityCallbackSetAndClearedWhileTheTickRunsItIsSafe) {
  std::atomic<int> calls{0};
  std::atomic<bool> done{false};
  std::thread tick([&] {
    while (!done.load()) {
      mesh_.ReachabilityUpdated();
    }
  });
  for (int i = 0; i < 20000; ++i) {
    mesh_.SetOnReachabilityUpdated([&calls, payload = std::make_shared<std::string>(64, 'x')] {
      calls.fetch_add(static_cast<int>(payload->size() / 64));
    });
    mesh_.SetOnReachabilityUpdated(nullptr);
  }
  done = true;
  tick.join();
  const int seen = calls.load();
  mesh_.ReachabilityUpdated();
  EXPECT_EQ(calls.load(), seen) << "cleared: no call after";
}

TEST_F(ProductMeshTest, OneMeshAtATimeAndAStopFreesItForTheNext) {
  ASSERT_NE(Start(false), nullptr);
  ProductMesh::StartRequest again;
  again.identity = identity_.get();
  EXPECT_FALSE(mesh_.Start(std::move(again))) << "the running mesh is the hub's until it gives it back";

  mesh_.Stop();
  mesh_.Release();
  EXPECT_NE(Start(false), nullptr);
}

} // namespace
} // namespace pbr

namespace pbr {

// The last-good directory nodes of one backend must never seed another's: the file lives in the profile.
TEST(ProductMeshPathTest, DirectoryNodesFileIsPerProfile) {
  const std::filesystem::path a = MeshDirectoryNodesPath("data/profiles/prod");
  const std::filesystem::path b = MeshDirectoryNodesPath("data/profiles/qa");
  EXPECT_EQ(a.filename(), "mesh_directory_nodes.json");
  EXPECT_EQ(a.parent_path(), std::filesystem::path("data/profiles/prod"));
  EXPECT_NE(a, b);
}

} // namespace pbr
