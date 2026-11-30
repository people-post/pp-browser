#pragma once

#include "common/MeshConfig.h"
#include "common/ServiceEndpoints.h"
#include "lib/people/IdentityStore.h"
#include "lib/people/MeshNodeReputation.h"
#include "mesh/host/LocalNetworkChange.h"
#include "mesh/host/MeshHost.h"
#include "mesh/reachability/LanMdnsDiscovery.h"
#include "mesh/reachability/Reachability.h"
#include "mesh/types/AddressDisclosure.h"
#include "mesh/types/DirectoryTypes.h"
#include "mesh/types/IDirectoryClient.h"
#include "common/Error.h"
#include "common/NetworkChange.h"
#include "feature/conversations/MeshConnectivityWiring.h"
#include "mesh/connectivity/MeshConnectivity.h"

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

/**
 * Who owns the hub's mesh (feature/product's `ProductMesh`). Messaging runs on the mesh but never
 * builds it: the owner gives it the profile's role — what it hosts and serves, its DHT and
 * directory, the row it publishes for itself — when the hub asks, and frees it when the hub lets it
 * go. The hub keeps the order of the way down (participants, transports) around Stop / Release.
 *
 * The mesh's mechanics are the owner's (CR018): what it publishes (the config, who may learn our address), the
 * relays' admission, reachability and its probe, the LAN announcement, the io lane's link count and turn guards, the
 * mesh's side of a network change; the hub says when, and what it decided.
 *
 * Calls come from the hub: Start on a worker (the reachability probe may block), the rest on the
 * hub's (UI) thread unless noted.
 */
class HubMeshOwner {
public:
  struct StartRequest {
    /** The mesh slice (normalized; the owner applies the device's role). */
    MeshConfig mesh;
    /** The device's keys (the mesh's identity). */
    IdentityStore* identity = nullptr;
    /** The profile's data dir: where the owner keeps what the mesh learned across runs (its last good relays). */
    std::string profile_data_dir;
    /** Shutdown was requested: start stopping, skip the blocking probe. */
    bool stopping = false;
    /** The reachability probe finished — on the mesh's io lane. */
    std::function<void()> on_reachability_updated;
  };

  /** What the DHT and directory ask, as the hub knows it now. */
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

  virtual ~HubMeshOwner() = default;

  /**
   * Builds and starts the mesh; it is the hub's to use until Stop. The error carries the mesh's reason, kept as the
   * last error (LastError; a start clears it).
   */
  virtual Roe<mesh::MeshHost*> Start(StartRequest request) = 0;
  /** The running mesh, from a start that succeeded to its release (null otherwise). Any thread. */
  virtual mesh::MeshHost* Host() = 0;
  /** Why the last start failed (empty when it did not). */
  virtual std::string LastError() const = 0;
  /** Shutdown was asked (true) or the ask undone (false): the running mesh stops (or no longer); circuit waits end. */
  virtual void SetStopping(bool stopping) = 0;
  /** The DHT and directory for the role, against these peers: after Start, and when nodes or the role change. */
  virtual void ConfigureQueries(const QueryInputs& inputs) = 0;
  /** The role's inbound serving (circuit, media relay) after a capability change. */
  virtual void ApplyServing(const MeshConfig& config) = 0;
  /** Stops the mesh (its workers joined); the object stays until Release. */
  virtual void Stop() = 0;
  /** Frees the stopped mesh. */
  virtual void Release() = 0;

  // --- What the owner publishes for the hub ------------------------------------------------------------------
  /** The mesh config as it applies on this device (EffectiveMeshConfig): what the mesh's readers act on. */
  virtual void PublishConfig(const MeshConfig& mesh, bool mobile) = 0;
  /** The config as last published (immutable snapshot; any thread). */
  virtual std::shared_ptr<const MeshConfig> MeshConfigSnapshot() const = 0;
  /** Who may learn our address: read by the mesh, delivery and calls on any thread; outlives them all. */
  virtual const mesh::AddressDisclosureGate& AddressDisclosure() const = 0;
  virtual void PublishAddressDisclosure(mesh::AddressDisclosurePolicy policy) = 0;
  /** The relays' admission from our contacts' PeerIds and the role, against the reachability as measured now. */
  virtual void ApplyAdmission(const std::unordered_set<std::string>& contact_peer_ids, bool prefer_contacts, bool node,
                              bool mobile_ephemeral) = 0;

  // --- Reachability ------------------------------------------------------------------------------------------
  /** As last measured (empty while no mesh runs). Any thread. */
  virtual mesh::ReachabilitySnapshot Reachability() const = 0;
  /** Probe again; `try_upnp` maps the port first. No-op while no mesh runs. */
  virtual void RunReachabilityProbe(bool try_upnp) = 0;
  /** A UPnP port mapping (inside a probe). No-op while no mesh runs. */
  virtual void TryUpnpPortMapping() = 0;
  /** The app's callback when reachability was measured again, or a Node's outbound-only state lasted. UI. */
  virtual void SetOnReachabilityUpdated(std::function<void()> callback) = 0;
  /** A probe finished (UI): the app hears it. */
  virtual void ReachabilityUpdated() = 0;
  /** k6: a probe finished (UI). True when our seed-observed public address moved since the last one seen. */
  virtual bool NoteObservedAddress() = 0;
  /** The 1 s tick: a Node outbound-only or blocked for 30 s tells the app, once. */
  virtual void TickReachabilityUx(bool node) = 0;

  // --- The io lane -------------------------------------------------------------------------------------------
  /** The link count as the io lane last published it; never takes the io lock (#816). 0 while no mesh runs. */
  virtual size_t LinkCount() const = 0;
  /** Turns on the lane's link-state publishing and follows it for LinkCount. */
  virtual void StartLinkState() = 0;
  /** Before the runtime goes with the mesh. */
  virtual void StopLinkState() = 0;
  /** The mesh lane's guards (#816): slow turns logged, each turn's posted work budgeted. */
  virtual void WatchLaneTurns() = 0;

  // --- The device's network and the LAN ----------------------------------------------------------------------
  /**
   * Watches the device's network (the OS monitor is the app's): each change, the baseline first, reaches `on_change`
   * on a monitor thread until StopWatchingNetwork. The hub watches while its mesh services run.
   */
  virtual void WatchNetwork(std::function<void(const NetworkChange&)> on_change) = 0;
  /** No `on_change` call is running or will run once this returns. Idempotent. */
  virtual void StopWatchingNetwork() = 0;
  /** k5: the mesh's side of a network change (any thread); what it made of it (none for the baseline). */
  virtual std::optional<mesh::LocalNetworkChange> OnNetworkChanged(const NetworkChange& change) = 0;
  /** Listens for peers on the LAN (mDNS); each reaches `on_peer` on the discovery thread until StopLanDiscovery. */
  virtual void StartLanDiscovery(std::function<void(const mesh::LanMdnsDiscoveredPeer&)> on_peer) = 0;
  /** What this device announces on the LAN: its PeerId and Amp UDP port; empty / 0 announces nothing. */
  virtual void AdvertiseOnLan(const std::string& peer_id, int amp_udp_port) = 0;
  /** While Amp listens: announce this device on the LAN when `announce()` says so (asked only then), else nothing. */
  virtual void SyncLanAdvertisement(const std::function<bool()>& announce) = 0;
  /** Stops listening and announcing. Idempotent. */
  virtual void StopLanDiscovery() = 0;

  /**
   * Keeps the directory's mesh nodes fresh and on disk (in the profile's data dir: one backend's nodes are never
   * another's): the mesh's directory twin first, then `directory`. `on_updated` runs on a worker after a refresh lands.
   * Once per profile; `directory` must outlive StopDirectoryCache. `source`: the directory's address the node list
   * comes from (its primary provider): the saved list is kept with it, and one saved from another source is not loaded
   * (profile-model; pp-cpp-mesh 10.2.0).
   */
  virtual void StartDirectoryCache(mesh::IDirectoryClient& directory, const std::string& profile_data_dir,
                                   const std::string& source, std::function<void()> on_updated) = 0;
  /** Whether the directory cache runs. */
  virtual bool HasDirectoryCache() const = 0;
  /** The cached nodes (every row; empty when not running). Any thread. */
  virtual std::vector<mesh::MeshDirectoryNode> DirectoryNodesSnapshot() const = 0;
  /** Refresh now. */
  virtual void RefreshDirectory() = 0;
  /** Refresh when it is due (the hub's 1 s tick). */
  virtual void MaybeRefreshDirectory() = 0;
  /** Drops the cache (the profile closes). Idempotent. */
  virtual void StopDirectoryCache() = 0;
  /**
   * What this profile saw mesh nodes do wrong (N032), kept with the directory cache: one per profile, persisted in
   * its data dir. Never null (in memory only while no cache runs). Any thread.
   */
  virtual std::shared_ptr<MeshNodeReputation> NodeReputation() const = 0;

  // --- The neutral mesh objects (L015): reach, the hop policy, the media relay client. The owner keeps them for
  // the hub's lifetime and lends them to the features riding the mesh; the hub says where it is in the mesh's
  // life, and the owner does what that means for them.

  /** Reaching peers on the mesh (dial registry, circuits, rendezvous): messaging reaches peers through it too. */
  virtual mesh::MeshConnectivity& Connectivity() = 0;
  /** What the mesh objects read: contacts, directory and DHT nodes, the mesh, LAN notes, where endpoints go. */
  virtual void SetMeshInputs(const MeshConnectivityWiringInputs& inputs) = 0;
  /** The mesh services are up (or rebound): the hop policy, then connectivity and the relay client, wire. */
  virtual void WireMeshObjects() = 0;
  /** A rewire is starting (the role's capabilities changed): the relay client and the dial registry go. */
  virtual void DetachMeshObjects() = 0;
  /** The mesh is about to stop: the hop policy stops reading it; reach work in flight is dropped. */
  virtual void BeginMeshStop() = 0;
  /** The features let go: the relay client closes (before the transports detach). */
  virtual void DropMediaRelayClient() = 0;
  /** The mesh stopped (its workers joined): connectivity forgets it. */
  virtual void EndMeshStop() = 0;
  /** A reachability probe finished: the local view follows the advertised addresses; the hop policy, soon. */
  virtual void RefreshMeshView() = 0;
  /** Something the hop policy reads changed (directory nodes): push it soon. */
  virtual void PushHopPolicySoon() = 0;
  /** While `want`: a reservation on the mesh seeds, renewed every 20 s (contacts reach us by PeerId, no relay). */
  virtual void StayReachable(bool want) = 0;
  /** The profile closes: the mesh objects drop everything. */
  virtual void ClearMeshObjects() = 0;
};

} // namespace pbr
