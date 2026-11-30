#include "feature/product/CallGroupStandings.h"

#include "lib/conversation/LiveSessionConversation.h"

namespace pbr {

std::optional<CallGroupStanding> CallStandingFromRoster(const IGroupRosterStore& rosters, const std::string& group_id,
                                                        const std::string& account) {
  const auto standing = GroupStandingOf(rosters, group_id, account);
  if (!standing) {
    return std::nullopt;
  }
  return CallGroupStanding{.member = standing->member,
                           .may_bring_guest = standing->may_bring_guest,
                           .may_remove_guest = standing->may_remove_guest,
                           .may_invite_to_group = standing->may_invite_to_group};
}

} // namespace pbr
