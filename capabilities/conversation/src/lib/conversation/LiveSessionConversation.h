#pragma once

#include "common/Error.h"
#include "common/thread/ILiveSessionConversation.h"
#include "common/thread/IThreadCatalog.h"
#include "lib/conversation/GroupTypes.h"
#include "lib/conversation/IGroupRosterStore.h"
#include "core/people/IContactBook.h"

#include <functional>
#include <optional>
#include <set>
#include <string>
#include "common/PbrCompat.h"

namespace pbr {

/** A member's standing in the group's live session, by their role and the group's preset (G017). */
SessionGroupStanding GroupStandingOfMember(MemberRole role, GroupPreset preset);

/**
 * Who is in `group_id` now, as this device's roster store says: none when it holds no roster for the group; nobody
 * when the owner dissolved it (G016).
 */
std::optional<std::set<std::string>> GroupMembersNow(const IGroupRosterStore& rosters, const std::string& group_id);

/**
 * V062: `account`'s standing in `group_id` as this device's roster store says: none when it holds no roster for the
 * group (a guest's device, or a member's that does not hold it yet: unknown), a non-member when the roster does not
 * list them (a dissolved group lists nobody).
 */
std::optional<SessionGroupStanding> GroupStandingOf(const IGroupRosterStore& rosters, const std::string& group_id,
                                                    const std::string& account);

/**
 * The thread a live session lands in on this device (CR029: every live session belongs to a conversation). A group's
 * (`group_id`): its thread here, where the group's messages are filed (`FindGroupThread`: the group's target first),
 * none when this device has none — never the pair's DM. Else the pair's: the DM with
 * `peer`, the private E2E one when there is one, else the public one, made when missing (titled by the contact).
 * An error only when the pair's DM can be neither found nor made.
 */
Roe<std::optional<std::string>> ResolveSessionThread(IThreadCatalog& threads, const IContactBook& contacts,
                                                     const std::string& peer,
                                                     const std::optional<std::string>& group_id);

/**
 * The conversation a live session belongs to, over this device's thread catalog, people's contacts and the roster
 * store (`rosters`: where it is now, none once the profile closed — read at each question, so the sessions may outlive
 * the membership workflow). Any thread, as the stores are.
 */
class LiveSessionConversation final : public ILiveSessionConversation {
public:
  /** `threads` and `contacts` outlive this. */
  LiveSessionConversation(IThreadCatalog& threads, const IContactBook& contacts,
                          std::function<IGroupRosterStore*()> rosters);

  Roe<std::optional<std::string>> ThreadFor(const std::string& peer,
                                            const std::optional<std::string>& group_id) override;
  std::optional<std::set<std::string>> GroupMembers(const std::string& group_id) const override;
  std::optional<SessionGroupStanding> StandingIn(const std::string& group_id,
                                                 const std::string& account) const override;

private:
  IThreadCatalog& threads_;
  const IContactBook& contacts_;
  std::function<IGroupRosterStore*()> rosters_;
};

} // namespace pbr
