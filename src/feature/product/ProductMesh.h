#pragma once

#include "feature/conversations/HubMeshOwner.h"
#include "feature/product/MeshConnectivityWiring.h"
#include "core/people/IdentityStore.h"
#include "core/people/LastGoodRelayStore.h"
#include "core/people/MeshNodeReputation.h"
#include "common/Error.h"
#include "core/types/MeshConfig.h"
#include "common/Module.h"
#include "core/types/NetworkChange.h"
#include "core/types/ServiceEndpoints.h"
#include "foundation/platform/NetworkMonitor.h"
#include "mesh/discovery/MeshDirectoryCache.h"
#include "mesh/host/LocalNetworkChange.h"
#include "mesh/l4/circuit/CircuitRelayTypes.h"
#include "mesh/l4/media_relay/MediaRelayTypes.h"
#include "mesh/media_plane/MeshMediaRelay.h"
#include "mesh/reachability/LanMdnsDiscovery.h"
#include "mesh/types/DirectoryTypes.h"
#include "mesh/types/IDirectoryClient.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include "feature/product/LanDiscoveryGate.h"
#include <string>
#include <unordered_set>
#include <vector>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

/** Last-good directory nodes file; per profile, hence per backend. */
std::string MeshDirectoryNodesPath(const std::string& profile_data_dir);
/** `{profile data dir}/mesh_node_reputation.json` (N032). */
std::string MeshNodeReputationPath(const std::string& profile_data_dir);
/** `{profile data dir}/mesh_last_good_relays.json` (call-path-resilience K015). */
std::string MeshLastGoodRelaysPath(const std::string& profile_data_dir);

/** What the mesh's relays admit (the circuit relay, the media relay). */
struct MeshAdmission {
  mesh::CircuitRelayAdmissionPolicy circuit;
  mesh::MediaRelayAdmissionPolicy media_relay;
};

/**
 * The admission the relays apply (nf / N014): a Node serves its reachability's scope, and the public too unless it
 * prefers its contacts (and has some) or cannot be reached from outside; a phone in a call (`mobile_ephemeral`) relays
 * media for its contacts on the link only. `contact_peer_ids`: our contacts' PeerIds.
 */
MeshAdmission ComputeMeshAdmission(mesh::ReachabilityStatus reachability, bool node, bool prefer_contacts,
                                   bool mobile_ephemeral, const std::unordered_set<std::string>& contact_peer_ids);

/** Who may learn our address as the setting says, on this device (P004: a Node is reachable by role, everyone). */
mesh::DirectAudience EffectiveDirectAudience(const MeshConfig& mesh, bool mobile);

/**
 * The app's mesh: one `MeshHost`, built for the profile's role, and its mechanics (capability-repos CR018). The node
 * role's services — what it hosts and serves, the DHT and directory it runs, its own directory row — come from
 * domain/node, the same ones pp-node runs; messaging never names them.
 *
 * The profile session's mesh part (`SessionMesh`, CR029 move 2a step 2a-4) runs it: it starts and stops the host and
 * says what to apply — the admission, who may learn our address, the published config, the LAN announcement, the
 * queries. What messaging reads of it goes through `HubMeshOwner`. Calls and broadcast take the neutral mesh objects
 * here.
 *
 * Threads: Start on the session's bring-up worker (the reachability probe may block), the rest where the session runs
 * them; the reads any thread.
 */
class ProductMesh : public HubMeshOwner, public Module {
public:
  /** What a mesh start needs, as the session knows it now. */
  struct StartRequest {
    /** The mesh slice (normalized here; the role is applied for the device). */
    MeshConfig mesh;
    /** The device's keys (the mesh's identity). */
    IdentityStore* identity = nullptr;
    /** The profile's data dir: where the mesh keeps what it learned across runs (its last good relays). */
    std::string profile_data_dir;
    /** Shutdown was requested: start stopping, skip the blocking probe. */
    bool stopping = false;
    /** The reachability probe finished — on the mesh's io lane. */
    std::function<void()> on_reachability_updated;
  };

  /** What the DHT and directory ask, as the session knows it now. */
  struct QueryInputs {
    MeshConfig mesh;
    /** The directory providers (an Amp one is asked through the mesh's directory twin). */
    DirectoryConfig directory;
    IdentityStore* identity = nullptr;
    /** The directory's mesh nodes worth dialling (read again whenever the directory twin lists nodes). */
    std::function<std::vector<mesh::MeshDirectoryNode>()> directory_nodes;
    /** The reach record holds `peer_id` down: the DHT neither dials nor keeps it. */
    std::function<bool(const std::string& peer_id)> reach_held_down;
    /** Which of `keys` a directory list asks (a couple that are up). */
    std::function<std::vector<std::string>(const std::vector<std::string>& keys)> choose_directory_peers;
  };

  ProductMesh();
  ~ProductMesh() override;
  ProductMesh(const ProductMesh&) = delete;
  ProductMesh& operator=(const ProductMesh&) = delete;

  // --- The host -----------------------------------------------------------------------------------------------
  /**
   * Builds and starts the mesh; it runs until Stop. The error carries the mesh's reason, and is kept as the last error
   * (LastError; a start clears it).
   */
  Roe<mesh::MeshHost*> Start(StartRequest request);
  /** The DHT and directory for the role, against these peers: after Start, and when nodes or the role change. */
  void ConfigureQueries(const QueryInputs& inputs);
  /** The role's inbound serving (circuit, media relay) after a capability change. */
  void ApplyServing(const MeshConfig& config);
  /** Stops the mesh (its workers joined); the object stays until Release. */
  void Stop();
  /** Frees the stopped mesh. */
  void Release();
  /** Shutdown was asked (true) or the ask undone (false): the running mesh stops (or no longer) and its circuit waits end. */
  void SetStopping(bool stopping);
  /**
   * The mesh host it built: from a Start that succeeded to Release (null otherwise). Messaging reads it here
   * (HubMeshOwner); the features riding the session take the running mesh here.
   */
  mesh::MeshHost* Host() override { return mesh_.get(); }
  std::string LastError() const override { return last_error_; }

  // --- What the session publishes -------------------------------------------------------------------------------
  /** The mesh config as it applies on this device (EffectiveMeshConfig): what the mesh's readers act on. */
  void PublishConfig(const MeshConfig& mesh, bool mobile);
  /** The config as last published (immutable snapshot — read from any thread). */
  std::shared_ptr<const MeshConfig> MeshConfigSnapshot() const;
  /** Who may learn our address: read by the mesh, delivery and calls on any thread (outlives them all). */
  const mesh::AddressDisclosureGate& AddressDisclosure() const override { return address_disclosure_; }
  void PublishAddressDisclosure(mesh::AddressDisclosurePolicy policy);
  /** The relays' admission (ComputeMeshAdmission, against the reachability as measured now). */
  void ApplyAdmission(const std::unordered_set<std::string>& contact_peer_ids, bool prefer_contacts, bool node,
                      bool mobile_ephemeral);

  // --- Reachability ---------------------------------------------------------------------------------------------
  mesh::ReachabilitySnapshot Reachability() const override;
  void RunReachabilityProbe(bool try_upnp) override;
  void TryUpnpPortMapping() override;
  void SetOnReachabilityUpdated(std::function<void()> callback) override;
  /**
   * A probe finished (UI), or the Node's banner is due (the coordinator's tick): the app hears it, on that thread. The
   * callback runs under a lock SetOnReachabilityUpdated takes too, so once a clear returns it never runs again; it
   * must be quick (the app's posts to UI) and must not set the callback itself.
   */
  void ReachabilityUpdated();
  /**
   * k6: a probe finished (UI). True when our seed-observed public address moved since the last one seen (a NAT rebind,
   * a network change's re-probe: mobility churn).
   */
  bool NoteObservedAddress();
  /** The 1 s tick: a Node outbound-only or blocked for 30 s tells the app, once (its banner). */
  void TickReachabilityUx(bool node);

  // --- The io lane ----------------------------------------------------------------------------------------------
  size_t LinkCount() const override { return link_count_->load(std::memory_order_relaxed); }
  /** Turns on the lane's link-state publishing (the UI's link reads) and follows it for LinkCount. */
  void StartLinkState();
  /** Before the runtime goes with the mesh. */
  void StopLinkState();
  /**
   * The mesh lane's guards (#816): a turn past 50 ms is logged, at most once per 10 s, and each turn's posted tasks
   * and timers stop at 10 ms (the rest run in the next turn).
   */
  void WatchLaneTurns();

  // --- The device's network and the LAN -------------------------------------------------------------------------
  /**
   * Watches the device's network (the OS monitor is the app's): each change, the baseline first, reaches `on_change`
   * on a monitor thread until StopWatchingNetwork. Idempotent: a second call while watching changes nothing.
   */
  void WatchNetwork(std::function<void(const NetworkChange&)> on_change);
  /** No `on_change` call is running or will run once this returns. Idempotent. */
  void StopWatchingNetwork();
  /**
   * k5: the mesh's side of a network change (any thread): the running mesh re-validates its links and addresses.
   * What it made of the change (none for the baseline) is returned for the features riding it.
   */
  std::optional<mesh::LocalNetworkChange> OnNetworkChanged(const NetworkChange& change);
  /** Listens for peers on the LAN (mDNS); each reaches `on_peer` on the discovery thread until StopLanDiscovery. */
  void StartLanDiscovery(std::function<void(const mesh::LanMdnsDiscoveredPeer&)> on_peer);
  /** What this device announces on the LAN: its PeerId and Amp UDP port; empty / 0 announces nothing. */
  void AdvertiseOnLan(const std::string& peer_id, int amp_udp_port);
  /**
   * While Amp listens: announce this device on the LAN when `announce()` says so (asked only then), else nothing.
   */
  void SyncLanAdvertisement(const std::function<bool()>& announce);
  /**
   * Account setup is finished (true) or not (false). LAN discovery waits for true (default true: a node, a probe and
   * the tests start it at once); a request made meanwhile runs when it comes. The app sets it per profile.
   */
  void SetLanDiscoveryAllowed(bool allowed);
  /** Stops listening and announcing. Idempotent. */
  void StopLanDiscovery();

  // --- The directory cache --------------------------------------------------------------------------------------
  /**
   * Keeps the directory's mesh nodes fresh and on disk (in the profile's data dir: one backend's nodes are never
   * another's): the mesh's directory twin first, then `directory`. `on_updated` runs on a worker after a refresh lands.
   * Once per profile; `directory` must outlive StopDirectoryCache. `source`: the directory's address the node list
   * comes from (its primary provider): the saved list is kept with it, and one saved from another source is not loaded
   * (profile-model; pp-cpp-mesh 10.2.0).
   */
  void StartDirectoryCache(mesh::IDirectoryClient& directory, const std::string& profile_data_dir,
                           const std::string& source, std::function<void()> on_updated);
  /** Whether the directory cache runs. */
  bool HasDirectoryCache() const { return directory_cache_ != nullptr; }
  /** The cached nodes (every row; empty when not running). Any thread. */
  std::vector<mesh::MeshDirectoryNode> DirectoryNodesSnapshot() const;
  /** Refresh now. */
  void RefreshDirectory();
  /** Refresh when it is due (the session's 1 s tick). */
  void MaybeRefreshDirectory();
  /** Drops the cache (the profile closes). Idempotent. */
  void StopDirectoryCache();
  /**
   * What this profile saw mesh nodes do wrong (N032), kept with the directory cache: one per profile, persisted in
   * its data dir. Never null (in memory only while no cache runs). Any thread.
   */
  std::shared_ptr<MeshNodeReputation> NodeReputation() const;

  // --- The neutral mesh objects (L015): reach, the hop policy, the media relay client. Kept for the owner's
  // lifetime and lent to the features riding the mesh; the session says where the mesh is in its life.
  mesh::MeshConnectivity& Connectivity() override { return *connectivity_; }
  /** The media relay client (calls and broadcast). */
  mesh::MeshMediaRelay& MediaRelay() { return *media_relay_; }
  /**
   * Who hears which relay circuit reach chose (calls: H011, announced to the call peer). Connectivity has one
   * such slot and this owner keeps it — it remembers the relay too (K015) — so a consumer sets its hook here; it
   * runs on connectivity's lane, and once this returns the previous one never runs again. Empty: none.
   */
  void SetOnRelayChosen(std::function<void(const std::string& relay_peer_id)> hook);
  /** K015: the relays that last carried this device's circuits, most recent first (any thread). */
  std::vector<std::string> LastGoodRelays() const;
  /** What the mesh objects read: contacts, directory and DHT nodes, the mesh, LAN notes, where endpoints go. */
  void SetMeshInputs(const MeshConnectivityWiringInputs& inputs);
  /** The mesh services are up (or rebound): the hop policy, then connectivity and the relay client, wire. */
  void WireMeshObjects();
  /** A rewire is starting (the role's capabilities changed): the relay client and the dial registry go. */
  void DetachMeshObjects();
  /** The mesh is about to stop: the hop policy stops reading it; reach work in flight is dropped. */
  void BeginMeshStop();
  /** The features let go: the relay client closes (before the transports detach). */
  void DropMediaRelayClient();
  /** The mesh stopped (its workers joined): connectivity forgets it. */
  void EndMeshStop();
  /** A reachability probe finished: the local view follows the advertised addresses; the hop policy, soon. */
  void RefreshMeshView();
  /** Something the hop policy reads changed (directory nodes): push it soon. */
  void PushHopPolicySoon();
  /** While `want`: a reservation on the mesh seeds, renewed every 20 s (contacts reach us by PeerId, no relay). */
  void StayReachable(bool want);
  /** The profile closes: the mesh objects drop everything. */
  void ClearMeshObjects();

private:
  void ConfigureDht(const QueryInputs& inputs, bool node_role);
  void ConfigureDirectory(const QueryInputs& inputs, bool node_role);
  /** The profile's last good relays, read from its data dir unless already held for it. */
  void LoadLastGoodRelays(const std::string& profile_data_dir);
  /** Circuit reach chose `relay_peer_id` (connectivity's lane): remember it, saved on a worker; tell the hook. */
  void OnRelayChosen(const std::string& relay_peer_id);

  // What the mesh learned across runs, and who hears about it: read by connectivity's and the hop feed's
  // callbacks, so declared before both (they go first).
  mutable std::mutex relay_memory_mu_;
  std::shared_ptr<LastGoodRelayStore> last_good_relays_ = std::make_shared<LastGoodRelayStore>(); // relay_memory_mu_
  std::function<void(const std::string&)> on_relay_chosen_;                                       // relay_memory_mu_

  /** Who may learn our address; read by the mesh, delivery and call paths on any thread (declared first: goes last). */
  mesh::AddressDisclosureGate address_disclosure_;
  /** The config as published (EffectiveMeshConfig): the call stack and the hop policy read it on their threads. */
  mutable std::mutex config_mu_;
  std::shared_ptr<const MeshConfig> config_snapshot_ = std::make_shared<const MeshConfig>(); // config_mu_
  /** Why the last start failed (empty: it did not). Written by the bring-up worker, read by the settings (UI). */
  std::string last_error_;

  // The neutral mesh objects outlive the mesh they ride (declared before it: they go after it).
  std::unique_ptr<mesh::MeshConnectivity> connectivity_;
  /** The media_relay client, built on connectivity (declared after it: goes first). */
  std::unique_ptr<mesh::MeshMediaRelay> media_relay_;
  /** Pushes the candidate policy into connectivity while the mesh runs (declared after it: goes first). */
  std::unique_ptr<MeshHopPolicyFeed> hop_feed_;
  /** The seed reservation's renewal (coordinator timer); 0 = none. */
  uint64_t stay_reachable_timer_ = 0;
  /** LinkCount(): written on the lane at each link-state change (StartLinkState), read from any thread. */
  std::shared_ptr<std::atomic<size_t>> link_count_ = std::make_shared<std::atomic<size_t>>(0);
  /** The lane's link-state listener (0: none). */
  std::atomic<uint64_t> link_state_listener_{0};
  std::unique_ptr<mesh::MeshHost> mesh_;
  /** The OS network monitor while the session watches. */
  std::unique_ptr<NetworkMonitor> network_monitor_;
  /** LAN discovery and announcement while the mesh services run. */
  std::unique_ptr<mesh::LanMdnsDiscovery> lan_mdns_;
  LanDiscoveryGate lan_gate_{{[this](const std::string& peer_id, const int amp_udp_port) {
                                if (lan_mdns_ && lan_mdns_->IsRunning()) {
                                  // Empty host_ips → LanMdnsDiscovery enumerates LAN IFs (Amp typically binds 0.0.0.0).
                                  lan_mdns_->SetAdvertisement(peer_id, amp_udp_port, {});
                                }
                              },
                              [this]() {
                                if (lan_mdns_) {
                                  lan_mdns_->Stop();
                                  lan_mdns_.reset();
                                }
                              }}};
  /** The directory's mesh nodes, for the profile's lifetime (across mesh restarts). */
  std::unique_ptr<mesh::MeshDirectoryCache> directory_cache_;
  /** N032: this profile's verdicts on mesh nodes; replaced with the directory cache (a profile switch). */
  mutable std::mutex reputation_mu_;
  std::shared_ptr<MeshNodeReputation> node_reputation_ = std::make_shared<MeshNodeReputation>();
  /** A node tries UPnP on its first start only. */
  bool upnp_auto_tried_ = false;
  /** Last seed-observed public address (k6 churn), kept across mesh restarts. UI thread. */
  std::string last_observed_addr_;
  /**
   * The app's reachability callback (SetOnReachabilityUpdated): set and cleared on UI, run on UI and on the
   * coordinator's tick (TickReachabilityUx), always under its lock.
   */
  std::mutex reachability_updated_mu_;
  std::function<void()> on_reachability_updated_; // reachability_updated_mu_
  /** The Node's outbound-only banner: shown once; since when the state held (steady ms; 0: not now). */
  bool reachability_banner_shown_ = false;
  uint64_t reachability_outbound_since_ms_ = 0;
};

} // namespace pbr
