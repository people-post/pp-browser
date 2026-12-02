#include "lib/delivery/RelayMailboxClient.h"

#include "lib/delivery/HttpRelayTransport.h"

#include "common/ValueJson.h"
#include "common/chat/MessagingJson.h"
#include "foundation/error/AppError.h"
#include "lib/delivery/testing/TypedBlobFakes.h"
#include "lib/net/testing/FakeRelaySigner.h"

#include <gtest/gtest.h>

#include <deque>
#include <memory>
#include <string>
#include <vector>

#include "common/PbrCompat.h"

namespace pbr {
namespace {

// The relay's mailbox calls over any transport (node-relay NR002): each call goes as its op (pp-specs AMP.md § Frames)
// with its signed HTTPS body, and the answer is read the same whichever binding carried it.

constexpr const char kMe[] = "account:me";
constexpr const char kBob[] = "account:bob";
constexpr const char kAudience[] = "QmTWkSQAcGsETogTFKrPJ3GzdHG3vP9UwXVyp2HeK9YBvP";

class PinnedAudience : public IRelayAudience {
public:
  Roe<std::string> PeerId() override { return std::string(kAudience); }
  void Refused(const std::string& code) override { refused.push_back(code); }
  std::vector<std::string> refused;
};

/** A transport that records each call and answers from a script, then 200 `{}`. */
class ScriptedTransport : public IRelayTransport {
public:
  struct Call {
    std::string op;
    Object body;
  };
  Roe<RelayAnswer> Call(const std::string_view op, const Object& body) override {
    calls.push_back({std::string(op), body});
    if (answers.empty()) {
      return RelayAnswer{.status = 200, .body = "{}"};
    }
    Roe<RelayAnswer> next = answers.front();
    answers.pop_front();
    return next;
  }
  std::vector<struct Call> calls;
  std::deque<Roe<RelayAnswer>> answers;
};

RelayEnvelope EnvelopeTo(const std::string& recipient) {
  RelayEnvelope envelope;
  envelope.envelope_version = kRelayEnvelopeVersion;
  envelope.message_id = "11111111-2222-3333-4444-555555555555";
  envelope.sender_contact_id = kMe;
  envelope.sender_device = "QmMyPhone";
  envelope.route.kind = kRelayRouteDirect;
  envelope.route.channel = ThreadChannel::E2ePublic;
  envelope.body.e2e.payload_b64 = test::FakePayloadB64();
  envelope.order_key = 7;
  envelope.stream_key = "v2:e2e_public:account:bob:account:me:from:QmMyPhone";
  envelope.recipient_account_id = recipient;
  envelope.signature = test::FakeSignatureB64();
  return envelope;
}

class RelayMailboxClientTest : public ::testing::Test {
protected:
  void SetUp() override {
    client_.SetAuthSigner(test::FakeRelaySigner());
    client_.SetAudience(audience_);
    RelaySendHooks hooks;
    hooks.sender_public_key = [] { return Base64Encode(ByteVector(kMlDsa65PublicKeyBytes, 0x42)); };
    client_.SetSendHooks(std::move(hooks));
  }

  std::shared_ptr<ScriptedTransport> transport_ = std::make_shared<ScriptedTransport>();
  std::shared_ptr<PinnedAudience> audience_ = std::make_shared<PinnedAudience>();
  RelayMailboxClient client_{transport_};
};

TEST_F(RelayMailboxClientTest, EachCallGoesAsItsOpWithItsSignedBody) {
  ASSERT_TRUE(client_.Send(EnvelopeTo(kBob)));
  ASSERT_TRUE(client_.PollInbox(kMe, "c0"));
  ASSERT_TRUE(client_.AckInbox(kMe, "c1"));
  ASSERT_TRUE(client_.ClearInbox(kMe, "2026-12-01T00:00:00Z"));
  ChatHistoryRequest history;
  history.requester_identity_kind = "account";
  history.requester_identity_value = kMe;
  history.peer_identity_kind = "account";
  history.peer_identity_value = kBob;
  history.channel = ThreadChannel::E2ePublic;
  history.session_epoch = 1;
  history.limit = 50;
  history.order = "desc";
  transport_->answers.push_back(RelayAnswer{
      .status = 200, .body = R"({"messages":[],"has_more":false,"stream_id":"s1","sender_account_id":"account:me"})"});
  const auto fetched = client_.FetchChatHistory(history);
  ASSERT_TRUE(fetched) << fetched.error().message;

  const std::vector<std::string> ops = {"send", "poll_inbox", "ack_inbox", "clear_inbox", "stream_history"};
  ASSERT_EQ(transport_->calls.size(), ops.size());
  for (size_t i = 0; i < ops.size(); ++i) {
    const Object& body = transport_->calls[i].body;
    EXPECT_EQ(transport_->calls[i].op, ops[i]);
    EXPECT_EQ(body.getString("audience").value_or(""), kAudience) << ops[i];
    EXPECT_FALSE(body.getString("signature").value_or("").empty()) << ops[i];
  }
  EXPECT_EQ(transport_->calls[0].body.getString("recipient_account_id").value_or(""), kBob);
  EXPECT_EQ(transport_->calls[1].body.getString("cursor").value_or(""), "c0");
}

TEST_F(RelayMailboxClientTest, NoAnswerIsTheTransportsErrorAndNotSentAgain) {
  transport_->answers.push_back(Error("unreachable"));
  auto sent = client_.Send(EnvelopeTo(kBob));
  ASSERT_FALSE(sent);
  EXPECT_EQ(sent.error().message, "unreachable");
  EXPECT_EQ(transport_->calls.size(), 1u);
}

TEST_F(RelayMailboxClientTest, ARefusalIsReadFromTheAnswerWhicheverBindingCarriedIt) {
  transport_->answers.push_back(RelayAnswer{.status = 401, .body = R"({"error":"x","code":"sender_key_required"})"});
  ASSERT_TRUE(client_.Send(EnvelopeTo(kBob)));
  ASSERT_EQ(transport_->calls.size(), 2u) << "sent again with our key";
  EXPECT_TRUE(transport_->calls[1].body.contains("sender_public_key_b64"));

  transport_->answers.push_back(RelayAnswer{.status = 403, .body = R"({"error":"x","code":"not_registered"})"});
  auto polled = client_.PollInbox(kMe, "");
  ASSERT_FALSE(polled);
  EXPECT_TRUE(IsRelayUserNotRegistered(polled.error()));
  EXPECT_EQ(audience_->refused, std::vector<std::string>{"not_registered"}) << "the audience hears it (MR007)";
}

TEST(HttpRelayTransportTest, NoRelayAndAnOpWithoutAPathAreRefusedBeforeAnyRequest) {
  auto none = HttpRelayTransport("").Call(relay_op::kSend, Object{});
  ASSERT_FALSE(none);
  EXPECT_EQ(AppError::CategoryOf(none.error()), ErrorCategory::Config);
  EXPECT_FALSE(HttpRelayTransport("https://relay.example.test").Call("watch", Object{})) << "watch is Amp's only";
}

} // namespace
} // namespace pbr
