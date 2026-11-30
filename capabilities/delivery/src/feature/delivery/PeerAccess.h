#pragma once

#include "domain/delivery/AmpAccountCardTransport.h"
#include "feature/delivery/PeerWarmMarks.h"
#include "common/Module.h"
#include "common/chat/IDirectMessageClient.h"
#include "common/chat/RelayEnvelope.h"
#include "mesh/host/DisclosureGatedPeerLinks.h"
#include "mesh/host/MeshPorts.h"
#include "mesh/types/AddressDisclosure.h"
#include "mesh/types/MeshConfigTypes.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

struct Contact;

/**
 * Reaching peers directly, on the records plane below the products (capability-repos CR029 move 2b, its third cut out
 * of messaging's MeshDeliveryOrchestrator): the mesh's peer links for one Amp instance ([A020] single entry), behind
 * the address-disclosure gate for people-facing traffic (projects/privacy T1); the direct-chat transport and the
 * account-card exchange over them; where peers listen (the dial book: a contact's addresses, the directory's nodes,
 * the bootstrap seeds, a DHT answer, each ranked for this device); and the warm mark on a peer's link while a call or a
 * chat with it is recent (PeerWarmMarks, #577).
 *
 * Which peers' endpoints go to it is the owner's decision, as CR018 splits it with the mesh's owner: the hub chooses
 * (its contacts, the mesh owner's directory nodes and seeds, LAN finds), and messaging decides when chat warms a peer
 * (opening a chat: a thread resolved to its peer key; a thread is not delivery's). Chat history and chat blobs are
 * messaging's (thread-scoped): they ride the people-facing links this holds (PeopleLinks), attached after it and
 * detached before it.
 *
 * What is not delivery's reaches it through Ports its owner sets (the orchestrator, which owns one and delegates to
 * it): where an inbound direct-chat envelope goes (the receive pipeline) and an account's devices from its kept card.
 *
 * Threads: Attach / Detach and the setters on the owner's thread (the hub's, UI); the transports are safe to use from
 * any thread while attached, and the warm marks hold their own lock. The dial book's calls go to the links as they are
 * made (the links take the io lock); warming a link never waits for it (#816): it is a task on the io lane.
 */
class PeerAccess : public Module {
public:
  using WorkerPost = std::function<void(std::function<void()>)>;
  using PostAfter = std::function<void(std::chrono::milliseconds, std::function<void()>)>;

  /** What the owner answers for it. Set once (SetPorts), before Attach; a port not set answers nothing. */
  struct Ports {
    /** A direct-chat envelope from a peer, with the PeerId of the link it came over (a worker thread). */
    std::function<void(RelayEnvelope envelope, std::string from_peer_id)> inbound;
    /** An account's known devices (its kept card), so chat reaches an account over a live link to one of them. */
    std::function<std::vector<std::string>(const std::string& account)> devices_of;
  };

  PeerAccess();
  ~PeerAccess() override;
  PeerAccess(const PeerAccess&) = delete;
  PeerAccess& operator=(const PeerAccess&) = delete;

  void SetPorts(Ports ports) { ports_ = std::move(ports); }
  /** People-facing traffic sees the links through this gate (set before Attach; not owned, outlives this). */
  void SetAddressDisclosure(const mesh::AddressDisclosureGate* gate) { address_disclosure_ = gate; }
  /** How a lapsed warm mark comes off the link (Amp ClearWarm; the chat links port has no such call). */
  void SetClearWarm(PeerWarmMarks::PeerFn clear_warm);

  // --- The links and the transports on them ---------------------------------------------------
  /**
   * The direct-chat and account-card transports on `links` (idempotent while attached to the same links). False: no
   * links. `post_io` is the io lane's (PostToLinks); the others go to the transports.
   */
  bool Attach(mesh::IChatPeerLinks* links, std::function<void()> io_pump = {}, WorkerPost worker_post = {},
              WorkerPost post_io = {}, PostAfter post_after = {});
  /**
   * The transports go (their destructors unregister from the links: the mesh must still be up), then the gated links
   * and the warm marks; a lane task still queued touches nothing. What rides PeopleLinks is detached first.
   */
  void Detach();
  bool Attached() const { return links_ != nullptr; }

  mesh::IChatPeerLinks* Links() const { return links_; }
  /** The links limited to the audience (the plain links without a gate): what people-facing transports ride. */
  mesh::IChatPeerLinks* PeopleLinks() const;
  /**
   * Runs `fn` with the links on the io lane (the Attach's post_io): the caller never waits for the io lock, which the
   * pump holds for a whole turn (#816). False, and nothing posted, without links or a lane (a test without Amp): the
   * caller then does it in place. A task that runs after a Detach does nothing. `name` (a string literal) is what a
   * slow lane turn is logged as (pp-cpp-amp's NamedTask).
   */
  bool PostToLinks(const char* name, std::function<void(mesh::IChatPeerLinks& links)> fn) const;
  /** `/pp/chat/…` over the gated links (null while detached). */
  IDirectMessageClient* DirectChat() const { return direct_chat_.get(); }
  /** `/pp/account-card/1.0.0` (null while detached). */
  AmpAccountCardTransport* AccountCards() const { return account_card_.get(); }
  /** The direct-chat transport is attached and reaches `peer_key` now. */
  bool Reaches(const std::string& peer_key) const;
  /** A link to `peer_id` is up (a device's copy goes over it, M022). */
  bool LinkedTo(const std::string& peer_id) const;

  // --- Where peers listen (the dial book) ------------------------------------------------------
  void RegisterEndpoint(const std::string& peer_key, const std::string& multiaddr);
  /** A best-first candidate list (RankAmpDialMultiaddrs order); undialable ADP hosts are dropped. */
  void RegisterEndpoints(const std::string& peer_key, const std::vector<std::string>& multiaddrs);
  /** `multiaddrs` in any order, ranked for this device first (a DHT answer). */
  void RegisterRankedEndpoints(const std::string& peer_key, const std::vector<std::string>& multiaddrs);
  /** Everything a contact says about where it listens, ranked for this device. */
  void RegisterContactEndpoints(const Contact& contact);
  /** The directory's nodes, each by its PeerId with its addresses ranked for this device; one with neither is skipped. */
  void RegisterNodeEndpoints(const std::vector<mesh::MeshDirectoryNode>& nodes);
  /** Bootstrap seeds' multiaddrs, each under the PeerId it names (one naming none is skipped). */
  void RegisterBootstrapPeers(const std::vector<std::string>& multiaddrs);

  // --- Warm links ----------------------------------------------------------------------------
  /**
   * Warm the association with a peer (a call prefetch shares this with chat): its link keeps the warm cadence for
   * kRecentPeerWarmMs after the last call or message with it (PeerWarmMarks). On the io lane.
   */
  void WarmByKey(const std::string& peer_key);
  /** A message to or from `peer_key` (a device, or the thread's peer): a warm peer stays warm. */
  void NotePeerActivity(const std::string& peer_key);
  /** Clear the warm marks whose spell ran out (the hub's 1 s tick). */
  void TickWarmth();

private:
  void BindWarmMarks();

  Ports ports_;
  const mesh::AddressDisclosureGate* address_disclosure_ = nullptr;
  mesh::IChatPeerLinks* links_ = nullptr;
  /** `links_` limited to the audience, for the people-facing transports (outlives them). */
  std::unique_ptr<mesh::DisclosureGatedPeerLinks> people_links_;
  std::unique_ptr<AmpAccountCardTransport> account_card_;
  std::unique_ptr<IDirectMessageClient> direct_chat_;
  PeerWarmMarks::PeerFn clear_warm_;
  PeerWarmMarks warm_marks_;
  /** Attach's post_io (empty: none) and the token its posted tasks check (false from Detach on). */
  WorkerPost post_io_;
  std::shared_ptr<std::atomic<bool>> attached_ = std::make_shared<std::atomic<bool>>(false);
};

} // namespace pbr
