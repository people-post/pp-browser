#include "lib/account/ContactLocator.h"

#include "core/crypto/CryptoUtil.h"
#include "core/crypto/MlDsa.h"
#include "core/people/card/Card.h"
#include "crypto/PeerId.h"

#include <gtest/gtest.h>

#include <string>

namespace pbr {
namespace {

TEST(ContactLocatorTest, RoundTripsAndIsFoundInsideAnInviteLine) {
  const ContactLocator locator{.account_id = "account:abc", .nickname = "Bob", .devices = {"QmPhone", "QmLaptop"}};
  const std::string encoded = EncodeContactLocator(locator);
  EXPECT_EQ(encoded.rfind(kContactLocatorPrefix, 0), 0u);
  EXPECT_EQ(encoded.find_first_of("+/= \n"), std::string::npos) << "url-safe, one token";
  auto found = FindContactLocator("Hi! Add me on PP: " + encoded + "\nsee you");
  ASSERT_TRUE(found) << found.error().message;
  EXPECT_EQ(*found, locator);
  EXPECT_LT(encoded.size(), 400u) << "fits a QR code comfortably";
}

TEST(ContactLocatorTest, ALocatorMustNameAnAccount) {
  EXPECT_FALSE(FindContactLocator("no locator here"));
  EXPECT_FALSE(FindContactLocator(std::string(kContactLocatorPrefix) + "!!!"));
  const ContactLocator not_an_account{.account_id = "peer:abc"};
  EXPECT_FALSE(FindContactLocator(EncodeContactLocator(not_an_account)));
}

TEST(ContactLocatorTest, AFriendsLocatorCarriesHisOwnNicknameNotTheRemarkAndHisDevices) {
  Contact friend_contact;
  friend_contact.id = "c-1";
  friend_contact.local.display_name = "Mom (private remark)";
  friend_contact.remote.nickname = "Alice";
  friend_contact.remote.ids = {{mesh::ContactIdKind::Account, "account:abc", true},
                               {mesh::ContactIdKind::PeerId, "QmPhone", true},
                               {mesh::ContactIdKind::PeerId, "QmLaptop", false}};
  SyncContactMirrors(friend_contact);
  const std::string encoded = ContactShareLocator(friend_contact);
  auto found = FindContactLocator(encoded);
  ASSERT_TRUE(found) << found.error().message;
  EXPECT_EQ(found->account_id, "account:abc");
  EXPECT_EQ(found->nickname, "Alice");
  EXPECT_EQ(found->devices, (std::vector<std::string>{"QmPhone", "QmLaptop"}));
  EXPECT_EQ(encoded.find("Mom"), std::string::npos);
}

// pp-specs contracts/sharing/CARD.md (cards step 5): a card's text form is read as a locator, its `messaging` entry
// naming the account; the old locator is still read.
std::string SomePeerId(const uint8_t seed) {
  const auto pair = MlDsa::GenerateKeyPairFromSeed(ByteVector(pp::crypto::kMlDsa65SeedBytes, seed)).value();
  return pp::crypto::PeerIdFromMlDsaPublicKey(pair.public_key).value();
}

const std::string kAccountId = "account:" + Base64UrlEncode(ByteVector(32, 0x07));

TEST(ContactLocatorTest, ACardsTextFormReadsAsALocator) {
  const RelayId relay_id = RelayId::Parse("relay:AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8").value();
  const std::string phone = SomePeerId(0x31);
  CardMessaging messaging{.account_id = kAccountId};
  messaging.reach.push_back({.device = phone});
  messaging.reach.push_back({.node_relay = CardNodeRelay{.peer_id = SomePeerId(0x32), .relay_id = relay_id}});
  messaging.reach.push_back({.relay = RelayAddress{.origin = "https://relay.example.org", .relay_id = relay_id}});
  Card card{.name = "Alice Chen"};
  card.entries.emplace_back(CardLedgerAccount{.network_id = "pp-testnet-1", .account = 7});
  card.entries.emplace_back(std::move(messaging));
  const auto text = CardText(card);
  ASSERT_TRUE(text) << text.error().message;

  const std::string line = "Add me: " + *text + " (thanks)";
  EXPECT_TRUE(HoldsContactLocator(line));
  auto found = FindContactLocator(line);
  ASSERT_TRUE(found) << found.error().message;
  EXPECT_EQ(found->account_id, kAccountId);
  EXPECT_EQ(found->nickname, "Alice Chen") << "the card's name, a hint as a locator's nickname";
  EXPECT_EQ(found->devices, std::vector<std::string>{phone});
  EXPECT_EQ(found->relay.origin, "https://relay.example.org") << "the relay hint; the node relay is not kept";
  EXPECT_EQ(found->relay.relay_id, relay_id);
}

TEST(ContactLocatorTest, ACardThatNamesNoOneToMessageIsNoLocator) {
  Card card{.name = "Shop"};
  card.entries.emplace_back(CardLedgerAccount{.network_id = "pp-testnet-1", .account = 7});
  const std::string text = CardText(card).value();
  EXPECT_TRUE(HoldsContactLocator(text));
  EXPECT_FALSE(FindContactLocator(text));
  EXPECT_FALSE(FindContactLocator(std::string(kCardTextPrefix) + "!!!"));
  EXPECT_FALSE(HoldsContactLocator("no card here"));
  EXPECT_TRUE(HoldsContactLocator(EncodeContactLocator({.account_id = "account:abc"})));
}

TEST(ContactLocatorTest, ALocatorBesideACardThatNamesNoOneIsRead) {
  Card shop{.name = "Shop"};
  shop.entries.emplace_back(CardLedgerAccount{.network_id = "pp-testnet-1", .account = 7});
  const std::string locator = EncodeContactLocator({.account_id = kAccountId, .nickname = "alice"});

  // A forwarded line with both: the card names no one to message, so the locator is read.
  auto found = FindContactLocator("Pay: " + CardText(shop).value() + " Add: " + locator);
  ASSERT_TRUE(found) << found.error().message;
  EXPECT_EQ(found->account_id, kAccountId);
  EXPECT_EQ(found->nickname, "alice");
  // Likewise beside a card that does not decode.
  found = FindContactLocator(std::string(kCardTextPrefix) + "!!! " + locator);
  ASSERT_TRUE(found) << found.error().message;
  EXPECT_EQ(found->account_id, kAccountId);
}

TEST(ContactLocatorTest, AContactWithoutAnAccountIdHasNoLocator) {
  Contact devices_only;
  devices_only.remote.ids = {{mesh::ContactIdKind::PeerId, "QmPhone", true}};
  SyncContactMirrors(devices_only);
  EXPECT_TRUE(ContactShareLocator(devices_only).empty());
}

// Multi-relay R4 (MR004), MR008 as SIGNED_FORMATS § 3.3 amends it: the locator may carry the preferred relay's address
// — its origin, within the card's bounds, and its relay id — so the receiver signs its first send for the PeerId that
// relay's certificate proves.
const RelayId kRelayId = RelayId::Parse("relay:AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8").value();

TEST(ContactLocatorTest, CarriesThePreferredRelaysAddress) {
  const ContactLocator locator{.account_id = "account:abc",
                               .nickname = "Bob",
                               .devices = {"QmPhone"},
                               .relay = {.origin = "https://www.brief.global/api/relay", .relay_id = kRelayId}};
  const std::string encoded = EncodeContactLocator(locator);
  auto found = FindContactLocator(encoded);
  ASSERT_TRUE(found) << found.error().message;
  EXPECT_EQ(*found, locator);
  const ContactLocator without{.account_id = "account:abc", .nickname = "Bob", .devices = {"QmPhone"}};
  EXPECT_LE(encoded.size(), EncodeContactLocator(without).size() + 160) << "an origin and a relay id: about 100 bytes";
  const std::string body = encoded.substr(std::string(kContactLocatorPrefix).size());
  const auto json = Base64UrlDecode(body).value();
  const std::string text(json.begin(), json.end());
  EXPECT_NE(text.find(R"("relay":{"origin":"https://www.brief.global/api/relay","relay_id":")" + kRelayId.ToString()),
            std::string::npos)
      << text;
}

TEST(ContactLocatorTest, ARelayOutsideTheBoundsOrWithoutItsRelayIdIsLeftOut) {
  const std::string too_long = "https://relay.example/" + std::string(120, 'a');
  for (const RelayAddress& relay : {RelayAddress{.origin = "http://10.0.0.2:8080/api/relay", .relay_id = kRelayId},
                                    RelayAddress{.origin = too_long, .relay_id = kRelayId},
                                    RelayAddress{.origin = "https://relay.example/?x=1", .relay_id = kRelayId},
                                    RelayAddress{.origin = "relay.example", .relay_id = kRelayId},
                                    RelayAddress{.origin = "https://relay.example/api/relay"}}) {
    const std::string encoded = EncodeContactLocator({.account_id = "account:abc", .relay = relay});
    EXPECT_EQ(encoded, EncodeContactLocator({.account_id = "account:abc"})) << relay.origin;
  }
  // One written by another app out of bounds, one naming a PeerId (before the cutover), a relay id not of the form,
  // or an origin alone: dropped, the locator still holds.
  for (
      const std::string& relay :
      {std::string(R"({"origin":"http://lab.example/api/relay","relay_id":")") + kRelayId.ToString() + "\"}",
       std::string(
           R"({"origin":"https://relay.example/api/relay","peer_id":"QmTWkSQAcGsETogTFKrPJ3GzdHG3vP9UwXVyp2HeK9YBvP"})"),
       std::string(R"({"origin":"https://relay.example/api/relay","relay_id":"relay:nope"})"),
       std::string(R"("https://relay.example/api/relay")")}) {
    const std::string json = R"({"account_id":"account:abc","devices":[],"relay":)" + relay + "}";
    auto found =
        FindContactLocator(std::string(kContactLocatorPrefix) + Base64UrlEncode(ByteVector(json.begin(), json.end())));
    ASSERT_TRUE(found) << found.error().message;
    EXPECT_EQ(found->account_id, "account:abc");
    EXPECT_TRUE(found->relay.origin.empty()) << relay;
  }
}

TEST(ContactLocatorTest, ALocatorWithoutARelayReadsAsBefore) {
  // As an app before R4 wrote it (no `relay`): the same locator, no relay.
  const std::string json = R"({"account_id":"account:abc","nickname":"Bob","devices":["QmPhone"]})";
  auto found =
      FindContactLocator(std::string(kContactLocatorPrefix) + Base64UrlEncode(ByteVector(json.begin(), json.end())));
  ASSERT_TRUE(found) << found.error().message;
  EXPECT_EQ(*found, (ContactLocator{.account_id = "account:abc", .nickname = "Bob", .devices = {"QmPhone"}}));
}

TEST(Base64UrlTest, RoundTripsWithoutPadding) {
  const ByteVector bytes{0xfb, 0xff, 0x00, 0x10};
  const std::string encoded = Base64UrlEncode(bytes);
  EXPECT_EQ(encoded, "-_8AEA");
  EXPECT_EQ(Base64UrlDecode(encoded).value(), bytes);
  EXPECT_FALSE(Base64UrlDecode("not base64!"));
}

} // namespace
} // namespace pbr
