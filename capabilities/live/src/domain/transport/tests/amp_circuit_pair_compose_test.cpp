#include "mesh/l4/circuit/CircuitRelayTypes.h"
#include "mesh/l4/circuit/client/AmpCircuitHopRegistry.h"
#include "lib/live/LiveBundleLogic.h"
#include "domain/transport/LiveLinkCoordinator.h"
#include "lib/live/LivePairSessionLogic.h"
#include "mesh/l4/circuit/client/CircuitClientCoordinator.h"
#include "mesh/l4/circuit/serve/CircuitRelayServer.h"
#include "amp/L3/ChannelWire.h"
#include "amp/link/Types.h"
#include "mesh/testing/mesh_triple_harness.h"
#include "common/MeshAlias.h"

#include <gtest/gtest.h>
#include <type_traits>
#include <sodium.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace pbr {
namespace {

struct LinkCompletion {
  std::atomic<bool> finished{false};
  Roe<void> result = Error("pending");
  /** A connect's code (LiveTransportErr::Ok on success or for a migration result). */
  LiveTransportErr code = LiveTransportErr::Ok;

  /** Takes a connect's coded result or a migration's plain one. */
  auto Fn() {
    return [this](auto r) {
      if constexpr (std::is_same_v<decltype(r), LiveTransportRoe>) {
        code = r ? LiveTransportErr::Ok : r.error().GetCode();
      }
      result = r ? Roe<void>() : Roe<void>(Error(r.error().message));
      finished.store(true, std::memory_order_release);
    };
  }

  void PumpUntilDone(mesh::test::AmpMeshTripleHarness& harness, const size_t max_rounds = 2500) {
    harness.PumpUntil([this] { return finished.load(std::memory_order_acquire); }, max_rounds);
    ASSERT_TRUE(finished.load(std::memory_order_acquire)) << "leg completion timed out";
  }
};

/**
 * A has no ADP path to B; 1:1 call-media uses nested Session over Amp circuit ([A024]).
 */
/** The failure a mesh completion carries for `Result` (pp-cpp-mesh docs/ERRORS.md). */
template <typename Result>
struct WaitFailure {
  using type = Error;
};
template <>
struct WaitFailure<mesh::CircuitTunnelBridgeResult> {
  using type = mesh::CircuitClientCoordinator::Failure;
};

class AmpCircuitPairComposeTest : public ::testing::Test {
protected:
  void SetUp() override {
    ASSERT_GE(sodium_init(), 0);
    auto created = mesh::test::AmpMeshTripleHarness::Create();
    ASSERT_TRUE(static_cast<bool>(created)) << created.error().message;
    harness_ = std::move(*created);

    // A↔R and R↔B only — A must not dial B directly.
    ASSERT_TRUE(static_cast<bool>(harness_->mgr_a().RegisterEndpoint("relay", harness_->ma_r)));
    ASSERT_TRUE(static_cast<bool>(harness_->mgr_r().RegisterEndpoint("a", harness_->ma_a)));
    ASSERT_TRUE(static_cast<bool>(harness_->mgr_r().RegisterEndpoint("b", harness_->ma_b)));
    ASSERT_TRUE(static_cast<bool>(harness_->mgr_r().RegisterEndpoint(harness_->peer_id_b, harness_->ma_b)));
    ASSERT_TRUE(static_cast<bool>(harness_->mgr_b().RegisterEndpoint("relay", harness_->ma_r)));

    harness_->mgr_a().EnableNestedCarrierAccept(true);
    harness_->mgr_b().EnableNestedCarrierAccept(true);

    hops_ = std::make_unique<mesh::AmpCircuitHopRegistry>();
    circuit_r_ = std::make_unique<mesh::CircuitRelayServer>(*harness_->runtime_r);
    circuit_a_ = std::make_unique<mesh::CircuitClientCoordinator>(*harness_->runtime_a);
    a_call_ = std::make_unique<LiveLinkCoordinator>(*harness_->runtime_a, *harness_->clock);
    b_call_ = std::make_unique<LiveLinkCoordinator>(*harness_->runtime_b, *harness_->clock);

    circuit_r_->Start();
    circuit_r_->SetServeInbound(true);
    circuit_a_->Start();
    a_call_->Start();
    b_call_->Start();
  }

  void TearDown() override {
    if (a_call_) {
      a_call_->Stop();
    }
    if (b_call_) {
      b_call_->Stop();
    }
    if (circuit_a_) {
      circuit_a_->Stop();
    }
    if (circuit_r_) {
      circuit_r_->Stop();
    }
    a_call_.reset();
    b_call_.reset();
    circuit_a_.reset();
    circuit_r_.reset();
    hops_.reset();
    harness_.reset();
  }

  template <typename Result>
  struct Wait {
    using Failure = typename WaitFailure<Result>::type;
    using RoeT = pp::ResultOrError<Result, Failure>;
    std::atomic<bool> done{false};
    RoeT result = Pending();

    static Failure Pending() {
      Failure pending;
      pending.message = "pending";
      return pending;
    }

    std::function<void(RoeT)> Fn() {
      return [this](RoeT r) {
        result = std::move(r);
        done.store(true, std::memory_order_release);
      };
    }

    pp::amp::PeerLinkManager::LinkCb LinkFn() {
      return [this](pp::amp::PeerLinkManager::LinkRoe r) {
        if (r) {
          result = Roe<void>();
        } else {
          result = Error(r.error().message);
        }
        done.store(true, std::memory_order_release);
      };
    }

    void PumpUntilDone(mesh::test::AmpMeshTripleHarness& harness, const size_t max_rounds = 2000) {
      harness.PumpUntil([this] { return done.load(std::memory_order_acquire); }, max_rounds);
      ASSERT_TRUE(done.load(std::memory_order_acquire));
    }
  };

  /**
   * @param peer_id_only when true, omit target_multiaddr (hop must already know B — warm path).
   * @param override_multiaddr when set (and not peer_id_only), send this MA to the hop (poison probe).
   */
  Roe<void> EstablishNestedPairPath(bool peer_id_only = false, const std::string& override_multiaddr = {}) {
    mesh::CircuitBridgeTarget target;
    target.target_peer_id = harness_->peer_id_b;
    if (!peer_id_only) {
      target.target_multiaddr = override_multiaddr.empty() ? harness_->ma_b : override_multiaddr;
    }
    target.target_protocol = pp::amp::kAmpCircuitCarrierProtocolId;

    Wait<mesh::CircuitTunnelBridgeResult> bridge_wait;
    auto tunnel_id = circuit_a_->StartBridge("relay", target, {}, {}, bridge_wait.Fn(), 8000);
    if (!tunnel_id) {
      return Error("start bridge failed");
    }
    bridge_wait.PumpUntilDone(*harness_);
    if (!bridge_wait.result) {
      return Error(bridge_wait.result.error().message);
    }
    if (!bridge_wait.result->session) {
      return Error("bridge without a session");
    }

    Wait<void> nested_wait;
    harness_->mgr_a().EstablishNestedOverCarrier(harness_->peer_id_b, bridge_wait.result->session, true,
                                                 nested_wait.LinkFn());
    nested_wait.PumpUntilDone(*harness_);
    if (!nested_wait.result) {
      return nested_wait.result.error();
    }
    if (!harness_->mgr_a().IsConnected(harness_->peer_id_b)) {
      return Error("nested link not connected on A");
    }
    (void)hops_->Install(harness_->peer_id_b, "relay", pp::amp::kAmpCircuitCarrierProtocolId,
                         bridge_wait.result->session, tunnel_id);
    return {};
  }

  std::unique_ptr<mesh::test::AmpMeshTripleHarness> harness_;
  std::unique_ptr<mesh::AmpCircuitHopRegistry> hops_;
  std::unique_ptr<mesh::CircuitRelayServer> circuit_r_;
  std::unique_ptr<mesh::CircuitClientCoordinator> circuit_a_;
  std::unique_ptr<LiveLinkCoordinator> a_call_;
  std::unique_ptr<LiveLinkCoordinator> b_call_;
};

// K003 end to end: the bridge request carries `standby_priority`; the relay refuses a standby
// circuit once its (priority-scaled) capacity is used, while higher priorities still get in.
TEST_F(AmpCircuitPairComposeTest, RelayRefusesStandbyCircuitsLowestPriorityFirst) {
  circuit_r_->SetStandbyLimits(/*max_standby=*/2, /*max_per_dialer=*/4); // Low: < 1, High: < 2
  const auto bridge = [&](mesh::CircuitStandbyPriority priority) {
    mesh::CircuitBridgeTarget target;
    target.target_peer_id = harness_->peer_id_b;
    target.target_multiaddr = harness_->ma_b;
    target.target_protocol = pp::amp::kAmpCircuitCarrierProtocolId;
    target.standby_priority = priority;
    Wait<mesh::CircuitTunnelBridgeResult> wait;
    EXPECT_TRUE(circuit_a_->StartBridge("relay", target, {}, {}, wait.Fn(), 8000));
    wait.PumpUntilDone(*harness_);
    if (!wait.result) {
      return std::string("error: ") + wait.result.error().message;
    }
    return std::string("ok");
  };
  EXPECT_EQ(bridge(mesh::CircuitStandbyPriority::Low), "ok");
  EXPECT_NE(bridge(mesh::CircuitStandbyPriority::Low).find("standby refused"), std::string::npos) << "Low: half full";
  EXPECT_EQ(bridge(mesh::CircuitStandbyPriority::High), "ok") << "High still fits";
  EXPECT_EQ(bridge(mesh::CircuitStandbyPriority::None), "ok") << "a primary circuit is never refused for standby load";
}

// Hard-lab flip (teardown hang): a bridge request whose send fails at once closes the channel
// inline, and the channel's closed callback takes the coordinator's lock — the client used to send
// while holding it and the I/O thread deadlocked on itself. The bridge must fail, not hang.
TEST_F(AmpCircuitPairComposeTest, BridgeRequestThatCannotBeSentFailsInsteadOfDeadlocking) {
  mesh::CircuitBridgeTarget target;
  target.target_peer_id = harness_->peer_id_b;
  target.target_multiaddr = std::string(8 * 1024 * 1024, 'x'); // over every channel's size limit
  target.target_protocol = pp::amp::kAmpCircuitCarrierProtocolId;
  Wait<mesh::CircuitTunnelBridgeResult> wait;
  ASSERT_TRUE(circuit_a_->StartBridge("relay", target, {}, {}, wait.Fn(), 8000));
  wait.PumpUntilDone(*harness_);
  const bool bridged = static_cast<bool>(wait.result);
  EXPECT_FALSE(bridged) << "an unsendable request cannot bridge";
}

TEST_F(AmpCircuitPairComposeTest, CircuitNestedHelloAndEncryptedAudioRoundTrip) {
  ASSERT_FALSE(harness_->mgr_a().GetLinkSnapshot(harness_->peer_id_b).has_endpoint);
  ASSERT_FALSE(harness_->mgr_a().IsConnected(harness_->peer_id_b));

  auto nested = EstablishNestedPairPath();
  ASSERT_TRUE(nested) << nested.error().message;
  ASSERT_TRUE(harness_->mgr_a().IsConnected(harness_->peer_id_b));
  ASSERT_TRUE(harness_->mgr_b().FindLinkByPeerId(harness_->peer_id_a) != nullptr);

  const std::string session_id = "call-amp-circuit-nested";
  ByteVector media_key(32, 0x42);

  std::mutex mu;
  std::condition_variable cv;
  bool answerer_connected = false;
  bool got_audio = false;
  std::vector<uint8_t> received;

  b_call_->SetInboundHandler(AnswerInline([&](LivePairConnectParams& params, LivePairCallbacks& cbs) {
    params.media_key = media_key;
    params.frame_context = "frames|pair"; // the product's seal context (calls: CallMediaPairContext)
    params.session_id = session_id;
    params.media_epoch = 1;
    params.offerer = false;
    cbs.on_connected = [&] {
      std::lock_guard lock(mu);
      answerer_connected = true;
      cv.notify_one();
    };
    cbs.on_audio = [&](const std::vector<uint8_t>& opus) {
      std::lock_guard lock(mu);
      received = opus;
      got_audio = true;
      cv.notify_one();
    };
  }));

  LivePairConnectParams params;
  params.peer_key = harness_->peer_id_b;
  params.session_id = session_id;
  params.media_epoch = 1;
  params.media_key = media_key;
  params.frame_context = "frames|pair"; // the product's seal context (calls: CallMediaPairContext)
  params.offerer = true;

  std::atomic<bool> offerer_connected{false};
  LivePairCallbacks cbs;
  cbs.on_connected = [&] {
    offerer_connected.store(true, std::memory_order_release);
    cv.notify_one();
  };

  LinkCompletion leg_done;
  const LiveLinkId leg_id = a_call_->StartLink(params, std::move(cbs), leg_done.Fn(), 8000);
  ASSERT_TRUE(leg_id);

  leg_done.PumpUntilDone(*harness_);
  ASSERT_TRUE(leg_done.result) << leg_done.result.error().message;

  harness_->PumpUntil([&] { return answerer_connected && offerer_connected.load(std::memory_order_acquire); }, 2500);
  ASSERT_TRUE(answerer_connected);
  ASSERT_TRUE(offerer_connected.load(std::memory_order_acquire));

  const std::vector<uint8_t> opus = {0xca, 0xfe, 0xba, 0xbe};
  auto sent = a_call_->SendAudio(leg_id, opus, 1, 0);
  ASSERT_TRUE(sent) << sent.error().message;

  harness_->PumpUntil([&] { return got_audio; }, 2500);
  EXPECT_EQ(received, opus);
  EXPECT_EQ(a_call_->Phase(), LivePairSessionPhase::MediaReady);
  EXPECT_EQ(b_call_->Phase(), LivePairSessionPhase::MediaReady);
  // Path label truth: both ends report the relay carrier (answerer showed "Punched" — dogfood 2026-09-24).
  EXPECT_EQ(a_call_->ActiveLinkKind(), LiveLinkKind::Relayed);
  EXPECT_EQ(b_call_->ActiveLinkKind(), LiveLinkKind::Relayed);
  // A relayed call's link figures are those of the association to the relay under the carrier.
  EXPECT_TRUE(a_call_->ActiveLinkCounters().available);
  EXPECT_TRUE(b_call_->ActiveLinkCounters().available);

  a_call_->DetachLink(leg_id);
  harness_->PumpUntil([&] { return a_call_->Phase() == LivePairSessionPhase::Idle; }, 500);
  EXPECT_EQ(a_call_->Phase(), LivePairSessionPhase::Idle);
}

// #235 (callee side): B's own dial to A's dead address holds A's dial key when A's relay carrier
// arrives, so the accepted carrier is not aliased under it. B's call leg opens on that carrier
// instead of waiting on the dead dial until the call times out.
TEST_F(AmpCircuitPairComposeTest, LinkOpensOnTheCarrierWhileADeadDialHoldsTheKey) {
  const std::string dead = "/ip4/192.0.2.1/udp/1/adp/2/p2p/" + harness_->peer_id_a;
  ASSERT_TRUE(static_cast<bool>(harness_->mgr_b().RegisterEndpoint(harness_->peer_id_a, dead)));
  harness_->mgr_b().EnsureAssociation(harness_->peer_id_a, [](pp::amp::PeerLinkManager::LinkRoe) {});
  harness_->PumpAll();

  auto nested = EstablishNestedPairPath();
  ASSERT_TRUE(nested) << nested.error().message;
  auto* keyed = harness_->mgr_b().FindLink(harness_->peer_id_a);
  ASSERT_TRUE(keyed && !keyed->IsCarrierBacked() && keyed->Phase() != pp::amp::PeerLinkPhase::Connected)
      << "the dead dial still holds the key";
  ASSERT_NE(harness_->mgr_b().FindConnectedLinkByPeerId(harness_->peer_id_a, pp::amp::TransportClass::Carrier),
            nullptr);

  const ByteVector media_key(32, 0x42);
  a_call_->SetInboundHandler(AnswerInline([&](LivePairConnectParams& params, LivePairCallbacks&) {
    params.media_key = media_key;
    params.frame_context = "frames|pair"; // the product's seal context (calls: CallMediaPairContext)
    params.session_id = "call-235";
    params.offerer = true;
  }));
  LivePairConnectParams params;
  params.peer_key = harness_->peer_id_a;
  params.session_id = "call-235";
  params.media_key = media_key;
  params.frame_context = "frames|pair"; // the product's seal context (calls: CallMediaPairContext)
  params.offerer = false;
  LinkCompletion leg_done;
  const LiveLinkId leg_id = b_call_->StartLink(params, {}, leg_done.Fn(), 8000);
  ASSERT_TRUE(leg_id);
  // Far fewer rounds than the dead dial's give-up: only the carrier can settle this.
  harness_->PumpUntil([&] { return leg_done.finished.load(std::memory_order_acquire); }, 600);
  ASSERT_TRUE(leg_done.finished.load(std::memory_order_acquire)) << "the leg waited on the dead dial";
  ASSERT_TRUE(leg_done.result) << leg_done.result.error().message;
  EXPECT_EQ(b_call_->ActiveLinkKind(), LiveLinkKind::Relayed);
  b_call_->DetachLink(leg_id);
}

// A live relayed call must keep caller→callee audio through the disturbances a real call sees:
// reservation renewals (k2), reserves aimed at the callee, lease expiry, burst loss on the relay hop.
// Dogfood 2026-09-24 16:17 lost that direction mid-call; these ruled out each local cause.
class RelayedSessionDisturbanceTest : public AmpCircuitPairComposeTest {
protected:
  bool SessionLive() {
    auto nested = EstablishNestedPairPath();
    if (!nested) {
      ADD_FAILURE() << nested.error().message;
      return false;
    }
    b_call_->SetInboundHandler(AnswerInline([this](LivePairConnectParams& params, LivePairCallbacks& cbs) {
      params.media_key = ByteVector(32, 0x42);
      params.frame_context = "frames|pair"; // the product's seal context (calls: CallMediaPairContext)
      params.session_id = "call-renew-probe";
      params.media_epoch = 1;
      params.offerer = false;
      cbs.on_connected = [this] { answerer_connected_ = true; };
      cbs.on_audio = [this](const std::vector<uint8_t>& opus) { received_ = opus; };
    }));
    LivePairConnectParams params;
    params.peer_key = harness_->peer_id_b;
    params.session_id = "call-renew-probe";
    params.media_epoch = 1;
    params.media_key = ByteVector(32, 0x42);
    params.frame_context = "frames|pair"; // the product's seal context (calls: CallMediaPairContext)
    params.offerer = true;
    LivePairCallbacks cbs;
    cbs.on_connected = [this] { offerer_connected_ = true; };
    leg_id_ = a_call_->StartLink(params, std::move(cbs), leg_done_.Fn(), 8000);
    leg_done_.PumpUntilDone(*harness_);
    harness_->PumpUntil([&] { return answerer_connected_ && offerer_connected_.load(); }, 2500);
    return answerer_connected_ && offerer_connected_.load() && AudioReaches({0x01}, 1);
  }

  bool AudioReaches(const std::vector<uint8_t>& opus, uint32_t seq) {
    received_.clear();
    if (!a_call_->SendAudio(leg_id_, opus, seq, 0)) {
      return false;
    }
    harness_->PumpUntil([&] { return received_ == opus; }, 1500);
    return received_ == opus;
  }

  void Reserve(const std::string& relay_key) {
    Wait<mesh::CircuitTunnelBridgeResult> w;
    (void)circuit_a_->StartReserve(relay_key, w.Fn(), 15000);
    w.PumpUntilDone(*harness_, 1500);
  }

  LiveLinkId leg_id_{};
  LinkCompletion leg_done_;
  bool answerer_connected_ = false;
  std::atomic<bool> offerer_connected_{false};
  std::vector<uint8_t> received_;
};

TEST_F(RelayedSessionDisturbanceTest, OffererReserveOnCarryingRelayKeepsAudio) {
  ASSERT_TRUE(SessionLive());
  Reserve("relay");
  EXPECT_TRUE(AudioReaches({0x02, 0x02}, 2)) << "caller→callee audio lost after reserve on the carrying relay";
}

// Dogfood timeline: both ends parked on R before the call; B runs the product circuit coordinator
// (not serving); A renews on R and (B41 gap) on B every 10 s while earlier leases expire.
TEST_F(RelayedSessionDisturbanceTest, RenewalsOverTimeKeepAudioBothWays) {
  mesh::CircuitClientCoordinator circuit_b(*harness_->runtime_b);
  circuit_b.Start();
  {
    Wait<mesh::CircuitTunnelBridgeResult> wb;
    (void)circuit_b.StartReserve("relay", wb.Fn(), 15000);
    wb.PumpUntilDone(*harness_, 1500);
  }
  Reserve("relay");
  ASSERT_TRUE(SessionLive());

  std::vector<uint8_t> back;
  for (int round = 0; round < 4; ++round) {
    for (int i = 0; i < 40; ++i) { // 10 s of Amp time
      harness_->clock->Advance(250);
      harness_->PumpAll();
    }
    Reserve("relay");
    Reserve(harness_->peer_id_b);
    {
      Wait<mesh::CircuitTunnelBridgeResult> wb;
      (void)circuit_b.StartReserve("relay", wb.Fn(), 15000);
      wb.PumpUntilDone(*harness_, 1500);
    }
    const uint8_t tag = static_cast<uint8_t>(0x10 + round);
    EXPECT_TRUE(AudioReaches({tag, tag}, 10u + static_cast<uint32_t>(round)))
        << "caller→callee audio lost after renewal round " << round;
    EXPECT_EQ(a_call_->Phase(), LivePairSessionPhase::MediaReady) << "round " << round;
    EXPECT_EQ(b_call_->Phase(), LivePairSessionPhase::MediaReady) << "round " << round;
  }
  circuit_b.Stop();
}

// Same, with real-time lease expiry (the circuit coordinator's leases use steady_clock): 300 ms leases renewed
// every 200 ms, so superseded reservations expire and tear down on client and relay mid-call.
TEST_F(RelayedSessionDisturbanceTest, LeaseExpiryDuringSessionKeepsAudio) {
  mesh::CircuitClientCoordinator circuit_b(*harness_->runtime_b);
  circuit_b.Start();
  auto reserve = [&](mesh::CircuitClientCoordinator& c, const std::string& key) {
    Wait<mesh::CircuitTunnelBridgeResult> w;
    (void)c.StartReserve(key, w.Fn(), 300);
    w.PumpUntilDone(*harness_, 1500);
  };
  reserve(circuit_b, "relay");
  reserve(*circuit_a_, "relay");
  ASSERT_TRUE(SessionLive());
  for (int round = 0; round < 12; ++round) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
    while (std::chrono::steady_clock::now() < until) {
      harness_->PumpAll();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    reserve(*circuit_a_, "relay");
    reserve(*circuit_a_, harness_->peer_id_b);
    reserve(circuit_b, "relay");
    const uint8_t tag = static_cast<uint8_t>(0x20 + round);
    ASSERT_TRUE(AudioReaches({tag, tag}, 20u + static_cast<uint32_t>(round)))
        << "caller→callee audio lost after lease round " << round;
  }
  circuit_b.Stop();
}

// ~2 s blackout on the relay hop (longer than ADP reliable retransmits) must not wedge one direction.
TEST_F(RelayedSessionDisturbanceTest, BurstLossOnRelayRecovers) {
  ASSERT_TRUE(SessionLive());
  // Keep media flowing while R's sends are blacked out for 2 s of Amp time.
  harness_->io_r->SetDropRate(1.0);
  for (int i = 0; i < 40; ++i) {
    (void)a_call_->SendAudio(leg_id_, {0x55}, 100u + static_cast<uint32_t>(i), 0);
    harness_->clock->Advance(50);
    harness_->PumpAll();
  }
  harness_->io_r->SetDropRate(0.0);
  for (int i = 0; i < 40; ++i) {
    harness_->clock->Advance(50);
    harness_->PumpAll();
  }
  EXPECT_TRUE(AudioReaches({0x66, 0x66}, 200)) << "caller→callee audio did not recover after burst loss";
  EXPECT_EQ(b_call_->Phase(), LivePairSessionPhase::MediaReady);
}

// Hard lab CGNAT stack (delay 80 ms + 1 % loss on the caller) / dogfood 2026-09-24 16:17: the hop
// bound the dialer's circuit channel as Control (Reliable, strict in-order) while the dialer sends
// the call-media carrier best-effort. One lost / reordered caller frame and the hop rejected every
// later one ("out of order seq"): caller→callee dead for the rest of the call, reverse fine.
TEST_F(RelayedSessionDisturbanceTest, OffererUplinkLossDoesNotWedgeOffererToAnswerer) {
  ASSERT_TRUE(SessionLive());
  harness_->io_a->SetRngSeed(7);
  harness_->io_a->SetDropRate(0.2);
  for (int i = 0; i < 60; ++i) {
    (void)a_call_->SendAudio(leg_id_, {0x77}, 300u + static_cast<uint32_t>(i), 0);
    harness_->clock->Advance(20);
    harness_->PumpAll();
  }
  harness_->io_a->SetDropRate(0.0);
  EXPECT_TRUE(AudioReaches({0x78, 0x78}, 400)) << "caller→callee wedged after caller uplink loss";
  EXPECT_EQ(b_call_->Phase(), LivePairSessionPhase::MediaReady);
}

TEST_F(RelayedSessionDisturbanceTest, OffererReserveOnAnswererViaCarrierKeepsAudio) {
  ASSERT_TRUE(SessionLive());
  Reserve(harness_->peer_id_b);
  EXPECT_TRUE(AudioReaches({0x03, 0x03}, 3))
      << "caller→callee audio lost after reserve on the callee via nested carrier";
}

// Dogfood 2026-09-24 (call-path-resilience k0 red test): call rides the relay carrier, a direct
// (punched) link to the same peer comes up, then the relay path goes silent. Design (K001/K002,
// M4/M5): media continues on the direct path. Today the leg is pinned to the carrier mux and
// tears down with "amp call-media: peer link lost". Enable when k3/k4 land.
// k0's red test, green since k3-3: a relayed call whose peer becomes reachable over a direct link
// (a punch landed) moves there by itself; the relay then goes silent and the call does not notice.
TEST_F(AmpCircuitPairComposeTest, SessionSurvivesRelaySilenceWithDirectPath) {
  auto nested = EstablishNestedPairPath();
  ASSERT_TRUE(nested) << nested.error().message;

  const std::string session_id = "call-relay-then-direct";
  ByteVector media_key(32, 0x42);
  std::atomic<bool> answerer_connected{false};
  std::mutex mu;
  std::vector<uint8_t> received;
  b_call_->SetInboundHandler(AnswerInline([&](LivePairConnectParams& params, LivePairCallbacks& cbs) {
    params.media_key = media_key;
    params.frame_context = "frames|pair"; // the product's seal context (calls: CallMediaPairContext)
    params.session_id = session_id;
    params.media_epoch = 1;
    params.offerer = false;
    cbs.on_connected = [&] { answerer_connected = true; };
    cbs.on_audio = [&](const std::vector<uint8_t>& opus) {
      std::lock_guard lock(mu);
      received = opus;
    };
  }));

  LivePairConnectParams params;
  params.peer_key = harness_->peer_id_b;
  params.session_id = session_id;
  params.media_epoch = 1;
  params.media_key = media_key;
  params.frame_context = "frames|pair"; // the product's seal context (calls: CallMediaPairContext)
  params.offerer = true;
  std::atomic<bool> offerer_connected{false};
  LivePairCallbacks cbs;
  cbs.on_connected = [&] { offerer_connected.store(true, std::memory_order_release); };
  LinkCompletion leg_done;
  const LiveLinkId leg_id = a_call_->StartLink(params, std::move(cbs), leg_done.Fn(), 8000);
  ASSERT_TRUE(leg_id);
  leg_done.PumpUntilDone(*harness_);
  ASSERT_TRUE(leg_done.result) << leg_done.result.error().message;
  harness_->PumpUntil([&] { return answerer_connected.load() && offerer_connected.load(); }, 2500);
  ASSERT_EQ(a_call_->ActiveLinkKind(), LiveLinkKind::Relayed);

  // "Punch" succeeds: a direct ADP link A↔B now coexists with the nested carrier link (A026).
  ASSERT_TRUE(static_cast<bool>(harness_->mgr_a().RegisterEndpoint("b-direct", harness_->ma_b)));
  Wait<void> direct_wait;
  harness_->mgr_a().EnsureAssociation("b-direct", direct_wait.LinkFn());
  direct_wait.PumpUntilDone(*harness_);
  ASSERT_TRUE(direct_wait.result) << direct_wait.result.error().message;

  // The call moves onto it by itself (media flowing both ways, as in a call).
  uint32_t seq = 0;
  const auto send_both = [&] {
    (void)a_call_->SendAudio(leg_id, {0x01}, ++seq, 0);
    (void)b_call_->SendAudio(b_call_->PrimaryLinkId(), {0x02}, seq, 0);
  };
  for (int i = 0; i < 400 && (a_call_->ActiveLinkKind() != LiveLinkKind::Direct ||
                              b_call_->ActiveLinkKind() != LiveLinkKind::Direct);
       ++i) {
    send_both();
    harness_->PumpAll();
  }
  ASSERT_EQ(a_call_->ActiveLinkKind(), LiveLinkKind::Direct);
  ASSERT_EQ(b_call_->ActiveLinkKind(), LiveLinkKind::Direct);

  // Relay goes silent (its sends dropped); run past the ADP liveness window on the Amp clock.
  harness_->io_r->SetDropRate(1.0);
  for (int i = 0; i < 40; ++i) {
    harness_->clock->Advance(250);
    send_both();
    harness_->PumpAll();
  }

  EXPECT_EQ(a_call_->Phase(), LivePairSessionPhase::MediaReady);
  EXPECT_EQ(b_call_->Phase(), LivePairSessionPhase::MediaReady);
  const std::vector<uint8_t> opus = {0x0d, 0x1e, 0xc7};
  auto sent = a_call_->SendAudio(leg_id, opus, ++seq, 0);
  ASSERT_TRUE(sent) << sent.error().message;
  harness_->PumpUntil(
      [&] {
        std::lock_guard lock(mu);
        return received == opus;
      },
      2500);
  std::lock_guard lock(mu);
  EXPECT_EQ(received, opus) << "audio must keep flowing on the direct path";
}

// k3-2 make-before-break: a call on the relay moves to a direct link while audio keeps flowing —
// every frame arrives once, in order — then the relay path is released and the relay can go
// silent without touching the call.
class LivePathMigrationTest : public AmpCircuitPairComposeTest {
protected:
  /** Relayed call A (offerer) → B, plus (unless `with_direct` is false) a coexisting direct A↔B link. */
  void LiveRelayedSessionWithDirectLink(const bool with_direct = true) {
    // These tests drive MigrateLink themselves (the automatic move has its own test).
    a_call_->SetAutoMigrateToDirect(false);
    b_call_->SetAutoMigrateToDirect(false);
    auto nested = EstablishNestedPairPath();
    ASSERT_TRUE(nested) << nested.error().message;
    b_call_->SetInboundHandler(AnswerInline([&](LivePairConnectParams& params, LivePairCallbacks& cbs) {
      params.media_key = key_;
      params.frame_context = "frames|pair"; // the product's seal context (calls: CallMediaPairContext)
      params.session_id = call_id_;
      params.media_epoch = 1;
      params.offerer = false;
      cbs.on_connected = [&] { b_connected_ = true; };
      cbs.on_media = [&](uint8_t channel, const LiveFrameInfo& info, const std::vector<uint8_t>&) {
        if (channel == 0) {
          std::lock_guard lock(mu_);
          b_seqs_.push_back(info.seq);
        }
      };
      cbs.on_path_changed = [&](LiveLinkKind kind) { b_path_ = kind; };
      cbs.on_path_lost = [&] { ++b_lost_; };
      cbs.on_failed = [&](const LiveTransportFailure& failure) {
        b_fail_code_ = failure.GetCode();
        b_failed_ = true;
      };
      cbs.on_remote_ended = [&] { ++b_ended_; };
    }));
    LivePairConnectParams params;
    params.peer_key = harness_->peer_id_b;
    params.session_id = call_id_;
    params.media_epoch = 1;
    params.media_key = key_;
    params.frame_context = "frames|pair"; // the product's seal context (calls: CallMediaPairContext)
    params.offerer = true;
    LivePairCallbacks cbs;
    cbs.on_connected = [&] { a_connected_ = true; };
    cbs.on_path_changed = [&](LiveLinkKind kind) { a_path_ = kind; };
    cbs.on_path_lost = [&] { ++a_lost_; };
    cbs.on_failed = [&](const LiveTransportFailure& failure) {
      a_fail_code_ = failure.GetCode();
      a_failed_ = true;
    };
    cbs.on_remote_ended = [&] { ++a_ended_; };
    LinkCompletion leg_done;
    leg_ = a_call_->StartLink(params, std::move(cbs), leg_done.Fn(), 8000);
    ASSERT_TRUE(leg_);
    leg_done.PumpUntilDone(*harness_);
    ASSERT_TRUE(leg_done.result) << leg_done.result.error().message;
    harness_->PumpUntil([&] { return b_connected_.load() && a_connected_.load(); }, 2500);
    ASSERT_EQ(a_call_->ActiveLinkKind(), LiveLinkKind::Relayed);
    if (with_direct) {
      ConnectDirectLink();
    }
  }

  /** Bring up the direct A↔B link ("b-direct" on A). */
  void ConnectDirectLink() {
    ASSERT_TRUE(static_cast<bool>(harness_->mgr_a().RegisterEndpoint("b-direct", harness_->ma_b)));
    Wait<void> direct_wait;
    harness_->mgr_a().EnsureAssociation("b-direct", direct_wait.LinkFn());
    direct_wait.PumpUntilDone(*harness_);
    ASSERT_TRUE(direct_wait.result) << direct_wait.result.error().message;
    auto* direct = harness_->mgr_a().FindLink("b-direct");
    ASSERT_NE(direct, nullptr);
    ASSERT_FALSE(direct->IsCarrierBacked());
    direct_link_ = direct->Handle();
  }

  /** One audio frame each way, as a live call sends. */
  void SendNext() {
    const auto sent = a_call_->SendAudio(leg_, {0x11, 0x22}, ++seq_, 0);
    if (!a_call_->PathState(leg_).reconnecting) { // no path to send on while reconnecting
      ASSERT_TRUE(static_cast<bool>(sent)) << sent.error().message;
    }
    (void)b_call_->SendAudio(b_call_->PrimaryLinkId(), {0x33}, seq_, 0);
  }

  /**
   * Pumps until `done` while `budget` of the harness's virtual clock passes, 5 ms a round: the leg's path timers
   * (heartbeats, silence, release, migrate / reconnect deadlines) and Amp's 50 ms housekeeping all run on that
   * clock, so the same rounds see the same timer firings on any machine.
   */
  bool PumpVirtualUntil(const std::function<bool()>& done, const std::chrono::milliseconds budget) {
    constexpr int64_t kRoundMs = 5;
    for (int64_t passed = 0; !done() && passed < budget.count(); passed += kRoundMs) {
      harness_->PumpAll(); // advances the clock 1 ms
      harness_->clock->Advance(kRoundMs - 1);
    }
    return done();
  }

  /**
   * The call under way a moment: each end has heard the other's heartbeats, so silence on the path means it died
   * (K008) — the path is judged by them, not by the liveness window of the link under it, which a call keeps hot
   * (relay links too: they carry the call's hot nested link, pp-cpp-amp docs/KEEPALIVE.md).
   */
  void HearEachOther() {
    PumpVirtualUntil([] { return false; }, std::chrono::milliseconds(2 * kLiveActiveHeartbeatMs));
  }

  /**
   * B's mux sends A a CLOSE for its media channel on the direct link, behind B's leg's back: A sees the peer
   * close that channel while its control channel stays up, and no `bye` follows.
   */
  bool InjectMediaCloseFromB() {
    return harness_->runtime_b->WithIoLock([&] {
      auto* link = harness_->mgr_b().FindConnectedLinkByPeerId(harness_->peer_id_a, pp::amp::TransportClass::Adp);
      if (!link || !link->Mux()) {
        return false;
      }
      auto* mux = link->Mux();
      for (uint32_t id = 1; id < 256; ++id) {
        if (mux->State(id) == pp::amp::ChannelState::Open && mux->Class(id) == pp::amp::ChannelClass::Realtime) {
          pp::amp::ChannelFrame close;
          close.header.frame_type = pp::amp::ChannelFrameType::Close;
          close.header.channel_id = id;
          auto wire = pp::amp::ChannelWire::Encode(close);
          return wire && static_cast<bool>(mux->InjectFrameForTest(id, std::move(*wire)));
        }
      }
      return false;
    });
  }

  const std::string call_id_ = "call-k3-migrate";
  ByteVector key_ = ByteVector(32, 0x33);
  LiveLinkId leg_{};
  pp::amp::LinkHandle direct_link_{};
  uint32_t seq_ = 0;
  std::mutex mu_;
  std::vector<uint32_t> b_seqs_;
  std::atomic<bool> a_connected_{false};
  std::atomic<bool> b_connected_{false};
  std::atomic<bool> a_failed_{false};
  std::atomic<bool> b_failed_{false};
  std::atomic<LiveLinkKind> a_path_{LiveLinkKind::Unknown};
  std::atomic<LiveLinkKind> b_path_{LiveLinkKind::Unknown};
  std::atomic<int> a_lost_{0};
  std::atomic<int> b_lost_{0};
  std::atomic<int> a_ended_{0};
  std::atomic<int> b_ended_{0};
  std::atomic<LiveTransportErr> a_fail_code_{LiveTransportErr::Ok};
  std::atomic<LiveTransportErr> b_fail_code_{LiveTransportErr::Ok};
};

TEST_F(LivePathMigrationTest, RelayedSessionMovesToDirectWithoutLosingAFrame) {
  LiveRelayedSessionWithDirectLink();
  for (int i = 0; i < 5; ++i) {
    SendNext();
    harness_->PumpAll();
  }

  std::atomic<bool> migrated{false};
  Roe<void> result = Error("pending");
  a_call_->MigrateLink(leg_, direct_link_, [&](Roe<void> r) {
    result = std::move(r);
    migrated = true;
  });
  // Audio keeps flowing through the whole switch.
  for (int i = 0; i < 400 && !(migrated.load() && b_path_.load() == LiveLinkKind::Direct); ++i) {
    SendNext();
    harness_->PumpAll();
  }
  ASSERT_TRUE(migrated.load());
  ASSERT_TRUE(result) << result.error().message;
  for (int i = 0; i < 20; ++i) {
    SendNext();
    harness_->PumpAll();
  }
  harness_->PumpUntil(
      [&] {
        std::lock_guard lock(mu_);
        return b_seqs_.size() >= seq_;
      },
      2000);

  EXPECT_EQ(a_call_->ActiveLinkKind(), LiveLinkKind::Direct);
  EXPECT_EQ(b_call_->ActiveLinkKind(), LiveLinkKind::Direct);
  EXPECT_EQ(a_path_.load(), LiveLinkKind::Direct);
  EXPECT_EQ(b_path_.load(), LiveLinkKind::Direct);
  EXPECT_EQ(a_call_->PathState(leg_).active_gen, 1u);
  {
    std::lock_guard lock(mu_);
    std::vector<uint32_t> expected(seq_);
    for (uint32_t i = 0; i < seq_; ++i) {
      expected[i] = i + 1;
    }
    EXPECT_EQ(b_seqs_, expected) << "every frame once, in order, across the switch";
  }

  // The relay path is released on both ends (after media arrived on the new path).
  EXPECT_TRUE(PumpVirtualUntil(
      [&] {
        SendNext();
        return !a_call_->PathState(leg_).retiring && !b_call_->PathState(b_call_->PrimaryLinkId()).retiring;
      },
      std::chrono::seconds(4)))
      << "old path released";
  EXPECT_FALSE(a_failed_.load());
  EXPECT_FALSE(b_failed_.load());

  // The relay can now go silent: the call does not depend on it any more.
  harness_->io_r->SetDropRate(1.0);
  for (int i = 0; i < 40; ++i) {
    harness_->clock->Advance(250);
    SendNext();
    harness_->PumpAll();
  }
  EXPECT_EQ(a_call_->Phase(), LivePairSessionPhase::MediaReady);
  EXPECT_EQ(b_call_->Phase(), LivePairSessionPhase::MediaReady);
  const size_t before = [&] {
    std::lock_guard lock(mu_);
    return b_seqs_.size();
  }();
  SendNext();
  harness_->PumpUntil(
      [&] {
        std::lock_guard lock(mu_);
        return b_seqs_.size() > before;
      },
      2000);
  std::lock_guard lock(mu_);
  EXPECT_GT(b_seqs_.size(), before) << "audio flows on the direct path";
}

/**
 * k4 fixture: a call moved relayed → direct, with the relay kept as both ends' standby.
 * Returns once the release has turned the relay path into standby on both sides.
 */
#define ASSERT_ON_DIRECT_WITH_RELAY_STANDBY()                                                     \
  do {                                                                                            \
    LiveRelayedSessionWithDirectLink();                                                           \
    std::atomic<bool> moved{false};                                                               \
    a_call_->MigrateLink(leg_, direct_link_, [&](Roe<void> r) { moved = static_cast<bool>(r); }); \
    ASSERT_TRUE(PumpVirtualUntil(                                                                 \
        [&] {                                                                                     \
          SendNext();                                                                             \
          return moved.load() && a_call_->PathState(leg_).standby &&                              \
                 b_call_->PathState(b_call_->PrimaryLinkId()).standby;                            \
        },                                                                                        \
        std::chrono::seconds(4)));                                                                \
    ASSERT_EQ(a_call_->ActiveLinkKind(), LiveLinkKind::Direct);                                   \
    ASSERT_EQ(b_call_->ActiveLinkKind(), LiveLinkKind::Direct);                                   \
  } while (0)

// k4: the direct link dies mid-call; both ends switch to the warm relay standby at once and the call
// carries on — no teardown, no failure.
TEST_F(LivePathMigrationTest, LostDirectLinkFailsOverToTheRelayStandby) {
  ASSERT_ON_DIRECT_WITH_RELAY_STANDBY();
  ASSERT_GT(harness_->mgr_a().RequestDropLink("b-direct"), 0u);
  for (int i = 0; i < 400 && (a_call_->ActiveLinkKind() != LiveLinkKind::Relayed ||
                              b_call_->ActiveLinkKind() != LiveLinkKind::Relayed);
       ++i) {
    SendNext();
    harness_->PumpAll();
  }
  EXPECT_EQ(a_call_->ActiveLinkKind(), LiveLinkKind::Relayed);
  EXPECT_EQ(b_call_->ActiveLinkKind(), LiveLinkKind::Relayed);
  EXPECT_EQ(a_path_.load(), LiveLinkKind::Relayed);
  EXPECT_EQ(b_path_.load(), LiveLinkKind::Relayed);
  const size_t before = [&] {
    std::lock_guard lock(mu_);
    return b_seqs_.size();
  }();
  for (int i = 0; i < 10; ++i) {
    SendNext();
    harness_->PumpAll();
  }
  harness_->PumpUntil(
      [&] {
        std::lock_guard lock(mu_);
        return b_seqs_.size() >= before + 10;
      },
      2000);
  {
    std::lock_guard lock(mu_);
    EXPECT_GE(b_seqs_.size(), before + 10) << "every frame after the switch arrives";
  }
  EXPECT_EQ(a_call_->Phase(), LivePairSessionPhase::MediaReady);
  EXPECT_EQ(b_call_->Phase(), LivePairSessionPhase::MediaReady);
  EXPECT_FALSE(a_failed_.load());
  EXPECT_FALSE(b_failed_.load());
}

// k4: the direct path goes quiet while its link stays up (one end's traffic stops getting through):
// after 1.5 s without heartbeat or media both ends move to the relay standby.
TEST_F(LivePathMigrationTest, SilentDirectPathFailsOverToTheRelayStandby) {
  ASSERT_ON_DIRECT_WITH_RELAY_STANDBY();
  b_call_->SetSilencedPathKindForTest(LiveLinkKind::Direct);
  EXPECT_TRUE(PumpVirtualUntil(
      [&] {
        SendNext();
        return a_call_->ActiveLinkKind() == LiveLinkKind::Relayed && b_call_->ActiveLinkKind() == LiveLinkKind::Relayed;
      },
      std::chrono::seconds(5)))
      << "both ends fail over";
  b_call_->SetSilencedPathKindForTest(LiveLinkKind::Unknown);
  const size_t before = [&] {
    std::lock_guard lock(mu_);
    return b_seqs_.size();
  }();
  SendNext();
  harness_->PumpUntil(
      [&] {
        std::lock_guard lock(mu_);
        return b_seqs_.size() > before;
      },
      2000);
  std::lock_guard lock(mu_);
  EXPECT_GT(b_seqs_.size(), before);
  EXPECT_FALSE(a_failed_.load());
  EXPECT_FALSE(b_failed_.load());
}

// K014: the peer's media channel CLOSE (best-effort) can overtake its `bye`. While the path waits for
// the control channel's word, silence switches nothing and the call's frames drop quietly (no error per
// frame); with no `bye` by the wait's end the path is lost — here onto the relay standby.
TEST_F(LivePathMigrationTest, AMediaCloseAheadOfTheByeHoldsThePathForTheWait) {
  ASSERT_ON_DIRECT_WITH_RELAY_STANDBY();
  // B goes quiet on the direct path ...
  b_call_->SetSilencedPathKindForTest(LiveLinkKind::Direct);
  (void)PumpVirtualUntil(
      [&] {
        SendNext();
        return false;
      },
      std::chrono::milliseconds(600));
  ASSERT_EQ(a_call_->ActiveLinkKind(), LiveLinkKind::Direct) << "not silent long enough to fail over yet";
  // ... and its media channel's CLOSE reaches A; its bye does not.
  ASSERT_TRUE(InjectMediaCloseFromB());
  // A's silence passes the failover threshold inside the wait: the path holds (SendNext asserts each send).
  EXPECT_FALSE(PumpVirtualUntil(
      [&] {
        SendNext();
        return a_call_->ActiveLinkKind() != LiveLinkKind::Direct;
      },
      std::chrono::milliseconds(kLiveByeAwaitMs - 100)));
  EXPECT_TRUE(PumpVirtualUntil(
      [&] {
        SendNext();
        return a_call_->ActiveLinkKind() == LiveLinkKind::Relayed;
      },
      std::chrono::milliseconds(1000)))
      << "no bye: a lost path, onto the standby";
  EXPECT_FALSE(a_failed_.load());
  EXPECT_EQ(a_ended_.load(), 0);
}

// k4: a muted peer still heartbeats and sends silence frames — a quiet mic never trips failover.
TEST_F(LivePathMigrationTest, QuietButAliveDirectPathStays) {
  ASSERT_ON_DIRECT_WITH_RELAY_STANDBY();
  EXPECT_FALSE(PumpVirtualUntil(
      [&] {
        SendNext(); // "muted": frames of silence still flow
        return a_call_->ActiveLinkKind() != LiveLinkKind::Direct || b_call_->ActiveLinkKind() != LiveLinkKind::Direct;
      },
      std::chrono::milliseconds(2500)));
}

// k4-3: the call's only path (the relay) dies and the peer has no other link. Both ends keep the
// call (reconnecting, no failure) and say so, until the offerer migrates it onto a new direct link.
TEST_F(LivePathMigrationTest, SessionWithNoPathLeftReconnectsOntoANewLink) {
  LiveRelayedSessionWithDirectLink(/*with_direct=*/false);
  HearEachOther();
  harness_->io_r->SetDropRate(1.0);
  for (int i = 0;
       i < 60 && !(a_call_->PathState(leg_).reconnecting && b_call_->PathState(b_call_->PrimaryLinkId()).reconnecting);
       ++i) {
    harness_->clock->Advance(250);
    harness_->PumpAll();
  }
  ASSERT_TRUE(a_call_->PathState(leg_).reconnecting) << "the relay is gone: no path left";
  ASSERT_TRUE(b_call_->PathState(b_call_->PrimaryLinkId()).reconnecting);
  EXPECT_EQ(a_call_->Phase(), LivePairSessionPhase::MediaReady) << "kept for the reconnect window";
  EXPECT_FALSE(a_failed_.load());
  EXPECT_FALSE(b_failed_.load());
  harness_->PumpUntil([&] { return a_lost_.load() > 0 && b_lost_.load() > 0; }, 1000);
  EXPECT_EQ(a_lost_.load(), 1) << "no other link: the loss is reported at once";
  EXPECT_EQ(b_lost_.load(), 1);

  ConnectDirectLink();
  std::atomic<bool> done{false};
  Roe<void> result = Error("pending");
  a_call_->MigrateLinkToKind(leg_, LiveLinkKind::Direct, [&](Roe<void> r) {
    result = std::move(r);
    done = true;
  });
  for (int i = 0; i < 400 && !(done.load() && !b_call_->PathState(b_call_->PrimaryLinkId()).reconnecting); ++i) {
    SendNext();
    harness_->PumpAll();
  }
  ASSERT_TRUE(done.load());
  ASSERT_TRUE(result) << result.error().message;
  EXPECT_FALSE(a_call_->PathState(leg_).reconnecting);
  EXPECT_FALSE(b_call_->PathState(b_call_->PrimaryLinkId()).reconnecting);
  EXPECT_EQ(a_call_->ActiveLinkKind(), LiveLinkKind::Direct);
  EXPECT_EQ(b_call_->ActiveLinkKind(), LiveLinkKind::Direct);
  // The lost path left nothing behind: no retiring leftover, and no channel-less "standby" a later
  // failover could switch onto.
  (void)PumpVirtualUntil(
      [&] {
        SendNext();
        return false;
      },
      std::chrono::milliseconds(1500)); // past the release
  EXPECT_FALSE(a_call_->PathState(leg_).standby);
  EXPECT_FALSE(b_call_->PathState(b_call_->PrimaryLinkId()).standby);
  const size_t before = [&] {
    std::lock_guard lock(mu_);
    return b_seqs_.size();
  }();
  SendNext();
  harness_->PumpUntil(
      [&] {
        std::lock_guard lock(mu_);
        return b_seqs_.size() > before;
      },
      2000);
  std::lock_guard lock(mu_);
  EXPECT_GT(b_seqs_.size(), before) << "media flows again";
  EXPECT_FALSE(a_failed_.load());
  EXPECT_FALSE(b_failed_.load());
}

// k4-3: a peer from before k4 tears its leg down when the path dies and redials with a fresh hello
// for the same call. The reconnecting end takes it instead of refusing it as busy.
TEST_F(LivePathMigrationTest, FreshHelloFromARedialingPeerReplacesAReconnectingSession) {
  LiveRelayedSessionWithDirectLink(/*with_direct=*/false);
  HearEachOther();
  harness_->io_r->SetDropRate(1.0);
  for (int i = 0; i < 60 && !b_call_->PathState(b_call_->PrimaryLinkId()).reconnecting; ++i) {
    harness_->clock->Advance(250);
    harness_->PumpAll();
  }
  ASSERT_TRUE(b_call_->PathState(b_call_->PrimaryLinkId()).reconnecting);
  // The "older" offerer: tear down, then connect again over the direct link.
  a_call_->DetachLink(leg_);
  harness_->PumpAll();
  ConnectDirectLink();
  b_connected_ = false;
  LivePairConnectParams params;
  params.peer_key = "b-direct";
  params.session_id = call_id_;
  params.media_epoch = 1;
  params.media_key = key_;
  params.frame_context = "frames|pair"; // the product's seal context (calls: CallMediaPairContext)
  params.offerer = true;
  LinkCompletion redial;
  leg_ = a_call_->StartLink(params, {}, redial.Fn(), 8000);
  ASSERT_TRUE(leg_);
  redial.PumpUntilDone(*harness_);
  ASSERT_TRUE(redial.result) << redial.result.error().message;
  harness_->PumpUntil([&] { return b_connected_.load(); }, 2000);
  EXPECT_TRUE(b_connected_.load()) << "the redial was answered";
  EXPECT_EQ(b_call_->Phase(), LivePairSessionPhase::MediaReady);
  EXPECT_FALSE(b_call_->PathState(b_call_->PrimaryLinkId()).reconnecting);
  EXPECT_EQ(b_call_->ActiveLinkKind(), LiveLinkKind::Direct);
  EXPECT_FALSE(b_failed_.load());
}

// k4-3: no new path within the reconnect window → the call fails (as a lost link did at once before).
TEST_F(LivePathMigrationTest, NoNewPathWithinTheWindowFailsTheSession) {
  LiveRelayedSessionWithDirectLink(/*with_direct=*/false);
  a_call_->SetReconnectWindowForTest(std::chrono::milliseconds(300));
  b_call_->SetReconnectWindowForTest(std::chrono::milliseconds(300));
  HearEachOther();
  harness_->io_r->SetDropRate(1.0);
  for (int i = 0; i < 60 && !a_call_->PathState(leg_).reconnecting; ++i) {
    harness_->clock->Advance(250);
    harness_->PumpAll();
  }
  ASSERT_TRUE(a_call_->PathState(leg_).reconnecting);
  EXPECT_TRUE(PumpVirtualUntil([&] { return a_failed_.load() && b_failed_.load(); }, std::chrono::seconds(3)));
  EXPECT_EQ(a_call_->Phase(), LivePairSessionPhase::Idle);
  // K014: the call was connected — it dropped (never "connect timed out", never a clean end).
  EXPECT_EQ(a_fail_code_.load(), LiveTransportErr::Dropped);
  EXPECT_EQ(b_fail_code_.load(), LiveTransportErr::Dropped);
  EXPECT_EQ(a_ended_.load() + b_ended_.load(), 0);
}

// K014: hanging up says `bye` on the active path ahead of its close: the peer's leg ends as the
// call's end — no failure, no lost path, no reconnect window.
TEST_F(LivePathMigrationTest, AHangUpSaysByeAndThePeersLinkEndsCleanly) {
  LiveRelayedSessionWithDirectLink(/*with_direct=*/false);
  for (int i = 0; i < 5; ++i) {
    SendNext();
    harness_->PumpAll();
  }
  a_call_->HangUpLink(leg_);
  harness_->PumpUntil([&] { return b_call_->Phase() == LivePairSessionPhase::Idle; }, 2000);
  EXPECT_EQ(b_call_->Phase(), LivePairSessionPhase::Idle) << "the peer's leg is gone at once";
  EXPECT_EQ(b_ended_.load(), 1) << "reported as the peer ending the call";
  EXPECT_FALSE(b_failed_.load());
  EXPECT_EQ(b_lost_.load(), 0);
  EXPECT_FALSE(a_failed_.load()) << "our own hang-up reports nothing";
}

// K014 (diag 2026-11-06 finding 2): one end lost the path (its peer went quiet) and closed it. That
// close, with no `bye`, is a lost path at the other end too — not a hang-up: both keep the call, and
// the offerer's re-anchor (a migrate onto a new link) brings it back.
TEST_F(LivePathMigrationTest, APathClosedWithoutByeIsLostAtBothEndsAndTheSessionComesBack) {
  LiveRelayedSessionWithDirectLink(/*with_direct=*/false);
  // Heartbeats first: B learns A heartbeats, so A's silence means a dead path to B.
  (void)PumpVirtualUntil(
      [&] {
        SendNext();
        return false;
      },
      std::chrono::milliseconds(700));
  a_call_->SetSilencedPathKindForTest(LiveLinkKind::Relayed);
  EXPECT_TRUE(PumpVirtualUntil(
      [&] {
        SendNext();
        return a_call_->PathState(leg_).reconnecting && b_call_->PathState(b_call_->PrimaryLinkId()).reconnecting;
      },
      std::chrono::seconds(8)))
      << "B lost the path to the silence and closed it; A took that close as a lost path";
  harness_->PumpUntil([&] { return a_lost_.load() > 0 && b_lost_.load() > 0; }, 1000);
  EXPECT_EQ(a_lost_.load(), 1);
  EXPECT_EQ(b_lost_.load(), 1);
  EXPECT_FALSE(a_failed_.load()) << "a bare peer_close is no hang-up";
  EXPECT_EQ(a_ended_.load(), 0);
  EXPECT_EQ(a_call_->Phase(), LivePairSessionPhase::MediaReady) << "kept for the reconnect window";

  a_call_->SetSilencedPathKindForTest(LiveLinkKind::Unknown);
  ConnectDirectLink();
  std::atomic<bool> done{false};
  Roe<void> result = Error("pending");
  a_call_->MigrateLinkToKind(leg_, LiveLinkKind::Direct, [&](Roe<void> r) {
    result = std::move(r);
    done = true;
  });
  for (int i = 0; i < 400 && !(done.load() && !b_call_->PathState(b_call_->PrimaryLinkId()).reconnecting); ++i) {
    SendNext();
    harness_->PumpAll();
  }
  ASSERT_TRUE(done.load());
  ASSERT_TRUE(result) << result.error().message;
  EXPECT_FALSE(a_call_->PathState(leg_).reconnecting);
  EXPECT_FALSE(b_call_->PathState(b_call_->PrimaryLinkId()).reconnecting);
  const size_t before = [&] {
    std::lock_guard lock(mu_);
    return b_seqs_.size();
  }();
  SendNext();
  harness_->PumpUntil(
      [&] {
        std::lock_guard lock(mu_);
        return b_seqs_.size() > before;
      },
      2000);
  {
    std::lock_guard lock(mu_);
    EXPECT_GT(b_seqs_.size(), before) << "media flows again";
  }
  EXPECT_FALSE(a_failed_.load());
  EXPECT_FALSE(b_failed_.load());
}

// k7: the call's link dies while the peer is still connected on another one — the shape of a
// simultaneous punch whose dual-dial election drops the link the call had bound. The offerer moves
// the call there at once and neither end reports a loss ("Reconnecting…" never shows).
TEST_F(LivePathMigrationTest, LostLinkWithAnotherLinkToThePeerRebindsQuietly) {
  LiveRelayedSessionWithDirectLink();
  HearEachOther();
  harness_->io_r->SetDropRate(1.0);
  // Coarse steps until the call hears nothing on the relayed path and loses it ...
  for (int i = 0; i < 60 && a_call_->ActiveLinkKind() == LiveLinkKind::Relayed &&
                  b_call_->ActiveLinkKind() == LiveLinkKind::Relayed;
       ++i) {
    harness_->clock->Advance(250);
    SendNext();
    harness_->PumpAll();
  }
  // ... then the rebind runs at network pace: it lands well inside the grace.
  EXPECT_TRUE(PumpVirtualUntil(
      [&] {
        SendNext();
        return a_call_->ActiveLinkKind() == LiveLinkKind::Direct && b_call_->ActiveLinkKind() == LiveLinkKind::Direct &&
               !a_call_->PathState(leg_).reconnecting && !b_call_->PathState(b_call_->PrimaryLinkId()).reconnecting;
      },
      std::chrono::seconds(3)))
      << "both ends on the surviving direct link";
  // Past the grace: a landed rebind never reports the loss.
  PumpVirtualUntil(
      [&] {
        SendNext();
        return false;
      },
      std::chrono::milliseconds(kLiveQuietRebindGraceMs + 300));
  EXPECT_EQ(a_lost_.load(), 0);
  EXPECT_EQ(b_lost_.load(), 0);
  EXPECT_FALSE(a_call_->PathState(leg_).standby) << "the dead relay leaves no standby behind";
  EXPECT_FALSE(b_call_->PathState(b_call_->PrimaryLinkId()).standby);
  EXPECT_EQ(a_path_.load(), LiveLinkKind::Direct);
  EXPECT_EQ(b_path_.load(), LiveLinkKind::Direct);
  const size_t before = [&] {
    std::lock_guard lock(mu_);
    return b_seqs_.size();
  }();
  SendNext();
  harness_->PumpUntil(
      [&] {
        std::lock_guard lock(mu_);
        return b_seqs_.size() > before;
      },
      2000);
  {
    std::lock_guard lock(mu_);
    EXPECT_GT(b_seqs_.size(), before) << "media flows on the direct link";
  }
  EXPECT_FALSE(a_failed_.load());
  EXPECT_FALSE(b_failed_.load());
}

// k6 (K003): a second path joins the call as its warm standby — `path_add`, same handshake as a
// migration — while TX stays where it is. Losing the active path then fails over onto it.
TEST_F(LivePathMigrationTest, AddedStandbyKeepsTheSessionWhereItIsAndTakesOverOnLoss) {
  LiveRelayedSessionWithDirectLink();
  std::atomic<bool> done{false};
  Roe<void> result = Error("pending");
  a_call_->AddStandbyLinkOfKind(leg_, LiveLinkKind::Direct, [&](Roe<void> r) {
    result = std::move(r);
    done = true;
  });
  for (int i = 0; i < 400 && !(done.load() && b_call_->PathState(b_call_->PrimaryLinkId()).standby); ++i) {
    SendNext();
    harness_->PumpAll();
  }
  ASSERT_TRUE(done.load());
  ASSERT_TRUE(result) << result.error().message;
  EXPECT_EQ(a_call_->ActiveLinkKind(), LiveLinkKind::Relayed) << "TX did not move";
  EXPECT_EQ(b_call_->ActiveLinkKind(), LiveLinkKind::Relayed);
  EXPECT_EQ(a_call_->PathState(leg_).standby_kind, LiveLinkKind::Direct);
  EXPECT_EQ(b_call_->PathState(b_call_->PrimaryLinkId()).standby_kind, LiveLinkKind::Direct);
  EXPECT_EQ(a_path_.load(), LiveLinkKind::Unknown) << "no path change reported";
  {
    std::lock_guard lock(mu_);
    std::vector<uint32_t> expected(seq_);
    for (uint32_t i = 0; i < seq_; ++i) {
      expected[i] = i + 1;
    }
    harness_->PumpUntil([&] { return b_seqs_.size() >= seq_; }, 2000);
    EXPECT_EQ(b_seqs_, expected) << "every frame once, in order";
  }

  std::atomic<bool> second{false};
  Roe<void> second_result = Roe<void>();
  a_call_->AddStandbyLinkOfKind(leg_, LiveLinkKind::Direct, [&](Roe<void> r) {
    second_result = std::move(r);
    second = true;
  });
  harness_->PumpUntil([&] { return second.load(); }, 500);
  EXPECT_FALSE(second_result) << "one standby per call";

  // The relay dies: both ends take the standby.
  harness_->io_r->SetDropRate(1.0);
  for (int i = 0; i < 60 && !(a_call_->ActiveLinkKind() == LiveLinkKind::Direct &&
                              b_call_->ActiveLinkKind() == LiveLinkKind::Direct);
       ++i) {
    harness_->clock->Advance(250);
    SendNext();
    harness_->PumpAll();
  }
  EXPECT_EQ(a_call_->ActiveLinkKind(), LiveLinkKind::Direct);
  EXPECT_EQ(b_call_->ActiveLinkKind(), LiveLinkKind::Direct);
  EXPECT_EQ(a_lost_.load(), 0) << "a failover, not a reconnect";
  EXPECT_FALSE(a_failed_.load());
  EXPECT_FALSE(b_failed_.load());
}

// K008: a standby path carries nothing until a failover, so the call's own channels keep its link hot — at
// both ends — and only while the call holds them. Chat warmed the same peer: when the call ends the link
// is back to chat's warm tier, not cold, and not left hot.
TEST_F(LivePathMigrationTest, AStandbyKeepsItsLinkHotOnlyWhileTheSessionHoldsIt) {
  LiveRelayedSessionWithDirectLink();
  harness_->mgr_a().MarkWarm("b-direct"); // chat to the same peer
  std::atomic<bool> done{false};
  a_call_->AddStandbyLinkOfKind(leg_, LiveLinkKind::Direct, [&](Roe<void>) { done = true; });
  for (int i = 0; i < 400 && !(done.load() && b_call_->PathState(b_call_->PrimaryLinkId()).standby); ++i) {
    SendNext();
    harness_->PumpAll();
  }
  ASSERT_TRUE(done.load());
  const auto tiers = [&] {
    std::pair<pp::amp::KeepaliveTier, pp::amp::KeepaliveTier> out{};
    harness_->mgr_a().WithLiveLink(direct_link_, [&](pp::amp::PeerLink& link) { out.first = link.GetKeepaliveTier(); });
    if (auto* b = harness_->mgr_b().FindLinkByPeerId(harness_->peer_id_a); b && !b->IsCarrierBacked()) {
      out.second = b->GetKeepaliveTier();
    }
    return out;
  };
  EXPECT_EQ(tiers().first, pp::amp::KeepaliveTier::Hot) << "the call's standby keeps the link hot";
  EXPECT_EQ(tiers().second, pp::amp::KeepaliveTier::Hot) << "at the far end too";

  a_call_->DetachLink(leg_);
  for (int i = 0; i < 50; ++i) {
    harness_->PumpAll();
  }
  EXPECT_EQ(tiers().first, pp::amp::KeepaliveTier::Warm) << "the call is over: chat's warm mark, not hot";
  EXPECT_EQ(tiers().second, pp::amp::KeepaliveTier::None) << "the far end held it for the call only";
}

// A `path_add` the peer never answers (lost, or the peer stopped answering): the add times out and the call is
// unharmed.
TEST_F(LivePathMigrationTest, AnUnansweredStandbyAddLeavesTheSessionWithoutAStandby) {
  LiveRelayedSessionWithDirectLink();
  a_call_->SetMigrateTimeoutForTest(std::chrono::milliseconds(300));
  b_call_->SetIgnoreMigrateForTest(true);
  std::atomic<bool> done{false};
  Roe<void> result = Roe<void>();
  a_call_->AddStandbyLinkOfKind(leg_, LiveLinkKind::Direct, [&](Roe<void> r) {
    result = std::move(r);
    done = true;
  });
  EXPECT_TRUE(PumpVirtualUntil(
      [&] {
        SendNext();
        return done.load();
      },
      std::chrono::seconds(3)));
  EXPECT_FALSE(result);
  EXPECT_FALSE(a_call_->PathState(leg_).standby);
  EXPECT_EQ(a_call_->ActiveLinkKind(), LiveLinkKind::Relayed);
  EXPECT_FALSE(a_failed_.load());
  EXPECT_FALSE(b_failed_.load());
}

// The link a call just moved onto dies while the path it left is still retiring (lab: the upgrade's
// punched link lost the dual-dial election 25 ms after the switch). Both ends go back onto the
// retiring path — it used to be ignored: the call went Reconnecting and every re-anchor was refused
// as "migration in progress" until the retiring path timed out.
TEST_F(LivePathMigrationTest, NewPathDyingBeforeTheReleaseFallsBackToThePathItLeft) {
  LiveRelayedSessionWithDirectLink();
  std::atomic<bool> moved{false};
  a_call_->MigrateLink(leg_, direct_link_, [&](Roe<void> r) { moved = static_cast<bool>(r); });
  for (int i = 0; i < 400 && !(moved.load() && b_call_->ActiveLinkKind() == LiveLinkKind::Direct); ++i) {
    SendNext();
    harness_->PumpAll();
  }
  ASSERT_TRUE(moved.load());
  ASSERT_TRUE(a_call_->PathState(leg_).retiring) << "the relay path is still draining";

  ASSERT_GT(harness_->mgr_a().RequestDropLink("b-direct"), 0u);
  for (int i = 0; i < 400 && !(a_call_->ActiveLinkKind() == LiveLinkKind::Relayed &&
                               b_call_->ActiveLinkKind() == LiveLinkKind::Relayed);
       ++i) {
    SendNext();
    harness_->PumpAll();
  }
  EXPECT_EQ(a_call_->ActiveLinkKind(), LiveLinkKind::Relayed);
  EXPECT_EQ(b_call_->ActiveLinkKind(), LiveLinkKind::Relayed);
  EXPECT_FALSE(a_call_->PathState(leg_).reconnecting);
  EXPECT_FALSE(b_call_->PathState(b_call_->PrimaryLinkId()).reconnecting);
  EXPECT_EQ(a_path_.load(), LiveLinkKind::Relayed);
  const size_t before = [&] {
    std::lock_guard lock(mu_);
    return b_seqs_.size();
  }();
  SendNext();
  harness_->PumpUntil(
      [&] {
        std::lock_guard lock(mu_);
        return b_seqs_.size() > before;
      },
      2000);
  {
    std::lock_guard lock(mu_);
    EXPECT_GT(b_seqs_.size(), before) << "media flows on the relay again";
  }
  PumpVirtualUntil(
      [&] {
        SendNext();
        return false;
      },
      std::chrono::milliseconds(kLiveQuietRebindGraceMs + 300));
  EXPECT_EQ(a_lost_.load(), 0);
  EXPECT_EQ(b_lost_.load(), 0);
  EXPECT_FALSE(a_failed_.load());
  EXPECT_FALSE(b_failed_.load());
}

// ...and when another direct link to the peer is up (the dual-dial winner), the driver moves onto
// it right away — not after the auto-migrate backoff, by which time an unused cold link is dead.
TEST_F(LivePathMigrationTest, AfterFallingBackTheSessionTakesTheSurvivingDirectLinkAtOnce) {
  LiveRelayedSessionWithDirectLink();
  a_call_->SetAutoMigrateToDirect(true); // the transport's own move arms its 10 s backoff
  EXPECT_TRUE(PumpVirtualUntil(
      [&] {
        SendNext();
        return a_call_->ActiveLinkKind() == LiveLinkKind::Direct && b_call_->ActiveLinkKind() == LiveLinkKind::Direct;
      },
      std::chrono::seconds(3)));
  ASSERT_TRUE(a_call_->PathState(leg_).retiring) << "the relay path is still draining";
  // The link the call moved onto dies (it lost the dual-dial election): back onto the relay.
  ASSERT_GT(harness_->mgr_a().RequestDropLink("b-direct"), 0u);
  EXPECT_TRUE(PumpVirtualUntil(
      [&] {
        SendNext();
        return a_call_->ActiveLinkKind() == LiveLinkKind::Relayed;
      },
      std::chrono::seconds(2)));
  // The election's winner: another direct link to the peer.
  ASSERT_TRUE(static_cast<bool>(harness_->mgr_a().RegisterEndpoint("b-direct-2", harness_->ma_b)));
  Wait<void> second;
  harness_->mgr_a().EnsureAssociation("b-direct-2", second.LinkFn());
  second.PumpUntilDone(*harness_);
  ASSERT_TRUE(second.result) << second.result.error().message;
  EXPECT_TRUE(PumpVirtualUntil(
      [&] {
        SendNext();
        return a_call_->ActiveLinkKind() == LiveLinkKind::Direct && b_call_->ActiveLinkKind() == LiveLinkKind::Direct;
      },
      std::chrono::seconds(3)))
      << "on the surviving direct link well inside the 10 s backoff";
  EXPECT_EQ(a_lost_.load(), 0);
  EXPECT_FALSE(a_failed_.load());
  EXPECT_FALSE(b_failed_.load());
}

// The candidate link is lost mid-migration (the election dropped it): the driver may take the
// winning direct link at once instead of waiting out the auto-migrate backoff.
TEST_F(LivePathMigrationTest, LostCandidateLinkDoesNotHoldBackTheNextDirectLink) {
  LiveRelayedSessionWithDirectLink();
  b_call_->SetIgnoreMigrateForTest(true); // keep the first migration in flight
  a_call_->SetAutoMigrateToDirect(true);
  EXPECT_TRUE(PumpVirtualUntil(
      [&] {
        SendNext();
        return a_call_->PathState(leg_).candidate;
      },
      std::chrono::seconds(2)));
  ASSERT_GT(harness_->mgr_a().RequestDropLink("b-direct"), 0u);
  EXPECT_TRUE(PumpVirtualUntil(
      [&] {
        SendNext();
        return !a_call_->PathState(leg_).candidate;
      },
      std::chrono::seconds(2)))
      << "abandoned: candidate link lost";
  b_call_->SetIgnoreMigrateForTest(false);
  ASSERT_TRUE(static_cast<bool>(harness_->mgr_a().RegisterEndpoint("b-direct-2", harness_->ma_b)));
  Wait<void> second;
  harness_->mgr_a().EnsureAssociation("b-direct-2", second.LinkFn());
  second.PumpUntilDone(*harness_);
  ASSERT_TRUE(second.result) << second.result.error().message;
  EXPECT_TRUE(PumpVirtualUntil(
      [&] {
        SendNext();
        return a_call_->ActiveLinkKind() == LiveLinkKind::Direct && b_call_->ActiveLinkKind() == LiveLinkKind::Direct;
      },
      std::chrono::seconds(3)))
      << "well inside the 10 s backoff";
  EXPECT_FALSE(a_failed_.load());
  EXPECT_FALSE(b_failed_.load());
}

// A candidate that goes away mid-migration is abandoned: the call stays on its path, unharmed.
TEST_F(LivePathMigrationTest, LostCandidateLeavesTheSessionOnItsPath) {
  LiveRelayedSessionWithDirectLink();
  std::atomic<bool> done{false};
  Roe<void> result = Roe<void>();
  a_call_->MigrateLink(leg_, direct_link_, [&](Roe<void> r) {
    result = std::move(r);
    done = true;
  });
  ASSERT_GT(harness_->mgr_a().RequestDropLink("b-direct"), 0u);
  for (int i = 0; i < 400 && !done.load(); ++i) {
    SendNext();
    harness_->PumpAll();
  }
  ASSERT_TRUE(done.load());
  EXPECT_FALSE(result) << "the migration did not complete";
  EXPECT_EQ(a_call_->ActiveLinkKind(), LiveLinkKind::Relayed);
  EXPECT_EQ(a_call_->Phase(), LivePairSessionPhase::MediaReady);
  EXPECT_EQ(b_call_->Phase(), LivePairSessionPhase::MediaReady);
  EXPECT_FALSE(a_call_->PathState(leg_).candidate);
  harness_->PumpUntil([&] { return !b_call_->PathState(b_call_->PrimaryLinkId()).candidate; }, 500);
  EXPECT_FALSE(b_call_->PathState(b_call_->PrimaryLinkId()).candidate) << "the peer dropped its half too";
  const size_t before = [&] {
    std::lock_guard lock(mu_);
    return b_seqs_.size();
  }();
  SendNext();
  harness_->PumpUntil(
      [&] {
        std::lock_guard lock(mu_);
        return b_seqs_.size() > before;
      },
      2000);
  EXPECT_FALSE(a_failed_.load());
  EXPECT_FALSE(b_failed_.load());
}

// A `migrate` the peer never answers (lost, or the peer stopped answering): the driver gives up at its timeout and
// the call stays on its path, unharmed.
TEST_F(LivePathMigrationTest, AnUnansweredMigrateLeavesTheSessionOnItsPath) {
  LiveRelayedSessionWithDirectLink();
  b_call_->SetIgnoreMigrateForTest(true);
  a_call_->SetMigrateTimeoutForTest(std::chrono::milliseconds(200));
  std::atomic<bool> done{false};
  Roe<void> result = Roe<void>();
  a_call_->MigrateLink(leg_, direct_link_, [&](Roe<void> r) {
    result = std::move(r);
    done = true;
  });
  EXPECT_TRUE(PumpVirtualUntil(
      [&] {
        SendNext();
        return done.load();
      },
      std::chrono::seconds(3)));
  ASSERT_FALSE(result);
  EXPECT_NE(result.error().message.find("timed out"), std::string::npos) << result.error().message;
  EXPECT_EQ(a_call_->ActiveLinkKind(), LiveLinkKind::Relayed);
  EXPECT_EQ(a_call_->Phase(), LivePairSessionPhase::MediaReady);
  EXPECT_EQ(b_call_->Phase(), LivePairSessionPhase::MediaReady);
  EXPECT_FALSE(a_failed_.load());
  EXPECT_FALSE(b_failed_.load());
}

// k3-4: either end may migrate (the answerer can be the one that notices the path is bad).
TEST_F(LivePathMigrationTest, TheAnswererMayMigrateToo) {
  LiveRelayedSessionWithDirectLink();
  std::atomic<bool> done{false};
  Roe<void> result = Error("pending");
  b_call_->MigrateLinkToKind(b_call_->PrimaryLinkId(), LiveLinkKind::Direct, [&](Roe<void> r) {
    result = std::move(r);
    done = true;
  });
  for (int i = 0; i < 400 && !(done.load() && a_call_->ActiveLinkKind() == LiveLinkKind::Direct); ++i) {
    SendNext();
    harness_->PumpAll();
  }
  ASSERT_TRUE(done.load());
  ASSERT_TRUE(result) << result.error().message;
  EXPECT_EQ(a_call_->ActiveLinkKind(), LiveLinkKind::Direct);
  EXPECT_EQ(b_call_->ActiveLinkKind(), LiveLinkKind::Direct);
  EXPECT_FALSE(a_failed_.load());
  EXPECT_FALSE(b_failed_.load());
}

// Both ends start a migration at once: the glare winner's (the offerer's) goes ahead; the other
// yields and answers it. The call moves exactly once.
TEST_F(LivePathMigrationTest, SimultaneousMigrationsTheOffererWins) {
  LiveRelayedSessionWithDirectLink();
  std::atomic<int> finished{0};
  Roe<void> a_result = Error("pending");
  Roe<void> b_result = Roe<void>();
  a_call_->MigrateLink(leg_, direct_link_, [&](Roe<void> r) {
    a_result = std::move(r);
    ++finished;
  });
  b_call_->MigrateLinkToKind(b_call_->PrimaryLinkId(), LiveLinkKind::Direct, [&](Roe<void> r) {
    b_result = std::move(r);
    ++finished;
  });
  for (int i = 0; i < 400 && finished.load() < 2; ++i) {
    SendNext();
    harness_->PumpAll();
  }
  ASSERT_EQ(finished.load(), 2);
  EXPECT_TRUE(a_result) << a_result.error().message;
  EXPECT_FALSE(b_result) << "the answerer's own attempt yields";
  harness_->PumpUntil([&] { return b_call_->ActiveLinkKind() == LiveLinkKind::Direct; }, 500);
  EXPECT_EQ(a_call_->ActiveLinkKind(), LiveLinkKind::Direct);
  EXPECT_EQ(b_call_->ActiveLinkKind(), LiveLinkKind::Direct);
  EXPECT_EQ(a_call_->PathState(leg_).active_gen, 1u) << "moved exactly once";
  EXPECT_FALSE(a_failed_.load());
  EXPECT_FALSE(b_failed_.load());
}

// k7: the answerer's hello can reach the offerer before the offerer's own media starts (a punched
// link lands first); the offerer's media then joins the bundle that hello created. It still holds
// the offerer role — the glare winner that drives migrations and quiet rebinds — whatever the
// PeerId order. (It used to keep the default "answerer": with the PeerId against it, nobody drove.)
TEST_F(LivePathMigrationTest, OffererThatJoinedTheAnswerersHelloStillWinsGlare) {
  a_call_->SetAutoMigrateToDirect(false);
  b_call_->SetAutoMigrateToDirect(false);
  auto nested = EstablishNestedPairPath();
  ASSERT_TRUE(nested) << nested.error().message;
  // Make the joining offerer the PeerId loser: only its role can make it win.
  const bool b_offers = !LocalWinsPairGlare(harness_->peer_id_b, harness_->peer_id_a);
  LiveLinkCoordinator& offerer = b_offers ? *b_call_ : *a_call_;
  LiveLinkCoordinator& answerer = b_offers ? *a_call_ : *b_call_;
  std::atomic<bool> hello_in{false};
  offerer.SetInboundHandler(AnswerInline([&](LivePairConnectParams& params, LivePairCallbacks&) {
    params.media_key = key_;
    params.frame_context = "frames|pair"; // the product's seal context (calls: CallMediaPairContext)
    params.session_id = call_id_;
    params.media_epoch = 1;
    hello_in = true;
  }));
  LivePairConnectParams ans;
  ans.peer_key = b_offers ? harness_->peer_id_b : harness_->peer_id_a;
  ans.session_id = call_id_;
  ans.media_epoch = 1;
  ans.media_key = key_;
  ans.frame_context = "frames|pair"; // the product's seal context (calls: CallMediaPairContext)
  ans.offerer = false;
  LinkCompletion ans_done;
  const LiveLinkId ans_leg = answerer.StartLink(ans, {}, ans_done.Fn(), 8000);
  ASSERT_TRUE(ans_leg);
  harness_->PumpUntil([&] { return hello_in.load(); }, 2500);
  ASSERT_TRUE(hello_in.load()) << "the answerer's hello reached the offerer";

  LivePairConnectParams off = ans;
  off.peer_key = b_offers ? harness_->peer_id_a : harness_->peer_id_b;
  off.offerer = true;
  LinkCompletion off_done;
  const LiveLinkId off_leg = offerer.StartLink(off, {}, off_done.Fn(), 8000);
  ASSERT_TRUE(off_leg);
  off_done.PumpUntilDone(*harness_);
  ans_done.PumpUntilDone(*harness_);
  ASSERT_TRUE(off_done.result) << off_done.result.error().message;
  ASSERT_TRUE(ans_done.result) << ans_done.result.error().message;
  ConnectDirectLink();

  // Both ends start a migration at once: the offerer's goes ahead, the answerer's yields.
  std::atomic<int> finished{0};
  Roe<void> off_result = Error("pending");
  Roe<void> ans_result = Roe<void>();
  offerer.MigrateLinkToKind(off_leg, LiveLinkKind::Direct, [&](Roe<void> r) {
    off_result = std::move(r);
    ++finished;
  });
  answerer.MigrateLinkToKind(ans_leg, LiveLinkKind::Direct, [&](Roe<void> r) {
    ans_result = std::move(r);
    ++finished;
  });
  for (int i = 0; i < 400 && finished.load() < 2; ++i) {
    harness_->PumpAll();
  }
  ASSERT_EQ(finished.load(), 2);
  EXPECT_TRUE(off_result) << "the offerer drives: " << off_result.error().message;
  EXPECT_FALSE(ans_result) << "the answerer's own attempt yields";
  harness_->PumpUntil([&] { return answerer.ActiveLinkKind() == LiveLinkKind::Direct; }, 500);
  EXPECT_EQ(offerer.ActiveLinkKind(), LiveLinkKind::Direct);
  EXPECT_EQ(answerer.ActiveLinkKind(), LiveLinkKind::Direct);
}

// k3-4 TX-only escalation, make-before-break: a call on a direct link moves onto the relay by
// transport class; automatic migration never takes it back onto the link it left.
TEST_F(LivePathMigrationTest, MovedToTheRelayItStaysOffTheLinkItLeft) {
  LiveRelayedSessionWithDirectLink();
  std::atomic<bool> to_direct{false};
  a_call_->MigrateLink(leg_, direct_link_, [&](Roe<void> r) { to_direct = static_cast<bool>(r); });
  for (int i = 0; i < 400 && !(to_direct.load() && b_call_->ActiveLinkKind() == LiveLinkKind::Direct); ++i) {
    SendNext();
    harness_->PumpAll();
  }
  ASSERT_TRUE(to_direct.load());
  ASSERT_TRUE(PumpVirtualUntil(
      [&] {
        SendNext();
        return !a_call_->PathState(leg_).retiring && !b_call_->PathState(b_call_->PrimaryLinkId()).retiring;
      },
      std::chrono::seconds(4)));

  // The direct path stops delivering to B (TX-only) — B moves the call back onto the relay.
  a_call_->SetAutoMigrateToDirect(true);
  b_call_->SetAutoMigrateToDirect(true);
  std::atomic<bool> to_relay{false};
  Roe<void> result = Error("pending");
  b_call_->MigrateLinkToKind(b_call_->PrimaryLinkId(), LiveLinkKind::Relayed, [&](Roe<void> r) {
    result = std::move(r);
    to_relay = true;
  });
  for (int i = 0; i < 400 && !(to_relay.load() && a_call_->ActiveLinkKind() == LiveLinkKind::Relayed); ++i) {
    SendNext();
    harness_->PumpAll();
  }
  ASSERT_TRUE(to_relay.load());
  ASSERT_TRUE(result) << result.error().message;
  EXPECT_EQ(a_call_->ActiveLinkKind(), LiveLinkKind::Relayed);
  EXPECT_EQ(b_call_->ActiveLinkKind(), LiveLinkKind::Relayed);
  // The direct link is still Connected, but it is the one the call left: no bounce back.
  EXPECT_FALSE(PumpVirtualUntil(
      [&] {
        SendNext();
        return a_call_->ActiveLinkKind() == LiveLinkKind::Direct || b_call_->ActiveLinkKind() == LiveLinkKind::Direct;
      },
      std::chrono::milliseconds(1500)));
  EXPECT_FALSE(a_failed_.load());
  EXPECT_FALSE(b_failed_.load());
}

TEST_F(AmpCircuitPairComposeTest, CircuitNestedEncryptedVideoOver16KiB) {
  auto nested = EstablishNestedPairPath();
  ASSERT_TRUE(nested) << nested.error().message;

  const std::string session_id = "call-amp-circuit-video";
  ByteVector media_key(32, 0x42);

  std::mutex mu;
  bool answerer_connected = false;
  bool got_video = false;
  std::vector<uint8_t> received;
  uint8_t received_ch = 255;

  b_call_->SetInboundHandler(AnswerInline([&](LivePairConnectParams& params, LivePairCallbacks& cbs) {
    params.media_key = media_key;
    params.frame_context = "frames|pair"; // the product's seal context (calls: CallMediaPairContext)
    params.session_id = session_id;
    params.media_epoch = 1;
    params.offerer = false;
    cbs.on_connected = [&] {
      std::lock_guard lock(mu);
      answerer_connected = true;
    };
    cbs.on_media = [&](uint8_t channel, const LiveFrameInfo&, const std::vector<uint8_t>& payload) {
      std::lock_guard lock(mu);
      received_ch = channel;
      received = payload;
      got_video = true;
    };
  }));

  LivePairConnectParams params;
  params.peer_key = harness_->peer_id_b;
  params.session_id = session_id;
  params.media_epoch = 1;
  params.media_key = media_key;
  params.frame_context = "frames|pair"; // the product's seal context (calls: CallMediaPairContext)
  params.offerer = true;

  std::atomic<bool> offerer_connected{false};
  LivePairCallbacks cbs;
  cbs.on_connected = [&] { offerer_connected.store(true, std::memory_order_release); };

  LinkCompletion leg_done;
  const LiveLinkId leg_id = a_call_->StartLink(params, std::move(cbs), leg_done.Fn(), 8000);
  ASSERT_TRUE(leg_id);
  leg_done.PumpUntilDone(*harness_);
  ASSERT_TRUE(leg_done.result) << leg_done.result.error().message;

  harness_->PumpUntil([&] { return answerer_connected && offerer_connected.load(std::memory_order_acquire); }, 2500);
  ASSERT_TRUE(answerer_connected);
  ASSERT_TRUE(offerer_connected.load(std::memory_order_acquire));
  ASSERT_EQ(a_call_->Phase(), LivePairSessionPhase::MediaReady);
  ASSERT_EQ(b_call_->Phase(), LivePairSessionPhase::MediaReady);

  std::vector<uint8_t> video(20 * 1024, 0x7e);
  auto sent = a_call_->SendMedia(leg_id, 1, video, 1, 0);
  ASSERT_TRUE(sent) << sent.error().message;

  harness_->PumpUntil([&] { return got_video; }, 5000);
  ASSERT_TRUE(got_video) << "video frame not received; a_phase=" << static_cast<int>(a_call_->Phase())
                         << " b_phase=" << static_cast<int>(b_call_->Phase());
  EXPECT_EQ(received_ch, 1);
  EXPECT_EQ(received, video);

  a_call_->DetachLink(leg_id);
}

/** Double-NAT dogfood pattern: B holds Session to R before A StartBridge. */
TEST_F(AmpCircuitPairComposeTest, BridgeAfterAnswererWarmToRelay) {
  Wait<void> b_assoc;
  harness_->mgr_b().EnsureAssociation("relay", b_assoc.LinkFn());
  b_assoc.PumpUntilDone(*harness_);
  ASSERT_TRUE(b_assoc.result) << b_assoc.result.error().message;
  ASSERT_TRUE(harness_->mgr_b().IsConnected("relay"));
  ASSERT_TRUE(harness_->mgr_r().FindLinkByPeerId(harness_->peer_id_b) != nullptr);

  Wait<void> a_assoc;
  harness_->mgr_a().EnsureAssociation("relay", a_assoc.LinkFn());
  a_assoc.PumpUntilDone(*harness_);
  ASSERT_TRUE(a_assoc.result) << a_assoc.result.error().message;

  auto nested = EstablishNestedPairPath();
  ASSERT_TRUE(nested) << nested.error().message;
  EXPECT_TRUE(harness_->mgr_a().IsConnected(harness_->peer_id_b));
}

/**
 * hard-w5 Phase-2 regression: dialer has a private punch-synced advertise MA for B.
 * Peer-id-only StartBridge must not send that MA to the hop (hop book stays SNAT/public).
 */
TEST_F(AmpCircuitPairComposeTest, PeerIdOnlyNestDoesNotPoisonRelayBookWithPrivateMa) {
  Wait<void> b_assoc;
  harness_->mgr_b().EnsureAssociation("relay", b_assoc.LinkFn());
  b_assoc.PumpUntilDone(*harness_);
  ASSERT_TRUE(b_assoc.result) << b_assoc.result.error().message;
  ASSERT_TRUE(harness_->mgr_r().FindLinkByPeerId(harness_->peer_id_b) != nullptr);

  Wait<void> a_assoc;
  harness_->mgr_a().EnsureAssociation("relay", a_assoc.LinkFn());
  a_assoc.PumpUntilDone(*harness_);
  ASSERT_TRUE(a_assoc.result) << a_assoc.result.error().message;

  const std::string private_ma = "/ip4/10.255.255.1/udp/9/adp/2/p2p/" + harness_->peer_id_b;
  ASSERT_TRUE(static_cast<bool>(harness_->mgr_a().RegisterEndpoint(harness_->peer_id_b, private_ma)));
  ASSERT_EQ(harness_->mgr_a().PreferredMultiaddr(harness_->peer_id_b).value_or(""), private_ma);

  const auto relay_ma_before = harness_->mgr_r().PreferredMultiaddr(harness_->peer_id_b);
  ASSERT_TRUE(relay_ma_before.has_value());
  EXPECT_EQ(*relay_ma_before, harness_->ma_b);

  auto nested = EstablishNestedPairPath(/*peer_id_only=*/true);
  ASSERT_TRUE(nested) << nested.error().message;
  EXPECT_TRUE(harness_->mgr_a().IsConnected(harness_->peer_id_b));

  const auto relay_ma_after = harness_->mgr_r().PreferredMultiaddr(harness_->peer_id_b);
  ASSERT_TRUE(relay_ma_after.has_value());
  EXPECT_EQ(*relay_ma_after, harness_->ma_b) << "hop book must stay dialable; private punch MA must not overwrite";
}

/**
 * Hop Preferred poisoned private while answerer still Connected: peer-id-only must splice the
 * live link (not dial the private MA into WaitAck timeout).
 */
TEST_F(AmpCircuitPairComposeTest, PeerIdOnlyPrefersConnectedOverStalePrivatePreferred) {
  Wait<void> b_assoc;
  harness_->mgr_b().EnsureAssociation("relay", b_assoc.LinkFn());
  b_assoc.PumpUntilDone(*harness_);
  ASSERT_TRUE(b_assoc.result) << b_assoc.result.error().message;
  ASSERT_TRUE(harness_->mgr_r().FindLinkByPeerId(harness_->peer_id_b) != nullptr);

  Wait<void> a_assoc;
  harness_->mgr_a().EnsureAssociation("relay", a_assoc.LinkFn());
  a_assoc.PumpUntilDone(*harness_);
  ASSERT_TRUE(a_assoc.result) << a_assoc.result.error().message;

  const std::string private_ma = "/ip4/10.255.255.1/udp/9/adp/2/p2p/" + harness_->peer_id_b;
  ASSERT_TRUE(static_cast<bool>(harness_->mgr_r().RegisterEndpoint(harness_->peer_id_b, private_ma)));
  ASSERT_EQ(harness_->mgr_r().PreferredMultiaddr(harness_->peer_id_b).value_or(""), private_ma);
  ASSERT_GT(harness_->mgr_r().CountConnectedLinksForPeerId(harness_->peer_id_b), 0);

  auto nested = EstablishNestedPairPath(/*peer_id_only=*/true);
  ASSERT_TRUE(nested) << nested.error().message;
  EXPECT_TRUE(harness_->mgr_a().IsConnected(harness_->peer_id_b));
}

/**
 * Peer-id-only with private Preferred and no Connected answerer must not dial Preferred
 * (WaitAck hang). Hop may wait briefly for a far leg, then fail not-registered — still
 * well under a private-Preferred dial hang. Dogfood dual-NAT.
 */
TEST_F(AmpCircuitPairComposeTest, PeerIdOnlyPrivatePreferredFastFailsWhenNotConnected) {
  Wait<void> a_assoc;
  harness_->mgr_a().EnsureAssociation("relay", a_assoc.LinkFn());
  a_assoc.PumpUntilDone(*harness_);
  ASSERT_TRUE(a_assoc.result) << a_assoc.result.error().message;

  // Do not park B. Poison hop book with a private Preferred for B.
  ASSERT_EQ(harness_->mgr_r().CountConnectedLinksForPeerId(harness_->peer_id_b), 0u);
  const std::string private_ma = "/ip4/10.255.255.1/udp/9/adp/2/p2p/" + harness_->peer_id_b;
  ASSERT_TRUE(static_cast<bool>(harness_->mgr_r().RegisterEndpoint(harness_->peer_id_b, private_ma)));
  ASSERT_EQ(harness_->mgr_r().PreferredMultiaddr(harness_->peer_id_b).value_or(""), private_ma);

  mesh::CircuitBridgeTarget target;
  target.target_peer_id = harness_->peer_id_b;
  target.target_protocol = pp::amp::kAmpCircuitCarrierProtocolId;
  ASSERT_TRUE(target.target_multiaddr.empty());

  Wait<mesh::CircuitTunnelBridgeResult> bridge_wait;
  const auto t0 = std::chrono::steady_clock::now();
  // Short bridge budget so ServeDial far-leg wait caps quickly in this test.
  auto tunnel_id = circuit_a_->StartBridge("relay", target, {}, {}, bridge_wait.Fn(), 800);
  ASSERT_TRUE(static_cast<bool>(tunnel_id));
  // Harness PumpAll is a spin — sleep so ServeDial far-leg wait / tunnel deadline can elapse.
  harness_->PumpUntil(
      [&] {
        if (bridge_wait.done.load(std::memory_order_acquire)) {
          return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return false;
      },
      2000);
  ASSERT_TRUE(bridge_wait.done.load(std::memory_order_acquire));
  const auto elapsed_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();

  ASSERT_FALSE(bridge_wait.result);
  EXPECT_NE(bridge_wait.result.error().message.find("not registered"), std::string::npos)
      << bridge_wait.result.error().message;
  EXPECT_LT(elapsed_ms, 2500) << "must not WaitAck-hang dialing private Preferred (elapsed_ms=" << elapsed_ms << ")";
}

/**
 * Event-driven ServeDial: StartBridge while B is not Connected, then associate B→R —
 * PeerConnectedListener must resume the hop waiter (no wall-clock poll).
 */
TEST_F(AmpCircuitPairComposeTest, PeerIdOnlyServeDialResumesWhenFarLinkConnects) {
  Wait<void> a_assoc;
  harness_->mgr_a().EnsureAssociation("relay", a_assoc.LinkFn());
  a_assoc.PumpUntilDone(*harness_);
  ASSERT_TRUE(a_assoc.result) << a_assoc.result.error().message;
  ASSERT_EQ(harness_->mgr_r().CountConnectedLinksForPeerId(harness_->peer_id_b), 0u);

  mesh::CircuitBridgeTarget target;
  target.target_peer_id = harness_->peer_id_b;
  target.target_protocol = pp::amp::kAmpCircuitCarrierProtocolId;

  Wait<mesh::CircuitTunnelBridgeResult> bridge_wait;
  auto tunnel_id = circuit_a_->StartBridge("relay", target, {}, {}, bridge_wait.Fn(), 8000);
  ASSERT_TRUE(static_cast<bool>(tunnel_id));

  // Let dialer open circuit channel + hop arm ServeDial wait (must still be pending).
  for (int i = 0; i < 80 && !bridge_wait.done.load(std::memory_order_acquire); ++i) {
    harness_->PumpAll();
  }
  ASSERT_FALSE(bridge_wait.done.load(std::memory_order_acquire))
      << "ServeDial should wait for far leg, not fail immediately";

  Wait<void> b_assoc;
  harness_->mgr_b().EnsureAssociation("relay", b_assoc.LinkFn());
  b_assoc.PumpUntilDone(*harness_);
  ASSERT_TRUE(b_assoc.result) << b_assoc.result.error().message;
  ASSERT_GT(harness_->mgr_r().CountConnectedLinksForPeerId(harness_->peer_id_b), 0u);

  bridge_wait.PumpUntilDone(*harness_);
  ASSERT_TRUE(bridge_wait.result) << bridge_wait.result.error().message;
}

/**
 * Contrast: sending private target_multiaddr makes the hop RegisterEndpoint that MA
 * (book overwrite). Do not wait for dial timeout — only assert the poison write.
 */
TEST_F(AmpCircuitPairComposeTest, PrivateTargetMultiaddrPoisonsRelayBook) {
  Wait<void> a_assoc;
  harness_->mgr_a().EnsureAssociation("relay", a_assoc.LinkFn());
  a_assoc.PumpUntilDone(*harness_);
  ASSERT_TRUE(a_assoc.result) << a_assoc.result.error().message;

  const std::string private_ma = "/ip4/10.255.255.1/udp/9/adp/2/p2p/" + harness_->peer_id_b;
  ASSERT_EQ(harness_->mgr_r().PreferredMultiaddr(harness_->peer_id_b).value_or(""), harness_->ma_b);

  mesh::CircuitBridgeTarget target;
  target.target_peer_id = harness_->peer_id_b;
  target.target_multiaddr = private_ma;
  target.target_protocol = pp::amp::kAmpCircuitCarrierProtocolId;

  Wait<mesh::CircuitTunnelBridgeResult> bridge_wait;
  auto tunnel_id = circuit_a_->StartBridge("relay", target, {}, {}, bridge_wait.Fn(), 500);
  ASSERT_TRUE(static_cast<bool>(tunnel_id));
  // Pump long enough for the hop to apply target_multiaddr RegisterEndpoint.
  harness_->PumpUntil(
      [&] {
        const auto ma = harness_->mgr_r().PreferredMultiaddr(harness_->peer_id_b);
        return ma && *ma == private_ma;
      },
      800);
  circuit_a_->CancelTunnel(tunnel_id);

  const auto relay_ma = harness_->mgr_r().PreferredMultiaddr(harness_->peer_id_b);
  ASSERT_TRUE(relay_ma.has_value());
  EXPECT_EQ(*relay_ma, private_ma) << "documents hop-book overwrite (hard-w5 poison mode)";
}

} // namespace
} // namespace pbr
