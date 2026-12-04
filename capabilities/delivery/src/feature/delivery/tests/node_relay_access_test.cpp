// Our node relays at work (node-relay NR4 step 5): while the mesh is attached each relay of the list has its clients
// over Amp — an inbox to poll and a registration to keep, keyed by NodeRelayKey, never the preferred relay's — and
// they go with the mesh.

#include "feature/delivery/NodeRelayAccess.h"

#include "core/error/AppError.h"
#include "mesh/l4/shared/InboundReply.h"
#include "mesh/testing/mesh_test_harness.h"
#include "amp/L3/ChannelPolicy.h"
#include "amp/L3/ChannelSession.h"
#include "core/net/testing/FakeRelaySigner.h"

#include <gtest/gtest.h>
#include <sodium.h>

#include <filesystem>
#include <mutex>
#include <vector>
#include <random>
#include <string>

#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {
namespace {

namespace fs = std::filesystem;

RelayId IdOf(const uint8_t fill) {
  return RelayId::FromRaw(ByteVector(kRelayIdBytes, fill)).value();
}

class NodeRelayAccessTest : public ::testing::Test {
protected:
  void SetUp() override {
    ASSERT_GE(sodium_init(), 0);
    auto created = mesh::test::AmpMeshHarness::Create();
    ASSERT_TRUE(static_cast<bool>(created));
    mesh_ = std::move(*created);
    fs::remove_all(dir_);
    {
      OurNodeRelaysStore seed(dir_.string());
      seed.Load();
      OurNodeRelaysList list;
      list.relays.push_back(OurNodeRelay{.relay_id = IdOf(0x21),
                                         .peer_id = mesh_->peer_id_b,
                                         .addrs = {mesh_->ma_b},
                                         .owner = "account:me",
                                         .certificate_b64 = "Y2VydA=="});
      ASSERT_TRUE(seed.Replace(list));
    }
    NodeRelayAccess::Ports ports;
    ports.account_id = [] { return std::string("account:me"); };
    access_.Open(dir_.string(), std::move(ports));
  }
  void TearDown() override {
    access_.Close();
    mesh_.reset();
    fs::remove_all(dir_);
  }

  mesh::MeshIoContext Io() {
    return mesh::MeshIoContext{.io_pump = [this] { mesh_->PumpBoth(); },
                               .post_worker = {},
                               .post_io = mesh_->MakePostIoA(),
                               .post_after = mesh_->MakePostAfterA()};
  }

  std::unique_ptr<mesh::test::AmpMeshHarness> mesh_;
  fs::path dir_ = fs::temp_directory_path() / ("node_relay_access_" + std::to_string(std::random_device{}()));
  NodeRelayAccess access_;
};

TEST_F(NodeRelayAccessTest, WhileTheMeshIsAttachedEachRelayHasAnInboxAndARegistration) {
  EXPECT_TRUE(access_.Inboxes().empty()) << "no mesh: no client";
  access_.AttachMesh(&mesh_->chat_a(), Io());
  const std::string key = NodeRelayKey(IdOf(0x21));
  const auto inboxes = access_.Inboxes();
  ASSERT_EQ(inboxes.size(), 1u);
  EXPECT_EQ(inboxes[0].origin, key);
  ASSERT_NE(inboxes[0].client, nullptr);
  const auto registrations = access_.Registrations();
  ASSERT_EQ(registrations.size(), 1u);
  EXPECT_EQ(registrations[0].origin, key);
  ASSERT_NE(registrations[0].client, nullptr);
  EXPECT_FALSE(registrations[0].client->TakesBriefLlmKey()) << "the LLM token is the org relay's";
  EXPECT_EQ(access_.CardEntries().size(), 1u);
  EXPECT_EQ(access_.OwnedBy("account:me"), std::vector<RelayId>{IdOf(0x21)});

  access_.Rebuild();
  EXPECT_EQ(access_.Inboxes()[0].client, inboxes[0].client) << "a relay still listed keeps its clients";
}

TEST_F(NodeRelayAccessTest, TheClientsGoWithTheMeshAndOneStillHeldReachesNoLink) {
  access_.AttachMesh(&mesh_->chat_a(), Io());
  // Held past the detach, as a registration in flight would hold it (register_start: unsigned, straight to the relay).
  const std::shared_ptr<IRegistrationClient> held = access_.Registrations().at(0).client;
  access_.DetachMesh();
  EXPECT_TRUE(access_.Inboxes().empty());
  EXPECT_TRUE(access_.Registrations().empty());
  const auto started = held->StartRegistration("pk", "Ann", "kem");
  ASSERT_FALSE(started);
  EXPECT_EQ(AppError::CategoryOf(started.error()), ErrorCategory::Network);
  EXPECT_EQ(static_cast<Err::Network>(started.error().code), Err::Network::Unreachable) << started.error().message;
}

TEST_F(NodeRelayAccessTest, AnAmpClientIsOursOrOneThatCanBeProven) {
  const AmpRelay ours{.relay_id = IdOf(0x21)};
  const AmpRelay theirs{.relay_id = IdOf(0x31), .hints = {"/ip4/10.0.0.9/udp/443/adp/2/p2p/QmTheirs"}};
  EXPECT_EQ(access_.AmpClient(theirs, {}), nullptr) << "no mesh: nothing reached";
  access_.AttachMesh(&mesh_->chat_a(), Io());
  EXPECT_EQ(access_.AmpClient(ours, {}), access_.Inboxes().at(0).client) << "ours: its own mailbox client";
  EXPECT_EQ(access_.AmpClient(AmpRelay{.relay_id = IdOf(0x32), .hints = {"/ip4/10.0.0.9/udp/443/adp/2"}}, {}), nullptr)
      << "no PeerId in its hints: nothing to dial";
}

/** B answers each relay call 200 and records it: what a call carried to the relay. */
void ServeRelay(mesh::test::AmpMeshHarness& mesh, std::mutex& mu, std::vector<Object>& calls) {
  mesh.chat_b().SetProtocolHandler(
      kRpcRelayProtocolId, [&mesh, &mu, &calls](pp::amp::LinkHandle link, const std::string&, const uint32_t channel) {
        auto holder = std::make_shared<std::shared_ptr<pp::amp::ChannelSession>>();
        *holder = mesh.chat_b().BindChannelOnLink(
            link, channel, mesh::InboundReplyPolicy(pp::amp::ControlJsonChannelPolicy()),
            [&mesh, &mu, &calls, holder](Roe<std::vector<uint8_t>> frame) {
              if (!frame || !*holder) {
                return false;
              }
              if (auto call = TryParseObject(std::string(frame->begin(), frame->end()))) {
                std::lock_guard lock(mu);
                calls.push_back(*call);
              }
              const std::string ok = R"({"status":200,"body":{"challenge":"c1"}})";
              mesh::MakeInboundReply(*holder, mesh.MakePostIoB())->Send(std::vector<uint8_t>(ok.begin(), ok.end()));
              return true;
            });
      });
}

TEST_F(NodeRelayAccessTest, AFriendsRelayIsRegisteredOnWithItsOwnersInvite) {
  std::mutex mu;
  std::vector<Object> calls;
  ServeRelay(*mesh_, mu, calls);
  OurNodeRelaysList list = access_.Store()->List();
  list.relays[0].owner = "account:friend";
  list.received.push_back(ReceivedInvite{.invite = RelayInvite{.relay_id = IdOf(0x21),
                                                               .provider = "account:friend",
                                                               .invitee_account_id = "account:me",
                                                               .issued_at = 1,
                                                               .expires_at = 2,
                                                               .signature = "c2ln"},
                                         .link = NodeRelayLink{.peer_id = mesh_->peer_id_b, .relay_id = IdOf(0x21)}});
  ASSERT_TRUE(access_.Store()->Replace(list));
  access_.AttachMesh(&mesh_->chat_a(), Io());
  const auto client = access_.Registrations().at(0).client;
  (void)client->FinishRegistration(
      "c1", "pk", "Me", SignedRelayCommand{.sign_version = 4, .audience = mesh_->peer_id_b, .signature = "s"}, "kem");
  std::lock_guard lock(mu);
  ASSERT_EQ(calls.size(), 1u);
  EXPECT_EQ(calls[0].getString("op").value_or(""), "register");
  const Object* invite = calls[0].getObject("body") ? calls[0].getObject("body")->getObject("invite") : nullptr;
  ASSERT_NE(invite, nullptr) << "the owner's invite admits us";
  EXPECT_EQ(invite->getString("provider").value_or(""), "account:friend");
}

TEST_F(NodeRelayAccessTest, ARevokeIsTheOwnersSignedCallToItsRelay) {
  std::mutex mu;
  std::vector<Object> calls;
  ServeRelay(*mesh_, mu, calls);
  access_.SetSigner(test::FakeRelaySigner());
  access_.AttachMesh(&mesh_->chat_a(), Io());
  OurNodeRelaysList list = access_.Store()->List();
  list.relays[0].peer_id = mesh_->peer_id_b;
  list.relays[0].invites.push_back(IssuedInvite{.invitee_account_id = "account:bob", .issued_at = 1, .expires_at = 2});
  ASSERT_TRUE(access_.Store()->Replace(list));
  bool told = false;
  access_.SetInvitePorts({.send = [&told](const std::string&, const ThreadMessage&) -> Roe<void> {
                            told = true;
                            return {};
                          },
                          .invitable = [](const std::string&) { return true; }});
  ASSERT_TRUE(access_.Invites()->Revoke("account:bob", true));
  {
    std::lock_guard lock(mu);
    ASSERT_EQ(calls.size(), 1u);
    EXPECT_EQ(calls[0].getString("op").value_or(""), "invite-revoke");
    const Object* body = calls[0].getObject("body");
    ASSERT_NE(body, nullptr);
    EXPECT_EQ(body->getString("account_id").value_or(""), "account:me");
    EXPECT_EQ(body->getString("invitee_account_id").value_or(""), "account:bob");
    EXPECT_EQ(body->getIf<int64_t>("delete_mail").value_or(0), 1);
    EXPECT_FALSE(body->getString("signature").value_or("").empty()) << "signed by us";
  }
  EXPECT_TRUE(told) << "then the invitee";
  EXPECT_TRUE(access_.Store()->List().relays[0].invites.empty());
}

TEST_F(NodeRelayAccessTest, ARegistrationIsKeptForItsRelayOnly) {
  access_.AttachMesh(&mesh_->chat_a(), Io());
  const std::string key = NodeRelayKey(IdOf(0x21));
  access_.Record(key, RelayRegistrationRecord{
                          .state = RelayRegistrationRecord::State::Registered, .registration_id = "r1", .at_ms = 5});
  access_.Record("https://relay.example.org/api/relay", RelayRegistrationRecord{.at_ms = 6});
  EXPECT_EQ(access_.Store()->List().relays[0].registration.registration_id, "r1");
  EXPECT_EQ(access_.Registrations()[0].last.registration_id, "r1") << "what it answered rides the next SetRelays";
}

} // namespace
} // namespace pbr
