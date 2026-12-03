#pragma once

#include "common/Error.h"
#include "core/types/MeshConfig.h"
#include "common/Module.h"
#include "core/types/NetworkChange.h"
#include "feature/product/MeshConnectivityWiring.h"
#include "feature/product/ProductMesh.h"
#include "feature/product/SessionParticipant.h"
#include "mesh/dht/DhtTypes.h"
#include "mesh/reachability/LanMdnsDiscovery.h"

#include <atomic>
#include <functional>
#include <string>
#include <unordered_set>
#include <vector>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

class ConversationsHub;
class ProductStack;

/**
 * The profile session's mesh (capability-repos CR018, CR029 move 2a step 2a-4): when the app's mesh (`ProductMesh`)
 * comes up and goes down, and the session's decisions on it. The order is the one the conversations hub once ran
 * itself, step for step; the hub (the session's messaging part) now only reports where it is (HubLifecycleListener,
 * forwarded here by `ProductStack`), and its own part of the mesh stays its own: attaching and detaching its transports
 * (`ConversationsHub::AttachToMesh` / `DetachFromMesh`) and the orchestrator's tick.
 *
 * - **Sequencing:** the bring-up on a worker after messaging is ready (StartMesh: the host, the services, the queries),
 *   messaging's attach on UI; the stop where messaging goes (StopMesh: the calls + mesh stop order, in one place); the
 *   capability refresh's detach and rebind; the participants' mesh hooks at each point, in the session's order (up in
 *   registration order, down in reverse).
 * - **Decisions, where their data is:** who may learn our address (the profile's contacts and our own account's
 *   devices); which discovered LAN peers are contacts, and their endpoints (to delivery's PeerAccess through the
 *   orchestrator); whether to announce on the LAN, keep a phone's link-scope listen, stay reachable (the node role, a
 *   participant's want: a call on a phone).
 * - **What calls borrow:** what the mesh's reach reads (MeshInputs), the prefetch before a call, the ephemeral listen's
 *   re-evaluation.
 *
 * Threads: each entry runs where messaging reports the point (noted on each); posted work holds `this`, which the app
 * frees after its teardown quiesce (THREADING.md § Teardown quiesce). It borrows the session (its profile, runtimes and
 * messaging part) and the mesh; both outlive it, and what the mesh keeps of it (its callbacks) stops when the profile
 * closes.
 */
class SessionMesh : public Module {
public:
  /** The session's participants now, in registration order. */
  using Participants = std::function<std::vector<SessionParticipant*>()>;

  SessionMesh(ProductMesh& mesh, ProductStack& session, Participants participants);
  SessionMesh(const SessionMesh&) = delete;
  SessionMesh& operator=(const SessionMesh&) = delete;

  // --- The profile ---------------------------------------------------------------------------------------------
  /**
   * Before messaging initializes on a profile (UI): the mesh config it opens with (`mesh`, the settings' slice) is
   * published, and who may learn our address from it.
   */
  void OnProfileOpening(const MeshConfig& mesh);
  /** Messaging's stores are open and the participants opened theirs (UI): the directory's mesh nodes start. */
  void OnStoresOpened();
  /** A messaging stack was built (its thread): the mesh objects read it (before the participants hear). */
  void WireMeshConnectivity();
  /** The local stack is ready for an unlock (its thread): the contacts' endpoints go to delivery; admission follows. */
  void RegisterContactEndpoints();
  /** The messaging stack went (after the participants): a later unlock brings the mesh up again. */
  void OnMessagingDropped();
  /** The profile's teardown, after the participants freed theirs (UI): the mesh objects and the directory cache go. */
  void OnShutdown();

  // --- The mesh's life -----------------------------------------------------------------------------------------
  /** Messaging is ready (its thread): the mesh comes up on a worker, unless a bring-up is under way or done. */
  void ScheduleMeshBringUp();
  /** Messaging attached its transports (UI): what rides the mesh points at them. */
  void OnMeshAttached();
  /**
   * The mesh stops (the bring-up worker for a restart, Shutdown on UI, a discarded bring-up on its thread): the calls +
   * mesh stop order — the participants let go between circuit aborts, the relay client closes, LAN and messaging's
   * transports detach, the host stops (its workers joined), the participants free what used it, the host goes.
   */
  void StopMesh();
  /** The 1 s tick while messaging is ready (coordinator): the directory, the phone's listen, the LAN, the banner. */
  void OnMeshTick();
  /** The settings' mesh slice changed (UI): published again; staying reachable follows. */
  void OnMeshSettingsChanged();
  /** What the role hosts or serves changed while the mesh runs (UI): the media objects rewire around it. */
  void RefreshMeshCapabilities();

  // --- Changes -------------------------------------------------------------------------------------------------
  /** The address book changed (its writer's thread): who may learn our address is published again on UI. */
  void OnContactsChanged();
  /** Who may learn our address, published from the profile's contacts and our devices (any thread). */
  void PublishAddressDisclosure();
  /**
   * The device's network changed (any thread: the OS monitor's, a test's): the mesh re-validates, then the
   * participants hear it with the mesh's view (none for the baseline).
   */
  void OnLocalNetworkChanged(const NetworkChange& change);
  /** Re-evaluate the mobile ephemeral listen (a participant's want changed, the app went to the background). */
  void SyncMobileEphemeralListen();
  /** The app came back to the foreground (UI): the mesh's UDP socket is checked while the mesh is ready (#416). */
  void OnAppForeground();

  // --- What calls borrow ---------------------------------------------------------------------------------------
  /** What the mesh's reach reads (the mesh, directory / DHT nodes, the seed probe, LAN notes, where endpoints go). */
  MeshConnectivityWiringInputs MeshInputs();
  /** Warm the way to `identity` before a call: its directory entry, its link, a DHT lookup on a Node. */
  void PrefetchPeerReachability(const std::string& identity);

  // --- The decisions, as they stand now -----------------------------------------------------------------------
  /** A phone keeps a link-scope listen (and relays media for its contacts) while a participant wants it: a call. */
  bool WantsEphemeralListen() const;

private:
  ConversationsHub& Hub() const;
  std::vector<SessionParticipant*> Up() const { return participants_(); }
  std::vector<SessionParticipant*> Down() const;

  Roe<void> StartMesh();
  void StartMeshServices();
  void OnReachabilityUpdated();
  void ApplyMeshAdmissionPolicies();
  /** Republish the config the hub holds now, and who may learn our address. */
  void PublishMeshConfig();
  void PublishAddressDisclosure(const MeshConfig& mesh);
  void SyncStayReachable();
  void SyncLanMdnsAdvertisement();
  void OnLanMdnsPeerDiscovered(const mesh::LanMdnsDiscoveredPeer& peer);
  void NoteLanMdnsPeerId(const std::string& peer_id);
  void ConfigureMeshQueries();
  /** The directory cache's nodes with only the addresses worth dialling (DirectoryNodesForDial). */
  std::vector<mesh::MeshDirectoryNode> DirectoryNodes() const;
  void RegisterMeshDirectoryEndpoints();
  void RegisterDhtBootstrapEndpoints();
  void ApplyDhtFindPeerResult(const std::string& peer_id, const mesh::PeerRoutingRecord& record);

  ProductMesh& mesh_;
  ProductStack& session_;
  Participants participants_;
  /** A bring-up is scheduled or done for this messaging stack (cleared when it goes). */
  std::atomic<bool> bringup_scheduled_{false};
  /**
   * The PeerIds of our contacts (and those mesh reach noted) whose LAN announcements we take: refilled with the
   * contacts' endpoints. UI thread (and the unlock's).
   */
  std::unordered_set<std::string> lan_mdns_contact_peer_ids_;
};

} // namespace pbr
