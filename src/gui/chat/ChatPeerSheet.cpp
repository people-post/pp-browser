#include "gui/chat/ChatPeerSheet.h"

#include "common/thread/ThreadTypes.h"
#include "foundation/i18n/LocalizationService.h"
#include "feature/presenters/StrangerChat.h"
#include "gui/UserFeedback.h"
#include "core/people/PeerDisplayLabel.h"
#include "core/people/types/DirectoryJson.h"

#include <ui/base/SystemInterface.h>

#include <optional>
#include <utility>

namespace pbr {

ChatPeerTarget ChooseChatPeerTarget(const bool compact, const ThreadKind kind, const bool is_contact,
                                    const bool peer_is_account) {
  if (!compact || kind != ThreadKind::Direct) {
    return ChatPeerTarget::Menu;
  }
  if (is_contact) {
    return ChatPeerTarget::ContactPage;
  }
  return peer_is_account ? ChatPeerTarget::MemberPage : ChatPeerTarget::Menu;
}

std::optional<std::string> DirectPeerContactId(ConversationsFacade& facade, const Thread& thread) {
  std::optional<std::string> contact_id = facade.ResolveThreadLabel(thread).contact_id;
  if (!contact_id && !thread.participant_contact_ids.empty()) {
    const std::string& candidate = thread.participant_contact_ids.front();
    if (!candidate.empty()) {
      if (auto contact = facade.GetContact(candidate); contact && *contact) {
        contact_id = candidate;
      }
    }
  }
  return contact_id;
}

ChatPeerSheet::ChatPeerSheet(ChatMenusHost& host, ChatPresenter& presenter, const ChatScreenState& chat,
                             const ContactsNotifyPorts& contacts_notify,
                             const PeoplePickerNotifyPorts& people_picker_notify)
    : host_(host),
      presenter_(presenter),
      chat_(chat),
      contacts_notify_(contacts_notify),
      people_picker_notify_(people_picker_notify) {}

void ChatPeerSheet::Open(ui::Event& ev) {
  ConversationsFacade* facade = host_.Facade();
  if (!host_.MessagingIsReady() || !facade || !chat_.show_peer_sheet) {
    return;
  }
  auto thread = facade->GetActiveThread();
  if (!thread) {
    return;
  }
  std::vector<ContextMenuAction> actions;
  if (thread->kind == ThreadKind::Direct) {
    actions = DirectActions(*thread);
  } else if (thread->kind == ThreadKind::Group && thread->group_id) {
    actions = GroupActions(*thread);
  }
  if (actions.empty()) {
    return;
  }
  ContextMenuHost::Instance().ShowActions(MenuPositionBelowEvent(ev), std::move(actions), {},
                                          host_.Facade()->ResolveThreadLabel(*thread).title);
}

bool ChatPeerSheet::OpenPeerPage(const bool compact) {
  ConversationsFacade* facade = host_.Facade();
  if (!host_.MessagingIsReady() || !facade || !chat_.show_peer_sheet) {
    return false;
  }
  auto thread = facade->GetActiveThread();
  if (!thread || thread->kind != ThreadKind::Direct) {
    return false;
  }
  const std::optional<std::string> contact_id = DirectPeerContactId(*facade, *thread);
  const bool peer_is_account = !thread->peer_identity_value.empty() &&
                               thread->peer_identity_kind == ContactIdKindToString(mesh::ContactIdKind::Account);
  switch (ChooseChatPeerTarget(compact, thread->kind, contact_id.has_value(), peer_is_account)) {
    case ChatPeerTarget::ContactPage:
      if (!contacts_notify_.select_contact) {
        return false;
      }
      contacts_notify_.select_contact(*contact_id);
      return true;
    case ChatPeerTarget::MemberPage: {
      if (!contacts_notify_.show_member_sheet) {
        return false;
      }
      // The same page as a stranger tapped in a group: the chat's own name and the photo the transcript shows.
      const TranscriptFacts facts = facade->TranscriptFactsFor();
      const std::string& account = thread->peer_identity_value;
      contacts_notify_.show_member_sheet(account, facade->ResolveThreadLabel(*thread).title,
                                         facts.sender_icon ? facts.sender_icon(account) : std::string(),
                                         /*from_dm=*/true);
      return true;
    }
    case ChatPeerTarget::Menu:
      break;
  }
  return false;
}

void ChatPeerSheet::OpenGroupMembers() {
  ConversationsFacade* facade = host_.Facade();
  if (!host_.MessagingIsReady() || !facade || !people_picker_notify_.open_group_members) {
    return;
  }
  auto thread = facade->GetActiveThread();
  if (!thread || thread->kind != ThreadKind::Group || !thread->group_id) {
    return;
  }
  people_picker_notify_.open_group_members(thread->id);
}

std::vector<ContextMenuAction> ChatPeerSheet::DirectActions(const Thread& thread) {
  ConversationsFacade* facade = host_.Facade();
  std::vector<ContextMenuAction> actions;
  const std::string peer_id = thread.peer_identity_value;
  const std::optional<std::string> contact_id = DirectPeerContactId(*facade, thread);
  if (contact_id) {
    actions.push_back({
        "add_people",
        Tr("chat.menu.add_people"),
        nullptr,
        [this, id = *contact_id]() {
          if (people_picker_notify_.open_from_dm) {
            people_picker_notify_.open_from_dm(id);
          }
        },
        "../icons/group.svg",
    });
    actions.push_back({
        "view_contact",
        Tr("chat.menu.view_contact"),
        nullptr,
        [this, id = *contact_id]() {
          if (contacts_notify_.select_contact) {
            contacts_notify_.select_contact(id);
          }
        },
        "../icons/contacts.svg",
    });
  } else if (!peer_id.empty()) {
    actions.push_back({
        "add_contact",
        Tr("chat.menu.add_to_contacts"),
        nullptr,
        [this, peer_id]() { AddToContacts(peer_id); },
        "../icons/contacts.svg",
    });
  }
  const bool blocked = [&] {
    if (!contact_id) {
      return false;
    }
    auto contact = facade->GetContact(*contact_id);
    return contact && *contact && (*contact)->local.trust == TrustLevel::Blocked;
  }();
  if (contact_id || !peer_id.empty()) {
    const std::string name = facade->ResolveThreadLabel(thread).title;
    actions.push_back({
        blocked ? "unblock" : "block",
        Tr(blocked ? "chat.menu.unblock" : "chat.menu.block"),
        nullptr,
        [this, contact_id, peer_id, name, blocked]() {
          RunBlockFlow(host_, presenter_, contacts_notify_, contact_id, peer_id, name, !blocked);
        },
        "../icons/v2/block.svg",
        !blocked, // danger styling
    });
  }
  if (!peer_id.empty()) {
    actions.push_back({
        "copy_id",
        Tr("contacts.copy_id"),
        nullptr,
        [this, peer_id]() {
          if (ui::SystemInterface* system = ui::GetSystemInterface()) {
            system->SetClipboardText(peer_id.c_str());
          }
          host_.ShowToast(Tr("chat.toast.id_copied"));
          host_.NotifySurfaceChanged();
        },
        "../icons/copy.svg",
    });
  }
  return actions;
}

void ChatPeerSheet::AddOpenStranger() {
  ConversationsFacade* facade = host_.Facade();
  if (!host_.MessagingIsReady() || !facade) {
    return;
  }
  auto thread = facade->GetActiveThread();
  if (!thread || !IsStrangerDirectChat(thread->kind, facade->ResolveThreadLabel(*thread)) ||
      thread->peer_identity_value.empty()) {
    return;
  }
  const PeerDisplayLabel label = facade->ResolveThreadLabel(*thread);
  auto added = presenter_.AddPeerToContacts(thread->peer_identity_value);
  if (!added) {
    UserFeedback::Fail(Tr(added.error().message));
    host_.NotifySurfaceChanged();
    return;
  }
  if (contacts_notify_.refresh) {
    contacts_notify_.refresh(); // the contact lists show the new person at once
  }
  const std::string name = label.peer_name.empty() ? Tr("chat.stranger.this_person") : label.peer_name;
  host_.ShowToast(Tr("contacts.added", {{"name", name}}));
  host_.AfterThreadPrefsChanged(); // the title becomes the plain name and the bar goes
}

void ChatPeerSheet::BlockOpenStranger() {
  ConversationsFacade* facade = host_.Facade();
  if (!host_.MessagingIsReady() || !facade) {
    return;
  }
  auto thread = facade->GetActiveThread();
  if (!thread) {
    return;
  }
  const PeerDisplayLabel label = facade->ResolveThreadLabel(*thread);
  if (!IsStrangerDirectChat(thread->kind, label) || thread->peer_identity_value.empty()) {
    return;
  }
  const std::string name = label.peer_name.empty() ? Tr("chat.stranger.this_person") : label.peer_name;
  RunBlockFlow(host_, presenter_, contacts_notify_, std::nullopt, thread->peer_identity_value, name, true);
}

void ChatPeerSheet::AddToContacts(const std::string& peer_id) {
  auto added = presenter_.AddPeerToContacts(peer_id);
  if (!added) {
    UserFeedback::Fail(Tr(added.error().message));
    host_.NotifySurfaceChanged();
    return;
  }
  if (contacts_notify_.refresh) {
    contacts_notify_.refresh(); // the contact lists show the new person at once
  }
  if (contacts_notify_.select_contact) {
    contacts_notify_.select_contact(*added);
  }
}

void ChatPeerSheet::RenameForMe(const std::string& thread_id, std::function<void()> after) {
  ConversationsFacade* facade = host_.Facade();
  if (!facade) {
    return;
  }
  auto thread = facade->GetThread(thread_id);
  if (!thread || !*thread) {
    return;
  }
  const std::string current_local = (*thread)->local_title;
  const std::string shared_default = facade->ResolveThreadLabel(**thread).shared_title.value_or((*thread)->title);
  host_.ShowPrompt(Tr("chat.group.rename_for_me"), Tr("chat.group.rename_for_me_prompt"),
                   current_local.empty() ? shared_default : current_local,
                   [this, thread_id, after = std::move(after)](bool ok, std::string value) {
                     if (!ok) {
                       return;
                     }
                     if (auto saved = presenter_.SetThreadLocalTitle(thread_id, value); !saved) {
                       UserFeedback::Fail(saved.error().message);
                     } else if (after) {
                       after();
                     }
                     host_.NotifySurfaceChanged();
                   });
}

void ChatPeerSheet::RenameForEveryone(const std::string& thread_id, std::function<void()> after) {
  ConversationsFacade* facade = host_.Facade();
  if (!facade) {
    return;
  }
  auto thread = facade->GetThread(thread_id);
  if (!thread || !*thread || !(*thread)->group_id) {
    return;
  }
  const std::string group_id = *(*thread)->group_id;
  const std::string shared_default = facade->ResolveThreadLabel(**thread).shared_title.value_or((*thread)->title);
  host_.ShowPrompt(Tr("chat.group.rename_for_everyone"), Tr("chat.group.rename_for_everyone_prompt"), shared_default,
                   [this, group_id, after = std::move(after)](bool ok, std::string value) {
                     if (!ok) {
                       return;
                     }
                     if (value.empty()) {
                       UserFeedback::Fail(Tr("chat.group.title_required"));
                       host_.NotifySurfaceChanged();
                       return;
                     }
                     if (auto renamed = presenter_.RenameGroupShared(group_id, value); !renamed) {
                       UserFeedback::Fail(renamed.error().message);
                     } else if (after) {
                       after();
                     }
                     host_.NotifySurfaceChanged();
                   });
}

void ChatPeerSheet::ClearMyName(const std::string& thread_id) {
  if (ConversationsFacade* facade = host_.Facade()) {
    (void)facade->SetThreadLocalTitle(thread_id, "");
  }
  host_.NotifySurfaceChanged();
}

std::vector<ContextMenuAction> ChatPeerSheet::GroupActions(const Thread& thread) {
  ConversationsFacade* facade = host_.Facade();
  std::vector<ContextMenuAction> actions;
  const std::string thread_id = thread.id;
  const std::string group_id = *thread.group_id;
  const std::string current_local = thread.local_title;

  if (!facade->IsGroupDissolved(group_id)) { // G016: an ended group has no members to list
    actions.push_back({
        "group_members",
        Tr("chat.menu.group_members"),
        nullptr,
        [this]() { OpenGroupMembers(); },
        "../icons/group.svg",
    });
  }
  actions.push_back({
      "rename_for_me",
      Tr("chat.group.rename_for_me"),
      nullptr,
      [this, thread_id]() { RenameForMe(thread_id); },
      "../icons/message.svg",
  });
  if (!current_local.empty()) {
    actions.push_back({
        "clear_my_name",
        Tr("chat.group.clear_my_name"),
        nullptr,
        [this, thread_id]() { ClearMyName(thread_id); },
        "../icons/trash.svg",
    });
  }

  const ChatGroupSheet sheet = presenter_.GroupSheetOf(group_id);
  if (sheet.may_rename_for_everyone) {
    // G017: whoever the preset lets rename (Open: any member; Managed: the owner and admins).
    actions.push_back({
        "rename_for_everyone",
        Tr("chat.group.rename_for_everyone"),
        nullptr,
        [this, thread_id]() { RenameForEveryone(thread_id); },
        "../icons/group.svg",
    });
  }
  if (sheet.is_owner) {
    actions.push_back({
        "group_preset",
        Tr("chat.group.choose_preset"),
        nullptr,
        [this, group_id, preset = sheet.preset]() {
          host_.ChooseGroupPreset(group_id, preset, ui::Vector2i(120, 120));
        },
        "../icons/v2/shield.svg",
    });
    for (const auto& [identity, name] : sheet.unreachable_members) {
      actions.push_back({
          "remove_unreachable_" + identity,
          Tr("chat.group.remove_unreachable", {{"name", name}}),
          nullptr,
          [this, group_id, identity = identity, name = name]() {
            host_.ShowConfirm(
                Tr("chat.group.remove_member_title"), Tr("chat.group.remove_member_confirm", {{"name", name}}),
                [this, group_id, identity](bool ok) {
                  if (!ok) {
                    return;
                  }
                  if (auto removed = presenter_.RemoveGroupMember(group_id, identity); !removed) {
                    UserFeedback::Fail(removed.error().message);
                  }
                  host_.NotifySurfaceChanged();
                },
                true);
          },
          "../icons/trash.svg",
          true,
      });
    }
  } else if (sheet.owner_unreachable && !sheet.may_rename_for_everyone) {
    actions.push_back({
        "rename_for_everyone",
        Tr("chat.group.rename_for_everyone"),
        nullptr,
        [this]() {
          host_.ShowToast(Tr("chat.group.owner_only"));
          host_.NotifySurfaceChanged();
        },
        "../icons/group.svg",
    });
  }
  return actions;
}

} // namespace pbr
