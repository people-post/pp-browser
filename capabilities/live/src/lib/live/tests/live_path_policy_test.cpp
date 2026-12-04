#include "lib/live/LiveMobility.h"
#include "lib/live/LivePathPolicy.h"

#include <gtest/gtest.h>

namespace pbr {
namespace {

using Clock = MobilityClassifier::Clock;
using std::chrono::minutes;
using std::chrono::seconds;

MobilityAttachment Wifi() {
  return {true, false, false};
}
MobilityAttachment Cellular() {
  return {true, true, true};
}
MobilityAttachment Hotspot() {
  return {true, false, true};
}

TEST(MobilityClassifierTest, UnknownUntilTheFirstAttachment) {
  MobilityClassifier c;
  EXPECT_EQ(c.Evaluate(Clock::now()), MobilityClass::Unknown);
}

TEST(MobilityClassifierTest, PrimarySignalsClassifyAtOnce) {
  const auto t0 = Clock::now();
  MobilityClassifier wifi;
  wifi.OnAttachment(Wifi(), false, t0);
  EXPECT_EQ(wifi.Evaluate(t0), MobilityClass::Stationary);
  MobilityClassifier cell;
  cell.OnAttachment(Cellular(), false, t0);
  EXPECT_EQ(cell.Evaluate(t0), MobilityClass::Mobile);
  MobilityClassifier hotspot;
  hotspot.OnAttachment(Hotspot(), false, t0);
  EXPECT_EQ(hotspot.Evaluate(t0), MobilityClass::Mobile) << "tethering looks like Wi-Fi but is metered";
}

// A laptop roaming between access points: three attachment changes in ten minutes → Mobile.
TEST(MobilityClassifierTest, ChurnMakesAPlainAttachmentMobile) {
  const auto t0 = Clock::now();
  MobilityClassifier c;
  c.OnAttachment(Wifi(), false, t0);
  c.OnAttachment(Wifi(), true, t0 + minutes(1));
  c.OnAttachment(Wifi(), true, t0 + minutes(3));
  EXPECT_EQ(c.Evaluate(t0 + minutes(3)), MobilityClass::Stationary) << "two changes: not yet";
  c.OnObservedAddressChanged(t0 + minutes(4)); // a NAT rebind counts too
  EXPECT_EQ(c.Evaluate(t0 + minutes(4)), MobilityClass::Mobile);
}

// Hysteresis: off cellular onto Wi-Fi, a phone stays Mobile until the attachment has been calm.
TEST(MobilityClassifierTest, BackToStationaryOnlyAfterCalm) {
  const auto t0 = Clock::now();
  MobilityClassifier c;
  c.OnAttachment(Cellular(), false, t0);
  ASSERT_EQ(c.Evaluate(t0), MobilityClass::Mobile);
  c.OnAttachment(Wifi(), true, t0 + minutes(1));
  EXPECT_EQ(c.Evaluate(t0 + minutes(1)), MobilityClass::Mobile) << "just moved";
  EXPECT_EQ(c.Evaluate(t0 + minutes(5)), MobilityClass::Mobile) << "4 min calm < 5";
  EXPECT_EQ(c.Evaluate(t0 + minutes(6) + seconds(1)), MobilityClass::Stationary);
}

TEST(MobilityClassifierTest, ChurnLeavesTheWindow) {
  const auto t0 = Clock::now();
  MobilityClassifier c;
  c.OnAttachment(Wifi(), false, t0);
  for (int i = 1; i <= 3; ++i) {
    c.OnAttachment(Wifi(), true, t0 + minutes(i));
  }
  ASSERT_EQ(c.Evaluate(t0 + minutes(3)), MobilityClass::Mobile);
  EXPECT_EQ(c.Evaluate(t0 + minutes(9)), MobilityClass::Mobile) << "still three in the window";
  EXPECT_EQ(c.Evaluate(t0 + minutes(14)), MobilityClass::Stationary) << "window drained, calm";
}

// A network change and the new observed address its re-probe reports are one event.
TEST(MobilityClassifierTest, ChurnSignalsCloseTogetherCountOnce) {
  const auto t0 = Clock::now();
  MobilityClassifier c;
  c.OnAttachment(Wifi(), false, t0);
  for (int i = 1; i <= 3; ++i) {
    c.OnAttachment(Wifi(), true, t0 + minutes(i));
    c.OnObservedAddressChanged(t0 + minutes(i) + seconds(3));
  }
  EXPECT_EQ(c.Evaluate(t0 + minutes(3)), MobilityClass::Mobile) << "three moves";
  MobilityClassifier d;
  d.OnAttachment(Wifi(), false, t0);
  d.OnAttachment(Wifi(), true, t0 + minutes(1));
  d.OnObservedAddressChanged(t0 + minutes(1) + seconds(3));
  d.OnAttachment(Wifi(), true, t0 + minutes(2));
  d.OnObservedAddressChanged(t0 + minutes(2) + seconds(3));
  EXPECT_EQ(d.Evaluate(t0 + minutes(2)), MobilityClass::Stationary) << "two moves, four signals";
}

// PR #228 review: a churn-driven Mobile relaxes with time alone — the classifier says when to
// re-evaluate, and at that time Evaluate returns Stationary without any new event.
TEST(MobilityClassifierTest, ChurnDrivenMobileNamesWhenItCanRelax) {
  const auto t0 = Clock::now();
  MobilityClassifier c;
  c.OnAttachment(Wifi(), false, t0);
  for (int i = 1; i <= 3; ++i) {
    c.OnAttachment(Wifi(), true, t0 + minutes(i));
  }
  ASSERT_EQ(c.Evaluate(t0 + minutes(3)), MobilityClass::Mobile);
  auto now = t0 + minutes(3);
  auto next = c.NextReevaluationAt(now);
  ASSERT_TRUE(next.has_value());
  EXPECT_EQ(*next, t0 + minutes(8)) << "5 min after the last change";
  // No events: evaluate at each named time (always ahead of the last) until it settles.
  for (int hops = 0; hops < 5 && next; ++hops) {
    ASSERT_GT(*next, now) << "never a time already past (the timer would spin)";
    now = *next;
    c.Evaluate(now);
    next = c.NextReevaluationAt(now);
  }
  EXPECT_EQ(c.Class(), MobilityClass::Stationary);
  EXPECT_LE(now, t0 + minutes(12) + seconds(1)) << "calm and the window drained";
  EXPECT_FALSE(c.NextReevaluationAt(now).has_value()) << "stationary: nothing pending";

  MobilityClassifier cell;
  cell.OnAttachment(Cellular(), false, t0);
  ASSERT_EQ(cell.Evaluate(t0), MobilityClass::Mobile);
  EXPECT_FALSE(cell.NextReevaluationAt(t0).has_value()) << "cellular: only a network change relaxes it";
}

TEST(MobilityClassifierTest, OfflineKeepsTheClass) {
  const auto t0 = Clock::now();
  MobilityClassifier c;
  c.OnAttachment(Cellular(), false, t0);
  ASSERT_EQ(c.Evaluate(t0), MobilityClass::Mobile);
  c.OnAttachment(MobilityAttachment{}, true, t0 + seconds(10));
  EXPECT_EQ(c.Evaluate(t0 + minutes(30)), MobilityClass::Mobile);
}

TEST(MobilityClassifierTest, OverridePins) {
  const auto t0 = Clock::now();
  MobilityClassifier c;
  c.OnAttachment(Cellular(), false, t0);
  c.SetOverride(MobilityClass::Stationary);
  EXPECT_EQ(c.Evaluate(t0), MobilityClass::Stationary);
  c.SetOverride(std::nullopt);
  EXPECT_EQ(c.Evaluate(t0), MobilityClass::Mobile);
}

TEST(MobilityWireTest, RoundTripsAndUnknownValues) {
  for (auto m : {MobilityClass::Unknown, MobilityClass::Stationary, MobilityClass::Mobile}) {
    EXPECT_EQ(ParseMobilityClass(MobilityClassWire(m)), m);
  }
  EXPECT_EQ(ParseMobilityClass(""), MobilityClass::Unknown);
  EXPECT_EQ(ParseMobilityClass("teleporting"), MobilityClass::Unknown) << "a newer value";
}

// projects/privacy T1: relay only, whatever the mobility pair would allow.
TEST(LivePathPolicyTest, RelayOnlyDropsEveryDirectStep) {
  const LivePathPolicy base; // what calls decides for a stationary pair (CallPathPolicyTest)
  ASSERT_TRUE(base.punch_at_start);
  const LivePathPolicy relay = RelayOnlyPolicy(base);
  EXPECT_TRUE(relay.relay_only);
  EXPECT_FALSE(relay.punch_at_start);
  EXPECT_FALSE(relay.race_circuit_at_start) << "no direct dial to race";
  EXPECT_FALSE(relay.upgrade_to_direct);
  EXPECT_EQ(relay.relay_role, LiveRelayRole::Anchor);
  EXPECT_FALSE(relay.want_relay_standby);
  EXPECT_FALSE(base.relay_only);
}

} // namespace
} // namespace pbr
