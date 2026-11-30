// A received copy as this device reads it (M021, M022): whose it is, the key that opens it, its session and numbering.
#include "lib/delivery/InboundCopy.h"

#include <gtest/gtest.h>

#include <optional>
#include <string>
#include "common/PbrCompat.h"

namespace pbr {
namespace {

LocalKeys KeysOf(const std::string& device) {
  return LocalKeys{[]() -> Roe<std::string> { return std::string("account:me"); },
                   []() -> Roe<ByteVector> { return ByteVector{1}; }, [device]() -> Roe<std::string> { return device; },
                   []() -> Roe<ByteVector> { return ByteVector{2}; }};
}

RelayEnvelope CopyFor(const std::string& recipient_device) {
  RelayEnvelope envelope;
  envelope.sender_contact_id = "account:peer";
  envelope.sender_device = "QmPeerPhone";
  envelope.recipient_device = recipient_device;
  envelope.route.kind = kRelayRouteDirect;
  envelope.route.channel = ThreadChannel::E2ePublic;
  return envelope;
}

TEST(InboundCopyTest, ACopyIsThisDevicesTheAccountsOrASiblings) {
  EXPECT_EQ(WhoseCopy(CopyFor("QmMyLaptop"), KeysOf("QmMyLaptop")), CopyTo::ThisDevice);
  EXPECT_EQ(WhoseCopy(CopyFor(""), KeysOf("QmMyLaptop")), CopyTo::Account);
  EXPECT_EQ(WhoseCopy(CopyFor("QmMyTablet"), KeysOf("QmMyLaptop")), CopyTo::Sibling);
  EXPECT_EQ(WhoseCopy(CopyFor("QmMyLaptop"), LocalKeys{}), CopyTo::Sibling) << "no device: no copy is ours";
}

TEST(InboundCopyTest, TheDeviceKeyOpensADeviceCopyAndTheAccountKeyAnAccountCopy) {
  EXPECT_EQ(CopyKemPrivateKey(CopyFor("QmMyLaptop"), KeysOf("QmMyLaptop")).value(), ByteVector{2});
  EXPECT_EQ(CopyKemPrivateKey(CopyFor(""), KeysOf("QmMyLaptop")).value(), ByteVector{1});
  EXPECT_FALSE(CopyKemPrivateKey(CopyFor("QmMyLaptop"), LocalKeys{}));
}

TEST(InboundCopyTest, ADeviceCopyIsReadInTheDevicePairAndNumberedByTheSendingDevice) {
  const RelayEnvelope envelope = CopyFor("QmMyLaptop");
  const DirectChatTarget sender = InboundTargetFromEnvelope(envelope);
  EXPECT_EQ(sender.peer_identity_value, "account:peer");
  EXPECT_EQ(sender.channel, ThreadChannel::E2ePublic);
  const PeerSessionKey key = CopyTargetKey(envelope, sender, CryptoChannel::E2ePublic);
  EXPECT_EQ(key.peer_identity_value, "account:peer");
  EXPECT_EQ(key.peer_device, "QmPeerPhone");
  EXPECT_EQ(CopyNumbering(envelope), "QmPeerPhone");
  EXPECT_EQ(RowDevice(CopyNumbering(envelope)), std::optional<std::string>("QmPeerPhone"));
}

TEST(InboundCopyTest, AnAccountCopyIsReadInTheAccountSessionAndNumberedByItsDevicesAccountCopies) {
  RelayEnvelope envelope = CopyFor("");
  const PeerSessionKey key = CopyTargetKey(envelope, InboundTargetFromEnvelope(envelope), CryptoChannel::E2ePublic);
  EXPECT_TRUE(key.peer_device.empty());
  EXPECT_EQ(CopyNumbering(envelope), "QmPeerPhone@account");
  envelope.route.channel = ThreadChannel::E2e;
  EXPECT_EQ(CopyNumbering(envelope), "") << "a private chat is one device's: the account's numbering";
  EXPECT_EQ(RowDevice(CopyNumbering(envelope)), std::nullopt);
}

} // namespace
} // namespace pbr
