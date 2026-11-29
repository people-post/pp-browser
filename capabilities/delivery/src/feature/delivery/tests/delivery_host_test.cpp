// Delivery's sends and inboxes (DeliveryHost, CR029 move 2b): the preferred relay's polls set its health only on a
// change and say when it does not know us, another relay's do neither; a held sync polls nothing; a poll's batch and a
// send's outcome reach the owner's ports; clearing what the relays hold sums the inboxes we may read.
#include "feature/delivery/DeliveryHost.h"

#include "domain/delivery/E2ePublicSessionKeys.h"
#include "domain/peers/AccountKeyResolver.h"
#include "domain/peers/OwnCards.h"
#include "lib/delivery/testing/InMemoryDeliveryStore.h"
#include "lib/people/IdentityStore.h"
#include "lib/people/testing/InMemoryPeerCards.h"
#include "lib/people/tests/TestAccount.h"
#include "common/runtime/AppRuntime.h"
#include "common/tests/TeardownLikeTheApp.h"
#include "common/Utilities.h"
#include "foundation/crypto/CryptoConstants.h"
#include "foundation/crypto/CryptoUtil.h"
#include "foundation/error/AppError.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace pbr {
namespace {

constexpr const char kPreferred[] = "https://a.example/api/relay";
constexpr const char kOther[] = "https://b.example/api/relay";
constexpr const char kNotOurs[] = "https://c.example/api/relay";

ByteVector TestDek() {
  EnsureSodiumInit();
  return ByteVector(kDataEncryptionKeySize, 7);
}

class NoDirectory : public mesh::IDirectoryClient {
public:
  Roe<std::vector<mesh::DirectoryHit>> SearchPeople(const std::string&) override { return None(); }
  Roe<mesh::DirectoryHit> LookupByAccount(const std::string&) override { return None(); }

private:
  static Error None() { return Error("Directory not configured"); }
};

class NoPeerKem final : public IPeerKemKeyResolver {
public:
  Roe<PeerKemKeyRecord> Resolve(const std::string&, const std::string&) override { return Error("no KEM key"); }
};

/** A relay: each poll answers its queued message (then nothing) or its refusal; sends and clears are counted. */
class FakeRelay final : public IRelayClient {
public:
  explicit FakeRelay(int64_t cleared = 0) : cleared_(cleared) {}

  void Queue(std::string message_id) {
    std::lock_guard lock(mu_);
    queued_.push_back(std::move(message_id));
  }
  void Refuse(std::optional<Error> refusal) {
    std::lock_guard lock(mu_);
    refusal_ = std::move(refusal);
  }
  Roe<void> Send(const RelayEnvelope& envelope) override {
    std::lock_guard lock(mu_);
    sent_.push_back(envelope.message_id);
    return {};
  }
  Roe<RelayPollResult> PollInbox(const std::string&, const std::string&) override {
    std::lock_guard lock(mu_);
    ++polls_;
    if (refusal_) {
      return *refusal_;
    }
    RelayPollResult result;
    if (!queued_.empty()) {
      RelayEnvelope envelope;
      envelope.message_id = queued_.front();
      queued_.erase(queued_.begin());
      result.messages.push_back(std::move(envelope));
      result.next_cursor = "c" + std::to_string(polls_);
    }
    return result;
  }
  Roe<RelayDeleteResult> AckInbox(const std::string&, const std::string&) override { return RelayDeleteResult{}; }
  Roe<RelayDeleteResult> ClearInbox(const std::string&, const std::string& before) override {
    std::lock_guard lock(mu_);
    cleared_before_ = before;
    return RelayDeleteResult{.deleted = cleared_};
  }
  Roe<ChatHistoryResponse> FetchChatHistory(const ChatHistoryRequest&) override { return Error("unused"); }

  int Polls() {
    std::lock_guard lock(mu_);
    return polls_;
  }
  std::vector<std::string> Sent() {
    std::lock_guard lock(mu_);
    return sent_;
  }
  std::string ClearedBefore() {
    std::lock_guard lock(mu_);
    return cleared_before_;
  }

private:
  std::mutex mu_;
  int64_t cleared_ = 0;
  int polls_ = 0;
  std::vector<std::string> queued_;
  std::optional<Error> refusal_;
  std::vector<std::string> sent_;
  std::string cleared_before_;
};

class DeliveryHostTest : public ::testing::Test {
protected:
  using Health = DeliveryHost::BriefRelayHealthState;

  void SetUp() override {
    AppRuntime::Initialize(AppRuntimeConfig{});
    dir_ = std::filesystem::temp_directory_path() / ("pp_delivery_host_" + std::to_string(std::random_device{}()));
    std::filesystem::remove_all(dir_);
    std::filesystem::create_directories(dir_);
    identity_ = std::make_unique<IdentityStore>(dir_.string(), "me");
    ASSERT_TRUE(identity_->SetDek(TestDek()));
    ASSERT_TRUE(identity_->LoadOrCreate());
    cards_ = std::make_unique<InMemoryPeerCards>();
    account_keys_ = std::make_unique<AccountKeyResolver>(signing_, kem_store_, *cards_, directory_);
    own_ = std::make_unique<OwnCards>(*identity_, *account_keys_);
    store_ = std::make_unique<InMemoryDeliveryStore>();
    psk_ = std::make_unique<InMemoryPeerSessions>(*store_);
    ASSERT_TRUE(static_cast<bool>(store_->SetDek(TestDek())));
    ASSERT_TRUE(static_cast<bool>(psk_->SetDek(TestDek())));
    keys_ = std::make_unique<E2ePublicSessionKeys>(*psk_, peer_kem_);
    host_ = std::make_unique<DeliveryHost>(*identity_, *own_, *account_keys_, *keys_, nullptr);
    host_->SetPorts(
        DeliveryHost::Ports{.take =
                                [this](const RelayInboxCoordinator::Batch& batch, const std::string& account_id) {
                                  std::lock_guard lock(mu_);
                                  for (const RelayEnvelope& envelope : batch.messages) {
                                    taken_.push_back(batch.origin + " " + envelope.message_id);
                                  }
                                  taken_for_ = account_id;
                                },
                            .sent =
                                [this](const DeliveryOutcome& outcome) {
                                  std::lock_guard lock(mu_);
                                  outcomes_.push_back(outcome);
                                }});
    host_->SetProfileDataDir(dir_.string());
    host_->SetOnBriefRelayHealthChanged([this](const Health health) {
      std::lock_guard lock(mu_);
      health_changes_.push_back(health);
    });
    host_->SetOnRelayNotRegistered([this]() {
      std::lock_guard lock(mu_);
      ++not_registered_;
    });
    host_->SetOnInboxPolled([this](const std::string& origin, const bool ok) {
      std::lock_guard lock(mu_);
      polled_.push_back(origin + (ok ? " ok" : " failed"));
    });
  }

  void TearDown() override {
    test::FreeLikeTheApp(host_); // its polls and sends post raw `this` onto the workers
    AppRuntime::Shutdown();
    keys_.reset();
    psk_.reset();
    store_.reset();
    own_.reset();
    identity_.reset();
    std::filesystem::remove_all(dir_);
  }

  /** Our relays: `preferred` (the sender too) and, when given, `other`. */
  void UseRelays(const std::shared_ptr<FakeRelay>& preferred, const std::shared_ptr<FakeRelay>& other = nullptr) {
    std::vector<RelayInbox> inboxes{{kPreferred, preferred}};
    if (other) {
      inboxes.push_back({kOther, other});
    }
    host_->SetRelays(DeliveryHost::Relays{.preferred = preferred, .inboxes = std::move(inboxes)});
  }

  /** A forced sync, and until `polls` more polls of ours were heard. */
  void SyncAndWait(const size_t polls) {
    const size_t before = Polled().size();
    host_->SyncInbox(true);
    ASSERT_TRUE(WaitFor([&] { return Polled().size() >= before + polls; })) << "the polls were not heard";
  }

  static bool WaitFor(const std::function<bool()>& done) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!done()) {
      if (std::chrono::steady_clock::now() > deadline) {
        return false;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return true;
  }

  std::vector<std::string> Polled() {
    std::lock_guard lock(mu_);
    return polled_;
  }
  std::vector<std::string> Taken() {
    std::lock_guard lock(mu_);
    return taken_;
  }
  std::vector<Health> HealthChanges() {
    std::lock_guard lock(mu_);
    return health_changes_;
  }
  int NotRegistered() {
    std::lock_guard lock(mu_);
    return not_registered_;
  }
  std::vector<DeliveryOutcome> Outcomes() {
    std::lock_guard lock(mu_);
    return outcomes_;
  }

  std::filesystem::path dir_;
  std::unique_ptr<IdentityStore> identity_;
  PeerSigningKeyStore signing_;
  PeerKemKeyStore kem_store_;
  NoDirectory directory_;
  std::unique_ptr<InMemoryPeerCards> cards_;
  std::unique_ptr<AccountKeyResolver> account_keys_;
  std::unique_ptr<OwnCards> own_;
  NoPeerKem peer_kem_;
  std::unique_ptr<InMemoryDeliveryStore> store_;
  std::unique_ptr<InMemoryPeerSessions> psk_;
  std::unique_ptr<E2ePublicSessionKeys> keys_;
  std::mutex mu_;
  std::vector<std::string> polled_;
  std::vector<std::string> taken_;
  std::string taken_for_;
  std::vector<Health> health_changes_;
  int not_registered_ = 0;
  std::vector<DeliveryOutcome> outcomes_;
  std::unique_ptr<DeliveryHost> host_;
};

TEST(DeliveryHostStaticTest, TheRelayRecipientIsTheAccountIdItself) {
  const test::TestAccount bob = test::TestAccount::Make();
  EXPECT_EQ(DeliveryHost::RelayRecipientFor(bob.account_id), bob.account_id) << "its inbox (MR001)";
  EXPECT_EQ(DeliveryHost::RelayRecipientFor("bob-without-an-account"), std::nullopt);
  EXPECT_EQ(DeliveryHost::RelayRecipientFor(""), std::nullopt);
}

TEST_F(DeliveryHostTest, APollsBatchReachesTheOwnerForOurAccount) {
  auto preferred = std::make_shared<FakeRelay>();
  preferred->Queue("m1");
  UseRelays(preferred);
  SyncAndWait(1);
  ASSERT_TRUE(WaitFor([&] { return Taken().size() == 1u; }));
  EXPECT_EQ(Taken(), (std::vector<std::string>{std::string(kPreferred) + " m1"}));
  std::lock_guard lock(mu_);
  EXPECT_EQ(taken_for_, identity_->Get()->account_id);
}

TEST_F(DeliveryHostTest, ThePreferredRelaysPollsSetItsHealthOnAChangeAndSayWhenItDoesNotKnowUs) {
  auto preferred = std::make_shared<FakeRelay>();
  UseRelays(preferred);
  EXPECT_EQ(host_->BriefRelayHealth(), Health::Unknown);
  SyncAndWait(1);
  ASSERT_TRUE(WaitFor([&] { return HealthChanges().size() == 1u; }));
  EXPECT_EQ(host_->BriefRelayHealth(), Health::Ok);
  SyncAndWait(1);
  EXPECT_EQ(HealthChanges(), (std::vector<Health>{Health::Ok})) << "the same result again is no change";

  host_->ResetBriefRelayHealth();
  EXPECT_EQ(host_->BriefRelayHealth(), Health::Unknown);
  EXPECT_EQ(HealthChanges().size(), 1u) << "a reset is not told";
  SyncAndWait(1);
  ASSERT_TRUE(WaitFor([&] { return HealthChanges().size() == 2u; })) << "Ok after a reset counts as a change";

  preferred->Refuse(AppError::Auth(Err::Auth::NotRegistered, "not_registered"));
  SyncAndWait(1);
  ASSERT_TRUE(WaitFor([&] { return NotRegistered() == 1; }));
  EXPECT_EQ(host_->BriefRelayHealth(), Health::Failed);
  EXPECT_EQ(HealthChanges(), (std::vector<Health>{Health::Ok, Health::Ok, Health::Failed}));
  EXPECT_EQ(Polled().back(), std::string(kPreferred) + " failed");
}

TEST_F(DeliveryHostTest, AnotherRelaysRefusalLeavesTheHealthAndTheRegistrationAlone) {
  auto preferred = std::make_shared<FakeRelay>();
  auto other = std::make_shared<FakeRelay>();
  other->Refuse(AppError::Auth(Err::Auth::NotRegistered, "not_registered"));
  UseRelays(preferred, other);
  SyncAndWait(2); // forced: every inbox of ours
  ASSERT_TRUE(WaitFor([&] { return HealthChanges().size() == 1u; }));
  EXPECT_EQ(host_->BriefRelayHealth(), Health::Ok);
  EXPECT_EQ(NotRegistered(), 0) << "another relay re-registers by itself";
  const std::vector<std::string> polled = Polled();
  EXPECT_NE(std::find(polled.begin(), polled.end(), std::string(kOther) + " failed"), polled.end())
      << "My relays hear of it";
}

TEST_F(DeliveryHostTest, AHeldSyncPollsNothingUntilReleased) {
  auto preferred = std::make_shared<FakeRelay>();
  UseRelays(preferred);
  host_->HoldInboxSync(true);
  host_->SyncInbox(true);
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  EXPECT_EQ(preferred->Polls(), 0);
  host_->HoldInboxSync(false);
  SyncAndWait(1);
  EXPECT_EQ(preferred->Polls(), 1);
}

TEST_F(DeliveryHostTest, ASendGoesByTheRelayItWasGivenAndItsOutcomeReachesTheOwner) {
  auto preferred = std::make_shared<FakeRelay>();
  UseRelays(preferred);
  const test::TestAccount bob = test::TestAccount::Make();
  RelayEnvelope envelope;
  envelope.message_id = "m1";
  envelope.recipient_account_id = bob.account_id;
  host_->Outbox().Send(DeliveryRequest{.envelope = envelope,
                                       .thread_id = "t1",
                                       .message_id = "m1",
                                       .relay_recipient = DeliveryHost::RelayRecipientFor(bob.account_id)});
  ASSERT_TRUE(WaitFor([&] { return Outcomes().size() == 1u; }));
  EXPECT_TRUE(Outcomes()[0].ok);
  EXPECT_EQ(Outcomes()[0].message_id, "m1");
  EXPECT_EQ(preferred->Sent(), (std::vector<std::string>{"m1"}));
}

TEST_F(DeliveryHostTest, ClearingTheRelaysSumsTheInboxesWeMayRead) {
  ASSERT_FALSE(host_->ClearUndeliveredOlderThan(7));
  EXPECT_EQ(host_->ClearUndeliveredOlderThan(7).error().message, "Relay client unavailable");

  auto preferred = std::make_shared<FakeRelay>(3);
  auto other = std::make_shared<FakeRelay>(4);
  auto not_ready = std::make_shared<FakeRelay>(100);
  host_->SetRelays(DeliveryHost::Relays{.preferred = preferred,
                                        .inboxes = {{kPreferred, preferred}, {kOther, other}, {kNotOurs, not_ready}}});
  host_->SetInboxReady([](const std::string& origin) { return origin != kNotOurs; });
  ASSERT_FALSE(host_->ClearUndeliveredOlderThan(0));
  EXPECT_EQ(host_->ClearUndeliveredOlderThan(0).error().message, "older_than_days must be positive");

  auto cleared = host_->ClearUndeliveredOlderThan(7);
  ASSERT_TRUE(cleared) << cleared.error().message;
  EXPECT_EQ(cleared->deleted, 7) << "the preferred relay's and the other readable one's";
  EXPECT_TRUE(not_ready->ClearedBefore().empty()) << "a relay we are not registered on is not asked";
  const std::string before = preferred->ClearedBefore();
  ASSERT_EQ(before.size(), 24u) << before; // 2026-11-21T10:00:00.000Z
  EXPECT_EQ(before.back(), 'Z');
  EXPECT_EQ(other->ClearedBefore(), before);
}

TEST_F(DeliveryHostTest, NoNoticeGoesToOurOtherDevicesWhenOurCardListsOnlyUs) {
  auto preferred = std::make_shared<FakeRelay>();
  UseRelays(preferred);
  ThreadMessage control;
  control.id = util::GenerateUuid();
  control.content_type = ChatContentType::System;
  EXPECT_TRUE(host_->NotifyOwnDevices(control));
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  EXPECT_TRUE(preferred->Sent().empty());
}

} // namespace
} // namespace pbr
