// The people we know (capability-repos CR029 2c): before the profile opens nothing is there and nothing is asked; a
// contact's photo is fetched once at a time and a failed one waits kIconFetchRetryAfter before the next try; a sweep of
// the contacts' profiles looks one up at a time, kSweepGap apart, skips fresh ones at once and stops when the owner
// shuts down; a directory hit names a contact that has none; cards are asked at the http directories the settings name,
// once each; the directory's card for our own account is not kept as another's, and after Unwire none is; a contact's
// nickname never reaches the logs. Its work runs on the test's queues (Runner), one task at a time, on this thread.
#include "feature/account/KnownPeople.h"

#include "domain/peers/AccountKeyResolver.h"
#include "feature/delivery/RelayAccess.h"
#include "foundation/crypto/CryptoConstants.h"
#include "lib/delivery/BackendClientSet.h"
#include "lib/net/OrgBackendClientsImpl.h"
#include "lib/people/PeerKemKeyStore.h"
#include "lib/people/PeerSigningKeyStore.h"
#include "lib/people/ProfileIconCache.h"
#include "lib/people/testing/InMemoryPeerCards.h"
#include "common/Logger.h"
#include "common/Utilities.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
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
    logging::getLogger("KnownPeople").addHandler(made);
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

/** Our relays' directory: counts the lookups and answers each with the account's hit under `nickname`. */
class CountingDirectory : public mesh::IDirectoryClient {
public:
  Roe<std::vector<mesh::DirectoryHit>> SearchPeople(const std::string&) override {
    return std::vector<mesh::DirectoryHit>{};
  }
  Roe<mesh::DirectoryHit> LookupByAccount(const std::string& account_id) override {
    looked_up.push_back(account_id);
    mesh::DirectoryHit hit;
    hit.hit_id = account_id;
    hit.account_id = account_id;
    hit.nickname = nickname;
    hit.ids = {{mesh::ContactIdKind::Account, account_id, true}};
    return hit;
  }

  std::vector<std::string> looked_up;
  std::string nickname = "Looked up";
};

constexpr int64_t kLongAgoMs = 1;
constexpr const char* kMarker = "ZZ-NAME-MARKER";

class KnownPeopleTest : public ::testing::Test {
protected:
  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() /
           ("pp_known_people_" + std::to_string(reinterpret_cast<uintptr_t>(this)));
    std::filesystem::remove_all(dir_);
    std::filesystem::create_directories(dir_);
    identity_ = std::make_unique<IdentityStore>(dir_.string(), "test-profile");
    ASSERT_TRUE(static_cast<bool>(identity_->SetDek(ByteVector(kDataEncryptionKeySize, 7))));
    ASSERT_TRUE(static_cast<bool>(identity_->LoadOrCreate()));
    contacts_ = std::make_unique<ContactsStore>(dir_.string());
    cards_ = std::make_unique<InMemoryPeerCards>();
    keys_ = std::make_unique<AccountKeyResolver>(signing_, kem_, *cards_, no_directory_);
    relays_.Directory().SetBackend(directory_);
    people_.SetRunner(
        {.running = [this]() { return running_; },
         .post_background = [this](std::function<void()> task) { background_.push_back(std::move(task)); },
         .post_ui = [this](std::function<void()> task) { ui_.push_back(std::move(task)); },
         .run_after = [this](std::chrono::milliseconds delay,
                             std::function<void()> task) { timers_.push_back({delay, std::move(task)}); },
         .now = [this]() { return now_; },
         .fetch_icon = [this](const std::string& profile_dir, const std::string& key,
                              const mesh::ProfileIconRef& icon) -> Roe<void> {
           fetched_.push_back(key);
           if (!fetch_ok_) {
             return Error("offline");
           }
           return SaveProfileIconCache(profile_dir, {1, 2, 3}, "png",
                                       ProfileIconCacheMeta{.url = icon.url, .blob_id = icon.blob_id}, key);
         }});
  }
  void TearDown() override {
    people_.UnwireCardReaders();
    people_.Close();
    people_.SetPorts({}); // nothing of the fixture is reached once it goes
    relays_.Directory().SetBackend(nullptr);
    keys_.reset();
    cards_.reset();
    contacts_.reset();
    identity_.reset();
    std::filesystem::remove_all(dir_);
  }

  /** The profile open, as the hub answers once initialized. */
  void Open() {
    people_.SetPorts({.stopping = [this]() { return stopping_; },
                      .identity = [this]() { return identity_.get(); },
                      .contacts = [this]() { return contacts_.get(); },
                      .account_keys = [this]() { return keys_.get(); },
                      .directories = [this]() { return directories_; },
                      .peer_icons_changed = [this]() { ++redraws_; }});
    people_.Open(*contacts_, *keys_, dir_.string(), false);
  }

  /** A contact the address book knows by its Account ID, its last directory answer at `fetched_at`. */
  Contact AddContact(const std::string& account_id, const int64_t fetched_at = kLongAgoMs,
                     const std::string& nickname = "someone") {
    mesh::DirectoryHit hit;
    hit.hit_id = account_id;
    hit.account_id = account_id;
    hit.nickname = nickname;
    hit.ids = {{mesh::ContactIdKind::Account, account_id, true}};
    hit.icon = mesh::ProfileIconRef{"https://cdn.example/avatars/" + account_id + ".png", "blob-1", ""};
    auto added = contacts_->AddFromDirectoryHit(hit);
    EXPECT_TRUE(static_cast<bool>(added)) << added.error().message;
    Contact contact = *added;
    contact.remote.fetched_at = fetched_at;
    auto stored = contacts_->Upsert(contact);
    EXPECT_TRUE(static_cast<bool>(stored)) << stored.error().message;
    return *stored;
  }

  /** Runs the background tasks queued, and those they queue, one at a time; false past the budget. */
  bool RunBackground() {
    for (int budget = 100; !background_.empty(); --budget) {
      if (budget == 0) {
        return false;
      }
      std::function<void()> task = std::move(background_.front());
      background_.pop_front();
      task();
    }
    return true;
  }
  void RunUi() {
    while (!ui_.empty()) {
      std::function<void()> task = std::move(ui_.front());
      ui_.pop_front();
      task();
    }
  }
  /** Fires the oldest timer (its delay in `delay`); false when none is set. */
  bool FireTimer(std::chrono::milliseconds* delay) {
    if (timers_.empty()) {
      return false;
    }
    auto [after, task] = std::move(timers_.front());
    timers_.pop_front();
    *delay = after;
    task();
    return true;
  }

  std::filesystem::path dir_;
  std::unique_ptr<IdentityStore> identity_;
  std::unique_ptr<ContactsStore> contacts_;
  PeerSigningKeyStore signing_;
  PeerKemKeyStore kem_;
  NoDirectory no_directory_;
  std::shared_ptr<CountingDirectory> directory_ = std::make_shared<CountingDirectory>();
  std::unique_ptr<InMemoryPeerCards> cards_;
  std::unique_ptr<AccountKeyResolver> keys_;
  DirectoryConfig directories_;
  bool running_ = true;
  bool stopping_ = false;
  bool fetch_ok_ = false;
  std::chrono::steady_clock::time_point now_{std::chrono::hours(1000)};
  std::vector<std::string> fetched_;
  int redraws_ = 0;
  std::deque<std::function<void()>> background_;
  std::deque<std::function<void()>> ui_;
  std::deque<std::pair<std::chrono::milliseconds, std::function<void()>>> timers_;
  RelayAccess relays_;
  KnownPeople people_{relays_};
};

TEST_F(KnownPeopleTest, BeforeTheProfileOpensNothingIsThereAndNothingIsAsked) {
  const Contact contact = AddContact("account:ada");
  EXPECT_EQ(people_.Cards(), nullptr);
  EXPECT_EQ(people_.ContactRelay(contact), ContactRelayView{});
  EXPECT_FALSE(people_.RefreshContact(contact.id, [](const ContactRefreshResult&) {}));
  EXPECT_EQ(people_.KeptCardNickname("account:ada"), "");
  EXPECT_EQ(people_.IdentityIconLocalPath("account:ada"), "") << "no address book";
  people_.RefreshContactProfileIfStale(contact.id);
  people_.RefreshStaleContactProfiles();
  EXPECT_TRUE(background_.empty()) << "no profile refresh before Open";

  Open();
  ASSERT_NE(people_.Cards(), nullptr);
  running_ = false; // the runtime stopped: nothing new is queued
  people_.RefreshStaleContactProfiles();
  people_.RefreshContactProfileIfStale(contact.id);
  EXPECT_FALSE(people_.RefreshContact(contact.id, [](const ContactRefreshResult&) {}));
  EXPECT_TRUE(background_.empty());

  people_.Close();
  EXPECT_EQ(people_.Cards(), nullptr);
}

TEST_F(KnownPeopleTest, APhotoIsFetchedOnceAtATimeAndAFailedOneWaitsBeforeTheNextTry) {
  Open();
  const Contact contact = AddContact("account:ada");
  people_.EnsureContactIconCached(contact);
  people_.EnsureContactIconCached(contact); // the chats list asks on every refresh
  EXPECT_EQ(background_.size(), 1u) << "one fetch in flight per photo";
  ASSERT_TRUE(RunBackground());
  EXPECT_EQ(fetched_.size(), 1u);
  RunUi();
  EXPECT_EQ(redraws_, 0) << "nothing fetched: nothing to redraw";

  people_.EnsureContactIconCached(contact);
  now_ += KnownPeople::kIconFetchRetryAfter - std::chrono::seconds(1);
  people_.EnsureContactIconCached(contact);
  EXPECT_TRUE(background_.empty()) << "a failed photo is not asked again before kIconFetchRetryAfter";

  now_ += std::chrono::seconds(1);
  fetch_ok_ = true;
  people_.EnsureContactIconCached(contact);
  ASSERT_TRUE(RunBackground());
  EXPECT_EQ(fetched_.size(), 2u) << "asked again once the wait passed";
  RunUi();
  EXPECT_EQ(redraws_, 1) << "fetched: the pages redraw";
  EXPECT_NE(people_.ContactIconLocalPath(contact), "");
  EXPECT_EQ(people_.IdentityIconLocalPath("account:ada"), people_.ContactIconLocalPath(contact));

  people_.EnsureContactIconCached(contact); // a success clears the wait; the cached photo needs no fetch
  ASSERT_TRUE(RunBackground());
  RunUi();
  EXPECT_EQ(fetched_.size(), 2u);
  EXPECT_EQ(redraws_, 1);
}

TEST_F(KnownPeopleTest, ASweepLooksUpOneContactAtATimeSpacedOutAndSkipsFreshOnes) {
  Open();
  AddContact("account:ada");
  AddContact("account:bob", util::NowUnixMs()); // fresh: no lookup, the next at once
  AddContact("account:cat");
  people_.RefreshStaleContactProfiles();
  ASSERT_TRUE(RunBackground());
  ASSERT_EQ(directory_->looked_up.size(), 1u) << "one lookup per step";

  // The address book's order decides whether the fresh contact is passed over in a step or ends the sweep's last one.
  std::chrono::milliseconds delay{0};
  int steps = 1;
  for (; steps < 5 && FireTimer(&delay); ++steps) {
    EXPECT_EQ(delay, KnownPeople::kSweepGap) << "the next step waits";
    const size_t before = directory_->looked_up.size();
    ASSERT_TRUE(RunBackground());
    EXPECT_LE(directory_->looked_up.size(), before + 1) << "one lookup per step";
  }
  EXPECT_LE(steps, 3) << "three contacts: at most three steps";
  EXPECT_TRUE(timers_.empty()) << "the last contact asked: the sweep ends";
  EXPECT_EQ(directory_->looked_up.size(), 2u);

  std::vector<std::string> looked_up = directory_->looked_up;
  std::sort(looked_up.begin(), looked_up.end());
  EXPECT_EQ(looked_up, (std::vector<std::string>{"account:ada", "account:cat"})) << "the fresh contact is not asked";
  RunUi();
  EXPECT_EQ(redraws_, 2) << "each answer's new name shows on an open page";
}

TEST_F(KnownPeopleTest, ASweepStopsWhenTheOwnerShutsDown) {
  Open();
  AddContact("account:ada");
  AddContact("account:bob");
  AddContact("account:cat");
  people_.RefreshStaleContactProfiles();
  ASSERT_TRUE(RunBackground());
  ASSERT_EQ(directory_->looked_up.size(), 1u);

  stopping_ = true;
  std::chrono::milliseconds delay{0};
  ASSERT_TRUE(FireTimer(&delay));
  ASSERT_TRUE(RunBackground());
  EXPECT_EQ(directory_->looked_up.size(), 1u) << "quitting: no new lookup";
  EXPECT_FALSE(FireTimer(&delay)) << "and nothing queued behind the teardown";
}

TEST_F(KnownPeopleTest, ADirectoryHitNamesAContactThatHasNoneAndItsPhotoIsFetched) {
  Open();
  Contact contact = AddContact("account:ada", kLongAgoMs, "");
  mesh::DirectoryHit hit;
  hit.hit_id = "account:ada";
  hit.account_id = "account:ada";
  hit.nickname = "Ada";
  hit.ids = {{mesh::ContactIdKind::Account, "account:ada", true}};
  hit.icon = mesh::ProfileIconRef{"https://cdn.example/avatars/ada-2.png", "blob-2", ""};
  fetch_ok_ = true;
  people_.OnDirectoryHitCached(hit);
  EXPECT_EQ((*contacts_->Get(contact.id))->remote.nickname, "Ada");
  ASSERT_TRUE(RunBackground());
  EXPECT_EQ(fetched_.size(), 1u) << "the hit's photo";
  RunUi();
  EXPECT_EQ(redraws_, 1);

  hit.nickname = "Someone else";
  people_.OnDirectoryHitCached(hit);
  EXPECT_EQ((*contacts_->Get(contact.id))->remote.nickname, "Ada") << "a name it has is kept";
}

TEST_F(KnownPeopleTest, CardsAreAskedAtTheHttpDirectoriesTheSettingsNameOnceEach) {
  Open();
  EXPECT_TRUE(people_.CardDirectories().empty()) << "no relay of ours, no directory";
  directories_.providers = {{.base_url = "https://dir.example"},
                            {.base_url = "https://mesh.example", .transport = "amp"},
                            {.base_url = "https://dir.example/"},
                            {.base_url = ""},
                            {.base_url = "https://other.example", .transport = "http"}};
  EXPECT_EQ(people_.CardDirectories(), (std::vector<std::string>{"https://dir.example", "https://other.example"}));
}

TEST_F(KnownPeopleTest, OurOwnDirectoryCardIsNotKeptAsAnothersAndAfterUnwireNoneIs) {
  Open();
  people_.WireCardReaders();
  auto lines = CapturedLines();
  const std::string own = identity_->Get()->account_id;
  Object card;
  card.set("nickname", std::string(kMarker));
  relays_.Clients().DirectoryCards().Give(own, card);
  EXPECT_EQ(lines->Text(), "") << "our own card is OwnCards': not even tried";

  relays_.Clients().DirectoryCards().Give("account:ada", card);
  EXPECT_NE(lines->Text().find("a directory's card for account:ada not kept"), std::string::npos)
      << "a card that does not verify is not kept";
  EXPECT_EQ(lines->Text().find(kMarker), std::string::npos) << "its nickname never reaches the logs";

  people_.UnwireCardReaders();
  lines->Clear();
  relays_.Clients().DirectoryCards().Give("account:ada", card);
  EXPECT_EQ(lines->Text(), "") << "unwired: no card reaches it";
}

TEST_F(KnownPeopleTest, AContactsNicknameNeverReachesTheLogs) {
  Open();
  auto lines = CapturedLines();
  directory_->nickname = std::string(kMarker) + " looked up";
  const Contact contact = AddContact("account:ada", kLongAgoMs, std::string(kMarker));
  people_.RefreshContactProfileIfStale(contact.id);
  ASSERT_TRUE(RunBackground());
  ASSERT_EQ(directory_->looked_up.size(), 1u);
  mesh::DirectoryHit hit;
  hit.hit_id = "account:ada";
  hit.account_id = "account:ada";
  hit.nickname = std::string(kMarker) + " hit";
  hit.ids = {{mesh::ContactIdKind::Account, "account:ada", true}};
  people_.OnDirectoryHitCached(hit);
  people_.EnsureContactIconCached(**contacts_->Get(contact.id));
  ASSERT_TRUE(RunBackground());
  RunUi();
  EXPECT_EQ(lines->Text().find(kMarker), std::string::npos);
}

} // namespace
} // namespace pbr
