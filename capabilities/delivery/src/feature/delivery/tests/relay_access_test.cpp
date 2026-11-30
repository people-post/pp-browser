// Our relays before a profile opens (or after it closed): nothing is there, and what is asked of it says so instead of
// dereferencing null; what it asks of the account's registrations goes to the one its owner hands it (or none).
#include "feature/delivery/RelayAccess.h"

#include <gtest/gtest.h>

#include <string>

namespace pbr {
namespace {

std::string ErrorOf(const Roe<void>& result) {
  return result ? std::string() : result.error().message;
}

TEST(OurRelaysTest, BeforeTheProfileOpensNothingIsThereAndChangesAreRefused) {
  RelayAccess relays;
  EXPECT_EQ(relays.Pins(), nullptr);
  EXPECT_EQ(relays.MyRelays(), nullptr);
  EXPECT_EQ(relays.Store(), nullptr);
  EXPECT_TRUE(relays.OurRelayOrigins().empty());
  EXPECT_TRUE(relays.OtherRelayPushDevices().empty());
  EXPECT_TRUE(relays.LockerRelays().list.empty());
  EXPECT_FALSE(relays.HasDirectory());
  EXPECT_EQ(relays.Relay(), nullptr);
  EXPECT_EQ(relays.PushDevices(), nullptr);
  EXPECT_EQ(relays.BlobClient(), nullptr);
  ASSERT_FALSE(relays.Status());
  EXPECT_EQ(relays.Status().error().message, MyRelaysWorkflow::kClosed);
  EXPECT_EQ(ErrorOf(relays.Add("https://relay.example#relay:x")), MyRelaysWorkflow::kClosed);
  EXPECT_EQ(ErrorOf(relays.Remove("https://relay.example")), MyRelaysWorkflow::kClosed);
  EXPECT_EQ(ErrorOf(relays.MakePreferred("https://relay.example")), MyRelaysWorkflow::kClosed);
}

TEST(OurRelaysTest, TheRegistrationClientIsNeverNullAndRefusesWhenNoneIsConfigured) {
  RelayAccess relays;
  const std::shared_ptr<IRegistrationClient> held = relays.Registration();
  ASSERT_NE(held, nullptr);
  EXPECT_EQ(held->Audience(), nullptr) << "nothing is signed for no relay";
  EXPECT_FALSE(held->StartRegistration("pk", "name"));
  EXPECT_EQ(held, relays.Registration()) << "the same stand-in each time";
}

// The account's registrations as the owner hands them over: only the Account ID is read here.
class FixedRegistrations final : public AccountRegistrations {
public:
  std::string RegisteredAccountId() override { return "account:me"; }
  bool RegisteredAt(const std::string&) override { return true; }
  void NotRegisteredAt(const std::string&) override {}
  void RegisterOnOtherRelaysSoon() override {}
  Roe<void> Leave(const std::string&) override { return {}; }
  void Rejoin(const std::string&) override {}
};

TEST(OurRelaysTest, WithoutPortsMessagingIsNotUpAndNoAccountIsRegistered) {
  RelayAccess relays;
  EXPECT_FALSE(relays.MessagingReady());
  EXPECT_TRUE(relays.RegisteredAccountId().empty());
  FixedRegistrations registrations;
  relays.SetPorts({.messaging_ready = []() { return true; }, .registrations = &registrations});
  EXPECT_TRUE(relays.MessagingReady());
  EXPECT_EQ(relays.RegisteredAccountId(), "account:me") << "the account's, asked of the registrations";
  EXPECT_TRUE(relays.OtherRelayPushDevices().empty()) << "no relay of ours yet: none to bind";
}

} // namespace
} // namespace pbr
