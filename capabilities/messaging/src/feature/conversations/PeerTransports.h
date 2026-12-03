#pragma once

#include "domain/attachments/AmpChatBlobTransport.h"
#include "lib/content/CasStore.h"
#include "common/Module.h"
#include "common/thread/IThreadStore.h"
#include "lib/delivery/IPeerSessionStore.h"
#include "core/people/PeerSigningKeyStore.h"
#include "core/people/IdentityStore.h"
#include "mesh/host/MeshPorts.h"

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

class IChatBlobPeerClient;
class IChatBlobPeerService;
class IChatHistoryPeerClient;

/**
 * Messaging's mesh transports for one Amp peer-links instance ([A020] single entry): chat history and chat blobs
 * (thread-scoped; the blobs move later with the conversation layer). They ride the people-facing links delivery's
 * PeerAccess holds (its PeopleLinks: behind the address-disclosure gate), which also carries direct chat, the
 * account-card exchange and the peers' dial endpoints. Attach after PeerAccess attaches, detach before it detaches (the
 * transports' destructors unregister from the links).
 *
 * Attach / Detach / the setters on the stack's thread; the transports themselves are safe to use from any thread while
 * attached.
 */
class PeerTransports : public Module {
public:
  using WorkerPost = std::function<void(std::function<void()>)>;
  using PostAfter = std::function<void(std::chrono::milliseconds, std::function<void()>)>;

  PeerTransports(IThreadStore& store, IdentityStore& identity, IPeerSigningKeyResolver& signing_key_resolver,
                 IPeerSessionStore& psk_store);
  ~PeerTransports() override;
  PeerTransports(const PeerTransports&) = delete;
  PeerTransports& operator=(const PeerTransports&) = delete;

  void SetProfileDataDir(std::string profile_data_dir);
  /** What the blob transport serves from (kept across a re-Attach). */
  void SetContent(std::shared_ptr<CasStore> content);

  /**
   * Build the transports on `people` (PeerAccess::PeopleLinks; idempotent while attached to the same links). Detach
   * before those links go.
   */
  void Attach(mesh::IChatPeerLinks& people, std::function<void()> io_pump = {}, WorkerPost worker_post = {},
              WorkerPost post_io = {}, PostAfter post_after = {});
  void Detach();
  bool Attached() const { return links_ != nullptr; }

  IChatHistoryPeerClient* History() const { return history_.get(); }
  IChatBlobPeerClient* BlobClient() const;
  IChatBlobPeerService* BlobService() const;

private:
  IThreadStore& store_;
  IdentityStore& identity_;
  IPeerSigningKeyResolver& signing_key_resolver_;
  IPeerSessionStore& psk_store_;
  std::string profile_data_dir_;
  std::shared_ptr<CasStore> content_;
  /** The people-facing links the transports ride (PeerAccess's; it outlives them). */
  mesh::IChatPeerLinks* links_ = nullptr;
  std::unique_ptr<IChatHistoryPeerClient> history_;
  std::unique_ptr<AmpChatBlobTransport> blob_;
};

} // namespace pbr
