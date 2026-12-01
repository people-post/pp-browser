#pragma once

#include "common/Error.h"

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

/**
 * The conversation a live session belongs to, as this device holds it (CR029: every live session belongs to a
 * conversation — the pair, or a group): the thread it lands in, and the group's members and standing. A product that
 * runs live sessions takes it from the conversation instead of reading threads and rosters itself; nothing on the wire
 * names a thread (a thread is local to each device). As thread-safe as the stores it reads.
 */
class ILiveSessionConversation {
public:
  virtual ~ILiveSessionConversation() = default;

  /**
   * This device's thread for a live session: the group's (`group_id`), none when this device has none — never the
   * pair's DM; else the DM with `peer`, the private one when there is one, else the public one, made when missing. An
   * error only when the pair's DM can be neither found nor made.
   */
  virtual Roe<std::optional<std::string>> ThreadFor(const std::string& peer,
                                                    const std::optional<std::string>& group_id) = 0;
  /** Who is in `group_id` now (identities): none when this device holds no roster for it; nobody once dissolved. */
  virtual std::optional<std::set<std::string>> GroupMembers(const std::string& group_id) const = 0;
  /**
   * V062: where `account` stands in `group_id`'s live session: none when this device holds no roster for the group
   * (a guest's device, or a member's that does not hold it yet: unknown, not out); a non-member when the roster does
   * not list them (a dissolved group lists nobody).
   */
  virtual std::optional<SessionGroupStanding> StandingIn(const std::string& group_id,
                                                         const std::string& account) const = 0;
};

} // namespace pbr
