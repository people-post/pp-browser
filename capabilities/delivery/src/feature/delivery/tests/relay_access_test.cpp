// Our relays before a profile opens (or after it closed): nothing is there, and what is asked of it says so instead of
// dereferencing null; the preferred relay's lost registration is made again at once, then after a backoff.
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
  EXPECT_EQ(relays.OtherRelayRegistrations(), nullptr);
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

TEST(OurRelaysTest, WithoutPortsMessagingIsNotUpAndNoAccountIsRegistered) {
  RelayAccess relays;
  EXPECT_FALSE(relays.MessagingReady());
  EXPECT_TRUE(relays.RegisteredAccountId().empty());
  relays.SetPorts({.messaging_ready = []() { return true; }, .registered_account_id = []() { return "account:me"; }});
  EXPECT_TRUE(relays.MessagingReady());
  EXPECT_EQ(relays.RegisteredAccountId(), "account:me");
}

TEST(OurRelaysTest, APreferredRegistrationLostAgainSoonIsMadeAgainAfterItsBackoff) {
  RelayAccess relays;
  const int64_t now = 10'000'000;
  EXPECT_TRUE(relays.PreferredHealDue(now)) << "the first loss: at once";
  const int64_t again = now + 1000;
  EXPECT_FALSE(relays.PreferredHealDue(again)) << "lost again soon after: after the backoff";
  EXPECT_FALSE(relays.PreferredHealDue(again + RegistrationLossBackoff::kFirstMs - 1));
  EXPECT_TRUE(relays.PreferredHealDue(again + RegistrationLossBackoff::kFirstMs));
}

} // namespace
} // namespace pbr
