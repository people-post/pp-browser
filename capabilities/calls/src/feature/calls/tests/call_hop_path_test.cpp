#include "lib/calls/testing/InMemoryCallStores.h"
#include "feature/calls/CallHopPath.h"
#include "domain/transport/MonotonicNowClock.h"
#include "amp/L1/Clock.h"
#include "feature/calls/CallHopRelayDeps.h"
#include "feature/calls/CallLivePolicy.h"
#include "lib/live/LiveMediaClaim.h"
#include "feature/calls/LiveCallMedia.h"
#include "lib/calls/CallLifecycleTypes.h"
#include "feature/calls/tests/calls_loopback_outbox.h"

#include "lib/media/MediaEngine.h"
#include "lib/media/MediaEngineAdapter.h"
#include "lib/calls/CallMediaFrameContext.h"
#include "mesh/l4/shared/MediaFrame.h"
#include "mesh/types/MediaChannel.h"
#include "lib/calls/CallControlCodec.h"
#include "lib/calls/ICallSessionStore.h"
#include "lib/calls/ICallMediaKeyStore.h"
#include "core/crypto/CryptoConstants.h"
#include "lib/calls/CallHopAttachLogic.h"
#include "lib/calls/SoftMigrateLogic.h"
#include "lib/conversation/testing/InMemoryConversationStore.h"
#include "core/people/ContactsStore.h"
#include "common/runtime/AppRuntime.h"
#include "common/live/MediaSessionsOwner.h"
#include "common/SettledWait.h"
#include "common/Utilities.h"
#include "mesh/shared/AmpParkUntil.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <functional>
#include <map>
#include "feature/calls/tests/calls_on_owner.h"

#include <gtest/gtest.h>

#include <atomic>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>
#include "feature/calls/CallDirectPath.h"
#include "feature/calls/CallDirectPathQueries.h"
#include "feature/calls/tests/call_stack_compose_support.h"
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {
namespace {

/** The hop arming / progress ports as CallSessionManager binds them. */
CallHopArmingPorts TestHopArmingPorts(LiveCalls* live) {
  CallHopArmingPorts ports;
  ports.hop_ops_allowed = [live]() { return live->AllowsHopPath(); };
  ports.soft_migrate_may_arm = [live]() { return live->SoftMigrateMayArm(); };
  ports.media_cancel_gen = [live]() { return live->MediaCancelGen(); };
  ports.arming_debug_name = [live]() { return CallMediaStatusName(live->Status()); };
  return ports;
}

CallHopPathSeatPorts TestTopologySeatPorts(LiveMediaClaim* seat) {
  CallHopPathSeatPorts ports;
  if (!seat) {
    return ports;
  }
  ports.is_bound = [seat](const std::string& call_id) { return seat->IsBound(call_id); };
  ports.bound_call_id = [seat]() { return seat->BoundSessionId(); };
  ports.acquire = [seat](const std::string& call_id) { return seat->Acquire(call_id); };
  ports.allows_path_op = [seat](const LiveMediaClaim::Token& token) { return seat->AllowsPathOp(token); };
  ports.begin_attach = [seat](const std::string& call_id, const std::string& hop,
                              LiveMediaClaim::AttachTicket* ticket) { return seat->BeginAttach(call_id, hop, ticket); };
  ports.end_attach_if_matching = [seat](const std::string& call_id, const std::string& hop) {
    seat->EndAttachIfMatching(call_id, hop);
  };
  ports.has_attach_in_flight = [seat]() { return seat->HasAttachInFlight(); };
  ports.attaching_hop = [seat]() { return seat->AttachingRelayPeerId(); };
  ports.note_start = [seat](const std::string& call_id) { seat->NoteStart(call_id); };
  ports.cancel_attach_for_call = [seat](const std::string& call_id) { seat->CancelAttachForSession(call_id); };
  return ports;
}

class FakeTopologyHost final : public CallDirectPathQueries {
public:
  /** Every call the hop path drives is live here (the harness seeds store rows only). */
  LiveCalls live;
  LiveCallMedia call_media{live};
  /**
   * Each call's 1:1 path is a real one over a fake transport (live-sessions S5c: no driver fake): the hop's hand-off
   * dropping it is the transport's detach.
   */
  pp::core::test::FakeCallMediaTransport direct_transport;
  void BindDirectPaths(const ICallSessionReader& sessions, ICallMediaKeyStore& keys) {
    call_media.BindDirectPathFactory([this, &sessions, &keys](const std::string& call_id, uint64_t,
                                                              LiveSession& session,
                                                              std::shared_ptr<std::atomic<bool>> carries) {
      auto path = std::make_unique<CallDirectPath>(call_id, *this, sessions, keys, session, direct_transport,
                                                   mesh::PeerReachPorts{}, MonotonicNowClock::Process(),
                                                   MonotonicNowClock::Process());
      path->SetHopCarriesMediaFlag(std::move(carries));
      return path;
    });
  }
  // What a 1:1 path asks the device (CallDirectPathQueries).
  const LiveCall* LiveCallOf(const std::string& call_id) const override { return live.Find(call_id); }
  CallMedia* CallMediaOf(const std::string& call_id) override { return call_media.Find(call_id); }
  Roe<std::optional<std::string>> PeerIdentityForCall(const std::string&) const override {
    return std::optional<std::string>{};
  }
  Roe<std::optional<std::string>> RelayIdentityForMeshPeerId(const std::string&, const std::string&) const override {
    return std::optional<std::string>{};
  }
  Roe<std::optional<std::string>> MeshPeerIdForAccount(const std::string&) const override {
    return std::optional<std::string>{};
  }

  CallHopPath::HostPorts MakeHostPorts() {
    CallHopPath::HostPorts ports;
    ports.call_media = [this](const std::string& call_id) {
      if (!live.Find(call_id)) {
        live.AdmitPlaced(call_id, {});
      }
      CallMedia* media = call_media.Media(call_id);
      if (media) {
        (void)media->Direct(); // the harness's calls ran 1:1 first: the hop may release that path
      }
      return media;
    };
    ports.local_account_identity = [this]() -> Roe<std::string> {
      if (local_identity.empty()) {
        return Error("no local identity");
      }
      return local_identity;
    };
    ports.fan_out_joined = [this](const std::string& call_id, CallControlType type, const std::string& detail_json,
                                  const std::string& /*display*/, const std::string& /*skip_identity*/) -> Roe<void> {
      FanOut f;
      f.call_id = call_id;
      f.type = type;
      f.detail_json = detail_json;
      fanouts.push_back(std::move(f));
      return {};
    };
    ports.send_direct = [this](const std::string& peer_identity, CallControlType type, const std::string& detail_json,
                               const std::string& /*display*/) -> Roe<void> {
      Direct d;
      d.peer_identity = peer_identity;
      d.type = type;
      d.detail_json = detail_json;
      directs.push_back(std::move(d));
      return {};
    };
    return ports;
  }

  struct FanOut {
    std::string call_id;
    CallControlType type = CallControlType::CallEnded;
    std::string detail_json;
  };
  struct Direct {
    std::string peer_identity;
    CallControlType type = CallControlType::CallEnded;
    std::string detail_json;
  };

  std::string local_identity = "account:B";
  std::vector<std::string> leave_calls;
  std::vector<FanOut> fanouts;
  std::vector<Direct> directs;
  std::vector<std::string> media_attempted;
  std::string last_media_error;
  std::string media_activity;
  int ring_notifies = 0;
  int inbox_sync_requests = 0;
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

  std::optional<std::string> PreferredMultiaddr(const std::string& peer_key) const override {
    const auto it = endpoints.find(peer_key);
    if (it != endpoints.end()) {
      return it->second;
    }
    return std::nullopt;
  }

  void ClearDialBackoff(const std::string& /*peer_key*/) override {}
  void AbortInflightDial(const std::string& /*peer_key*/) override {}
  void ClearPeerCircuitHop(const std::string& /*peer_key*/) override {}

  std::unordered_map<std::string, std::string> endpoints;
  std::unordered_map<std::string, bool> force_dialable;
};

class FakeMediaRelayClient final : public mesh::IMediaRelayClient {
public:
  Roe<std::string> LocalPeerIdBase58() const override { return local_peer_id; }

  bool IsStarted() const override { return started; }

  mesh::MediaRelayRoe<mesh::MediaRelayQuote> RequestQuote(const std::string& hop_peer_key,
                                                          const mesh::MediaRelayQuoteRequest& request,
                                                          int /*timeout_ms*/) override {
    ++quote_calls;
    last_quote_hop = hop_peer_key;
    last_quote_call_id = request.session_id;
    last_quote = request;
    if (!quote_ok) {
      return mesh::MediaRelayFailure::Of(mesh::MediaRelayErr::Generic, quote_error);
    }
    mesh::MediaRelayQuote q;
    q.ok = true;
    q.quote_id = "quote-" + std::to_string(quote_calls);
    q.a_up_bps = 64000;
    q.rate = quote_rate;
    q.pricing_mode = quote_rate > 0 ? "paid" : "volunteer";
    return q;
  }

  mesh::MediaRelayRoe<mesh::MediaRelayAttachResult> AcceptAndAttach(
      const std::string& hop_peer_key, const std::string& /*quote_id*/, const std::string& call_id,
      const std::string& auth, std::function<void(mesh::MediaDataFrame)> /*on_frame*/, int /*timeout_ms*/) override {
    ++attach_calls;
    last_attach_hop = hop_peer_key;
    last_attach_session = call_id;
    last_attach_auth = auth;
    if (!attach_ok) {
      return mesh::MediaRelayFailure::Of(mesh::MediaRelayErr::Generic, attach_error);
    }
    if (before_accept_done) {
      before_accept_done();
    }
    attached_ = true;
    mesh::MediaRelayAttachResult r;
    r.ok = true;
    r.session_token = "tok";
    return r;
  }

  void StartClientFrameReader() override { ++reader_starts; }
  double PathPressure() const override { return path_pressure.load(); }
  /** What PathPressure reports (the hop's drop pressure, V032). */
  std::atomic<double> path_pressure{0.0};

  uint64_t AddClientTransportLostObserver(std::function<void(mesh::MediaRelayClientLoss)> observer) override {
    session_end_observers[next_observer_token] = std::move(observer);
    return next_observer_token++;
  }
  void RemoveClientTransportLostObserver(uint64_t token) override { session_end_observers.erase(token); }

  void FireSessionEnd(mesh::MediaRelayClientLoss loss = mesh::MediaRelayClientLoss::TransportLost) {
    for (const auto& [token, observer] : session_end_observers) {
      (void)token;
      observer(loss);
    }
  }

  mesh::MediaRelayRoe<mesh::MediaRelayAttachResult> AttachAsLocalHop(
      const std::string& /*call_id*/, std::function<void(mesh::MediaDataFrame)> on_frame) override {
    ++local_hop_calls;
    frames_to_us = std::move(on_frame);
    if (!local_hop_ok) {
      return mesh::MediaRelayFailure::Of(mesh::MediaRelayErr::Generic, local_hop_error);
    }
    attached_ = true;
    local_hop_attached_ = true;
    mesh::MediaRelayAttachResult r;
    r.ok = true;
    r.session_token = "local-tok";
    return r;
  }

  mesh::MediaRelayRoe<void> Subscribe(uint32_t stream_id, uint16_t channel_id) override {
    // Product relay Subscribe is thread-safe (coordinator mutex) and is called from the calls owner
    // and relay paths — the fake must be too (ASan double-free in the vector otherwise).
    std::lock_guard lock(subscribe_mu);
    subscribed_streams.push_back(stream_id);
    subscribed_channels.push_back(channel_id);
    return {};
  }
  mesh::MediaRelayRoe<void> Unsubscribe(uint32_t /*stream_id*/, uint16_t /*channel_id*/) override { return {}; }
  mesh::MediaRelayRoe<void> SendFrame(const mesh::MediaDataFrame& frame) override {
    std::lock_guard lock(sent_mu); // the engine's capture thread sends
    sent_frames.push_back(frame);
    return {};
  }
  /** The frames sent from `from` on (the engine's capture thread is still sending). */
  std::vector<mesh::MediaDataFrame> SentFrames(const size_t from = 0) {
    std::lock_guard lock(sent_mu);
    return {sent_frames.begin() + static_cast<std::ptrdiff_t>(std::min(from, sent_frames.size())), sent_frames.end()};
  }
  void Detach() override {
    attached_ = false;
    local_hop_attached_ = false;
    ++detach_calls;
  }
  bool IsAttached() const override { return attached_; }
  bool IsLocalHopAttached() const override { return local_hop_attached_; }

  std::string local_peer_id = "12D3KooWLocal";
  bool started = true;
  bool quote_ok = true;
  double quote_rate = 0.0;
  bool attach_ok = true;
  bool local_hop_ok = true;
  std::string quote_error = "media-relay stream open failed: protocol not supported";
  std::string attach_error = "attach failed";
  std::string local_hop_error = "local hop failed";
  int quote_calls = 0;
  int attach_calls = 0;
  int local_hop_calls = 0;
  int detach_calls = 0;
  int reader_starts = 0;
  std::string last_quote_hop;
  std::string last_quote_call_id;
  mesh::MediaRelayQuoteRequest last_quote;
  std::string last_attach_hop;
  std::string last_attach_session;
  std::string last_attach_auth;
  bool local_hop_attached_ = false;
  std::mutex subscribe_mu;
  std::vector<uint32_t> subscribed_streams;
  /** Where the local hop hands the frames it forwards to us (AttachAsLocalHop). */
  std::function<void(mesh::MediaDataFrame)> frames_to_us;
  std::vector<uint16_t> subscribed_channels;
  std::mutex sent_mu;
  std::vector<mesh::MediaDataFrame> sent_frames;
  std::map<uint64_t, std::function<void(mesh::MediaRelayClientLoss)>> session_end_observers;
  uint64_t next_observer_token = 1;
  std::function<void()> before_accept_done;

private:
  bool attached_ = false;
};

/** The rows' writer as the topology sees it (the session workflow in the product): writes the store. */
class StoreSessionNotes final : public ICallSessionNotes {
public:
  explicit StoreSessionNotes(const ICallSessionStore& sessions) : sessions_(sessions) {}
  void NoteCallHop(const std::string& call_id, const std::string& hop_peer_id) override {
    auto session = sessions_.LoadSession(call_id);
    if (session && session->has_value()) {
      (*session)->sfu_hint = hop_peer_id.empty() ? std::nullopt : std::optional<std::string>(hop_peer_id);
      (void)sessions_.UpsertSession(**session);
    }
  }
  void NotePlannedHop(const std::string& call_id, const CallPlannedHop& hop) override {
    auto session = sessions_.LoadSession(call_id);
    if (session && session->has_value()) {
      (*session)->planned_hop = hop;
      (void)sessions_.UpsertSession(**session);
    }
  }
  void NoteParticipantLeft(const std::string& call_id, const std::string& identity) override {
    CallParticipant row;
    row.call_id = call_id;
    row.identity = identity;
    row.state = CallParticipantState::Left;
    (void)sessions_.UpsertParticipant(row);
    if (on_participant_written) {
      on_participant_written();
    }
  }
  /** A participant row was written (the fixture, playing calls' workflow, tells the call's session who is in). */
  std::function<void()> on_participant_written;

private:
  const ICallSessionStore& sessions_;
};

class CallHopPathTest : public ::testing::Test {
protected:
  void SetUp() override {
    data_dir_ = std::filesystem::temp_directory_path() / ("pp_topo_" + util::GenerateUuid());
    std::filesystem::remove_all(data_dir_);
    std::filesystem::create_directories(data_dir_);
    store_ = std::make_unique<InMemoryConversationStore>();
    ASSERT_TRUE(store_->ListThreads());
    sessions_ = std::make_unique<InMemoryCallSessionStore>();
    notes_ = std::make_unique<StoreSessionNotes>(*sessions_);
    notes_->on_participant_written = [this]() { TellSessionsWhoIsIn(); };
    keys_ = std::make_unique<InMemoryCallMediaKeyStore>();
    ASSERT_TRUE(keys_->SetDek(ByteVector(kDataEncryptionKeySize, 0x5a)));
    contacts_ = std::make_unique<ContactsStore>(data_dir_.string());
    media_ = std::make_unique<MediaEngine>();
    media_port_ = std::make_unique<MediaEngineAdapter>(*media_);
    media_->SetSkipDeviceOpenForTest(true);
    host_ = std::make_unique<FakeTopologyHost>();
    host_->call_media.BindMediaResources(media_port_.get(), nullptr);
    host_->BindDirectPaths(*sessions_, *keys_);
    dial_ = std::make_unique<FakeDialRegistry>();
    relay_ = std::make_unique<FakeMediaRelayClient>();
    hops_ = std::make_unique<CallHopService>(*sessions_, *contacts_);
    live_policy_.SetRanking(&hops_->Ranking());

    CallHopPath::MediaRelayDeps deps;
    deps.relay = relay_.get();
    deps.dial = dial_.get();
    deps.bootstrap_peers = {"/ip4/1.2.3.4/tcp/443/p2p/12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR"};
    deps.prefer_contacts = false;
    SetRelayDeps(std::move(deps));
    dial_->force_dialable["12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR"] = true;
  }

  void TearDown() override {
    if (topo_) {
      topo_->SetHopArmingPorts({});
    }
    // Stop capture before the topology goes: the engine's capture thread runs the StartDuplex send
    // fn, which captures the hop-migrate workflow (TSan: use-after-free in TearDown).
    if (media_) {
      media_->Stop();
    }
    // Idempotent: tests that Initialize AppRuntime join the pool before store_ reset (PR #216).
    AppRuntime::Shutdown();
    AppRuntime::ShutdownUI();
    topo_.reset();
    live_sessions_.clear();
    media_port_.reset();
    media_.reset();
    contacts_.reset();
    notes_.reset();
    sessions_.reset();
    store_.reset();
    std::filesystem::remove_all(data_dir_);
  }

  /**
   * Run an async topology flow to completion. Completions are posted to the UI thread, so a test
   * parked on UI keeps running UI tasks while it waits.
   */
  static Roe<void> AwaitFlow(const std::function<void(std::function<void(Roe<void>)>)>& start,
                             std::chrono::milliseconds budget) {
    SettledWait<void> wait;
    start([wait](Roe<void> value) { wait.Finish(std::move(value)); });
    std::function<void()> pump;
    if (AppRuntime::CurrentlyOnUI()) {
      pump = []() {
        AppRuntime::RunUIAndOwnerTasks();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      };
    }
    mesh::AmpParkUntil([&] { return wait.IsSettled(); }, std::chrono::steady_clock::now() + budget, pump);
    return wait.Wait(std::chrono::milliseconds(1), Error("topology flow timed out"));
  }

  Roe<void> SoftMigrate(const std::string& call_id, SoftMigrateTrigger trigger,
                        const std::string& prefer_hop_peer_id = {}, uint64_t expected_gen = 0) {
    return AwaitFlow(
        [&](std::function<void(Roe<void>)> done) {
          topo_->MaybeSoftMigrateToSfuAsync(call_id, trigger, prefer_hop_peer_id, expected_gen, std::move(done));
        },
        std::chrono::milliseconds(60000));
  }

  Roe<void> AttachToHop(const std::string& call_id, const CallSfuAttachDetail& attach) {
    return AwaitFlow(
        [&](std::function<void(Roe<void>)> done) { topo_->AttachLocalToSfuAsync(call_id, attach, std::move(done)); },
        std::chrono::milliseconds(30000));
  }

  // SFU attach fails closed without the epoch key, as in production.
  void SeedMediaKey(const std::string& call_id, uint32_t media_epoch) {
    auto key = keys_->GenerateEpochKey();
    ASSERT_TRUE(key);
    ASSERT_TRUE(keys_->PutEpochKey(call_id, media_epoch, *key));
  }

  void SeedJoinedCall(const std::string& call_id, const std::vector<std::string>& identities, int64_t base_joined_at) {
    UseCall(call_id); // the first seeded call is the test's group path
    CallSession session;
    session.call_id = call_id;
    session.origin_thread_id = "thread-1";
    session.media_mode = CallMediaMode::Voice;
    session.state = CallSessionState::Active;
    session.created_at = base_joined_at;
    session.media_epoch = 1;
    session.media_key_id = "mk:1";
    ASSERT_TRUE(sessions_->UpsertSession(session));
    SeedMediaKey(call_id, session.media_epoch);
    for (size_t i = 0; i < identities.size(); ++i) {
      CallParticipant p;
      p.call_id = call_id;
      p.identity = identities[i];
      p.state = CallParticipantState::Joined;
      p.joined_at = base_joined_at + static_cast<int64_t>(i);
      ASSERT_TRUE(sessions_->UpsertParticipant(p));
    }
    TellSessionsWhoIsIn();
  }

  /**
   * What calls' workflow does on each roster change (LS007): each call's live session admits whoever the rows say is
   * joined and removes the rest. This device's own row is admitted too (the tests name it after seeding): the relay
   * path never takes this device as a participant.
   */
  void TellSessionsWhoIsIn() {
    for (auto& [call_id, session] : live_sessions_) {
      auto rows = sessions_->ListParticipants(call_id);
      if (!rows) {
        continue;
      }
      std::vector<std::string> joined;
      for (const CallParticipant& row : *rows) {
        if (row.state == CallParticipantState::Joined) {
          joined.push_back(row.identity);
        }
      }
      for (const LiveParticipant* participant : session->Participants().InSession()) {
        if (std::find(joined.begin(), joined.end(), participant->Id()) == joined.end()) {
          session->Remove(participant->Id());
        }
      }
      for (const std::string& who : joined) {
        session->Admit(who);
      }
    }
  }

  /** V035 Link scope: remotes share /24 with local advertise. */
  void WireLinkScopeRemotes(CallHopPath::MediaRelayDeps& deps, const std::string& local_identity,
                            const std::vector<std::string>& remote_identities,
                            const std::string& subnet_prefix = "/ip4/10.0.0.") {
    auto remotes = std::make_shared<std::unordered_map<std::string, std::vector<std::string>>>();
    int host = 2;
    for (const std::string& id : remote_identities) {
      if (id == local_identity) {
        continue;
      }
      (*remotes)[id] = {subnet_prefix + std::to_string(host++) + "/tcp/1/p2p/remote"};
    }
    deps.resolve_remote_listen_by_peer = [remotes]() { return *remotes; };
    // PreferLocal private advertise requires LAN confirmation (not same-/24 alone).
    deps.peer_lan_confirmed = [](const std::string& /*peer_id*/) { return true; };
  }

  /**
   * The group path's clock: the process's (as CallDevice passes it) unless a test runs it on `manual_clock_`, which
   * starts at the process's time (the engine's own times are on it) and moves only when the test moves it.
   */
  pp::adp::VirtualClock manual_clock_{util::MonotonicNowMs()};
  const pp::adp::Clock* path_clock_ = &MonotonicNowClock::Process();
  std::filesystem::path data_dir_;
  std::unique_ptr<InMemoryConversationStore> store_;
  std::unique_ptr<InMemoryCallSessionStore> sessions_;
  std::unique_ptr<StoreSessionNotes> notes_;
  std::unique_ptr<InMemoryCallMediaKeyStore> keys_;
  std::unique_ptr<ContactsStore> contacts_;
  std::unique_ptr<MediaEngine> media_;
  std::unique_ptr<MediaEngineAdapter> media_port_;
  /** Calls' answers to live's policy port, as the device holds them (over the hop service's ranking). */
  CallLivePolicy live_policy_;
  /** Each call's live session (the topology's engine handle, key ring and participant clocks); outlives it. */
  std::map<std::string, std::unique_ptr<LiveSession>> live_sessions_;
  std::unique_ptr<FakeTopologyHost> host_;
  std::unique_ptr<FakeDialRegistry> dial_;
  std::unique_ptr<FakeMediaRelayClient> relay_;
  /** The device's hop side the topology reads (outlives it). */
  std::unique_ptr<CallHopService> hops_;
  std::unique_ptr<CallHopPath> topo_;

  /**
   * As the session manager installs relay deps, on the calls owner (CallStack's *OnOwner): unwatch (old relay alive),
   * swap, watch again.
   */
  void SetRelayDeps(CallHopPath::MediaRelayDeps deps) {
    OnCallsOwner([&] {
      if (topo_) {
        topo_->UnwatchRelay();
      }
      hops_->SetMediaRelayDeps(std::move(deps));
      if (topo_) {
        topo_->OnRelayDepsChanged();
      }
    });
  }

  /** `call_id`'s group path (V056: one per call), wired as the session manager builds it. */
  std::unique_ptr<CallHopPath> BuildTopology(const std::string& call_id, OwnerOutbox<HopPathEvent> events) {
    auto& session = live_sessions_[call_id];
    if (!session) {
      session = std::make_unique<LiveSession>(call_id, *media_port_, live_policy_);
      session->SetOutbox(live_events_.Get()); // CallMedia's in the product: the session's events to the call's path
    }
    auto topo = std::make_unique<CallHopPath>(call_id, *sessions_, *notes_, *contacts_, *session, *hops_, *path_clock_);
    topo->SetOutbox(std::move(events)); // the fixture plays the session manager
    topo->SetReports(topo_reports_.Get());
    topo->SetMediaKeyStore(keys_.get());
    topo->SetHostPorts(host_->MakeHostPorts());
    topo->OnRelayDepsChanged();
    return topo;
  }

  /** The test's call's group path (built on first use). */
  void UseCall(const std::string& call_id) {
    if (!topo_) {
      topo_ = BuildTopology(call_id, topo_events_.Get());
    }
  }
  /** The sessions' events, to the test's call's group path (as CallMedia routes them). */
  CallsLoopbackOutbox<LiveEvent> live_events_{[this](LiveEvent& event) {
    if (topo_) {
      topo_->HandleLiveEvent(event);
    }
  }};
  CallsLoopbackOutbox<HopPathEvent> topo_events_{[this](HopPathEvent& event) {
    if (topo_) {
      topo_->Handle(event);
    }
  }};
  /** The hop path's reports, taken as the session manager takes them. */
  CallsLoopbackOutbox<HopReport> topo_reports_{[this](HopReport& report) {
    std::visit(
        [this](const auto& r) {
          using R = std::decay_t<decltype(r)>;
          if constexpr (std::is_same_v<R, hop_report::Progress>) {
            host_->live.ReportHopProgress(r.call_id, r.phase);
          } else if constexpr (std::is_same_v<R, hop_report::Changed>) {
            ++host_->ring_notifies;
          } else if constexpr (std::is_same_v<R, hop_report::MediaError>) {
            host_->last_media_error = r.message;
          } else if constexpr (std::is_same_v<R, hop_report::Activity>) {
            host_->media_activity = r.text;
          } else if constexpr (std::is_same_v<R, hop_report::MediaAttempted>) {
            host_->media_attempted.push_back(r.call_id);
          } else if constexpr (std::is_same_v<R, hop_report::InboxSyncWanted>) {
            ++host_->inbox_sync_requests;
          } else if constexpr (std::is_same_v<R, hop_report::LeaveWanted>) {
            host_->leave_calls.push_back(r.call_id);
          }
        },
        report);
  }};
};

TEST_F(CallHopPathTest, InboundSfuAttachIgnoredWhenStatusDirectConnecting) {
  // V037/V038: even with N≥3 in store, Direct* Status must not StartDuplex on stale CallSfuAttach.
  const std::string call_id = "call:direct-blocks-hop";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:B";
  LiveCalls& live = host_->live;
  live.AdmitInvited(call_id, {"account:A", "account:C"});
  live.MarkAccepting(call_id);
  live.MarkJoined(call_id);
  live.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "test");
  ASSERT_TRUE(live.AllowsDirectPath());
  ASSERT_FALSE(live.AllowsHopPath());
  topo_->SetHopArmingPorts(TestHopArmingPorts(&live));

  CallSfuAttachDetail attach;
  attach.call_id = call_id;
  attach.hop_peer_id = "12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR";
  attach.hop_multiaddr = "/ip4/1.2.3.4/tcp/443/p2p/12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR";
  dial_->endpoints[attach.hop_peer_id] = attach.hop_multiaddr;
  dial_->force_dialable[attach.hop_peer_id] = true;

  ASSERT_TRUE(topo_->OnInboundSfuAttach(call_id, attach));
  EXPECT_EQ(relay_->attach_calls, 0);
  EXPECT_EQ(relay_->quote_calls, 0);
  EXPECT_FALSE(topo_->IsSfuAttached());
}

TEST_F(CallHopPathTest, LocalJoinedWithoutHintDoesNotQuote) {
  const std::string call_id = "call:wait";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:C";

  auto ok = SoftMigrate(call_id, SoftMigrateTrigger::LocalJoinedWithoutHint);
  ASSERT_TRUE(ok);
  EXPECT_EQ(relay_->quote_calls, 0);
  EXPECT_TRUE(host_->fanouts.empty());
}

TEST_F(CallHopPathTest, MidCallNonInitiatorDoesNotQuote) {
  const std::string call_id = "call:mid-b";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:B";

  auto ok = SoftMigrate(call_id, SoftMigrateTrigger::RemoteAcceptObserved);
  ASSERT_TRUE(ok);
  EXPECT_EQ(relay_->quote_calls, 0);
  EXPECT_TRUE(host_->fanouts.empty());
}

TEST_F(CallHopPathTest, MidCallInitiatorPicksAndQuotes) {
  const std::string call_id = "call:mid";
  // A earliest (sticky initiator / payer); picks on roster or accept.
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:A";
  // Exercise remote hop path (PreferLocal would short-circuit to AttachAsLocalHop).
  relay_->started = false;

  auto ok = SoftMigrate(call_id, SoftMigrateTrigger::JoinedCountObserved);
  EXPECT_GE(relay_->quote_calls, 1);
  EXPECT_EQ(relay_->last_quote_call_id, call_id);
  if (ok) {
    EXPECT_GE(relay_->attach_calls, 1);
    EXPECT_GE(relay_->reader_starts, 1);
    ASSERT_FALSE(host_->fanouts.empty());
    EXPECT_EQ(host_->fanouts.back().type, CallControlType::CallSfuAttach);
    auto decoded = CallControlCodec::DecodeSfuAttach(host_->fanouts.back().detail_json);
    ASSERT_TRUE(decoded);
    EXPECT_TRUE(decoded->quote_id.empty()) << "fan-out must not reuse consumed quote_id";
    EXPECT_FALSE(decoded->hop_peer_id.empty());
  }
}

// The hop pick used to hold itself (a shared std::function capturing its own shared_ptr): every
// SoftMigrate leaked its ranked hops, session copy and completion. Whatever the completion holds
// must be released once the flow settles — after a failed pick walks every hop, and after success.
TEST_F(CallHopPathTest, SoftMigrateReleasesItsHopPickWhenSettled) {
  const std::string call_id = "call:pick-release";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:A";
  relay_->started = false;

  for (const bool quote_ok : {false, true}) {
    relay_->quote_ok = quote_ok;
    relay_->quote_error = "refused";
    auto held = std::make_shared<int>(0);
    const std::weak_ptr<int> watch = held;
    (void)AwaitFlow(
        [&](std::function<void(Roe<void>)> done) {
          topo_->MaybeSoftMigrateToSfuAsync(
              call_id, SoftMigrateTrigger::JoinedCountObserved, {}, 0,
              [done = std::move(done), held = std::move(held)](Roe<void> v) { done(std::move(v)); });
        },
        std::chrono::milliseconds(60000));
    EXPECT_TRUE(watch.expired()) << "hop pick still alive after settling (quote_ok=" << quote_ok << ")";
  }
  EXPECT_GE(relay_->quote_calls, 2);
}

TEST_F(CallHopPathTest, PickFailsSurfacesStreamOpenError) {
  const std::string call_id = "call:fail";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:A";
  relay_->started = false;
  relay_->quote_ok = false;
  relay_->quote_error = "media-relay stream open failed: protocol not supported";

  auto ok = SoftMigrate(call_id, SoftMigrateTrigger::RemoteAcceptObserved);
  ASSERT_FALSE(ok);
  // SoftMigrate returns user-facing copy; technical hop detail stays in logs.
  EXPECT_FALSE(ok.error().message.empty());
  EXPECT_TRUE(host_->fanouts.empty());
}

TEST_F(CallHopPathTest, PaidQuoteBlockedWithoutPaymentRails) {
  const std::string call_id = "call:paid";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:A";
  relay_->started = false;
  relay_->quote_rate = 1.25;

  auto ok = SoftMigrate(call_id, SoftMigrateTrigger::JoinedCountObserved);
  ASSERT_FALSE(ok);
  EXPECT_GE(relay_->quote_calls, 1);
  EXPECT_EQ(relay_->attach_calls, 0);
  EXPECT_TRUE(host_->fanouts.empty());
  // SoftMigrateNoHopMessage: all payment_unavailable → dedicated media copy (key or localized).
  EXPECT_TRUE(ok.error().message.find("payment_unavailable_media") != std::string::npos ||
              ok.error().message.find("require payment") != std::string::npos)
      << ok.error().message;
}

TEST_F(CallHopPathTest, PreferLocalOwnerHopOverInCallContact) {
  const std::string call_id = "call:local-hop";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:A";
  relay_->started = true;

  // In-call contact B is dialable — PreferInCall would pick B without PreferLocal.
  Contact b;
  b.id = "contact-b";
  b.display_name = "B";
  b.ids = {{mesh::ContactIdKind::Account, "account:B", true}, {mesh::ContactIdKind::PeerId, "12D3KooWInCallB", false}};
  b.multiaddrs = {"/ip4/10.0.0.2/tcp/1/p2p/12D3KooWInCallB"};
  PromoteFlatFieldsToNested(b);
  SyncContactMirrors(b);
  ASSERT_TRUE(contacts_->Upsert(b));
  dial_->endpoints["12D3KooWInCallB"] = b.multiaddrs.front();

  CallHopPath::MediaRelayDeps deps;
  deps.relay = relay_.get();
  deps.dial = dial_.get();
  deps.prefer_contacts = true;
  deps.prefer_local_as_hop = true;
  deps.local_advertise_multiaddrs = {"/ip4/10.0.0.1/tcp/18517/p2p/" + relay_->local_peer_id};
  WireLinkScopeRemotes(deps, "account:A", {"account:A", "account:B", "account:C"});
  SetRelayDeps(std::move(deps));

  auto ok = SoftMigrate(call_id, SoftMigrateTrigger::JoinedCountObserved);
  ASSERT_TRUE(ok) << ok.error().message;
  EXPECT_EQ(relay_->local_hop_calls, 1);
  EXPECT_EQ(relay_->quote_calls, 0);
  EXPECT_EQ(relay_->reader_starts, 0);
  EXPECT_GE(host_->direct_transport.detach_calls, 1) << "must drop 1:1 call-media after SoftMigrate";
  ASSERT_FALSE(host_->fanouts.empty());
  auto decoded = CallControlCodec::DecodeSfuAttach(host_->fanouts.back().detail_json);
  ASSERT_TRUE(decoded);
  EXPECT_EQ(decoded->hop_peer_id, relay_->local_peer_id);
  EXPECT_FALSE(decoded->hop_multiaddr.empty()) << "remotes need dialable hop_multiaddr";
  EXPECT_NE(decoded->hop_multiaddr.find(relay_->local_peer_id), std::string::npos);
}

TEST_F(CallHopPathTest, EphemeralStartedDoesNotPreferLocalWithoutFlag) {
  const std::string call_id = "call:ephemeral-no-local";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:A";
  relay_->started = true; // mobile ephemeral also IsStarted

  CallHopPath::MediaRelayDeps deps;
  deps.relay = relay_.get();
  deps.dial = dial_.get();
  deps.prefer_contacts = false;
  deps.prefer_local_as_hop = false;
  deps.bootstrap_peers = {"/ip4/1.2.3.4/tcp/443/p2p/12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR"};
  deps.local_advertise_multiaddrs = {"/ip4/10.0.0.9/tcp/1/p2p/" + relay_->local_peer_id};
  SetRelayDeps(std::move(deps));
  dial_->force_dialable["12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR"] = true;

  auto ok = SoftMigrate(call_id, SoftMigrateTrigger::JoinedCountObserved);
  EXPECT_EQ(relay_->local_hop_calls, 0);
  if (ok) {
    ASSERT_FALSE(host_->fanouts.empty());
    auto decoded = CallControlCodec::DecodeSfuAttach(host_->fanouts.back().detail_json);
    ASSERT_TRUE(decoded);
    EXPECT_NE(decoded->hop_peer_id, relay_->local_peer_id);
  }
}

TEST_F(CallHopPathTest, AttachSelfHopUsesLocalPublisher) {
  SeedJoinedCall("call:self", {"account:A", "account:B"}, 1000);
  host_->local_identity = "account:A";
  CallHopPath::MediaRelayDeps deps;
  deps.relay = relay_.get();
  deps.dial = dial_.get();
  deps.prefer_local_as_hop = true;
  SetRelayDeps(std::move(deps));
  relay_->started = true;

  CallSfuAttachDetail attach;
  attach.call_id = "call:self";
  attach.hop_peer_id = relay_->local_peer_id;
  attach.hop_multiaddr = "/ip4/127.0.0.1/tcp/1/p2p/" + relay_->local_peer_id;
  auto ok = AttachToHop(attach.call_id, attach);
  ASSERT_TRUE(ok) << ok.error().message;
  EXPECT_EQ(relay_->local_hop_calls, 1);
  EXPECT_EQ(relay_->quote_calls, 0);
  EXPECT_EQ(relay_->attach_calls, 0);
  EXPECT_TRUE(topo_->IsSfuAttached());
}

TEST_F(CallHopPathTest, IceRecoverNonCoordinatorDoesNotQuote) {
  const std::string call_id = "call:ice";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:B"; // coordinator is account:A

  auto ok = SoftMigrate(call_id, SoftMigrateTrigger::IceRecover);
  ASSERT_TRUE(ok);
  EXPECT_EQ(relay_->quote_calls, 0);
}

TEST_F(CallHopPathTest, HopHintPreferLocalFallsBackToSharedPublicHop) {
  const std::string call_id = "call:prefer-local-fallback";
  const std::string seed = "12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:A";
  relay_->started = true;

  CallHopPath::MediaRelayDeps deps;
  deps.relay = relay_.get();
  deps.dial = dial_.get();
  deps.prefer_local_as_hop = true;
  deps.local_advertise_multiaddrs = {"/ip4/10.0.0.1/tcp/18517/p2p/" + relay_->local_peer_id};
  deps.bootstrap_peers = {"/ip4/1.2.3.4/tcp/443/p2p/" + seed};
  // Link scope so first hop is PreferLocal; guest then hints public seed.
  WireLinkScopeRemotes(deps, "account:A", {"account:A", "account:B", "account:C"});
  SetRelayDeps(std::move(deps));
  dial_->force_dialable[seed] = true;

  ASSERT_TRUE(SoftMigrate(call_id, SoftMigrateTrigger::JoinedCountObserved));
  EXPECT_EQ(relay_->local_hop_calls, 1);
  EXPECT_TRUE(relay_->IsLocalHopAttached());
  const int detaches_after_migrate = relay_->detach_calls;
  const int quotes_after_migrate = relay_->quote_calls;

  CallSfuAttachFailedDetail fail;
  fail.call_id = call_id;
  fail.identity = "account:C";
  fail.failed_hop_peer_id = relay_->local_peer_id;
  fail.error = "quote timed out";
  fail.preferred_hop_peer_ids = {seed};
  topo_->OnInboundSfuAttachFailed(fail);
  AppRuntime::RunUIAndOwnerTasks();

  EXPECT_GT(relay_->detach_calls, detaches_after_migrate) << "must leave PreferLocal for shared seed";
  EXPECT_GT(relay_->quote_calls, quotes_after_migrate);
  EXPECT_EQ(relay_->last_quote_hop, seed);
  EXPECT_FALSE(relay_->IsLocalHopAttached());
  bool refused = false;
  for (const auto& d : host_->directs) {
    if (d.type == CallControlType::CallHopRefuse && d.peer_identity == "account:C") {
      refused = true;
    }
  }
  EXPECT_FALSE(refused);
}

TEST_F(CallHopPathTest, HopHintRefusesWhenGuestPrefsMissOwnerDialable) {
  const std::string call_id = "call:no-shared-hop";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:A";
  relay_->started = true;

  CallHopPath::MediaRelayDeps deps;
  deps.relay = relay_.get();
  deps.dial = dial_.get();
  deps.prefer_local_as_hop = true;
  deps.local_advertise_multiaddrs = {"/ip4/10.0.0.1/tcp/18517/p2p/" + relay_->local_peer_id};
  deps.bootstrap_peers = {"/ip4/1.2.3.4/tcp/443/p2p/12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR"};
  WireLinkScopeRemotes(deps, "account:A", {"account:A", "account:B", "account:C"});
  SetRelayDeps(std::move(deps));
  dial_->force_dialable["12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR"] = true;

  ASSERT_TRUE(SoftMigrate(call_id, SoftMigrateTrigger::JoinedCountObserved));
  EXPECT_TRUE(relay_->IsLocalHopAttached());
  const int detaches_after_migrate = relay_->detach_calls;

  CallSfuAttachFailedDetail fail;
  fail.call_id = call_id;
  fail.identity = "account:C";
  fail.failed_hop_peer_id = relay_->local_peer_id;
  fail.error = "quote timed out";
  fail.preferred_hop_peer_ids = {"12D3KooWOnlyOnGuest"};
  topo_->OnInboundSfuAttachFailed(fail);
  AppRuntime::RunUIAndOwnerTasks();

  EXPECT_EQ(relay_->detach_calls, detaches_after_migrate) << "must not Detach PreferLocal";
  EXPECT_TRUE(relay_->IsLocalHopAttached());
  bool refused = false;
  for (const auto& d : host_->directs) {
    if (d.type == CallControlType::CallHopRefuse && d.peer_identity == "account:C") {
      refused = true;
    }
  }
  EXPECT_TRUE(refused);
}

// #385 (V050): one picker. A durable Node that is not the call's owner waits for the owner's attach
// instead of making itself the hop — two pickers raced each other.
TEST_F(CallHopPathTest, ANodeThatIsNotTheOwnerWaitsForTheOwnersAttach) {
  const std::string call_id = "call:node-not-owner";
  // B joined first (the owner); A is a PreferLocal Node.
  SeedJoinedCall(call_id, {"account:B", "account:A", "account:C"}, 1000);
  host_->local_identity = "account:A";
  relay_->started = true;

  CallHopPath::MediaRelayDeps deps;
  deps.relay = relay_.get();
  deps.dial = dial_.get();
  deps.prefer_contacts = false;
  deps.prefer_local_as_hop = true;
  deps.local_advertise_multiaddrs = {"/ip4/10.0.0.1/tcp/18517/p2p/" + relay_->local_peer_id};
  WireLinkScopeRemotes(deps, "account:A", {"account:B", "account:A", "account:C"});
  SetRelayDeps(std::move(deps));

  auto ok = SoftMigrate(call_id, SoftMigrateTrigger::RemoteAcceptObserved);
  ASSERT_TRUE(ok) << ok.error().message;
  EXPECT_EQ(relay_->local_hop_calls, 0);
  EXPECT_TRUE(host_->fanouts.empty()) << "only the owner sends CallSfuAttach";
}

// #385: the owner picks even when a durable relay is listed (prod lists its seeds in the directory).
// It used to wait for that relay to pick — relays never pick, so nobody did.
TEST_F(CallHopPathTest, TheOwnerPicksWhenADurableRelayIsListed) {
  const std::string call_id = "call:owner-picks";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:A"; // earliest = the owner; a phone
  relay_->started = false;

  CallHopPath::MediaRelayDeps deps;
  deps.relay = relay_.get();
  deps.dial = dial_.get();
  deps.prefer_contacts = false;
  deps.prefer_local_as_hop = false;
  deps.bootstrap_peers = {"/ip4/1.2.3.4/tcp/443/p2p/12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR"};
  deps.list_media_relay_peers = []() { return std::vector<std::string>{"12D3KooWDurableNode"}; };
  SetRelayDeps(std::move(deps));
  dial_->force_dialable["12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR"] = true;

  auto ok = SoftMigrate(call_id, SoftMigrateTrigger::JoinedCountObserved);
  ASSERT_TRUE(ok);
  EXPECT_GE(relay_->quote_calls, 1) << "the owner quotes a relay to pick it";
  EXPECT_EQ(relay_->local_hop_calls, 0) << "a phone never hosts";
}

// A hop that advertises media_relay but said full (p2p-mesh N033: a park reply's "loads") is not ranked, even when
// it is the only one around: it would refuse the call, so nobody asks it.
TEST_F(CallHopPathTest, AnAdvertisedHopThatSaidFullIsNotAsked) {
  const std::string call_id = "call:skip-full";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:A";
  relay_->started = false;

  CallHopPath::MediaRelayDeps deps;
  deps.relay = relay_.get();
  deps.dial = dial_.get();
  deps.prefer_contacts = false;
  deps.prefer_local_as_hop = false;
  deps.list_media_relay_peers = []() { return std::vector<std::string>{"12D3KooWFullNode"}; };
  deps.hop_load = [](const std::string& peer_id) {
    return peer_id == "12D3KooWFullNode" ? mesh::ServiceLoad::Full : mesh::ServiceLoad::Open;
  };
  SetRelayDeps(std::move(deps));
  dial_->endpoints["12D3KooWFullNode"] = "/ip4/5.6.7.8/udp/18517/adp/2/p2p/12D3KooWFullNode";

  (void)SoftMigrate(call_id, SoftMigrateTrigger::JoinedCountObserved);
  EXPECT_NE(relay_->last_quote_hop, "12D3KooWFullNode") << "the full hop is asked";
}

TEST_F(CallHopPathTest, SoftMigrateRepickKeepsPreferLocalWhenPreferSelf) {
  const std::string call_id = "call:repick-keep-self";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:A";
  relay_->started = true;

  CallHopPath::MediaRelayDeps deps;
  deps.relay = relay_.get();
  deps.dial = dial_.get();
  deps.prefer_local_as_hop = true;
  deps.local_advertise_multiaddrs = {"/ip4/10.0.0.1/tcp/18517/p2p/" + relay_->local_peer_id};
  WireLinkScopeRemotes(deps, "account:A", {"account:A", "account:B", "account:C"});
  SetRelayDeps(std::move(deps));

  ASSERT_TRUE(SoftMigrate(call_id, SoftMigrateTrigger::JoinedCountObserved));
  const int detaches = relay_->detach_calls;
  const int local_hops = relay_->local_hop_calls;
  const size_t fanouts = host_->fanouts.size();

  // Same hop → re-fan-out only (V035 FSM); no Detach.
  auto ok = SoftMigrate(call_id, SoftMigrateTrigger::IceRecover, relay_->local_peer_id);
  ASSERT_TRUE(ok) << ok.error().message;
  EXPECT_EQ(relay_->detach_calls, detaches);
  EXPECT_EQ(relay_->local_hop_calls, local_hops);
  EXPECT_TRUE(relay_->IsLocalHopAttached());
  EXPECT_GT(host_->fanouts.size(), fanouts);
}

TEST_F(CallHopPathTest, SoftMigrateRepickLeavesPreferLocalForSharedPublicHop) {
  const std::string call_id = "call:repick-public";
  const std::string seed = "12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:A";
  relay_->started = true;

  CallHopPath::MediaRelayDeps deps;
  deps.relay = relay_.get();
  deps.dial = dial_.get();
  deps.prefer_local_as_hop = true;
  deps.local_advertise_multiaddrs = {"/ip4/10.0.0.1/tcp/18517/p2p/" + relay_->local_peer_id};
  deps.bootstrap_peers = {"/ip4/1.2.3.4/tcp/443/p2p/" + seed};
  WireLinkScopeRemotes(deps, "account:A", {"account:A", "account:B", "account:C"});
  SetRelayDeps(std::move(deps));
  dial_->force_dialable[seed] = true;

  ASSERT_TRUE(SoftMigrate(call_id, SoftMigrateTrigger::JoinedCountObserved));
  EXPECT_EQ(relay_->local_hop_calls, 1);
  const int detaches = relay_->detach_calls;
  const int quotes = relay_->quote_calls;

  auto ok = SoftMigrate(call_id, SoftMigrateTrigger::IceRecover, seed);
  ASSERT_TRUE(ok) << ok.error().message;
  EXPECT_GT(relay_->detach_calls, detaches);
  EXPECT_GT(relay_->quote_calls, quotes);
  EXPECT_EQ(relay_->last_quote_hop, seed);
  EXPECT_FALSE(relay_->IsLocalHopAttached());

  // Second SoftMigrate same hop → no Detach (Connecting storm).
  const int detaches_after = relay_->detach_calls;
  const int quotes_after = relay_->quote_calls;
  auto again = SoftMigrate(call_id, SoftMigrateTrigger::IceRecover, seed);
  ASSERT_TRUE(again) << again.error().message;
  EXPECT_EQ(relay_->detach_calls, detaches_after);
  EXPECT_EQ(relay_->quote_calls, quotes_after);
}

TEST_F(CallHopPathTest, WideScopePicksOrgSeedNotPreferLocal) {
  const std::string call_id = "call:wide-seed";
  const std::string seed = "12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:A";
  relay_->started = true;

  CallHopPath::MediaRelayDeps deps;
  deps.relay = relay_.get();
  deps.dial = dial_.get();
  deps.prefer_local_as_hop = true;
  deps.local_advertise_multiaddrs = {"/ip4/10.0.0.1/tcp/18517/p2p/" + relay_->local_peer_id};
  deps.bootstrap_peers = {"/ip4/54.1.2.3/tcp/443/p2p/" + seed};
  // Cross-net remotes → Wide; PreferLocal must not win.
  auto remotes = std::make_shared<std::unordered_map<std::string, std::vector<std::string>>>();
  (*remotes)["account:B"] = {"/ip4/54.9.9.9/tcp/443/p2p/b"};
  (*remotes)["account:C"] = {"/ip4/44.1.1.1/tcp/443/p2p/c"};
  deps.resolve_remote_listen_by_peer = [remotes]() { return *remotes; };
  SetRelayDeps(std::move(deps));
  dial_->force_dialable[seed] = true;

  auto ok = SoftMigrate(call_id, SoftMigrateTrigger::JoinedCountObserved);
  ASSERT_TRUE(ok) << ok.error().message;
  EXPECT_EQ(relay_->local_hop_calls, 0) << "Wide must not PreferLocal with private advertise MA";
  EXPECT_GE(relay_->quote_calls, 1);
  EXPECT_EQ(relay_->last_quote_hop, seed);
  ASSERT_FALSE(host_->fanouts.empty());
  auto decoded = CallControlCodec::DecodeSfuAttach(host_->fanouts.back().detail_json);
  ASSERT_TRUE(decoded);
  EXPECT_EQ(decoded->hop_peer_id, seed);
  EXPECT_NE(decoded->hop_multiaddr.find("54."), std::string::npos);
}

TEST_F(CallHopPathTest, WideMissingRemotesPicksSeed) {
  const std::string call_id = "call:wide-missing";
  const std::string seed = "12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:A";
  relay_->started = true;

  CallHopPath::MediaRelayDeps deps;
  deps.relay = relay_.get();
  deps.dial = dial_.get();
  deps.prefer_local_as_hop = true;
  deps.local_advertise_multiaddrs = {"/ip4/10.0.0.1/tcp/18517/p2p/" + relay_->local_peer_id};
  deps.bootstrap_peers = {"/ip4/1.2.3.4/tcp/443/p2p/" + seed};
  // No resolve_remote_listen → joined remotes get empty MAs → Wide.
  SetRelayDeps(std::move(deps));
  dial_->force_dialable[seed] = true;

  auto ok = SoftMigrate(call_id, SoftMigrateTrigger::JoinedCountObserved);
  ASSERT_TRUE(ok) << ok.error().message;
  EXPECT_EQ(relay_->local_hop_calls, 0);
  EXPECT_EQ(relay_->last_quote_hop, seed);
}

TEST_F(CallHopPathTest, LinkWithoutLanConfirmedPicksSeed) {
  // Coincidental same-/24 without Amp/mDNS confirmation must not PreferLocal (dogfood WAN).
  const std::string call_id = "call:false-link";
  const std::string seed = "12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:A";
  relay_->started = true;

  CallHopPath::MediaRelayDeps deps;
  deps.relay = relay_.get();
  deps.dial = dial_.get();
  deps.prefer_local_as_hop = true;
  deps.local_advertise_multiaddrs = {"/ip4/192.168.1.10/tcp/18517/p2p/" + relay_->local_peer_id};
  deps.bootstrap_peers = {"/ip4/54.1.2.3/tcp/443/p2p/" + seed};
  auto remotes = std::make_shared<std::unordered_map<std::string, std::vector<std::string>>>();
  (*remotes)["account:B"] = {"/ip4/192.168.1.20/tcp/1/p2p/b"};
  (*remotes)["account:C"] = {"/ip4/192.168.1.30/tcp/1/p2p/c"};
  deps.resolve_remote_listen_by_peer = [remotes]() { return *remotes; };
  // No peer_lan_confirmed → PreferLocal denied.
  SetRelayDeps(std::move(deps));
  dial_->force_dialable[seed] = true;

  auto ok = SoftMigrate(call_id, SoftMigrateTrigger::JoinedCountObserved);
  ASSERT_TRUE(ok) << ok.error().message;
  EXPECT_EQ(relay_->local_hop_calls, 0);
  EXPECT_EQ(relay_->last_quote_hop, seed);
}

TEST_F(CallHopPathTest, StaleInboundSfuAttachIgnoredWhenNotActiveCall) {
  const std::string active = "call:active-now";
  const std::string stale = "call:stale-old";
  SeedJoinedCall(active, {"account:A", "account:B", "account:C"}, 1000);
  // Stale session left in store but not Active.
  CallSession old_session;
  old_session.call_id = stale;
  old_session.origin_thread_id = "thread-1";
  old_session.media_mode = CallMediaMode::Voice;
  old_session.state = CallSessionState::Ended;
  old_session.created_at = 1;
  old_session.media_epoch = 1;
  ASSERT_TRUE(sessions_->UpsertSession(old_session));
  host_->local_identity = "account:B";

  CallHopPath::MediaRelayDeps deps;
  deps.relay = relay_.get();
  deps.dial = dial_.get();
  deps.local_advertise_multiaddrs = {"/ip4/10.0.0.20/tcp/1/p2p/guest"};
  SetRelayDeps(std::move(deps));

  CallSfuAttachDetail attach;
  attach.call_id = stale;
  attach.hop_peer_id = "12D3KooWPreferLocal";
  attach.hop_multiaddr = "/ip4/192.168.1.132/udp/59286/adp/2/p2p/12D3KooWPreferLocal";
  ASSERT_TRUE(topo_->OnInboundSfuAttach(stale, attach));
  EXPECT_EQ(relay_->attach_calls, 0);
  EXPECT_EQ(relay_->quote_calls, 0);
  EXPECT_TRUE(host_->directs.empty()) << "must not ReportSfuAttachFailed for stale call";
}

TEST_F(CallHopPathTest, InboundSfuAttachIgnoredOnOneToOne) {
  // Dogfood 1cee3df4: Accept chose P2P ScheduleStart; inbound CallSfuAttach still StartDuplex'd
  // (stale gen) → brief media_relay audio then chrome "direct" / silence.
  const std::string call_id = "call:p2p-ignore-sfu";
  SeedJoinedCall(call_id, {"account:A", "account:B"}, 1000);
  host_->local_identity = "account:B";

  CallSfuAttachDetail attach;
  attach.call_id = call_id;
  attach.hop_peer_id = "12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR";
  attach.hop_multiaddr = "/ip4/1.2.3.4/tcp/443/p2p/12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR";
  dial_->endpoints[attach.hop_peer_id] = attach.hop_multiaddr;
  dial_->force_dialable[attach.hop_peer_id] = true;

  ASSERT_TRUE(topo_->OnInboundSfuAttach(call_id, attach));
  EXPECT_EQ(relay_->attach_calls, 0);
  EXPECT_EQ(relay_->quote_calls, 0);
  EXPECT_FALSE(topo_->IsSfuAttached());
  EXPECT_FALSE(topo_->IsSoftMigrateInFlight());
}

TEST_F(CallHopPathTest, StaleRemoteAcceptIgnoredWhenWaitingOtherCall) {
  // Dogfood: zombie non-Ended session still in ListActiveSessions while guest WaitForAttach
  // on a new call — must not SoftMigrate / ScheduleStartDirectMedia for the old call_id.
  const std::string active = "call:active-wait";
  const std::string stale = "call:zombie-outbound";
  SeedJoinedCall(active, {"account:A", "account:B", "account:C"}, 2000);
  SeedJoinedCall(stale, {"account:A", "account:Z"}, 1000);
  host_->local_identity = "account:A";
  topo_->BeginSfuAttachWait(active);

  const size_t fanouts_before = host_->fanouts.size();
  // true = topology "handled" (ignore) so caller must not ScheduleStartDirectMedia.
  EXPECT_TRUE(topo_->OnRemoteAcceptJoined(stale, 3, "account:Z"));
  EXPECT_EQ(host_->fanouts.size(), fanouts_before);
  EXPECT_FALSE(topo_->IsSoftMigrateInFlight());
}

TEST_F(CallHopPathTest, HopHintAfterAttachedSeedRefanoutsOnly) {
  const std::string call_id = "call:hint-refanout";
  const std::string seed = "12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:A";
  relay_->started = true;

  CallHopPath::MediaRelayDeps deps;
  deps.relay = relay_.get();
  deps.dial = dial_.get();
  deps.prefer_local_as_hop = true;
  deps.local_advertise_multiaddrs = {"/ip4/10.0.0.1/tcp/18517/p2p/" + relay_->local_peer_id};
  deps.bootstrap_peers = {"/ip4/54.1.2.3/tcp/443/p2p/" + seed};
  auto remotes = std::make_shared<std::unordered_map<std::string, std::vector<std::string>>>();
  (*remotes)["account:B"] = {"/ip4/54.9.9.9/tcp/443/p2p/b"};
  (*remotes)["account:C"] = {"/ip4/44.1.1.1/tcp/443/p2p/c"};
  deps.resolve_remote_listen_by_peer = [remotes]() { return *remotes; };
  SetRelayDeps(std::move(deps));
  dial_->force_dialable[seed] = true;

  ASSERT_TRUE(SoftMigrate(call_id, SoftMigrateTrigger::JoinedCountObserved));
  EXPECT_EQ(relay_->last_quote_hop, seed);
  const int detaches = relay_->detach_calls;
  const size_t fanouts = host_->fanouts.size();

  CallSfuAttachFailedDetail fail;
  fail.call_id = call_id;
  fail.identity = "account:C";
  fail.failed_hop_peer_id = relay_->local_peer_id;
  fail.error = "private hop unreachable";
  fail.preferred_hop_peer_ids = {seed};
  topo_->OnInboundSfuAttachFailed(fail);
  AppRuntime::RunUIAndOwnerTasks();

  EXPECT_EQ(relay_->detach_calls, detaches) << "already on seed — re-fan-out only";
  EXPECT_GT(host_->fanouts.size(), fanouts);
}

TEST_F(CallHopPathTest, InboundSfuAttachSkipsPrivateHopOffLan) {
  const std::string call_id = "call:private-hop";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:B";

  CallHopPath::MediaRelayDeps deps;
  deps.relay = relay_.get();
  deps.dial = dial_.get();
  deps.local_listen_multiaddr = "/ip4/10.0.0.20/udp/4001/adp/2/p2p/12D3KooWGuest";
  SetRelayDeps(std::move(deps));

  CallSfuAttachDetail attach;
  attach.call_id = call_id;
  attach.hop_peer_id = "12D3KooWPreferLocal";
  attach.hop_multiaddr = "/ip4/192.168.1.132/udp/59286/adp/2/p2p/12D3KooWPreferLocal";

  ASSERT_TRUE(topo_->OnInboundSfuAttach(call_id, attach));
  EXPECT_EQ(relay_->attach_calls, 0);
  EXPECT_EQ(relay_->quote_calls, 0);
  bool reported = false;
  for (const auto& d : host_->directs) {
    if (d.type == CallControlType::CallSfuAttachFailed && d.peer_identity == "account:A") {
      reported = true;
    }
  }
  EXPECT_TRUE(reported);
}

TEST_F(CallHopPathTest, InboundSfuAttachDeferredWhileSoftMigrateInFlight) {
  // Moto dogfood: SoftMigrate WaitForAttach in flight + inbound CallSfuAttach must not bump
  // migrate_generation_ (Detach mid-AcceptAndAttach → asio UAF).
  AppRuntime::Initialize(MediaSessionsManualRuntimeConfig());
  AppRuntime::InitializeUI();
  AppRuntime::PauseWorkers();

  const std::string call_id = "call:defer-inbound";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:B"; // non-initiator → WaitForAttach

  CallSfuAttachDetail attach;
  attach.call_id = call_id;
  attach.hop_peer_id = "12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR";
  attach.hop_multiaddr = "/ip4/1.2.3.4/tcp/443/p2p/12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR";
  dial_->endpoints[attach.hop_peer_id] = attach.hop_multiaddr;

  // One owner step, as the stack runs them: the attach arrives while the migrate it started is in flight.
  OnCallsOwner([&] {
    ASSERT_TRUE(topo_->OnRemoteAcceptJoined(call_id, 3, "account:C"));
    EXPECT_TRUE(topo_->IsSoftMigrateInFlight());
    ASSERT_TRUE(topo_->OnInboundSfuAttach(call_id, attach));
    EXPECT_EQ(relay_->attach_calls, 0) << "must defer while SoftMigrate in flight";
  });
  EXPECT_EQ(relay_->detach_calls, 0);

  AppRuntime::ResumeWorkers();
  bool attached = false;
  for (int i = 0; i < 200; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    if (topo_->IsSfuAttached()) {
      attached = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  AppRuntime::RunUIAndOwnerTasks();
  EXPECT_TRUE(attached) << "FlushPendingInboundSfuAttach should attach after SoftMigrate";
  EXPECT_GE(relay_->attach_calls, 1);
  EXPECT_EQ(relay_->detach_calls, 0);

  AppRuntime::Shutdown();
  AppRuntime::ShutdownUI();
}

TEST_F(CallHopPathTest, LocalAcceptKeepsInFlightInboundAttach) {
  // Dogfood: CallSfuAttach AcceptAndAttach ok then OnLocalAcceptJoined bumped migrate gen →
  // aborted before StartDuplex; caller Connected, guest stuck Connecting (streams=0).
  AppRuntime::Initialize(MediaSessionsManualRuntimeConfig());
  AppRuntime::InitializeUI();
  AppRuntime::PauseWorkers();

  const std::string call_id = "call:accept-keeps-attach";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:B";

  CallSfuAttachDetail attach;
  attach.call_id = call_id;
  attach.hop_peer_id = "12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR";
  attach.hop_multiaddr = "/ip4/1.2.3.4/tcp/443/p2p/12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR";
  dial_->endpoints[attach.hop_peer_id] = attach.hop_multiaddr;
  dial_->force_dialable[attach.hop_peer_id] = true;

  ASSERT_TRUE(topo_->OnInboundSfuAttach(call_id, attach));
  EXPECT_TRUE(topo_->IsSoftMigrateInFlight());

  EXPECT_TRUE(topo_->OnLocalAcceptJoined(call_id, 3, std::nullopt));
  EXPECT_TRUE(topo_->IsSoftMigrateInFlight()) << "must not cancel inbound attach";

  AppRuntime::ResumeWorkers();
  bool attached = false;
  for (int i = 0; i < 200; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    if (topo_->IsSfuAttached()) {
      attached = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  AppRuntime::RunUIAndOwnerTasks();
  EXPECT_TRUE(attached) << "inbound attach must reach StartDuplex after LocalAccept";
  EXPECT_GE(relay_->attach_calls, 1);
  EXPECT_EQ(relay_->detach_calls, 0);

  AppRuntime::Shutdown();
  AppRuntime::ShutdownUI();
}

TEST_F(CallHopPathTest, StartSfuDespiteMigrateGenStampede) {
  // Dogfood 12:33: AcceptAndAttach ok then stale gen want=170 have=226 aborted StartDuplex →
  // ReportSfuAttachFailed → "looking for another media path" while caller Connected.
  const std::string call_id = "call:gen-stampede";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:B";
  // V056: the path is this call's, so an unrelated call's stop never reaches it (the dogfood stampede
  // came from one topology for every call). The stops below are ignored; the attach still StartDuplex's.
  topo_->OnMediaStopped("call:prime");
  topo_->BeginSfuAttachWait(call_id);

  CallSfuAttachDetail attach;
  attach.call_id = call_id;
  attach.hop_peer_id = "12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR";
  attach.hop_multiaddr = "/ip4/1.2.3.4/tcp/443/p2p/12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR";
  dial_->endpoints[attach.hop_peer_id] = attach.hop_multiaddr;
  dial_->force_dialable[attach.hop_peer_id] = true;

  // Stampede migrate_generation_ after AcceptAndAttach, before StartDuplex (same as dogfood).
  relay_->before_accept_done = [this, call_id]() {
    for (int i = 0; i < 56; ++i) {
      topo_->OnMediaStopped("call:unrelated-zombie");
    }
    topo_->BeginSfuAttachWait(call_id);
  };

  ASSERT_TRUE(AttachToHop(call_id, attach)) << "must StartDuplex while call still active";
  EXPECT_TRUE(topo_->IsSfuAttached());
  EXPECT_GE(relay_->attach_calls, 1);
}

// A group call asks the relay for a seat that publishes and subscribes: every field of the attach request,
// pinned (CR029 4d). Up is the call's quote want (audio, + low video when allowed), down that times N-1.
TEST_F(CallHopPathTest, GroupAttachAsksForAPublishingAndSubscribingSeat) {
  const std::string call_id = "call:seat-voice";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:B";
  topo_->BeginSfuAttachWait(call_id);

  CallSfuAttachDetail attach;
  attach.call_id = call_id;
  attach.hop_peer_id = "12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR";
  attach.hop_multiaddr = "/ip4/1.2.3.4/tcp/443/p2p/12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR";
  dial_->force_dialable[attach.hop_peer_id] = true; // reachable; its endpoint comes from the request

  ASSERT_TRUE(AttachToHop(call_id, attach));
  ASSERT_TRUE(topo_->IsSfuAttached());
  EXPECT_EQ(dial_->endpoints[attach.hop_peer_id], attach.hop_multiaddr) << "the request's dial hint";
  EXPECT_EQ(relay_->last_quote_hop, attach.hop_peer_id);
  EXPECT_EQ(relay_->last_attach_hop, attach.hop_peer_id);
  EXPECT_EQ(relay_->last_attach_session, call_id);
  EXPECT_EQ(relay_->last_attach_auth, call_id);
  EXPECT_EQ(relay_->last_quote.session_id, call_id);
  EXPECT_EQ(relay_->last_quote.participants, 3);
  EXPECT_EQ(relay_->last_quote.want_up_bps, 32'000) << "voice: audio's quote (LiveAdaptation::kDefaultAudioBps)";
  EXPECT_EQ(relay_->last_quote.want_down_bps, 2 * 32'000) << "each of the other two";
  EXPECT_EQ(relay_->last_quote.video_levels, std::vector<uint8_t>{mesh::kDefaultVideoLevel}) << "the mesh's default";
  EXPECT_EQ(relay_->last_quote.video_parallel, 1);
}

TEST_F(CallHopPathTest, GroupAttachWithVideoAsksForAudioAndLowVideoEachWay) {
  const std::string call_id = "call:seat-video";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C", "account:D"}, 1000);
  auto session = sessions_->LoadSession(call_id);
  ASSERT_TRUE(session && session->has_value());
  (*session)->video_allowed = true;
  ASSERT_TRUE(sessions_->UpsertSession(**session));
  host_->local_identity = "account:B";
  topo_->BeginSfuAttachWait(call_id);

  CallSfuAttachDetail attach;
  attach.call_id = call_id;
  attach.hop_peer_id = "12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR";
  attach.hop_multiaddr = "/ip4/1.2.3.4/tcp/443/p2p/12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR";
  dial_->force_dialable[attach.hop_peer_id] = true;

  ASSERT_TRUE(AttachToHop(call_id, attach));
  EXPECT_EQ(relay_->last_attach_session, call_id);
  EXPECT_EQ(relay_->last_attach_auth, call_id);
  EXPECT_EQ(relay_->last_quote.session_id, call_id);
  EXPECT_EQ(relay_->last_quote.participants, 4);
  EXPECT_EQ(relay_->last_quote.want_up_bps, 32'000 + 250'000) << "audio + low video";
  EXPECT_EQ(relay_->last_quote.want_down_bps, 3 * (32'000 + 250'000)) << "each of the other three";
  EXPECT_EQ(relay_->last_quote.video_levels, std::vector<uint8_t>{mesh::kDefaultVideoLevel});
  EXPECT_EQ(relay_->last_quote.video_parallel, 1);
}

TEST_F(CallHopPathTest, InboundAnnounceSubscribesWithoutRosterPeer) {
  // Samsung dogfood: SyncSfuSubscriptions peers=1 (roster missing Moto) while Moto TX'd.
  // Peer CallSfuAttach publisher_stream_id must still Subscribe.
  const std::string call_id = "call:announce-sub";
  SeedJoinedCall(call_id, {"account:A", "account:B"}, 1000); // only 2 Joined locally
  host_->local_identity = "account:B";
  relay_->started = true;

  CallHopPath::MediaRelayDeps deps;
  deps.relay = relay_.get();
  deps.dial = dial_.get();
  deps.prefer_local_as_hop = true;
  deps.local_advertise_multiaddrs = {"/ip4/10.0.0.1/tcp/1/p2p/" + relay_->local_peer_id};
  SetRelayDeps(std::move(deps));

  CallSfuAttachDetail self;
  self.call_id = call_id;
  self.hop_peer_id = relay_->local_peer_id;
  self.hop_multiaddr = "/ip4/10.0.0.1/tcp/1/p2p/" + relay_->local_peer_id;
  self.publisher_stream_id = PublisherStreamIdForIdentity("account:A");
  ASSERT_TRUE(AttachToHop(call_id, self)) << "self hop attach";
  ASSERT_TRUE(topo_->IsSfuAttached());

  const uint32_t moto_stream = PublisherStreamIdForIdentity("account:xaug44GAhFLCTTHR");
  CallSfuAttachDetail announce;
  announce.call_id = call_id;
  announce.hop_peer_id = relay_->local_peer_id;
  announce.hop_multiaddr = self.hop_multiaddr;
  announce.publisher_stream_id = moto_stream;
  ASSERT_TRUE(topo_->OnInboundSfuAttach(call_id, announce));

  bool got_moto = false;
  for (uint32_t s : relay_->subscribed_streams) {
    if (s == moto_stream) {
      got_moto = true;
      break;
    }
  }
  EXPECT_TRUE(got_moto) << "must Subscribe announced publisher even when not in Joined roster";
}

TEST_F(CallHopPathTest, GuestReattachOnTransportLost) {
  // Moto dogfood: mid-call hop CleanupParticipant left TX zombie / RX frozen with no recovery.
  AppRuntime::Initialize(MediaSessionsManualRuntimeConfig());
  AppRuntime::InitializeUI();

  const std::string call_id = "call:guest-reattach";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:B";
  relay_->started = true;
  relay_->local_peer_id = "12D3KooWLocalGuest";

  const std::string hop = "12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR";
  dial_->endpoints[hop] = "/ip4/1.2.3.4/tcp/443/p2p/" + hop;

  CallHopPath::MediaRelayDeps deps;
  deps.relay = relay_.get();
  deps.dial = dial_.get();
  deps.prefer_local_as_hop = false;
  SetRelayDeps(std::move(deps));
  ASSERT_EQ(relay_->session_end_observers.size(), 1u) << "SetMediaRelayDeps must watch relay session ends";

  CallSfuAttachDetail attach;
  attach.call_id = call_id;
  attach.hop_peer_id = hop;
  attach.hop_multiaddr = dial_->endpoints[hop];
  ASSERT_TRUE(AttachToHop(call_id, attach));
  ASSERT_TRUE(topo_->IsSfuAttached());
  const int attaches_after_first = relay_->attach_calls;
  const int quotes_after_first = relay_->quote_calls;
  EXPECT_GE(attaches_after_first, 1);
  EXPECT_GE(relay_->reader_starts, 1);

  relay_->FireSessionEnd();
  AppRuntime::RunUIAndOwnerTasks();

  bool reattached = false;
  for (int i = 0; i < 200; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    if (relay_->attach_calls > attaches_after_first) {
      reattached = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  AppRuntime::RunUIAndOwnerTasks();
  EXPECT_TRUE(reattached) << "guest duplex loss must re-AcceptAndAttach";
  EXPECT_GT(relay_->quote_calls, quotes_after_first);
  EXPECT_GT(relay_->reader_starts, 1);
  EXPECT_TRUE(topo_->IsSfuAttached());

  AppRuntime::Shutdown();
  AppRuntime::ShutdownUI();
}

// #888: the group path re-judges its adaptation on every liveness tick, not only at an attach, a quote or a camera
// switch: a change of the path's pressure reaches the engine within a tick or two. (Before, a decision made at the
// attach held until the next quote, so a passing reading at the attach could keep video off for the whole call.)
TEST_F(CallHopPathTest, TheLivenessTickReappliesAdaptationWhenThePathChanges) {
  AppRuntime::Initialize(MediaSessionsManualRuntimeConfig());
  AppRuntime::InitializeUI();

  const std::string call_id = "call:adaptation-tick";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:B";
  relay_->started = true;
  relay_->local_peer_id = "12D3KooWLocalGuest";
  const std::string hop = "12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR";
  dial_->endpoints[hop] = "/ip4/1.2.3.4/tcp/443/p2p/" + hop;
  CallHopPath::MediaRelayDeps deps;
  deps.relay = relay_.get();
  deps.dial = dial_.get();
  deps.prefer_local_as_hop = false;
  SetRelayDeps(std::move(deps));

  CallSfuAttachDetail attach;
  attach.call_id = call_id;
  attach.hop_peer_id = hop;
  attach.hop_multiaddr = dial_->endpoints[hop];
  ASSERT_TRUE(AttachToHop(call_id, attach));
  ASSERT_TRUE(topo_->IsSfuAttached());
  AppRuntime::RunUIAndOwnerTasks();
  const int64_t clear_bps = media_->HealthSnapshot().opus_target_bps;
  ASSERT_GT(clear_bps, 0) << "the attach applied the adaptation";
  const int quotes = relay_->quote_calls;

  relay_->path_pressure = 0.95; // the hop starts dropping: nothing else happens (no quote, no attach, no camera)
  bool lowered = false;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (!lowered && std::chrono::steady_clock::now() < deadline) {
    AppRuntime::RunUIAndOwnerTasks();
    lowered = media_->HealthSnapshot().opus_target_bps < clear_bps;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  EXPECT_TRUE(lowered) << "the pressure never reached the engine without a quote";
  EXPECT_EQ(relay_->quote_calls, quotes) << "it came from the tick, not from a new quote";

  AppRuntime::Shutdown();
  AppRuntime::ShutdownUI();
}

// live-sessions S2: the attach wait counts on the group path's clock (its owner's): on a manual clock, an unattached
// call gives up exactly kSfuAttachWaitDefaultMs after the wait began, however little real time passed.
TEST_F(CallHopPathTest, TheAttachWaitEndsOnThePathsClock) {
  AppRuntime::Initialize(MediaSessionsManualRuntimeConfig());
  AppRuntime::InitializeUI();
  path_clock_ = &manual_clock_;
  const std::string call_id = "call:attach-wait-clock";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:C";

  OnCallsOwner([&] { topo_->BeginSfuAttachWait(call_id); });
  manual_clock_.Advance(kSfuAttachWaitDefaultMs - 1);
  OnCallsOwner([&] { topo_->PollPendingSfuAttach(); });
  AppRuntime::RunUIAndOwnerTasks();
  EXPECT_TRUE(topo_->IsSfuAttachWaitActive()) << "1 ms short of the wait";
  EXPECT_TRUE(host_->leave_calls.empty());

  manual_clock_.Advance(1);
  OnCallsOwner([&] { topo_->PollPendingSfuAttach(); });
  AppRuntime::RunUIAndOwnerTasks();
  EXPECT_FALSE(topo_->IsSfuAttachWaitActive());
  EXPECT_EQ(host_->leave_calls, std::vector<std::string>{call_id}) << "no hop in time: the call is left";

  AppRuntime::Shutdown();
  AppRuntime::ShutdownUI();
}

// V003 / V067: a guest that reattached seals with the call's key as it rotates. The reattach makes a fresh ring live
// (the rotations reach it); the engine's send function, built at the first attach, sealed with that attach's ring,
// so after the previous epoch's grace nobody opened the guest's frames and it was dropped as gone.
TEST_F(CallHopPathTest, AReattachedGuestSealsWithTheRotatedKey) {
  AppRuntime::Initialize(MediaSessionsManualRuntimeConfig());
  AppRuntime::InitializeUI();

  const std::string call_id = "call:guest-reattach-rotates";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:B";
  relay_->started = true;
  relay_->local_peer_id = "12D3KooWLocalGuest";

  const std::string hop = "12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR";
  dial_->endpoints[hop] = "/ip4/1.2.3.4/tcp/443/p2p/" + hop;

  CallHopPath::MediaRelayDeps deps;
  deps.relay = relay_.get();
  deps.dial = dial_.get();
  deps.prefer_local_as_hop = false;
  SetRelayDeps(std::move(deps));

  CallSfuAttachDetail attach;
  attach.call_id = call_id;
  attach.hop_peer_id = hop;
  attach.hop_multiaddr = dial_->endpoints[hop];
  ASSERT_TRUE(AttachToHop(call_id, attach));
  ASSERT_TRUE(topo_->IsSfuAttached());

  const auto run_until = [](const std::function<bool()>& done, std::chrono::milliseconds budget) {
    const auto deadline = std::chrono::steady_clock::now() + budget;
    while (std::chrono::steady_clock::now() < deadline) {
      AppRuntime::RunUIAndOwnerTasks();
      if (done()) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
  };

  // The relay transport goes; the guest reattaches (CompleteGuestReattach starts the frame reader again).
  const int reader_starts = relay_->reader_starts;
  relay_->Detach();
  relay_->FireSessionEnd();
  ASSERT_TRUE(run_until([&] { return relay_->reader_starts > reader_starts && relay_->IsAttached(); },
                        std::chrono::seconds(10)))
      << "the guest reattaches";

  // A member leaves: the key rotates (V003), taken from its minter.
  auto rotated = keys_->GenerateEpochKey();
  ASSERT_TRUE(rotated);
  ASSERT_TRUE(keys_->PutEpochKey(call_id, 2, *rotated));
  auto session = sessions_->LoadSession(call_id);
  ASSERT_TRUE(session && session->has_value());
  (*session)->media_epoch = 2;
  ASSERT_TRUE(sessions_->UpsertSession(**session));
  topo_->OnMediaKeyInstalled(call_id, CallMediaKeyOrigin::Taken);

  // Every frame the engine sends from now on opens under epoch 2 (the others hold it; epoch 1 ends with its grace).
  const size_t from = relay_->SentFrames().size();
  const auto opens_under_epoch_2 = [&](const mesh::MediaDataFrame& frame) {
    return static_cast<bool>(mesh::OpenMediaFrame(*rotated, CallMediaSfuContext(call_id), 2, frame));
  };
  std::vector<mesh::MediaDataFrame> sent;
  ASSERT_TRUE(run_until(
      [&] {
        sent = relay_->SentFrames(from);
        return sent.size() >= 5;
      },
      std::chrono::seconds(10)))
      << "the engine keeps sending";
  // The first may have been sealed on the capture thread just before the rotation landed.
  EXPECT_TRUE(std::all_of(sent.begin() + 1, sent.end(), opens_under_epoch_2))
      << std::count_if(sent.begin() + 1, sent.end(), opens_under_epoch_2) << " of " << (sent.size() - 1)
      << " frames sent after the rotation opened under epoch 2";

  media_->Stop();
  AppRuntime::Shutdown();
  AppRuntime::ShutdownUI();
}

// L015 rewire (SessionMesh::RefreshMeshCapabilities, mesh stop): the stack clears the device's relay deps, then the
// mesh frees the relay client and wires a new one — while a group call's engine keeps sending on its capture thread.
// Once the deps are cleared no frame may reach the old client (TSan: the send function read the deps' raw pointer
// as the owner cleared it, then sent on the freed client).
TEST_F(CallHopPathTest, TheHopSendsNothingToARelayClientTheMeshLetGo) {
  AppRuntime::Initialize(MediaSessionsManualRuntimeConfig());
  AppRuntime::InitializeUI();

  const std::string call_id = "call:relay-rewired";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:B";
  relay_->started = true;
  relay_->local_peer_id = "12D3KooWLocalGuest";

  const std::string hop = "12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR";
  dial_->endpoints[hop] = "/ip4/1.2.3.4/tcp/443/p2p/" + hop;

  CallHopPath::MediaRelayDeps deps;
  deps.relay = relay_.get();
  deps.dial = dial_.get();
  deps.prefer_local_as_hop = false;
  SetRelayDeps(deps);

  CallSfuAttachDetail attach;
  attach.call_id = call_id;
  attach.hop_peer_id = hop;
  attach.hop_multiaddr = dial_->endpoints[hop];
  ASSERT_TRUE(AttachToHop(call_id, attach));

  const auto run_until = [](const std::function<bool()>& done, std::chrono::milliseconds budget) {
    const auto deadline = std::chrono::steady_clock::now() + budget;
    while (std::chrono::steady_clock::now() < deadline) {
      AppRuntime::RunUIAndOwnerTasks();
      if (done()) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
  };
  ASSERT_TRUE(run_until([&] { return relay_->SentFrames().size() >= 2; }, std::chrono::seconds(10)))
      << "the engine sends on the hop";

  // The stack lets go of the mesh objects (CallStack::DetachMeshMedia), then the mesh frees the client.
  SetRelayDeps({});
  relay_.reset();

  // The mesh wires a new client and the stack rebinds (RebindMeshMedia): the engine's frames go there.
  relay_ = std::make_unique<FakeMediaRelayClient>();
  deps.relay = relay_.get();
  SetRelayDeps(deps);
  EXPECT_TRUE(run_until([&] { return relay_->SentFrames().size() >= 2; }, std::chrono::seconds(10)))
      << "the hop sends on the client the mesh wired again";

  media_->Stop();
  AppRuntime::Shutdown();
  AppRuntime::ShutdownUI();
}

// Lab group_fourth_answers_late: on a remote hop, someone who answers after the SoftMigrate fan-out must
// be told the hop — by the call's owner, once — or they wait out the attach wait and leave.
class LateJoinerOnRemoteHopTest : public CallHopPathTest {
protected:
  /** The local device (`local`) attached to a remote hop in a call of A, B, C; then D's accept arrives. */
  size_t SfuAttachFanoutsAfterLateAccept(const std::string& local) {
    AppRuntime::Initialize(MediaSessionsManualRuntimeConfig());
    AppRuntime::InitializeUI();
    const std::string call_id = "call:late-joiner";
    SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
    host_->local_identity = local;
    relay_->started = true;
    relay_->local_peer_id = "12D3KooWLocalGuest";
    dial_->endpoints[kHop] = "/ip4/1.2.3.4/tcp/443/p2p/" + kHop;
    CallHopPath::MediaRelayDeps deps;
    deps.relay = relay_.get();
    deps.dial = dial_.get();
    deps.prefer_local_as_hop = false;
    SetRelayDeps(std::move(deps));
    CallSfuAttachDetail attach;
    attach.call_id = call_id;
    attach.hop_peer_id = kHop;
    attach.hop_multiaddr = dial_->endpoints[kHop];
    EXPECT_TRUE(AttachToHop(call_id, attach));
    AppRuntime::RunUIAndOwnerTasks();
    host_->fanouts.clear();

    CallParticipant late;
    late.call_id = call_id;
    late.identity = "account:D";
    late.state = CallParticipantState::Joined;
    late.joined_at = 5000;
    EXPECT_TRUE(sessions_->UpsertParticipant(late));
    TellSessionsWhoIsIn();
    EXPECT_TRUE(topo_->OnRemoteAcceptJoined(call_id, 4, "account:D"));
    AppRuntime::RunUIAndOwnerTasks();
    size_t told = 0;
    for (const auto& f : host_->fanouts) {
      if (f.type != CallControlType::CallSfuAttach) {
        continue;
      }
      auto decoded = CallControlCodec::DecodeSfuAttach(f.detail_json);
      EXPECT_TRUE(decoded);
      if (decoded && decoded->hop_peer_id == kHop) {
        ++told;
      }
    }
    AppRuntime::Shutdown();
    AppRuntime::ShutdownUI();
    return told;
  }

  const std::string kHop = "12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR";
};

TEST_F(LateJoinerOnRemoteHopTest, OwnerTellsTheLateJoinerTheHop) {
  EXPECT_GE(SfuAttachFanoutsAfterLateAccept("account:A"), 1u)
      << "the owner (earliest joined) must re-announce the remote hop to a late joiner";
}

TEST_F(LateJoinerOnRemoteHopTest, OtherMembersDoNotAlsoAnnounce) {
  EXPECT_EQ(SfuAttachFanoutsAfterLateAccept("account:B"), 0u) << "one sender per late join: the owner";
}

// Lab group_call_on_the_road: a phone spent its quick reattach attempts in a dead zone and, its
// network coming back without moving (no OnLocalNetworkMoved), never tried again — out of the call
// for good. A guest keeps trying at a steady pace while the call is on the hop.
TEST_F(CallHopPathTest, GuestKeepsReattachingPastQuickAttempts) {
  AppRuntime::Initialize(MediaSessionsManualRuntimeConfig());
  AppRuntime::InitializeUI();

  const std::string call_id = "call:guest-dead-zone";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:B";
  relay_->started = true;
  relay_->local_peer_id = "12D3KooWLocalGuest";

  const std::string hop = "12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR";
  dial_->endpoints[hop] = "/ip4/1.2.3.4/tcp/443/p2p/" + hop;

  CallHopPath::MediaRelayDeps deps;
  deps.relay = relay_.get();
  deps.dial = dial_.get();
  deps.prefer_local_as_hop = false;
  SetRelayDeps(std::move(deps));

  CallSfuAttachDetail attach;
  attach.call_id = call_id;
  attach.hop_peer_id = hop;
  attach.hop_multiaddr = dial_->endpoints[hop];
  ASSERT_TRUE(AttachToHop(call_id, attach));
  const int attaches_after_first = relay_->attach_calls;

  const auto run_until = [](const std::function<bool()>& done, std::chrono::milliseconds budget) {
    const auto deadline = std::chrono::steady_clock::now() + budget;
    while (std::chrono::steady_clock::now() < deadline) {
      AppRuntime::RunUIAndOwnerTasks();
      if (done()) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
  };

  // A dead zone: the transport is gone and every attach fails.
  relay_->attach_ok = false;
  relay_->Detach();
  relay_->FireSessionEnd();
  const int quick = CallLivePolicy::kGuestReattachQuickAttempts;
  ASSERT_TRUE(run_until([&] { return relay_->attach_calls >= attaches_after_first + quick; }, std::chrono::seconds(5)))
      << "the quick attempts";

  // Coverage is back on the same network: no move, the guest must still get back on the hop.
  relay_->attach_ok = true;
  EXPECT_TRUE(run_until([&] { return relay_->IsAttached(); },
                        CallLivePolicy::kGuestReattachSlowRetry + std::chrono::seconds(4)))
      << "a guest whose quick attempts are spent must keep trying while the call is on the hop";
  EXPECT_GT(relay_->attach_calls, attaches_after_first + quick);
  EXPECT_TRUE(topo_->IsSfuAttached());

  AppRuntime::Shutdown();
  AppRuntime::ShutdownUI();
}

// Our own hop migrations and leaves replace / detach the relay session too: only a dead transport
// may trigger the guest reattach.
TEST_F(CallHopPathTest, RelaySessionReplacedOrDetachedDoesNotReattach) {
  AppRuntime::Initialize(MediaSessionsManualRuntimeConfig());
  AppRuntime::InitializeUI();

  const std::string call_id = "call:guest-replaced";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:B";
  relay_->started = true;
  relay_->local_peer_id = "12D3KooWLocalGuest";

  const std::string hop = "12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR";
  dial_->endpoints[hop] = "/ip4/1.2.3.4/tcp/443/p2p/" + hop;

  CallHopPath::MediaRelayDeps deps;
  deps.relay = relay_.get();
  deps.dial = dial_.get();
  deps.prefer_local_as_hop = false;
  SetRelayDeps(std::move(deps));

  CallSfuAttachDetail attach;
  attach.call_id = call_id;
  attach.hop_peer_id = hop;
  attach.hop_multiaddr = dial_->endpoints[hop];
  ASSERT_TRUE(AttachToHop(call_id, attach));
  const int attaches = relay_->attach_calls;

  relay_->FireSessionEnd(mesh::MediaRelayClientLoss::Replaced);
  relay_->FireSessionEnd(mesh::MediaRelayClientLoss::Detached);
  for (int i = 0; i < 20; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT_EQ(relay_->attach_calls, attaches);

  AppRuntime::Shutdown();
  AppRuntime::ShutdownUI();
}

// The observer follows the deps: swapping or clearing them unwatches the old relay (mesh stop
// clears them before the relay goes), and a notice queued for a destroyed topology is dropped.
TEST_F(CallHopPathTest, RelaySessionObserverFollowsDepsAndLifetime) {
  UseCall("call:relay-watch");
  AppRuntime::Initialize(MediaSessionsManualRuntimeConfig());
  AppRuntime::InitializeUI();

  CallHopPath::MediaRelayDeps deps;
  deps.relay = relay_.get();
  SetRelayDeps(deps);
  SetRelayDeps(deps);
  EXPECT_EQ(relay_->session_end_observers.size(), 1u) << "re-set must not stack observers";
  SetRelayDeps({});
  EXPECT_TRUE(relay_->session_end_observers.empty());

  SetRelayDeps(deps);
  ASSERT_EQ(relay_->session_end_observers.size(), 1u);
  topo_->SetHopArmingPorts({});
  topo_.reset();
  relay_->FireSessionEnd();         // left registered: the relay may already be gone at our destruction
  AppRuntime::RunUIAndOwnerTasks(); // ASan: must not reach the destroyed topology

  AppRuntime::Shutdown();
  AppRuntime::ShutdownUI();
}

TEST_F(CallHopPathTest, DuplicateInboundSfuAttachDoesNotReAcceptAndAttach) {
  // Dogfood: guest heard audio but UI stayed Connecting; media_health RX stalled while
  // AcceptAndAttach/StartDuplex repeated ~every 8s (CallSfuAttach fan-out / publisher announce).
  // Once live on a hop, duplicate inbound attach must no-op (no second AcceptAndAttach) and
  // clear media activity so chrome can leave Connecting.
  AppRuntime::Initialize(MediaSessionsManualRuntimeConfig());
  AppRuntime::InitializeUI();

  const std::string call_id = "call:dup-inbound-attach";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:B";
  relay_->started = true;

  const std::string hop = "12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR";
  dial_->endpoints[hop] = "/ip4/1.2.3.4/tcp/443/p2p/" + hop;
  dial_->force_dialable[hop] = true;

  CallHopPath::MediaRelayDeps deps;
  deps.relay = relay_.get();
  deps.dial = dial_.get();
  deps.prefer_local_as_hop = false;
  SetRelayDeps(std::move(deps));

  CallSfuAttachDetail attach;
  attach.call_id = call_id;
  attach.hop_peer_id = hop;
  attach.hop_multiaddr = dial_->endpoints[hop];
  attach.publisher_stream_id = PublisherStreamIdForIdentity("account:A");

  ASSERT_TRUE(topo_->OnInboundSfuAttach(call_id, attach));
  bool attached = false;
  for (int i = 0; i < 200; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    if (topo_->IsSfuAttached()) {
      attached = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  AppRuntime::RunUIAndOwnerTasks();
  ASSERT_TRUE(attached);
  const int attaches_after_first = relay_->attach_calls;
  ASSERT_GE(attaches_after_first, 1);
  host_->media_activity = "Connecting…";

  // Publisher announce / SoftMigrate re-fan-out of the same hop.
  ASSERT_TRUE(topo_->OnInboundSfuAttach(call_id, attach));
  AppRuntime::RunUIAndOwnerTasks();
  EXPECT_EQ(relay_->attach_calls, attaches_after_first) << "duplicate CallSfuAttach must not AcceptAndAttach again";
  EXPECT_TRUE(topo_->IsSfuAttached());
  EXPECT_TRUE(host_->media_activity.empty()) << "must clear Connecting chrome once duplex is live";

  // Explicit AttachLocalToSfu of same hop must also no-op.
  ASSERT_TRUE(AttachToHop(call_id, attach));
  EXPECT_EQ(relay_->attach_calls, attaches_after_first);

  AppRuntime::Shutdown();
  AppRuntime::ShutdownUI();
}

TEST_F(CallHopPathTest, LeftoverMediaCallIdDoesNotBlockNewCallInboundAttach) {
  // Dogfood cbe535: End left MediaEngine on call:old. With V036 MediaSeat, End/Leave must
  // Release the seat; leftover engine ActiveCallId must not veto call:new attach.
  AppRuntime::Initialize(MediaSessionsManualRuntimeConfig());
  AppRuntime::InitializeUI();

  const std::string old_id = "call:leftover-old";
  UseCall(old_id);
  LiveMediaClaim seat;
  topo_->SetSeatPorts(TestTopologySeatPorts(&seat));
  host_->call_media.BindMediaResources(media_port_.get(), &seat);

  const std::string new_id = "call:leftover-new";
  SeedJoinedCall(old_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:B";
  relay_->started = true;

  const std::string hop = "12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR";
  dial_->endpoints[hop] = "/ip4/1.2.3.4/tcp/443/p2p/" + hop;
  dial_->force_dialable[hop] = true;

  CallHopPath::MediaRelayDeps deps;
  deps.relay = relay_.get();
  deps.dial = dial_.get();
  deps.prefer_local_as_hop = false;
  SetRelayDeps(std::move(deps));

  CallSfuAttachDetail old_attach;
  old_attach.call_id = old_id;
  old_attach.hop_peer_id = hop;
  old_attach.hop_multiaddr = dial_->endpoints[hop];
  old_attach.publisher_stream_id = PublisherStreamIdForIdentity("account:A");

  ASSERT_TRUE(topo_->OnInboundSfuAttach(old_id, old_attach));
  bool attached = false;
  for (int i = 0; i < 200; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    if (topo_->IsSfuAttached() && media_->ActiveSessionId() == old_id) {
      attached = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  AppRuntime::RunUIAndOwnerTasks();
  ASSERT_TRUE(attached) << "prime leftover SFU on call:old";
  EXPECT_TRUE(seat.IsBound(old_id));
  const int attaches_old = relay_->attach_calls;

  // End disk session + Release seat (Leave/EndCallLocal path). Engine may still hold call:old
  // if Stop was skipped — seat bind clear is what unblocks call:new. call:new has its own group path.
  auto old_session = sessions_->LoadSession(old_id);
  ASSERT_TRUE(old_session && old_session->has_value());
  (**old_session).state = CallSessionState::Ended;
  ASSERT_TRUE(sessions_->UpsertSession(**old_session));
  seat.Release(old_id);
  EXPECT_TRUE(seat.BoundSessionId().empty());
  EXPECT_EQ(media_->ActiveSessionId(), old_id) << "engine leftover without Stop is the dogfood case";

  SeedJoinedCall(new_id, {"account:A", "account:B", "account:C"}, 2000);
  CallsLoopbackOutbox<HopPathEvent> new_events{[](HopPathEvent&) {}};
  std::unique_ptr<CallHopPath> new_topo = BuildTopology(new_id, new_events.Get());
  CallsLoopbackOutbox<HopPathEvent> routed{[&new_topo](HopPathEvent& event) { new_topo->Handle(event); }};
  new_topo->SetOutbox(routed.Get());
  new_topo->SetSeatPorts(TestTopologySeatPorts(&seat));

  CallSfuAttachDetail new_attach = old_attach;
  new_attach.call_id = new_id;
  ASSERT_TRUE(new_topo->OnInboundSfuAttach(new_id, new_attach));

  bool new_attached = false;
  for (int i = 0; i < 200; ++i) {
    AppRuntime::RunUIAndOwnerTasks();
    if (media_->ActiveSessionId() == new_id) {
      new_attached = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  AppRuntime::RunUIAndOwnerTasks();
  EXPECT_TRUE(new_attached) << "CallSfuAttach for call:new must not be vetoed by leftover media";
  EXPECT_GT(relay_->attach_calls, attaches_old);
  EXPECT_TRUE(seat.IsBound(new_id));

  media_->Stop(); // the capture thread runs the new path's send fn
  AppRuntime::Shutdown();
  AppRuntime::ShutdownUI();
  new_topo.reset();
}

// V067 (and #617's follow-up): whoever leaves the call — a leave, a removal, or taken as gone — their stream goes from
// the hop path and the engine: no track left concealing a stream nobody sends, and what the hop still forwards of it
// is dropped.
TEST_F(CallHopPathTest, AGoneParticipantsStreamIsLetGo) {
  const std::string call_id = "call:gone-stream";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:B";
  relay_->started = true;
  CallHopPath::MediaRelayDeps deps;
  deps.relay = relay_.get();
  deps.dial = dial_.get();
  deps.prefer_local_as_hop = true;
  deps.local_advertise_multiaddrs = {"/ip4/10.0.0.1/tcp/1/p2p/" + relay_->local_peer_id};
  SetRelayDeps(std::move(deps));
  CallSfuAttachDetail self;
  self.call_id = call_id;
  self.hop_peer_id = relay_->local_peer_id;
  self.hop_multiaddr = "/ip4/10.0.0.1/tcp/1/p2p/" + relay_->local_peer_id;
  self.publisher_stream_id = PublisherStreamIdForIdentity("account:B");
  ASSERT_TRUE(AttachToHop(call_id, self)) << "self hop attach";
  ASSERT_TRUE(relay_->frames_to_us);
  auto key = keys_->LoadEpochKey(call_id, 1);
  ASSERT_TRUE(key && key->has_value());

  const uint32_t a = PublisherStreamIdForIdentity("account:A");
  const uint32_t c = PublisherStreamIdForIdentity("account:C");
  uint32_t seq = 0;
  const auto frame_from = [&](const uint32_t stream) {
    mesh::MediaDataFrame frame;
    frame.stream_id = stream;
    frame.channel_id = mesh::kMediaChannelAudio;
    frame.seq = ++seq;
    frame.instance = 0x77;
    frame.capture_ts = seq * 40;
    // One Opus TOC byte: a frame with no audio in it (a silent sender's, as far as the track is concerned).
    EXPECT_TRUE(mesh::SealMediaFrame(**key, CallMediaSfuContext(call_id), 1, frame, std::vector<uint8_t>{0xF8}));
    relay_->frames_to_us(frame);
  };
  const auto engine_streams = [&] {
    std::vector<uint32_t> ids;
    for (const MediaStreamHealth& stream : media_->HealthSnapshot().streams) {
      ids.push_back(stream.stream_id);
    }
    std::sort(ids.begin(), ids.end());
    return ids;
  };
  frame_from(a);
  frame_from(c);
  std::vector<uint32_t> both = {a, c};
  std::sort(both.begin(), both.end());
  ASSERT_EQ(engine_streams(), both) << "both publishers heard";
  for (const LiveParticipantView& person : live_sessions_[call_id]->View().participants) {
    EXPECT_FALSE(person.quiet) << person.id;
  }

  topo_->OnParticipantGone(call_id, "account:A");
  EXPECT_EQ(engine_streams(), std::vector<uint32_t>{c}) << "A's stream is let go at once";
  frame_from(a); // the hop still forwards what it had
  frame_from(c);
  EXPECT_EQ(engine_streams(), std::vector<uint32_t>{c}) << "and nothing of it comes back";
  topo_->OnParticipantGone(call_id, "account:B");
  EXPECT_TRUE(topo_->IsSfuAttached()) << "never our own publisher";
}

// A roster from the key's coordinator (or any way the workflow does not report as a leave) can take someone out of
// the call: the participant watch sees them no longer joined and their stream goes all the same.
TEST_F(CallHopPathTest, SomeoneOutOfTheRosterLosesTheirStreamAtTheNextStep) {
  AppRuntime::Initialize(MediaSessionsManualRuntimeConfig()); // the watch's timer runs on the owner's queue
  AppRuntime::InitializeUI();
  const std::string call_id = "call:roster-left";
  SeedJoinedCall(call_id, {"account:A", "account:B", "account:C"}, 1000);
  host_->local_identity = "account:B";
  relay_->started = true;
  CallHopPath::MediaRelayDeps deps;
  deps.relay = relay_.get();
  deps.dial = dial_.get();
  deps.prefer_local_as_hop = true;
  deps.local_advertise_multiaddrs = {"/ip4/10.0.0.1/tcp/1/p2p/" + relay_->local_peer_id};
  SetRelayDeps(std::move(deps));
  CallSfuAttachDetail self;
  self.call_id = call_id;
  self.hop_peer_id = relay_->local_peer_id;
  self.hop_multiaddr = "/ip4/10.0.0.1/tcp/1/p2p/" + relay_->local_peer_id;
  self.publisher_stream_id = PublisherStreamIdForIdentity("account:B");
  Roe<void> attached = Error("not run");
  // On the owner, as the session manager runs it: the call's live session starts the engine there (LS002).
  AppRuntime::RunAndWait(kMediaSessionsOwner, [&] { attached = AttachToHop(call_id, self); });
  ASSERT_TRUE(attached);
  auto key = keys_->LoadEpochKey(call_id, 1);
  ASSERT_TRUE(key && key->has_value());
  const uint32_t c = PublisherStreamIdForIdentity("account:C");
  mesh::MediaDataFrame frame;
  frame.stream_id = c;
  frame.channel_id = mesh::kMediaChannelAudio;
  frame.seq = 1;
  frame.instance = 0x77;
  ASSERT_TRUE(mesh::SealMediaFrame(**key, CallMediaSfuContext(call_id), 1, frame, std::vector<uint8_t>{0xF8}));
  relay_->frames_to_us(frame);
  const auto holds_c = [&] {
    for (const MediaStreamHealth& stream : media_->HealthSnapshot().streams) {
      if (stream.stream_id == c) {
        return true;
      }
    }
    return false;
  };
  ASSERT_TRUE(holds_c());
  // The owner's queue runs while the test waits (as AwaitFlow does).
  const auto park = [](const std::function<bool()>& done, const std::chrono::milliseconds budget) {
    std::function<void()> pump;
    if (AppRuntime::CurrentlyOnUI()) {
      pump = []() {
        AppRuntime::RunUIAndOwnerTasks();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      };
    }
    mesh::AmpParkUntil(done, std::chrono::steady_clock::now() + budget, pump);
  };
  // Let the watch see C joined once (it steps every second), then the roster says C left.
  park([] { return false; }, std::chrono::milliseconds(kParticipantLivenessStepMs + 300));
  CallParticipant left;
  left.call_id = call_id;
  left.identity = "account:C";
  left.state = CallParticipantState::Left;
  ASSERT_TRUE(sessions_->UpsertParticipant(left));
  TellSessionsWhoIsIn();
  park([&] { return !holds_c(); }, std::chrono::milliseconds(3 * kParticipantLivenessStepMs));
  EXPECT_FALSE(holds_c()) << "C's stream outlived C in the call";
}

} // namespace
} // namespace pbr
