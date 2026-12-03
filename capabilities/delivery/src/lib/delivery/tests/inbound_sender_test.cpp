// A received envelope's sender check (M021): signed by a device its account card lists — the kept card, or a newer
// one riding the envelope — and the card hooks it calls on the way. The receive pipeline's tests cover it in place.
#include "lib/delivery/InboundSender.h"

#include "lib/delivery/EnvelopeSigner.h"
#include "lib/delivery/InboundCopy.h"
#include "core/people/tests/TestAccount.h"

#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <tuple>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {
namespace {

const test::TestAccount& Sender() {
  static const test::TestAccount account = test::TestAccount::Make();
  return account;
}

/** A control-lane envelope from `Sender()`, its account copy, signed by `device`. */
RelayEnvelope SignedBy(const test::TestDevice& device) {
  RelayEnvelope envelope;
  envelope.message_id = "inbound-sender-test-1";
  envelope.sender_contact_id = Sender().account_id;
  envelope.sender_device = device.peer_id;
  envelope.route.kind = kRelayRouteControl;
  envelope.route.channel = ThreadChannel::E2ePublic;
  envelope.timestamp = 1'762'646'400'000;
  envelope.body.e2e.copies = {RelayCopy{
      .payload_b64 = Base64Encode(WriteTypedBlob(pp::crypto::BlobKind::kAeadSealed, ByteVector(48, 0x5a)).value())}};
  EXPECT_TRUE(EnvelopeSigner::Sign(envelope, [&](const std::vector<uint8_t>& bytes) { return device.Sign(bytes); }));
  return envelope;
}

AccountCardLookup Kept(std::optional<AccountCard> card) {
  return [card = std::move(card)](const std::string& account) -> std::optional<AccountCard> {
    return card && card->keys.account_id == account ? card : std::nullopt;
  };
}

TEST(InboundSenderTest, ADeviceOnTheKeptCardVerifies) {
  const InboundSender sender(Kept(Sender().DeviceCard(3)));
  const RelayEnvelope envelope = SignedBy(Sender().device);
  const SenderSignatureCheck check = sender.Check(envelope, InboundTargetFromEnvelope(envelope));
  EXPECT_EQ(check.result, SenderSignatureCheck::Result::Verified) << check.error;
  EXPECT_EQ(check.card_at, std::optional<int64_t>(3));
  EXPECT_FALSE(check.card_carried);
  auto verified = sender.Verify(envelope, InboundTargetFromEnvelope(envelope));
  ASSERT_TRUE(verified);
  EXPECT_TRUE(*verified);
}

TEST(InboundSenderTest, AnEnvelopeChangedAfterItWasSignedIsAMismatch) {
  const InboundSender sender(Kept(Sender().DeviceCard()));
  RelayEnvelope envelope = SignedBy(Sender().device);
  envelope.message_id = "inbound-sender-test-2";
  EXPECT_EQ(sender.Check(envelope, InboundTargetFromEnvelope(envelope)).result, SenderSignatureCheck::Result::Mismatch);
  auto verified = sender.Verify(envelope, InboundTargetFromEnvelope(envelope));
  ASSERT_TRUE(verified);
  EXPECT_FALSE(*verified);
}

TEST(InboundSenderTest, WithNoCardKeptTheSendingDeviceIsAskedForIt) {
  InboundSender sender(Kept(std::nullopt));
  std::vector<std::tuple<std::string, std::string, int64_t>> asked;
  sender.SetOnUnknownSenderDevice([&](const std::string& account, const std::string& device, const int64_t at) {
    asked.emplace_back(account, device, at);
  });
  RelayEnvelope envelope = SignedBy(Sender().device);
  envelope.body.e2e.sender_card_at = 7; // not signed: it only says which card to ask for
  const SenderSignatureCheck check = sender.Check(envelope, InboundTargetFromEnvelope(envelope));
  EXPECT_EQ(check.result, SenderSignatureCheck::Result::NoCard);
  EXPECT_FALSE(check.card_at);
  ASSERT_EQ(asked.size(), 1u);
  EXPECT_EQ(asked[0], std::make_tuple(Sender().account_id, Sender().device.peer_id, int64_t{7}));
  EXPECT_FALSE(sender.Verify(envelope, InboundTargetFromEnvelope(envelope)));
}

TEST(InboundSenderTest, ADeviceTheKeptCardDoesNotListIsNotCheckedWithAnother) {
  const InboundSender sender(Kept(Sender().DeviceCard(4)));
  const RelayEnvelope envelope = SignedBy(test::NamedDevice("inbound-sender-linked-since"));
  const SenderSignatureCheck check = sender.Check(envelope, InboundTargetFromEnvelope(envelope));
  EXPECT_EQ(check.result, SenderSignatureCheck::Result::DeviceNotOnCard);
  EXPECT_EQ(check.card_at, std::optional<int64_t>(4));
}

TEST(InboundSenderTest, ANewerCardRidingTheEnvelopeSpeaksForTheSenderAndIsKeptOnceItVerifies) {
  InboundSender sender(Kept(std::nullopt));
  std::vector<int64_t> kept;
  sender.SetOnSenderCard([&](const AccountCard& card) { kept.push_back(card.issued_at); });
  RelayEnvelope envelope = SignedBy(Sender().device);
  envelope.body.e2e.sender_card = AccountCardToJson(Sender().DeviceCard(5));
  const SenderSignatureCheck check = sender.Check(envelope, InboundTargetFromEnvelope(envelope));
  EXPECT_EQ(check.result, SenderSignatureCheck::Result::Verified) << check.error;
  EXPECT_TRUE(check.card_carried);
  EXPECT_FALSE(check.carried_refused);
  EXPECT_EQ(kept, std::vector<int64_t>{5});

  envelope.message_id = "inbound-sender-test-3"; // the signature no longer verifies: the card is not kept
  kept.clear();
  EXPECT_EQ(sender.Check(envelope, InboundTargetFromEnvelope(envelope)).result, SenderSignatureCheck::Result::Mismatch);
  EXPECT_TRUE(kept.empty());
}

TEST(InboundSenderTest, ACarriedCardOlderThanTheFloorDoesNotSpeakForTheSender) {
  InboundSender sender(Kept(std::nullopt));
  sender.SetAccountCardFloor([](const std::string&) { return int64_t{10}; });
  RelayEnvelope envelope = SignedBy(Sender().device);
  envelope.body.e2e.sender_card = AccountCardToJson(Sender().DeviceCard(5));
  const SenderSignatureCheck check = sender.Check(envelope, InboundTargetFromEnvelope(envelope));
  EXPECT_EQ(check.result, SenderSignatureCheck::Result::NoCard);
  EXPECT_TRUE(check.carried_refused);
}

TEST(InboundSenderTest, OtherRecordsCardsGoToTheSameHooksAndNoHookIsNoCall) {
  InboundSender sender(Kept(std::nullopt));
  sender.KeepCard(Sender().DeviceCard()); // no hook set: nothing happens
  sender.AskForCard(Sender().account_id, Sender().device.peer_id, 1);
  std::vector<std::string> calls;
  sender.SetOnSenderCard([&](const AccountCard& card) { calls.push_back("keep " + card.keys.account_id); });
  sender.SetOnUnknownSenderDevice(
      [&](const std::string& account, const std::string&, int64_t) { calls.push_back("ask " + account); });
  sender.KeepCard(Sender().DeviceCard());
  sender.AskForCard(Sender().account_id, Sender().device.peer_id, 1);
  EXPECT_EQ(calls, (std::vector<std::string>{"keep " + Sender().account_id, "ask " + Sender().account_id}));
}

} // namespace
} // namespace pbr
