#include "lib/calls/testing/InMemoryCallStores.h"
#include "feature/calls/LiveCallMedia.h"
#include "feature/calls/CallDirectPath.h"
#include "feature/calls/CallLivePolicy.h"
#include "domain/transport/MonotonicClock.h"
#include "domain/transport/MonotonicNowClock.h"
#include "amp/L1/Clock.h"
#include "lib/live/LivePairPathLogic.h"
#include "common/runtime/RuntimeOwnerExecutor.h"
#include "common/live/MediaSessionsOwner.h"
#include "feature/calls/CallHopRelayDeps.h"
#include "feature/calls/tests/calls_loopback_outbox.h"
#include "feature/live/LiveDoorway.h"
#include "feature/calls/tests/calls_on_owner.h"
#include "lib/calls/CallLifecycleTypes.h"

#include "lib/media/MediaEngine.h"
#include "lib/media/MediaEngineAdapter.h"
#include "lib/calls/ICallMediaKeyStore.h"
#include "lib/calls/ICallSessionStore.h"
#include "lib/calls/CallTypes.h"
#include "lib/conversation/testing/InMemoryConversationStore.h"
#include "domain/transport/ILiveTransport.h"
#include "core/crypto/CryptoConstants.h"
#include "common/runtime/AppRuntime.h"
#include "common/PbrCompat.h"
#include "common/Utilities.h"

#include <chrono>
#include <filesystem>
#include "feature/live/testing/FakeLivePolicy.h"
#include "feature/live/testing/InboundHelloFake.h"
#include "common/MeshAlias.h"

#include <gtest/gtest.h>
#include <memory>
#include <mutex>
#include <string>
#include <atomic>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace pbr {
namespace {

/** The calls owner as CallStack holds it (here: none, so the test thread stands in). */
RuntimeOwnerExecutor& CallsOwner() {
  static RuntimeOwnerExecutor executor{kMediaSessionsOwner};
  return executor;
}

ByteVector TestDek() {
  ByteVector dek(kDataEncryptionKeySize);
  for (size_t i = 0; i < dek.size(); ++i) {
    dek[i] = static_cast<uint8_t>(0xb0 + i);
  }
  return dek;
}

ByteVector TestMediaKey() {
  ByteVector key(32);
  for (size_t i = 0; i < key.size(); ++i) {
    key[i] = static_cast<uint8_t>(0x10 + i);
  }
  return key;
}

/** The 1:1 arming ports as CallSessionManager::DirectArmingPorts binds them. */
CallDirectArmingPorts TestDirectArmingPorts(LiveCalls* live) {
  CallDirectArmingPorts ports;
  ports.direct_ops_allowed = [live]() { return live->AllowsDirectPath(); };
  ports.arming_debug_name = [live]() { return CallMediaStatusName(live->Status()); };
  return ports;
}

/** The device as the 1:1 path sees it: its queries, and what it was told (the fixture applies the reports). */
class FakeMediaHost final : public CallDirectPathQueries {
public:
  const LiveCall* LiveCallOf(const std::string& call_id) const override { return live.Find(call_id); }
  /** Harness: every call the bridge drives is live here (the harness seeds store rows only). */
  CallMedia* CallMediaOf(const std::string& call_id) override {
    if (!live.Find(call_id)) {
      live.AdmitPlaced(call_id, {"account:peer"});
    }
    return call_media.Media(call_id);
  }
  LiveCalls live;
  LiveCallMedia call_media{live};
  Roe<std::optional<std::string>> PeerIdentityForCall(const std::string& /*call_id*/) const override {
    return std::optional<std::string>("account:peer");
  }
  Roe<std::optional<std::string>> RelayIdentityForMeshPeerId(const std::string& /*call_id*/,
                                                             const std::string& /*peer_id*/) const override {
    return std::optional<std::string>("account:peer");
  }
  Roe<std::optional<std::string>> MeshPeerIdForAccount(const std::string& account) const override {
    if (auto it = account_to_peer.find(account); it != account_to_peer.end()) {
      return std::optional<std::string>{it->second};
    }
    return std::optional<std::string>{};
  }

  std::unordered_map<std::string, std::string> account_to_peer;
  int ring_notifies = 0;
  int media_key_resends = 0;
  int inbox_syncs = 0;
  int peer_ended_reports = 0;
  int connect_failed_reports = 0;
  int dropped_reports = 0;
  int gave_up_reports = 0;
  std::string last_error;
  CallMediaErrorKind last_error_kind = CallMediaErrorKind::Other;
  std::string last_error_user;
};

class FakeDialRegistry final : public mesh::IDialRegistry {
public:
  Roe<void> RegisterEndpoint(const std::string& peer_key, const std::string& multiaddr) override {
    endpoints[peer_key] = multiaddr;
    return {};
  }

  bool IsDialable(const std::string& peer_key) const override {
    return endpoints.find(peer_key) != endpoints.end() || force_dialable.count(peer_key) > 0;
  }

  bool IsConnected(const std::string& peer_key) const override {
    return connected.count(peer_key) > 0 && connected.at(peer_key);
  }

  bool IsConnectedDirect(const std::string& peer_key) const override {
    return IsConnected(peer_key) && carrier_only.count(peer_key) == 0;
  }

  void EnsureAssociation(const std::string& peer_key, mesh::IChatPeerLinks::LinkCb on_done) override {
    ++ensure_association_calls;
    last_ensure_peer = peer_key;
    if (hang_dial) {
      held_dials.push_back(std::move(on_done)); // a handshake that never answers (#577)
      return;
    }
    if (on_done) {
      if (ensure_result) {
        on_done({});
      } else {
        on_done(mesh::IChatPeerLinks::Failure::Of(mesh::IChatPeerLinks::Err::Generic, ensure_error));
      }
    }
  }

  std::optional<std::string> PreferredMultiaddr(const std::string& peer_key) const override {
    const auto it = endpoints.find(peer_key);
    if (it != endpoints.end()) {
      return it->second;
    }
    return std::nullopt;
  }

  void ClearDialBackoff(const std::string& peer_key) override {
    ++clear_backoff_calls;
    last_clear_backoff_peer = peer_key;
  }
  void AbortInflightDial(const std::string& peer_key) override {
    ++abort_inflight_calls;
    last_abort_peer = peer_key;
  }
  void DropLink(const std::string& peer_key) override {
    ++drop_link_calls;
    last_drop_link_peer = peer_key;
    connected[peer_key] = false;
  }
  void ClearPeerCircuitHop(const std::string& /*peer_key*/) override {}

  /** A circuit hop to the peer is its relay carrier link (beside any direct one). */
  bool IsConnectedRelayed(const std::string& peer_key) const override {
    return IsConnected(peer_key) && (carrier_only.count(peer_key) > 0 || HasPeerCircuitHop(peer_key));
  }
  bool HasPeerCircuitHop(const std::string& peer_key) const override {
    return circuit_hops.count(peer_key) > 0 && circuit_hops.at(peer_key);
  }

  std::unordered_map<std::string, std::string> endpoints;
  std::unordered_map<std::string, bool> force_dialable;
  std::unordered_map<std::string, bool> connected;
  std::unordered_map<std::string, bool> circuit_hops;
  std::unordered_set<std::string> carrier_only;
  int ensure_association_calls = 0;
  int clear_backoff_calls = 0;
  int abort_inflight_calls = 0;
  int drop_link_calls = 0;
  std::string last_ensure_peer;
  std::string last_clear_backoff_peer;
  std::string last_abort_peer;
  std::string last_drop_link_peer;
  bool ensure_result = true;
  std::string ensure_error = "ensure association not available";
  /** EnsureAssociation never finishes (its callbacks are held, never run). */
  bool hang_dial = false;
  std::vector<mesh::IChatPeerLinks::LinkCb> held_dials;
};

class FakeCircuitHopReach final : public mesh::ICircuitHopReach {
public:
  mesh::CircuitReachRoe TryEnsureHopReachable(const std::string& /*hop_peer_id*/) override { return {}; }

  mesh::CircuitReachRoe TryEnsurePeerReachable(const std::string& peer_key) override {
    ++call_media_ensure_calls;
    last_peer = peer_key;
    if (dial) {
      dial->connected[peer_key] = true;
      dial->circuit_hops[peer_key] = true;
    }
    return call_media_result ? mesh::CircuitReachRoe()
                             : mesh::CircuitReachRoe(mesh::CircuitReachFailure::Of(mesh::CircuitReachErr::NotConnected,
                                                                                   call_media_error));
  }

  void TryEnsurePeerReachableAsync(const std::string& peer_key, mesh::CircuitReachDone on_done,
                                   bool /*allow_circuit*/ = true) override {
    // Runs on the reach's lane (PeerReachCoordinator) while the test thread reads the fields.
    ++call_media_ensure_calls;
    {
      std::lock_guard lock(mu);
      last_peer = peer_key;
    }
    if (dial) {
      dial->connected[peer_key] = true;
      dial->circuit_hops[peer_key] = true;
    }
    if (on_done) {
      on_done(call_media_result ? mesh::CircuitReachRoe()
                                : mesh::CircuitReachRoe(mesh::CircuitReachFailure::Of(
                                      mesh::CircuitReachErr::NotConnected, call_media_error)));
    }
  }

  FakeDialRegistry* dial = nullptr;
  std::atomic<int> call_media_ensure_calls{0};
  std::mutex mu;
  std::string last_peer;
  std::string LastPeer() {
    std::lock_guard lock(mu);
    return last_peer;
  }
  bool call_media_result = true;
  std::string call_media_error = "circuit hop reach failed";

  /** H013: what a reach told the circuit about the peer's relays (K014: the re-anchor too). */
  void TryEnsurePeerReachableViaAsync(const std::string& peer_key, mesh::CircuitReachDone on_done, bool allow_circuit,
                                      std::vector<std::string> advertised_relays) override {
    {
      std::lock_guard lock(mu);
      via_advertised.push_back(std::move(advertised_relays));
    }
    TryEnsurePeerReachableAsync(peer_key, std::move(on_done), allow_circuit);
  }
  /** A circuit built beside the reach's own direct dial (PeerReachRequest::race_circuit). */
  void TryEnsureCircuitOnlyAsync(const std::string& peer_key, mesh::CircuitReachDone on_done,
                                 std::vector<std::string> advertised_relays) override {
    ++circuit_only_calls;
    TryEnsurePeerReachableViaAsync(peer_key, std::move(on_done), /*allow_circuit=*/true, std::move(advertised_relays));
  }
  std::atomic<int> circuit_only_calls{0};
  /** exclude_direct reaches (a relay-only pair, TX-only escalation, a standby). */
  void TryEnsureRelayedAsync(const std::string& peer_key, mesh::CircuitReachDone on_done,
                             mesh::CircuitStandbyPriority /*priority*/) override {
    ++relayed_calls;
    TryEnsurePeerReachableAsync(peer_key, std::move(on_done), /*allow_circuit=*/true);
  }
  std::vector<std::vector<std::string>> ViaAdvertised() {
    std::lock_guard lock(mu);
    return via_advertised;
  }
  void ClearReachLog() {
    std::lock_guard lock(mu);
    via_advertised.clear();
    relayed_calls = 0;
  }
  std::vector<std::vector<std::string>> via_advertised;
  std::atomic<int> relayed_calls{0};

  void TryUpgradeToDirectAsync(const std::string& peer_key, mesh::CircuitReachDone on_done) override {
    {
      std::lock_guard lock(mu);
      last_upgrade_peer = peer_key;
    }
    ++upgrade_calls;
    if (on_done) {
      on_done(upgrade_result.load() ? mesh::CircuitReachRoe()
                                    : mesh::CircuitReachRoe(mesh::CircuitReachFailure::Of(
                                          mesh::CircuitReachErr::PunchFailed, "upgrade punch failed")));
    }
  }
  std::string LastUpgradePeer() {
    std::lock_guard lock(mu);
    return last_upgrade_peer;
  }
  std::atomic<int> upgrade_calls{0};
  std::atomic<bool> upgrade_result{false};
  std::string last_upgrade_peer;
};

class FakeCallMediaTransport final : public ILiveTransport {
public:
  void Start() override { started = true; }
  void Stop() override { started = false; }
  void SetInboundHandler(LiveInboundHandler handler) override { inbound.Set(std::move(handler)); }
  void ClearInboundHandler() override { inbound.Clear(); }
  bool IsActive() const override { return active || half_open; }
  LivePairConnectParams ActiveParams() const override { return active_params; }
  std::string ActiveRemotePeerId() const override { return remote_peer_id; }
  std::string remote_peer_id;
  LivePairSessionPhase Phase() const override {
    if (active) {
      return LivePairSessionPhase::MediaReady;
    }
    return half_open ? LivePairSessionPhase::HelloInbound : LivePairSessionPhase::Idle;
  }
  LiveLinkKind ActiveLinkKind() const override { return link_kind; }
  void MigrateTo(LiveLinkKind kind, std::function<void(Roe<void>)> done) override {
    ++migrate_calls;
    if (already_on_link) {
      done(Error(static_cast<int32_t>(LiveTransportErr::AlreadyOnLink), "call-media migrate: already on that link"));
      return;
    }
    if (!migrate_ok || (fail_first_n_migrates > 0 && fail_first_n_migrates-- > 0)) {
      done(Error("call-media migrate: peer refused (busy)"));
      return;
    }
    link_kind = kind;
    if (last_callbacks.on_path_changed) {
      last_callbacks.on_path_changed(kind);
    }
    done(Roe<void>());
  }
  LiveLinkKind StandbyLinkKind() const override { return standby_kind.load(); }
  void SetAutoMigrateToDirect(bool allow) override { auto_migrate_to_direct = allow; }
  /** The migrate finds the call already on the target link. */
  bool already_on_link = false;
  std::atomic<bool> auto_migrate_to_direct{true};
  void AddStandby(LiveLinkKind kind, std::function<void(Roe<void>)> done) override {
    ++add_standby_calls;
    if (!standby_ok) {
      done(Error("call-media standby: peer refused"));
      return;
    }
    standby_kind = kind;
    done(Roe<void>());
  }
  std::atomic<int> add_standby_calls{0};
  std::atomic<LiveLinkKind> standby_kind{LiveLinkKind::Unknown};
  bool standby_ok = true;
  std::atomic<int> migrate_calls{0};
  bool migrate_ok = true;
  int fail_first_n_migrates = 0;
  void Detach(const std::string& /*call_id*/) override {
    active = false;
    ++detach_calls;
  }
  void DetachAll() override { Detach({}); }
  void ConnectAsync(const LivePairConnectParams& params, LivePairCallbacks callbacks,
                    std::function<void(LiveTransportRoe)> on_done, int /*timeout_ms*/) override {
    ++connect_async_calls;
    last_params = params;
    if (hang_first_n_connects > 0) {
      --hang_first_n_connects;
      return;
    }
    if (fail_first_n_connects > 0) {
      --fail_first_n_connects;
      if (on_done) {
        on_done(LiveTransportFailure::Of(connect_fail_code, connect_fail_message));
      }
      return;
    }
    active = true;
    active_params = params;
    last_callbacks = callbacks;
    if (callbacks.on_connected) {
      callbacks.on_connected();
    }
    if (on_done) {
      on_done({});
    }
  }
  LiveTransportRoe Connect(const LivePairConnectParams& params, LivePairCallbacks callbacks, int timeout_ms) override {
    LiveTransportRoe out;
    ConnectAsync(params, std::move(callbacks), [&](LiveTransportRoe r) { out = std::move(r); }, timeout_ms);
    return out;
  }
  Roe<void> SendAudio(const std::vector<uint8_t>& /*opus*/, uint32_t /*seq*/, uint8_t /*mark*/) override { return {}; }
  Roe<void> SendMedia(uint8_t /*channel*/, const std::vector<uint8_t>& /*payload*/, uint32_t /*seq*/, uint8_t /*mark*/,
                      uint64_t /*instance*/, uint32_t /*capture_ts*/) override {
    return {};
  }

  bool started = false;
  bool active = false;
  LiveLinkKind link_kind = LiveLinkKind::Unknown;
  LivePairCallbacks last_callbacks;
  int connect_async_calls = 0;
  int detach_calls = 0;
  int fail_first_n_connects = 0;
  /** A bundle is mid-handshake (glare / loss): IsActive() true, phase not MediaReady. */
  bool half_open = false;
  int hang_first_n_connects = 0;
  std::string connect_fail_message =
      "amp link: transport failed [adp: adp udp: sendto dst=192.168.0.103:54410 errno=64]";
  /** A send on the link failed: the link is dead (B39 — the bridge drops it and redials). */
  LiveTransportErr connect_fail_code = LiveTransportErr::StaleLink;
  LivePairConnectParams last_params;
  LivePairConnectParams active_params;
  test::InboundHelloFake inbound;
};

class CallDirectPathTest : public ::testing::Test {
protected:
  void SetUp() override {
    AppRuntime::Initialize(MediaSessionsManualRuntimeConfig());
    AppRuntime::InitializeUI();
    data_dir_ = std::filesystem::temp_directory_path() / ("pp_bridge_" + util::GenerateUuid());
    std::filesystem::remove_all(data_dir_);
    std::filesystem::create_directories(data_dir_);
    store_ = std::make_unique<InMemoryConversationStore>();
    ASSERT_TRUE(store_->ListThreads());
    sessions_ = std::make_unique<InMemoryCallSessionStore>();
    keys_ = std::make_unique<InMemoryCallMediaKeyStore>();
    ASSERT_TRUE(keys_->SetDek(TestDek()));
    media_ = std::make_unique<MediaEngine>();
    media_port_ = std::make_unique<MediaEngineAdapter>(*media_);
    media_->SetSkipDeviceOpenForTest(true);
    host_ = std::make_unique<FakeMediaHost>();
    host_->call_media.BindMediaResources(media_port_.get(), nullptr);
    dial_ = std::make_unique<FakeDialRegistry>();
    circuit_ = std::make_unique<FakeCircuitHopReach>();
    circuit_->dial = dial_.get();
    transport_ = std::make_unique<FakeCallMediaTransport>();
    // The device's doorway hands inbound hellos to the path, as CallSessionManager wires it.
    doorway_ = std::make_unique<LiveDoorway>(*transport_, MonotonicClock::Process());
    doorway_->SetOutbox(doorway_events_.Get());
    LiveInboundPorts inbound;
    inbound.session_open = [this](const std::string& call_id) {
      auto session = sessions_->LoadSession(call_id);
      return session && session->has_value() && (*session)->state != CallSessionState::Ended;
    };
    inbound.load_key = [this](const std::string& call_id, uint32_t epoch) -> std::optional<ByteVector> {
      if (auto key = keys_->LoadEpochKey(call_id, epoch); key && key->has_value()) {
        return **key;
      }
      return std::nullopt;
    };
    inbound.on_accepted = [this](const LiveInboundHello& hello) {
      return bridge_ ? bridge_->AcceptInbound(hello) : LivePairCallbacks{};
    };
    doorway_->SetPorts(std::move(inbound));
    dial_->force_dialable["account:peer"] = true;
    dial_->endpoints["account:peer"] = "/ip4/10.0.0.2/udp/1/p2p/12D3KooWPeer";
  }

  void TearDown() override {
    if (bridge_) {
      OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
    }
    if (doorway_) {
      OnCallsOwner([&] { doorway_->Shutdown(); });
    }
    // Join the worker pool before destroying objects a still-running task may touch
    // (see call_session_inbound_compose_test.cpp TearDown).
    AppRuntime::Shutdown();
    // Stop capture before the bridge goes: the engine's send callback points into it.
    if (media_) {
      media_->Stop();
    }
    doorway_.reset();
    bridge_.reset();
    transport_.reset();
    circuit_.reset();
    dial_.reset();
    host_.reset();
    // Always Stop (joins capture) before destroy — headless Windows OpenAudioDevices can
    // still be failing when TearDown runs; budgeted detach previously UAF'd here.
    if (media_) {
      media_->Stop();
    }
    media_port_.reset();
    media_.reset();
    if (keys_) {
      keys_->ClearDek();
    }
    keys_.reset();
    sessions_.reset();
    store_.reset();
    std::filesystem::remove_all(data_dir_);
    AppRuntime::ShutdownUI();
  }

  /** Our accept of `call_id` landed (answerer): admitted invited, then joined. */
  void Answered(const std::string& call_id) {
    host_->live.AdmitInvited(call_id, {"account:peer"});
    host_->live.MarkAccepting(call_id);
    host_->live.MarkJoined(call_id);
  }
  /** We placed `call_id` (offerer). */
  void Placed(const std::string& call_id) {
    host_->live.AdmitPlaced(call_id, {"account:peer"});
    host_->live.NoteOutboundStarted(call_id);
  }
  /** We placed `call_id` and its 1:1 path connected over the fake transport (DirectLive). */
  void ConnectOfferer(const std::string& call_id) {
    Placed(call_id);
    host_->live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");
    OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsOfferer(call_id, "account:peer"); });
    for (int i = 0; i < 400 && transport_->connect_async_calls == 0; ++i) {
      AppRuntime::RunUIAndOwnerTasks();
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    AppRuntime::RunUIAndOwnerTasks();
    ASSERT_EQ(host_->live.Status(), CallMediaStatus::DirectLive);
  }

  /** The call's 1:1 path (V056: one per call), as its `CallMedia` builds it; the fixture plays the owner. */
  void BuildBridge(const std::string& call_id) {
    // The call's live session (CallMedia's in the product): the engine handle, and the pair path the bridge opens.
    bridge_session_ = std::make_unique<LiveSession>(call_id, *media_port_, CallLivePolicy::Unbound());
    bridge_ = std::make_unique<CallDirectPath>(
        call_id, *host_, *sessions_, *keys_, *bridge_session_, *transport_,
        mesh::PeerReachPorts{dial_.get(), circuit_.get(), AppRuntime::MakeLaneForTesting()}, *path_clock_,
        *wait_clock_);
    // Calls' schedules (upgrade, standby, re-anchor) as the device's policy answers them; the pair policy per test.
    live_policy_.recovery_for = [](const LiveLoss loss) { return CallLivePolicy::Unbound().Recovery({}, loss); };
    bridge_->SetLivePolicy(&live_policy_);
    bridge_->SetDirectArmingPorts(TestDirectArmingPorts(&host_->live));
    bridge_->SetOutbox(bridge_events_.Get());
    bridge_->SetReports(bridge_reports_.Get());
  }

  /** Seeds the stored call and builds its 1:1 path (each test drives one call). */
  void SeedActiveCall(const std::string& call_id) {
    if (!bridge_) {
      BuildBridge(call_id);
    }
    CallSession session;
    session.call_id = call_id;
    session.origin_thread_id = "thread:1";
    session.media_mode = CallMediaMode::Voice;
    session.state = CallSessionState::Active;
    session.created_at = 1;
    session.media_epoch = 1;
    session.media_key_id = "mk:1";
    ASSERT_TRUE(sessions_->UpsertSession(session));
    CallParticipant local;
    local.call_id = call_id;
    local.identity = "account:local";
    local.state = CallParticipantState::Joined;
    local.joined_at = 1;
    ASSERT_TRUE(sessions_->UpsertParticipant(local));
    CallParticipant peer;
    peer.call_id = call_id;
    peer.identity = "account:peer";
    peer.state = CallParticipantState::Joined;
    peer.joined_at = 2;
    ASSERT_TRUE(sessions_->UpsertParticipant(peer));
  }

  /**
   * The path's clocks: the process's (as CallDevice passes them) unless a test runs it on `manual_clock_`, which
   * starts at the process's time (the engine's own times are on it) and moves only when the test moves it.
   */
  pp::adp::VirtualClock manual_clock_{util::MonotonicNowMs()};
  const pp::adp::Clock* path_clock_ = &MonotonicNowClock::Process();
  const pp::adp::Clock* wait_clock_ = &MonotonicClock::Process();
  /** Before the path is built. */
  void UseManualClock() { path_clock_ = wait_clock_ = &manual_clock_; }
  /** The path's health tick, as its timer delivers it. */
  void HealthTick() {
    OnCallsOwner([&] {
      DirectPathEvent tick{direct_event::HealthTick{}};
      bridge_->Handle(tick);
    });
    AppRuntime::RunUIAndOwnerTasks();
  }

  std::filesystem::path data_dir_;
  std::unique_ptr<InMemoryConversationStore> store_;
  std::unique_ptr<InMemoryCallSessionStore> sessions_;
  std::unique_ptr<InMemoryCallMediaKeyStore> keys_;
  std::unique_ptr<MediaEngine> media_;
  std::unique_ptr<MediaEngineAdapter> media_port_;
  std::unique_ptr<FakeMediaHost> host_;
  std::unique_ptr<FakeDialRegistry> dial_;
  std::unique_ptr<FakeCircuitHopReach> circuit_;
  std::unique_ptr<FakeCallMediaTransport> transport_;
  /** The product's policy the path asks (live-sessions S4): its pair path policy is what a test sets. */
  live_testing::FakeLivePolicy live_policy_;
  /** Outlives the bridge (it closes the pair path it opened there). */
  std::unique_ptr<LiveSession> bridge_session_;
  std::unique_ptr<CallDirectPath> bridge_;
  std::unique_ptr<LiveDoorway> doorway_;
  CallsLoopbackOutbox<DoorwayEvent> doorway_events_{[this](DoorwayEvent& event) {
    if (doorway_) {
      doorway_->Handle(event);
    }
  }};
  CallsLoopbackOutbox<DirectPathEvent> bridge_events_{[this](DirectPathEvent& event) {
    if (bridge_) {
      bridge_->Handle(event);
    }
  }};
  /** The path's reports, taken as CallSessionManager::OnDirectReport takes them. */
  CallsLoopbackOutbox<DirectReport> bridge_reports_{[this](DirectReport& report) {
    LiveCalls& live = host_->live;
    std::visit(
        [&](const auto& r) {
          using R = std::decay_t<decltype(r)>;
          if constexpr (std::is_same_v<R, direct_report::Progress>) {
            live.ReportDirectProgress(r.call_id, r.phase);
          } else if constexpr (std::is_same_v<R, direct_report::Connected>) {
            live.NoteMediaConnected(r.call_id);
          } else if constexpr (std::is_same_v<R, direct_report::HandedToHop>) {
            live.NoteDirectHandedToHop(r.call_id);
          } else if constexpr (std::is_same_v<R, direct_report::ConnectFailed>) {
            ++host_->connect_failed_reports;
            live.NoteMediaFailed(r.call_id);
          } else if constexpr (std::is_same_v<R, direct_report::Dropped>) {
            ++host_->dropped_reports;
            live.NoteMediaDropped(r.call_id);
          } else if constexpr (std::is_same_v<R, direct_report::GaveUpReaching>) {
            ++host_->gave_up_reports;
          } else if constexpr (std::is_same_v<R, direct_report::PeerEnded>) {
            ++host_->peer_ended_reports;
          } else if constexpr (std::is_same_v<R, direct_report::MediaAttempted>) {
            live.NoteMediaAttempted(r.call_id);
          } else if constexpr (std::is_same_v<R, direct_report::MediaDeferred>) {
            live.NoteMediaDeferred(r.call_id);
          } else if constexpr (std::is_same_v<R, direct_report::Changed>) {
            ++host_->ring_notifies;
          } else if constexpr (std::is_same_v<R, direct_report::MediaError>) {
            host_->last_error = r.message;
            host_->last_error_kind = r.kind;
            host_->last_error_user = r.user;
          } else if constexpr (std::is_same_v<R, direct_report::MediaKeyResendWanted>) {
            ++host_->media_key_resends;
          } else if constexpr (std::is_same_v<R, direct_report::InboxSyncWanted>) {
            ++host_->inbox_syncs;
          } else if constexpr (std::is_same_v<R, direct_report::MediaKeyReady>) {
            live.NoteMediaKeyReady(r.call_id);
            if (bridge_ && !r.peer_identity.empty()) {
              live.RequestDirectArming(r.call_id);
              bridge_->ScheduleStartMediaAsAnswerer(r.call_id, r.peer_identity);
            }
          }
        },
        report);
  }};
};

// Dogfood 2026-09-24: answerer showed "Punched" while its inbound leg rode a relay carrier.
TEST_F(CallDirectPathTest, PathKindFollowsBoundLinkNotReachLoop) {
  BuildBridge("call:path-kind");
  transport_->active = true;
  transport_->link_kind = LiveLinkKind::Relayed;
  EXPECT_EQ(bridge_->MediaPathKind(), "circuit");

  transport_->link_kind = LiveLinkKind::Direct;
  EXPECT_NE(bridge_->MediaPathKind(), "circuit");

  transport_->active = false;
  transport_->link_kind = LiveLinkKind::Relayed;
  EXPECT_NE(bridge_->MediaPathKind(), "circuit") << "stale bound kind must not label an idle transport";
}

// An inbound hello arrives on the transport's IO hop with the dialer's mesh PeerId. Nothing is
// decided there: the calls owner answers (key + callbacks) and maps the PeerId to the roster
// identity — bridge state is never written off the owner.
TEST_F(CallDirectPathTest, InboundHelloBindsPeerIdentityOnCallsOwner) {
  const std::string call_id = "call:inbound-bind";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));
  // MediaPathKind reports "circuit" once the bound identity has a circuit hop — observable binding.
  dial_->circuit_hops["account:peer"] = true;
  ASSERT_TRUE(transport_->inbound.Installed());
  EXPECT_NE(bridge_->MediaPathKind(), "circuit");

  LivePairConnectParams params;
  params.session_id = call_id;
  params.media_epoch = 1;
  params.peer_key = "12D3KooWInboundDialer";
  auto answer = transport_->inbound.Deliver(params);
  ASSERT_TRUE(answer);
  EXPECT_FALSE(test::InboundHelloFake::Answered(answer)) << "answered on the calls owner, not the IO hop";
  EXPECT_NE(bridge_->MediaPathKind(), "circuit") << "binding waits for the calls owner";
  AppRuntime::RunUIAndOwnerTasks();
  ASSERT_TRUE(test::InboundHelloFake::Answered(answer));
  params = answer->params;
  LivePairCallbacks cbs = answer->cbs;

  EXPECT_EQ(params.media_key, TestMediaKey()) << "accepted with the stored epoch key";
  EXPECT_EQ(params.peer_key, "12D3KooWInboundDialer") << "bridge no longer rewrites the transport's peer";
  EXPECT_TRUE(cbs.on_connected);
  EXPECT_TRUE(cbs.on_media);
  EXPECT_TRUE(cbs.on_failed);
  EXPECT_EQ(bridge_->MediaPathKind(), "circuit") << "PeerId mapped to account:peer on the calls owner";
}

// 1:1 media is read on the transport's I/O, so the stream must be bound by the time the hello is
// answered — the bundle's first frame must never see the previous call's stream.
TEST_F(CallDirectPathTest, InboundHelloIsBoundWhenAnswered) {
  const std::string call_id = "call:inbound-bound-at-answer";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));
  dial_->circuit_hops["account:peer"] = true; // "circuit" once the hello's peer is bound
  LivePairConnectParams params;
  params.session_id = call_id;
  params.media_epoch = 1;
  params.peer_key = "12D3KooWInboundDialer";
  std::string kind_at_answer;
  ASSERT_TRUE(transport_->inbound.DeliverThen(
      params, [&](LivePairConnectParams, LivePairCallbacks) { kind_at_answer = bridge_->MediaPathKind(); }));
  AppRuntime::RunUIAndOwnerTasks();
  EXPECT_EQ(kind_at_answer, "circuit") << "bound only after the hello was answered";
}

TEST_F(CallDirectPathTest, InboundHelloWithoutSessionIsRejected) {
  LivePairConnectParams params;
  params.session_id = "call:no-such-session";
  params.media_epoch = 1;
  params.peer_key = "12D3KooWInboundDialer";
  LivePairCallbacks cbs;
  ASSERT_TRUE(transport_->inbound.DeliverAndWait(params, cbs)) << "answered (NACK)";
  EXPECT_TRUE(params.media_key.empty());
  EXPECT_FALSE(cbs.on_connected);
}

// k2: relay reservations are a 15 s lease — renew while the media session lives, stop on Stop.
TEST_F(CallDirectPathTest, ReservationRenewedWhileSessionLiveStopsOnStop) {
  const std::string call_id = "call:answerer-renew";
  SeedActiveCall(call_id);
  std::atomic<int> reserves{0};
  bridge_->SetSeedReserve([&] { reserves.fetch_add(1); });
  bridge_->SetReserveRenewIntervalMsForTest(30);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));
  Answered(call_id);
  host_->live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");
  OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsAnswerer(call_id, "account:peer"); });
  AppRuntime::RunUIAndOwnerTasks();
  ASSERT_GE(reserves.load(), 1) << "BeginSession parks once";

  const auto pump_for = [](std::chrono::milliseconds span) {
    const auto until = std::chrono::steady_clock::now() + span;
    while (std::chrono::steady_clock::now() < until) {
      AppRuntime::RunUIAndOwnerTasks();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  };
  // Wait for renewals rather than counting them in a fixed window: coordinator timers are
  // coarse on loaded CI runners (macOS saw the first 30 ms renewal after ~80 ms).
  const auto renew_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (reserves.load() < 3 && std::chrono::steady_clock::now() < renew_deadline) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT_GE(reserves.load(), 3) << "lease renewed while live";

  OnCallsOwner([&] { return bridge_->StopMeshMedia(call_id); });
  pump_for(std::chrono::milliseconds(50));
  const int after_stop = reserves.load();
  pump_for(std::chrono::milliseconds(200));
  EXPECT_EQ(reserves.load(), after_stop) << "no renewals after StopMeshMedia";
}

TEST_F(CallDirectPathTest, KeyReadyScheduleStartActivatesMedia) {
  // Product glue: ScheduleStartMediaAsAnswerer (Kick / Accept) → BeginSession StartDuplex when key present.
  const std::string call_id = "call:answerer-key";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));

  Answered(call_id);
  host_->live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");
  ASSERT_TRUE(host_->live.AllowsDirectPath());

  OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsAnswerer(call_id, "account:peer"); });
  AppRuntime::RunUIAndOwnerTasks();

  EXPECT_TRUE(host_->live.MediaAttempted(call_id));
  EXPECT_TRUE(media_->IsActive());
  EXPECT_EQ(media_->ActiveSessionId(), call_id);
  EXPECT_NE(host_->live.Phase(), CallPhase::MediaPending);
}

TEST_F(CallDirectPathTest, MissingKeyDefersMediaPending) {
  const std::string call_id = "call:answerer-nokey";
  SeedActiveCall(call_id);

  Answered(call_id);
  host_->live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");

  OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsAnswerer(call_id, "account:peer"); });
  AppRuntime::RunUIAndOwnerTasks();

  EXPECT_TRUE(host_->live.MediaAttempted(call_id));
  EXPECT_FALSE(media_->IsActive());
  EXPECT_EQ(host_->live.Phase(), CallPhase::MediaPending);
  // Inbox poll is PostWorkerBackground — assert defer contract here; sync may land after RunUITasks.
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

TEST_F(CallDirectPathTest, MissingKeyWaitExhaustionConnectFailed) {
  // CALLS / CURRENT_STATE: deferred MediaKey exhaustion → ConnectFailed (not stuck MediaPending).
  const std::string call_id = "call:answerer-key-timeout";
  SeedActiveCall(call_id);

  Answered(call_id);
  host_->live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");
  bridge_->SetMediaKeyInboxPollRoundsForTest(0);

  OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsAnswerer(call_id, "account:peer"); });
  AppRuntime::RunUIAndOwnerTasks();
  // Deferred first (MediaPending). With 0 poll rounds the exhaustion can land in the same drain,
  // so the call may already be past it — the end state below is the oracle.
  EXPECT_TRUE(host_->live.Phase() == CallPhase::MediaPending || host_->live.Phase() == CallPhase::ConnectFailed)
      << "got phase=" << CallPhaseName(host_->live.Phase());

  for (int i = 0; i < 500; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    if (host_->live.Phase() == CallPhase::ConnectFailed) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_EQ(host_->live.Phase(), CallPhase::ConnectFailed) << "got phase=" << CallPhaseName(host_->live.Phase());
  EXPECT_TRUE(bridge_->IsMeshConnectFailed());
  EXPECT_FALSE(host_->last_error.empty());
  EXPECT_EQ(host_->last_error_user, host_->last_error) << "calls' own sentence: the notice shows it as is";
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

TEST_F(CallDirectPathTest, HopLiveStatusDoesNotStartDirectDuplex) {
  const std::string call_id = "call:hop-blocks-direct";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));

  Answered(call_id);
  host_->live.NoteMediaConnected(call_id);
  host_->live.SetMediaStatus(call_id, CallMediaStatus::HopLive, "test");
  ASSERT_FALSE(host_->live.AllowsDirectPath());
  ASSERT_TRUE(host_->live.AllowsHopPath());

  OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsAnswerer(call_id, "account:peer"); });
  AppRuntime::RunUIAndOwnerTasks();

  // InCall + HopLive: ScheduleStart must not re-arm Direct or StartDuplex.
  EXPECT_FALSE(media_->IsActive());
  EXPECT_EQ(host_->live.Status(), CallMediaStatus::HopLive);
}

TEST_F(CallDirectPathTest, OffererScheduleStartActivatesMedia) {
  const std::string call_id = "call:offerer-key";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));

  Placed(call_id);
  host_->live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");
  ASSERT_TRUE(host_->live.AllowsDirectPath());

  OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsOfferer(call_id, "account:peer"); });
  AppRuntime::RunUIAndOwnerTasks();

  EXPECT_TRUE(host_->live.MediaAttempted(call_id));
  EXPECT_TRUE(media_->IsActive());
  EXPECT_EQ(media_->ActiveSessionId(), call_id);
  // Offerer Connect waits inbound grace before ConnectAsync — do not assert dial yet.
}

TEST_F(CallDirectPathTest, DeferredKeyThenOnMediaKeyReadyActivatesMedia) {
  const std::string call_id = "call:deferred-key";
  SeedActiveCall(call_id);

  Answered(call_id);
  host_->live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");

  OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsAnswerer(call_id, "account:peer"); });
  AppRuntime::RunUIAndOwnerTasks();
  EXPECT_EQ(host_->live.Phase(), CallPhase::MediaPending);
  EXPECT_FALSE(media_->IsActive());

  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));
  OnCallsOwner([&] { return bridge_->OnMediaKeyReady(call_id); });
  AppRuntime::RunUIAndOwnerTasks();

  EXPECT_TRUE(media_->IsActive());
  EXPECT_EQ(media_->ActiveSessionId(), call_id);
  EXPECT_NE(host_->live.Phase(), CallPhase::MediaPending);
}

TEST_F(CallDirectPathTest, ReleaseDirectTransportDetachesWithoutStoppingEngine) {
  const std::string call_id = "call:release-direct";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));

  Answered(call_id);
  host_->live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");
  OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsAnswerer(call_id, "account:peer"); });
  AppRuntime::RunUIAndOwnerTasks();
  ASSERT_TRUE(media_->IsActive());

  const int detaches_before = transport_->detach_calls;
  OnCallsOwner([&] { bridge_->ReleaseDirectTransport(); });

  EXPECT_GT(transport_->detach_calls, detaches_before);
  EXPECT_TRUE(media_->IsActive()) << "SoftMigrate ReleaseDirect must keep engine capture";
  EXPECT_EQ(media_->ActiveSessionId(), call_id);
}

// Dogfood 2026-09-24: the answerer's only link to the caller was the relay carrier; the reach
// loop still logged path=punched / direct before any media was bound.
TEST_F(CallDirectPathTest, CarrierOnlyLinkIsNotLabelledDirect) {
  const std::string call_id = "call:carrier-only-label";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));

  dial_->connected["account:peer"] = true;
  dial_->carrier_only.insert("account:peer");

  Answered(call_id);
  host_->live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");
  OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsAnswerer(call_id, "account:peer"); });

  for (int i = 0; i < 200; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    if (transport_->connect_async_calls > 0 || host_->live.Phase() == CallPhase::ConnectFailed) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }

  ASSERT_GT(transport_->connect_async_calls, 0) << "err=" << host_->last_error;
  EXPECT_EQ(bridge_->MediaPathKind(), "circuit");
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

TEST_F(CallDirectPathTest, DialableDialBackoffDoesNotHammerEnsureUsesCircuit) {
  // Dogfood two-net answerer: peer dialable but EnsureAssociation → dial in backoff; circuit
  // still marks Connected. Must not hammer EnsureAssociation every poll; Connect must succeed.
  const std::string call_id = "call:dial-backoff-circuit";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));

  dial_->ensure_result = false;
  dial_->ensure_error = "amp link: dial in backoff";
  dial_->connected["account:peer"] = false;

  Answered(call_id);
  host_->live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");
  OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsAnswerer(call_id, "account:peer"); });

  for (int i = 0; i < 200; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    if (transport_->connect_async_calls > 0 || host_->live.Phase() == CallPhase::ConnectFailed ||
        host_->live.Phase() == CallPhase::InCall) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }

  EXPECT_GE(circuit_->call_media_ensure_calls, 1) << "circuit reach must run when ADP dial is in backoff";
  EXPECT_LE(dial_->ensure_association_calls, 2)
      << "must not hammer EnsureAssociation while dial in backoff (got " << dial_->ensure_association_calls << ")";
  EXPECT_GE(dial_->clear_backoff_calls, 1) << "Ensure miss must ClearDialBackoff for circuit pivot";
  // AbortInflightDial before ConnectAsync is OK; EnsureAssociation *miss callback* must not Abort
  // (dial already finished — double ScheduleDropLink AVs). Miss path only Clears backoff.
  EXPECT_NE(host_->live.Phase(), CallPhase::ConnectFailed)
      << "circuit Connected should prevent ConnectFailed; phase=" << CallPhaseName(host_->live.Phase())
      << " err=" << host_->last_error;
  EXPECT_GT(transport_->connect_async_calls, 0);
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

TEST_F(CallDirectPathTest, CircuitHopMissStopsMediaOnConnectFailed) {
  // Dogfood: Connect give-up must stop StartDuplex capture (no zombie TX) and Direct→Idle.
  const std::string call_id = "call:circuit-miss-stop";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));

  dial_->ensure_result = false;
  dial_->ensure_error = "amp link manager: dial timeout [link: amp link: dial timeout]";
  dial_->connected["account:peer"] = false;
  circuit_->call_media_result = false;
  circuit_->call_media_error = "circuit hop reach failed: relay !endpoint";
  // FakeCircuit must not mark connected on miss.
  circuit_->dial = nullptr;

  bridge_->SetDialWaitBudgetMsForTest(400);
  bridge_->SetAnswererAwaitHoldMsForTest(400); // H013: the answerer's own limit, shortened
  Answered(call_id);
  host_->live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");
  OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsAnswerer(call_id, "account:peer"); });
  AppRuntime::RunUIAndOwnerTasks();
  ASSERT_TRUE(media_->IsActive()) << "BeginSession starts engine before Ensure settles";

  for (int i = 0; i < 300; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    if (host_->live.Phase() == CallPhase::ConnectFailed && !media_->IsActive()) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }

  EXPECT_EQ(host_->live.Phase(), CallPhase::ConnectFailed) << "err=" << host_->last_error;
  EXPECT_TRUE(bridge_->IsMeshConnectFailed());
  EXPECT_FALSE(media_->IsActive()) << "ConnectFailed must StopMeshMedia (no zombie TX)";
  EXPECT_EQ(bridge_->DirectPlannerPhase(), LivePairPlannerPhase::Idle);
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

// H013: the answerer waits for the caller's circuit (here past the whole test), until the caller says
// it gave up: then it stops at once, as at its own limit — both screens leave "connecting" together.
TEST_F(CallDirectPathTest, TheCallersGiveUpEndsTheAnswerersWait) {
  const std::string call_id = "call:caller-gave-up";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));
  dial_->ensure_result = false;
  dial_->connected["account:peer"] = false;
  circuit_->call_media_result = false;
  circuit_->dial = nullptr;
  bridge_->SetDialWaitBudgetMsForTest(400); // the hold stays 60 s
  Answered(call_id);
  host_->live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");
  OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsAnswerer(call_id, "account:peer"); });
  for (int i = 0; i < 100; ++i) { // ~1 s: past the dial budget, still waiting
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_NE(host_->live.Phase(), CallPhase::ConnectFailed) << "still waiting for the caller";
  ASSERT_TRUE(bridge_->IsConnectWorkerInflight());

  OnCallsOwner([&] { bridge_->OnPeerGaveUpReaching("call:another"); });
  EXPECT_TRUE(bridge_->IsConnectWorkerInflight()) << "a give-up for another call is not ours";
  OnCallsOwner([&] { bridge_->OnPeerGaveUpReaching(call_id); });
  for (int i = 0; i < 100 && host_->live.Phase() != CallPhase::ConnectFailed; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_EQ(host_->live.Phase(), CallPhase::ConnectFailed);
  EXPECT_TRUE(bridge_->IsMeshConnectFailed());
  EXPECT_FALSE(media_->IsActive()) << "the wait's end stops media like any connect give-up";
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

// B44 (call-path-resilience k4): our attempts give up while the peer's own redial is mid-handshake.
// The failure waits a short grace; the peer's hello completing in it keeps the call instead of
// tearing down the path that just came back.
TEST_F(CallDirectPathTest, FailedAttemptsKeepTheCallWhenThePeersHelloCompletes) {
  const std::string call_id = "call:b44-recover";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));
  dial_->connected["account:peer"] = true;
  transport_->fail_first_n_connects = 100;
  transport_->half_open = true; // the peer's inbound hello is in progress the whole time

  Answered(call_id);
  host_->live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");
  OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsAnswerer(call_id, "account:peer"); });
  const auto pump_until = [&](const std::function<bool()>& done, int rounds) {
    for (int i = 0; i < rounds && !done(); ++i) {
      AppRuntime::RunUIAndOwnerTasks();
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return done();
  };
  ASSERT_TRUE(
      pump_until([&] { return !bridge_->IsConnectWorkerInflight() && transport_->connect_async_calls >= 5; }, 1500))
      << "attempts=" << transport_->connect_async_calls;
  EXPECT_NE(host_->live.Phase(), CallPhase::ConnectFailed) << "failure held for the in-progress hello";

  transport_->half_open = false;
  transport_->active = true; // the peer's hello completed: direct media is up
  pump_until([&] { return bridge_->DirectPlannerPhase() == LivePairPlannerPhase::Live; }, 600);
  EXPECT_NE(host_->live.Phase(), CallPhase::ConnectFailed);
  EXPECT_FALSE(bridge_->IsMeshConnectFailed());
  EXPECT_TRUE(media_->IsActive()) << "the recovered path keeps the call's media";
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

// k3: an offerer Live on a relayed path keeps punching for a direct link (retrying a miss); once
// the transport reports the call moved to a direct path, the attempts stop.
// Hard-lab flip: after a path move the transport's peer_key is that link's dial key — a local
// alias (amp:burst:…). Reach / circuit / upgrade must target the peer's authenticated PeerId.
TEST_F(CallDirectPathTest, PathWorkTargetsThePeersPeerIdNotALinkAlias) {
  const std::string call_id = "call:alias";
  const std::string mesh_peer = "12D3KooWAliasTarget";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));
  transport_->link_kind = LiveLinkKind::Relayed;
  bridge_->SetDirectUpgradeDelayMsForTest(20);

  Placed(call_id);
  host_->live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");
  OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsOfferer(call_id, "account:peer"); });
  for (int i = 0; i < 100 && transport_->connect_async_calls == 0; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  transport_->active_params.peer_key = "amp:burst:0:12D3KooWAlia"; // the link the call moved onto
  transport_->remote_peer_id = mesh_peer;
  for (int i = 0; i < 400 && circuit_->upgrade_calls.load() < 1; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_GE(circuit_->upgrade_calls.load(), 1);
  EXPECT_EQ(circuit_->LastUpgradePeer(), mesh_peer) << "not the link's dial alias";
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

TEST_F(CallDirectPathTest, RelayedOffererPunchesForADirectPathUntilItMoves) {
  const std::string call_id = "call:upgrade";
  const std::string mesh_peer = "12D3KooWUpgradeTarget";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));
  host_->account_to_peer["account:peer"] = mesh_peer;
  transport_->link_kind = LiveLinkKind::Relayed;
  bridge_->SetDirectUpgradeDelayMsForTest(20);

  Placed(call_id);
  host_->live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");
  OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsOfferer(call_id, "account:peer"); });
  for (int i = 0; i < 400 && circuit_->upgrade_calls.load() < 2; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_GE(circuit_->upgrade_calls.load(), 2) << "a miss is retried";
  EXPECT_EQ(circuit_->LastUpgradePeer(), mesh_peer) << "punch targets the mesh PeerId, not account:";

  // The transport moved the call onto a direct path: no more attempts.
  transport_->link_kind = LiveLinkKind::Direct;
  ASSERT_TRUE(transport_->last_callbacks.on_path_changed);
  transport_->last_callbacks.on_path_changed(LiveLinkKind::Direct);
  AppRuntime::RunUIAndOwnerTasks();
  const int calls = circuit_->upgrade_calls.load();
  for (int i = 0; i < 20; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_EQ(circuit_->upgrade_calls.load(), calls);
  EXPECT_EQ(bridge_->MediaPathKind(), "punched") << "the label follows the path the call moved to";
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

// k3-4: a TX-only call keeps running while a circuit is built under it, then moves onto it — no
// Detach, no new session (the audio seq keeps counting), and it is connected again afterwards.
TEST_F(CallDirectPathTest, TxOnlyCallMovesOntoACircuitWithoutRestarting) {
  const std::string call_id = "call:tx-only";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));
  host_->account_to_peer["account:peer"] = "12D3KooWTxOnlyPeer";
  transport_->link_kind = LiveLinkKind::Direct;
  Placed(call_id);
  host_->live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");
  OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsOfferer(call_id, "account:peer"); });
  for (int i = 0; i < 400 && transport_->connect_async_calls == 0; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  AppRuntime::RunUIAndOwnerTasks();
  ASSERT_EQ(transport_->connect_async_calls, 1);
  const int detaches = transport_->detach_calls;
  const int ensures = circuit_->call_media_ensure_calls.load();

  CallsOwner().RunAndWait([&] { bridge_->EscalateTxOnlyForTest(call_id); });
  for (int i = 0; i < 400 && transport_->migrate_calls.load() == 0; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  AppRuntime::RunUIAndOwnerTasks();
  (void)ensures; // reach settles on the circuit hop this fixture's first connect left, or builds one
  EXPECT_EQ(transport_->migrate_calls.load(), 1);
  EXPECT_EQ(transport_->detach_calls, detaches) << "the running call is not torn down";
  EXPECT_EQ(transport_->connect_async_calls, 1) << "no new session";
  EXPECT_EQ(bridge_->MediaPathKind(), "circuit");
  EXPECT_TRUE(media_->IsActive());
  EXPECT_EQ(host_->live.Status(), CallMediaStatus::DirectLive) << "connected again on the circuit";
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

// k3-4 fallback: a TX-only call that cannot move (the peer refused) restarts via the circuit as before.
TEST_F(CallDirectPathTest, TxOnlyCallThatCannotMoveRestartsViaCircuit) {
  const std::string call_id = "call:tx-only-fallback";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));
  host_->account_to_peer["account:peer"] = "12D3KooWTxOnlyPeer";
  transport_->link_kind = LiveLinkKind::Direct;
  transport_->migrate_ok = false;
  Placed(call_id);
  host_->live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");
  OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsOfferer(call_id, "account:peer"); });
  for (int i = 0; i < 400 && transport_->connect_async_calls == 0; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  AppRuntime::RunUIAndOwnerTasks();
  const int detaches = transport_->detach_calls;

  CallsOwner().RunAndWait([&] { bridge_->EscalateTxOnlyForTest(call_id); });
  for (int i = 0; i < 400 && transport_->connect_async_calls < 2; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_EQ(transport_->migrate_calls.load(), 1);
  EXPECT_GT(transport_->detach_calls, detaches) << "break-before-make fallback";
  EXPECT_GE(transport_->connect_async_calls, 2) << "a new session via the circuit";
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

// k4: the transport lost the call's last path. The call is Reconnecting (not failed); the offerer
// reaches the peer again and moves the call onto that link — retrying a failed move — and the call
// is connected again.
TEST_F(CallDirectPathTest, LostPathReconnectsOntoTheReachedLink) {
  const std::string call_id = "call:reconnect";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));
  host_->account_to_peer["account:peer"] = "12D3KooWReconnectPeer";
  transport_->link_kind = LiveLinkKind::Direct;
  transport_->fail_first_n_migrates = 1;
  bridge_->SetReanchorRetryMsForTest(20);
  Placed(call_id);
  host_->live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");
  OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsOfferer(call_id, "account:peer"); });
  for (int i = 0; i < 400 && transport_->connect_async_calls == 0; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  AppRuntime::RunUIAndOwnerTasks();
  ASSERT_EQ(host_->live.Status(), CallMediaStatus::DirectLive);
  const int detaches = transport_->detach_calls;

  ASSERT_TRUE(transport_->last_callbacks.on_path_lost);
  transport_->last_callbacks.on_path_lost();
  bool saw_reconnecting = false;
  for (int i = 0; i < 400 && transport_->migrate_calls.load() < 2; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    saw_reconnecting |= host_->live.Status() == CallMediaStatus::Reconnecting;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  AppRuntime::RunUIAndOwnerTasks();
  EXPECT_TRUE(saw_reconnecting) << "the call shows Reconnecting, not failed";
  EXPECT_EQ(transport_->migrate_calls.load(), 2) << "a failed move is retried";
  EXPECT_EQ(host_->live.Status(), CallMediaStatus::DirectLive) << "connected again";
  EXPECT_EQ(host_->live.Phase(), CallPhase::InCall);
  EXPECT_EQ(transport_->detach_calls, detaches) << "the call was never torn down";
  EXPECT_TRUE(media_->IsActive());
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

// K014: a connected call's stream that goes with no word from its leg is a dropped call — within
// seconds, not left InCall with no media until the 75 s connect budget, and never a connect failure:
// the screen reads the kind (no "couldn't connect"), and the peer is not told we gave up reaching it.
TEST_F(CallDirectPathTest, AConnectedStreamThatGoesIsADroppedCallNeverAConnectTimeout) {
  const std::string call_id = "call:dropped";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));
  ASSERT_NO_FATAL_FAILURE(ConnectOfferer(call_id));

  transport_->active = false; // the leg went; no report reached the path
  for (int i = 0; i < 600 && host_->live.Status() != CallMediaStatus::Failed; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_EQ(host_->live.Status(), CallMediaStatus::Failed) << "surfaced within seconds";
  EXPECT_EQ(host_->last_error_kind, CallMediaErrorKind::Dropped) << host_->last_error;
  EXPECT_EQ(host_->dropped_reports, 1);
  EXPECT_EQ(host_->connect_failed_reports, 0);
  EXPECT_EQ(host_->gave_up_reports, 0) << "the offerer reached the peer; it did not give up reaching it";
  EXPECT_FALSE(bridge_->IsMeshConnectFailed()) << "no \"couldn't connect\" on the screen";
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

// live-sessions S2: the 1:1 path's waits count on its owner's clock. On a manual clock, a connected stream that went
// is a dropped call exactly kPairStreamGoneGraceMs after the health check first saw it gone, not a tick before.
TEST_F(CallDirectPathTest, AGoneStreamDropsTheCallAtItsGraceOnThePathsClock) {
  UseManualClock();
  const std::string call_id = "call:dropped-on-clock";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));
  ASSERT_NO_FATAL_FAILURE(ConnectOfferer(call_id));

  transport_->active = false; // the leg went; no report reached the path
  HealthTick();               // first seen gone
  manual_clock_.Advance(kPairStreamGoneGraceMs - 1);
  HealthTick();
  EXPECT_EQ(host_->dropped_reports, 0) << "1 ms short of the grace";
  EXPECT_NE(host_->live.Status(), CallMediaStatus::Failed);

  manual_clock_.Advance(1);
  HealthTick();
  EXPECT_EQ(host_->dropped_reports, 1);
  EXPECT_EQ(host_->last_error_kind, CallMediaErrorKind::Dropped) << host_->last_error;
  EXPECT_EQ(host_->connect_failed_reports, 0);
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

// K014: the leg's own report of a connected call's end (LiveTransportErr::Dropped) is read by its code: a
// dropped call, never the connect-failed path — whatever its message says.
TEST_F(CallDirectPathTest, TheLegsDroppedCodeIsADroppedCallNotAConnectFailure) {
  const std::string call_id = "call:dropped-code";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));
  ASSERT_NO_FATAL_FAILURE(ConnectOfferer(call_id));

  ASSERT_TRUE(transport_->last_callbacks.on_failed);
  transport_->active = false;
  transport_->last_callbacks.on_failed(LiveTransportFailure::Of(LiveTransportErr::Dropped, "anything at all"));
  for (int i = 0; i < 100 && host_->live.Status() != CallMediaStatus::Failed; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_EQ(host_->live.Status(), CallMediaStatus::Failed);
  EXPECT_EQ(host_->last_error_kind, CallMediaErrorKind::Dropped);
  EXPECT_EQ(host_->dropped_reports, 1);
  EXPECT_EQ(host_->connect_failed_reports, 0);
  EXPECT_EQ(host_->gave_up_reports, 0);
  EXPECT_FALSE(bridge_->IsMeshConnectFailed());
  EXPECT_FALSE(media_->IsActive()) << "the dropped call's media stopped";
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

// K014: the peer's bye is no failure: the stream it closed is not judged — no "dropped", no
// Reconnecting — and the path reports the peer's end up (its call_leave closes the call).
TEST_F(CallDirectPathTest, ThePeersByeIsNotAFailure) {
  const std::string call_id = "call:bye";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));
  ASSERT_NO_FATAL_FAILURE(ConnectOfferer(call_id));

  ASSERT_TRUE(transport_->last_callbacks.on_remote_ended);
  transport_->active = false; // the leg is gone with the bye
  transport_->last_callbacks.on_remote_ended();
  bool looked_failed = false;
  // Past the health grace (kPairStreamGoneGraceMs) and a few ticks.
  for (int i = 0; i < 350; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    looked_failed |=
        host_->live.Status() == CallMediaStatus::Failed || host_->live.Status() == CallMediaStatus::Reconnecting;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_EQ(host_->peer_ended_reports, 1);
  EXPECT_FALSE(looked_failed);
  EXPECT_TRUE(host_->last_error.empty()) << host_->last_error;
  EXPECT_EQ(transport_->migrate_calls.load(), 0) << "nothing to reconnect";
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

// K014: the re-anchor of a call that lost its path reaches the peer the way its first connect did:
// the answerer's advertised relays first (H013), and a relay-only pair only over a relay.
TEST_F(CallDirectPathTest, AReanchorReachesThePeerTheWayTheFirstConnectDid) {
  const std::string call_id = "call:reanchor-policy";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));
  host_->account_to_peer["account:peer"] = "12D3KooWReanchorPolicy";
  transport_->link_kind = LiveLinkKind::Relayed;
  transport_->fail_first_n_migrates = 1; // two re-anchors: both carry the policy
  bridge_->SetReanchorRetryMsForTest(20);
  bridge_->SetAdvertisedRelaysProvider([](const std::string&) { return std::vector<std::string>{"12D3KooWRelayA"}; });
  ASSERT_NO_FATAL_FAILURE(ConnectOfferer(call_id));

  circuit_->ClearReachLog();
  dial_->connected["12D3KooWReanchorPolicy"] = false; // the lost path's link went with it
  dial_->circuit_hops["12D3KooWReanchorPolicy"] = false;
  ASSERT_TRUE(transport_->last_callbacks.on_path_lost);
  transport_->last_callbacks.on_path_lost();
  for (int i = 0; i < 400 && transport_->migrate_calls.load() < 2; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_GE(transport_->migrate_calls.load(), 2);
  const auto via = circuit_->ViaAdvertised();
  ASSERT_FALSE(via.empty()) << "the re-anchor reached over the circuit";
  for (const auto& relays : via) {
    EXPECT_EQ(relays, std::vector<std::string>{"12D3KooWRelayA"}) << "the answerer's relays first";
  }
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

// K015: an anchor pair's re-anchor races the circuit beside its dial, as its first connect did — the
// call is silent until it lands.
TEST_F(CallDirectPathTest, AnAnchorPairsReanchorRacesTheCircuit) {
  const std::string call_id = "call:reanchor-race";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));
  host_->account_to_peer["account:peer"] = "12D3KooWReanchorRace";
  transport_->link_kind = LiveLinkKind::Relayed;
  bridge_->SetReanchorRetryMsForTest(20);
  live_policy_.path_policy = [](const std::string&) {
    return DecideCallPathPolicy(MobilityClass::Mobile, MobilityClass::Mobile);
  };
  ASSERT_NO_FATAL_FAILURE(ConnectOfferer(call_id));

  circuit_->ClearReachLog();
  circuit_->circuit_only_calls = 0;
  dial_->endpoints["12D3KooWReanchorRace"] = "/ip4/203.0.113.10/udp/4001/adp/2/p2p/12D3KooWReanchorRace";
  dial_->hang_dial = true; // the lost path's peer does not answer a direct dial
  dial_->connected["12D3KooWReanchorRace"] = false;
  dial_->circuit_hops["12D3KooWReanchorRace"] = false;
  ASSERT_TRUE(transport_->last_callbacks.on_path_lost);
  transport_->last_callbacks.on_path_lost();
  for (int i = 0; i < 400 && transport_->migrate_calls.load() < 1; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_GE(transport_->migrate_calls.load(), 1);
  EXPECT_GE(circuit_->circuit_only_calls.load(), 1) << "the circuit beside the dial, not after its budget";
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

TEST_F(CallDirectPathTest, ARelayOnlyCallReanchorsOnlyOverARelay) {
  const std::string call_id = "call:reanchor-relay-only";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));
  host_->account_to_peer["account:peer"] = "12D3KooWReanchorRelayOnly";
  transport_->link_kind = LiveLinkKind::Relayed;
  bridge_->SetReanchorRetryMsForTest(20);
  live_policy_.path_policy = [](const std::string&) { return RelayOnlyPolicy(LivePathPolicy{}); };
  ASSERT_NO_FATAL_FAILURE(ConnectOfferer(call_id));

  circuit_->ClearReachLog();
  dial_->connected["12D3KooWReanchorRelayOnly"] = false;
  dial_->circuit_hops["12D3KooWReanchorRelayOnly"] = false;
  ASSERT_TRUE(transport_->last_callbacks.on_path_lost);
  transport_->last_callbacks.on_path_lost();
  for (int i = 0; i < 400 && transport_->migrate_calls.load() < 1; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_GE(transport_->migrate_calls.load(), 1);
  EXPECT_GE(circuit_->relayed_calls.load(), 1) << "exclude_direct: the peer may not learn our address";
  EXPECT_TRUE(circuit_->ViaAdvertised().empty()) << "no direct / punch reach for a relay-only pair";
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

// k4: the peer is reached again on the very link the call's stream rides (the lost path was another
// one, e.g. a dual-dial duplicate): the migrate has nothing to move. The call is connected — not left
// Reconnecting, which refused a group call's hop (lab group_call_three).
TEST_F(CallDirectPathTest, AReconnectOntoTheLinkTheCallRidesIsConnected) {
  const std::string call_id = "call:reconnect-same-link";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));
  host_->account_to_peer["account:peer"] = "12D3KooWReconnectSameLink";
  transport_->link_kind = LiveLinkKind::Direct;
  bridge_->SetReanchorRetryMsForTest(20);
  Placed(call_id);
  host_->live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");
  OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsOfferer(call_id, "account:peer"); });
  for (int i = 0; i < 400 && transport_->connect_async_calls == 0; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  AppRuntime::RunUIAndOwnerTasks();
  ASSERT_EQ(host_->live.Status(), CallMediaStatus::DirectLive);

  transport_->already_on_link = true;
  ASSERT_TRUE(transport_->last_callbacks.on_path_lost);
  transport_->last_callbacks.on_path_lost();
  for (int i = 0; i < 400 && transport_->migrate_calls.load() == 0; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  for (int i = 0; i < 400 && host_->live.Status() != CallMediaStatus::DirectLive; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  for (int i = 0; i < 10; ++i) { // past a retry, were there one
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_EQ(host_->live.Status(), CallMediaStatus::DirectLive) << "connected, not left Reconnecting";
  EXPECT_EQ(transport_->migrate_calls.load(), 1) << "no retry loop on a link the call already rides";
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

// k5: a relayed call that used up its direct-upgrade attempts on one network starts them over when
// the device moves to another (the new NAT may be punchable).
TEST_F(CallDirectPathTest, NetworkChangeRestartsTheDirectUpgrade) {
  const std::string call_id = "call:upgrade-netchange";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));
  host_->account_to_peer["account:peer"] = "12D3KooWUpgradeNetChange";
  transport_->link_kind = LiveLinkKind::Relayed;
  bridge_->SetDirectUpgradeDelayMsForTest(20);
  Placed(call_id);
  host_->live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");
  OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsOfferer(call_id, "account:peer"); });
  for (int i = 0; i < 400 && circuit_->upgrade_calls.load() < 3; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_EQ(circuit_->upgrade_calls.load(), 3);
  for (int i = 0; i < 20; ++i) { // the schedule is used up: no fourth attempt
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_EQ(circuit_->upgrade_calls.load(), 3);

  CallsOwner().RunAndWait([&] { bridge_->OnLocalNetworkChanged(); });
  for (int i = 0; i < 400 && circuit_->upgrade_calls.load() < 4; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_GE(circuit_->upgrade_calls.load(), 4) << "punching again on the new network";
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

// k5: a reconnecting call waiting out its re-anchor backoff tries again as soon as the new
// network's links have settled.
TEST_F(CallDirectPathTest, NetworkChangeReanchorsAReconnectingCallAtOnce) {
  const std::string call_id = "call:reconnect-netchange";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));
  host_->account_to_peer["account:peer"] = "12D3KooWReconnectNetChange";
  transport_->link_kind = LiveLinkKind::Direct;
  transport_->fail_first_n_migrates = 1;
  bridge_->SetReanchorRetryMsForTest(60'000); // the retry would come far too late
  bridge_->SetNetworkSettleMsForTest(20);
  Placed(call_id);
  host_->live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");
  OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsOfferer(call_id, "account:peer"); });
  for (int i = 0; i < 400 && transport_->connect_async_calls == 0; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  AppRuntime::RunUIAndOwnerTasks();
  ASSERT_EQ(host_->live.Status(), CallMediaStatus::DirectLive);

  ASSERT_TRUE(transport_->last_callbacks.on_path_lost);
  transport_->last_callbacks.on_path_lost();
  for (int i = 0; i < 400 && transport_->migrate_calls.load() < 1; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_EQ(transport_->migrate_calls.load(), 1) << "the first re-anchor failed; the next is a minute away";
  ASSERT_EQ(host_->live.Status(), CallMediaStatus::Reconnecting);

  CallsOwner().RunAndWait([&] { bridge_->OnLocalNetworkChanged(); });
  for (int i = 0; i < 200 && host_->live.Status() != CallMediaStatus::DirectLive; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_EQ(transport_->migrate_calls.load(), 2);
  EXPECT_EQ(host_->live.Status(), CallMediaStatus::DirectLive) << "reconnected on the new network";
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

// k6: a pair with a mobile end anchors on the relay — a relayed offerer never punches for an
// upgrade; when the class flips back (both stationary), the upgrade punches start.
TEST_F(CallDirectPathTest, MobilePairStaysOnTheRelayUntilThePolicyAllowsAnUpgrade) {
  const std::string call_id = "call:mobile-anchor";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));
  host_->account_to_peer["account:peer"] = "12D3KooWMobileAnchor";
  transport_->link_kind = LiveLinkKind::Relayed;
  bridge_->SetDirectUpgradeDelayMsForTest(20);
  std::atomic<MobilityClass> remote{MobilityClass::Mobile};
  live_policy_.path_policy = [&](const std::string&) {
    return DecideCallPathPolicy(MobilityClass::Stationary, remote.load());
  };
  Placed(call_id);
  host_->live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");
  OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsOfferer(call_id, "account:peer"); });
  for (int i = 0; i < 40; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_EQ(bridge_->DirectPlannerPhase(), LivePairPlannerPhase::Live);
  EXPECT_EQ(circuit_->upgrade_calls.load(), 0) << "the relay is the anchor";
  EXPECT_FALSE(transport_->auto_migrate_to_direct.load())
      << "nor may the transport move the call onto a direct link that happens to be up";

  remote = MobilityClass::Stationary; // the peer's caps_update
  CallsOwner().RunAndWait([&] { bridge_->OnPathPolicyChanged(call_id); });
  for (int i = 0; i < 200 && circuit_->upgrade_calls.load() == 0; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_GE(circuit_->upgrade_calls.load(), 1) << "both stationary: punch for a direct path";
  EXPECT_TRUE(transport_->auto_migrate_to_direct.load());
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

// K015 (#577): the offerer of a pair whose relay is the anchor builds the circuit beside its direct
// dial — a dial that never answers no longer holds the call for the dial's 12 s budget.
TEST_F(CallDirectPathTest, AnAnchorPairsOffererRacesTheCircuitBesideItsDial) {
  const std::string call_id = "call:anchor-race";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));
  host_->account_to_peer["account:peer"] = "12D3KooWAnchorRace";
  dial_->endpoints["12D3KooWAnchorRace"] = "/ip4/203.0.113.7/udp/4001/adp/2/p2p/12D3KooWAnchorRace"; // public
  dial_->hang_dial = true;
  transport_->link_kind = LiveLinkKind::Relayed;
  live_policy_.path_policy = [](const std::string&) {
    return DecideCallPathPolicy(MobilityClass::Mobile, MobilityClass::Stationary);
  };
  Placed(call_id);
  host_->live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");
  OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsOfferer(call_id, "account:peer"); });
  for (int i = 0; i < 200 && transport_->connect_async_calls == 0; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_GE(dial_->ensure_association_calls, 1) << "the direct dial still runs";
  EXPECT_GE(circuit_->circuit_only_calls.load(), 1) << "the circuit started beside it";
  EXPECT_GT(transport_->connect_async_calls, 0) << "the call connected over the circuit, well inside the 12 s budget";
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

// K015: a pair that keeps a direct path dials first; the circuit waits for the dial's budget.
TEST_F(CallDirectPathTest, AStationaryPairsOffererDialsBeforeTheCircuit) {
  const std::string call_id = "call:stationary-no-race";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));
  host_->account_to_peer["account:peer"] = "12D3KooWStationaryDial";
  dial_->endpoints["12D3KooWStationaryDial"] = "/ip4/203.0.113.8/udp/4001/adp/2/p2p/12D3KooWStationaryDial";
  dial_->hang_dial = true;
  live_policy_.path_policy = [](const std::string&) {
    return DecideCallPathPolicy(MobilityClass::Stationary, MobilityClass::Stationary);
  };
  Placed(call_id);
  host_->live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");
  OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsOfferer(call_id, "account:peer"); });
  for (int i = 0; i < 50; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_GE(dial_->ensure_association_calls, 1);
  EXPECT_EQ(circuit_->circuit_only_calls.load(), 0) << "no circuit beside the dial";
  EXPECT_EQ(circuit_->call_media_ensure_calls.load(), 0) << "the circuit waits for the dial's budget";
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

// K015 with projects/privacy T1: a relay-only pair has no direct dial to race — only the relay.
TEST_F(CallDirectPathTest, ARelayOnlyPairsOffererNeverDials) {
  const std::string call_id = "call:relay-only-no-race";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));
  host_->account_to_peer["account:peer"] = "12D3KooWRelayOnlyStart";
  dial_->endpoints["12D3KooWRelayOnlyStart"] = "/ip4/203.0.113.9/udp/4001/adp/2/p2p/12D3KooWRelayOnlyStart";
  transport_->link_kind = LiveLinkKind::Relayed;
  live_policy_.path_policy = [](const std::string&) {
    return RelayOnlyPolicy(DecideCallPathPolicy(MobilityClass::Mobile, MobilityClass::Stationary));
  };
  Placed(call_id);
  host_->live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");
  OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsOfferer(call_id, "account:peer"); });
  for (int i = 0; i < 200 && transport_->connect_async_calls == 0; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_EQ(dial_->ensure_association_calls, 0) << "the peer may not learn our address";
  EXPECT_EQ(circuit_->circuit_only_calls.load(), 0) << "nothing to race";
  EXPECT_GE(circuit_->relayed_calls.load(), 1);
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

// k6: the answerer of a mobile pair waits for the offerer's circuit instead of punching.
TEST_F(CallDirectPathTest, MobilePairAnswererDoesNotPunch) {
  const std::string call_id = "call:mobile-await";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));
  host_->account_to_peer["account:peer"] = "12D3KooWMobileAwait";
  dial_->endpoints.clear();
  dial_->connected.clear();
  dial_->force_dialable.clear();
  live_policy_.path_policy = [](const std::string&) {
    return DecideCallPathPolicy(MobilityClass::Mobile, MobilityClass::Stationary);
  };
  Answered(call_id);
  host_->live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");
  OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsAnswerer(call_id, "account:peer"); });
  for (int i = 0; i < 100; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_EQ(circuit_->call_media_ensure_calls.load(), 0) << "no punch toward the peer";
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

// k6 (K003): an offerer Live on a direct path builds a circuit under the call and adds it as the
// relayed standby — retrying a refusal — then stops.
TEST_F(CallDirectPathTest, DirectCallGetsARelayedStandby) {
  const std::string call_id = "call:standby";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));
  host_->account_to_peer["account:peer"] = "12D3KooWStandbyPeer";
  transport_->link_kind = LiveLinkKind::Direct;
  transport_->active = true;      // the call is bound on a direct link
  transport_->standby_ok = false; // the first add is refused (the relay was full)
  bridge_->SetRelayStandbyDelayMsForTest(20);
  Placed(call_id);
  host_->live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");
  OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsOfferer(call_id, "account:peer"); });
  for (int i = 0; i < 400 && transport_->add_standby_calls.load() < 1; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_GE(transport_->add_standby_calls.load(), 1);
  transport_->standby_ok = true;
  for (int i = 0; i < 400 && transport_->standby_kind.load() != LiveLinkKind::Relayed; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_EQ(transport_->standby_kind.load(), LiveLinkKind::Relayed) << "retried after the refusal";
  EXPECT_GE(circuit_->call_media_ensure_calls.load(), 1) << "a circuit was built under the call";
  const int adds = transport_->add_standby_calls.load();
  for (int i = 0; i < 20; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_EQ(transport_->add_standby_calls.load(), adds) << "done once it is up";
  EXPECT_EQ(transport_->link_kind, LiveLinkKind::Direct) << "the call stayed on its path";
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

// Hard-lab FLIP race (2026-09-28): the call is bound on a direct (punched) link — the answerer's
// hello won — while the offerer's own reach loop settled over the circuit. The bound link is the
// path: the call must not be labelled "circuit" (which skipped the relay standby and ran a
// pointless direct upgrade), and it gets its relayed standby like any direct call.
TEST_F(CallDirectPathTest, DirectBoundCallReachedOverTheRelayStillGetsAStandby) {
  const std::string call_id = "call:bound-direct";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));
  host_->account_to_peer["account:peer"] = "12D3KooWBoundDirectPeer";
  transport_->link_kind = LiveLinkKind::Direct;
  transport_->active = true; // bound on a direct link
  // The standby fires after the reach loop settled over the circuit (the lab's order).
  bridge_->SetRelayStandbyDelayMsForTest(300);
  bridge_->SetDirectUpgradeDelayMsForTest(20);
  Placed(call_id);
  host_->live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");
  OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsOfferer(call_id, "account:peer"); });
  // Bound already: media starts on the existing stream (no ConnectAsync). Wait for exactly that —
  // a wait that never ends outlasts the TX-only grace on slow runners (macOS CI), which then moves
  // the call onto the circuit for a reason this test is not about.
  for (int i = 0; i < 400 && !media_->IsActive(); ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_TRUE(media_->IsActive());
  CallsOwner().RunAndWait([&] { bridge_->SetReachKindForTest(mesh::PeerLinkKind::Relayed); }); // reach loop: circuit
  for (int i = 0; i < 400 && transport_->add_standby_calls.load() < 1; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_NE(bridge_->MediaPathKind(), "circuit") << "a direct bound link is not a relayed path";
  EXPECT_GE(transport_->add_standby_calls.load(), 1) << "the direct call gets its relayed standby";
  EXPECT_EQ(circuit_->upgrade_calls.load(), 0) << "no direct upgrade for a call already on a direct link";
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

TEST_F(CallDirectPathTest, EnsureReachResolvesAccountToMeshPeerId) {
  // Hard-lab / dogfood: BeginSession peer is account:; circuit StartBridge needs Amp PeerId.
  const std::string call_id = "call:account-to-peerid";
  const std::string mesh_peer = "12D3KooWEnsurePeerIdTarget";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));

  host_->account_to_peer["account:peer"] = mesh_peer;
  dial_->endpoints.clear();
  dial_->connected.clear();
  dial_->force_dialable.clear();

  Answered(call_id);
  host_->live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");
  OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsAnswerer(call_id, "account:peer"); });

  for (int i = 0; i < 200; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    if (circuit_->call_media_ensure_calls > 0 || host_->live.Phase() == CallPhase::ConnectFailed ||
        transport_->connect_async_calls > 0) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }

  ASSERT_GE(circuit_->call_media_ensure_calls, 1);
  EXPECT_EQ(circuit_->LastPeer(), mesh_peer) << "TryEnsurePeerReachable must use MeshPeerId, not account:";
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

TEST_F(CallDirectPathTest, StaleConnectedLinkIsDroppedAndRedialed) {
  // B39: amp still reports the old link Connected after the peer changed network — the first
  // ConnectAsync hits a dead link ("transport failed"); the bridge must DropLink and redial
  // instead of reusing the same stale link on every attempt.
  const std::string call_id = "call:stale-link";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));

  dial_->connected["account:peer"] = true;
  // After DropLink resets connected=false, the redial's Ensure should fall back to circuit fast
  // (short budget) rather than loop the "ok but not connected" backoff.
  dial_->ensure_result = false;
  dial_->ensure_error = "amp link: dial in backoff";
  bridge_->SetDialWaitBudgetMsForTest(300);
  transport_->fail_first_n_connects = 1;

  Answered(call_id);
  host_->live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");
  ASSERT_TRUE(host_->live.AllowsDirectPath());

  OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsAnswerer(call_id, "account:peer"); });
  AppRuntime::RunUIAndOwnerTasks();

  for (int i = 0; i < 400; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    if (transport_->connect_async_calls >= 2) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }

  EXPECT_EQ(dial_->drop_link_calls, 1);
  EXPECT_EQ(dial_->last_drop_link_peer, "account:peer");
  EXPECT_EQ(transport_->connect_async_calls, 2);
  // Answerer + private Preferred skips EnsureAssociation and goes straight to circuit (existing
  // behavior) — the signal that attempt 2 actually redialed (rather than short-circuiting on the
  // stale "connected" link) is that Ensure ran the reachability path again.
  EXPECT_GE(circuit_->call_media_ensure_calls, 1)
      << "second attempt must redial via Ensure, not short-circuit on the stale link";
  EXPECT_TRUE(media_->IsActive());
  EXPECT_EQ(media_->ActiveSessionId(), call_id);
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

TEST_F(CallDirectPathTest, WatchdogFailsOnlyTheAttempt) {
  // B42: the per-attempt ConnectAsync watchdog must fail only the stuck attempt, not the whole
  // 5-attempt sequence — attempt 2 must still be dialed and allowed to succeed.
  const std::string call_id = "call:watchdog-attempt";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));

  dial_->ensure_result = false;
  dial_->ensure_error = "amp link: dial in backoff";
  dial_->connected["account:peer"] = false;
  bridge_->SetDialWaitBudgetMsForTest(300);
  bridge_->SetConnectAttemptTimeoutMsForTest(200);
  transport_->hang_first_n_connects = 1;

  Answered(call_id);
  host_->live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");
  ASSERT_TRUE(host_->live.AllowsDirectPath());

  OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsAnswerer(call_id, "account:peer"); });
  AppRuntime::RunUIAndOwnerTasks();

  // Watchdog margin (timeout + 1000ms) + 1500ms retry — allow generous wall-clock slack.
  for (int i = 0; i < 500; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    if (transport_->connect_async_calls >= 2) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }

  EXPECT_EQ(transport_->connect_async_calls, 2)
      << "watchdog must have failed only attempt 1; attempt 2 must still be dialed";
  EXPECT_TRUE(media_->IsActive());
  EXPECT_EQ(media_->ActiveSessionId(), call_id);
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

TEST_F(CallDirectPathTest, HalfOpenBundleIsNotAConnection) {
  // Hard lab CGNAT stack, delay 80 ms + 1 % loss: a failed attempt while a glare bundle sat in
  // hello was committed Live ("InCall", no media, no retry). Only MediaReady is connected.
  const std::string call_id = "call:half-open";
  SeedActiveCall(call_id);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 1, TestMediaKey()));
  dial_->ensure_result = false;
  dial_->ensure_error = "amp link: dial in backoff";
  dial_->connected["account:peer"] = false;
  bridge_->SetDialWaitBudgetMsForTest(300);
  bridge_->SetConnectAttemptTimeoutMsForTest(200);
  transport_->half_open = true;
  transport_->fail_first_n_connects = 1;

  Answered(call_id);
  host_->live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");
  OnCallsOwner([&] { return bridge_->ScheduleStartMediaAsAnswerer(call_id, "account:peer"); });
  AppRuntime::RunUIAndOwnerTasks();

  for (int i = 0; i < 500 && transport_->connect_async_calls < 2; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    if (transport_->connect_async_calls < 2) { // attempt 2 may legitimately connect
      EXPECT_NE(host_->live.Status(), CallMediaStatus::DirectLive) << "half-open bundle committed as Live";
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_EQ(transport_->connect_async_calls, 2) << "failed attempt must be retried, not taken as connected";
  OnCallsOwner([&] { bridge_->PrepareForTeardown(0); });
}

} // namespace
} // namespace pbr
