#include "feature/delivery/NodeRelayAccess.h"

#include "lib/delivery/AmpRelayIdentity.h"

#include "core/error/AppError.h"
#include "core/net/RelayAudience.h"
#include "core/net/RegistrationSignPayload.h"

#include "common/Logger.h"
#include "common/Utilities.h"

#include <utility>

namespace pbr {

namespace {

/**
 * A node relay's audience: the PeerId it was added at. Amp authenticates the PeerId it dials, and the relay's
 * certificate certified that PeerId when it was added (NodeRelaysWorkflow); a refusal is logged.
 */
class NodeRelayAudience : public IRelayAudience {
public:
  explicit NodeRelayAudience(std::string peer_id) : peer_id_(std::move(peer_id)) {}
  Roe<std::string> PeerId() override { return peer_id_; }
  void Refused(const std::string& code) override {
    logging::getLogger("NodeRelays").warning << "node relay " << peer_id_ << " refused: " << code;
  }

private:
  std::string peer_id_;
};

/**
 * A relay of another account's that admits us by its owner's invite: our registration (`register`) carries the invite
 * we hold to it now (the newest; NR008), every other call goes as it is.
 */
class InviteCarryingTransport : public IRelayTransport {
public:
  InviteCarryingTransport(std::shared_ptr<IRelayTransport> inner, std::function<std::optional<Object>()> invite)
      : inner_(std::move(inner)), invite_(std::move(invite)) {}
  Roe<RelayAnswer> Call(const std::string_view op, const Object& body) override {
    if (op == relay_op::kRegister) {
      if (auto invite = invite_ ? invite_() : std::nullopt) {
        Object with = body;
        with.set("invite", *invite);
        return inner_->Call(op, with);
      }
    }
    return inner_->Call(op, body);
  }

private:
  std::shared_ptr<IRelayTransport> inner_;
  std::function<std::optional<Object>()> invite_;
};

} // namespace

NodeRelayAccess::~NodeRelayAccess() {
  Close();
}

void NodeRelayAccess::Open(const std::string& data_dir, Ports ports) {
  Close(); // a profile reset
  ports_ = std::move(ports);
  store_ = std::make_unique<OurNodeRelaysStore>(data_dir);
  store_->Load();
  NodeRelaysWorkflow::Ports workflow;
  workflow.main_device = ports_.main_device;
  workflow.account_id = ports_.account_id;
  workflow.identity = [this](const NodeRelayLink& link) { return CheckIdentity(link); };
  workflow.apply = [this]() -> Roe<void> {
    if (ports_.apply) {
      if (auto applied = ports_.apply(); !applied) {
        return applied;
      }
    }
    if (ports_.announce) {
      ports_.announce(); // the card's amp_relays changed
    }
    return {};
  };
  workflow.changed = ports_.changed;
  workflow_ = std::make_unique<NodeRelaysWorkflow>(*store_, std::move(workflow));
  RelayInvites::Ports invites;
  invites.account_id = ports_.account_id;
  invites.sign = [this](const ByteVector& bytes) -> Roe<std::string> {
    ProviderBytesSigner sign;
    {
      std::lock_guard lock(mu_);
      sign = invite_ports_.sign;
    }
    return sign ? sign(bytes) : Roe<std::string>(Error("relay invite: messaging is not up"));
  };
  invites.account_key = [this](const std::string& account) -> std::optional<std::string> {
    std::lock_guard lock(mu_);
    return invite_ports_.account_key ? invite_ports_.account_key(account) : std::nullopt;
  };
  invites.send = [this](const std::string& account, const ThreadMessage& notice) -> Roe<void> {
    std::function<Roe<void>(const std::string&, const ThreadMessage&)> send;
    {
      std::lock_guard lock(mu_);
      send = invite_ports_.send;
    }
    return send ? send(account, notice) : Roe<void>(Error("relay invite: messaging is not up"));
  };
  invites.invitable = [this](const std::string& account) {
    std::lock_guard lock(mu_);
    return invite_ports_.invitable && invite_ports_.invitable(account);
  };
  invites.revoke_at_relay = [this](const OurNodeRelay& relay, const std::string& invitee, const bool delete_mail) {
    return RevokeAtRelay(relay, invitee, delete_mail);
  };
  invites.drop_relay = [this](const RelayId& relay_id) {
    if (workflow_) {
      (void)workflow_->Remove(relay_id); // the invite that admitted us ended: the relay goes, the card follows
    }
  };
  invites.changed = ports_.changed;
  invites_ = std::make_unique<RelayInvites>(*store_, std::move(invites));
}

void NodeRelayAccess::SetInvitePorts(InvitePorts ports) {
  std::lock_guard lock(mu_);
  invite_ports_ = std::move(ports);
}

Roe<void> NodeRelayAccess::RevokeAtRelay(const OurNodeRelay& relay, const std::string& invitee,
                                         const bool delete_mail) {
  const std::string key = NodeRelayKey(relay.relay_id);
  std::shared_ptr<AmpRelayTransport> transport;
  RelayAuthSigner signer;
  {
    std::lock_guard lock(mu_);
    for (const Clients& clients : clients_) {
      if (clients.key == key) {
        transport = clients.transport;
      }
    }
    signer = signer_;
  }
  const std::string account = ports_.account_id ? ports_.account_id() : std::string();
  if (!transport || account.empty()) {
    return AppError::Network(Err::Network::Unreachable, "our relay is not reached now");
  }
  NodeRelayAudience audience(relay.peer_id);
  const int64_t timestamp = util::NowUnixMs();
  auto signed_call =
      SignRelayCommand(&audience, signer, timestamp, [&](const std::string& peer, const pp::ExtArea& ext) {
        return BuildRelayInviteRevokeSignBytes(peer, account, invitee, delete_mail, timestamp, ext);
      });
  if (!signed_call) {
    return signed_call.error();
  }
  Object body;
  body.set("account_id", account);
  body.set("invitee_account_id", invitee);
  body.set("delete_mail", static_cast<int64_t>(delete_mail ? 1 : 0));
  PutSignedRelayCommand(body, *signed_call);
  auto answer = transport->Call("invite-revoke", body);
  if (!answer) {
    return answer.error();
  }
  if (answer->status < 200 || answer->status >= 300) {
    return Error("invite-revoke refused: " + std::to_string(answer->status) + " " + RelayRefusalCode(answer->body));
  }
  return {};
}

void NodeRelayAccess::SetSigner(RelayAuthSigner signer) {
  std::lock_guard lock(mu_);
  signer_ = std::move(signer);
  for (Clients& clients : clients_) {
    clients.mailbox->SetAuthSigner(signer_);
  }
}

void NodeRelayAccess::SetOnMail(std::function<void()> on_mail) {
  std::lock_guard lock(mu_);
  on_mail_ = std::move(on_mail);
}

void NodeRelayAccess::AttachMesh(mesh::IChatPeerLinks* links, mesh::MeshIoContext io) {
  {
    std::lock_guard lock(mu_);
    links_ = links;
    io_ = std::move(io);
  }
  Rebuild();
}

void NodeRelayAccess::DetachMesh() {
  std::vector<Clients> going;
  {
    std::lock_guard lock(mu_);
    links_ = nullptr;
    io_ = {};
    going = std::move(clients_);
    clients_.clear();
  }
  for (Clients& clients : going) {
    if (clients.watch) {
      clients.watch->Stop();
    }
    clients.transport->Detach(); // a poll or registration still holding the clients reaches no link
  }
  std::vector<Other> others;
  {
    std::lock_guard lock(mu_);
    others = std::move(others_);
    others_.clear();
  }
  for (Other& other : others) {
    other.transport->Detach(); // a copy still holding it reaches no link either
  }
}

void NodeRelayAccess::Rebuild() {
  const OurNodeRelaysList list = store_ ? store_->List() : OurNodeRelaysList{};
  std::vector<Clients> going;
  {
    std::lock_guard lock(mu_);
    std::vector<Clients> next;
    for (const OurNodeRelay& relay : list.relays) {
      const std::string key = NodeRelayKey(relay.relay_id);
      // A relay listed before keeps its clients (and its watch): a poll or a registration in flight holds them.
      auto kept = std::find_if(clients_.begin(), clients_.end(), [&key](const Clients& c) { return c.key == key; });
      if (kept != clients_.end()) {
        next.push_back(std::move(*kept));
        clients_.erase(kept);
        continue;
      }
      if (links_ == nullptr) {
        continue; // no mesh: no client
      }
      Clients clients{.key = key};
      clients.transport = std::make_shared<AmpRelayTransport>(*links_, relay.peer_id, relay.addrs, io_.io_pump,
                                                              io_.post_io, io_.post_after);
      const auto audience = std::make_shared<NodeRelayAudience>(relay.peer_id);
      clients.mailbox = std::make_shared<RelayMailboxClient>(clients.transport);
      clients.mailbox->SetAuthSigner(signer_);
      clients.mailbox->SetAudience(audience);
      std::shared_ptr<IRelayTransport> registering = clients.transport;
      const std::string ours = ports_.account_id ? ports_.account_id() : std::string();
      if (relay.owner != ours) {
        // Another account's relay: we are admitted by its owner's invite, the newest we hold (NR008).
        registering = std::make_shared<InviteCarryingTransport>(
            clients.transport, [store = store_.get(), relay_id = relay.relay_id]() -> std::optional<Object> {
              const OurNodeRelaysList now = store->List();
              const ReceivedInvite* invite = now.InviteTo(relay_id);
              return invite ? std::optional<Object>(RelayInviteToJson(invite->invite)) : std::nullopt;
            });
      }
      clients.registration = std::make_shared<RelayRegistrationClient>(registering);
      clients.registration->SetAudience(audience);
      clients.registration->SetTakesBriefLlmKey(false); // the Brief LLM token is the org relay's (MR006)
      if (relay.registration.state == RelayRegistrationRecord::State::Registered) {
        StartWatchLocked(clients);
      }
      next.push_back(std::move(clients));
    }
    going = std::move(clients_); // the relays no longer listed
    clients_ = std::move(next);
  }
  for (Clients& clients : going) {
    if (clients.watch) {
      clients.watch->Stop();
    }
  }
}

void NodeRelayAccess::StartWatchLocked(Clients& clients) {
  if (clients.watch || links_ == nullptr || !io_.post_after) {
    return;
  }
  AmpRelayWatch::Options options;
  options.links = links_;
  const OurNodeRelaysList list = store_->List();
  const OurNodeRelay* relay = list.FindKey(clients.key);
  if (relay == nullptr) {
    return;
  }
  options.relay_peer_id = relay->peer_id;
  options.hints = relay->addrs;
  options.signed_body = [mailbox = clients.mailbox, account = ports_.account_id]() -> Roe<Object> {
    const std::string account_id = account ? account() : std::string();
    if (account_id.empty()) {
      return Error("no account to watch for");
    }
    return mailbox->SignedPollInboxBody(account_id, "");
  };
  options.on_mail = [this]() {
    std::function<void()> on_mail;
    {
      std::lock_guard lock(mu_);
      on_mail = on_mail_;
    }
    if (on_mail) {
      on_mail();
    }
  };
  options.on_refused = [key = clients.key](const RelayAnswer& answer) {
    logging::getLogger("NodeRelays").warning << "watch on " << key << " refused: " << answer.status;
  };
  options.post_worker = io_.post_worker;
  options.post_after = io_.post_after;
  options.now_ms = [] { return util::MonotonicNowMs(); };
  clients.watch = std::make_shared<AmpRelayWatch>(std::move(options));
  clients.watch->Start();
}

void NodeRelayAccess::Close() {
  DetachMesh();
  if (workflow_) {
    workflow_->Close();
  }
}

Roe<RelayCertificate> NodeRelayAccess::CheckIdentity(const NodeRelayLink& link) const {
  std::shared_ptr<AmpRelayTransport> transport;
  {
    std::lock_guard lock(mu_);
    if (links_ == nullptr) {
      return AppError::Network(Err::Network::Unreachable, "the mesh is not up: no relay can be reached over Amp");
    }
    transport = std::make_shared<AmpRelayTransport>(*links_, link.peer_id, link.addrs, io_.io_pump, io_.post_io,
                                                    io_.post_after);
  }
  return FetchAmpRelayIdentity(*transport, link.peer_id, link.relay_id, util::NowUnixMs());
}

std::shared_ptr<IRelayClient> NodeRelayAccess::AmpClient(const AmpRelay& relay, const RelaySendHooks& hooks) {
  const std::string key = NodeRelayKey(relay.relay_id);
  std::shared_ptr<AmpRelayTransport> transport;
  std::string peer_id;
  RelayAuthSigner signer;
  {
    std::lock_guard lock(mu_);
    for (const Clients& ours : clients_) {
      if (ours.key == key) {
        return ours.mailbox; // ours: registered there already
      }
    }
    const int64_t now = util::MonotonicNowMs();
    for (const Other& other : others_) {
      if (other.relay_id == relay.relay_id && now - other.proven_ms < kAmpProvenForMs) {
        other.client->SetSendHooks(hooks);
        return other.client;
      }
    }
    if (links_ == nullptr) {
      return nullptr;
    }
    // Its PeerId: what its first hint names after /p2p/ (the card's hints always end so: RelayDialHints).
    for (const std::string& hint : relay.hints) {
      if (const size_t at = hint.rfind("/p2p/"); at != std::string::npos && at + 5 < hint.size()) {
        peer_id = hint.substr(at + 5);
        break;
      }
    }
    if (peer_id.empty()) {
      return nullptr;
    }
    transport =
        std::make_shared<AmpRelayTransport>(*links_, peer_id, relay.hints, io_.io_pump, io_.post_io, io_.post_after);
    signer = signer_;
  }
  auto proven = FetchAmpRelayIdentity(*transport, peer_id, relay.relay_id, util::NowUnixMs());
  if (!proven) {
    logging::getLogger("NodeRelays").info << "Amp relay " << relay.relay_id.ToString()
                                          << " not proven: " << proven.error().message;
    return nullptr;
  }
  auto client = std::make_shared<RelayMailboxClient>(transport);
  client->SetAuthSigner(signer);
  client->SetAudience(std::make_shared<NodeRelayAudience>(peer_id));
  client->SetSendHooks(hooks);
  std::lock_guard lock(mu_);
  std::erase_if(others_, [&relay](const Other& other) { return other.relay_id == relay.relay_id; });
  if (others_.size() >= kMaxOtherAmpClients) {
    others_.erase(others_.begin()); // the longest proven goes
  }
  others_.push_back(Other{.relay_id = relay.relay_id,
                          .peer_id = peer_id,
                          .transport = transport,
                          .client = client,
                          .proven_ms = util::MonotonicNowMs()});
  return client;
}

std::vector<RelayInbox> NodeRelayAccess::Inboxes() const {
  std::lock_guard lock(mu_);
  std::vector<RelayInbox> inboxes;
  for (const Clients& clients : clients_) {
    inboxes.push_back(RelayInbox{.origin = clients.key, .client = clients.mailbox});
  }
  return inboxes;
}

std::vector<RelayRegistrationsWorkflow::Relay> NodeRelayAccess::Registrations() const {
  const OurNodeRelaysList list = store_ ? store_->List() : OurNodeRelaysList{};
  std::lock_guard lock(mu_);
  std::vector<RelayRegistrationsWorkflow::Relay> relays;
  for (const Clients& clients : clients_) {
    const OurNodeRelay* relay = list.FindKey(clients.key);
    relays.push_back({.origin = clients.key,
                      .client = clients.registration,
                      .last = relay ? relay->registration : RelayRegistrationRecord{}});
  }
  return relays;
}

void NodeRelayAccess::Record(const std::string& key, const RelayRegistrationRecord& record) {
  if (!store_) {
    return;
  }
  store_->Record(key, record);
  if (record.state == RelayRegistrationRecord::State::Registered) {
    std::lock_guard lock(mu_);
    for (Clients& clients : clients_) {
      if (clients.key == key) {
        StartWatchLocked(clients); // registered now: mail can be waited for
      }
    }
  }
}

std::vector<AmpRelay> NodeRelayAccess::CardEntries() const {
  return store_ ? store_->List().CardEntries() : std::vector<AmpRelay>{};
}

DeliveryMode NodeRelayAccess::Delivery() const {
  return store_ ? store_->List().delivery : DeliveryMode::First;
}

std::vector<RelayId> NodeRelayAccess::OwnedBy(const std::string& account_id) const {
  return store_ ? store_->List().OwnedBy(account_id) : std::vector<RelayId>{};
}

} // namespace pbr
