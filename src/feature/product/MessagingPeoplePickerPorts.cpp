#include "feature/product/MessagingPeoplePickerPorts.h"

#include "feature/conversations/ConversationsHub.h"
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

MessagingPeoplePickerPorts MakeMessagingPeoplePickerPorts(ConversationsHub& hub) {
  MessagingPeoplePickerPorts ports;
  ports.get_thread = [&hub](const std::string& thread_id) { return hub.Store().GetThread(thread_id); };
  ports.list_group_roster = [&hub](const std::string& group_id) { return hub.Groups().ListRoster(group_id); };
  ports.local_account_identity = [&hub]() -> std::optional<std::string> {
    if (auto identity = hub.Identity().Get()) {
      if (!identity->account_id.empty()) {
        return identity->account_id;
      }
    }
    return std::nullopt;
  };
  ports.is_local_owner = [&hub](const std::string& group_id) { return hub.Groups().IsLocalOwner(group_id); };
  ports.find_contact_by_identity = [&hub](const std::string& identity_value, const mesh::ContactIdKind kind) {
    return hub.Contacts().FindByIdentity(identity_value, kind);
  };
  ports.create_group = [&hub](const std::string& title, const std::vector<std::string>& member_contact_ids) {
    return hub.Inbox().CreateGroup(title, member_contact_ids);
  };
  ports.create_group_from_call = [&hub](const std::string& title, const std::string& call_id,
                                        const std::vector<std::string>& member_identities) -> Roe<Thread> {
    auto created = hub.Groups().CreateGroupFromSession(title, call_id, member_identities);
    if (!created) {
      return created.error();
    }
    return hub.Inbox().OpenThread(created->id);
  };
  ports.local_nickname = [&hub]() -> std::string {
    auto identity = hub.Identity().Get();
    return identity ? identity->nickname : std::string();
  };
  ports.list_unreachable_members = [&hub](const std::string& group_id) {
    return hub.Groups().ListUnreachable(group_id);
  };
  ports.list_invited_waiting = [&hub](const std::string& group_id) {
    return hub.Groups().ListInvitedWaiting(group_id);
  };
  ports.kept_card_nickname = [&hub](const std::string& account_id) { return hub.KeptCardNickname(account_id); };
  ports.remove_member_by_identity = [&hub](const std::string& group_id, const std::string& member_identity) {
    return hub.Groups().RemoveMemberByIdentity(group_id, member_identity);
  };
  ports.local_group_role = [&hub](const std::string& group_id) { return hub.Groups().LocalRole(group_id); };
  ports.group_preset = [&hub](const std::string& group_id) {
    return hub.Groups().GroupPresetOf(group_id).valueOr(GroupPreset::Open);
  };
  ports.accounts_removed_by = [&hub](const std::string& group_id, const std::string& account) {
    return hub.Groups().AccountsRemovedBy(group_id, account);
  };
  ports.remove_everyone_added_by = [&hub](const std::string& group_id, const std::string& account) {
    return hub.Groups().RemoveEveryoneAddedBy(group_id, account);
  };
  ports.reinvite_everyone_removed_by = [&hub](const std::string& group_id, const std::string& account) {
    return hub.Groups().ReinviteEveryoneRemovedBy(group_id, account);
  };
  ports.set_member_role = [&hub](const std::string& group_id, const std::string& member_identity,
                                 const MemberRole role) {
    return hub.Groups().SetMemberRole(group_id, member_identity, role);
  };
  ports.dispatch_action_async = [&hub](const std::string& payload_json,
                                       std::function<void(Roe<std::optional<std::string>>)> done) {
    hub.Actions().DispatchAsync(payload_json, std::move(done));
  };
  return ports;
}

} // namespace pbr
