#include "lib/messaging/ContactLocator.h"

#include "foundation/crypto/CryptoUtil.h"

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

// pp-specs contracts/sharing/CARD.md § Text form: a later app shares a card's text form; this one adds the person from
// it. The texts are pp-specs v1.3.0 vectors/card_vectors.json text_cases, copied as they are frozen.
const std::string kCardInsideWords =
    "Hi! Add me: "
    "pp-card-v1:"
    "eyJuYW1lIjoiQWxpY2UgQ2hlbiIsImVudHJpZXMiOlt7InR5cGUiOiJtZXNzYWdpbmciLCJhY2NvdW50X2lkIjoiYWNjb3VudDo5ZDNFVThndDRlSU"
    "la"
    "bFdiUzAwUkJqdW1nQ1pHVzJOOTQxS1hjRWdfSi0wIiwicmVhY2giOlt7InJlbGF5Ijp7Im9yaWdpbiI6Imh0dHBzOi8vcmVsYXkuZXhhbXBsZS5vcm"
    "cv"
    "YXBpL3JlbGF5IiwicmVsYXlfaWQiOiJyZWxheTpRa0pDUWtKQ1FrSkNRa0pDUWtKQ1FrSkNRa0pDUWtKQ1FrSkNRa0pDUWtJIn19LHsibm9kZV9yZW"
    "xh"
    "eSI6eyJwZWVyX2lkIjoiUW1WbzFrMkt5WDJodVkyTkp5QWdzbVkxcVc3U2laMVNqZHFjVEtYaVB4NHBUNyIsInJlbGF5X2lkIjoicmVsYXk6UWtKQ1"
    "Fr"
    "SkNRa0pDUWtKQ1FrSkNRa0pDUWtKQ1FrSkNRa0pDUWtKQ1FrSSIsImFkZHJzIjpbIi9pcDQvMTkyLjE2OC4xLjIwL3VkcC80MDAxL3F1aWMtdjEvcD"
    "Jw"
    "L1FtVm8xazJLeVgyaHVZMk5KeUFnc21ZMXFXN1NpWjFTamRxY1RLWGlQeDRwVDciXX19LHsiZGV2aWNlIjoiUW1mRWNzTjdSa1ZQRm03UTE2c0c1dk"
    "cy"
    "ZUpCRDZ5S01NTDhRc2RiNjNtNDZTVCJ9XX0seyJ0eXBlIjoibGVkZ2VyLWFjY291bnQiLCJuZXR3b3JrX2lkIjoicHAtdGVzdG5ldC0xIiwiYWNjb3"
    "Vu"
    "dCI6IjEwNDg1NzYifV19. See you";
const std::string kCardLedgerKeyNotCarried =
    "pp-card-v1:"
    "eyJuYW1lIjoiQWxpY2UgQ2hlbiIsImVudHJpZXMiOlt7InR5cGUiOiJsZWRnZXIta2V5Iiwicm9sZSI6Im93bmVyIn0seyJ0eXBlIjoibGVkZ2VyLW"
    "Fj"
    "Y291bnQiLCJuZXR3b3JrX2lkIjoicHAtdGVzdG5ldC0xIiwiYWNjb3VudCI6IjEwNDg1NzYifV19";
const std::string kCardUnknownEntryType =
    "pp-card-v1:"
    "eyJuYW1lIjoiQWxpY2UgQ2hlbiIsImVudHJpZXMiOlt7InR5cGUiOiJmdXR1cmUtZW50cnkiLCJ4IjoxfSx7InR5cGUiOiJsZWRnZXItYWNjb3VudC"
    "Is"
    "Im5ldHdvcmtfaWQiOiJwcC10ZXN0bmV0LTEiLCJhY2NvdW50IjoiMTA0ODU3NiJ9XX0";

std::string CardText(const std::string& json) {
  return std::string(kCardTextPrefix) + Base64UrlEncode(ByteVector(json.begin(), json.end()));
}

TEST(ContactLocatorTest, ACardsTextFormReadsAsALocator) {
  EXPECT_TRUE(HoldsContactLocator(kCardInsideWords));
  auto found = FindContactLocator(kCardInsideWords);
  ASSERT_TRUE(found) << found.error().message;
  EXPECT_EQ(found->account_id, "account:9d3EU8gt4eIIZlWbS00RBjumgCZGW2N941KXcEg_J-0");
  EXPECT_EQ(found->nickname, "Alice Chen") << "the card's name, a hint as a locator's nickname";
  EXPECT_EQ(found->devices, std::vector<std::string>{"QmfEcsN7RkVPFm7Q16sG5vG2eJBD6yKMML8Qsdb63m46ST"});
  EXPECT_EQ(found->relay.origin, "https://relay.example.org/api/relay") << "the relay hint; the node relay not kept";
  EXPECT_EQ(found->relay.relay_id.ToString(), "relay:QkJCQkJCQkJCQkJCQkJCQkJCQkJCQkJCQkJCQkJCQkI");
}

TEST(ContactLocatorTest, ACardThatNamesNoOneToMessageOrIsRefusedIsNoLocator) {
  EXPECT_FALSE(FindContactLocator(kCardLedgerKeyNotCarried)) << "a ledger-account only";
  EXPECT_FALSE(FindContactLocator(kCardUnknownEntryType));
  EXPECT_FALSE(FindContactLocator("pp-card-v1:WzFd")) << "not a JSON object (text_not_json)";
  EXPECT_FALSE(FindContactLocator(std::string(kCardTextPrefix) + std::string(2049, 'e'))) << "over 1536 bytes";

  const std::string messaging =
      R"({"type":"messaging","account_id":"account:9d3EU8gt4eIIZlWbS00RBjumgCZGW2N941KXcEg_J-0"})";
  EXPECT_TRUE(FindContactLocator(CardText(R"({"name":"Bo","entries":[)" + messaging + "]}")));
  EXPECT_FALSE(FindContactLocator(CardText(R"({"name":"","entries":[)" + messaging + "]}"))) << "no name";
  EXPECT_FALSE(
      FindContactLocator(CardText(R"({"name":")" + std::string(65, 'a') + R"(","entries":[)" + messaging + "]}")))
      << "65 characters";
  EXPECT_FALSE(FindContactLocator(CardText(R"({"name":"Bo\u0007","entries":[)" + messaging + "]}"))) << "a control";
  EXPECT_FALSE(
      FindContactLocator(CardText(R"({"name":"Bo","entries":[{"type":"messaging","account_id":"account:abc"}]})")))
      << "not an Account ID";
  EXPECT_FALSE(HoldsContactLocator("no card here"));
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
