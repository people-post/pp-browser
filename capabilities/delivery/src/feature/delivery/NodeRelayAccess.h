#pragma once

#include "domain/delivery/AmpRelayTransport.h"
#include "domain/delivery/AmpRelayWatch.h"
#include "domain/delivery/RelayInboxCoordinator.h"
#include "feature/delivery/NodeRelaysWorkflow.h"
#include "feature/delivery/RelayInvites.h"
#include "lib/delivery/OurNodeRelays.h"
#include "lib/delivery/RelayMailboxClient.h"

#include "core/net/internal/RelayRegistrationClient.h"
#include "core/net/RelayRegistrationsWorkflow.h"
#include "mesh/host/MeshPorts.h"

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

/**
 * Our node relays at work (pp-dude node-relay NR4, step 5): the list (OurNodeRelaysStore) and its workflow, and for
 * each relay, while the mesh is attached, its clients over Amp — one AmpRelayTransport on the plain links carrying the
 * mailbox (RelayMailboxClient), our registration (RelayRegistrationClient) and a held watch (AmpRelayWatch).
 *
 * What it hands on: the inboxes messaging polls (after the https relays': never the preferred one), the relays our
 * registrations follow (keyed by NodeRelayKey; no push binding), and the card's `amp_relays` / `owned_relays`. A
 * watch's `mail` asks for a poll (SetOnMail).
 *
 * Threads: Open / Attach / Detach / Rebuild / Close on the owner's (the hub's); Inboxes, Registrations and the card's
 * entries read the clients under a lock; the workflow's calls run on a worker.
 */
class NodeRelayAccess {
public:
  struct Ports {
    /** This device is the account's main device. */
    std::function<bool()> main_device;
    /** Our Account ID ("": none yet). */
    std::function<std::string()> account_id;
    /** The services follow the list (the owner rebuilds the clients, inboxes, registrations and card); a worker. */
    std::function<Roe<void>()> apply;
    /** The card changed: re-issued and announced. */
    std::function<void()> announce;
    /** The page reads the list again. */
    std::function<void()> changed;
  };

  NodeRelayAccess() = default;
  ~NodeRelayAccess();
  NodeRelayAccess(const NodeRelayAccess&) = delete;
  NodeRelayAccess& operator=(const NodeRelayAccess&) = delete;

  /** The profile's list (`<data_dir>/our_node_relays.json`) and its workflow. */
  void Open(const std::string& data_dir, Ports ports);
  /** Signs the mailbox calls and the watch (the profile's identity). */
  void SetSigner(RelayAuthSigner signer);
  /** A watch said mail is waiting (any thread): poll now. */
  void SetOnMail(std::function<void()> on_mail);
  /**
   * The mesh is up: the plain links (not the disclosure-gated ones: a relay's operator sees addresses) and its io. The
   * clients are built for the list now (Rebuild). The links outlive Detach.
   */
  void AttachMesh(mesh::IChatPeerLinks* links, mesh::MeshIoContext io);
  /** The mesh goes: every watch stops and every client goes (before the links do). */
  void DetachMesh();
  /** The clients follow the list (an Add, a Remove, a start). Watches start for the relays we hold a registration at. */
  void Rebuild();
  /** Every watch stops, the workflow closes; the profile closes. */
  void Close();

  /**
   * What invites need of the account (RelayInvites::Ports): our account key's signature, an account's key, the control
   * lane, who may be invited. Set once messaging is up (the hub); none: no invite is given or taken.
   */
  struct InvitePorts {
    ProviderBytesSigner sign;
    std::function<std::optional<std::string>(const std::string& account)> account_key;
    std::function<Roe<void>(const std::string& account, const ThreadMessage& notice)> send;
    std::function<bool(const std::string& account)> invitable;
  };
  void SetInvitePorts(InvitePorts ports);

  NodeRelaysWorkflow* Workflow() { return workflow_.get(); }
  RelayInvites* Invites() { return invites_.get(); }
  OurNodeRelaysStore* Store() { return store_.get(); }
  /** The inboxes to poll, keyed by NodeRelayKey; none while the mesh is detached. */
  std::vector<RelayInbox> Inboxes() const;
  /** The relays our registrations follow, each with what it answered last. */
  std::vector<RelayRegistrationsWorkflow::Relay> Registrations() const;
  /** Keeps what the relay of `key` answered our registration with; a registration held starts its watch. */
  void Record(const std::string& key, const RelayRegistrationRecord& record);
  /** The card's node-relay entries (amp_relays; owned_relays: those naming `account_id` as owner). */
  std::vector<AmpRelay> CardEntries() const;
  std::vector<RelayId> OwnedBy(const std::string& account_id) const;
  /** How contacts deliver to us (our card's `delivery`). */
  DeliveryMode Delivery() const;
  /**
   * A client for sending into `relay` over Amp (node-relay NR006 / NR009): ours, its mailbox client; another's, made on
   * the plain links for the PeerId its hints end in, once its certificate proved it over Amp (FetchAmpRelayIdentity;
   * checked again after kAmpProvenForMs), signed by us with `hooks` (its grant, our key when asked). None: no mesh, no
   * PeerId in its hints, or it does not prove itself now. Blocks (Amp): the background the Amp copies run on.
   */
  std::shared_ptr<IRelayClient> AmpClient(const AmpRelay& relay, const RelaySendHooks& hooks);
  static constexpr int64_t kAmpProvenForMs = 60 * 60 * 1000;
  static constexpr size_t kMaxOtherAmpClients = 16;

private:
  struct Clients {
    std::string key;
    std::shared_ptr<AmpRelayTransport> transport;
    std::shared_ptr<RelayMailboxClient> mailbox;
    std::shared_ptr<RelayRegistrationClient> registration;
    std::shared_ptr<AmpRelayWatch> watch;
  };
  /** Our relay `relay` is told the invite of `invitee` ended: its signed `invite-revoke` (NR008), over Amp. */
  Roe<void> RevokeAtRelay(const OurNodeRelay& relay, const std::string& invitee, bool delete_mail);
  /** The identity check an Add runs: over Amp, on the links attached now. */
  Roe<RelayCertificate> CheckIdentity(const NodeRelayLink& link) const;
  void StartWatchLocked(Clients& clients);

  Ports ports_;
  std::unique_ptr<OurNodeRelaysStore> store_;
  std::unique_ptr<NodeRelaysWorkflow> workflow_;
  std::unique_ptr<RelayInvites> invites_;
  InvitePorts invite_ports_; // guarded by mu_
  mutable std::mutex mu_;
  mesh::IChatPeerLinks* links_ = nullptr; // guarded by mu_
  mesh::MeshIoContext io_;                // guarded by mu_
  RelayAuthSigner signer_;                // guarded by mu_
  std::function<void()> on_mail_;         // guarded by mu_
  std::vector<Clients> clients_;          // guarded by mu_
  /** Another account's Amp relay: proven at `proven_ms` (monotonic) for `peer_id`. */
  struct Other {
    RelayId relay_id;
    std::string peer_id;
    std::shared_ptr<AmpRelayTransport> transport;
    std::shared_ptr<RelayMailboxClient> client;
    int64_t proven_ms = 0;
  };
  std::vector<Other> others_; // guarded by mu_: the newest proven last
};

} // namespace pbr
