#include "feature/conversations/ConversationsHub.h"

#include "common/runtime/AppRuntime.h"
#include "core/base/testing/TeardownLikeTheApp.h"

#include <gtest/gtest.h>
#include <chrono>
#include <functional>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {
namespace {

// Every hub here is a test::TestOwner: OnLocalNetworkChanged posts raw `this` onto the UI mailbox
// (RecheckRelayIdentitiesSoon, FeedAttachmentNetwork), and a hub freed with those queued had a later test's
// RunUITasks run them on a dead stack frame (crashed about one run in two). It is freed the way the app frees it,
// after the runtime quiesce (THREADING.md § Teardown quiesce).

/** The hub's one listener (the profile session's stand-in): records the points it hears into a log. */
class RecordingListener : public HubLifecycleListener {
public:
  explicit RecordingListener(std::vector<std::string>& log) : log_(log) {}

  void OnLocalNetworkChanged(const NetworkChange& change) override {
    log_.push_back(change.generation == 0 ? "baseline" : change.current.fingerprint);
  }
  void OnShutdownRequested() override { log_.push_back("abort"); }

private:
  std::vector<std::string>& log_;
};

// The order among what rides the hub is the session's (ProductStack's tests): the hub tells its one listener, which
// makes the mesh's view of the change (the session's mesh part: product_stack_mesh_test).
TEST(HubListenerTest, NetworkChangesReachTheListener) {
  std::vector<std::string> log;
  RecordingListener session(log);
  test::TestOwner<ConversationsHub> hub;
  hub->SetLifecycleListener(&session);

  NetworkChange baseline;
  baseline.current.online = true;
  hub->OnLocalNetworkChanged(baseline);
  EXPECT_EQ(log, (std::vector<std::string>{"baseline"}));

  log.clear();
  NetworkChange moved;
  moved.generation = 1;
  moved.previous.online = true;
  moved.previous.fingerprint = "wifi";
  moved.current.online = true;
  moved.current.fingerprint = "cellular";
  hub->OnLocalNetworkChanged(moved);
  EXPECT_EQ(log, (std::vector<std::string>{"cellular"}));
  hub->SetLifecycleListener(nullptr);
}

// The Chats header's status line (#175): the OS network and the relay's last poll become one state (delivery's
// LinkStatus; its own tests cover the state's transitions and grace). Here the hub's wiring: the OS network's change
// and the relay's health reach it. The 5 s "no poll result yet" timer is faked: the test holds the scheduled task.
class LinkFixture {
public:
  using Health = MeshDeliveryOrchestrator::BriefRelayHealthState;
  using Link = ConversationsHub::LinkState;
  LinkFixture() {
    hub->SetOnLinkStateChanged([this](Link state) { seen.push_back(state); });
    hub->SetLinkGraceScheduler([this](std::chrono::milliseconds delay, std::function<void()> fn) {
      delays.push_back(delay);
      pending = std::move(fn);
    });
  }
  ~LinkFixture() { hub->SetOnLinkStateChanged(nullptr); }
  void Network(bool online, bool tunnel_only = false) {
    NetworkChange change;
    change.generation = ++generation;
    change.current.online = online;
    change.current.tunnel_only = tunnel_only;
    hub->OnLocalNetworkChanged(change);
  }
  void FireTimer() {
    auto fn = std::move(pending);
    pending = nullptr;
    ASSERT_TRUE(fn);
    fn();
  }
  std::vector<Link> seen;
  std::vector<std::chrono::milliseconds> delays;
  std::function<void()> pending;
  uint64_t generation = 0;
  /** Last: freed first, while what its hooks write to is still here. */
  test::TestOwner<ConversationsHub> hub;
};

TEST(HubListenerTest, LinkIsOnlineWhenTheNetworkIsUpAndTheRelayAnswered) {
  LinkFixture f;
  EXPECT_EQ(f.hub->CurrentLinkState(), LinkFixture::Link::Unknown);
  f.Network(true);
  EXPECT_TRUE(f.seen.empty()) << "network up, no poll result yet: nothing for the first 5 s";
  ASSERT_EQ(f.delays.size(), 1u);
  EXPECT_EQ(f.delays[0], std::chrono::milliseconds(5000));
  f.hub->OnBriefRelayHealthChanged(LinkFixture::Health::Ok);
  EXPECT_EQ(f.seen, (std::vector<LinkFixture::Link>{LinkFixture::Link::Online}));
  f.FireTimer(); // the stale timer does nothing
  EXPECT_EQ(f.seen.size(), 1u);
}

TEST(HubListenerTest, LinkIsOfflineWhenTheNetworkIsDownWhateverTheRelaySaid) {
  LinkFixture f;
  f.Network(true);
  f.hub->OnBriefRelayHealthChanged(LinkFixture::Health::Ok);
  f.Network(false);
  EXPECT_EQ(f.seen, (std::vector<LinkFixture::Link>{LinkFixture::Link::Online, LinkFixture::Link::Offline}));
  f.hub->OnBriefRelayHealthChanged(LinkFixture::Health::Failed);
  f.hub->OnBriefRelayHealthChanged(LinkFixture::Health::Ok);
  EXPECT_EQ(f.seen.size(), 2u) << "relay news changes nothing while the network is down";
  // Airplane mode with a VPN left on: only the tunnel is up, which counts as offline.
  f.Network(true);
  EXPECT_EQ(f.seen.back(), LinkFixture::Link::Online);
  f.Network(true, true);
  EXPECT_EQ(f.seen.back(), LinkFixture::Link::Offline);
  EXPECT_EQ(f.hub->NetworkOnline(), 0);
}

TEST(HubListenerTest, AShutdownRequestReachesTheListenerAndAClearedListenerHearsNothing) {
  std::vector<std::string> log;
  RecordingListener session(log);
  test::TestOwner<ConversationsHub> hub;
  hub->SetLifecycleListener(&session);

  hub->RequestShutdown();
  EXPECT_EQ(log, (std::vector<std::string>{"abort"}));

  log.clear();
  hub->CancelShutdownRequest();
  hub->SetLifecycleListener(nullptr);
  hub->RequestShutdown();
  NetworkChange baseline;
  hub->OnLocalNetworkChanged(baseline);
  EXPECT_TRUE(log.empty());
  hub->CancelShutdownRequest();
}

// B216: the relay answering again is the UI's "reconnected" signal; it arrives on the UI thread (posted), and only
// when the health turns Ok.
TEST(HubListenerTest, ThePollTurningOkIsPostedToTheUiAsPollOk) {
  LinkFixture f;
  AppRuntime::RunUITasks(); // nothing of an earlier test left
  std::vector<RelayRegistrationSignal> signals;
  f.hub->SetOnRelayRegistrationSignal([&signals](RelayRegistrationSignal signal) { signals.push_back(signal); });
  f.hub->OnBriefRelayHealthChanged(LinkFixture::Health::Failed);
  AppRuntime::RunUITasks();
  EXPECT_TRUE(signals.empty()) << "a failed poll alone says nothing about the registration";
  f.hub->OnBriefRelayHealthChanged(LinkFixture::Health::Ok);
  EXPECT_TRUE(signals.empty()) << "posted, not called on the poll worker";
  AppRuntime::RunUITasks();
  EXPECT_EQ(signals, (std::vector<RelayRegistrationSignal>{RelayRegistrationSignal::PollOk}));
  f.hub->SetOnRelayRegistrationSignal(nullptr);
  f.hub->OnBriefRelayHealthChanged(LinkFixture::Health::Ok);
  AppRuntime::RunUITasks();
  EXPECT_EQ(signals.size(), 1u) << "cleared: nothing more";
}

// A signal of a session that ended before the posted task ran never reaches the UI's callback.
TEST(HubListenerTest, ARegistrationSignalOfAnEndedSessionIsDropped) {
  LinkFixture f;
  AppRuntime::RunUITasks();
  std::vector<RelayRegistrationSignal> signals;
  f.hub->SetOnRelayRegistrationSignal([&signals](RelayRegistrationSignal signal) { signals.push_back(signal); });
  f.hub->OnBriefRelayHealthChanged(LinkFixture::Health::Ok);
  f.hub->InvalidateRelayRegistrationSignals(); // teardown / a new session before the posted task ran
  AppRuntime::RunUITasks();
  EXPECT_TRUE(signals.empty());
  f.hub->OnBriefRelayHealthChanged(LinkFixture::Health::Failed);
  f.hub->OnBriefRelayHealthChanged(LinkFixture::Health::Ok);
  AppRuntime::RunUITasks();
  EXPECT_EQ(signals, (std::vector<RelayRegistrationSignal>{RelayRegistrationSignal::PollOk}))
      << "the new session's own";
  f.hub->SetOnRelayRegistrationSignal(nullptr);
}

} // namespace
} // namespace pbr
