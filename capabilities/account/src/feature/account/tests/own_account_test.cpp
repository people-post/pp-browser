// Our own account (capability-repos CR029 2c): before messaging is built nothing of ours is there and what is asked
// says so; with our card (people's OwnCards over a fresh account) this device is the main and only one, and our
// registrations carry the card; linking a device needs a registered main device, and the digits shown for an offer are
// the offer's; both device listeners hear a change; our devices are announced to our contacts' accounts only while
// messaging is up; a device's name never reaches the logs. No AppRuntime: what is posted to a worker does not run.
#include "feature/account/OwnAccount.h"

#include "domain/peers/AccountKeyResolver.h"
#include "feature/account/AccountLockerWorkflow.h"
#include "feature/account/ProviderRegistrations.h"
#include "feature/delivery/RelayAccess.h"
#include "foundation/crypto/CryptoConstants.h"
#include "foundation/crypto/LinkHandshake.h"
#include "lib/people/PeerKemKeyStore.h"
#include "lib/people/PeerSigningKeyStore.h"
#include "lib/people/testing/InMemoryPeerCards.h"
#include "common/Logger.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "common/MeshAlias.h"
#include "common/PbrCompat.h"

namespace pbr {
namespace {

/** Collects every line of the loggers it is added to (handlers cannot be removed: kept for the process). */
struct Lines : logging::Handler {
  void emit(logging::Level, const std::string&, const std::string& message) override {
    std::lock_guard lock(mu);
    all += message + "\n";
  }
  std::string Text() {
    std::lock_guard lock(mu);
    return all;
  }
  void Clear() {
    std::lock_guard lock(mu);
    all.clear();
  }
  std::mutex mu;
  std::string all;
};

std::shared_ptr<Lines> CapturedLines() {
  static const std::shared_ptr<Lines> lines = []() {
    auto made = std::make_shared<Lines>();
    for (const char* channel : {"OwnAccount", "AccountLocker"}) {
      logging::getLogger(channel).addHandler(made);
    }
    return made;
  }();
  lines->Clear();
  return lines;
}

/** No directory: the key resolver never looks anyone up here. */
class NoDirectory : public mesh::IDirectoryClient {
public:
  Roe<std::vector<mesh::DirectoryHit>> SearchPeople(const std::string&) override { return Error("none"); }
  Roe<mesh::DirectoryHit> LookupByAccount(const std::string&) override { return Error("none"); }
};

class OwnAccountTest : public ::testing::Test {
protected:
  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() /
           ("pp_own_account_" + std::to_string(reinterpret_cast<uintptr_t>(this)));
    std::filesystem::remove_all(dir_);
    std::filesystem::create_directories(dir_);
    identity_ = std::make_unique<IdentityStore>(dir_.string(), "test-profile");
    ASSERT_TRUE(static_cast<bool>(identity_->SetDek(ByteVector(kDataEncryptionKeySize, 7))));
    ASSERT_TRUE(static_cast<bool>(identity_->LoadOrCreate()));
    contacts_ = std::make_unique<ContactsStore>(dir_.string());
    cards_ = std::make_unique<InMemoryPeerCards>();
    keys_ = std::make_unique<AccountKeyResolver>(signing_, kem_, *cards_, directory_);
    own_ = std::make_unique<OwnCards>(*identity_, *keys_);
  }
  void TearDown() override {
    account_.SetPorts({}); // nothing of the fixture is reached once it goes
    locker_.reset();
    own_.reset();
    keys_.reset();
    cards_.reset();
    contacts_.reset();
    identity_.reset();
    std::filesystem::remove_all(dir_);
  }

  /** Messaging up with our card, as the hub answers once unlocked. */
  void Ready() {
    account_.SetPorts({.initialized = []() { return true; },
                       .messaging_ready = [this]() { return messaging_ready_; },
                       .identity = [this]() { return identity_.get(); },
                       .contacts = [this]() { return contacts_.get(); },
                       .own_cards = [this]() { return own_.get(); },
                       .account_keys = [this]() { return keys_.get(); },
                       .notify_contacts_of_devices =
                           [this](const std::vector<std::string>& accounts) { announced_.push_back(accounts); },
                       .locker = [this]() { return locker_.get(); },
                       .publish_locker_soon = [this]() { ++locker_publishes_; }});
  }

  void Registered() {
    LocalIdentity identity = identity_->Get().value();
    identity.registered = true;
    identity.registration_expires_at = "2099-01-01T00:00:00.000Z";
    ASSERT_TRUE(static_cast<bool>(identity_->Update(identity)));
  }

  /** A contact the address book knows by its Account ID. */
  void AddContact(const std::string& account_id) {
    mesh::DirectoryHit hit;
    hit.hit_id = account_id;
    hit.account_id = account_id;
    hit.nickname = "someone";
    hit.ids = {{mesh::ContactIdKind::Account, account_id, true}};
    auto added = contacts_->AddFromDirectoryHit(hit);
    ASSERT_TRUE(static_cast<bool>(added)) << added.error().message;
  }

  std::filesystem::path dir_;
  std::unique_ptr<IdentityStore> identity_;
  std::unique_ptr<ContactsStore> contacts_;
  PeerSigningKeyStore signing_;
  PeerKemKeyStore kem_;
  NoDirectory directory_;
  std::unique_ptr<InMemoryPeerCards> cards_;
  std::unique_ptr<AccountKeyResolver> keys_;
  std::unique_ptr<OwnCards> own_;
  std::unique_ptr<AccountLockerWorkflow> locker_;
  bool messaging_ready_ = true;
  std::vector<std::vector<std::string>> announced_;
  int locker_publishes_ = 0;
  RelayAccess relays_;
  ProviderRegistrations registrations_{relays_};
  OwnAccount account_{relays_, registrations_};
};

TEST_F(OwnAccountTest, BeforeMessagingNothingOfOursIsThere) {
  auto devices = account_.OwnDevices();
  ASSERT_FALSE(static_cast<bool>(devices));
  EXPECT_EQ(devices.error().message, "Messaging is not ready");
  EXPECT_TRUE(account_.IsMainDevice()) << "no card yet: nothing says another device is the main one";
  EXPECT_FALSE(account_.OnlyDeviceOnAccount());
  EXPECT_FALSE(account_.RegistrationCard().account_card.has_value()) << "no card to carry";
  EXPECT_FALSE(account_.SetCardRelays());
  EXPECT_TRUE(account_.OwnDeviceNames().empty());
  for (const Roe<void>& refused :
       {account_.CheckCanLinkDevice(), account_.RenameOwnDevice("peer:x", "x"), account_.RemoveOwnDevice("peer:x"),
        account_.MakeMainDevice("peer:x"), account_.StartNewDeviceList(),
        account_.ImportLinkReply("pp-browser-link-reply:x", SecretText("1234"))}) {
    ASSERT_FALSE(static_cast<bool>(refused));
    EXPECT_EQ(refused.error().message, "Messaging is not ready");
  }
  const OwnCardAnswers answers = account_.AskOurRelaysForOwnCard("acct");
  EXPECT_EQ(answers.answered, 0);
  EXPECT_EQ(answers.unreached, 0);
  EXPECT_TRUE(answers.cards.empty()) << "no directory to ask";
  account_.ExpectDeviceJoin(1); // no card of ours: nothing to expect a join on
  account_.AnnounceOwnDevicesToContacts();
  EXPECT_TRUE(announced_.empty());
}

TEST_F(OwnAccountTest, WithOurCardThisDeviceIsTheMainAndOnlyOneAndTheRegistrationsCarryIt) {
  Ready();
  auto devices = account_.OwnDevices();
  ASSERT_TRUE(static_cast<bool>(devices)) << devices.error().message;
  auto card = own_->Card(1'761'235'200'000);
  ASSERT_TRUE(static_cast<bool>(card)) << card.error().message;
  devices = account_.OwnDevices();
  ASSERT_TRUE(static_cast<bool>(devices));
  ASSERT_EQ(devices->devices.size(), 1U);
  EXPECT_EQ(devices->devices.front().peer_id, devices->self_peer_id);
  EXPECT_TRUE(account_.IsMainDevice());
  EXPECT_TRUE(account_.OnlyDeviceOnAccount());
  const RegistrationPublishOpts carried = account_.RegistrationCard();
  ASSERT_TRUE(carried.account_card.has_value());
}

TEST_F(OwnAccountTest, LinkingNeedsARegisteredMainDeviceAndShowsTheOffersDigits) {
  Ready();
  ASSERT_TRUE(static_cast<bool>(own_->Card(1'761'235'200'000)));
  auto unregistered = account_.CheckCanLinkDevice();
  ASSERT_FALSE(static_cast<bool>(unregistered));
  EXPECT_EQ(unregistered.error().message, "Local account not registered on the relay");
  Registered();
  ASSERT_TRUE(static_cast<bool>(account_.CheckCanLinkDevice()));

  auto unreadable = account_.LinkOfferCode("nothing of a link here");
  ASSERT_FALSE(static_cast<bool>(unreadable));
  EXPECT_EQ(unreadable.error().message, "link: no new device's code in what was given");
  auto shown = account_.BeginLinkOffer(); // as a new device would show it
  ASSERT_TRUE(static_cast<bool>(shown)) << shown.error().message;
  auto code = account_.LinkOfferCode(shown->text);
  ASSERT_TRUE(static_cast<bool>(code)) << code.error().message;
  EXPECT_EQ(*code, shown->code) << "the same digits on both devices";
  account_.ForgetLinkOffer();
}

TEST_F(OwnAccountTest, BothDeviceListenersHearAChangeAndTheWatchClears) {
  int listed = 0;
  int watched = 0;
  account_.SetOnOwnDevicesChanged([&listed]() { ++listed; });
  account_.SetDeviceRemovedWatch([&watched]() { ++watched; });
  account_.NotifyOwnDevicesChanged();
  EXPECT_EQ(listed, 1);
  EXPECT_EQ(watched, 1);
  account_.SetDeviceRemovedWatch(nullptr);
  account_.NotifyOwnDevicesChanged();
  EXPECT_EQ(listed, 2);
  EXPECT_EQ(watched, 1);
  account_.SetOnOwnDevicesChanged(nullptr);
}

TEST_F(OwnAccountTest, OurDevicesAreAnnouncedToOurContactsAccountsWhileMessagingIsUp) {
  Ready();
  AddContact("acct-alice");
  AddContact("acct-bob");
  account_.AnnounceOwnDevicesToContacts();
  ASSERT_EQ(announced_.size(), 1U);
  std::vector<std::string> accounts = announced_.front();
  std::sort(accounts.begin(), accounts.end());
  EXPECT_EQ(accounts, (std::vector<std::string>{"acct-alice", "acct-bob"}));
  messaging_ready_ = false;
  account_.AnnounceOwnDevicesToContacts();
  EXPECT_EQ(announced_.size(), 1U) << "messaging down: nothing is sent";
}

TEST_F(OwnAccountTest, ADevicesNameIsKeptAndPublishedButNeverLogged) {
  auto capture = CapturedLines();
  Ready();
  ASSERT_TRUE(static_cast<bool>(own_->Card(1'761'235'200'000)));
  locker_ = std::make_unique<AccountLockerWorkflow>(
      *identity_, *contacts_,
      AccountLockerWorkflow::Sources{.own_devices = [this]() { return own_->Devices(); },
                                     .own_system_name = []() { return std::string("ZZ-NAME-MARKER system"); }});
  const std::string self = account_.OwnDevices().value().self_peer_id;
  ASSERT_TRUE(static_cast<bool>(account_.RenameOwnDevice(self, "ZZ-NAME-MARKER mine")));
  EXPECT_EQ(locker_publishes_, 1) << "the locker keeps the names";
  bool named = false;
  for (const DeviceNameEntry& entry : account_.OwnDeviceNames()) {
    named = named || (entry.peer_id == self && entry.name == "ZZ-NAME-MARKER mine");
  }
  EXPECT_TRUE(named);
  ASSERT_TRUE(static_cast<bool>(account_.RenameOwnDevice(self, "   "))) << "an empty name is a cancel";
  EXPECT_EQ(locker_publishes_, 1) << "nothing written, nothing published";
  auto refused = account_.RemoveOwnDevice(self); // the master cannot take itself off: refused, not logged
  EXPECT_FALSE(static_cast<bool>(refused));
  account_.SyncLockerThenAnnounceOwnDevices(); // the locker publishes (no provider: it says why) then the announce
  EXPECT_FALSE(capture->Text().empty()) << "the capture saw the locker's lines";
  EXPECT_EQ(capture->Text().find("ZZ-NAME-MARKER"), std::string::npos);
}

} // namespace
} // namespace pbr
