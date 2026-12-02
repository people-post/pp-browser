#pragma once

#include "domain/call_media/testing/LiveSim.h"

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <tuple>
#include <unordered_map>
#include "common/PbrCompat.h"

namespace pbr::live_testing {

/** How two endpoints are joined: a direct (ADP) path, or one relayed through a circuit (the mesh's carrier link). */
enum class SimPathKind : uint8_t { Direct, Relayed };
const char* SimPathKindName(SimPathKind kind);

/** One path's character, each way. `jitter_ms` reorders: a datagram waits up to that much more (reliable ones never). */
struct SimLinkSpec {
  int64_t delay_ms = 20;
  uint32_t loss_per_mille = 0;
  int64_t jitter_ms = 0;
};

/**
 * What the NAT between two devices lets through (K015; V025: a pair never relays by itself). Open: a dial reaches the
 * peer. PunchNeeded: a dial does not, a punch (with a relay as introducer) does. CircuitOnly: neither; only the relayed
 * path carries the pair.
 */
enum class SimNat : uint8_t { Open, PunchNeeded, CircuitOnly };

/**
 * What happened to a path: it went down, came back, one of its ends changed address (roaming), or a reach landed on it
 * (the mesh's link over it is Connected: `Associated`).
 */
enum class SimPathChange : uint8_t { Down, Up, Moved, Associated };
const char* SimPathChangeName(SimPathChange change);

/** Why a datagram did not arrive. */
enum class SimDrop : uint8_t { Lost, Down, Moved, NoPath };

/**
 * The simulated network (S2): endpoints (devices, relays) with an address each, and paths between them with a delay,
 * a loss rate and reorder, that go down and up. An endpoint can move to another address (roaming): what was in flight
 * to or from the old one is lost, the mesh's associations through it are gone, and the paths' watchers hear it.
 *
 * Datagrams are steps on the simulation's queue: `deliver` runs at the receiver after the path's delay, unless the
 * path drops it — by the seeded loss (unreliable sends only), because the path went down or an end moved while it was
 * in flight. Drops are counted by cause per direction. Reliable sends (control: hellos, quotes, attaches) stand for a
 * reliable stream: no loss, no reorder, but they die with the path.
 *
 * The mesh's view of a pair (which links are Connected) is kept here too, so both ends agree: a dial or a circuit that
 * succeeds associates the pair; a path going down or an end moving drops its association.
 */
class SimNet {
public:
  explicit SimNet(LiveSim& sim) : sim_(sim) {}

  LiveSim& Sim() { return sim_; }

  // --- Endpoints ---------------------------------------------------------------------------------
  /** `name` (the trace's), `peer_id` (the mesh's dial key) at `address`. */
  void AddEndpoint(const std::string& name, const std::string& peer_id, const std::string& address);
  /** Another key the mesh may dial `name` by (an account id the path maps, a second PeerId). */
  void AddAlias(const std::string& name, const std::string& key);
  /** The endpoint a dial key names; empty when none. */
  std::string EndpointOf(const std::string& key) const;
  std::string PeerIdOf(const std::string& name) const;
  std::string AddressOf(const std::string& name) const;
  /** Bumped on each move. */
  uint64_t AddressEpoch(const std::string& name) const;
  /** Roaming: `name` now answers at `address`. */
  void MoveEndpoint(const std::string& name, const std::string& address);

  // --- Paths ---------------------------------------------------------------------------------------
  /** A path between `a` and `b` (both ways, same character), up. */
  void Connect(const std::string& a, const std::string& b, SimLinkSpec spec, SimPathKind kind = SimPathKind::Direct);
  void SetLinkSpec(const std::string& a, const std::string& b, SimLinkSpec spec,
                   SimPathKind kind = SimPathKind::Direct);
  void SetLinkUp(const std::string& a, const std::string& b, bool up, SimPathKind kind = SimPathKind::Direct);
  bool HasLink(const std::string& a, const std::string& b, SimPathKind kind = SimPathKind::Direct) const;
  bool LinkUp(const std::string& a, const std::string& b, SimPathKind kind = SimPathKind::Direct) const;
  SimLinkSpec LinkSpec(const std::string& a, const std::string& b, SimPathKind kind = SimPathKind::Direct) const;
  /** One-way delay of the path (0 when there is none). */
  int64_t DelayMs(const std::string& a, const std::string& b, SimPathKind kind = SimPathKind::Direct) const;

  void SetNat(const std::string& a, const std::string& b, SimNat nat);
  SimNat NatBetween(const std::string& a, const std::string& b) const;

  /** The mesh's Connected links between the two (both ends see the same). */
  bool Associated(const std::string& a, const std::string& b, SimPathKind kind) const;
  void SetAssociated(const std::string& a, const std::string& b, SimPathKind kind, bool associated);

  /** `watch` runs (as a step) when a path between `a` and `b` changes; returns its id for `Unwatch`. */
  uint64_t Watch(const std::string& a, const std::string& b, std::function<void(SimPathKind, SimPathChange)> watch);
  void Unwatch(uint64_t id);

  // --- Datagrams -------------------------------------------------------------------------------------
  /** False when dropped at once (no path, down, lost); `deliver` runs at `to` otherwise, unless dropped in flight. */
  bool Send(const std::string& from, const std::string& to, SimPathKind kind, bool reliable,
            std::function<void()> deliver);

  struct Counts {
    uint64_t sent = 0;
    uint64_t delivered = 0;
    uint64_t lost = 0;
    uint64_t down = 0;
    uint64_t moved = 0;
    uint64_t no_path = 0;
  };
  /** From `from` to `to` on `kind`. */
  Counts CountsOf(const std::string& from, const std::string& to, SimPathKind kind = SimPathKind::Direct) const;

private:
  struct Endpoint {
    std::string peer_id;
    std::string address;
    uint64_t epoch = 0;
  };
  struct Path {
    SimLinkSpec spec;
    bool up = true;
    /** Bumped each time it goes down: a datagram sent before that is lost. */
    uint64_t generation = 0;
    bool associated = false;
  };
  using PathKey = std::tuple<std::string, std::string, SimPathKind>;
  using DirKey = std::tuple<std::string, std::string, SimPathKind>;
  static PathKey KeyOf(const std::string& a, const std::string& b, SimPathKind kind);
  const Path* Find(const std::string& a, const std::string& b, SimPathKind kind) const;
  Path* Find(const std::string& a, const std::string& b, SimPathKind kind);
  void Notify(const std::string& a, const std::string& b, SimPathKind kind, SimPathChange change);
  void Count(const std::string& from, const std::string& to, SimPathKind kind, SimDrop drop);

  LiveSim& sim_;
  std::map<std::string, Endpoint> endpoints_;
  std::unordered_map<std::string, std::string> keys_;
  std::map<PathKey, Path> paths_;
  std::map<std::pair<std::string, std::string>, SimNat> nat_;
  struct Watcher {
    std::string a;
    std::string b;
    std::function<void(SimPathKind, SimPathChange)> watch;
  };
  std::map<uint64_t, Watcher> watchers_;
  uint64_t next_watch_ = 0;
  std::map<DirKey, Counts> counts_;
  /** Reliable datagrams keep their order: none is delivered before the one sent before it. */
  std::map<DirKey, int64_t> reliable_due_;
};

} // namespace pbr::live_testing
