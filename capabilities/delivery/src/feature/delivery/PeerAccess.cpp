#include "feature/delivery/PeerAccess.h"

#include "amp/link/NamedTask.h"

#include "domain/delivery/AmpDirectChatTransport.h"
#include "lib/delivery/DirectChatTargetFromContact.h"
#include "core/people/ContactTypes.h"
#include "core/people/MeshHopPolicy.h"
#include "core/types/MultiaddrPeerId.h"
#include "common/runtime/AppRuntime.h"
#include "mesh/reachability/AmpObservedAddrs.h"
#include "mesh/reachability/Reachability.h"

#include <utility>

namespace pbr {

namespace {

int64_t SteadyNowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

} // namespace

PeerAccess::PeerAccess() {
  redirectLogger("PeerAccess");
}

PeerAccess::~PeerAccess() {
  Detach();
}

mesh::IChatPeerLinks* PeerAccess::PeopleLinks() const {
  if (people_links_) {
    return people_links_.get();
  }
  return links_;
}

bool PeerAccess::Attach(mesh::IChatPeerLinks* links, std::function<void()> io_pump, WorkerPost worker_post,
                        WorkerPost post_io, PostAfter post_after) {
  if (!links) {
    log().warning << "Attach: no peer links";
    return false;
  }
  if (links_ == links && direct_chat_ && account_card_) {
    return true; // already attached to these links
  }
  Detach();
  links_ = links;
  post_io_ = post_io;
  attached_ = std::make_shared<std::atomic<bool>>(true);
  BindWarmMarks();
  if (address_disclosure_) {
    people_links_ = std::make_unique<mesh::DisclosureGatedPeerLinks>(*links_, *address_disclosure_);
  }
  mesh::IChatPeerLinks& people = *PeopleLinks();
  if (!worker_post) {
    worker_post = [](std::function<void()> task) { AppRuntime::PostWorkerNormal(std::move(task)); };
  }

  auto cards = std::make_unique<AmpAccountCardTransport>(people, io_pump, worker_post, post_io, post_after);
  cards->Start();
  account_card_ = std::move(cards);

  auto chat = std::make_unique<AmpDirectChatTransport>(people, io_pump, worker_post, post_io, post_after);
  chat->SetInboundHandler([this](RelayEnvelope envelope, std::string from_peer_id) {
    if (ports_.inbound) {
      ports_.inbound(std::move(envelope), std::move(from_peer_id));
    }
  });
  chat->SetDevicesOf(ports_.devices_of);
  chat->Start();
  direct_chat_ = std::move(chat);
  return true;
}

void PeerAccess::Detach() {
  // Destructors call Stop() → RemoveProtocolHandler on the links; Amp must still be alive.
  direct_chat_.reset();
  account_card_.reset();
  people_links_.reset(); // after the transports that hold it
  warm_marks_.Reset();
  attached_->store(false, std::memory_order_release); // tasks still queued on the lane touch nothing
  post_io_ = nullptr;
  links_ = nullptr;
}

bool PeerAccess::PostToLinks(const char* name, std::function<void(mesh::IChatPeerLinks& links)> fn) const {
  if (!links_ || !post_io_ || !fn) {
    return false;
  }
  // Named: a slow turn names it in the log rather than this lambda's type.
  post_io_(pp::amp::Named(name, [links = links_, attached = attached_, fn = std::move(fn)]() {
    if (attached->load(std::memory_order_acquire)) {
      fn(*links);
    }
  }));
  return true;
}

bool PeerAccess::Reaches(const std::string& peer_key) const {
  IDirectMessageClient* chat = direct_chat_.get();
  return chat && chat->IsPeerReachable(peer_key);
}

bool PeerAccess::LinkedTo(const std::string& peer_id) const {
  IDirectMessageClient* chat = direct_chat_.get();
  return chat && chat->IsPeerConnected(peer_id);
}

void PeerAccess::RegisterEndpoint(const std::string& peer_key, const std::string& multiaddr) {
  const bool is_adp = mesh::IsAdpMultiaddr(multiaddr);
  // B6: never register undialable ADP hosts (0.0.0.0 / :: / link-local) into the dial book.
  if (is_adp && !mesh::IsUsableAdpListen(multiaddr)) {
    return;
  }
  if (links_ && is_adp) {
    (void)links_->RegisterEndpoint(peer_key, multiaddr);
  } else if (links_) {
    // Another kind of address goes in through the people-facing links (where chat history booked it).
    (void)PeopleLinks()->RegisterEndpoint(peer_key, multiaddr);
  }
}

void PeerAccess::RegisterEndpoints(const std::string& peer_key, const std::vector<std::string>& multiaddrs) {
  if (peer_key.empty() || multiaddrs.empty()) {
    return;
  }
  std::vector<std::string> usable;
  usable.reserve(multiaddrs.size());
  bool any_non_adp = false;
  for (const std::string& ma : multiaddrs) {
    if (ma.empty()) {
      continue;
    }
    if (mesh::IsAdpMultiaddr(ma)) {
      if (!mesh::IsUsableAdpListen(ma)) {
        continue;
      }
      usable.push_back(ma);
    } else {
      any_non_adp = true;
      usable.push_back(ma);
    }
  }
  if (usable.empty()) {
    return;
  }
  if (links_ && !any_non_adp) {
    // B28: atomic best-first candidate list (callers pass RankAmpDialMultiaddrs order).
    (void)links_->RegisterEndpoints(peer_key, usable);
    return;
  }
  // Non-ADP / history path: last RegisterEndpoint wins Preferred — register worst→best.
  for (auto it = usable.rbegin(); it != usable.rend(); ++it) {
    RegisterEndpoint(peer_key, *it);
  }
}

void PeerAccess::RegisterRankedEndpoints(const std::string& peer_key, const std::vector<std::string>& multiaddrs) {
  RegisterEndpoints(peer_key, mesh::RankAmpDialMultiaddrs(multiaddrs, mesh::CollectAmpDialLocalContext()));
}

void PeerAccess::RegisterContactEndpoints(const Contact& contact) {
  const DirectChatTarget target = DirectChatTargetFromContact(contact, ThreadChannel::E2ePublic);
  if (target.peer_identity_value.empty()) {
    return;
  }
  const mesh::AmpDialLocalContext local_ctx = mesh::CollectAmpDialLocalContext();
  if (!contact.remote.endpoints.empty()) {
    for (const mesh::DirectoryEndpoint& endpoint : contact.remote.endpoints) {
      const auto ranked = mesh::RankAmpDialMultiaddrs(endpoint.multiaddrs, local_ctx);
      RegisterEndpoints(endpoint.peer_id, ranked);
      RegisterEndpoints(target.peer_identity_value, ranked);
    }
  } else if (!contact.multiaddrs.empty()) {
    RegisterEndpoints(target.peer_identity_value, mesh::RankAmpDialMultiaddrs(contact.multiaddrs, local_ctx));
  }
  for (const std::string& peer_id : PeerIdsFromContact(contact)) {
    if (links_) {
      // Published: a contact's registration runs from the UI thread too, never waiting for the lane's turn (#816).
      if (auto ma = links_->PublishedPreferredMultiaddr(peer_id)) {
        RegisterEndpoint(peer_id, *ma);
        if (target.peer_identity_value != peer_id) {
          RegisterEndpoint(target.peer_identity_value, *ma);
        }
      }
    }
  }
}

void PeerAccess::RegisterNodeEndpoints(const std::vector<mesh::MeshDirectoryNode>& nodes) {
  const mesh::AmpDialLocalContext local_ctx = mesh::CollectAmpDialLocalContext();
  for (const mesh::MeshDirectoryNode& node : nodes) {
    if (node.peer_id.empty() || node.multiaddrs.empty()) {
      continue;
    }
    RegisterEndpoints(node.peer_id, mesh::RankAmpDialMultiaddrs(node.multiaddrs, local_ctx));
  }
}

void PeerAccess::RegisterBootstrapPeers(const std::vector<std::string>& multiaddrs) {
  for (const std::string& ma : multiaddrs) {
    const std::string peer_id = PeerIdFromMultiaddr(ma);
    if (peer_id.empty() || ma.empty()) {
      continue;
    }
    RegisterEndpoint(peer_id, ma);
  }
}

void PeerAccess::WarmByKey(const std::string& peer_key) {
  if (!links_ || peer_key.empty()) {
    return;
  }
  warm_marks_.Warm(peer_key, SteadyNowMs());
  // On the lane: opening a chat (or a call prefetch) runs on the UI thread, which must not wait for the io lock (#816).
  const auto warm = [peer_key](mesh::IChatPeerLinks& links) {
    if (links.GetLinkSnapshot(peer_key).has_endpoint) {
      links.EnsureAssociation(peer_key, [](mesh::IChatPeerLinks::LinkRoe) {});
    }
  };
  if (!PostToLinks("warm a peer link", warm)) {
    warm(*links_);
  }
}

void PeerAccess::SetClearWarm(PeerWarmMarks::PeerFn clear_warm) {
  clear_warm_ = std::move(clear_warm);
  if (links_) {
    BindWarmMarks();
  }
}

void PeerAccess::BindWarmMarks() {
  mesh::IChatPeerLinks* links = links_;
  warm_marks_.Bind([links](const std::string& peer_key) { links->MarkWarm(peer_key); }, clear_warm_);
}

void PeerAccess::NotePeerActivity(const std::string& peer_key) {
  warm_marks_.Touch(peer_key, SteadyNowMs());
}

void PeerAccess::TickWarmth() {
  warm_marks_.Tick(SteadyNowMs());
}

} // namespace pbr
