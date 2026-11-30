#pragma once

#include "lib/calls/CallGuests.h"
#include "lib/conversation/IGroupRosterStore.h"

#include <optional>
#include <string>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * V062: `account`'s standing in `group_id` as this device's roster store says (the conversation's
 * `GroupStandingOf`), in the calls' words: none when it holds no roster for the group (a guest's device: not in it).
 */
std::optional<CallGroupStanding> CallStandingFromRoster(const IGroupRosterStore& rosters, const std::string& group_id,
                                                        const std::string& account);

} // namespace pbr
