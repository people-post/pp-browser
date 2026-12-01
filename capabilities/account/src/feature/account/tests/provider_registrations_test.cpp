// The account's registrations (profile-model PM014; today at our relays): before the profile opens nothing is there
// and what is asked says so; register and finish are refused until the profile is open and messaging up, and write
// nothing; the preferred relay's lost registration is made again only when we believe it current, at once, then after
// a backoff; a preferred change renews whatever the auto-renew preference; our other relays' registrations open and
// close with the profile. No relay is configured: the preferred relay's client is the stand-in that refuses.
#include "feature/account/ProviderRegistrations.h"

#include "feature/delivery/RelayAccess.h"
#include "foundation/crypto/CryptoConstants.h"
#include "foundation/error/AppError.h"
#include "common/Logger.h"
#include "common/Utilities.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>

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
    logging::getLogger("ProviderRegistrations").addHandler(made);
    return made;
  }();
  lines->Clear();
  return lines;
}

void ExpectPinRequired(const Error& error, const std::string& message) {
  EXPECT_EQ(AppError::CategoryOf(error), ErrorCategory::Pin);
  EXPECT_EQ(error.code, static_cast<int32_t>(Err::Pin::Required));
  EXPECT_EQ(error.message, message);
}

class ProviderRegistrationsTest : public ::testing::Test {
protected:
  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() /
           ("pp_provider_registrations_" + std::to_string(reinterpret_cast<uintptr_t>(this)));
    std::filesystem::remove_all(dir_);
    std::filesystem::create_directories(dir_);
    identity_ = std::make_unique<IdentityStore>(dir_.string(), "test-profile");
    ASSERT_TRUE(static_cast<bool>(identity_->SetDek(ByteVector(kDataEncryptionKeySize, 7))));
    ASSERT_TRUE(static_cast<bool>(identity_->LoadOrCreate()));
  }
  void TearDown() override {
    registrations_.Close();
    identity_.reset();
    std::filesystem::remove_all(dir_);
  }

  /** The profile open and messaging up, as the hub answers once unlocked. */
  void Ready() {
    registrations_.SetPorts({.initialized = []() { return true; },
                             .messaging_ready = []() { return true; },
                             .identity = [this]() { return identity_.get(); },
                             .card = [this]() { return card_; }});
  }

  /** The identity registered at the preferred relay, not near its expiry. */
  void RegisteredThere() {
    LocalIdentity identity = identity_->Get().value();
    identity.registered = true;
    identity.registration_expires_at = "2099-01-01T00:00:00.000Z";
    ASSERT_TRUE(static_cast<bool>(identity_->Update(identity)));
  }

  std::filesystem::path dir_;
  std::unique_ptr<IdentityStore> identity_;
  RegistrationPublishOpts card_;
  RelayAccess relays_;
  ProviderRegistrations registrations_{relays_};
};

TEST_F(ProviderRegistrationsTest, BeforeTheProfileOpensNothingIsThere) {
  EXPECT_EQ(registrations_.OtherRelayRegistrations(), nullptr);
  EXPECT_TRUE(registrations_.RegisteredAccountId().empty());
  EXPECT_FALSE(registrations_.RegisteredAt("https://b.example"));
  EXPECT_TRUE(static_cast<bool>(registrations_.Leave("https://b.example"))) << "nothing of ours there to revoke";
  EXPECT_FALSE(registrations_.PreferredRegistrationRecord().has_value());
  EXPECT_FALSE(registrations_.RegistrationCard().account_card.has_value()) << "no card to carry";
  registrations_.WireOtherRelays(); // no workflow, no relays: nothing happens
}

TEST_F(ProviderRegistrationsTest, OurOtherRelaysRegistrationsOpenAndCloseWithTheProfile) {
  registrations_.Open(*identity_);
  const auto opened = registrations_.OtherRelayRegistrations();
  ASSERT_NE(opened, nullptr);
  registrations_.Open(*identity_); // a reset: the old one is closed and replaced
  const auto reopened = registrations_.OtherRelayRegistrations();
  ASSERT_NE(reopened, nullptr);
  EXPECT_NE(reopened, opened);
  EXPECT_TRUE(opened->Due(0).empty()) << "closed: nothing is due";
  registrations_.Close();
  EXPECT_EQ(registrations_.OtherRelayRegistrations(), nullptr);
}

TEST_F(ProviderRegistrationsTest, RegisterAndFinishAreRefusedUntilTheProfileIsOpenAndWriteNothing) {
  const std::string nickname = identity_->Get().value().nickname;
  auto job = registrations_.BeginRegistration("Nick");
  ASSERT_FALSE(static_cast<bool>(job));
  ExpectPinRequired(job.error(), "Messaging hub not initialized");
  RegistrationResult result;
  result.success = true;
  result.account_id = identity_->Get().value().account_id;
  auto finished = registrations_.FinishRegistration(result, result.account_id);
  ASSERT_FALSE(static_cast<bool>(finished));
  ExpectPinRequired(finished.error(), "Messaging hub not initialized");
  auto registered = registrations_.RegisterIdentity("Nick");
  ASSERT_FALSE(static_cast<bool>(registered));
  ExpectPinRequired(registered.error(), "Messaging hub not initialized");

  registrations_.SetPorts({.initialized = []() { return true; }, .identity = [this]() { return identity_.get(); }});
  auto locked = registrations_.BeginRegistration("Nick");
  ASSERT_FALSE(static_cast<bool>(locked));
  ExpectPinRequired(locked.error(), "Unlock profile PIN to register");
  auto locked_finish = registrations_.FinishRegistration(result, result.account_id);
  ASSERT_FALSE(static_cast<bool>(locked_finish));
  ExpectPinRequired(locked_finish.error(), "Unlock profile PIN to register");
  EXPECT_EQ(identity_->Get().value().nickname, nickname) << "nothing written";
  EXPECT_FALSE(identity_->Get().value().registered);
}

TEST_F(ProviderRegistrationsTest, ABeginSavesTheNicknameAndTheRunWithoutARelayIsAnError) {
  Ready();
  auto job = registrations_.BeginRegistration("Nick");
  ASSERT_TRUE(static_cast<bool>(job)) << job.error().message;
  EXPECT_EQ(identity_->Get().value().nickname, "Nick") << "saved first";
  EXPECT_EQ(job->account_id, identity_->Get().value().account_id);
  EXPECT_FALSE(static_cast<bool>(ProviderRegistrations::RunRegistration(*job))) << "no relay configured";
}

TEST_F(ProviderRegistrationsTest, OurRelaysAreToldTheAccountIdOnlyOnceRegistered) {
  Ready();
  EXPECT_TRUE(registrations_.RegisteredAccountId().empty());
  RegisteredThere();
  EXPECT_EQ(registrations_.RegisteredAccountId(), identity_->Get().value().account_id);
  relays_.SetPorts({.registrations = &registrations_});
  EXPECT_EQ(relays_.RegisteredAccountId(), identity_->Get().value().account_id) << "what the push binding names";
}

TEST_F(ProviderRegistrationsTest, APreferredRegistrationLostAgainSoonIsMadeAgainAfterItsBackoff) {
  const int64_t now = 10'000'000;
  EXPECT_TRUE(registrations_.PreferredHealDue(now)) << "the first loss: at once";
  const int64_t again = now + 1000;
  EXPECT_FALSE(registrations_.PreferredHealDue(again)) << "lost again soon after: after the backoff";
  EXPECT_FALSE(registrations_.PreferredHealDue(again + RegistrationLossBackoff::kFirstMs - 1));
  EXPECT_TRUE(registrations_.PreferredHealDue(again + RegistrationLossBackoff::kFirstMs));
}

TEST_F(ProviderRegistrationsTest, OnlyARegistrationWeBelieveCurrentIsHealedAndThenAfterItsBackoff) {
  const auto lines = CapturedLines();
  Ready();
  const int64_t now = util::NowUnixMs();
  const int64_t mono = 5'000'000; // the backoff's clock (util::MonotonicNowMs)
  registrations_.HealPreferredRegistration(now, mono);
  EXPECT_TRUE(lines->Text().empty()) << "not registered: nothing to make again";

  RegisteredThere();
  registrations_.HealPreferredRegistration(now, mono);
  EXPECT_NE(lines->Text().find("the preferred relay no longer holds our registration; registering again"),
            std::string::npos);
  EXPECT_NE(lines->Text().find("registering again on the preferred relay failed: registration not configured"),
            std::string::npos);
  EXPECT_TRUE(identity_->Get().value().registered) << "a failed heal keeps what we hold";

  lines->Clear();
  registrations_.HealPreferredRegistration(now - 24LL * 60 * 60 * 1000, mono + 1000);
  EXPECT_TRUE(lines->Text().empty()) << "lost again soon after: after the backoff (the wall clock set back: no matter)";
  registrations_.HealPreferredRegistration(now, mono + 1000 + RegistrationLossBackoff::kFirstMs);
  EXPECT_NE(lines->Text().find("registering again"), std::string::npos) << "the backoff passed";
}

TEST_F(ProviderRegistrationsTest, ARelayNotOursSayingWeAreNotRegisteredHealsNothing) {
  const auto lines = CapturedLines();
  Ready();
  RegisteredThere();
  registrations_.Open(*identity_);
  registrations_.NotRegisteredAt("https://elsewhere.example"); // no relay of ours: not the preferred one
  EXPECT_TRUE(lines->Text().empty());
}

TEST_F(ProviderRegistrationsTest, APreferredChangeRenewsWhateverTheAutoRenewPreference) {
  Ready();
  RegisteredThere();
  Object card;
  card.set("card_version", int64_t{4});
  card.set("issued_at", int64_t{1'000});
  card_ = RegistrationPublishOpts{.account_card = card}; // a card newer than the one the relay took
  auto renewed = registrations_.RenewAtPreferred();
  ASSERT_FALSE(static_cast<bool>(renewed)) << "it asked the preferred relay (none configured here)";
  EXPECT_EQ(renewed.error().message, "registration not configured");
}

TEST_F(ProviderRegistrationsTest, ThePreferredRegistrationAsAMyRelaysRecord) {
  Ready();
  auto record = registrations_.PreferredRegistrationRecord();
  ASSERT_TRUE(record.has_value());
  EXPECT_EQ(record->state, RelayRegistrationRecord::State::NotRegistered);
  RegisteredThere();
  record = registrations_.PreferredRegistrationRecord();
  ASSERT_TRUE(record.has_value());
  EXPECT_EQ(record->state, RelayRegistrationRecord::State::Registered);
  EXPECT_EQ(record->expires_at, "2099-01-01T00:00:00.000Z");
}

} // namespace
} // namespace pbr
