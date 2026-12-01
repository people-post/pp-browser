#include "lib/conversation/GroupInviteGate.h"

#include "common/Utilities.h"

#include <algorithm>

#include "common/PbrCompat.h"

namespace pbr {

GroupInviteGate::GroupInviteGate(StandingFn standing, IGroupRosterStore& roster)
    : standing_(std::move(standing)), roster_(roster) {}

void GroupInviteGate::SetInboundPolicy(const GroupInvitePolicy policy) {
  inbound_policy_ = policy;
}

void GroupInviteGate::SetInLiveSession(InLiveSessionFn in_live_session) {
  in_live_session_ = std::move(in_live_session);
}

Roe<bool> GroupInviteGate::AllowsInboundInvite(const GroupInvitePayload& invite) const {
  if (inbound_policy_ == GroupInvitePolicy::Nobody) {
    return false;
  }
  const InviterStanding standing = standing_ ? standing_(invite.inviter_identity) : InviterStanding::Unknown;
  if (standing == InviterStanding::Blocked) {
    return false;
  }
  if (standing == InviterStanding::Unknown && inbound_policy_ == GroupInvitePolicy::ContactsOnly) {
    // G022: someone met in the live session we are both in right now is not a stranger for the invite they made there. It
    // stays the ordinary invite: nobody is added without Join.
    const bool met_in_session =
        invite.MadeInLiveSession() && in_live_session_ && in_live_session_(invite.call_id, invite.inviter_identity);
    if (!met_in_session) {
      return false;
    }
  }
  if (invite.expires_at && *invite.expires_at < util::NowUnixMs()) {
    return false;
  }
  const int64_t since = util::NowUnixMs() - 24LL * 60 * 60 * 1000;
  auto pending_count = roster_.CountPendingInvitesSince(since);
  if (!pending_count) {
    return pending_count.error();
  }
  if (*pending_count >= kMaxPendingInvitesPerDay) {
    return false;
  }
  return true;
}

bool GroupInviteGate::RefusesUnknownInviter(const std::string& inviter_identity) const {
  return inbound_policy_ == GroupInvitePolicy::ContactsOnly && standing_ &&
         standing_(inviter_identity) == InviterStanding::Unknown;
}

Roe<void> GroupInviteGate::RecordPendingInvite(const PendingGroupInvite& invite) const {
  return roster_.UpsertPendingInvite(invite);
}

void GroupInviteGate::NoteInviteInSession(const GroupInvitePayload& invite) {
  if (!invite.MadeInLiveSession() || invite.invite_nonce.empty()) {
    return;
  }
  std::lock_guard lock(in_session_mutex_);
  if (in_session_.count(invite.invite_nonce) == 0) {
    in_session_order_.push_back(invite.invite_nonce);
  }
  in_session_[invite.invite_nonce] = InviteInSession{.invite_nonce = invite.invite_nonce,
                                                     .group_id = invite.group_id,
                                                     .group_title = invite.group_title,
                                                     .inviter_identity = invite.inviter_identity,
                                                     .session_id = invite.call_id,
                                                     .expires_at = invite.expires_at};
}

void GroupInviteGate::ForgetInviteInSession(const std::string& invite_nonce) {
  std::lock_guard lock(in_session_mutex_);
  if (in_session_.erase(invite_nonce) > 0) {
    in_session_order_.erase(std::remove(in_session_order_.begin(), in_session_order_.end(), invite_nonce),
                            in_session_order_.end());
  }
}

std::vector<GroupInviteGate::InviteInSession> GroupInviteGate::InvitesInSession(const std::string& session_id,
                                                                                const int64_t now_ms) const {
  std::vector<InviteInSession> out;
  if (session_id.empty()) {
    return out;
  }
  std::lock_guard lock(in_session_mutex_);
  for (const std::string& nonce : in_session_order_) {
    const auto it = in_session_.find(nonce);
    if (it == in_session_.end() || it->second.session_id != session_id) {
      continue;
    }
    if (it->second.expires_at && *it->second.expires_at < now_ms) {
      continue;
    }
    out.push_back(it->second);
  }
  return out;
}

std::string GroupInviteGate::SessionOfInvite(const std::string& invite_nonce) const {
  std::lock_guard lock(in_session_mutex_);
  const auto it = in_session_.find(invite_nonce);
  return it == in_session_.end() ? std::string() : it->second.session_id;
}

} // namespace pbr
