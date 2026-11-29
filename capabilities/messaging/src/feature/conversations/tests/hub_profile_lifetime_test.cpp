#include "feature/conversations/ConversationsHub.h"
#include "feature/conversations/tests/InMemoryProfileStorage.h"

#include "common/tests/TeardownLikeTheApp.h"
#include "common/Utilities.h"

#include <gtest/gtest.h>
#include <filesystem>
#include <string>
#include "common/PbrCompat.h"

namespace pbr {
namespace {

/** A hub on an in-memory profile in a temp folder of its own (no backend: no clients reach out). */
class HubProfileLifetimeTest : public ::testing::Test {
protected:
  HubProfileLifetimeTest()
      : data_dir_(std::filesystem::temp_directory_path() / ("pp_hub_profile_" + util::GenerateUuid())) {
    hub_->SetStorage(&test::OpenInMemoryProfileStores);
    hub_->SetContentStorage(&test::OpenInMemoryObjectIndex);
  }
  ~HubProfileLifetimeTest() override {
    hub_.Free();
    std::error_code ec;
    std::filesystem::remove_all(data_dir_, ec);
  }

  Roe<void> Initialize() { return hub_->Initialize(HubSettings{}, data_dir_.string()); }

  std::filesystem::path data_dir_;
  test::TestOwner<ConversationsHub> hub_;
};

TEST_F(HubProfileLifetimeTest, ShutdownLetsGoOfEveryStoreOfTheProfileThePricingStoresToo) {
  ASSERT_TRUE(Initialize());
  EXPECT_NE(hub_->InitiationBilling(), nullptr);
  EXPECT_NE(hub_->PaymentPromises(), nullptr);
  EXPECT_NE(hub_->GroupRosterOrNull(), nullptr);
  EXPECT_NE(hub_->Content(), nullptr);

  hub_->Shutdown();
  EXPECT_FALSE(hub_->IsInitialized());
  EXPECT_EQ(hub_->GroupRosterOrNull(), nullptr);
  EXPECT_EQ(hub_->Content(), nullptr);
  EXPECT_EQ(hub_->PeerSessions(), nullptr);
  // The closed profile's pricing stores are not read after its teardown (a reset wipes its folder next).
  EXPECT_EQ(hub_->InitiationBilling(), nullptr);
  EXPECT_EQ(hub_->PaymentPromises(), nullptr);
  EXPECT_FALSE(hub_->ListPaymentPromises());
}

TEST_F(HubProfileLifetimeTest, AResetReinitializesTheSameHubOnTheProfileAgain) {
  ASSERT_TRUE(Initialize());
  hub_->Shutdown();
  ASSERT_TRUE(Initialize());
  EXPECT_TRUE(hub_->IsInitialized());
  EXPECT_NE(hub_->InitiationBilling(), nullptr);
  EXPECT_NE(hub_->PaymentPromises(), nullptr);
  EXPECT_TRUE(hub_->ListPaymentPromises());
  hub_->Shutdown();
}

} // namespace
} // namespace pbr
