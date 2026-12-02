#include "domain/delivery/AmpRelayTransport.h"

#include "lib/delivery/AmpRelayIdentity.h"
#include "lib/delivery/RelayMailboxClient.h"

#include "lib/net/RelayIdentity.h"
#include "lib/net/certificate/RelayCertificate.h"

#include "foundation/crypto/CryptoUtil.h"
#include "foundation/crypto/MlDsa.h"
#include "foundation/crypto/TypedBlob.h"
#include "foundation/error/AppError.h"
#include "lib/net/testing/FakeRelaySigner.h"
#include "lib/people/CardKeys.h"
#include "mesh/l4/shared/InboundReply.h"
#include "mesh/testing/mesh_test_harness.h"
#include "amp/L3/ChannelPolicy.h"
#include "amp/L3/ChannelSession.h"
#include "crypto/PeerId.h"

#include <gtest/gtest.h>
#include <sodium.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "common/ValueJson.h"
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {
namespace {

// The relay protocol over Amp (pp-specs contracts/relay/AMP.md; node-relay NR002, NR4 step 3): one channel per call,
// `{op, body}` out and `{status, code?, body}` back, and a node relay's identity checked before anything is signed.

constexpr int64_t kNow = 1'800'000'000'000;

// --- The answer frame and the hints. ---

TEST(AmpRelayAnswerTest, TheCodeGoesIntoTheBodyAsOverHttps) {
  const auto answer = ReadRelayAmpAnswer(R"({"status":404,"code":"recipient_not_registered","body":{"error":"x"}})");
  ASSERT_TRUE(answer);
  EXPECT_EQ(answer->status, 404);
  EXPECT_EQ(RelayRefusalCode(answer->body), "recipient_not_registered");
  const auto ok = ReadRelayAmpAnswer(R"({"status":200,"body":{"next_cursor":"c1"}})");
  ASSERT_TRUE(ok);
  EXPECT_EQ(TryParseObject(ok->body)->getString("next_cursor").value_or(""), "c1");
  EXPECT_TRUE(ReadRelayAmpAnswer(R"({"status":200})")) << "no body: an empty one";
}

TEST(AmpRelayAnswerTest, AFrameThatIsNotAnAnswerIsRefused) {
  EXPECT_FALSE(ReadRelayAmpAnswer(R"({"op":"ping"})"));
  EXPECT_FALSE(ReadRelayAmpAnswer("not json"));
  EXPECT_FALSE(ReadRelayAmpAnswer(R"({"status":"200"})"));
}

TEST(AmpRelayTransportHintsTest, EachHintEndsInTheRelaysPeerIdAndOthersAreDropped) {
  auto mesh = mesh::test::AmpMeshHarness::Create();
  ASSERT_TRUE(static_cast<bool>(mesh));
  const AmpRelayTransport transport(
      (*mesh)->chat_a(), "12D3KooRelay",
      {"/ip4/10.0.0.2/udp/4001/quic-v1", "/ip4/10.0.0.3/udp/4001/quic-v1/p2p/12D3KooRelay",
       "/ip4/10.0.0.4/udp/4001/quic-v1/p2p/12D3KooOther"},
      {});
  EXPECT_EQ(transport.Hints(), (std::vector<std::string>{"/ip4/10.0.0.2/udp/4001/quic-v1/p2p/12D3KooRelay",
                                                         "/ip4/10.0.0.3/udp/4001/quic-v1/p2p/12D3KooRelay"}));
}

// --- Calls over a real Amp pair: B serves a scripted relay, A calls it. ---

class AmpRelayTransportTest : public ::testing::Test {
protected:
  void SetUp() override {
    ASSERT_GE(sodium_init(), 0);
    auto created = mesh::test::AmpMeshHarness::Create();
    ASSERT_TRUE(static_cast<bool>(created));
    mesh_ = std::move(*created);
    mesh_->chat_b().SetProtocolHandler(
        kRpcRelayProtocolId, [this](pp::amp::LinkHandle link, const std::string&, const uint32_t channel_id) {
          auto holder = std::make_shared<std::shared_ptr<pp::amp::ChannelSession>>();
          *holder = mesh_->chat_b().BindChannelOnLink(
              link, channel_id, mesh::InboundReplyPolicy(pp::amp::ControlJsonChannelPolicy()),
              [this, holder](Roe<std::vector<uint8_t>> frame) {
                if (!frame || !*holder) {
                  return false;
                }
                const std::string request(frame->begin(), frame->end());
                std::string answer;
                {
                  std::lock_guard lock(mu_);
                  requests_.push_back(request);
                  answer = answer_;
                }
                if (!answer.empty()) {
                  mesh::MakeInboundReply(*holder, mesh_->MakePostIoB())
                      ->Send(std::vector<uint8_t>(answer.begin(), answer.end()));
                }
                return true;
              });
        });
  }

  void TearDown() override {
    mesh_->chat_b().RemoveProtocolHandler(kRpcRelayProtocolId);
    mesh_.reset();
  }

  std::shared_ptr<AmpRelayTransport> Transport() {
    return std::make_shared<AmpRelayTransport>(mesh_->chat_a(), mesh_->peer_id_b, std::vector<std::string>{mesh_->ma_b},
                                               AmpRelayTransport::IoPump([this] { mesh_->PumpBoth(); }),
                                               mesh_->MakePostIoA(), mesh_->MakePostAfterA());
  }
  std::vector<std::string> Requests() {
    std::lock_guard lock(mu_);
    return requests_;
  }

  std::unique_ptr<mesh::test::AmpMeshHarness> mesh_;
  std::mutex mu_;
  std::vector<std::string> requests_;
  std::string answer_ = R"({"status":200,"body":{"messages":[],"next_cursor":"c9"}})";
};

TEST_F(AmpRelayTransportTest, ACallIsItsOpAndBodyAndTheFirstFrameBackIsItsAnswer) {
  const auto transport = Transport();
  Object body;
  body.set("cursor", "c0");
  const auto answer = transport->Call(relay_op::kPollInbox, body);
  ASSERT_TRUE(answer) << answer.error().message;
  EXPECT_EQ(answer->status, 200);
  EXPECT_EQ(TryParseObject(answer->body)->getString("next_cursor").value_or(""), "c9");
  const auto requests = Requests();
  ASSERT_EQ(requests.size(), 1u);
  const auto request = TryParseObject(requests[0]);
  ASSERT_TRUE(request);
  EXPECT_EQ(request->getString("op").value_or(""), "poll_inbox");
  ASSERT_NE(request->getObject("body"), nullptr);
  EXPECT_EQ(request->getObject("body")->getString("cursor").value_or(""), "c0");

  ASSERT_TRUE(transport->Call(relay_op::kAckInbox, body)) << "a second call: a channel of its own";
  EXPECT_EQ(Requests().size(), 2u);
}

TEST_F(AmpRelayTransportTest, TheMailboxClientRunsOverItAsOverHttps) {
  const auto transport = Transport();
  RelayMailboxClient client(transport);
  client.SetAuthSigner(test::FakeRelaySigner());
  struct Audience : IRelayAudience {
    explicit Audience(std::string id) : peer_id(std::move(id)) {}
    Roe<std::string> PeerId() override { return peer_id; }
    void Refused(const std::string&) override {}
    std::string peer_id;
  };
  client.SetAudience(std::make_shared<Audience>(mesh_->peer_id_b));
  const auto polled = client.PollInbox("account:me", "");
  ASSERT_TRUE(polled) << polled.error().message;
  EXPECT_EQ(polled->next_cursor, "c9");
  const auto request = TryParseObject(Requests().at(0));
  EXPECT_EQ(request->getObject("body")->getString("audience").value_or(""), mesh_->peer_id_b)
      << "signed for the PeerId dialled";

  {
    std::lock_guard lock(mu_);
    answer_ = R"({"status":403,"code":"not_registered","body":{"error":"x"}})";
  }
  const auto refused = client.PollInbox("account:me", "");
  ASSERT_FALSE(refused);
  EXPECT_TRUE(IsRelayUserNotRegistered(refused.error())) << "the code read as over HTTPS";
}

TEST_F(AmpRelayTransportTest, NoAnswerInTimeIsATimeout) {
  // The relay takes the call and says nothing. The timer is Amp's (PostAfter), on the harness's virtual clock: 300 ms
  // of it pass in a few real ones.
  answer_.clear();
  const auto transport = Transport();
  transport->SetAnswerTimeoutForTest(std::chrono::milliseconds(300));
  const auto answer = transport->Call(relay_op::kPollInbox, Object{});
  ASSERT_FALSE(answer);
  EXPECT_EQ(AppError::CategoryOf(answer.error()), ErrorCategory::Network);
  EXPECT_EQ(static_cast<Err::Network>(answer.error().code), Err::Network::Timeout) << answer.error().message;
}

TEST_F(AmpRelayTransportTest, ARequestOver256KiBNeverGoes) {
  const auto transport = Transport();
  Object body;
  body.set("blob_b64", std::string(kMaxRelayAmpMessageBytes, 'a'));
  const auto answer = transport->Call(relay_op::kSend, body);
  ASSERT_FALSE(answer);
  EXPECT_EQ(static_cast<Err::Network>(answer.error().code), Err::Network::HttpRejected);
  EXPECT_TRUE(Requests().empty());
}

// --- A node relay's identity. ---

MlDsaKeyPair KeysOf(const uint8_t seed) {
  return MlDsa::GenerateKeyPairFromSeed(ByteVector(pp::kMlDsa65SeedBytes, seed)).value();
}

std::string PeerIdOf(const uint8_t seed) {
  return pp::PeerIdFromMlDsaPublicKey(KeysOf(seed).public_key).value();
}

/** A 1-of-1 relay whose certificates are version 2 (CERTIFICATE_V2.md). */
struct AmpRelay {
  MlDsaKeyPair op = KeysOf(0x31);
  OperatorSet set = MakeOperatorSet(1, {TypedSigningPublicKey(KeysOf(0x31).public_key).value()}).value();

  std::string Certificate(const uint8_t transport_seed, const uint8_t bindings,
                          const std::vector<std::string>& origins = {}) const {
    RelayCertificateBody body{.founding = set,
                              .changes = {},
                              .sequence = 1,
                              .issued_at = kNow - 1000,
                              .expires_at = 0,
                              .origins = origins,
                              .transport_key = TypedSigningPublicKey(KeysOf(transport_seed).public_key).value(),
                              .signing_key = TypedSigningPublicKey(KeysOf(0x7E).public_key).value(),
                              .ext = {}};
    body.version = kRelayCertificateVersion2;
    body.bindings = bindings;
    return Base64Encode(SignRelayCertificate(body, {{.signer_index = 0, .secret_key = op.secret_key}}).value());
  }
  std::string Answer(const std::string& certificate_b64, const std::string& relay_id = "") const {
    Object answer;
    answer.set("schema_version", kRelayIdentitySchemaVersion);
    answer.set("relay_id", relay_id.empty() ? set.Id().ToString() : relay_id);
    answer.set("certificate_b64", certificate_b64);
    return DumpJson(answer);
  }
};

TEST(AmpRelayIdentityTest, AnAmpCertificateForThePeerIdDialledIsTaken) {
  const AmpRelay relay;
  const auto taken =
      CheckAmpRelayIdentity(relay.Answer(relay.Certificate(0x41, kRelayBindingAmp)), PeerIdOf(0x41), RelayId{}, kNow);
  ASSERT_TRUE(taken) << taken.error().message;
  EXPECT_EQ(taken->relay_id, relay.set.Id());
  EXPECT_TRUE(CheckAmpRelayIdentity(relay.Answer(relay.Certificate(0x41, kRelayBindingAmp)), PeerIdOf(0x41),
                                    relay.set.Id(), kNow))
      << "pinned: the same relay";
}

TEST(AmpRelayIdentityTest, AnythingThatDoesNotProveTheRelayDialledIsRefused) {
  const AmpRelay relay;
  const auto unavailable = [](const Roe<RelayCertificate>& got) {
    return !got && AppError::CategoryOf(got.error()) == ErrorCategory::Network &&
           static_cast<Err::Network>(got.error().code) == Err::Network::RelayIdentityUnavailable;
  };
  EXPECT_TRUE(unavailable(
      CheckAmpRelayIdentity(relay.Answer(relay.Certificate(0x41, kRelayBindingAmp)), PeerIdOf(0x42), RelayId{}, kNow)))
      << "another PeerId than the one dialled";
  EXPECT_TRUE(unavailable(CheckAmpRelayIdentity(
      relay.Answer(relay.Certificate(0x41, kRelayBindingHttps, {"https://relay.example.org/api/relay"})),
      PeerIdOf(0x41), RelayId{}, kNow)))
      << "HTTPS only: not served over Amp";
  const RelayId other = MakeOperatorSet(1, {TypedSigningPublicKey(KeysOf(0x32).public_key).value()}).value().Id();
  EXPECT_FALSE(
      CheckAmpRelayIdentity(relay.Answer(relay.Certificate(0x41, kRelayBindingAmp)), PeerIdOf(0x41), other, kNow))
      << "pinned to another relay";
  EXPECT_FALSE(CheckAmpRelayIdentity(relay.Answer(relay.Certificate(0x41, kRelayBindingAmp), other.ToString()),
                                     PeerIdOf(0x41), RelayId{}, kNow))
      << "the answer names another relay than its certificate";
  EXPECT_FALSE(CheckAmpRelayIdentity(R"({"schema_version":1})", PeerIdOf(0x41), RelayId{}, kNow));
}

TEST_F(AmpRelayTransportTest, TheIdentityIsAskedOverTheSameTransport) {
  {
    std::lock_guard lock(mu_);
    answer_ = R"({"status":503,"code":"relay_identity_unavailable","body":{"error":"x"}})";
  }
  const auto transport = Transport();
  const auto refused = FetchAmpRelayIdentity(*transport, mesh_->peer_id_b, RelayId{}, kNow);
  ASSERT_FALSE(refused);
  EXPECT_EQ(static_cast<Err::Network>(refused.error().code), Err::Network::RelayIdentityUnavailable);
  EXPECT_EQ(TryParseObject(Requests().at(0))->getString("op").value_or(""), "relay_identity");
}

} // namespace
} // namespace pbr
