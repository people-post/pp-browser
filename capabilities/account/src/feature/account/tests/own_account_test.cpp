// Our own account (capability-repos CR029 2c): before messaging is built nothing of ours is there and what is asked
// says so; with our card (people's OwnCards over a fresh account) this device is the main and only one, and our
// registrations carry the card; linking a device needs a registered main device, and the digits shown for an offer are
// the offer's; both device listeners hear a change; our devices are announced to our contacts' accounts only while
// messaging is up; a device's name never reaches the logs. The locker opens and closes with messaging and gives our
// relays with our card's issue time; a run with nothing restored hands no grant on and announces nothing; the Me page's
// view, the nickname, the photo and our locator say what they did. No AppRuntime: what is posted does not run.
#include "feature/account/OwnAccount.h"

#include "domain/peers/AccountKeyResolver.h"
#include "feature/account/AccountLockerWorkflow.h"
#include "foundation/error/AppError.h"
#include "lib/account/ContactLocator.h"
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
    account_.CloseLocker();
    account_.Close();
    account_.SetPorts({}); // nothing of the fixture is reached once it goes
    own_.reset();
    keys_.reset();
    cards_.reset();
    contacts_.reset();
    identity_.reset();
    std::filesystem::remove_all(dir_);
  }

  /** Messaging up with our card, as the hub answers once unlocked. */
  void Ready() {
    account_.SetPorts(
        {.initialized = []() { return true; },
         .messaging_ready = [this]() { return messaging_ready_; },
         .identity = [this]() { return identity_.get(); },
         .contacts = [this]() { return contacts_.get(); },
         .own_cards = [this]() { return own_.get(); },
         .account_keys = [this]() { return keys_.get(); },
         .notify_contacts_of_devices =
             [this](const std::vector<std::string>& accounts) { announced_.push_back(accounts); },
         .nudge_siblings = [this]() { ++nudges_; },
         .peer_cards = [this]() { return cards_.get(); },
         .system_device_name = []() { return std::string("ZZ-NAME-MARKER system"); },
         .take_grants = [this](const std::vector<AccountStateGrant>& grants,
                               bool look_up_keys) { grants_taken_.push_back({grants.size(), look_up_keys}); }});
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
  bool messaging_ready_ = true;
  std::vector<std::vector<std::string>> announced_;
  int nudges_ = 0;
  std::vector<std::pair<size_t, bool>> grants_taken_;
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
  EXPECT_EQ(account_.Locker(), nullptr);
  EXPECT_FALSE(account_.LoadProfileIdentityView().ready);
  EXPECT_TRUE(account_.TakeRestoredGroups().empty());
  for (const Roe<void>& refused :
       {account_.CheckCanLinkDevice(), account_.RenameOwnDevice("peer:x", "x"), account_.RemoveOwnDevice("peer:x"),
        account_.MakeMainDevice("peer:x"), account_.StartNewDeviceList(),
        account_.ImportLinkReply("pp-browser-link-reply:x", SecretText("1234")),
        account_.RestoreFromRecoveryPhrase(SecretText("words"), SecretText("1234"))}) {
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

TEST_F(OwnAccountTest, ADevicesNameIsKeptButNeverLogged) {
  auto capture = CapturedLines();
  Ready();
  ASSERT_TRUE(static_cast<bool>(own_->Card(1'761'235'200'000)));
  account_.OpenLocker(*identity_, *contacts_, dir_.string());
  const std::string self = account_.OwnDevices().value().self_peer_id;
  const auto name_of_self = [this, &self]() {
    for (const DeviceNameEntry& entry : account_.OwnDeviceNames()) {
      if (entry.peer_id == self) {
        return entry.name;
      }
    }
    return std::string();
  };
  ASSERT_TRUE(static_cast<bool>(account_.RenameOwnDevice(self, "ZZ-NAME-MARKER mine")));
  EXPECT_EQ(name_of_self(), "ZZ-NAME-MARKER mine") << "the locker keeps the names";
  ASSERT_TRUE(static_cast<bool>(account_.RenameOwnDevice(self, "   "))) << "an empty name is a cancel";
  EXPECT_EQ(name_of_self(), "ZZ-NAME-MARKER mine") << "nothing written";
  auto refused = account_.RemoveOwnDevice(self); // the master cannot take itself off: refused, not logged
  EXPECT_FALSE(static_cast<bool>(refused));
  account_.SyncLockerThenAnnounceOwnDevices(); // the locker publishes (no provider: it says why) then the announce
  EXPECT_FALSE(capture->Text().empty()) << "the capture saw the locker's lines";
  EXPECT_EQ(capture->Text().find("ZZ-NAME-MARKER"), std::string::npos);
}

TEST_F(OwnAccountTest, TheLockerOpensAndClosesWithMessagingAndGivesOurRelaysWithOurCardsIssueTime) {
  Ready();
  auto card = own_->Card(1'761'235'200'000);
  ASSERT_TRUE(static_cast<bool>(card)) << card.error().message;
  account_.OpenLocker(*identity_, *contacts_, dir_.string());
  ASSERT_NE(account_.Locker(), nullptr);
  account_.UseLockerClient(); // no locker client configured: the stand-in stays
  EXPECT_EQ(account_.LockerRelays().card_issued_at, card->issued_at) << "the card that lists them is ours";
  account_.CloseLocker();
  EXPECT_EQ(account_.Locker(), nullptr);
  EXPECT_TRUE(account_.OwnDeviceNames().empty());
  account_.PublishAccountLockerSoon(); // no locker: nothing is queued
}

TEST_F(OwnAccountTest, ARunWithNothingRestoredHandsNoGrantOnAndAnnouncesNothing) {
  Ready();
  AddContact("acct-alice");
  account_.ApplyRestoredGrantsThenAnnounce();
  ASSERT_EQ(grants_taken_.size(), 1U);
  EXPECT_EQ(grants_taken_.front().first, 0U);
  EXPECT_TRUE(grants_taken_.front().second) << "a restore's grants look their grantors' keys up";
  EXPECT_TRUE(announced_.empty()) << "only a restore announces this device";
  account_.ApplyRestoredCardFloors(); // nothing restored: no floor raised
  EXPECT_TRUE(account_.TakeRestoredGroups().empty());
}

TEST_F(OwnAccountTest, TheMePagesViewTheNicknameThePhotoAndOurLocatorSayWhatTheyDid) {
  account_.Open(dir_.string());
  account_.SetPorts({.identity = [this]() { return identity_.get(); }});
  EXPECT_TRUE(static_cast<bool>(account_.SaveProfileNickname("Nick"))) << "not open: nothing to save, no error";
  auto upload = account_.UploadProfileIcon(PreparedProfileIcon{});
  ASSERT_FALSE(static_cast<bool>(upload));
  EXPECT_EQ(upload.error().message, "Messaging hub not initialized");

  Ready();
  messaging_ready_ = false;
  auto locked = account_.SaveProfileNickname("Nick");
  ASSERT_FALSE(static_cast<bool>(locked));
  EXPECT_EQ(AppError::CategoryOf(locked.error()), ErrorCategory::Pin);
  EXPECT_EQ(locked.error().message, "Unlock profile PIN to save identity");
  for (const Roe<void>& refused : {account_.UploadProfileIcon(PreparedProfileIcon{}), account_.ClearProfileIcon()}) {
    ASSERT_FALSE(static_cast<bool>(refused));
    EXPECT_EQ(refused.error().message, "Unlock profile PIN to change profile icon");
  }
  EXPECT_FALSE(account_.LoadProfileIdentityView().ready);
  const std::string account_id = identity_->Get().value().account_id;
  EXPECT_TRUE(account_.OwnIconLocalPath(account_id).empty()) << "messaging down";

  messaging_ready_ = true;
  ASSERT_TRUE(static_cast<bool>(account_.SaveProfileNickname("Nick")));
  EXPECT_EQ(identity_->Get().value().nickname, "Nick") << "not registered: kept here only";
  for (const Roe<void>& refused : {account_.UploadProfileIcon(PreparedProfileIcon{}), account_.ClearProfileIcon()}) {
    ASSERT_FALSE(static_cast<bool>(refused));
    EXPECT_EQ(refused.error().message, "Blob client not configured");
  }
  EXPECT_EQ(nudges_, 0) << "nothing changed: our other devices are not nudged";
  EXPECT_TRUE(account_.OwnIconLocalPath(account_id).empty()) << "no photo of ours cached";
  EXPECT_TRUE(account_.OwnIconLocalPath("acct-someone-else").empty()) << "not ours: the hub looks in the address book";

  const ProfileIdentityView view = account_.LoadProfileIdentityView();
  EXPECT_TRUE(view.ready);
  EXPECT_EQ(view.nickname, "Nick");
  EXPECT_EQ(view.account_id, account_id);
  EXPECT_EQ(view.registered, "no");
  EXPECT_FALSE(view.profile_has_icon);
  auto locator = account_.OwnContactLocator();
  ASSERT_TRUE(static_cast<bool>(locator)) << locator.error().message;
  EXPECT_EQ(view.contact_locator, *locator);
  auto read = FindContactLocator(*locator);
  ASSERT_TRUE(static_cast<bool>(read)) << read.error().message;
  EXPECT_EQ(read->account_id, account_id);
  EXPECT_EQ(read->nickname, "Nick");
  EXPECT_EQ(read->devices.size(), 1U) << "this device";
  account_.RefreshOwnProfileIconSoon(); // no directory configured: nothing is asked
}

} // namespace
} // namespace pbr
