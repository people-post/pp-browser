// The Chats header's status line (#175): the OS network and the relay's last poll become one state. The 5 s "no poll
// result yet" timer is faked: the test holds the scheduled task and fires it by hand.
#include "feature/delivery/LinkStatus.h"

#include <gtest/gtest.h>

#include <chrono>
#include <functional>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {
namespace {

using Health = LinkStatus::RelayHealth;
using Link = LinkStatus::State;

class LinkFixture {
public:
  LinkFixture() {
    link.SetPorts(LinkStatus::Ports{.reset_relay_health = [this]() { ++source_resets; }});
    link.SetOnChanged([this](Link state) { seen.push_back(state); });
    link.SetGraceScheduler([this](std::chrono::milliseconds delay, std::function<void()> fn) {
      delays.push_back(delay);
      pending = std::move(fn);
    });
  }
  ~LinkFixture() { link.SetOnChanged(nullptr); }
  void FireTimer() {
    auto fn = std::move(pending);
    pending = nullptr;
    ASSERT_TRUE(fn);
    fn();
  }
  std::vector<Link> seen;
  std::vector<std::chrono::milliseconds> delays;
  std::function<void()> pending;
  int source_resets = 0;
  /** Last: freed first, while what its hooks write to is still here. */
  LinkStatus link;
};

TEST(LinkStatusTest, OnlineWhenTheNetworkIsUpAndTheRelayAnswered) {
  LinkFixture f;
  EXPECT_EQ(f.link.Current(), Link::Unknown);
  EXPECT_EQ(f.link.NetworkOnline(), -1);
  EXPECT_TRUE(f.link.OnNetwork(true));
  EXPECT_TRUE(f.seen.empty()) << "network up, no poll result yet: nothing for the first 5 s";
  ASSERT_EQ(f.delays.size(), 1u);
  EXPECT_EQ(f.delays[0], std::chrono::milliseconds(5000));
  f.link.OnRelayHealth(Health::Ok);
  EXPECT_EQ(f.seen, (std::vector<Link>{Link::Online}));
  f.FireTimer(); // the stale timer does nothing
  EXPECT_EQ(f.seen.size(), 1u);
  EXPECT_EQ(f.link.NetworkOnline(), 1);
}

TEST(LinkStatusTest, ConnectingAtOnceWhenTheRelayPollFails) {
  LinkFixture f;
  f.link.OnNetwork(true);
  f.link.OnRelayHealth(Health::Failed);
  EXPECT_EQ(f.seen, (std::vector<Link>{Link::Connecting}));
  f.link.OnRelayHealth(Health::Ok);
  EXPECT_EQ(f.seen, (std::vector<Link>{Link::Connecting, Link::Online}));
}

TEST(LinkStatusTest, WithNoPollResultConnectingOnlyWhenTheGraceElapses) {
  LinkFixture f;
  f.link.OnNetwork(true);
  EXPECT_TRUE(f.seen.empty());
  f.FireTimer();
  EXPECT_EQ(f.seen, (std::vector<Link>{Link::Connecting}));
}

TEST(LinkStatusTest, OfflineWhenTheNetworkIsDownWhateverTheRelaySaid) {
  LinkFixture f;
  f.link.OnNetwork(true);
  f.link.OnRelayHealth(Health::Ok);
  f.link.OnNetwork(false);
  EXPECT_EQ(f.seen, (std::vector<Link>{Link::Online, Link::Offline}));
  f.link.OnRelayHealth(Health::Failed);
  f.link.OnRelayHealth(Health::Ok);
  EXPECT_EQ(f.seen.size(), 2u) << "relay news changes nothing while the network is down";
  EXPECT_EQ(f.link.NetworkOnline(), 0);
}

TEST(LinkStatusTest, ASecondReportOfTheSameNetworkChangesNothing) {
  LinkFixture f;
  EXPECT_TRUE(f.link.OnNetwork(true));
  EXPECT_FALSE(f.link.OnNetwork(true)) << "the same as the last report";
  EXPECT_EQ(f.delays.size(), 1u) << "the grace is not armed again";
  EXPECT_TRUE(f.link.OnNetwork(false));
  EXPECT_FALSE(f.link.OnNetwork(false));
  EXPECT_EQ(f.seen, (std::vector<Link>{Link::Offline}));
}

TEST(LinkStatusTest, LeavesOfflineForConnectingAtOnceWhenTheNetworkReturns) {
  LinkFixture f;
  f.link.OnNetwork(false);
  EXPECT_EQ(f.seen, (std::vector<Link>{Link::Offline}));
  f.link.OnNetwork(true); // health still Unknown: red would be false now, no 5 s wait
  EXPECT_EQ(f.seen, (std::vector<Link>{Link::Offline, Link::Connecting}));
  f.link.OnRelayHealth(Health::Ok);
  EXPECT_EQ(f.seen.back(), Link::Online);
  EXPECT_EQ(f.seen.size(), 3u);
}

TEST(LinkStatusTest, AnOutageForgetsTheOldRelayResultHereAndAtItsSource) {
  LinkFixture f;
  f.link.OnNetwork(true);
  f.link.OnRelayHealth(Health::Ok);
  EXPECT_EQ(f.source_resets, 0);
  f.link.OnNetwork(false);
  EXPECT_EQ(f.source_resets, 1) << "the source forgets its Ok too, or the next Ok is no change there";
  f.link.OnNetwork(true); // the Ok from before the outage is stale
  EXPECT_EQ(f.seen, (std::vector<Link>{Link::Online, Link::Offline, Link::Connecting}));
  f.link.OnRelayHealth(Health::Ok);
  EXPECT_EQ(f.seen.back(), Link::Online);
}

// iPhone 2026-11-09: Ok, a network blip, then Ok again must end Online.
TEST(LinkStatusTest, OnlineAgainAfterANetworkBlipOnceThePollIsOkAgain) {
  LinkFixture f;
  f.link.OnNetwork(true);
  f.link.OnRelayHealth(Health::Ok);
  f.link.OnNetwork(false);
  f.link.OnNetwork(true);
  EXPECT_EQ(f.seen.back(), Link::Connecting) << "the old Ok is stale after an outage";
  f.link.OnRelayHealth(Health::Ok);
  EXPECT_EQ(f.seen.back(), Link::Online);
  EXPECT_EQ(f.link.Current(), Link::Online);
}

TEST(LinkStatusTest, OnlineAfterTheFirstOkPollWhenTheGraceAlreadyRanOut) {
  LinkFixture f;
  f.link.OnNetwork(true);
  f.FireTimer();
  EXPECT_EQ(f.seen.back(), Link::Connecting);
  f.link.OnRelayHealth(Health::Ok);
  EXPECT_EQ(f.seen.back(), Link::Online);
}

TEST(LinkStatusTest, ANewSessionForgetsTheRelayResultAndStartsTheGraceAgain) {
  LinkFixture f;
  f.link.OnNetwork(true);
  f.link.OnRelayHealth(Health::Ok);
  const size_t armed = f.delays.size();
  f.link.NewSession(); // messaging built again
  EXPECT_EQ(f.source_resets, 1) << "the new session's health starts at Unknown too";
  EXPECT_EQ(f.delays.size(), armed + 1) << "the 5 s clock for its first poll result";
  EXPECT_EQ(f.seen, (std::vector<Link>{Link::Online})) << "inside the grace the line keeps what it shows";
  f.FireTimer();
  EXPECT_EQ(f.seen.back(), Link::Connecting);
}

TEST(LinkStatusTest, ANewSessionWithTheNetworkDownArmsNothing) {
  LinkFixture f;
  f.link.NewSession(); // before any network report
  EXPECT_TRUE(f.delays.empty());
  f.link.OnNetwork(false);
  f.link.NewSession();
  EXPECT_TRUE(f.delays.empty());
  EXPECT_EQ(f.seen, (std::vector<Link>{Link::Offline}));
}

TEST(LinkStatusTest, AfterStopTheGraceTimerOfThatRunDoesNothing) {
  LinkFixture f;
  f.link.OnNetwork(true);
  ASSERT_TRUE(f.pending);
  f.link.Stop();
  f.FireTimer();
  EXPECT_TRUE(f.seen.empty()) << "the run's timer is stale";
  f.link.OnRelayHealth(Health::Ok);
  EXPECT_EQ(f.seen, (std::vector<Link>{Link::Online})) << "it still follows what it is told";
}

} // namespace
} // namespace pbr
