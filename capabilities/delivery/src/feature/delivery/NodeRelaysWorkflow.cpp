#include "feature/delivery/NodeRelaysWorkflow.h"

#include "core/error/AppError.h"
#include "core/net/certificate/RelayOwnership.h"

#include "common/Logger.h"

#include <algorithm>
#include <utility>

namespace pbr {

namespace {

const char* IdentityErrorCode(const Error& error) {
  if (AppError::IsNewerFormat(error)) {
    return NodeRelaysWorkflow::kUpgrade;
  }
  if (AppError::CategoryOf(error) == ErrorCategory::Network &&
      (error.code == static_cast<int32_t>(Err::Network::Unreachable) ||
       error.code == static_cast<int32_t>(Err::Network::Timeout))) {
    return NodeRelaysWorkflow::kUnreachable;
  }
  return NodeRelaysWorkflow::kIdentityUnavailable;
}

} // namespace

NodeRelaysWorkflow::NodeRelaysWorkflow(OurNodeRelaysStore& store, Ports ports)
    : store_(store), ports_(std::move(ports)) {}

Roe<void> NodeRelaysWorkflow::Add(const std::string& text) {
  std::lock_guard change(change_mutex_);
  if (closed_.load()) {
    return Error(kClosed);
  }
  if (ports_.main_device && !ports_.main_device()) {
    return Error(RelayListProblemCode(RelayListProblem::NotMainDevice));
  }
  auto link = FindRelayLink(text);
  if (!link) {
    return Error(kLinkUnreadable);
  }
  // The list's own refusals first: no relay is asked to prove itself for a change that cannot be made.
  if (auto trial =
          WithNodeRelayAdded(store_.List(), OurNodeRelay{.relay_id = link->relay_id, .peer_id = link->peer_id});
      !trial) {
    return trial.error();
  }
  if (!ports_.identity) {
    return Error(kUnreachable);
  }
  auto certificate = ports_.identity(*link);
  if (!certificate) {
    logging::getLogger("NodeRelays").info << "node relay " << link->relay_id.ToString()
                                          << " not added: " << certificate.error().message;
    return Error(IdentityErrorCode(certificate.error()));
  }
  const std::string account = ports_.account_id ? ports_.account_id() : std::string();
  const std::string owner = RelayCertificateOwner(*certificate).value_or("");
  // Ours, or another account's that invited us: its owner is the invite's provider (NR008).
  const OurNodeRelaysList kept = store_.List(); // held: InviteTo points into it
  const ReceivedInvite* invite = kept.InviteTo(certificate->relay_id);
  const bool invited = invite != nullptr && !owner.empty() && invite->invite.provider == owner;
  if (account.empty() || (owner != account && !invited)) {
    return Error(kNotOurs);
  }
  auto next = WithNodeRelayAdded(store_.List(), OurNodeRelay{.relay_id = certificate->relay_id,
                                                             .peer_id = link->peer_id,
                                                             .addrs = link->addrs,
                                                             .owner = owner,
                                                             .certificate_b64 = certificate->ToBase64()});
  if (!next) {
    return next.error();
  }
  return Commit(*next);
}

Roe<void> NodeRelaysWorkflow::AcceptInvite(const RelayId& relay_id) {
  const OurNodeRelaysList list = store_.List();
  const ReceivedInvite* invite = list.InviteTo(relay_id);
  if (invite == nullptr) {
    return Error(kNoInvite);
  }
  auto link = EncodeRelayLink(invite->link);
  if (!link) {
    return Error(kLinkUnreadable);
  }
  return Add(*link); // checked over Amp as any relay; its owner's invite admits it
}

Roe<void> NodeRelaysWorkflow::Remove(const RelayId& relay_id) {
  std::lock_guard change(change_mutex_);
  if (closed_.load()) {
    return Error(kClosed);
  }
  if (ports_.main_device && !ports_.main_device()) {
    return Error(RelayListProblemCode(RelayListProblem::NotMainDevice));
  }
  const OurNodeRelaysList list = store_.List();
  auto next = WithNodeRelayRemoved(list, relay_id);
  if (!next) {
    return next.error();
  }
  if (const OurNodeRelay* relay = list.Find(relay_id); relay && ports_.leave) {
    ports_.leave(*relay);
  }
  return Commit(*next);
}

Roe<void> NodeRelaysWorkflow::SetDelivery(const DeliveryMode mode) {
  std::lock_guard change(change_mutex_);
  if (closed_.load()) {
    return Error(kClosed);
  }
  if (ports_.main_device && !ports_.main_device()) {
    return Error(RelayListProblemCode(RelayListProblem::NotMainDevice));
  }
  OurNodeRelaysList next = store_.List();
  if (next.delivery == mode) {
    return {};
  }
  next.delivery = mode;
  return Commit(next);
}

DeliveryMode NodeRelaysWorkflow::Delivery() const {
  return store_.List().delivery;
}

Roe<void> NodeRelaysWorkflow::Commit(const OurNodeRelaysList& next) {
  const OurNodeRelaysList before = store_.List();
  if (auto kept = store_.Replace(next); !kept) {
    return kept.error();
  }
  if (ports_.apply) {
    if (auto applied = ports_.apply(); !applied) {
      logging::getLogger("NodeRelays").warning << "node relays not applied: " << applied.error().message;
      (void)store_.Replace(before);
      return Error(kNotApplied);
    }
  }
  if (ports_.changed) {
    ports_.changed();
  }
  return {};
}

void NodeRelaysWorkflow::NotePolled(const std::string& key, const bool ok) {
  {
    std::lock_guard lock(reach_mutex_);
    const auto it =
        std::find_if(reach_.begin(), reach_.end(), [&key](const auto& entry) { return entry.first == key; });
    if (it != reach_.end() && it->second == ok) {
      return;
    }
    if (it != reach_.end()) {
      it->second = ok;
    } else {
      reach_.emplace_back(key, ok);
    }
  }
  if (ports_.changed && !closed_.load()) {
    ports_.changed();
  }
}

std::vector<NodeRelayStatus> NodeRelaysWorkflow::Status() const {
  if (closed_.load()) {
    return {};
  }
  const std::string account = ports_.account_id ? ports_.account_id() : std::string();
  std::vector<NodeRelayStatus> out;
  std::lock_guard lock(reach_mutex_);
  for (const OurNodeRelay& relay : store_.List().relays) {
    NodeRelayStatus status{.key = NodeRelayKey(relay.relay_id),
                           .relay_id = relay.relay_id,
                           .peer_id = relay.peer_id,
                           .ours = !account.empty() && relay.owner == account,
                           .owner = relay.owner,
                           .registration = relay.registration};
    const auto it =
        std::find_if(reach_.begin(), reach_.end(), [&status](const auto& entry) { return entry.first == status.key; });
    status.polled = it != reach_.end();
    status.reachable = status.polled && it->second;
    out.push_back(std::move(status));
  }
  return out;
}

void NodeRelaysWorkflow::Close() {
  closed_.store(true);
  std::lock_guard change(change_mutex_); // a change in progress finishes first
}

} // namespace pbr
