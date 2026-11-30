#include "lib/conversation/testing/FakeLiveSessionConversation.h"

namespace pbr {

Roe<std::optional<std::string>> FakeLiveSessionConversation::ThreadFor(const std::string& peer,
                                                                       const std::optional<std::string>& group_id) {
  if (group_id && !group_id->empty()) {
    return group_thread ? group_thread(*group_id) : std::nullopt;
  }
  if (peer.empty()) {
    return Error("Peer identity required");
  }
  return std::optional<std::string>("dm:" + peer);
}

std::optional<std::set<std::string>> FakeLiveSessionConversation::GroupMembers(const std::string& group_id) const {
  return group_members ? group_members(group_id) : std::nullopt;
}

std::optional<SessionGroupStanding> FakeLiveSessionConversation::StandingIn(const std::string& group_id,
                                                                            const std::string& account) const {
  if (standing) {
    return standing(group_id, account);
  }
  return SessionGroupStanding{
      .member = true, .may_bring_guest = true, .may_remove_guest = true, .may_invite_to_group = true};
}

} // namespace pbr
