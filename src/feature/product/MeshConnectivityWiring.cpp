#include "feature/product/MeshConnectivityWiring.h"

#include "amp/L1/Types.h"

#include "core/people/MeshHopPolicy.h"
#include "core/types/MeshConfig.h"
#include "common/runtime/AppRuntime.h"

#include <algorithm>
#include <memory>
#include <utility>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {
namespace {

std::vector<Contact> ListContacts(ContactsStore* contacts) {
  if (contacts) {
    if (auto listed = contacts->List()) {
      return std::move(*listed);
    }
  }
  return {};
}

std::vector<std::string> PeerIds(const std::vector<mesh::MeshHopCandidate>& hops) {
  std::vector<std::string> out;
  for (const auto& hop : hops) {
    if (!hop.peer_id.empty()) {
      out.push_back(hop.peer_id);
    }
  }
  return out;
}

} // namespace

namespace {

MeshConfig MeshConfigOf(const MeshConnectivityWiringInputs& in) {
  auto cfg = in.mesh_config ? in.mesh_config() : nullptr;
  return cfg ? *cfg : MeshConfig{};
}

/**
 * N032 rules 5–8 on the park / circuit surface: audit the directory nodes' claims against what was seen of them, lead
 * with an anchor every few relays, then demote what this profile distrusts and a second relay of one operator.
 */
std::vector<mesh::MeshHopCandidate> ComposeRendezvousSurface(
    std::vector<mesh::MeshHopCandidate> rendezvous, const MeshConnectivityWiringInputs& in,
    const std::vector<Contact>& contacts, const std::vector<mesh::MeshDirectoryNode>& directory_nodes,
    const MeshConfig& mesh_cfg) {
  const std::shared_ptr<MeshNodeReputation> reputation = in.node_reputation ? in.node_reputation() : nullptr;
  const int64_t now = MeshNodeReputation::NowMs();
  if (reputation) {
    AuditNodeClaims(directory_nodes, in.observe_node, *reputation, pp::adp::kWireVersion, now);
  }
  const RelaySetContext context = MakeRelaySetContext(contacts, directory_nodes, mesh_cfg.bootstrap_peers,
                                                      mesh_cfg.preferred_min_node_version, reputation.get(), now);
  // Anchors first, then the bands: what is distrusted or repeated drops behind every anchor, never between two.
  return ApplyRelaySetRules(AnchorLed(std::move(rendezvous), context), context);
}

/**
 * K015: the last good relays the park may lead with — only those the policy still lists as a park target (a
 * seed or a rendezvous relay, so trusted-only and an unreachable seed probe hold), and none this profile
 * demotes (N032), node or operator: they would otherwise jump ahead of the anchors the surface leads with.
 */
std::vector<std::string> ParkableLastGoodRelays(const MeshConnectivityWiringInputs& in,
                                                const mesh::MeshHopPolicy& policy,
                                                const std::vector<mesh::MeshDirectoryNode>& directory_nodes) {
  std::vector<std::string> last_good = in.last_good_relays ? in.last_good_relays() : std::vector<std::string>{};
  const std::shared_ptr<MeshNodeReputation> reputation = in.node_reputation ? in.node_reputation() : nullptr;
  const int64_t now = MeshNodeReputation::NowMs();
  const auto operator_of = [&directory_nodes](const std::string& peer_id) {
    const auto row = std::find_if(directory_nodes.begin(), directory_nodes.end(),
                                  [&peer_id](const mesh::MeshDirectoryNode& node) { return node.peer_id == peer_id; });
    return row == directory_nodes.end() ? std::string{} : row->account_id;
  };
  std::erase_if(last_good, [&](const std::string& peer_id) {
    const auto hop = std::find_if(policy.candidates.begin(), policy.candidates.end(),
                                  [&peer_id](const mesh::MeshHopCandidate& c) { return c.peer_id == peer_id; });
    const bool parkable =
        hop != policy.candidates.end() && (hop->roles & (mesh::kReachRoleRendezvous | mesh::kReachRoleSeed)) != 0;
    return !parkable || (reputation && reputation->IsDemoted(peer_id, operator_of(peer_id), now));
  });
  return last_good;
}

} // namespace

mesh::MeshConnectivityDeps MakeMeshConnectivityDeps(const MeshConnectivityWiringInputs& in) {
  mesh::MeshConnectivityDeps deps;
  deps.mesh = in.mesh;
  deps.note_lan_peer_id = in.note_lan_peer_id;
  deps.register_direct_endpoint = in.register_direct_endpoint;
  return deps;
}

mesh::MeshHopPolicy ComputeMeshHopPolicy(const MeshConnectivityWiringInputs& in) {
  // The mesh owner's published snapshot (ProductMesh): normalized by the app (its seeds, else the deployment's) and
  // effective on this device.
  const MeshConfig mesh_cfg = MeshConfigOf(in);
  const std::vector<Contact> contacts = ListContacts(in.contacts);
  const auto directory_nodes =
      in.list_directory_nodes ? in.list_directory_nodes() : std::vector<mesh::MeshDirectoryNode>{};
  const auto dht_nodes = in.list_dht_nodes ? in.list_dht_nodes() : std::vector<mesh::MeshDirectoryNode>{};
  const bool include_seeds = !in.seed_dial_ok || in.seed_dial_ok();

  // One list (pp-cpp-mesh docs/PEER_REACH.md § 3.3): the rendezvous surface in its order, then
  // anyone allowed another role only; each candidate carries the roles its sources allow.
  mesh::MeshHopPolicy policy;
  auto grant = [&policy](const mesh::MeshHopCandidate& hop, const uint32_t role) {
    if (hop.peer_id.empty()) {
      return;
    }
    auto it = std::find_if(policy.candidates.begin(), policy.candidates.end(),
                           [&hop](const mesh::MeshHopCandidate& c) { return c.peer_id == hop.peer_id; });
    if (it == policy.candidates.end()) {
      policy.candidates.push_back(hop);
      policy.candidates.back().roles = role;
    } else {
      it->roles |= role;
    }
  };

  std::vector<mesh::MeshHopCandidate> rendezvous =
      BuildCircuitHopList(contacts, directory_nodes, dht_nodes, EffectiveBootstrapPeers(mesh_cfg, directory_nodes),
                          mesh_cfg.prefer_contacts_for_routing, include_seeds);
  rendezvous = KeepCircuitRelays(std::move(rendezvous), directory_nodes, dht_nodes, mesh_cfg.bootstrap_peers);
  // Trusted relays only: the configured org seeds, not the directory's volunteers merged into them.
  // Seeds known unreachable are no park target either: Accept would wait out the park for nothing.
  std::vector<mesh::MeshHopCandidate> seeds = CollectSeedHopCandidates(
      mesh_cfg.trusted_relays_only ? mesh_cfg.bootstrap_peers : EffectiveBootstrapPeers(mesh_cfg, directory_nodes));
  if (!include_seeds) {
    const std::vector<std::string> org = PeerIds(CollectSeedHopCandidates(mesh_cfg.bootstrap_peers));
    std::erase_if(seeds, [&org](const mesh::MeshHopCandidate& hop) {
      return std::find(org.begin(), org.end(), hop.peer_id) != org.end();
    });
  }
  std::vector<mesh::MeshHopCandidate> contact_introducers = CollectContactHopCandidates(contacts);
  if (mesh_cfg.trusted_relays_only) { // privacy T4; an introducer sees both ends' addresses
    const auto trusted = TrustedRelayPeerIds(contacts, mesh_cfg.bootstrap_peers);
    rendezvous = KeepTrustedRelays(std::move(rendezvous), trusted);
    std::erase_if(contact_introducers,
                  [&trusted](const mesh::MeshHopCandidate& hop) { return !trusted.contains(hop.peer_id); });
  }

  rendezvous = ComposeRendezvousSurface(std::move(rendezvous), in, contacts, directory_nodes, mesh_cfg);
  for (const auto& hop : rendezvous) {
    grant(hop, mesh::kReachRoleRendezvous);
  }
  for (const auto& hop : seeds) {
    grant(hop, mesh::kReachRoleSeed);
  }
  for (auto hop : contact_introducers) {
    hop.affinity = mesh::MeshHopAffinity::Contact; // asked before the seeds
    grant(hop, mesh::kReachRoleIntroducer);
  }
  for (const auto& hop : CollectSeedHopCandidates(mesh_cfg.bootstrap_peers)) {
    grant(hop, mesh::kReachRoleIntroducer);
  }
  policy.last_good_relays = ParkableLastGoodRelays(in, policy, directory_nodes);
  return policy;
}

MeshHopPolicyFeed::MeshHopPolicyFeed(mesh::MeshConnectivity& connectivity) : connectivity_(connectivity) {}

MeshHopPolicyFeed::~MeshHopPolicyFeed() {
  Stop();
}

void MeshHopPolicyFeed::Start() {
  PushNow();
  if (!started_.exchange(true)) {
    ArmRefresh();
  }
}

void MeshHopPolicyFeed::Stop() {
  started_.store(false);
  if (refresh_timer_ != 0) {
    AppRuntime::CancelCoordinatorTimer(std::exchange(refresh_timer_, 0));
  }
  lifetime_.InvalidateAndWait();
}

void MeshHopPolicyFeed::PushSoon() {
  // Bound: a push still queued when this goes never touches it. The started check is inside the
  // bound call, so Stop either waits for a push or the push sees it stopped.
  lifetime_.Post([](std::function<void()> task) { AppRuntime::PostWorkerNormal(std::move(task)); },
                 [this]() {
                   if (started_.load()) {
                     PushNow();
                   }
                 });
}

void MeshHopPolicyFeed::SetInputs(MeshConnectivityWiringInputs inputs) {
  std::lock_guard lock(push_mu_);
  inputs_ = std::move(inputs);
}

void MeshHopPolicyFeed::PushNow() {
  std::lock_guard lock(push_mu_);
  connectivity_.SetHopPolicy(ComputeMeshHopPolicy(inputs_));
}

void MeshHopPolicyFeed::ArmRefresh() {
  // The coordinator only dispatches: the push itself runs on a worker.
  refresh_timer_ = AppRuntime::ScheduleCoordinatorRepeating(kRefresh, lifetime_.Bind([this]() { PushSoon(); }));
}

} // namespace pbr
