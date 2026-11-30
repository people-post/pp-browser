#include "feature/conversations/PeerTransports.h"

#include "domain/attachments/AmpChatBlobTransport.h"
#include "feature/conversations/AmpChatHistoryTransport.h"
#include "common/runtime/AppRuntime.h"
#include "common/PbrCompat.h"

namespace pbr {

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

void PeerTransports::Attach(mesh::IChatPeerLinks& people, std::function<void()> io_pump, WorkerPost worker_post,
                            WorkerPost post_io, PostAfter post_after) {
  if (links_ == &people && history_ && blob_) {
    return; // already attached to these links
  }
  Detach();
  links_ = &people;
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
  // Delivery's PeerAccess attached direct chat and the account cards on these links just before.
  log().info << "direct chat/history/blob/account-card transport=amp";
}

void PeerTransports::Detach() {
  // Destructors call Stop() → RemoveProtocolHandler on the links; Amp must still be alive.
  history_.reset();
  blob_.reset();
  links_ = nullptr;
}

} // namespace pbr
