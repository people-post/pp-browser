#include "feature/product/BriefLlmTokenRenewal.h"

#include "common/Utilities.h"
#include "feature/delivery/RelayAccess.h"
#include "foundation/crypto/CryptoConstants.h"
#include "foundation/crypto/CryptoUtil.h"
#include "foundation/error/AppError.h"

#include <atomic>
#include <filesystem>
#include <gtest/gtest.h>
#include <memory>
#include <string>
#include "common/PbrCompat.h"

namespace pbr {
namespace {

// The Brief LLM token's renewal is the app's (capability-repos CR029 move 2d): the session keeps it, on its relays'
// registrations and the profile's identity. It refuses in the order the hub did, with the same texts.
class SessionBriefLlmTokenTest : public ::testing::Test {
protected:
  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() / ("pp_browser_brief_llm_token_" + util::GenerateUuid());
    std::filesystem::create_directories(dir_);
    identity_ = std::make_unique<IdentityStore>(dir_.string(), "test-profile");
    ASSERT_TRUE(static_cast<bool>(identity_->SetDek(ByteVector(kDataEncryptionKeySize, 7))));
    ASSERT_TRUE(static_cast<bool>(identity_->LoadOrCreate()));
    renewal_.SetPorts({
        .stopping = [this]() { return stopping_.load(); },
        .initialized = [this]() { return initialized_.load(); },
        .messaging_ready = [this]() { return ready_.load(); },
        .identity = [this]() { return identity_open_.load() ? identity_.get() : nullptr; },
    });
    renewal_.SetOnRenewed([this]() { ++renewed_; });
  }
  void TearDown() override {
    renewal_.SetOnRenewed(nullptr);
    identity_.reset();
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }

  void HoldToken(const std::string& token) {
    auto identity = identity_->Get();
    ASSERT_TRUE(static_cast<bool>(identity));
    identity->registered = true;
    identity->brief_llm_api_key = token;
    ASSERT_TRUE(static_cast<bool>(identity_->Update(*identity)));
  }

  std::filesystem::path dir_;
  std::unique_ptr<IdentityStore> identity_;
  std::atomic<bool> stopping_{false};
  std::atomic<bool> initialized_{false};
  std::atomic<bool> ready_{false};
  std::atomic<bool> identity_open_{false};
  std::atomic<int> renewed_{0};
  RelayAccess relays_; // not opened: no relay of ours takes the token
  BriefLlmTokenRenewal renewal_{relays_};
};

TEST_F(SessionBriefLlmTokenTest, ItRefusesInTheHubsOrderWithItsTexts) {
  auto refused = renewal_.Renew();
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().message, "Messaging hub not initialized");

  initialized_ = true;
  refused = renewal_.Renew();
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().message, "Unlock profile PIN to renew the AI access credential");

  ready_ = true;
  refused = renewal_.Renew();
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().message, "Messaging hub not initialized") << "no identity open";

  identity_open_ = true;
  refused = renewal_.Renew();
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().message, "No Brief LLM token yet");

  HoldToken("ppl1.k.old.s");
  refused = renewal_.Renew();
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().message, "The org's relay is not one of ours: no Brief LLM token to renew");
  EXPECT_EQ(renewed_.load(), 0) << "nothing was renewed: no one is told";
  EXPECT_EQ(identity_->Get().value().brief_llm_api_key, "ppl1.k.old.s");
}

TEST_F(SessionBriefLlmTokenTest, TheRegistryIsARelayOfOursThatTakesTheToken) {
  EXPECT_EQ(renewal_.Registry(), nullptr) << "the stand-in registration of no relay takes none";
}

} // namespace
} // namespace pbr
