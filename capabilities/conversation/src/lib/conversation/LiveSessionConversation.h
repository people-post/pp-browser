#pragma once

#include "common/Error.h"
#include "common/thread/IThreadCatalog.h"
#include "lib/conversation/GroupTypes.h"
#include "lib/conversation/IGroupRosterStore.h"
#include "lib/people/IContactBook.h"

#include <optional>
#include <set>
#include <string>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * V062 / G017: what an account's place in a group lets it do in the group's live session — the one table
 * (`GroupAllows`): bring a guest per the preset, remove one as owner or admin, invite to the group itself.
 */
struct SessionGroupStanding {
  /** In the group's roster (any role). */
  bool member = false;
  /** May bring a guest into the group's live session (Open: any member; Managed: the owner and admins). */
  bool may_bring_guest = false;
  /** May take a guest out of the group's live session (the owner and admins). */
  bool may_remove_guest = false;
  /** May invite someone to the group itself (G019: whoever may invite). */
  bool may_invite_to_group = false;

  bool operator==(const SessionGroupStanding&) const = default;
};

/** A member's standing in the group's live session, by their role and the group's preset (G017). */
SessionGroupStanding GroupStandingOfMember(MemberRole role, GroupPreset preset);

/**
 * Who is in `group_id` now, as this device's roster store says: none when it holds no roster for the group; nobody
 * when the owner dissolved it (G016).
 */
std::optional<std::set<std::string>> GroupMembersNow(const IGroupRosterStore& rosters, const std::string& group_id);

/**
 * V062: `account`'s standing in `group_id` as this device's roster store says: none when it holds no roster for the
 * group (a guest's device: not in it), a non-member when the roster does not list them (a dissolved group lists
 * nobody).
 */
std::optional<SessionGroupStanding> GroupStandingOf(const IGroupRosterStore& rosters, const std::string& group_id,
                                                    const std::string& account);

/**
 * The thread a live session lands in on this device (CR029: every live session belongs to a conversation). A group's
 * (`group_id`): its thread here, none when this device has none — never the pair's DM. Else the pair's: the DM with
 * `peer`, the private E2E one when there is one, else the public one, made when missing (titled by the contact).
 * An error only when the pair's DM can be neither found nor made.
 */
Roe<std::optional<std::string>> ResolveSessionThread(IThreadCatalog& threads, const IContactBook& contacts,
                                                     const std::string& peer,
                                                     const std::optional<std::string>& group_id);

} // namespace pbr
