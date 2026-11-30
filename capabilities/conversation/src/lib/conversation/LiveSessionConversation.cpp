#include "lib/conversation/LiveSessionConversation.h"

#include "lib/conversation/GroupPermissions.h"
#include "lib/conversation/PeerThreadLogic.h"
#include "common/MeshAlias.h"

#include <utility>
#include <vector>

namespace pbr {

namespace {

/**
 * `group_id`'s roster as this device holds it: none when it holds none; empty when the owner dissolved the group
 * (G016: nobody is in it). Any other empty roster is a group this device does not hold, which says nothing.
 */
std::optional<std::vector<GroupRosterMember>> HeldRoster(const IGroupRosterStore& rosters,
                                                         const std::string& group_id) {
  auto roster = rosters.ListMembers(group_id);
  if (!roster) {
    return std::nullopt;
  }
  if (roster->empty()) {
    auto metadata = rosters.LoadMetadata(group_id);
    if (metadata && *metadata && (*metadata)->sync_state == GroupSyncState::Dissolved) {
      return std::vector<GroupRosterMember>{};
    }
    return std::nullopt;
  }
  return std::move(*roster);
}

} // namespace

SessionGroupStanding GroupStandingOfMember(const MemberRole role, const GroupPreset preset) {
  SessionGroupStanding standing;
  standing.member = true;
  standing.may_bring_guest = GroupAllows(GroupAction::BringSessionGuest, role, preset);
  standing.may_remove_guest = GroupAllows(GroupAction::RemoveSessionGuest, role, preset);
  // Members invite per the preset (group-chat G019): whoever may invite may add a guest to the group.
  standing.may_invite_to_group = GroupAllows(GroupAction::Invite, role, preset);
  return standing;
}

std::optional<std::set<std::string>> GroupMembersNow(const IGroupRosterStore& rosters, const std::string& group_id) {
  auto roster = HeldRoster(rosters, group_id);
  if (!roster) {
    return std::nullopt;
  }
  std::set<std::string> members;
  for (const GroupRosterMember& member : *roster) {
    members.insert(member.member_identity);
  }
  return members;
}

std::optional<SessionGroupStanding> GroupStandingOf(const IGroupRosterStore& rosters, const std::string& group_id,
                                                    const std::string& account) {
  auto roster = HeldRoster(rosters, group_id);
  if (!roster) {
    return std::nullopt;
  }
  if (roster->empty()) {
    return SessionGroupStanding{}; // dissolved: nobody stands in it
  }
  auto metadata = rosters.LoadMetadata(group_id);
  const bool has_metadata = metadata && *metadata;
  const GroupPreset preset = has_metadata ? (*metadata)->policy.preset : GroupPreset::Open;
  for (const GroupRosterMember& member : *roster) {
    if (member.member_identity == account) {
      const bool owner = has_metadata && (*metadata)->owner_identity == account;
      return GroupStandingOfMember(owner ? MemberRole::Owner : member.role, preset);
    }
  }
  return SessionGroupStanding{};
}

Roe<std::optional<std::string>> ResolveSessionThread(IThreadCatalog& threads, const IContactBook& contacts,
                                                     const std::string& peer,
                                                     const std::optional<std::string>& group_id) {
  if (group_id && !group_id->empty()) {
    auto listed = threads.ListThreads();
    if (!listed) {
      return std::optional<std::string>();
    }
    for (const Thread& thread : *listed) {
      if (thread.kind == ThreadKind::Group && thread.group_id && *thread.group_id == *group_id) {
        return std::optional<std::string>(thread.id);
      }
    }
    return std::optional<std::string>();
  }
  std::string contact_id;
  std::string title;
  if (auto contact = contacts.FindByIdentity(peer, mesh::ContactIdKind::Account); contact && *contact) {
    contact_id = (*contact)->id;
    title = (*contact)->display_name.empty() ? (*contact)->server_nickname : (*contact)->display_name;
  }
  auto thread = ResolveDirectThreadForPeer(threads, peer, contact_id, title);
  if (!thread) {
    return thread.error();
  }
  return std::optional<std::string>(std::move(*thread));
}

LiveSessionConversation::LiveSessionConversation(IThreadCatalog& threads, const IContactBook& contacts,
                                                 std::function<IGroupRosterStore*()> rosters)
    : threads_(threads), contacts_(contacts), rosters_(std::move(rosters)) {}

Roe<std::optional<std::string>> LiveSessionConversation::ThreadFor(const std::string& peer,
                                                                   const std::optional<std::string>& group_id) {
  return ResolveSessionThread(threads_, contacts_, peer, group_id);
}

std::optional<std::set<std::string>> LiveSessionConversation::GroupMembers(const std::string& group_id) const {
  const IGroupRosterStore* rosters = rosters_ ? rosters_() : nullptr;
  return rosters ? GroupMembersNow(*rosters, group_id) : std::nullopt;
}

std::optional<SessionGroupStanding> LiveSessionConversation::StandingIn(const std::string& group_id,
                                                                        const std::string& account) const {
  const IGroupRosterStore* rosters = rosters_ ? rosters_() : nullptr;
  return rosters ? GroupStandingOf(*rosters, group_id, account) : std::nullopt;
}

} // namespace pbr
