#include "feature/conversations/PeerTransports.h"

#include "amp/link/NamedTask.h"

#include "lib/delivery/RelayClients.h"
#include "domain/attachments/AmpChatBlobTransport.h"
#include "feature/conversations/AmpChatHistoryTransport.h"
#include "domain/delivery/AmpDirectChatTransport.h"
#include "common/runtime/AppRuntime.h"
#include "common/PbrCompat.h"
#include "lib/delivery/DirectChatTargetFromContact.h"
#include "lib/people/MeshHopPolicy.h"
#include "mesh/reachability/AmpObservedAddrs.h"
#include "mesh/reachability/Reachability.h"

namespace pbr {

namespace {

int64_t SteadyNowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

} // namespace

PeerTransports::PeerTransports(IThreadStore& store, IdentityStore& identity,
                               IPeerSigningKeyResolver& signing_key_resolver, IPeerSessionStore& psk_store)
    : store_(store), identity_(identity), signing_key_resolver_(signing_key_resolver), psk_store_(psk_store) {
  redirectLogger("PeerTransports");
}

PeerTransports::~PeerTransports() {
  Detach();
}

void PeerTransports::SetProfileDataDir(std::string profile_data_dir) {
  profile_data_dir_ = std::move(profile_data_dir);
  if (blob_) {
    blob_->SetProfileDataDir(profile_data_dir_);
  }
}

void PeerTransports::SetContent(std::shared_ptr<CasStore> content) {
  content_ = std::move(content);
  if (blob_) {
    blob_->SetContent(content_);
  }
}

IChatBlobPeerClient* PeerTransports::BlobClient() const {
  return blob_.get();
}

IChatBlobPeerService* PeerTransports::BlobService() const {
  return blob_.get();
}

bool PeerTransports::Attach(mesh::IChatPeerLinks* links, std::function<void()> io_pump, WorkerPost worker_post,
                            WorkerPost post_io, PostAfter post_after) {
  if (!links) {
    log().warning << "Attach: no peer links";
    return false;
  }
  if (links_ == links && direct_chat_ && history_ && blob_) {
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
  mesh::IChatPeerLinks& people = people_links_ ? static_cast<mesh::IChatPeerLinks&>(*people_links_) : *links_;
  if (!worker_post) {
    worker_post = [](std::function<void()> task) { AppRuntime::PostWorkerNormal(std::move(task)); };
  }

  auto blob = std::make_unique<AmpChatBlobTransport>(people, io_pump, store_, identity_, signing_key_resolver_,
                                                     worker_post, post_io, post_after);
  blob->Start();
  if (!profile_data_dir_.empty()) {
    blob->SetProfileDataDir(profile_data_dir_);
  }
  blob->SetContent(content_);
  blob_ = std::move(blob);

  auto history = std::make_unique<AmpChatHistoryTransport>(people, io_pump, store_, identity_, psk_store_,
                                                           signing_key_resolver_, worker_post, post_io, post_after);
  history->Start();
  history_ = std::move(history);

  auto cards = std::make_unique<AmpAccountCardTransport>(people, io_pump, worker_post, post_io, post_after);
  cards->Start();
  account_card_ = std::move(cards);

  auto chat = std::make_unique<AmpDirectChatTransport>(people, io_pump, worker_post, post_io, post_after);
  chat->SetInboundHandler([this](RelayEnvelope envelope, std::string from_peer_id) {
    if (inbound_) {
      inbound_(std::move(envelope), std::move(from_peer_id));
    }
  });
  chat->SetDevicesOf(devices_of_);
  chat->Start();
  direct_chat_ = std::move(chat);
  log().info << "direct chat/history/blob/account-card transport=amp";
  return true;
}

void PeerTransports::Detach() {
  // Destructors call Stop() → RemoveProtocolHandler on the links; Amp must still be alive.
  direct_chat_.reset();
  history_.reset();
  blob_.reset();
  account_card_.reset();
  people_links_.reset(); // after the transports that hold it
  warm_marks_.Reset();
  attached_->store(false, std::memory_order_release); // tasks still queued on the lane touch nothing
  post_io_ = nullptr;
  links_ = nullptr;
}

bool PeerTransports::PostToLinks(const char* name, std::function<void(mesh::IChatPeerLinks& links)> fn) const {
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

void PeerTransports::RegisterEndpoint(const std::string& peer_key, const std::string& multiaddr) {
  const bool is_adp = mesh::IsAdpMultiaddr(multiaddr);
  // B6: never register undialable ADP hosts (0.0.0.0 / :: / link-local) into the dial book.
  if (is_adp && !mesh::IsUsableAdpListen(multiaddr)) {
    return;
  }
  if (links_ && is_adp) {
    (void)links_->RegisterEndpoint(peer_key, multiaddr);
  } else if (links_) {
    if (auto* amp_history = dynamic_cast<AmpChatHistoryTransport*>(history_.get())) {
      amp_history->RegisterPeerEndpoint(peer_key, multiaddr);
    }
  }
}

void PeerTransports::RegisterEndpoints(const std::string& peer_key, const std::vector<std::string>& multiaddrs) {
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

void PeerTransports::RegisterContactEndpoints(const Contact& contact) {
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
      if (auto ma = links_->PreferredMultiaddr(peer_id)) {
        RegisterEndpoint(peer_id, *ma);
        if (target.peer_identity_value != peer_id) {
          RegisterEndpoint(target.peer_identity_value, *ma);
        }
      }
    }
  }
}

void PeerTransports::WarmByKey(const std::string& peer_key) {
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

void PeerTransports::SetClearWarm(PeerWarmMarks::PeerFn clear_warm) {
  clear_warm_ = std::move(clear_warm);
  if (links_) {
    BindWarmMarks();
  }
}

void PeerTransports::BindWarmMarks() {
  mesh::IChatPeerLinks* links = links_;
  warm_marks_.Bind([links](const std::string& peer_key) { links->MarkWarm(peer_key); }, clear_warm_);
}

void PeerTransports::NotePeerActivity(const std::string& peer_key) {
  warm_marks_.Touch(peer_key, SteadyNowMs());
}

void PeerTransports::TickWarmth() {
  warm_marks_.Tick(SteadyNowMs());
}

} // namespace pbr
