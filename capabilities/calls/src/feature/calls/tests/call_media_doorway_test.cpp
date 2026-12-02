// The device's doorway for inbound pair hellos (V056; live's LiveDevice in S3's last item): a hello is parked until its
// key, answered once, NACKed at teardown. From call_media_connect_coordinator_test (its connect sequence went to live's
// live_pair_leg_test with the pair leg).
#include "feature/calls/CallMediaDoorway.h"
#include "feature/calls/tests/calls_loopback_outbox.h"
#include "feature/calls/tests/calls_on_owner.h"
#include "feature/live/testing/InboundHelloFake.h"
#include "feature/live/testing/PairLegFakes.h"

#include "amp/L1/Clock.h"
#include "common/media/MediaSessionsOwner.h"
#include "common/runtime/AppRuntime.h"
#include "domain/call_media/MonotonicClock.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {
namespace {

constexpr const char* kPeer = "12D3KooWConnectPeer";

class CallMediaDoorwayTest : public ::testing::Test {
protected:
  void SetUp() override {
    AppRuntime::Initialize(MediaSessionsManualRuntimeConfig());
    AppRuntime::InitializeUI();
    transport_ = std::make_unique<live_testing::FakePairTransport>();
    doorway_ = std::make_unique<CallMediaDoorway>(*transport_, MonotonicClock::Process());
    doorway_events_ = DoorwayLoopback(doorway_.get());
  }

  void TearDown() override {
    OnCallsOwner([&] { doorway_->Shutdown(); });
    AppRuntime::Shutdown();
    doorway_events_.reset();
    doorway_.reset();
    transport_.reset();
    AppRuntime::ShutdownUI();
  }

  /** The fixture plays the session manager for the doorway. */
  static std::unique_ptr<CallsLoopbackOutbox<DoorwayEvent>> DoorwayLoopback(CallMediaDoorway* doorway) {
    auto loop =
        std::make_unique<CallsLoopbackOutbox<DoorwayEvent>>([doorway](DoorwayEvent& event) { doorway->Handle(event); });
    doorway->SetOutbox(loop->Get());
    return loop;
  }

  /** Pump UI and the calls owner until `done` or the budget runs out. */
  static bool PumpUntil(const std::function<bool()>& done, std::chrono::milliseconds budget) {
    const auto until = std::chrono::steady_clock::now() + budget;
    while (std::chrono::steady_clock::now() < until) {
      AppRuntime::RunUIAndOwnerTasks();
      if (done()) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    AppRuntime::RunUIAndOwnerTasks();
    return done();
  }

  std::unique_ptr<live_testing::FakePairTransport> transport_;
  std::unique_ptr<CallMediaDoorway> doorway_;
  std::unique_ptr<CallsLoopbackOutbox<DoorwayEvent>> doorway_events_;
};

/** Ports backed by test state (read on the calls owner). */
struct InboundFixture {
  std::atomic<bool> session_open{true};
  std::atomic<bool> key_stored{false};
  std::atomic<int> key_requests{0};
  std::atomic<int> accepted{0};
  std::mutex mu;
  std::string accepted_peer;

  CallMediaInboundPorts Ports() {
    CallMediaInboundPorts ports;
    ports.session_open = [this](const std::string&) { return session_open.load(); };
    ports.load_key = [this](const std::string&, uint32_t) -> std::optional<ByteVector> {
      if (key_stored.load()) {
        return ByteVector(32, 0x22);
      }
      return std::nullopt;
    };
    ports.request_key = [this](const std::string&) { key_requests.fetch_add(1); };
    ports.on_accepted = [this](const CallMediaInboundHello& hello) {
      {
        std::lock_guard lock(mu);
        accepted_peer = hello.peer_id;
      }
      accepted.fetch_add(1);
      CallMediaDirectCallbacks cbs;
      cbs.on_connected = []() {};
      return cbs;
    };
    return ports;
  }
};

CallMediaDirectConnectParams InboundParams() {
  CallMediaDirectConnectParams p;
  p.call_id = "call:inbound";
  p.media_epoch = 1;
  p.peer_key = kPeer;
  p.offerer = true;
  return p;
}

TEST_F(CallMediaDoorwayTest, InboundRejectedWithoutOpenSession) {
  InboundFixture fx;
  fx.session_open = false;
  fx.key_stored = true;
  doorway_->SetPorts(fx.Ports());
  auto params = InboundParams();
  CallMediaDirectCallbacks cbs;
  ASSERT_TRUE(transport_->DeliverHello(params, cbs));
  EXPECT_TRUE(params.media_key.empty()) << "empty key → transport NACKs";
  EXPECT_FALSE(cbs.on_connected);
  EXPECT_EQ(fx.accepted.load(), 0);
}

TEST_F(CallMediaDoorwayTest, InboundAcceptedWhenKeyStored) {
  InboundFixture fx;
  fx.key_stored = true;
  doorway_->SetPorts(fx.Ports());
  auto params = InboundParams();
  CallMediaDirectCallbacks cbs;
  ASSERT_TRUE(transport_->DeliverHello(params, cbs));
  EXPECT_EQ(params.media_key.size(), 32u);
  EXPECT_TRUE(cbs.on_connected);
  EXPECT_EQ(fx.accepted.load(), 1);
  std::lock_guard lock(fx.mu);
  EXPECT_EQ(fx.accepted_peer, kPeer) << "owner gets the dialer's mesh PeerId";
}

// The offerer often dials before the relay delivers the key: the hello is parked (no thread
// waits), asking for the key, and answered as soon as it lands.
TEST_F(CallMediaDoorwayTest, InboundWaitsForKeyAndWakesOnNotify) {
  InboundFixture fx;
  doorway_->SetKeyWaitMsForTest(10000);
  doorway_->SetPorts(fx.Ports());
  auto answer = transport_->inbound.Deliver(InboundParams());
  ASSERT_TRUE(answer);
  ASSERT_TRUE(PumpUntil([&] { return fx.key_requests.load() >= 1; }, std::chrono::seconds(2)));
  EXPECT_FALSE(test::InboundHelloFake::Answered(answer)) << "parked until the key lands";
  fx.key_stored = true;
  doorway_->NotifyKeyAvailable();
  AppRuntime::RunUIAndOwnerTasks();
  ASSERT_TRUE(test::InboundHelloFake::Answered(answer)) << "the notify answers at once, not at the next poll";
  EXPECT_EQ(answer->params.media_key.size(), 32u);
  EXPECT_EQ(fx.accepted.load(), 1);
}

TEST_F(CallMediaDoorwayTest, InboundKeyTimeoutRejects) {
  InboundFixture fx;
  doorway_->SetKeyWaitMsForTest(100);
  doorway_->SetPorts(fx.Ports());
  auto params = InboundParams();
  CallMediaDirectCallbacks cbs;
  ASSERT_TRUE(transport_->DeliverHello(params, cbs));
  EXPECT_TRUE(params.media_key.empty());
  EXPECT_EQ(fx.accepted.load(), 0);
  EXPECT_GE(fx.key_requests.load(), 1) << "asks for the key while waiting";
}

// THREADING.md: teardown answers (NACKs) a hello parked on the key and drops the raw-this handler.
TEST_F(CallMediaDoorwayTest, ShutdownReleasesWaitingHelloAndDropsHandler) {
  InboundFixture fx;
  doorway_->SetKeyWaitMsForTest(10000);
  doorway_->SetPorts(fx.Ports());
  auto answer = transport_->inbound.Deliver(InboundParams());
  ASSERT_TRUE(answer);
  ASSERT_TRUE(PumpUntil([&] { return fx.key_requests.load() >= 1; }, std::chrono::seconds(2)));
  OnCallsOwner([&] { doorway_->Shutdown(); });
  ASSERT_TRUE(test::InboundHelloFake::Answered(answer)) << "answered by Shutdown itself";
  EXPECT_TRUE(answer->params.media_key.empty()) << "NACK";
  EXPECT_EQ(fx.accepted.load(), 0);
  auto again = InboundParams();
  CallMediaDirectCallbacks again_cbs;
  EXPECT_FALSE(transport_->DeliverHello(again, again_cbs)) << "handler cleared";
}

// A replacement doorway installs its handler before the old one is destroyed: the old one must not
// clear it on its way out.
TEST_F(CallMediaDoorwayTest, DestroyingOldDoorwayKeepsReplacementHandler) {
  InboundFixture old_fx;
  InboundFixture new_fx;
  new_fx.key_stored = true;
  doorway_->SetPorts(old_fx.Ports());
  auto replacement = std::make_unique<CallMediaDoorway>(*transport_, MonotonicClock::Process());
  auto replacement_events = DoorwayLoopback(replacement.get());
  replacement->SetPorts(new_fx.Ports());
  doorway_events_.reset();
  OnCallsOwner([&] { doorway_ = std::move(replacement); }); // destroys the old doorway
  doorway_events_ = std::move(replacement_events);
  auto params = InboundParams();
  CallMediaDirectCallbacks cbs;
  ASSERT_TRUE(transport_->DeliverHello(params, cbs));
  EXPECT_EQ(new_fx.accepted.load(), 1);
  EXPECT_EQ(old_fx.accepted.load(), 0);
}

// live-sessions S2: a parked hello's key wait counts on the doorway's clock (its owner's), so a manual clock decides
// when it gives up — the wait itself takes no real time.
TEST_F(CallMediaDoorwayTest, InboundKeyWaitEndsOnTheDoorwaysClock) {
  pp::adp::VirtualClock clock(1'000'000);
  InboundFixture fx;
  auto doorway = std::make_unique<CallMediaDoorway>(*transport_, clock);
  auto doorway_events = DoorwayLoopback(doorway.get());
  doorway->SetKeyWaitMsForTest(5000);
  doorway->SetPorts(fx.Ports());
  auto answer = transport_->inbound.Deliver(InboundParams());
  ASSERT_TRUE(answer);
  ASSERT_TRUE(PumpUntil([&] { return fx.key_requests.load() >= 1; }, std::chrono::seconds(2)));

  clock.Advance(4999);
  doorway->NotifyKeyAvailable(); // a recheck; still no key
  AppRuntime::RunUIAndOwnerTasks();
  EXPECT_FALSE(test::InboundHelloFake::Answered(answer)) << "1 ms short of its wait: still parked";

  clock.Advance(1);
  doorway->NotifyKeyAvailable();
  AppRuntime::RunUIAndOwnerTasks();
  ASSERT_TRUE(test::InboundHelloFake::Answered(answer)) << "its wait is over";
  EXPECT_TRUE(answer->params.media_key.empty()) << "NACK: the offerer retries";
  EXPECT_EQ(fx.accepted.load(), 0);
  OnCallsOwner([&] {
    doorway->Shutdown();
    doorway.reset(); // before the clock it reads
  });
}

} // namespace
} // namespace pbr
