#include "lib/people/testing/InMemoryPeerCards.h"
#include "feature/account/ContactCardExchange.h"

#include "common/ValueJson.h"
#include "common/directory/DirectoryJson.h"
#include "lib/people/AccountCard.h"
#include "lib/people/ContactIdentity.h"
#include "lib/people/tests/TestAccount.h"
#include "lib/net/SwitchableDirectoryClient.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <optional>
#include <memory>
#include <string>
#include "common/MeshAlias.h"

namespace pbr {
namespace {

// A QR code's relay is its address: its origin and the PeerId it answers to (MR008).
const RelayId kLocatorRelayId = RelayId::Parse("relay:AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8").value();

constexpr int64_t kNow = 1'761'235'200'000;

class ContactCardExchangeTest : public ::testing::Test {
protected:
  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() /
           ("pp_contact_cards_" + std::to_string(reinterpret_cast<uintptr_t>(this)));
    std::filesystem::remove_all(dir_);
    std::filesystem::create_directories(dir_);
    contacts_ = std::make_unique<ContactsStore>(dir_.string());
    cards_ = std::make_unique<InMemoryPeerCards>();
    keys_ = std::make_unique<AccountKeyResolver>(signing_, kem_, *cards_, directory_); // no directory
    exchange_ = std::make_unique<ContactCardExchange>(*contacts_, *keys_);
  }
  void TearDown() override {
    exchange_.reset();
    keys_.reset();
    cards_.reset();
    contacts_.reset();
    std::filesystem::remove_all(dir_);
  }

  AccountCard SignedCard(const test::TestAccount& account, std::vector<AccountCardDevice> devices) {
    AccountCard card{.keys = account.Card(), .nickname = "bob", .devices = std::move(devices), .issued_at = kNow};
    return SignAccountCard(card, [&account](const ByteVector& bytes) { return account.Sign(bytes); }).value();
  }

  ChatContactCardFields Shared(const std::string& card_json) {
    return ChatContactCardFields{.display_name = "Bob from work", .card_json = card_json};
  }

  std::filesystem::path dir_;
  PeerSigningKeyStore signing_;
  PeerKemKeyStore kem_;
  SwitchableDirectoryClient directory_;
  std::unique_ptr<ContactsStore> contacts_;
  std::unique_ptr<InMemoryPeerCards> cards_;
  std::unique_ptr<AccountKeyResolver> keys_;
  std::unique_ptr<ContactCardExchange> exchange_;
  test::TestAccount bob_ = test::TestAccount::Make();
  test::TestAccount mallory_ = test::TestAccount::Make();
};

TEST_F(ContactCardExchangeTest, AddingASignedCardKeepsTheKeysAndDevices) {
  const AccountCard card = SignedCard(bob_, test::Devices({"QmBobPhone"}));
  auto contact = exchange_->Add(Shared(DumpJson(AccountCardToJson(card))), kNow);
  ASSERT_TRUE(contact) << contact.error().message;
  EXPECT_TRUE(contact->local.display_name.empty()) << "a sharer's label is never a remark";
  EXPECT_EQ(ContactEffectiveTitle(*contact), "bob");
  EXPECT_EQ(contact->remote.nickname, "bob");
  ASSERT_EQ(contact->remote.endpoints.size(), 1u);
  EXPECT_EQ(contact->remote.endpoints[0].peer_id, test::PeerIdOf("QmBobPhone"));
  const auto has = [&](mesh::ContactIdKind kind, const std::string& value) {
    for (const auto& id : contact->remote.ids) {
      if (id.kind == kind && id.value == value) {
        return true;
      }
    }
    return false;
  };
  EXPECT_TRUE(has(mesh::ContactIdKind::Account, bob_.account_id)) << "its Account ID is its relay inbox (MR001)";
  EXPECT_EQ(contact->remote.ids.size(), 2u) << "the account and its device, nothing else";
  const std::string kind = ContactIdKindToString(mesh::ContactIdKind::Account);
  EXPECT_TRUE(kem_.Get(kind, bob_.account_id).has_value()) << "Bob can be written to with no directory";
  EXPECT_TRUE(signing_.Get(kind, bob_.account_id).has_value());
}

TEST_F(ContactCardExchangeTest, AForgedCardAddsNobody) {
  AccountCard card = SignedCard(mallory_, test::Devices({"QmMallory"}));
  card.keys.account_id = bob_.account_id; // Mallory's keys presented as Bob's
  EXPECT_FALSE(exchange_->Add(Shared(DumpJson(AccountCardToJson(card))), kNow));
  AccountCard tampered = SignedCard(bob_, test::Devices({"QmBobPhone"}));
  tampered.devices.push_back(test::NamedDevice("QmMallory").Entry());
  EXPECT_FALSE(exchange_->Add(Shared(DumpJson(AccountCardToJson(tampered))), kNow));
  EXPECT_FALSE(contacts_->FindByIdentity(bob_.account_id, mesh::ContactIdKind::Account).value().has_value());
}

TEST_F(ContactCardExchangeTest, CheckingACardNamesItsAccountAndKeepsNothing) {
  const AccountCard card = SignedCard(bob_, test::Devices({"QmBobPhone"}));
  auto account = ContactCardExchange::Check(Shared(DumpJson(AccountCardToJson(card))), kNow);
  ASSERT_TRUE(account) << account.error().message;
  EXPECT_EQ(*account, bob_.account_id);
  const std::string kind = ContactIdKindToString(mesh::ContactIdKind::Account);
  EXPECT_FALSE(kem_.Get(kind, bob_.account_id).has_value()) << "a check keeps no keys";
  EXPECT_FALSE(contacts_->FindByIdentity(bob_.account_id, mesh::ContactIdKind::Account).value().has_value())
      << "and makes no contact";
}

TEST_F(ContactCardExchangeTest, DrawingACardTakesTheAccountFromTheParsedCardAsCheckDoes) {
  const AccountCard card = SignedCard(bob_, test::Devices({"QmBobPhone"}));
  const ChatContactCardFields shared = Shared(DumpJson(AccountCardToJson(card)));
  auto checked = ContactCardExchange::Check(shared, kNow);
  ASSERT_TRUE(checked) << checked.error().message;
  EXPECT_EQ(ContactCardExchange::AccountIdOf(shared), bob_.account_id);
  EXPECT_EQ(*ContactCardExchange::AccountIdOf(shared), *checked) << "the same account Check gives";
  // Drawing only parses: a card whose devices were tampered with still names its account (Check refuses it, and a tap
  // on it opens nothing).
  AccountCard tampered = SignedCard(bob_, test::Devices({"QmBobPhone"}));
  tampered.devices.push_back(test::NamedDevice("QmMallory").Entry());
  const ChatContactCardFields bad = Shared(DumpJson(AccountCardToJson(tampered)));
  EXPECT_EQ(ContactCardExchange::AccountIdOf(bad), bob_.account_id);
  EXPECT_FALSE(ContactCardExchange::Check(bad, kNow));
  // A card whose account field was rewritten names that account when parsed, and Check refuses it: the keys do not hash
  // to it.
  Object rewritten = AccountCardToJson(card);
  rewritten.set("account_id", std::string("someone-else"));
  const ChatContactCardFields forged = Shared(DumpJson(rewritten));
  EXPECT_EQ(ContactCardExchange::AccountIdOf(forged), "someone-else");
  EXPECT_FALSE(ContactCardExchange::Check(forged, kNow));
}

TEST_F(ContactCardExchangeTest, DrawingACardThatDoesNotParseNamesNobody) {
  EXPECT_FALSE(ContactCardExchange::AccountIdOf(Shared("not json")));
  EXPECT_FALSE(ContactCardExchange::AccountIdOf(Shared(R"({"account_id":"claimed"})")));
  EXPECT_FALSE(ContactCardExchange::AccountIdOf(Shared(R"({"account_id":"claimed","card_signature_b64":"x"})")));
}

TEST_F(ContactCardExchangeTest, CheckingAForgedOrBrokenCardRefusesIt) {
  AccountCard forged = SignedCard(mallory_, test::Devices({"QmMallory"}));
  forged.keys.account_id = bob_.account_id;
  EXPECT_FALSE(ContactCardExchange::Check(Shared(DumpJson(AccountCardToJson(forged))), kNow));
  AccountCard tampered = SignedCard(bob_, test::Devices({"QmBobPhone"}));
  tampered.devices.push_back(test::NamedDevice("QmMallory").Entry());
  EXPECT_FALSE(ContactCardExchange::Check(Shared(DumpJson(AccountCardToJson(tampered))), kNow));
  EXPECT_FALSE(ContactCardExchange::Check(Shared("not json"), kNow));
  EXPECT_FALSE(ContactCardExchange::Check(Shared(R"({"account_id":"x"})"), kNow));
}

TEST_F(ContactCardExchangeTest, AContactIsSharedWithItsAccountsNewestSignedCard) {
  const AccountCard card = SignedCard(bob_, test::Devices({"QmBobPhone"}));
  auto contact = exchange_->Add(Shared(DumpJson(AccountCardToJson(card))), kNow);
  ASSERT_TRUE(contact);
  auto shared = exchange_->CardFor(contact->id);
  ASSERT_TRUE(shared) << shared.error().message;
  EXPECT_EQ(shared->display_name, "bob") << "a card carries their nickname, never our remark";
  auto passed_on = AccountCardFromJson(*TryParseObject(shared->card_json));
  ASSERT_TRUE(passed_on) << "the signed card, passed on as received";
  EXPECT_TRUE(VerifyAccountCard(*passed_on, kNow));
}

TEST_F(ContactCardExchangeTest, AnInviteAddsThePersonAndFetchesTheirCardFromAListedDevice) {
  const AccountCard card = SignedCard(bob_, test::Devices({"QmBobLaptop"}));
  std::vector<std::string> asked;
  exchange_->SetCardFetcher(
      [&](const std::string& peer_id, const std::string& account_id, std::function<void(Roe<PeerCardRecord>)> done) {
        asked.push_back(peer_id);
        if (peer_id != "QmBobLaptop") {
          done(Error("not reached"));
          return;
        }
        done(keys_->AddAccountCard(card, kNow, "device"));
      });
  std::optional<Roe<ContactCardExchange::LocatorAdded>> result;
  exchange_->AddFromLocator(
      ContactLocator{.account_id = bob_.account_id, .nickname = "bob", .devices = {"QmBobPhone", "QmBobLaptop"}},
      [&](Roe<ContactCardExchange::LocatorAdded> added) { result = std::move(added); });
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(*result) << result->error().message;
  EXPECT_TRUE((*result)->keys_known);
  EXPECT_EQ(asked, (std::vector<std::string>{"QmBobPhone", "QmBobLaptop"})) << "listed devices, in turn";
  const std::string kind = ContactIdKindToString(mesh::ContactIdKind::Account);
  EXPECT_TRUE(kem_.Get(kind, bob_.account_id).has_value());
}

// A scanned QR code: the page shows the person as soon as they are stored, not after their devices answer (seconds).
TEST_F(ContactCardExchangeTest, AnInvitesPersonIsReportedStoredBeforeTheirCardIsAsked) {
  std::function<void(Roe<PeerCardRecord>)> pending; // the device has not answered yet
  exchange_->SetCardFetcher([&](const std::string&, const std::string&, std::function<void(Roe<PeerCardRecord>)> done) {
    pending = std::move(done);
  });
  exchange_->SetBlockingPost([](std::function<void()> task) { task(); });
  std::optional<Contact> stored;
  std::optional<Roe<ContactCardExchange::LocatorAdded>> result;
  exchange_->AddFromLocator(
      ContactLocator{.account_id = bob_.account_id, .nickname = "bob", .devices = {"QmBobPhone"}},
      [&](Roe<ContactCardExchange::LocatorAdded> added) { result = std::move(added); },
      [&](const Contact& contact) { stored = contact; });
  ASSERT_TRUE(stored.has_value());
  auto kept = contacts_->FindByIdentity(bob_.account_id, mesh::ContactIdKind::Account);
  ASSERT_TRUE(kept && *kept);
  EXPECT_EQ(stored->id, (*kept)->id) << "in the address book already";
  EXPECT_FALSE(result.has_value()) << "while the card is still being asked for";
  ASSERT_TRUE(pending);
  pending(Error("not reached"));
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(*result);
}

TEST_F(ContactCardExchangeTest, AnInviteWithNoDeviceReachedStillAddsThePerson) {
  exchange_->SetCardFetcher([](const std::string&, const std::string&, std::function<void(Roe<PeerCardRecord>)> done) {
    done(Error("not reached"));
  });
  exchange_->SetBlockingPost([](std::function<void()> task) { task(); });
  std::optional<Roe<ContactCardExchange::LocatorAdded>> result;
  // No device reached and no directory: the answer comes back without keys.
  exchange_->AddFromLocator(ContactLocator{.account_id = bob_.account_id, .devices = {"QmBobPhone"}},
                            [&](Roe<ContactCardExchange::LocatorAdded> added) { result = std::move(added); });
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(*result) << result->error().message;
  EXPECT_FALSE((*result)->keys_known);
  ASSERT_EQ((*result)->contact.remote.endpoints.size(), 1u);
  EXPECT_EQ((*result)->contact.remote.endpoints[0].peer_id, "QmBobPhone");
}

// Multi-relay R4: a contact added by QR starts with the locator's preferred relay as its relay list, until its card.
TEST_F(ContactCardExchangeTest, AnInviteWithARelayStartsTheContactsRelayListWithIt) {
  exchange_->SetCardFetcher([](const std::string&, const std::string&, std::function<void(Roe<PeerCardRecord>)> done) {
    done(Error("not reached"));
  });
  exchange_->SetBlockingPost([](std::function<void()> task) { task(); });
  exchange_->SetStoredCardFetch(
      [](const std::string&, const std::string&, bool) -> Roe<std::optional<Object>> { return Error("relay down"); });
  std::optional<Roe<ContactCardExchange::LocatorAdded>> result;
  exchange_->AddFromLocator(
      ContactLocator{.account_id = bob_.account_id,
                     .devices = {"QmBobPhone"},
                     .relay = {.origin = "https://relay.example/api/relay", .relay_id = kLocatorRelayId}},
      [&](Roe<ContactCardExchange::LocatorAdded> added) { result = std::move(added); });
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(*result) << result->error().message;
  EXPECT_FALSE((*result)->keys_known);
  auto stored = contacts_->FindByIdentity(bob_.account_id, mesh::ContactIdKind::Account);
  ASSERT_TRUE(stored && *stored);
  const ContactRelayList relays = ContactRelays(**stored, std::nullopt);
  EXPECT_EQ(relays.origins, (std::vector<std::string>{"https://relay.example/api/relay"}));
  ASSERT_EQ(relays.relays.size(), 1u);
  EXPECT_EQ(relays.relays[0].relay_id, kLocatorRelayId)
      << "a first send is signed for what the certificate of the locator's relay id proves";
  EXPECT_FALSE(relays.from_card);

  // Its card arrives: the card's list is the contact's from then on.
  const AccountCard card = SignedCard(bob_, test::Devices({"QmBobPhone"}));
  ASSERT_TRUE(exchange_->Add(Shared(DumpJson(AccountCardToJson(card))), kNow));
  auto kept = keys_->Kept(bob_.account_id);
  ASSERT_TRUE(kept && *kept);
  EXPECT_TRUE(ContactRelays(**stored, **kept).from_card);
}

// A QR code naming a relay on this device or a private network: a release build neither keeps nor asks it.
TEST_F(ContactCardExchangeTest, ALocatorsRelayAtALocalAddressIsLeftOutUnlessADeveloperBuildAllowsIt) {
  exchange_->SetCardFetcher([](const std::string&, const std::string&, std::function<void(Roe<PeerCardRecord>)> done) {
    done(Error("not reached"));
  });
  exchange_->SetBlockingPost([](std::function<void()> task) { task(); });
  std::vector<std::string> asked;
  std::vector<bool> public_only;
  exchange_->SetStoredCardFetch(
      [&](const std::string& origin, const std::string&, const bool only_public) -> Roe<std::optional<Object>> {
        asked.push_back(origin);
        public_only.push_back(only_public);
        return std::optional<Object>{};
      });
  const auto add = [this](const std::string& relay) {
    std::optional<Roe<ContactCardExchange::LocatorAdded>> result;
    exchange_->AddFromLocator(ContactLocator{.account_id = bob_.account_id,
                                             .devices = {"QmBobPhone"},
                                             .relay = {.origin = relay, .relay_id = kLocatorRelayId}},
                              [&](Roe<ContactCardExchange::LocatorAdded> added) { result = std::move(added); });
    EXPECT_TRUE(result.has_value() && *result);
    auto stored = contacts_->FindByIdentity(bob_.account_id, mesh::ContactIdKind::Account);
    return stored && *stored ? (*stored)->remote.locator_relay : std::string("missing");
  };
  EXPECT_EQ(add("https://192.168.1.5/api/relay"), "") << "the person is added, the relay left out";
  EXPECT_TRUE(asked.empty()) << "and not asked for the card";

  exchange_->SetLocalRelaysAllowed(true);
  EXPECT_EQ(add("https://192.168.1.5/api/relay"), "https://192.168.1.5/api/relay");
  EXPECT_EQ(asked, (std::vector<std::string>{"https://192.168.1.5/api/relay"}));
  EXPECT_EQ(public_only, (std::vector<bool>{false})) << "the lab's: asked wherever it is";

  exchange_->SetLocalRelaysAllowed(false);
  EXPECT_EQ(add("https://relay.example/api/relay"), "https://relay.example/api/relay");
  EXPECT_EQ(public_only, (std::vector<bool>{false, true})) << "a release build asks it over a public address only";
}

TEST_F(ContactCardExchangeTest, NoDeviceReachedTheLocatorsRelayGivesTheCard) {
  const AccountCard card = SignedCard(bob_, test::Devices({"QmBobPhone"}));
  exchange_->SetCardFetcher([](const std::string&, const std::string&, std::function<void(Roe<PeerCardRecord>)> done) {
    done(Error("not reached"));
  });
  exchange_->SetBlockingPost([](std::function<void()> task) { task(); });
  std::vector<std::string> asked;
  exchange_->SetStoredCardFetch(
      [&](const std::string& origin, const std::string& account_id, bool) -> Roe<std::optional<Object>> {
        asked.push_back(origin);
        EXPECT_EQ(account_id, bob_.account_id);
        return std::optional<Object>(AccountCardToJson(card));
      });
  std::optional<Roe<ContactCardExchange::LocatorAdded>> result;
  exchange_->AddFromLocator(
      ContactLocator{.account_id = bob_.account_id,
                     .devices = {"QmBobPhone"},
                     .relay = {.origin = "https://relay.example/api/relay", .relay_id = kLocatorRelayId}},
      [&](Roe<ContactCardExchange::LocatorAdded> added) { result = std::move(added); });
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(*result) << result->error().message;
  EXPECT_TRUE((*result)->keys_known) << "the card Bob registered on his relay";
  EXPECT_EQ(asked, (std::vector<std::string>{"https://relay.example/api/relay"}));
}

TEST_F(ContactCardExchangeTest, ARefreshAsksTheDevicesEvenWhenACardIsKept) {
  const AccountCard card = SignedCard(bob_, test::Devices({"QmBobPhone"}));
  auto contact = exchange_->Add(Shared(DumpJson(AccountCardToJson(card))), kNow);
  ASSERT_TRUE(contact);
  std::vector<std::string> asked;
  exchange_->SetCardFetcher(
      [&](const std::string& peer_id, const std::string&, std::function<void(Roe<PeerCardRecord>)> done) {
        asked.push_back(peer_id);
        done(keys_->AddAccountCard(card, kNow, "device"));
      });
  bool refetched = true;
  exchange_->RefreshIfMissing(*contact, [&](bool kept) { refetched = kept; });
  EXPECT_FALSE(refetched);
  EXPECT_TRUE(asked.empty()) << "a kept card is not asked for again on its own";

  std::optional<ContactCardExchange::DeviceAsk> outcome;
  exchange_->AskDevices(*contact, [&](ContactCardExchange::DeviceAsk ask) { outcome = ask; });
  ASSERT_TRUE(outcome.has_value());
  EXPECT_EQ(*outcome, ContactCardExchange::DeviceAsk::Kept);
  EXPECT_EQ(asked, (std::vector<std::string>{test::PeerIdOf("QmBobPhone")})) << "the kept card's device";
}

TEST_F(ContactCardExchangeTest, ARefreshPressedAgainAtOnceDoesNotAskTheDevicesAgain) {
  const AccountCard card = SignedCard(bob_, test::Devices({"QmBobPhone"}));
  auto contact = exchange_->Add(Shared(DumpJson(AccountCardToJson(card))), kNow);
  ASSERT_TRUE(contact);
  int asks = 0;
  exchange_->SetCardFetcher([&](const std::string&, const std::string&, std::function<void(Roe<PeerCardRecord>)> done) {
    ++asks;
    done(Error("not reached"));
  });
  std::vector<ContactCardExchange::DeviceAsk> outcomes;
  exchange_->AskDevices(*contact, [&](ContactCardExchange::DeviceAsk ask) { outcomes.push_back(ask); });
  exchange_->AskDevices(*contact, [&](ContactCardExchange::DeviceAsk ask) { outcomes.push_back(ask); });
  EXPECT_EQ(asks, 1);
  EXPECT_EQ(outcomes, (std::vector<ContactCardExchange::DeviceAsk>{ContactCardExchange::DeviceAsk::NotReached,
                                                                   ContactCardExchange::DeviceAsk::NotReached}))
      << "the last ask's outcome stands";
}

TEST_F(ContactCardExchangeTest, ARefreshOfAContactWithNoAccountAsksNoDevice) {
  Contact contact;
  contact.remote.ids = {{mesh::ContactIdKind::PeerId, "QmSomeDevice", true}};
  std::optional<ContactCardExchange::DeviceAsk> outcome;
  exchange_->AskDevices(contact, [&](ContactCardExchange::DeviceAsk ask) { outcome = ask; });
  ASSERT_TRUE(outcome.has_value());
  EXPECT_EQ(*outcome, ContactCardExchange::DeviceAsk::NoDevice);
}

} // namespace
} // namespace pbr
