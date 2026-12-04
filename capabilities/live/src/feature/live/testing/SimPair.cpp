#include "feature/live/testing/SimPair.h"

#include <utility>

namespace pbr::live_testing {
namespace {

using LinkErr = mesh::IChatPeerLinks::Err;
using LinkFailure = mesh::IChatPeerLinks::Failure;

/** Two one-way delays: a handshake, a request and its answer. */
int64_t RoundTrip(const SimNet& net, const std::string& a, const std::string& b, SimPathKind kind) {
  return 2 * net.DelayMs(a, b, kind);
}

const char* LinkKindName(LiveLinkKind kind) {
  switch (kind) {
    case LiveLinkKind::Direct:
      return "direct";
    case LiveLinkKind::Relayed:
      return "relayed";
    case LiveLinkKind::Unknown:
      break;
  }
  return "unknown";
}

/** `done` runs once: its answer or its timeout. */
struct OnceDone {
  std::function<void(Roe<void>)> done;
  bool fired = false;
  void Fire(Roe<void> result) {
    if (!fired && done) {
      fired = true;
      done(std::move(result));
    }
  }
};

} // namespace

// --- SimDial -----------------------------------------------------------------------------------------------------

SimDial::SimDial(SimNet& net, std::string name, SimMeshTiming timing)
    : net_(net), name_(std::move(name)), timing_(timing) {}

SimDial::~SimDial() {
  alive_.reset();
}

Roe<void> SimDial::RegisterEndpoint(const std::string& peer_key, const std::string& multiaddr) {
  registered_[peer_key] = multiaddr;
  return {};
}

void SimDial::SetDialable(const std::string& peer_key) {
  const std::string peer = net_.EndpointOf(peer_key);
  registered_[peer_key] = "/ip4/" + net_.AddressOf(peer) + "/udp/4001/p2p/" + net_.PeerIdOf(peer);
}

bool SimDial::IsDialable(const std::string& peer_key) const {
  return registered_.count(peer_key) > 0 || IsConnected(peer_key);
}

bool SimDial::IsConnected(const std::string& peer_key) const {
  return IsConnectedDirect(peer_key) || IsConnectedRelayed(peer_key);
}

bool SimDial::IsConnectedDirect(const std::string& peer_key) const {
  const std::string peer = net_.EndpointOf(peer_key);
  return !peer.empty() && net_.Associated(name_, peer, SimPathKind::Direct);
}

bool SimDial::IsConnectedRelayed(const std::string& peer_key) const {
  const std::string peer = net_.EndpointOf(peer_key);
  return !peer.empty() && net_.Associated(name_, peer, SimPathKind::Relayed);
}

bool SimDial::HasPeerCircuitHop(const std::string& peer_key) const {
  return IsConnectedRelayed(peer_key);
}

void SimDial::EnsureAssociation(const std::string& peer_key, mesh::IChatPeerLinks::LinkCb on_done) {
  ++dials_;
  const std::string peer = net_.EndpointOf(peer_key);
  auto lane = net_.Sim().Lane();
  if (!peer.empty() && net_.Associated(name_, peer, SimPathKind::Direct)) {
    lane->Post([on_done = std::move(on_done)]() {
      if (on_done) {
        on_done({});
      }
    });
    return;
  }
  const bool reachable =
      !peer.empty() && net_.LinkUp(name_, peer, SimPathKind::Direct) && net_.NatBetween(name_, peer) == SimNat::Open;
  std::weak_ptr<bool> alive = alive_;
  if (!reachable) {
    lane->PostAfter(std::chrono::milliseconds(timing_.dial_timeout_ms),
                    [this, alive, peer_key, on_done = std::move(on_done)]() {
                      if (alive.lock()) {
                        net_.Sim().Note(name_, "dial " + peer_key + " timed out");
                      }
                      if (on_done) {
                        on_done(LinkFailure::Of(LinkErr::DialTimeout, "sim: dial timed out"));
                      }
                    });
    return;
  }
  lane->PostAfter(std::chrono::milliseconds(RoundTrip(net_, name_, peer, SimPathKind::Direct)),
                  [this, alive, peer, on_done = std::move(on_done)]() {
                    if (!alive.lock()) {
                      return;
                    }
                    if (!net_.LinkUp(name_, peer, SimPathKind::Direct)) {
                      if (on_done) {
                        on_done(LinkFailure::Of(LinkErr::HandshakeFailed, "sim: the path went during the dial"));
                      }
                      return;
                    }
                    net_.SetAssociated(name_, peer, SimPathKind::Direct, true);
                    net_.Sim().Note(name_, "dialed " + peer);
                    if (on_done) {
                      on_done({});
                    }
                  });
}

std::optional<std::string> SimDial::PreferredMultiaddr(const std::string& peer_key) const {
  if (auto it = registered_.find(peer_key); it != registered_.end()) {
    return it->second;
  }
  const std::string peer = net_.EndpointOf(peer_key);
  if (peer.empty()) {
    return std::nullopt;
  }
  return "/ip4/" + net_.AddressOf(peer) + "/udp/4001/p2p/" + net_.PeerIdOf(peer);
}

void SimDial::DropLink(const std::string& peer_key) {
  if (const std::string peer = net_.EndpointOf(peer_key); !peer.empty()) {
    net_.SetAssociated(name_, peer, SimPathKind::Direct, false);
  }
}

void SimDial::ClearPeerCircuitHop(const std::string& peer_key) {
  if (const std::string peer = net_.EndpointOf(peer_key); !peer.empty()) {
    net_.SetAssociated(name_, peer, SimPathKind::Relayed, false);
  }
}

// --- SimCircuitReach ---------------------------------------------------------------------------------------------

SimCircuitReach::SimCircuitReach(SimNet& net, std::string name, SimMeshTiming timing)
    : net_(net), name_(std::move(name)), timing_(timing) {}

SimCircuitReach::~SimCircuitReach() {
  alive_.reset();
}

mesh::CircuitReachRoe SimCircuitReach::TryEnsureHopReachable(const std::string& hop_peer_id) {
  const std::string hop = net_.EndpointOf(hop_peer_id);
  if (!hop.empty() && net_.LinkUp(name_, hop, SimPathKind::Direct)) {
    return {};
  }
  return mesh::CircuitReachFailure::Of(mesh::CircuitReachErr::TargetUnreachable, "sim: no path to the hop");
}

void SimCircuitReach::TryEnsureHopReachableAsync(const std::string& hop_peer_id, mesh::CircuitReachDone on_done) {
  const std::string hop = net_.EndpointOf(hop_peer_id);
  const int64_t delay = hop.empty() ? timing_.reach_timeout_ms : RoundTrip(net_, name_, hop, SimPathKind::Direct);
  std::weak_ptr<bool> alive = alive_;
  net_.Sim().Lane()->PostAfter(std::chrono::milliseconds(delay),
                               [this, alive, hop_peer_id, on_done = std::move(on_done)]() {
                                 if (alive.lock() && on_done) {
                                   on_done(TryEnsureHopReachable(hop_peer_id));
                                 }
                               });
}

mesh::CircuitReachRoe SimCircuitReach::TryEnsurePeerReachable(const std::string& peer_key) {
  const std::string peer = net_.EndpointOf(peer_key);
  if (peer.empty()) {
    return mesh::CircuitReachFailure::Of(mesh::CircuitReachErr::BadRequest, "sim: unknown peer");
  }
  if (net_.LinkUp(name_, peer, SimPathKind::Relayed)) {
    net_.SetAssociated(name_, peer, SimPathKind::Relayed, true);
    return {};
  }
  if (net_.LinkUp(name_, peer, SimPathKind::Direct) && net_.NatBetween(name_, peer) != SimNat::CircuitOnly) {
    net_.SetAssociated(name_, peer, SimPathKind::Direct, true);
    return {};
  }
  return mesh::CircuitReachFailure::Of(mesh::CircuitReachErr::NotConnected, "sim: peer not reached");
}

void SimCircuitReach::TryEnsurePeerReachableAsync(const std::string& peer_key, mesh::CircuitReachDone on_done,
                                                  bool allow_circuit) {
  Reach(peer_key, allow_circuit ? Way::CircuitThenPunch : Way::PunchOnly, std::move(on_done));
}

void SimCircuitReach::TryEnsureCircuitOnlyAsync(const std::string& peer_key, mesh::CircuitReachDone on_done,
                                                std::vector<std::string> /*advertised_relays*/) {
  Reach(peer_key, Way::CircuitOnly, std::move(on_done));
}

void SimCircuitReach::TryEnsureRelayedAsync(const std::string& peer_key, mesh::CircuitReachDone on_done,
                                            mesh::CircuitStandbyPriority /*standby_priority*/) {
  Reach(peer_key, Way::CircuitOnly, std::move(on_done));
}

void SimCircuitReach::TryUpgradeToDirectAsync(const std::string& peer_key, mesh::CircuitReachDone on_done) {
  Reach(peer_key, Way::PunchOnly, std::move(on_done));
}

void SimCircuitReach::Reach(const std::string& peer_key, Way way, mesh::CircuitReachDone on_done) {
  ++reaches_;
  const std::string peer = net_.EndpointOf(peer_key);
  const bool circuit = !peer.empty() && way != Way::PunchOnly && net_.LinkUp(name_, peer, SimPathKind::Relayed);
  const bool punch = !peer.empty() && way != Way::CircuitOnly && net_.LinkUp(name_, peer, SimPathKind::Direct) &&
                     net_.NatBetween(name_, peer) != SimNat::CircuitOnly;
  auto lane = net_.Sim().Lane();
  std::weak_ptr<bool> alive = alive_;
  if (!circuit && !punch) {
    const mesh::CircuitReachErr code =
        way == Way::PunchOnly ? mesh::CircuitReachErr::PunchFailed : mesh::CircuitReachErr::NotConnected;
    const char* how = way == Way::PunchOnly ? "punch" : way == Way::CircuitOnly ? "circuit" : "circuit/punch";
    lane->PostAfter(std::chrono::milliseconds(timing_.reach_timeout_ms),
                    [this, alive, peer_key, how, code, on_done = std::move(on_done)]() {
                      if (alive.lock()) {
                        net_.Sim().Note(name_, std::string("reach ") + peer_key + " " + how + " failed");
                      }
                      if (on_done) {
                        on_done(mesh::CircuitReachFailure::Of(code, "sim: peer not reached"));
                      }
                    });
    return;
  }
  const SimPathKind kind = circuit ? SimPathKind::Relayed : SimPathKind::Direct;
  lane->PostAfter(std::chrono::milliseconds(2 * RoundTrip(net_, name_, peer, kind)),
                  [this, alive, peer, kind, on_done = std::move(on_done)]() {
                    if (!alive.lock()) {
                      return;
                    }
                    if (!net_.LinkUp(name_, peer, kind)) {
                      if (on_done) {
                        on_done(mesh::CircuitReachFailure::Of(mesh::CircuitReachErr::NotConnected,
                                                              "sim: the path went during the reach"));
                      }
                      return;
                    }
                    net_.SetAssociated(name_, peer, kind, true);
                    net_.Sim().Note(name_, std::string("reached ") + peer + " " + SimPathKindName(kind));
                    if (on_done) {
                      on_done({});
                    }
                  });
}

// --- SimPairTransport --------------------------------------------------------------------------------------------

SimPairTransport::SimPairTransport(SimNet& net, SimPairs& pairs, std::string name, int64_t reconnect_window_ms)
    : net_(net), pairs_(pairs), name_(std::move(name)), reconnect_window_ms_(reconnect_window_ms) {
  pairs_.Add(name_, this);
}

SimPairTransport::~SimPairTransport() {
  alive_.reset();
  for (auto& [session_id, bundle] : bundles_) {
    (void)session_id;
    if (bundle.watch != 0) {
      net_.Unwatch(bundle.watch);
    }
  }
  pairs_.Remove(name_);
}

void SimPairTransport::Note(const std::string& what) {
  net_.Sim().Note(name_, what);
}

SimPairTransport::Bundle* SimPairTransport::Find(const std::string& session_id) {
  auto it = bundles_.find(session_id);
  return it == bundles_.end() ? nullptr : &it->second;
}

const SimPairTransport::Bundle* SimPairTransport::Active() const {
  auto it = bundles_.find(active_call_);
  return it == bundles_.end() ? nullptr : &it->second;
}

void SimPairTransport::Watch(const std::string& session_id, Bundle& bundle) {
  if (bundle.watch != 0) {
    net_.Unwatch(bundle.watch);
  }
  bundle.watch = net_.Watch(name_, bundle.peer, [this, session_id](SimPathKind kind, SimPathChange change) {
    OnPathChange(session_id, kind, change);
  });
}

void SimPairTransport::Forget(const std::string& session_id) {
  auto it = bundles_.find(session_id);
  if (it == bundles_.end()) {
    return;
  }
  if (it->second.watch != 0) {
    net_.Unwatch(it->second.watch);
  }
  bundles_.erase(it);
  if (active_call_ == session_id) {
    active_call_.clear();
  }
}

bool SimPairTransport::IsActive() const {
  return Active() != nullptr;
}

LivePairConnectParams SimPairTransport::ActiveParams() const {
  const Bundle* bundle = Active();
  return bundle ? bundle->params : LivePairConnectParams{};
}

LivePairSessionPhase SimPairTransport::Phase() const {
  const Bundle* bundle = Active();
  if (!bundle) {
    return LivePairSessionPhase::Idle;
  }
  return bundle->state == State::Pending ? LivePairSessionPhase::HelloOutbound : LivePairSessionPhase::MediaReady;
}

LiveLinkKind SimPairTransport::ActiveLinkKind() const {
  const Bundle* bundle = Active();
  return bundle && bundle->state == State::Live ? KindOf(bundle->kind) : LiveLinkKind::Unknown;
}

std::string SimPairTransport::ActiveRemotePeerId() const {
  const Bundle* bundle = Active();
  return bundle && bundle->state != State::Pending ? net_.PeerIdOf(bundle->peer) : std::string{};
}

LiveLinkKind SimPairTransport::StandbyLinkKind() const {
  const Bundle* bundle = Active();
  return bundle ? bundle->standby : LiveLinkKind::Unknown;
}

void SimPairTransport::ConnectAsync(const LivePairConnectParams& params, LivePairCallbacks callbacks,
                                    std::function<void(LiveTransportRoe)> on_done, int timeout_ms) {
  ++connects_;
  const std::string& session_id = params.session_id;
  const std::string peer = net_.EndpointOf(params.peer_key);
  std::weak_ptr<bool> alive = alive_;
  SimPathKind kind = SimPathKind::Direct;
  if (!peer.empty() && net_.Associated(name_, peer, SimPathKind::Direct)) {
    kind = SimPathKind::Direct;
  } else if (!peer.empty() && net_.Associated(name_, peer, SimPathKind::Relayed)) {
    kind = SimPathKind::Relayed;
  } else {
    Note("connect " + session_id + " unreachable");
    net_.Sim().Step(0, [alive, on_done = std::move(on_done)]() {
      if (alive.lock() && on_done) {
        on_done(LiveTransportFailure::Of(LiveTransportErr::Unreachable, "sim: no link to the peer"));
      }
    });
    return;
  }
  Forget(session_id); // a fresh attempt replaces the call's earlier bundle
  Bundle& bundle = bundles_[session_id];
  bundle.peer = peer;
  bundle.params = params;
  bundle.callbacks = std::move(callbacks);
  bundle.on_done = std::move(on_done);
  bundle.kind = kind;
  bundle.state = State::Pending;
  bundle.generation = ++generation_;
  active_call_ = session_id;
  const uint64_t generation = bundle.generation;
  Note("hello " + session_id + " to " + peer + " " + SimPathKindName(kind));

  LivePairConnectParams hello = params;
  hello.peer_key = net_.PeerIdOf(name_); // the answerer sees who dialed it, as the mesh authenticates it
  hello.offerer = false;
  hello.media_key.clear(); // the key never travels: the answerer takes its own (V033)
  SimPairs* pairs = &pairs_;
  const std::string from = name_;
  net_.Send(name_, peer, kind, /*reliable=*/true, [pairs, peer, from, kind, hello, generation]() {
    if (SimPairTransport* answerer = pairs->Find(peer)) {
      answerer->OnHello(from, kind, hello, generation);
    }
  });
  net_.Sim().Step(timeout_ms, [this, alive, session_id, generation]() {
    if (!alive.lock()) {
      return;
    }
    Bundle* pending = Find(session_id);
    if (!pending || pending->generation != generation || pending->state != State::Pending) {
      return;
    }
    auto done = std::move(pending->on_done);
    Forget(session_id);
    Note("connect " + session_id + " timed out");
    if (done) {
      done(LiveTransportFailure::Of(LiveTransportErr::Timeout, "sim: no answer to the hello"));
    }
  });
}

void SimPairTransport::OnHello(const std::string& from, SimPathKind kind, LivePairConnectParams params,
                               uint64_t offer_generation) {
  const std::string session_id = params.session_id;
  SimPairs* pairs = &pairs_;
  SimNet* net = &net_;
  const std::string me = name_;
  const auto reply = [pairs, net, me, from, kind, session_id, offer_generation](bool accepted) {
    net->Send(me, from, kind, /*reliable=*/true, [pairs, from, session_id, offer_generation, accepted]() {
      if (SimPairTransport* offerer = pairs->Find(from)) {
        offerer->OnAnswer(session_id, offer_generation, accepted);
      }
    });
  };
  if (!inbound_) {
    Note("hello " + session_id + " from " + from + " refused (no handler)");
    reply(false);
    return;
  }
  Note("hello-in " + session_id + " from " + from);
  auto answered = std::make_shared<std::atomic<bool>>(false);
  std::weak_ptr<bool> alive = alive_;
  LiveSim* sim = &net_.Sim();
  LiveInboundAnswer answer = [this, alive, sim, answered, reply, from, kind, session_id](
                                 LivePairConnectParams answer_params, LivePairCallbacks callbacks) {
    if (answered->exchange(true)) {
      return;
    }
    auto apply = [this, alive, reply, from, kind, session_id, answer_params = std::move(answer_params),
                  callbacks = std::move(callbacks)]() mutable {
      if (!alive.lock()) {
        return;
      }
      const bool accepted = !answer_params.media_key.empty();
      if (!accepted) {
        Note("hello " + session_id + " nacked");
        reply(false);
        return;
      }
      Forget(session_id);
      Bundle& bundle = bundles_[session_id];
      bundle.peer = from;
      bundle.params = std::move(answer_params);
      bundle.callbacks = std::move(callbacks);
      bundle.kind = kind;
      bundle.state = State::Live;
      bundle.generation = ++generation_;
      active_call_ = session_id;
      Watch(session_id, bundle);
      Note("pair live " + session_id + " " + SimPathKindName(kind));
      reply(true);
      const auto on_connected = bundle.callbacks.on_connected;
      if (on_connected) {
        on_connected();
      }
    };
    // The product answers on its owner; anything else is taken onto the simulation's queue.
    if (sim->OnDriver()) {
      apply();
    } else {
      sim->Step(0, std::move(apply));
    }
  };
  inbound_(std::move(params), std::move(answer));
}

void SimPairTransport::OnAnswer(const std::string& session_id, uint64_t generation, bool accepted) {
  Bundle* bundle = Find(session_id);
  if (!bundle || bundle->generation != generation || bundle->state != State::Pending) {
    return;
  }
  auto done = std::move(bundle->on_done);
  if (!accepted) {
    Forget(session_id);
    Note("connect " + session_id + " refused");
    if (done) {
      done(LiveTransportFailure::Of(LiveTransportErr::HelloRejected, "sim: the peer refused the hello"));
    }
    return;
  }
  bundle->state = State::Live;
  Watch(session_id, *bundle);
  Note(std::string("pair live ") + session_id + " " + SimPathKindName(bundle->kind));
  const auto on_connected = bundle->callbacks.on_connected;
  if (on_connected) {
    on_connected();
  }
  if (done) {
    done({});
  }
}

LiveTransportRoe SimPairTransport::Connect(const LivePairConnectParams& /*params*/, LivePairCallbacks /*callbacks*/,
                                           int /*timeout_ms*/) {
  return LiveTransportFailure::Of(LiveTransportErr::Generic, "sim: Connect waits; use ConnectAsync");
}

Roe<void> SimPairTransport::SendAudio(const std::vector<uint8_t>& opus_payload, uint32_t seq, uint8_t mark) {
  return SendMedia(0, opus_payload, seq, mark, 0, 0);
}

Roe<void> SimPairTransport::SendMedia(uint8_t channel, const std::vector<uint8_t>& payload, uint32_t seq, uint8_t mark,
                                      uint64_t instance, uint32_t capture_ts) {
  if (!net_.Sim().OnDriver()) {
    untimed_sends_.fetch_add(1);
    return {};
  }
  const Bundle* bundle = Active();
  if (!bundle || bundle->state != State::Live) {
    return Error("sim: no live bundle");
  }
  LiveFrameInfo info;
  info.seq = seq;
  info.mark = mark;
  info.capture_ts = capture_ts;
  info.instance = instance;
  SimPairs* pairs = &pairs_;
  const std::string peer = bundle->peer;
  const std::string from = name_;
  const std::string session_id = active_call_;
  net_.Send(name_, peer, bundle->kind, /*reliable=*/false, [pairs, peer, from, session_id, channel, info, payload]() {
    if (SimPairTransport* to = pairs->Find(peer)) {
      to->OnMedia(from, session_id, channel, info, payload);
    }
  });
  return {};
}

void SimPairTransport::OnMedia(const std::string& from, const std::string& session_id, uint8_t channel,
                               const LiveFrameInfo& info, const std::vector<uint8_t>& payload) {
  const Bundle* bundle = Find(session_id);
  if (!bundle || bundle->state != State::Live || bundle->peer != from) {
    return;
  }
  Note("frame-in from=" + from + " ch=" + std::to_string(channel) + " seq=" + std::to_string(info.seq));
  if (bundle->callbacks.on_media) {
    const auto on_media = bundle->callbacks.on_media;
    on_media(channel, info, payload);
  } else if (channel == 0 && bundle->callbacks.on_audio) {
    const auto on_audio = bundle->callbacks.on_audio;
    on_audio(payload);
  }
}

void SimPairTransport::OnPathChange(const std::string& session_id, SimPathKind kind, SimPathChange change) {
  Bundle* bundle = Find(session_id);
  if (!bundle || change == SimPathChange::Up) {
    return;
  }
  if (change == SimPathChange::Associated) {
    OnAssociated(session_id, kind);
    return;
  }
  if (kind != bundle->kind) {
    if (bundle->standby != LiveLinkKind::Unknown && PathOf(bundle->standby) == kind) {
      bundle->standby = LiveLinkKind::Unknown; // the standby went with its path
    }
    return;
  }
  if (bundle->state != State::Live) {
    return;
  }
  if (bundle->standby != LiveLinkKind::Unknown && net_.Associated(name_, bundle->peer, PathOf(bundle->standby))) {
    bundle->kind = PathOf(bundle->standby);
    bundle->standby = LiveLinkKind::Unknown;
    Note(std::string("failover ") + session_id + " " + SimPathKindName(bundle->kind));
    const auto on_path_changed = bundle->callbacks.on_path_changed;
    if (on_path_changed) {
      on_path_changed(KindOf(bundle->kind));
    }
    return;
  }
  const SimPathKind other = bundle->kind == SimPathKind::Direct ? SimPathKind::Relayed : SimPathKind::Direct;
  if (net_.Associated(name_, bundle->peer, other)) {
    RebindQuietly(session_id, other);
    return;
  }
  LoseBundle(session_id);
}

void SimPairTransport::OnAssociated(const std::string& session_id, SimPathKind kind) {
  // The leg's auto-migration: a direct link to the peer came up (a dial or a punch landed) under a call on the relay —
  // the offerer (the glare winner) moves the call onto it when the pair's policy lets it (SetAutoMigrateToDirect).
  const Bundle* bundle = Find(session_id);
  if (kind != SimPathKind::Direct || !bundle || session_id != active_call_ || bundle->state != State::Live ||
      bundle->kind != SimPathKind::Relayed || !bundle->params.offerer || !auto_migrate_to_direct_) {
    return;
  }
  MigrateTo(LiveLinkKind::Direct, nullptr);
}

void SimPairTransport::RebindQuietly(const std::string& session_id, SimPathKind other) {
  Bundle* bundle = Find(session_id);
  bundle->state = State::Lost;
  bundle->generation = ++generation_;
  const uint64_t generation = bundle->generation;
  Note(std::string("path down ") + session_id + " (holding 1 s)");
  std::weak_ptr<bool> alive = alive_;
  net_.Sim().Step(kQuietRebindHoldMs, [this, alive, session_id, generation]() {
    if (!alive.lock()) {
      return;
    }
    Bundle* held = Find(session_id);
    if (held && held->generation == generation && held->state == State::Lost) {
      LoseBundle(session_id);
    }
  });
  if (!bundle->params.offerer) {
    return; // the offerer (the glare winner) moves the call
  }
  Note(std::string("rebind ") + session_id + " " + SimPathKindName(other));
  const std::string peer = bundle->peer;
  const std::string from = name_;
  SimPairs* pairs = &pairs_;
  SimNet* net = &net_;
  net_.Send(name_, peer, other, /*reliable=*/true, [this, alive, pairs, net, peer, from, session_id, other]() {
    if (SimPairTransport* answerer = pairs->Find(peer)) {
      answerer->OnMigrated(session_id, other);
    }
    net->Send(peer, from, other, /*reliable=*/true, [this, alive, session_id, other]() {
      if (alive.lock()) {
        OnMigrated(session_id, other);
      }
    });
  });
}

void SimPairTransport::LoseBundle(const std::string& session_id) {
  Bundle* bundle = Find(session_id);
  if (!bundle) {
    return;
  }
  bundle->state = State::Lost;
  bundle->generation = ++generation_;
  const uint64_t generation = bundle->generation;
  Note("path lost " + session_id);
  std::weak_ptr<bool> alive = alive_;
  net_.Sim().Step(reconnect_window_ms_, [this, alive, session_id, generation]() {
    if (!alive.lock()) {
      return;
    }
    Bundle* lost = Find(session_id);
    if (!lost || lost->generation != generation || lost->state != State::Lost) {
      return;
    }
    const auto on_failed = lost->callbacks.on_failed;
    Forget(session_id);
    Note("dropped " + session_id);
    if (on_failed) {
      on_failed(LiveTransportFailure::Of(LiveTransportErr::Dropped, "sim: no path within the reconnect window"));
    }
  });
  const auto on_path_lost = bundle->callbacks.on_path_lost;
  if (on_path_lost) {
    on_path_lost();
  }
}

void SimPairTransport::MigrateTo(LiveLinkKind kind, std::function<void(Roe<void>)> done) {
  ++migrates_;
  auto once = std::make_shared<OnceDone>();
  once->done = std::move(done);
  const Bundle* bundle = Active();
  if (!bundle || bundle->state == State::Pending) {
    once->Fire(Error("sim: no call to migrate"));
    return;
  }
  const SimPathKind path = PathOf(kind);
  if (bundle->state == State::Live && bundle->kind == path) {
    once->Fire(
        Error(static_cast<int32_t>(LiveTransportErr::AlreadyOnLink), "call-media migrate: already on that link"));
    return;
  }
  if (!net_.Associated(name_, bundle->peer, path)) {
    once->Fire(Error(std::string("sim: no ") + LinkKindName(kind) + " link to the peer"));
    return;
  }
  const std::string session_id = active_call_;
  const std::string peer = bundle->peer;
  const std::string from = name_;
  SimPairs* pairs = &pairs_;
  SimNet* net = &net_;
  std::weak_ptr<bool> alive = alive_;
  Note(std::string("migrate ") + session_id + " " + SimPathKindName(path));
  net_.Send(name_, peer, path, /*reliable=*/true, [this, alive, pairs, net, peer, from, session_id, path, once]() {
    if (SimPairTransport* answerer = pairs->Find(peer)) {
      answerer->OnMigrated(session_id, path);
    }
    net->Send(peer, from, path, /*reliable=*/true, [this, alive, session_id, path, once]() {
      if (!alive.lock()) {
        return;
      }
      OnMigrated(session_id, path);
      once->Fire({});
    });
  });
  net_.Sim().Step(5000, [alive, once]() { // kLiveMigrateTimeoutMs
    if (alive.lock()) {
      once->Fire(Error("sim: migrate timed out"));
    }
  });
}

void SimPairTransport::OnMigrated(const std::string& session_id, SimPathKind kind) {
  Bundle* bundle = Find(session_id);
  if (!bundle || bundle->state == State::Pending || (bundle->state == State::Live && bundle->kind == kind)) {
    return;
  }
  bundle->kind = kind;
  bundle->state = State::Live;
  bundle->generation = ++generation_;
  Note(std::string("migrated ") + session_id + " " + SimPathKindName(kind));
  const auto on_path_changed = bundle->callbacks.on_path_changed;
  if (on_path_changed) {
    on_path_changed(KindOf(kind));
  }
}

void SimPairTransport::AddStandby(LiveLinkKind kind, std::function<void(Roe<void>)> done) {
  Bundle* bundle = Find(active_call_);
  const SimPathKind path = PathOf(kind);
  if (!bundle || bundle->state != State::Live || bundle->kind == path || !net_.Associated(name_, bundle->peer, path)) {
    if (done) {
      done(Error("call-media standby: no such link to the peer"));
    }
    return;
  }
  bundle->standby = kind;
  if (SimPairTransport* peer = pairs_.Find(bundle->peer)) {
    if (Bundle* theirs = peer->Find(active_call_)) {
      theirs->standby = kind;
    }
  }
  Note(std::string("standby ") + active_call_ + " " + LinkKindName(kind));
  std::weak_ptr<bool> alive = alive_;
  net_.Sim().Step(RoundTrip(net_, name_, bundle->peer, path), [alive, done = std::move(done)]() {
    if (alive.lock() && done) {
      done({});
    }
  });
}

void SimPairTransport::Detach(const std::string& session_id) {
  const Bundle* bundle = Find(session_id);
  if (!bundle) {
    return;
  }
  const bool told = bundle->state != State::Pending;
  const std::string peer = bundle->peer;
  const SimPathKind kind = bundle->kind;
  Forget(session_id);
  Note("detach " + session_id);
  if (told) {
    SimPairs* pairs = &pairs_;
    net_.Send(name_, peer, kind, /*reliable=*/true, [pairs, peer, session_id]() {
      if (SimPairTransport* to = pairs->Find(peer)) {
        to->OnPeerClosed(session_id, /*bye=*/false);
      }
    });
  }
}

void SimPairTransport::HangUp(const std::string& session_id) {
  const Bundle* bundle = Find(session_id);
  if (!bundle) {
    return;
  }
  const bool told = bundle->state != State::Pending;
  const std::string peer = bundle->peer;
  const SimPathKind kind = bundle->kind;
  Forget(session_id);
  Note("bye " + session_id);
  if (told) {
    SimPairs* pairs = &pairs_;
    net_.Send(name_, peer, kind, /*reliable=*/true, [pairs, peer, session_id]() {
      if (SimPairTransport* to = pairs->Find(peer)) {
        to->OnPeerClosed(session_id, /*bye=*/true);
      }
    });
  }
}

void SimPairTransport::DetachAll() {
  std::vector<std::string> calls;
  for (const auto& [session_id, bundle] : bundles_) {
    (void)bundle;
    calls.push_back(session_id);
  }
  for (const std::string& session_id : calls) {
    Detach(session_id);
  }
}

void SimPairTransport::OnPeerClosed(const std::string& session_id, bool bye) {
  Bundle* bundle = Find(session_id);
  if (!bundle || bundle->state == State::Pending) {
    return;
  }
  if (bye) {
    const auto on_remote_ended = bundle->callbacks.on_remote_ended;
    Forget(session_id);
    Note("peer ended " + session_id);
    if (on_remote_ended) {
      on_remote_ended();
    }
    return;
  }
  if (bundle->state == State::Live) {
    LoseBundle(session_id); // a close without bye is a lost path, never the call's end (K014)
  }
}

} // namespace pbr::live_testing
