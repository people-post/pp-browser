#pragma once

#include "domain/call_media/testing/SimNet.h"
#include "domain/call_media/ICallMediaTransport.h"
#include "mesh/reach/MeshReachPorts.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr::live_testing {

/** How long the mesh fakes take to give up (the real ones' budgets are longer and policy; these are the sim's). */
struct SimMeshTiming {
  /** A dial that cannot reach the peer fails after this. */
  int64_t dial_timeout_ms = 3000;
  /** A circuit or punch that cannot reach it fails after this. */
  int64_t reach_timeout_ms = 5000;
};

/**
 * One device's dial registry in the simulation (`mesh::IDialRegistry`, what a reach and a relay attach dial through).
 * Connected means the SimNet holds an association on that path (both ends see it); a dial associates the Direct path
 * after a round trip when it is up and the NAT is Open, and fails at `dial_timeout_ms` otherwise (`dialed <peer>` /
 * `dial <key> timed out` in the trace). Callbacks run on the simulation's lane, as the real ones run on the mesh's io
 * lane.
 */
class SimDial final : public mesh::IDialRegistry {
public:
  SimDial(SimNet& net, std::string name, SimMeshTiming timing = {});
  ~SimDial() override;

  Roe<void> RegisterEndpoint(const std::string& peer_key, const std::string& multiaddr) override;
  bool IsDialable(const std::string& peer_key) const override;
  bool IsConnected(const std::string& peer_key) const override;
  bool IsConnectedDirect(const std::string& peer_key) const override;
  bool IsConnectedRelayed(const std::string& peer_key) const override;
  void EnsureAssociation(const std::string& peer_key, mesh::IChatPeerLinks::LinkCb on_done) override;
  std::optional<std::string> PreferredMultiaddr(const std::string& peer_key) const override;
  void ClearDialBackoff(const std::string& /*peer_key*/) override {}
  void AbortInflightDial(const std::string& /*peer_key*/) override {}
  void DropLink(const std::string& peer_key) override;
  void ClearPeerCircuitHop(const std::string& peer_key) override;
  bool HasPeerCircuitHop(const std::string& peer_key) const override;

  /**
   * `peer_key` is dialable without a registration: the device already knows its address (`/ip4/<its address in the
   * SimNet>/udp/4001/p2p/<its PeerId>`). A private address is one a reach parks on a seed for first (H010); give the
   * endpoint a public one for a reach that dials it at once.
   */
  void SetDialable(const std::string& peer_key);
  int Dials() const { return dials_; }

private:
  SimNet& net_;
  const std::string name_;
  const SimMeshTiming timing_;
  std::unordered_map<std::string, std::string> registered_;
  int dials_ = 0;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

/**
 * One device's circuit / punch reach in the simulation (`mesh::ICircuitHopReach`). A circuit associates the pair's
 * Relayed path (when the test made one: `SimNet::Connect(a, b, spec, SimPathKind::Relayed)`); a punch associates the
 * Direct path unless the NAT is CircuitOnly. Each takes two round trips; what cannot succeed fails at
 * `reach_timeout_ms` (`reached <peer> <path>` / `reach <key> <how> failed` in the trace). "Circuit, then punch", as the
 * interface says.
 */
class SimCircuitReach final : public mesh::ICircuitHopReach {
public:
  SimCircuitReach(SimNet& net, std::string name, SimMeshTiming timing = {});
  ~SimCircuitReach() override;

  mesh::CircuitReachRoe TryEnsureHopReachable(const std::string& hop_peer_id) override;
  void TryEnsureHopReachableAsync(const std::string& hop_peer_id, mesh::CircuitReachDone on_done) override;
  mesh::CircuitReachRoe TryEnsurePeerReachable(const std::string& peer_key) override;
  void TryEnsurePeerReachableAsync(const std::string& peer_key, mesh::CircuitReachDone on_done,
                                   bool allow_circuit) override;
  void TryEnsureCircuitOnlyAsync(const std::string& peer_key, mesh::CircuitReachDone on_done,
                                 std::vector<std::string> advertised_relays) override;
  void TryEnsureRelayedAsync(const std::string& peer_key, mesh::CircuitReachDone on_done,
                             mesh::CircuitStandbyPriority standby_priority) override;
  void TryUpgradeToDirectAsync(const std::string& peer_key, mesh::CircuitReachDone on_done) override;

  int Reaches() const { return reaches_; }

private:
  enum class Way : uint8_t { CircuitThenPunch, CircuitOnly, PunchOnly };
  void Reach(const std::string& peer_key, Way way, mesh::CircuitReachDone on_done);

  SimNet& net_;
  const std::string name_;
  const SimMeshTiming timing_;
  int reaches_ = 0;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

class SimPairTransport;

/** Where a device's pair transport finds its peer's, by the peer's endpoint name (each transport adds itself). */
class SimPairs {
public:
  void Add(const std::string& name, SimPairTransport* transport) { transports_[name] = transport; }
  void Remove(const std::string& name) { transports_.erase(name); }
  SimPairTransport* Find(const std::string& name) const {
    auto it = transports_.find(name);
    return it == transports_.end() ? nullptr : it->second;
  }

private:
  std::map<std::string, SimPairTransport*> transports_;
};

/**
 * One device's 1:1 call-media transport in the simulation (`ICallMediaTransport`, the pair leg's port, which the
 * calls' 1:1 path and the connect sequence drive). It rides whatever link the mesh has to the peer (`SimDial` /
 * `SimCircuitReach` make them): a connect sends the hello over it, the peer's inbound handler answers (a NACK without a
 * key), and both ends bind the call's bundle. Frames (`SendMedia`) are datagrams on the bundle's path; the peer's
 * bundle hands them to `on_media` (each `frame-in` in the trace).
 *
 * The leg's own recovery, as far as it is modelled: when the bundle's path goes down (or an end moves), a standby
 * (`AddStandby`) takes over at once (`on_path_changed`); with no standby but another link to the peer still up, the
 * offerer moves the call onto it at once and both ends hold `on_path_lost` for a second (K011's quiet rebind,
 * `path down` / `rebind` in the trace); else both ends report `on_path_lost` and keep the bundle for the reconnect
 * window (K014): a `MigrateTo` onto a path that is up brings it back (`on_path_changed` both ends), the window running
 * out fails it (`on_failed`, Dropped). A `Detach` reads at the peer as a lost path, `HangUp` as the
 * peer's end (`on_remote_ended`). A direct link that comes up under a call on the relay (a dial or punch landed: the
 * path's `Associated` change) takes the call: the offerer migrates onto it when `SetAutoMigrateToDirect` allows.
 *
 * Not modelled: the media key's sealing (the real leg seals inside the transport: frames here are the payload as
 * given), glare, the auto-migration's backoff and its memory of the direct link the call left, active-silence
 * failover, heartbeats, the link counters. A send from any thread but the simulation's (a real engine's capture
 * thread) is counted and dropped.
 */
class SimPairTransport final : public ICallMediaTransport {
public:
  /** K011: how long a lost path waits for the quiet rebind before it reports `on_path_lost`. */
  static constexpr int64_t kQuietRebindHoldMs = 1000;
  /** `reconnect_window_ms`: K014's window (kCallMediaReconnectWindowMs in the product). */
  SimPairTransport(SimNet& net, SimPairs& pairs, std::string name, int64_t reconnect_window_ms = 30'000);
  ~SimPairTransport() override;

  void Start() override { started_ = true; }
  void Stop() override { started_ = false; }
  void SetInboundHandler(CallMediaInboundHandler handler) override { inbound_ = std::move(handler); }
  void ClearInboundHandler() override { inbound_ = nullptr; }
  bool IsActive() const override;
  CallMediaDirectConnectParams ActiveParams() const override;
  CallMediaSessionPhase Phase() const override;
  CallMediaLinkKind ActiveLinkKind() const override;
  std::string ActiveRemotePeerId() const override;
  void MigrateTo(CallMediaLinkKind kind, std::function<void(Roe<void>)> done) override;
  void SetAutoMigrateToDirect(bool allow) override { auto_migrate_to_direct_ = allow; }
  CallMediaLinkKind StandbyLinkKind() const override;
  void AddStandby(CallMediaLinkKind kind, std::function<void(Roe<void>)> done) override;
  void Detach(const std::string& call_id) override;
  void DetachAll() override;
  void HangUp(const std::string& call_id) override;
  void ConnectAsync(const CallMediaDirectConnectParams& params, CallMediaDirectCallbacks callbacks,
                    std::function<void(CallMediaRoe)> on_done, int timeout_ms) override;
  /** Not on manual time (it would wait): refused. */
  CallMediaRoe Connect(const CallMediaDirectConnectParams& params, CallMediaDirectCallbacks callbacks,
                       int timeout_ms) override;
  Roe<void> SendAudio(const std::vector<uint8_t>& opus_payload, uint32_t seq, uint8_t mark) override;
  Roe<void> SendMedia(uint8_t channel, const std::vector<uint8_t>& payload, uint32_t seq, uint8_t mark,
                      uint64_t instance, uint32_t capture_ts) override;

  const std::string& Name() const { return name_; }
  bool AutoMigrateToDirect() const { return auto_migrate_to_direct_; }
  int Connects() const { return connects_; }
  int Migrates() const { return migrates_; }
  uint64_t UntimedSends() const { return untimed_sends_.load(); }

private:
  enum class State : uint8_t { Pending, Live, Lost };
  struct Bundle {
    std::string peer;
    CallMediaDirectConnectParams params;
    CallMediaDirectCallbacks callbacks;
    std::function<void(CallMediaRoe)> on_done;
    SimPathKind kind = SimPathKind::Direct;
    CallMediaLinkKind standby = CallMediaLinkKind::Unknown;
    State state = State::Pending;
    /** Bumped on each loss and each bind: a reconnect window or a reply for an older one is stale. */
    uint64_t generation = 0;
    uint64_t watch = 0;
  };

  static SimPathKind PathOf(CallMediaLinkKind kind) {
    return kind == CallMediaLinkKind::Relayed ? SimPathKind::Relayed : SimPathKind::Direct;
  }
  static CallMediaLinkKind KindOf(SimPathKind kind) {
    return kind == SimPathKind::Relayed ? CallMediaLinkKind::Relayed : CallMediaLinkKind::Direct;
  }
  SimPairTransport* PeerTransport(const std::string& peer) const;
  Bundle* Find(const std::string& call_id);
  const Bundle* Active() const;
  void Watch(const std::string& call_id, Bundle& bundle);
  void Forget(const std::string& call_id);
  // At this end, on arrival.
  void OnHello(const std::string& from, SimPathKind kind, CallMediaDirectConnectParams params,
               uint64_t offer_generation);
  void OnAnswer(const std::string& call_id, uint64_t generation, bool accepted);
  void OnMedia(const std::string& from, const std::string& call_id, uint8_t channel, const CallMediaFrameInfo& info,
               const std::vector<uint8_t>& payload);
  void OnPathChange(const std::string& call_id, SimPathKind kind, SimPathChange change);
  void OnMigrated(const std::string& call_id, SimPathKind kind);
  void OnPeerClosed(const std::string& call_id, bool bye);
  void LoseBundle(const std::string& call_id);
  /** K011: the path went, another link to the peer is up: the offerer moves onto it; the loss waits a second. */
  void RebindQuietly(const std::string& call_id, SimPathKind other);
  /** A reach landed on the `kind` path to the call's peer: the auto-migration onto a direct link. */
  void OnAssociated(const std::string& call_id, SimPathKind kind);
  void Note(const std::string& what);

  SimNet& net_;
  SimPairs& pairs_;
  const std::string name_;
  const int64_t reconnect_window_ms_;
  bool started_ = false;
  bool auto_migrate_to_direct_ = true;
  CallMediaInboundHandler inbound_;
  std::map<std::string, Bundle> bundles_;
  /** The call whose bundle carries media now (the last one bound). */
  std::string active_call_;
  uint64_t generation_ = 0;
  int connects_ = 0;
  int migrates_ = 0;
  std::atomic<uint64_t> untimed_sends_{0};
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace pbr::live_testing
