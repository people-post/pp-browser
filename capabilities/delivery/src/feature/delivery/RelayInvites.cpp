#include "feature/delivery/RelayInvites.h"

#include "common/Logger.h"
#include "common/Utilities.h"
#include "common/ValueJson.h"

#include <algorithm>
#include <utility>

namespace pbr {

namespace {

auto Log() {
  return logging::getLogger("RelayInvites");
}

/** The invite's times as RelayInviteDueForRenewal reads them. */
RelayInvite Times(const IssuedInvite& issued) {
  RelayInvite invite;
  invite.issued_at = issued.issued_at;
  invite.expires_at = issued.expires_at;
  return invite;
}

} // namespace

RelayInvites::RelayInvites(OurNodeRelaysStore& store, Ports ports) : store_(store), ports_(std::move(ports)) {}

int64_t RelayInvites::Now() const {
  return ports_.now_ms ? ports_.now_ms() : util::NowUnixMs();
}

Roe<RelayInvite> RelayInvites::Issue(const RelayId& relay_id, const std::string& invitee) const {
  const std::string provider = ports_.account_id ? ports_.account_id() : std::string();
  if (provider.empty() || !ports_.sign) {
    return Error("relay invite: no account to sign it");
  }
  const int64_t now = Now();
  return SignRelayInvite(RelayInvite{.relay_id = relay_id,
                                     .provider = provider,
                                     .invitee_account_id = invitee,
                                     .issued_at = now,
                                     .expires_at = now + kMaxRelayInviteLifetimeMs},
                         ports_.sign);
}

Roe<void> RelayInvites::SendInvite(const OurNodeRelay& relay, const RelayInvite& invite) {
  auto notice = relay_invite::BuildInvite(
      invite, NodeRelayLink{.peer_id = relay.peer_id, .relay_id = relay.relay_id, .addrs = relay.addrs});
  if (!notice) {
    return notice.error();
  }
  return ports_.send ? ports_.send(invite.invitee_account_id, *notice) : Roe<void>(Error("relay invite: no lane"));
}

Roe<void> RelayInvites::Invite(const std::string& invitee, const RelayId& relay_id) {
  std::lock_guard lock(mu_);
  const std::string ours = ports_.account_id ? ports_.account_id() : std::string();
  OurNodeRelaysList list = store_.List();
  const auto relay = std::find_if(list.relays.begin(), list.relays.end(), [&](const OurNodeRelay& r) {
    return r.relay_id == relay_id && !ours.empty() && r.owner == ours;
  });
  if (relay == list.relays.end()) {
    return Error("relay_not_ours"); // only the owner invites (NR008)
  }
  if (invitee.empty() || invitee == ours || (ports_.invitable && !ports_.invitable(invitee))) {
    return Error("relay_invitee_not_a_contact");
  }
  auto invite = Issue(relay_id, invitee);
  if (!invite) {
    return invite.error();
  }
  if (auto sent = SendInvite(*relay, *invite); !sent) {
    return sent.error();
  }
  std::erase_if(relay->invites, [&invitee](const IssuedInvite& i) { return i.invitee_account_id == invitee; });
  relay->invites.push_back(IssuedInvite{.invitee_account_id = invitee,
                                        .issued_at = invite->issued_at,
                                        .expires_at = invite->expires_at,
                                        .sent_at = Now()});
  if (auto kept = store_.Replace(list); !kept) {
    return kept.error();
  }
  if (ports_.changed) {
    ports_.changed();
  }
  return {};
}

Roe<void> RelayInvites::Revoke(const std::string& invitee, const bool delete_mail) {
  std::lock_guard lock(mu_);
  OurNodeRelaysList list = store_.List();
  bool any = false;
  Roe<void> result;
  for (OurNodeRelay& relay : list.relays) {
    const auto issued = std::find_if(relay.invites.begin(), relay.invites.end(),
                                     [&invitee](const IssuedInvite& i) { return i.invitee_account_id == invitee; });
    if (issued == relay.invites.end()) {
      continue;
    }
    // The relay first: until it knows, the invite admits the invitee (the sweep tries again).
    auto told = ports_.revoke_at_relay ? ports_.revoke_at_relay(relay, invitee, delete_mail)
                                       : Roe<void>(Error("relay invite: no relay to tell"));
    if (!told) {
      Log().warning << "invite to " << relay.relay_id.ToString() << " not revoked there yet: " << told.error().message;
      result = told.error();
      continue;
    }
    relay.invites.erase(issued);
    any = true;
    if (ports_.send) {
      if (auto end = relay_invite::BuildEnd(relay.relay_id)) {
        (void)ports_.send(invitee, *end); // the invitee drops the relay once told
      }
    }
  }
  if (any) {
    if (auto kept = store_.Replace(list); !kept) {
      return kept.error();
    }
    if (ports_.changed) {
      ports_.changed();
    }
  }
  return result;
}

void RelayInvites::Sweep() {
  std::vector<std::string> ended;
  {
    std::lock_guard lock(mu_);
    OurNodeRelaysList list = store_.List();
    const std::string ours = ports_.account_id ? ports_.account_id() : std::string();
    const int64_t now = Now();
    bool changed = false;
    for (OurNodeRelay& relay : list.relays) {
      if (ours.empty() || relay.owner != ours) {
        continue;
      }
      for (IssuedInvite& issued : relay.invites) {
        if (ports_.invitable && !ports_.invitable(issued.invitee_account_id)) {
          ended.push_back(issued.invitee_account_id); // removed or blocked: revoked below
          continue;
        }
        const bool due = RelayInviteDueForRenewal(Times(issued), now);
        const bool resend = !issued.confirmed && now - issued.sent_at >= kResendUnconfirmedMs;
        if (!due && !resend) {
          continue;
        }
        auto invite = Issue(relay.relay_id, issued.invitee_account_id);
        if (!invite) {
          continue;
        }
        if (auto sent = SendInvite(relay, *invite); !sent) {
          Log().info << "invite to " << relay.relay_id.ToString() << " not sent: " << sent.error().message;
          continue;
        }
        issued = IssuedInvite{.invitee_account_id = issued.invitee_account_id,
                              .issued_at = invite->issued_at,
                              .expires_at = invite->expires_at,
                              .sent_at = now};
        changed = true;
      }
    }
    if (changed) {
      (void)store_.Replace(list);
    }
  }
  std::sort(ended.begin(), ended.end());
  ended.erase(std::unique(ended.begin(), ended.end()), ended.end());
  for (const std::string& invitee : ended) {
    (void)Revoke(invitee, false); // its waiting mail stays fetchable until it expires (NR008)
  }
}

Roe<void> RelayInvites::OnNotice(const relay_invite::Notice& notice, const std::string& sender) {
  if (notice.kind == relay_invite::NoticeKind::Invite) {
    return OnInvite(notice, sender);
  }
  std::lock_guard lock(mu_);
  OurNodeRelaysList list = store_.List();
  if (notice.kind == relay_invite::NoticeKind::Ack) {
    // The invitee kept our invite: confirmed (no resend).
    for (OurNodeRelay& relay : list.relays) {
      for (IssuedInvite& issued : relay.invites) {
        if (relay.relay_id == notice.relay_id && issued.invitee_account_id == sender &&
            issued.issued_at == notice.issued_at && !issued.confirmed) {
          issued.confirmed = true;
          return store_.Replace(list);
        }
      }
    }
    return {};
  }
  // End: the relay's owner ended our invite. Only its owner may (the invite's provider).
  const ReceivedInvite* received = list.InviteTo(notice.relay_id);
  if (received == nullptr || received->invite.provider != sender) {
    return {};
  }
  std::erase_if(list.received, [&notice](const ReceivedInvite& r) { return r.invite.relay_id == notice.relay_id; });
  const bool added = list.Find(notice.relay_id) != nullptr;
  if (auto kept = store_.Replace(list); !kept) {
    return kept.error();
  }
  if (added && ports_.drop_relay) {
    ports_.drop_relay(notice.relay_id);
  }
  if (ports_.changed) {
    ports_.changed();
  }
  return {};
}

Roe<void> RelayInvites::OnInvite(const relay_invite::Notice& notice, const std::string& sender) {
  if (notice.newer_format || !notice.invite) {
    return {}; // a newer app's invite: none for this app
  }
  const RelayInvite& invite = *notice.invite;
  const std::string ours = ports_.account_id ? ports_.account_id() : std::string();
  if (ours.empty() || invite.invitee_account_id != ours || invite.provider != sender) {
    return Error("relay invite: not the sender's to us");
  }
  const auto key = ports_.account_key ? ports_.account_key(sender) : std::nullopt;
  if (!key) {
    return Error("relay invite: the sender's key is not known");
  }
  RelayInvite checked;
  if (const SignedReceipt read = ReadSignedRelayInvite(RelayInviteToJson(invite), *key, &checked); !read.accepted()) {
    return read.ToError();
  }
  if (checked.expires_at <= Now()) {
    return Error("relay invite: ended");
  }
  {
    std::lock_guard lock(mu_);
    OurNodeRelaysList list = store_.List();
    if (const ReceivedInvite* kept = list.InviteTo(checked.relay_id);
        kept && kept->invite.issued_at > checked.issued_at) {
      return {}; // a newer one is kept
    }
    std::erase_if(list.received, [&checked](const ReceivedInvite& r) { return r.invite.relay_id == checked.relay_id; });
    list.received.push_back(ReceivedInvite{.invite = checked, .link = notice.link});
    if (auto kept = store_.Replace(list); !kept) {
      return kept.error();
    }
  }
  if (ports_.send) {
    if (auto ack = relay_invite::BuildAck(checked.relay_id, checked.issued_at)) {
      (void)ports_.send(sender, *ack);
    }
  }
  if (ports_.changed) {
    ports_.changed();
  }
  return {};
}

Roe<void> RelayInvites::Decline(const RelayId& relay_id) {
  {
    std::lock_guard lock(mu_);
    OurNodeRelaysList list = store_.List();
    if (list.InviteTo(relay_id) == nullptr || list.Find(relay_id) != nullptr) {
      return Error("relay_invite_none"); // NodeRelaysWorkflow::kNoInvite
    }
    std::erase_if(list.received, [&relay_id](const ReceivedInvite& r) { return r.invite.relay_id == relay_id; });
    if (auto kept = store_.Replace(list); !kept) {
      return kept.error();
    }
  }
  if (ports_.changed) {
    ports_.changed();
  }
  return {};
}

std::vector<ReceivedInvite> RelayInvites::Pending() const {
  const OurNodeRelaysList list = store_.List();
  std::vector<ReceivedInvite> pending;
  for (const ReceivedInvite& received : list.received) {
    if (list.Find(received.invite.relay_id) == nullptr) {
      pending.push_back(received);
    }
  }
  return pending;
}

std::vector<IssuedInvite> RelayInvites::IssuedTo(const RelayId& relay_id) const {
  const OurNodeRelaysList list = store_.List();
  const OurNodeRelay* relay = list.Find(relay_id);
  return relay ? relay->invites : std::vector<IssuedInvite>{};
}

} // namespace pbr
