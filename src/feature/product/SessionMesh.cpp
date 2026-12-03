#include "feature/product/SessionMesh.h"

#include "amp/link/IoLaneMutex.h"
#include "core/base/StartupTiming.h"
#include "common/runtime/AppRuntime.h"
#include "core/people/AccountKeyResolver.h"
#include "core/people/DirectoryShadowCache.h"
#include "feature/conversations/ConversationsHub.h"
#include "feature/product/ProductStack.h"
#include "lib/delivery/DirectChatTargetFromContact.h"
#include "core/people/ContactAddressDisclosure.h"
#include "core/people/ContactIdentity.h"
#include "core/people/MeshHopPolicy.h"
#include "core/people/RegistrationStatus.h"
#include "mesh/dht/DhtRecordCodec.h"
#include "mesh/reach/PeerReachSelect.h"
#include "mesh/reachability/Reachability.h"

#include <algorithm>
#include <utility>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

SessionMesh::SessionMesh(ProductMesh& mesh, ProductStack& session, Participants participants)
    : mesh_(mesh), session_(session), participants_(std::move(participants)) {
  redirectLogger("SessionMesh");
}

ConversationsHub& SessionMesh::Hub() const {
  return session_.Hub();
}

std::vector<SessionParticipant*> SessionMesh::Down() const {
  std::vector<SessionParticipant*> participants = Up();
  std::reverse(participants.begin(), participants.end());
  return participants;
}

// --- The profile --------------------------------------------------------------------------------------------------

void SessionMesh::OnProfileOpening(const MeshConfig& mesh) {
  // The hub takes these settings at Initialize; nothing reads the mesh's copy before it does.
  mesh_.PublishConfig(mesh, Hub().HostKind().mobile);
  PublishAddressDisclosure(mesh); // who may learn our address too: it reads the address book
}

void SessionMesh::OnStoresOpened() {
  SessionRuntimes& runtimes = session_.Runtimes();
  ProfileData* profile = session_.Profile();
  if (!runtimes.relays.HasDirectory() || profile == nullptr) {
    return;
  }
  // The directory's mesh nodes, kept by the mesh. An update lands where the refresh ran (a worker): the session's work
  // is on UI. Its source is the primary directory's address: a list another directory gave is not loaded for this one.
  const std::vector<ServiceEndpointConfig> providers = EffectiveDirectoryProviders(Hub().DirectorySettings());
  const std::string source =
      providers.empty() ? std::string() : NormalizeRegistrationBackend(providers.front().base_url);
  mesh_.StartDirectoryCache(runtimes.relays.Directory(), profile->data_dir, source, [this]() {
    AppRuntime::PostUI([this]() {
      if (Hub().ShutdownRequested()) {
        return;
      }
      RegisterMeshDirectoryEndpoints();
      ConfigureMeshQueries();
      mesh_.PushHopPolicySoon(); // directory nodes are rendezvous / seed candidates
    });
  });
}

void SessionMesh::WireMeshConnectivity() {
  mesh_.SetMeshInputs(MeshInputs());
}

void SessionMesh::RegisterContactEndpoints() {
  MeshDeliveryOrchestrator* messaging = Hub().MeshMessagingOrNull();
  ProfileData* profile = session_.Profile();
  if (messaging == nullptr || profile == nullptr || !profile->contacts) {
    return;
  }
  auto listed = profile->contacts->List();
  if (!listed) {
    return;
  }
  lan_mdns_contact_peer_ids_.clear();
  for (const Contact& contact : *listed) {
    messaging->RegisterContactDirectEndpoints(contact);
    for (const std::string& peer_id : PeerIdsFromContact(contact)) {
      lan_mdns_contact_peer_ids_.insert(peer_id);
    }
  }
  ApplyMeshAdmissionPolicies();
}

void SessionMesh::OnMessagingDropped() {
  bringup_scheduled_.store(false, std::memory_order_release);
}

void SessionMesh::OnShutdown() {
  mesh_.ClearMeshObjects();
  mesh_.StopDirectoryCache();
}

// --- The mesh's life ----------------------------------------------------------------------------------------------

void SessionMesh::ScheduleMeshBringUp() {
  if (bringup_scheduled_.exchange(true, std::memory_order_acq_rel)) {
    return;
  }
  AppRuntime::PostWorkerNormal([this]() {
    StartupPhase phase("ConversationsHub::MeshBringUpAsync"); // the startup mark keeps its name
    if (Hub().ShutdownRequested()) {
      return;
    }
    if (auto mesh_start = StartMesh(); !mesh_start) {
      if (Hub().ShutdownRequested()) {
        return;
      }
      log().warning << "async mesh host start failed: " << mesh_start.error().message
                    << " (direct P2P unavailable; relay messaging may still work)";
    }
    mesh_.StartLinkState();
    mesh_.WatchLaneTurns();
    if (Hub().ShutdownRequested()) {
      return;
    }
    // Messaging attaches and says mesh ready on the UI thread (the orchestrator is UI-touched).
    AppRuntime::PostUI([this]() {
      if (!Hub().AttachToMesh()) {
        return;
      }
      SyncStayReachable();
    });
  });
}

Roe<void> SessionMesh::StartMesh() {
  StartupPhase phase("ConversationsHub::StartMesh"); // the startup mark keeps its name
  ConversationsHub& hub = Hub();
  if (hub.ShutdownRequested() || AppRuntime::IsShuttingDown()) {
    return Error("shutdown in progress");
  }
  StopMesh();

  ProfileData* profile = session_.Profile();
  ProductMesh::StartRequest request;
  request.mesh = hub.MeshSettings();
  request.identity = profile != nullptr ? profile->identity.get() : nullptr;
  request.profile_data_dir = profile != nullptr ? profile->data_dir : std::string();
  request.stopping = hub.ShutdownRequested();
  // Runs on the mesh's io lane (ReachabilityEngine): the session's work is on UI.
  request.on_reachability_updated = [this]() { AppRuntime::PostUI([this]() { OnReachabilityUpdated(); }); };
  auto started = mesh_.Start(std::move(request)); // the mesh keeps a failure as its last error
  if (!started) {
    return started.error();
  }
  mesh::MeshHost* host = *started;
  if (hub.ShutdownRequested()) {
    mesh_.Stop();
    mesh_.Release();
    return Error("shutdown in progress");
  }
  if (host->Amp()) {
    log().info << "amp stack listen=" << host->AmpListenMultiaddr();
  } else {
    log().info << "mesh disabled (mesh_enabled=false); peer mesh underlay off";
  }
  StartMeshServices();
  ConfigureMeshQueries();
  mesh_.RefreshDirectory();
  if (hub.ShutdownRequested()) {
    StopMesh();
    return Error("shutdown in progress");
  }
  return {};
}

void SessionMesh::StartMeshServices() {
  mesh::MeshHost* host = mesh_.Host();
  if (host == nullptr || !host->IsRunning()) {
    return;
  }
  mesh_.StartLanDiscovery([this](const mesh::LanMdnsDiscoveredPeer& peer) { OnLanMdnsPeerDiscovered(peer); });
  ApplyMeshAdmissionPolicies();
  for (SessionParticipant* participant : Down()) {
    participant->OnMeshMediaDetach();
  }
  mesh_.WireMeshObjects();
  for (SessionParticipant* participant : Up()) {
    participant->OnMeshServicesStarted();
  }
  SyncLanMdnsAdvertisement();
  // k5: the network watch lives with the mesh services. Monitor thread → messaging's entry point, which reports back
  // here (any thread); StopMesh stops the watch before it tears the mesh down, so the mesh outlives every callback.
  mesh_.WatchNetwork([this](const NetworkChange& change) { Hub().OnLocalNetworkChanged(change); });
}

void SessionMesh::OnAppForeground() {
  // #416: iOS can leave the mesh's UDP socket dead across a suspend; the mesh reopens it.
  if (mesh::MeshHost* mesh = mesh_.Host(); Hub().IsMeshReady() && mesh) {
    mesh->EnsureUdpSocketAlive(mesh::UdpSocketCheckReason::Requested);
  }
}

void SessionMesh::OnReachabilityUpdated() {
  if (Hub().ShutdownRequested()) {
    return;
  }
  ApplyMeshAdmissionPolicies();
  RegisterContactEndpoints();
  mesh_.RefreshMeshView(); // the local view follows the probe; seed reachability gates the hop policy
  if (mesh_.NoteObservedAddress()) {
    for (SessionParticipant* participant : Up()) {
      participant->OnObservedAddressChanged();
    }
  }
  mesh_.ReachabilityUpdated();
}

void SessionMesh::OnMeshAttached() {
  // Same orchestrator, now with Amp transports: what rides the mesh keeps what it built on it.
  WireMeshConnectivity();
  RegisterContactEndpoints();
  RegisterMeshDirectoryEndpoints();
}

void SessionMesh::StopMesh() {
  mesh_.StopLinkState(); // before the runtime goes with the mesh
  mesh_.StayReachable(false);
  mesh_.StopWatchingNetwork();
  // Order: connectivity async ops dropped → call-media teardown bracketed by circuit aborts (calls let go of the mesh
  // objects) → relay client closed → LAN and Amp transports detached → MeshHost::Stop (media_relay, circuit,
  // dial-back, runtime; joins workers) → call-media freed → dial registry / circuit reach freed → the host freed.
  mesh::MeshHost* host = mesh_.Host();
  mesh_.BeginMeshStop();
  const std::function<void()> abort_circuits = [host]() {
    if (host != nullptr) {
      host->AbortInflightCircuitRequests();
    }
  };
  for (SessionParticipant* participant : Down()) {
    participant->OnMeshStopping(abort_circuits);
  }
  mesh_.DropMediaRelayClient();
  mesh_.StopLanDiscovery();
  // Amp chat / announce / broadcast transports hold PeerLinks&: they detach before MeshHost::Stop destroys Amp
  // (otherwise ~AmpBroadcastTransport::Stop UAFs).
  Hub().DetachFromMesh();
  if (host != nullptr) {
    mesh_.Stop();
  }
  for (SessionParticipant* participant : Down()) {
    participant->OnMeshStopped();
  }
  mesh_.EndMeshStop();
  if (host != nullptr) {
    mesh_.Release();
  }
}

void SessionMesh::OnMeshTick() {
  // Mesh UDP drain is MeshHost's MeshPumpThread; the DHT ticks on the io lane (MeshHost's io tick), never from here.
  mesh_.MaybeRefreshDirectory();
  SyncMobileEphemeralListen();
  SyncLanMdnsAdvertisement();
  mesh_.TickReachabilityUx(Hub().IsHelpNetworkEnabled());
}

void SessionMesh::OnMeshSettingsChanged() {
  PublishMeshConfig();
  SyncStayReachable();
}

void SessionMesh::RefreshMeshCapabilities() {
  // The hub took the new slice (it holds the settings); the mesh runs and messaging is ready.
  PublishMeshConfig();
  // Rewire sequence (L015): dependents let go of the mesh objects → reset → rewire → rebind.
  for (SessionParticipant* participant : Down()) {
    participant->OnMeshMediaDetach();
  }
  mesh_.DetachMeshObjects();
  mesh_.ApplyServing(Hub().MeshSettings()); // what the role serves inbound (circuit, media relay)
  ConfigureMeshQueries();
  ApplyMeshAdmissionPolicies();
  mesh_.WireMeshObjects(); // the hop policy pushes now: the role may have changed what is a candidate
  for (SessionParticipant* participant : Up()) {
    participant->OnMeshMediaRebound();
  }
  SyncMobileEphemeralListen();
}

// --- Changes and decisions ----------------------------------------------------------------------------------------

void SessionMesh::OnContactsChanged() {
  // Contacts decide who may learn our address: republished on every change (any thread → UI).
  AppRuntime::PostUI([this]() {
    if (!Hub().ShutdownRequested()) {
      PublishAddressDisclosure();
    }
  });
}

void SessionMesh::PublishMeshConfig() {
  ConversationsHub& hub = Hub();
  mesh_.PublishConfig(hub.MeshSettings(), hub.HostKind().mobile); // as it applies on this device
  PublishAddressDisclosure();
}

void SessionMesh::PublishAddressDisclosure() {
  PublishAddressDisclosure(Hub().MeshSettings());
}

void SessionMesh::PublishAddressDisclosure(const MeshConfig& mesh) {
  // projects/privacy T1: the setting (or everyone, for a Node), our contacts, our own account's other devices.
  const mesh::DirectAudience audience = EffectiveDirectAudience(mesh, Hub().HostKind().mobile);
  ProfileData* profile = session_.Profile();
  std::vector<Contact> book;
  if (profile != nullptr && profile->contacts) {
    if (auto listed = profile->contacts->List()) {
      book = std::move(*listed);
    }
  }
  // Our own account's other devices (M021): reachable as a Friendly contact is — once messaging holds the profile's
  // key resolver (from its Initialize to its Shutdown).
  std::vector<std::string> own_devices;
  AccountKeyResolver* account_keys = session_.Runtimes().account_keys.get();
  if (Hub().IsInitialized() && account_keys != nullptr && profile != nullptr && profile->identity) {
    if (auto identity = profile->identity->Get(); identity && !identity->account_id.empty()) {
      if (auto kept = account_keys->Kept(identity->account_id); kept && *kept) {
        own_devices = (*kept)->devices;
      }
    }
  }
  mesh_.PublishAddressDisclosure(BuildAddressDisclosurePolicy(audience, book, own_devices));
}

bool SessionMesh::WantsEphemeralListen() const {
  if (!Hub().HostKind().mobile) {
    return false;
  }
  for (SessionParticipant* participant : Up()) {
    if (participant->WantsEphemeralListen()) {
      return true;
    }
  }
  return false;
}

void SessionMesh::ApplyMeshAdmissionPolicies() {
  PublishAddressDisclosure();
  ConversationsHub& hub = Hub();
  const bool prefer = hub.MeshSettings().prefer_contacts_for_routing;
  const bool node = hub.IsHelpNetworkEnabled();
  // A017: Amp listen is always on; a phone in a call hosts at link scope.
  const bool mobile_ephemeral = WantsEphemeralListen();
  std::unordered_set<std::string> contact_ids;
  if (ProfileData* profile = session_.Profile(); profile != nullptr && profile->contacts) {
    if (auto listed = profile->contacts->List()) {
      for (const std::string& id : ContactPeerIds(*listed)) {
        contact_ids.insert(id);
      }
    }
  }
  mesh_.ApplyAdmission(contact_ids, prefer, node, mobile_ephemeral);
}

void SessionMesh::SyncStayReachable() {
  ConversationsHub& hub = Hub();
  const bool want = hub.MeshSettings().reachable_without_relay && hub.HostKind().desktop && mesh_.Host() != nullptr &&
                    hub.IsMeshReady() && !hub.ShutdownRequested();
  mesh_.StayReachable(want);
}

void SessionMesh::SyncMobileEphemeralListen() {
  if (!Hub().HostKind().mobile || !Hub().IsMessagingReady()) {
    return;
  }
  // D10/A017: Amp UDP accept is always on — TCP ephemeral listen retired. Refresh mDNS for LAN.
  if (mesh::MeshHost* host = mesh_.Host(); host != nullptr && host->Amp()) {
    SyncLanMdnsAdvertisement();
  }
}

void SessionMesh::SyncLanMdnsAdvertisement() {
  // Announce at all: the node role, or a call on a phone (asked only while Amp listens).
  mesh_.SyncLanAdvertisement([this]() { return Hub().IsHelpNetworkEnabled() || WantsEphemeralListen(); });
}

void SessionMesh::NoteLanMdnsPeerId(const std::string& peer_id) {
  // Called by mesh connectivity on the mesh's io lane: the id set is the session's (UI).
  AppRuntime::PostUI([this, peer_id]() { lan_mdns_contact_peer_ids_.insert(peer_id); });
}

void SessionMesh::OnLanMdnsPeerDiscovered(const mesh::LanMdnsDiscoveredPeer& peer) {
  // Discovery thread → UI (the contacts, the endpoints and the mDNS id set are read there).
  AppRuntime::PostUI([this, peer]() {
    if (peer.peer_id_base58.empty()) {
      return;
    }
    if (lan_mdns_contact_peer_ids_.find(peer.peer_id_base58) == lan_mdns_contact_peer_ids_.end()) {
      return;
    }
    MeshDeliveryOrchestrator* messaging = Hub().MeshMessagingOrNull();
    const auto adp = mesh::LanMdnsDiscovery::BuildAdpMultiaddr(peer);
    if (!adp || messaging == nullptr) {
      return;
    }
    if (mesh::IsLikelyUndialableLanIpv4(mesh::IpHostFromMultiaddrPrefix(*adp))) {
      log().info << "LAN mDNS skip undialable peer=" << peer.peer_id_base58 << " ma=" << *adp;
      return;
    }
    log().info << "LAN mDNS discovered peer=" << peer.peer_id_base58 << " ma=" << *adp;
    messaging->RegisterPeerDirectEndpoint(peer.peer_id_base58, *adp);
    ProfileData* profile = session_.Profile();
    if (profile == nullptr || !profile->contacts) {
      return;
    }
    auto listed = profile->contacts->List();
    if (!listed) {
      return;
    }
    for (const Contact& contact : *listed) {
      if (PeerIdFromContact(contact) != peer.peer_id_base58) {
        continue;
      }
      const DirectChatTarget target = DirectChatTargetFromContact(contact, ThreadChannel::E2ePublic);
      if (target.peer_identity_value.empty() || target.peer_identity_value == peer.peer_id_base58) {
        continue;
      }
      messaging->RegisterPeerDirectEndpoint(target.peer_identity_value, *adp);
      log().info << "LAN mDNS dial alias peer=" << peer.peer_id_base58 << " dial_key=" << target.peer_identity_value;
    }
  });
}

void SessionMesh::OnLocalNetworkChanged(const NetworkChange& change) {
  const auto local = mesh_.OnNetworkChanged(change);
  for (SessionParticipant* participant : Up()) {
    participant->OnLocalNetworkChanged(change, local ? &*local : nullptr);
  }
}

// --- Queries and endpoints ----------------------------------------------------------------------------------------

std::vector<mesh::MeshDirectoryNode> SessionMesh::DirectoryNodes() const {
  return DirectoryNodesForDial(mesh_.DirectoryNodesSnapshot());
}

void SessionMesh::RegisterMeshDirectoryEndpoints() {
  MeshDeliveryOrchestrator* messaging = Hub().MeshMessagingOrNull();
  if (messaging == nullptr || !mesh_.HasDirectoryCache()) {
    return;
  }
  messaging->Peers().RegisterNodeEndpoints(DirectoryNodes());
}

void SessionMesh::RegisterDhtBootstrapEndpoints() {
  MeshDeliveryOrchestrator* messaging = Hub().MeshMessagingOrNull();
  if (messaging == nullptr) {
    return;
  }
  // Which seeds (the directory's nodes, then the config's: EffectiveBootstrapPeers) is ours; delivery books them.
  messaging->Peers().RegisterBootstrapPeers(EffectiveBootstrapPeers(Hub().MeshSettings(), DirectoryNodes()));
  RegisterMeshDirectoryEndpoints();
}

void SessionMesh::ApplyDhtFindPeerResult(const std::string& peer_id, const mesh::PeerRoutingRecord& record) {
  MeshDeliveryOrchestrator* messaging = Hub().MeshMessagingOrNull();
  if (messaging == nullptr || peer_id.empty()) {
    return;
  }
  messaging->Peers().RegisterRankedEndpoints(peer_id, record.multiaddrs);
}

void SessionMesh::ConfigureMeshQueries() {
  mesh::MeshHost* host = mesh_.Host();
  ProfileData* profile = session_.Profile();
  if (host == nullptr || !host->Amp() || profile == nullptr || !profile->identity) {
    return;
  }
  RegisterDhtBootstrapEndpoints();
  ProductMesh::QueryInputs inputs;
  inputs.mesh = Hub().MeshSettings();
  inputs.directory = Hub().DirectorySettings();
  inputs.identity = profile->identity.get();
  inputs.directory_nodes = [this]() { return DirectoryNodes(); };
  // The mesh (and its DHT) goes before the mesh owner's connectivity.
  inputs.reach_held_down = [connectivity = &mesh_.Connectivity()](const std::string& peer_id) {
    return mesh::ReachHeldDown(connectivity->ReachFacts(peer_id), mesh::PeerReachRecord::NowMs());
  };
  constexpr size_t kDirectoryPeersPerList = 2;
  inputs.choose_directory_peers = [connectivity = &mesh_.Connectivity()](const std::vector<std::string>& keys) {
    return connectivity->ChoosePeers(keys, kDirectoryPeersPerList);
  };
  mesh_.ConfigureQueries(inputs);
}

// --- What calls borrow --------------------------------------------------------------------------------------------

MeshConnectivityWiringInputs SessionMesh::MeshInputs() {
  MeshConnectivityWiringInputs reach;
  reach.mesh = [this]() { return mesh_.Host(); };
  ProfileData* profile = session_.Profile();
  reach.contacts = profile != nullptr ? profile->contacts.get() : nullptr;
  reach.mesh_config = [this]() { return mesh_.MeshConfigSnapshot(); };
  reach.list_directory_nodes = [this]() { return DirectoryNodes(); };
  reach.list_dht_nodes = [this]() {
    mesh::MeshHost* host = mesh_.Host();
    if (host == nullptr || !host->AmpDht()) {
      return std::vector<mesh::MeshDirectoryNode>{};
    }
    return mesh::MeshDirectoryNodesFromDhtRecords(host->AmpDht()->SnapshotRecords());
  };
  reach.seed_dial_ok = [this]() {
    mesh::MeshHost* host = mesh_.Host();
    if (host == nullptr) {
      return true;
    }
    // Only a seed dial that failed rules the seeds out. A device that never probed (client role — every phone — or a
    // node before its first probe) has not learned they are unreachable.
    const mesh::ReachabilitySignals signals = host->Reachability().Snapshot().signals;
    return signals.seed_dial_ok || signals.seed_dial_error.empty();
  };
  reach.node_reputation = [this]() -> std::shared_ptr<MeshNodeReputation> { return mesh_.NodeReputation(); };
  reach.observe_node = [this](const std::string& peer_id) {
    ObservedNode seen;
    mesh::MeshHost* host = mesh_.Host();
    if (host != nullptr && host->Amp()) {
      // Under the io lock on purpose: rare (once per directory node, on a worker), and capabilities are not in what the
      // lane publishes (#816 step 5).
      pp::amp::IoLaneMutex::SetupScope rare_read;
      if (auto told = host->Amp()->Links().RemoteCapability(peer_id)) {
        seen.told = true;
        seen.amp_wire = told->amp_wire;
        seen.node_version = told->node_version;
        seen.features = told->features;
      }
    }
    seen.answered_other_wire =
        mesh_.Connectivity().ReachFacts(peer_id).last_failure == mesh::PeerReachFailure::VersionMismatch;
    return seen;
  };
  reach.note_lan_peer_id = [this](const std::string& peer_id) { NoteLanMdnsPeerId(peer_id); };
  reach.register_direct_endpoint = [this](const std::string& identity, const std::string& multiaddr) {
    if (MeshDeliveryOrchestrator* messaging = Hub().MeshMessagingOrNull()) {
      messaging->RegisterPeerDirectEndpoint(identity, multiaddr);
    }
  };
  return reach;
}

void SessionMesh::PrefetchPeerReachability(const std::string& identity) {
  ConversationsHub& hub = Hub();
  MeshDeliveryOrchestrator* messaging = hub.MeshMessagingOrNull();
  if (!hub.IsMessagingReady() || identity.empty() || messaging == nullptr) {
    return;
  }
  // Warm Brief route cache for Account→relay: (non-contact call accept / leave).
  DirectoryShadowCache* shadows = session_.Runtimes().directory_shadows.get();
  if (shadows != nullptr && IsAccountIdentityValue(identity)) {
    shadows->EnsureLookup(identity);
  }
  // A017: warm Amp endpoints only — no PeerSessionManager EnsureConnection.
  std::string peer_id;
  if (ProfileData* profile = session_.Profile(); profile != nullptr && profile->contacts) {
    if (auto hit = profile->contacts->FindByIdentity(identity, mesh::ContactIdKind::Account)) {
      if (hit->has_value()) {
        peer_id = PeerIdFromContact(**hit);
      }
    }
    if (peer_id.empty()) {
      if (auto hit = profile->contacts->FindByIdentity(identity, mesh::ContactIdKind::PeerId)) {
        if (hit->has_value()) {
          peer_id = PeerIdFromContact(**hit);
        }
      }
    }
  }
  if (peer_id.empty()) {
    peer_id = identity;
  }
  // Same Amp warm path as open-chat WarmPeerForThread — call invite/accept should share it.
  messaging->WarmPeerByKey(peer_id);
  mesh::MeshHost* host = mesh_.Host();
  if (host != nullptr && host->AmpDht() && hub.IsHelpNetworkEnabled() && hub.MeshSettings().capabilities.dht) {
    host->AmpDht()->FindPeer(peer_id, [this, peer_id](mesh::AmpDhtProtocol::FindPeerRoe result) {
      if (!result) {
        return;
      }
      ApplyDhtFindPeerResult(peer_id, result->record);
    });
  }
}

} // namespace pbr
