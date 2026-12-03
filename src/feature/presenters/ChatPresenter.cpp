#include "feature/presenters/ChatPresenter.h"

#include "lib/conversation/GroupPermissions.h"

#include "feature/conversations/ConversationsFacade.h"
#include "core/base/Metrics.h"
#include "common/runtime/AppRuntime.h"
#include "common/PbrCompat.h"
#include "feature/presenters/DeliveryNoticePlan.h"
#include "feature/presenters/GroupEventText.h"
#include "feature/presenters/HomeToday.h"
#include "feature/presenters/StrangerChat.h"
#include "foundation/i18n/LocalizationService.h"
#include "lib/delivery/ChatPayloadCodec.h"
#include "lib/delivery/ChatPayloadValidator.h"
#include "lib/messaging/AtAiParser.h"
#include "lib/messaging/QuoteReply.h"
#include "lib/messaging/DeleteForEveryone.h"
#include "lib/messaging/EditMessage.h"
#include "lib/delivery/ReactionTypes.h"
#include "core/types/EmojiKey.h"
#include "feature/presenters/SessionListText.h"
#include "foundation/platform/ILocalNotifier.h"
#include "common/Utilities.h"
#include "lib/conversation/GroupRosterSync.h"
#include "lib/conversation/GroupTypes.h"
#include "core/people/AvatarGlyph.h"
#include "core/people/ContactIdentity.h"
#include "lib/delivery/DirectChatTargetFromContact.h"
#include "core/people/PeerDisplayLabel.h"

#include <algorithm>
#include <chrono>
#include <map>
#include <set>
#include <utility>

namespace pbr {

std::string ChatSessionKindName(const Thread& thread) {
  switch (thread.kind) {
    case ThreadKind::Ai:
      return "ai";
    case ThreadKind::Group:
      return "group";
    case ThreadKind::Direct:
      return thread.channel == ThreadChannel::E2e ? "private" : "public";
  }
  return "public";
}

GroupMemberRow BuildGroupMemberRow(const GroupRosterMember& member, const std::optional<Contact>& contact,
                                   const bool unreachable, const std::string& card_nickname) {
  GroupMemberRow row;
  row.identity = member.member_identity;
  row.stable_id = contact ? ContactAvatarStableId(*contact) : member.member_identity;
  row.is_owner = member.role == MemberRole::Owner;
  row.is_admin = member.role == MemberRole::Admin;
  row.unreachable = unreachable;
  if (contact) {
    row.contact_id = contact->id;
    row.title = FormatContactTitle(*contact);
  }
  if (row.title.empty()) {
    row.title = card_nickname;
  }
  if (row.title.empty()) {
    row.title = ShortPersonId(member.member_identity);
  }
  return row;
}

std::optional<GroupMemberRow> BuildInvitedRow(const PendingGroupInvite& invite,
                                              const std::unordered_set<std::string>& roster_identities,
                                              const std::optional<Contact>& contact, const int64_t now_ms,
                                              const std::string& card_nickname) {
  if (roster_identities.count(invite.invitee_identity) > 0) {
    return std::nullopt;
  }
  GroupRosterMember as_member;
  as_member.member_identity = invite.invitee_identity;
  GroupMemberRow row = BuildGroupMemberRow(as_member, contact, false, card_nickname);
  row.invited = true;
  row.invited_stale = now_ms - invite.created_at > kInviteStaleAfterMs;
  return row;
}

void SortGroupMemberRows(std::vector<GroupMemberRow>& rows) {
  std::stable_sort(rows.begin(), rows.end(), [](const GroupMemberRow& a, const GroupMemberRow& b) {
    if (a.unreachable != b.unreachable) {
      return a.unreachable;
    }
    if (a.is_owner != b.is_owner) {
      return a.is_owner;
    }
    if (a.is_admin != b.is_admin) {
      return a.is_admin; // those who keep order next (G017)
    }
    return a.title < b.title;
  });
}

void FillGroupAccountability(std::vector<GroupMemberRow>& rows, const std::vector<GroupRosterMember>& roster,
                             const std::function<size_t(const std::string& account)>& removed_by) {
  std::unordered_map<std::string, size_t> added;
  std::unordered_map<std::string, std::string> adder_of;
  for (const GroupRosterMember& m : roster) {
    if (!m.added_by.empty() && m.added_by != m.member_identity) {
      ++added[m.added_by];
      adder_of[m.member_identity] = m.added_by;
    }
  }
  std::unordered_map<std::string, std::string> titles;
  for (const GroupMemberRow& row : rows) {
    titles[row.identity] = row.title;
  }
  for (GroupMemberRow& row : rows) {
    if (auto adder = adder_of.find(row.identity); adder != adder_of.end()) {
      row.added_by = adder->second;
      auto title = titles.find(adder->second);
      row.added_by_title = title != titles.end() ? title->second : ShortPersonId(adder->second);
    }
    if (auto count = added.find(row.identity); count != added.end()) {
      row.added_count = count->second;
    }
    row.removed_count = removed_by && !row.invited ? removed_by(row.identity) : 0;
  }
}

bool MayRemoveGroupMember(const GroupMemberRow& row, const MemberRole viewer_role, const GroupPreset preset) {
  const MemberRole target = row.is_owner ? MemberRole::Owner : row.is_admin ? MemberRole::Admin : MemberRole::Member;
  return !row.invited && GroupAllows(GroupAction::Remove, viewer_role, preset, target);
}

namespace {

/** G020 6: the bulk remedies for the person `row` is — remove whom they added, re-invite whom they removed. */
void AddBulkActions(GroupMemberTap& tap, const GroupMemberRow& row, const MemberRole viewer_role,
                    const GroupPreset preset) {
  if (row.invited) {
    return;
  }
  if (row.added_count > 0 && GroupAllows(GroupAction::Remove, viewer_role, preset, MemberRole::Member)) {
    tap.admin_actions.push_back(GroupMemberAction::RemoveEveryoneAdded);
  }
  if (row.removed_count > 0 && viewer_role == MemberRole::Owner) {
    tap.admin_actions.push_back(GroupMemberAction::ReinviteEveryoneRemoved);
  }
}

} // namespace

GroupMemberTap DecideGroupMemberTap(const GroupMemberRow& row, const bool is_self, const MemberRole viewer_role,
                                    const GroupPreset preset) {
  GroupMemberTap tap;
  if (is_self) {
    return tap;
  }
  tap.kind = GroupMemberTap::Kind::OpenProfile;
  if (viewer_role != MemberRole::Owner) {
    if (MayRemoveGroupMember(row, viewer_role, preset)) {
      tap.admin_actions.push_back(GroupMemberAction::Remove); // an admin removes members (G020)
    }
    AddBulkActions(tap, row, viewer_role, preset);
    return tap;
  }
  // A member already in the group needs no invite; resend only to someone still waiting or out of reach.
  if (row.IsContact() && (row.invited || row.unreachable)) {
    tap.admin_actions.push_back(GroupMemberAction::Reinvite);
    tap.reinvite_note = row.invited ? GroupReinviteNote::NotJoined : GroupReinviteNote::Unreachable;
  }
  if (!row.invited) {
    tap.admin_actions.push_back(row.is_admin ? GroupMemberAction::RemoveAdmin : GroupMemberAction::MakeAdmin);
    tap.admin_actions.push_back(GroupMemberAction::Remove);
  }
  AddBulkActions(tap, row, viewer_role, preset);
  return tap;
}

GroupInfoScreen BuildGroupInfoScreen(const GroupInfoFacts& facts) {
  GroupInfoScreen screen;
  screen.thread_id = facts.thread_id;
  screen.group_id = facts.group_id;
  screen.title = facts.title;
  screen.dissolved = facts.dissolved;
  screen.muted = facts.muted;
  screen.self_identity = facts.self_identity;
  if (facts.dissolved) {
    return screen; // G016: the name, "Group dissolved" and mute; nobody left to list, call or leave
  }
  screen.is_owner = facts.is_owner;
  screen.member_count = static_cast<int>(facts.members.size());
  std::vector<GroupMemberRow> rows = facts.members;
  SortGroupMemberRows(rows);
  // The owner heads the card (the full list keeps the unreachable first, for the owner to re-invite).
  std::stable_partition(rows.begin(), rows.end(), [](const GroupMemberRow& row) { return row.is_owner; });
  if (rows.size() > kGroupInfoPreviewMembers) {
    rows.resize(kGroupInfoPreviewMembers);
  }
  screen.preview = std::move(rows);
  screen.show_members = true;
  screen.show_calls = true;
  screen.show_rename = true;
  const MemberRole role = facts.is_owner ? MemberRole::Owner : facts.viewer_role;
  screen.rename_for_everyone = GroupAllows(GroupAction::Rename, role, facts.preset);
  screen.show_restore_name = facts.has_local_title;
  screen.show_add_member = GroupAllows(GroupAction::Invite, role, facts.preset);
  screen.show_preset = true;
  screen.preset_editable = GroupAllows(GroupAction::SetPreset, role, facts.preset);
  screen.preset = facts.preset;
  screen.show_leave = true;
  screen.show_dissolve = facts.is_owner;
  screen.show_invite_link = ShowsInviteLink(role, facts.preset);
  if (ListsGroupLinks(role, facts.preset) && !facts.links.empty()) {
    std::map<std::string, std::string> names;
    for (const GroupMemberRow& member : facts.members) {
      names[member.identity] = member.title;
    }
    screen.links = BuildGroupLinkRows(
        facts.links,
        [&names](const std::string& account) {
          auto found = names.find(account);
          return found != names.end() ? found->second : ShortPersonId(account);
        },
        facts.self_identity, facts.now_ms);
    screen.show_links = true;
  }
  return screen;
}

bool MyReactionActive(const std::vector<ThreadMessage>& messages, const std::string& message_id,
                      const std::string& emoji_key) {
  int64_t latest_order = -1;
  bool active = false;
  for (const ThreadMessage& message : messages) {
    if (message.content_type != ChatContentType::Annotation || message.sender_contact_id != kLocalSelfContactId ||
        !message.target_message_id || *message.target_message_id != message_id) {
      continue;
    }
    std::string annotation_type = kAnnotationTypeReaction;
    std::string value = message.text;
    if (auto fields = ChatPayloadCodec::DecodeAnnotationJson(message.payload_json)) {
      annotation_type = fields->annotation_type;
      value = fields->value.empty() ? message.text : fields->value;
    }
    if (!IsReactionAnnotationType(annotation_type) || NormalizeEmojiKey(value) != emoji_key) {
      continue;
    }
    if (message.display_order >= latest_order) {
      latest_order = message.display_order;
      active = annotation_type == kAnnotationTypeReaction;
    }
  }
  return active;
}

const char* CloseChatPlanKindName(const CloseChatPlan::Kind kind) {
  switch (kind) {
    case CloseChatPlan::Kind::Delete:
      return "delete";
    case CloseChatPlan::Kind::DeleteAi:
      return "delete_ai";
    case CloseChatPlan::Kind::Leave:
      return "leave";
    case CloseChatPlan::Kind::Dismiss:
      return "dismiss";
    case CloseChatPlan::Kind::LeaveAsOwner:
      return "leave_as_owner";
    case CloseChatPlan::Kind::Dissolve:
      return "dissolve";
  }
  return "?";
}

ChatPresenter::ChatPresenter() {
  redirectLogger("ChatPresenter");
}

void ChatPresenter::BindFacade(ConversationsFacade* facade) {
  if (facade != facade_) {
    AbortForward(); // the messaging it sends through is gone or replaced
  }
  facade_ = facade;
  facade_ports_.reset();
  prefs_.reset();
}

void ChatPresenter::BindCallbacks(Callbacks callbacks) {
  callbacks_ = std::move(callbacks);
}

void ChatPresenter::ResetForNewProfile() {
  AbortForward();
  prefs_.reset();
  showing_archived_ = false;
  showing_archived_ai_ = false;
  resent_ids_.clear();
}

const std::unordered_map<std::string, ThreadLocalPrefs>& ChatPresenter::AllPrefs() {
  static const std::unordered_map<std::string, ThreadLocalPrefs> kUnavailable;
  if (!prefs_ && facade_) {
    auto listed = facade_->ListThreadLocalPrefs();
    if (!listed) {
      // Not cached: an empty cache would make every thread look default, and the next write would put
      // those defaults over the thread's stored row. Read again next time instead.
      return kUnavailable;
    }
    prefs_.emplace();
    for (ThreadLocalPrefs& prefs : *listed) {
      const std::string id = prefs.thread_id;
      prefs_->emplace(id, std::move(prefs));
    }
  }
  return prefs_ ? *prefs_ : kUnavailable;
}

std::optional<ThreadLocalPrefs> ChatPresenter::PrefsOf(const std::string& thread_id) {
  if (!facade_) {
    return std::nullopt;
  }
  const auto& all = AllPrefs();
  if (!prefs_) {
    auto one = facade_->GetThreadLocalPrefs(thread_id);
    if (!one) {
      return std::nullopt;
    }
    return *one;
  }
  if (const auto it = all.find(thread_id); it != all.end()) {
    return it->second;
  }
  ThreadLocalPrefs prefs;
  prefs.thread_id = thread_id;
  return prefs;
}

bool ChatPresenter::StorePrefs(const ThreadLocalPrefs& prefs) {
  if (!facade_ || !facade_->SetThreadLocalPrefs(prefs)) {
    return false;
  }
  if (prefs_) {
    (*prefs_)[prefs.thread_id] = prefs;
  }
  return true;
}

void ChatPresenter::UpdatePrefs(const std::string& thread_id, const std::function<void(ThreadLocalPrefs&)>& change) {
  std::optional<ThreadLocalPrefs> prefs = PrefsOf(thread_id);
  if (prefs) {
    change(*prefs);
  }
  if (!prefs || !StorePrefs(*prefs)) {
    if (callbacks_.prefs_failed) {
      callbacks_.prefs_failed();
    }
    Changed();
    return;
  }
  Refresh();
}

ChatListBucket ClassifyForList(const bool is_ai, const bool listed, const bool archived, const bool showing_archived,
                               const bool showing_archived_ai) {
  if (is_ai) {
    // An AI thread with no readable content yet (not `listed`) shows nowhere until its first message.
    return listed && archived == showing_archived_ai ? ChatListBucket::Ai : ChatListBucket::Hidden;
  }
  return archived == showing_archived ? ChatListBucket::Human : ChatListBucket::Hidden;
}

ArchiveViews ResolveArchiveViews(const std::vector<ArchiveItem>& items, const bool showing_archived,
                                 const bool showing_archived_ai) {
  ArchiveViews views;
  for (const ArchiveItem& item : items) {
    if (!item.archived) {
      continue;
    }
    if (!item.is_ai) {
      ++views.archived_count;
    } else if (item.listed) { // an unlisted AI thread is not shown, so not counted
      ++views.archived_count_ai;
    }
  }
  views.showing_archived = showing_archived && views.archived_count > 0;
  views.showing_archived_ai = showing_archived_ai && views.archived_count_ai > 0;
  return views;
}

void ChatPresenter::Refresh() {
  ChatListScreen next;
  next.showing_archived = showing_archived_;
  next.showing_archived_ai = showing_archived_ai_;
  auto threads = facade_ ? facade_->ListThreads() : Roe<std::vector<Thread>>(Error("Messaging not ready"));
  if (!threads) {
    list_ = std::move(next);
    Changed();
    return;
  }
  const auto& prefs = AllPrefs();
  const auto prefs_of = [&prefs](const Thread& thread) -> ThreadLocalPrefs {
    const auto it = prefs.find(thread.id);
    return it == prefs.end() ? ThreadLocalPrefs{} : it->second;
  };
  std::vector<Thread> sorted = std::move(*threads);
  std::stable_sort(sorted.begin(), sorted.end(), [&prefs_of](const Thread& a, const Thread& b) {
    return SessionSortsBefore(prefs_of(a).pinned_at, a.updated_at, prefs_of(b).pinned_at, b.updated_at);
  });
  std::vector<ArchiveItem> items;
  items.reserve(sorted.size());
  for (const Thread& thread : sorted) {
    items.push_back({thread.kind == ThreadKind::Ai, thread.listed, prefs_of(thread).archived});
  }
  const ArchiveViews views = ResolveArchiveViews(items, showing_archived_, showing_archived_ai_);
  next.archived_count = views.archived_count;
  next.archived_count_ai = views.archived_count_ai;
  next.showing_archived = showing_archived_ = views.showing_archived; // the last archived one left: back to the list
  next.showing_archived_ai = showing_archived_ai_ = views.showing_archived_ai;
  const std::string active_id = facade_->ActiveThreadId();
  const int64_t now_ms = util::NowUnixMs();
  const std::map<std::string, int> mentions = facade_->MentionCounts();
  std::string local_account;
  if (auto identity = facade_->GetIdentity()) {
    local_account = identity->account_id;
  }
  for (const Thread& thread : sorted) {
    const ThreadLocalPrefs thread_prefs = prefs_of(thread);
    // Each list has its own archive view: an archived AI thread never reaches `rows`, a human one never `ai_rows`.
    const ChatListBucket bucket = ClassifyForList(thread.kind == ThreadKind::Ai, thread.listed, thread_prefs.archived,
                                                  next.showing_archived, next.showing_archived_ai);
    if (bucket == ChatListBucket::Hidden) {
      continue;
    }
    ChatSessionRow row;
    row.id = thread.id;
    const PeerDisplayLabel label = facade_->ResolveThreadLabel(thread);
    row.from_stranger = IsStrangerChat(thread.kind, label);
    row.title = row.from_stranger ? StrangerChatTitle(label) : label.title;
    // The stored default AI title is English; the renderer shows it in the UI language.
    row.title_is_default_ai = thread.kind == ThreadKind::Ai && row.title == "New chat";
    std::string preview_icon;
    const std::string text = GroupEventPreviewOr(thread, local_account, preview_icon);
    // A new thread has no preview yet; an empty second line would collapse the row, so say so in words.
    SessionPreviewShown preview = ResolveSessionPreview(
        SessionPreviewLine(callbacks_.prose ? callbacks_.prose(text) : text), Tr("sidebar.preview_empty"));
    row.preview = std::move(preview.text);
    row.preview_empty = preview.placeholder;
    row.preview_icon = std::move(preview_icon);
    row.kind = ChatSessionKindName(thread);
    row.unread_count = thread.unread_count;
    row.unread_dot = SessionShowsUnreadDot(thread.unread_count, thread_prefs.marked_unread);
    if (const auto it = mentions.find(thread.id); it != mentions.end() && it->second > 0) {
      row.mentioned = true;
      row.mention_count = it->second;
    }
    row.pinned = thread_prefs.pinned_at != 0;
    row.muted = ThreadIsMuted(thread_prefs.muted_until, now_ms);
    row.date_label = SessionDateLabel(thread.updated_at, now_ms);
    row.updated_at = thread.updated_at;
    row.active = thread.id == active_id;
    {
      const AvatarGlyph glyph = MakeAvatarGlyph(row.from_stranger ? label.title : row.title, label.stable_id);
      row.avatar_letter = glyph.letter;
      row.avatar_tone = glyph.tone;
    }
    if (thread.kind == ThreadKind::Direct && label.contact_id) {
      row.contact_id = *label.contact_id;
      row.icon_path = facade_->ContactIconPath(*label.contact_id);
      // Kenneth 2026-11-04: a blocked person's chat must be findable again to unblock them.
      if (auto contact = facade_->GetContact(*label.contact_id); contact && *contact) {
        row.blocked = (*contact)->trust == TrustLevel::Blocked;
      }
    }
    // AI conversations live on the AI 助手 page, not the 聊天 list; an AI thread with no readable content yet
    // (not `listed`) shows nowhere until its first message. Human chats stay in `rows`.
    if (thread.kind == ThreadKind::Ai) {
      // An AI conversation never carries an "unread" badge: its answer is to your own question, read as it arrives,
      // not a message from someone else waiting to be seen (Kenneth 2026-11-05).
      row.unread_count = 0;
      row.unread_dot = false;
      next.ai_rows.push_back(std::move(row));
    } else {
      next.rows.push_back(std::move(row));
    }
  }
  list_ = std::move(next);
  Changed();
}

void ChatPresenter::Changed() {
  if (callbacks_.on_changed) {
    callbacks_.on_changed();
  }
}

bool ChatPresenter::SelectThread(const std::string& thread_id) {
  opened_at_mention_.reset();
  if (forward_selection_.Active() && forward_selection_.Thread() != thread_id) {
    forward_selection_.Clear(); // choosing messages ends with the chat it was in
  }
  if (!facade_) {
    return false;
  }
  // Read before opening: opening reads the chat, which drops its mention marker.
  std::optional<std::string> mention = facade_->OldestMention(thread_id);
  if (!facade_->OpenThread(thread_id)) {
    return false;
  }
  opened_at_mention_ = std::move(mention);
  // Opening a chat reads it: a dot set by "Mark as unread" goes with the unread count.
  if (std::optional<ThreadLocalPrefs> prefs = PrefsOf(thread_id); prefs && prefs->marked_unread) {
    prefs->marked_unread = false;
    (void)StorePrefs(*prefs);
  }
  ILocalNotifier::Instance().ClearForThread(thread_id);
  facade_->MaybeTailSync(thread_id);
  return true;
}

void ChatPresenter::ShowHome() {
  if (facade_) {
    facade_->ClearActiveThread();
  }
  Refresh();
}

void ChatPresenter::ToggleArchivedAi() {
  showing_archived_ai_ = !showing_archived_ai_;
  Refresh();
}

void ChatPresenter::ToggleArchived() {
  showing_archived_ = !showing_archived_;
  Refresh();
}

NoticeTell ChatPresenter::ApplyDeliveryNotice(const DeliveryNotice& notice) {
  return ApplyDeliveryNoticeTo(facade_ ? facade_->ThreadStore() : nullptr, notice, util::NowUnixMs());
}

std::optional<std::string> ChatPresenter::ResentTurnedRed(const std::string& thread_id,
                                                          const std::vector<std::string>& red_ids) const {
  return FirstResentTurnedRed(resent_ids_, thread_id, red_ids);
}

void ChatPresenter::ForgetDeliveredResends() {
  if (!resent_ids_.empty()) {
    pbr::ForgetDeliveredResends(facade_ ? facade_->ThreadStore() : nullptr, resent_ids_);
  }
}

SendMark ChatPresenter::SendMarkOf(const ThreadMessage& message, const int64_t now_ms,
                                   std::optional<int64_t>& next_change,
                                   const std::optional<std::vector<int64_t>>& group_others) const {
  if (!facade_ || !MayShowSendMark(message)) {
    return SendMark::None;
  }
  const bool no_recipients = group_others && !GroupRowHadRecipients(*group_others, message.timestamp);
  const std::optional<int64_t> started = facade_->SendStartedMs(message.id);
  NoteMarkChange(next_change, message, started, now_ms, no_recipients);
  const SendMark own = MarkOf(message, started, now_ms, no_recipients);
  if (own != SendMark::None) {
    return own;
  }
  // An edited message of ours shows its edit's send (DEV/PLAN-message-edit.md 9a): a clock while it is being sent, the
  // red mark when it did not go out (a tap sends the edit again).
  if (const std::optional<std::string> edit_id = EditRowIdOf(message)) {
    auto edit_row = facade_->GetMessage(message.thread_id, *edit_id);
    if (edit_row && *edit_row) {
      const std::optional<int64_t> edit_started = facade_->SendStartedMs(*edit_id);
      NoteEditMarkChange(next_change, **edit_row, edit_started, now_ms);
      return EditSendMark(**edit_row, edit_started, now_ms);
    }
  }
  return SendMark::None;
}

bool ChatPresenter::SendHeld(const std::string& thread_id) const {
  return facade_ != nullptr && !thread_id.empty() && facade_->ChatSendHeld(thread_id);
}

SendMarkTap ChatPresenter::TapSendMark(const std::string& thread_id, const std::string& message_id) {
  return TapSendMarkWith(thread_id, message_id, /*offer_fix=*/true);
}

SendMarkTap ChatPresenter::ResendAfterCardUpdate(const std::string& thread_id, const std::string& message_id) {
  return TapSendMarkWith(thread_id, message_id, /*offer_fix=*/false);
}

SendAdvice ChatPresenter::SendAdviceOf(const std::string& thread_id, const std::string& message_id) {
  if (!facade_ || thread_id.empty() || message_id.empty()) {
    return SendAdvice::None;
  }
  SendMarkTapFacts facts;
  if (auto row = facade_->GetMessage(thread_id, message_id); row && *row) {
    facts.row = **row;
  }
  if (auto thread = facade_->GetThread(thread_id); thread && *thread) {
    facts.thread = **thread;
  }
  if (!facts.row || !facts.thread) {
    return SendAdvice::None;
  }
  if (TapSendsEdit(*facts.row, message_id)) {
    return SendAdvice::None; // the tap resends the edit: it never offers a card update (same order as TapSendMarkWith)
  }
  facts.started_ms = facade_->SendStartedMs(message_id);
  facts.now_ms = util::NowUnixMs();
  FillGuidanceFacts(thread_id, message_id, facts);
  return AdviceOf(DecideSendMarkTap(facts));
}

std::optional<std::string> ChatPresenter::TapSendsEdit(const ThreadMessage& row, const std::string& message_id) {
  return EditResentByTap(row, facade_->SendStartedMs(message_id), util::NowUnixMs());
}

void ChatPresenter::FillGuidanceFacts(const std::string& thread_id, const std::string& message_id,
                                      SendMarkTapFacts& facts) {
  if (!facts.thread || facts.thread->kind != ThreadKind::Direct) {
    return;
  }
  facts.failure = SendFailureReasonOf(thread_id, message_id);
  if (!facts.thread->participant_contact_ids.empty() && !facts.thread->participant_contact_ids.front().empty()) {
    const std::string& contact_id = facts.thread->participant_contact_ids.front();
    if (auto contact = facade_->GetContact(contact_id); contact && *contact) {
      facts.peer_contact_id = contact_id;
    }
  }
}

SendMarkTap ChatPresenter::TapSendMarkWith(const std::string& thread_id, const std::string& message_id,
                                           const bool offer_fix) {
  if (!facade_ || thread_id.empty() || message_id.empty()) {
    return {};
  }
  SendMarkTapFacts facts;
  if (auto row = facade_->GetMessage(thread_id, message_id); row && *row) {
    facts.row = **row;
  }
  if (auto thread = facade_->GetThread(thread_id); thread && *thread) {
    facts.thread = **thread;
  }
  if (!facts.row || !facts.thread) {
    return {}; // gone: a second tap after the row was taken away
  }
  // The mark of an edited message of ours is its edit's: a tap sends that edit again (same words, same send time).
  if (const std::optional<std::string> edit_id = TapSendsEdit(*facts.row, message_id)) {
    std::optional<ThreadMessage> edit_row;
    if (auto row = facade_->GetMessage(thread_id, *edit_id); row && *row) {
      edit_row = **row;
    }
    SendMarkTap tap = DecideEditResendTap(edit_row, *facts.thread, facade_->SendStartedMs(*edit_id), util::NowUnixMs());
    if (tap.kind == SendMarkTap::Kind::Resent) {
      auto resent = facade_->ResendEdit(thread_id, message_id);
      if (!resent) {
        tap.kind = SendMarkTap::Kind::SendFailed;
        tap.error = resent.error();
      } else {
        tap.new_id = resent->id;
        tap.old_removed = true;
      }
    }
    return tap;
  }
  facts.started_ms = facade_->SendStartedMs(message_id);
  facts.now_ms = util::NowUnixMs();
  facts.offer_fix = offer_fix;
  FillGuidanceFacts(thread_id, message_id, facts);
  if (const auto others = GroupOthersJoinedAt(thread_id)) {
    facts.no_recipients = !GroupRowHadRecipients(*others, facts.row->timestamp);
  }
  // B236: the message itself goes again (ResendSameMessage, started by the caller): never a new copy beside it.
  return DecideSendMarkTap(facts);
}

std::optional<SendFailure> ChatPresenter::SendFailureReasonOf(const std::string& thread_id,
                                                              const std::string& message_id) {
  if (!facade_ || thread_id.empty() || message_id.empty()) {
    return std::nullopt;
  }
  auto thread = facade_->GetThread(thread_id);
  const bool group_thread = thread && *thread && (*thread)->kind == ThreadKind::Group;
  auto row = facade_->GetMessage(thread_id, SendFailureRowId(message_id, ""));
  return SendFailureReason(row ? *row : std::nullopt, group_thread);
}

std::string ChatPresenter::GroupEventPreviewOr(const Thread& thread, const std::string& local_account,
                                               std::string& icon) {
  // The latest row is a system line stored in English (a joined invitation, a blocked inviter, a rotate notice):
  // the same words as its transcript line, in the UI language. Only a System row: a person may type these words.
  if (StoredSystemLineText(thread.preview)) {
    auto page = facade_->GetMessagesPage(thread.id, std::nullopt, 1);
    if (page && !page->empty() && page->back().content_type == ChatContentType::System) {
      if (auto line = StoredSystemLineText(page->back().text)) {
        return *line;
      }
    }
  }
  // A call summary's stored stand-in text ("Voice call"): the transcript's words. Only a System row maps.
  if (IsStoredCallPreview(thread.preview)) {
    auto page = facade_->GetMessagesPage(thread.id, std::nullopt, 1);
    if (page && !page->empty()) {
      if (auto call = StoredCallPreview(page->back())) {
        icon = std::move(call->icon);
        return std::move(call->text);
      }
    }
  }
  // A group whose latest row is a membership line previews the same words as its transcript shows (the stored
  // preview is the English text). Only a preview that is such a text costs a read of the latest message.
  if (thread.kind != ThreadKind::Group || !IsStoredGroupEventText(thread.preview)) {
    return thread.preview;
  }
  auto page = facade_->GetMessagesPage(thread.id, std::nullopt, 1);
  if (!page || page->empty()) {
    return thread.preview;
  }
  ConversationsFacade* facade = facade_;
  const auto line = GroupEventText(
      page->back(), [facade](const std::string& account) { return facade->MemberPublicNameOf(account); },
      local_account);
  return line ? *line : thread.preview;
}

void ChatPresenter::SetPinned(const std::string& thread_id, const bool pinned) {
  if (pinned && facade_) {
    facade_->KeepThreadListed(thread_id);
  }
  UpdatePrefs(thread_id, [pinned](ThreadLocalPrefs& prefs) { prefs.pinned_at = pinned ? util::NowUnixMs() : 0; });
}

void ChatPresenter::Mute(const std::string& thread_id, const SessionMuteChoice choice) {
  UpdatePrefs(thread_id,
              [choice](ThreadLocalPrefs& prefs) { prefs.muted_until = MutedUntilFor(choice, util::NowUnixMs()); });
}

void ChatPresenter::Unmute(const std::string& thread_id) {
  UpdatePrefs(thread_id, [](ThreadLocalPrefs& prefs) {
    prefs.muted_until = 0;
    prefs.mute_mentions = false; // a mute's own setting: the next mute starts with mentions alerting
  });
}

void ChatPresenter::SetMuteMentions(const std::string& thread_id, const bool mute) {
  UpdatePrefs(thread_id, [mute](ThreadLocalPrefs& prefs) { prefs.mute_mentions = mute; });
}

void ChatPresenter::AskBeforeSharingAi(const std::string& thread_id) {
  if (!facade_ || !facade_->ClearSharedAiConfirmed(thread_id)) {
    if (callbacks_.prefs_failed) {
      callbacks_.prefs_failed();
    }
    Changed();
    return;
  }
  ForgetCachedPrefs(); // the facade wrote the stored row, not the cache
  Refresh();
}

void ChatPresenter::SetArchived(const std::string& thread_id, const bool archived) {
  UpdatePrefs(thread_id, [archived](ThreadLocalPrefs& prefs) { prefs.archived = archived; });
}

void ChatPresenter::MarkUnread(const std::string& thread_id) {
  // A mark, not a message count: the row shows a dot and keeps its place in the list.
  UpdatePrefs(thread_id, [](ThreadLocalPrefs& prefs) { prefs.marked_unread = true; });
}

void ChatPresenter::MarkRead(const std::string& thread_id) {
  if (facade_) {
    facade_->MarkThreadRead(thread_id);
  }
  UpdatePrefs(thread_id, [](ThreadLocalPrefs& prefs) { prefs.marked_unread = false; });
}

Roe<std::string> ChatPresenter::AddPeerToContacts(const std::string& peer_id) {
  if (!facade_ || peer_id.empty()) {
    return Error("chat.error.add_contact_failed");
  }
  mesh::DirectoryHit hit;
  if (auto shadow = facade_->GetDirectoryShadow(peer_id)) {
    hit = *shadow;
  } else {
    hit.hit_id = peer_id;
    if (peer_id.rfind("account:", 0) == 0) {
      hit.account_id = peer_id;
      hit.ids = {{mesh::ContactIdKind::Account, peer_id, true}};
    } else {
      hit.ids = {{mesh::ContactIdKind::PeerId, peer_id, false}};
    }
  }
  auto created = facade_->AddContactFromDirectoryHit(hit);
  if (!created) {
    return Error("chat.error.add_contact_failed");
  }
  if (hit.nickname.empty()) {
    facade_->EnsureDirectoryLookup(peer_id); // the hit fills the nickname in when it arrives
  }
  const bool carries_keys = (hit.signing_public_key_b64 && !hit.signing_public_key_b64->empty()) ||
                            (hit.kem_public_key_b64 && !hit.kem_public_key_b64->empty());
  if (carries_keys && (!hit.account_id || hit.account_id->empty())) {
    return Error("chat.error.directory_missing_account");
  }
  facade_->RegisterPeerKeysFromDirectory(hit);
  facade_->RegisterContactDirectEndpoints(*created);
  // The direct chat with a stranger (no participants) belongs to the new contact from now on.
  ThreadChannel channel = ThreadChannel::E2ePublic;
  if (auto active = facade_->GetActiveThread(); active && active->kind == ThreadKind::Direct) {
    channel = active->channel;
  }
  (void)facade_->FindOrCreateDirectThread(created->id, channel);
  facade_->NotifyThreadChanged();
  return created->id;
}

Roe<std::string> ChatPresenter::BlockStranger(const std::string& peer_id) {
  auto added = AddPeerToContacts(peer_id);
  if (!added) {
    return added;
  }
  // The add and the block are two writes to the same store: a failed block is retried once, and if it still fails the
  // user is told the person was added but not blocked (there is no contact removal on this facade to roll back with).
  auto set = facade_->SetContactTrust(*added, TrustLevel::Blocked);
  if (!set) {
    set = facade_->SetContactTrust(*added, TrustLevel::Blocked);
  }
  if (!set) {
    return Error("block stranger: added but not blocked").WithUser(Tr("chat.block.added_not_blocked"));
  }
  return added;
}

ChatGroupSheet ChatPresenter::GroupSheetOf(const std::string& group_id) {
  ChatGroupSheet sheet;
  if (!facade_ || facade_->IsGroupDissolved(group_id)) {
    return sheet; // an ended group has no owner to act and no one to remove (G016)
  }
  std::string local_identity;
  if (auto identity = facade_->GetIdentity()) {
    local_identity = identity->account_id;
  }
  // The engine decides by the group's recorded owner; the roster's role column can disagree.
  if (auto owner = facade_->IsLocalOwner(group_id)) {
    sheet.is_owner = *owner;
  }
  sheet.owner_unreachable = facade_->IsOwnerUnreachable(group_id);
  if (auto preset = facade_->GroupPresetOf(group_id)) {
    sheet.preset = *preset;
  }
  const MemberRole role =
      sheet.is_owner ? MemberRole::Owner : facade_->LocalGroupRole(group_id).value_or(MemberRole::Member);
  sheet.may_rename_for_everyone = GroupAllows(GroupAction::Rename, role, sheet.preset);
  if (!sheet.is_owner) {
    return sheet;
  }
  for (const std::string& identity : facade_->ListUnreachableMembers(group_id)) {
    if (identity == local_identity) {
      continue;
    }
    std::string name;
    if (auto contact = facade_->FindContactByIdentity(identity, mesh::ContactIdKind::Account); contact && *contact) {
      name = (*contact)->display_name.empty() ? (*contact)->server_nickname : (*contact)->display_name;
    }
    sheet.unreachable_members.emplace_back(identity, name.empty() ? identity : name);
  }
  return sheet;
}

GroupInfoScreen ChatPresenter::GroupInfoOf(const std::string& thread_id) {
  if (!facade_) {
    return {};
  }
  auto thread = facade_->GetThread(thread_id);
  if (!thread || !*thread || (*thread)->kind != ThreadKind::Group || !(*thread)->group_id) {
    return {};
  }
  GroupInfoFacts facts;
  facts.thread_id = thread_id;
  facts.group_id = *(*thread)->group_id;
  facts.title = facade_->ResolveThreadLabel(**thread).title;
  facts.has_local_title = !(*thread)->local_title.empty();
  facts.dissolved = facade_->IsGroupDissolved(facts.group_id);
  if (std::optional<ThreadLocalPrefs> prefs = PrefsOf(thread_id)) {
    facts.muted = ThreadIsMuted(prefs->muted_until, util::NowUnixMs());
  }
  if (facts.dissolved) {
    return BuildGroupInfoScreen(facts);
  }
  if (auto owner = facade_->IsLocalOwner(facts.group_id)) {
    facts.is_owner = *owner; // the engine decides by the group's recorded owner, as everywhere else
  }
  facts.viewer_role = facade_->LocalGroupRole(facts.group_id).value_or(MemberRole::Member);
  if (auto preset = facade_->GroupPresetOf(facts.group_id)) {
    facts.preset = *preset;
  }
  if (auto identity = facade_->GetIdentity()) {
    facts.self_identity = identity->account_id;
  }
  const std::vector<std::string> unreachable_list = facade_->ListUnreachableMembers(facts.group_id);
  const std::unordered_set<std::string> unreachable(unreachable_list.begin(), unreachable_list.end());
  if (auto roster = facade_->ListGroupRoster(facts.group_id)) {
    for (const GroupRosterMember& member : *roster) {
      if (member.member_identity.empty()) {
        continue;
      }
      // This device's row: its account id (the demo app's groups store the local self id instead).
      if (member.member_identity == facts.self_identity || member.member_identity == kLocalSelfContactId) {
        facts.self_identity = member.member_identity;
        GroupMemberRow self = BuildGroupMemberRow(member, std::nullopt, false);
        self.title = Tr("people_picker.you");
        facts.members.push_back(std::move(self));
        continue;
      }
      std::optional<Contact> contact;
      if (!member.contact_id.empty()) {
        if (auto loaded = facade_->GetContact(member.contact_id); loaded && *loaded) {
          contact = **loaded;
        }
      }
      if (!contact) {
        if (auto found = facade_->FindContactByIdentity(member.member_identity, mesh::ContactIdKind::Account);
            found && *found) {
          contact = **found;
        }
      }
      const std::string nickname = contact ? std::string() : facade_->KeptCardNickname(member.member_identity);
      facts.members.push_back(
          BuildGroupMemberRow(member, contact, unreachable.count(member.member_identity) > 0, nickname));
    }
  }
  facts.links = facade_->GroupInviteLinks(facts.group_id);
  facts.now_ms = util::NowUnixMs();
  return BuildGroupInfoScreen(facts);
}

Roe<GroupLinkRow> ChatPresenter::InviteLinkFor(const std::string& group_id) {
  if (!facade_) {
    return Error(Tr("chat.group.err.generic"));
  }
  if (std::optional<GroupLinkRow> ours = facade_->OwnInviteLink(group_id)) {
    return *ours;
  }
  auto made = facade_->MakeInviteLink(group_id);
  if (!made) {
    log().warning << "MakeInviteLink failed: " << made.error().message;
    return Error(GroupActionFailureText(made.error()));
  }
  auto local = facade_->GetIdentity();
  return GroupLinkRow{.link_id = made->link_id,
                      .maker = local ? local->account_id : std::string(),
                      .expires_at = made->expires_at,
                      .max_uses = made->max_uses,
                      .text = made->text,
                      .can_revoke = true};
}

Roe<void> ChatPresenter::RevokeInviteLink(const std::string& group_id, const std::string& link_id) {
  if (!facade_) {
    return Error(Tr("chat.group.err.generic"));
  }
  if (auto revoked = facade_->RevokeInviteLink(group_id, link_id); !revoked) {
    log().warning << "RevokeInviteLink failed: " << revoked.error().message;
    return Error(GroupActionFailureText(revoked.error()));
  }
  return {};
}

std::string GroupActionFailureText(const Error& error) {
  if (error.message == group_roster_sync::kGroupDissolvedError) {
    return Tr(group_roster_sync::kGroupDissolvedError);
  }
  if (error.message == kGroupFullError) {
    return Tr("chat.group.err.full");
  }
  if (error.message == "Group title required") {
    return Tr("chat.group.title_required");
  }
  if (error.message.rfind("Only the group owner", 0) == 0) {
    return Tr("chat.group.err.owner_only");
  }
  for (const char* key :
       {kGroupInviteNotAllowedError, kGroupInviteRemovedError, kGroupAlreadyMemberError, kGroupRenameNotAllowedError,
        kGroupLinkNotAllowedError, kGroupLinkRevokeNotAllowedError, kGroupLinkGoneError}) {
    if (error.message == key) {
      return Tr(key);
    }
  }
  return Tr("chat.group.err.generic");
}

Roe<void> ChatPresenter::SetThreadLocalTitle(const std::string& thread_id, const std::string& local_title) {
  if (!facade_) {
    return Error(Tr("chat.group.err.generic"));
  }
  if (auto saved = facade_->SetThreadLocalTitle(thread_id, local_title); !saved) {
    log().warning << "SetThreadLocalTitle failed: " << saved.error().message;
    return Error(GroupActionFailureText(saved.error()));
  }
  return {};
}

Roe<void> ChatPresenter::RenameGroupShared(const std::string& group_id, const std::string& title) {
  if (!facade_) {
    return Error(Tr("chat.group.err.generic"));
  }
  if (auto renamed = facade_->RenameGroupShared(group_id, title); !renamed) {
    log().warning << "RenameGroupShared failed: " << renamed.error().message;
    return Error(GroupActionFailureText(renamed.error()));
  }
  facade_->NotifyThreadChanged();
  return {};
}

Roe<void> ChatPresenter::SetGroupPreset(const std::string& group_id, const GroupPreset preset) {
  if (!facade_) {
    return Error(Tr("chat.group.err.generic"));
  }
  if (auto set = facade_->SetGroupPreset(group_id, preset); !set) {
    log().warning << "SetGroupPreset failed: " << set.error().message;
    return Error(GroupActionFailureText(set.error()));
  }
  facade_->NotifyThreadChanged();
  return {};
}

Roe<void> ChatPresenter::RemoveGroupMember(const std::string& group_id, const std::string& member_identity) {
  if (!facade_) {
    return Error(Tr("chat.group.err.generic"));
  }
  if (auto removed = facade_->RemoveMemberByIdentity(group_id, member_identity); !removed) {
    log().warning << "RemoveMemberByIdentity failed: " << removed.error().message;
    return Error(GroupActionFailureText(removed.error()));
  }
  facade_->NotifyThreadChanged();
  return {};
}

Roe<std::string> ChatPresenter::AddContactFromCard(const std::string& message_id) {
  const std::string thread_id = facade_ ? facade_->ActiveThreadId() : std::string();
  if (thread_id.empty() || message_id.empty()) {
    return Error("No contact card to add");
  }
  auto contact = facade_->AddContactFromCard(thread_id, message_id);
  if (!contact) {
    return contact.error();
  }
  return contact->id;
}

Roe<void> ChatPresenter::ShareContact(const std::string& thread_id, const std::string& contact_id) {
  if (!facade_ || thread_id.empty() || contact_id.empty()) {
    return Error("Nothing to share");
  }
  if (auto sent = facade_->ShareContact(thread_id, contact_id); !sent) {
    return sent.error();
  }
  return {};
}

Roe<void> ChatPresenter::ToggleReaction(const std::string& message_id, const std::string& emoji) {
  const std::string thread_id = facade_ ? facade_->ActiveThreadId() : std::string();
  const std::string key = NormalizeEmojiKey(emoji);
  if (thread_id.empty() || message_id.empty() || key.empty()) {
    return Error("No message to react to");
  }
  bool mine_active = false;
  if (auto page = facade_->GetMessagesPage(thread_id, std::nullopt, 500)) {
    mine_active = MyReactionActive(*page, message_id, key);
  }
  auto sent = mine_active ? facade_->ClearReaction(thread_id, message_id, key)
                          : facade_->SendReaction(thread_id, message_id, key);
  if (!sent) {
    return sent.error();
  }
  return {};
}

std::vector<ReactorRow> BuildReactorRows(const std::vector<TranscriptReaction>& reactions,
                                         const std::function<PeerDisplayLabel(const std::string& sender)>& resolve,
                                         const std::function<std::string(const std::string& sender)>& icon_of,
                                         const std::string& unknown_title) {
  std::vector<ReactorRow> rows;
  for (const TranscriptReaction& chip : reactions) {
    std::vector<ReactorRow> group;
    for (const std::string& sender : chip.senders) {
      ReactorRow row;
      row.emoji = chip.emoji;
      row.identity = sender;
      row.is_self = sender == kLocalSelfContactId;
      const PeerDisplayLabel label = resolve(sender);
      row.title = label.trust == PeerLabelTrust::RawId ? unknown_title : label.title;
      row.stable_id = label.stable_id.empty() ? sender : label.stable_id;
      row.icon_path = icon_of(sender);
      group.push_back(std::move(row));
    }
    std::stable_partition(group.begin(), group.end(), [](const ReactorRow& row) { return row.is_self; });
    rows.insert(rows.end(), std::make_move_iterator(group.begin()), std::make_move_iterator(group.end()));
  }
  return rows;
}

std::vector<ReactorRow> ChatPresenter::ReactorsOf(const std::string& message_id) {
  const std::string thread_id = facade_ ? facade_->ActiveThreadId() : std::string();
  if (thread_id.empty() || message_id.empty()) {
    return {};
  }
  auto message = facade_->GetMessage(thread_id, message_id);
  if (!message || !*message) {
    return {};
  }
  // Reactions come after their message: the transcript from it onward carries them all.
  for (const TranscriptRow& row : facade_->BuildTranscript(thread_id, (*message)->display_order)) {
    if (row.message.id != message_id) {
      continue;
    }
    const TranscriptFacts facts = facade_->TranscriptFactsFor();
    return BuildReactorRows(
        row.reactions, [this](const std::string& sender) { return facade_->ResolveSenderLabel(sender); },
        [&facts](const std::string& sender) { return facts.sender_icon ? facts.sender_icon(sender) : std::string(); },
        Tr("chat.reactions.unknown_member"));
  }
  return {};
}

bool ChatPresenter::MyReactionOn(const std::string& message_id, const std::string& emoji) {
  const std::string thread_id = facade_ ? facade_->ActiveThreadId() : std::string();
  const std::string key = NormalizeEmojiKey(emoji);
  if (thread_id.empty() || message_id.empty() || key.empty()) {
    return false;
  }
  auto page = facade_->GetMessagesPage(thread_id, std::nullopt, 500);
  return page && MyReactionActive(*page, message_id, key);
}

Roe<void> ChatPresenter::DeleteForMe(const std::string& message_id) {
  const std::string thread_id = facade_ ? facade_->ActiveThreadId() : std::string();
  if (thread_id.empty() || message_id.empty()) {
    return Error("No message to delete");
  }
  return facade_->DeleteMessageForMe(thread_id, message_id);
}

bool ChatPresenter::CanDeleteForEveryone(const std::string& message_id) {
  if (!facade_ || message_id.empty()) {
    return false;
  }
  auto thread = facade_->GetActiveThread();
  if (!thread || thread->kind == ThreadKind::Ai) {
    return false;
  }
  auto found = facade_->GetMessage(thread->id, message_id);
  return found && found->has_value() && pbr::CanDeleteForEveryone(**found);
}

void ChatPresenter::DeleteForEveryone(const std::string& message_id, std::function<void(Roe<void>)> done) {
  ConversationsFacade* facade = facade_;
  const std::string thread_id = facade ? facade->ActiveThreadId() : std::string();
  if (thread_id.empty() || message_id.empty()) {
    if (done) {
      done(Error("No message to delete"));
    }
    return;
  }
  // Sends a message and may call the relay: off the UI thread, answer from the reply.
  AppRuntime::PostWorkerAndReplyOnUI<Roe<void>>(
      WorkerLane::Normal,
      [facade, thread_id, message_id]() { return facade->DeleteMessageForEveryone(thread_id, message_id); },
      [alive = std::weak_ptr<int>(alive_), done = std::move(done)](Roe<void> result) {
        if (alive.lock() && done) {
          done(std::move(result));
        }
      });
}

bool ChatPresenter::CanEditMessage(const std::string& message_id) {
  if (!facade_ || message_id.empty()) {
    return false;
  }
  auto thread = facade_->GetActiveThread();
  if (!thread) {
    return false;
  }
  auto found = facade_->GetMessage(thread->id, message_id);
  return found && found->has_value() && pbr::CanEditMessage(**found, thread->kind, util::NowUnixMs());
}

std::optional<std::string> ChatPresenter::BeginEdit(const std::string& thread_id, const std::string& message_id,
                                                    const std::string& composer_text) {
  if (!facade_ || thread_id.empty() || message_id.empty()) {
    return std::nullopt;
  }
  auto thread = facade_->GetThread(thread_id);
  auto found = facade_->GetMessage(thread_id, message_id);
  if (!thread || !*thread || !found || !found->has_value() ||
      !pbr::CanEditMessage(**found, (*thread)->kind, util::NowUnixMs())) {
    return std::nullopt;
  }
  return edits_.Begin(thread_id, message_id, (*found)->text, composer_text);
}

ChatPresenter::EditSendResult ChatPresenter::SendEdit(const std::string& thread_id, const std::string& composer_text,
                                                      const int64_t now_ms) {
  EditSendResult result;
  const EditingMessage* editing = edits_.In(thread_id);
  if (!editing || !facade_) {
    return result;
  }
  const ChatEdits::Submit submit = edits_.Prepare(thread_id, composer_text);
  if (submit.unchanged) {
    result.kind = EditSendResult::Kind::Unchanged;
    result.composer = edits_.End(thread_id);
    return result;
  }
  if (submit.too_long) {
    result.kind = EditSendResult::Kind::TooLong; // refused before anything is stored: our text stays as it was
    return result;
  }
  const std::string message_id = editing->message_id;
  auto thread = facade_->GetThread(thread_id);
  auto found = facade_->GetMessage(thread_id, message_id);
  if (!found || !found->has_value() || (*found)->content_type == ChatContentType::Deleted) {
    result.kind = EditSendResult::Kind::TargetGone;
    result.composer = edits_.EndTargetGone(thread_id, composer_text);
    return result;
  }
  // Checked again now: the 15 minutes may have run out while the user typed.
  if (!thread || !*thread || !pbr::CanEditMessage(**found, (*thread)->kind, now_ms)) {
    result.kind = EditSendResult::Kind::TooLate;
    return result;
  }
  auto edited = facade_->EditMessage(thread_id, message_id, submit.text, now_ms);
  if (!edited) {
    result.kind = EditSendResult::Kind::Failed;
    result.error = edited.error();
    return result;
  }
  result.kind = EditSendResult::Kind::Sent;
  result.composer = edits_.End(thread_id);
  return result;
}

std::optional<std::string> ChatPresenter::EndEditIfTargetGone(const std::string& thread_id,
                                                              const std::string& composer_text) {
  const EditingMessage* editing = edits_.In(thread_id);
  if (!editing || !facade_) {
    return std::nullopt;
  }
  auto found = facade_->GetMessage(thread_id, editing->message_id);
  if (!found) {
    return std::nullopt; // not readable now: not taken as deleted
  }
  if (found->has_value() && (*found)->content_type != ChatContentType::Deleted) {
    return std::nullopt;
  }
  return edits_.EndTargetGone(thread_id, composer_text);
}

void ChatPresenter::StartQuoteReply(const std::string& quoted) {
  quote_source_ = quoted;
}

std::string ChatPresenter::QuotePreview() const {
  constexpr size_t kMaxPreviewChars = 120;
  std::string preview;
  size_t chars = 0;
  for (const char ch : quote_source_) {
    if ((static_cast<unsigned char>(ch) & 0xC0) != 0x80 && ++chars > kMaxPreviewChars) {
      preview += "\xE2\x80\xA6"; // …
      break;
    }
    preview += (ch == '\n' || ch == '\r') ? ' ' : ch;
  }
  return preview;
}

Roe<void> ChatPresenter::ValidateDraft(const std::string& text) {
  if (auto valid = ChatPayloadValidator::ValidateOutboundText(text); !valid) {
    return Error("chat.error.message_too_long");
  }
  return {};
}

std::string ChatPresenter::ComposeWithQuote(const std::string& reply) const {
  return quote_source_.empty() ? reply : ComposeQuoteReply(reply, quote_source_);
}

Roe<void> ChatPresenter::SendToChat(const std::string& text) {
  const std::string thread_id = facade_ ? facade_->ActiveThreadId() : std::string();
  if (thread_id.empty()) {
    return Error("No chat is open");
  }
  return facade_->RouteMessage(thread_id, text, std::nullopt);
}

namespace {

/** The group a chat is, if it is one. */
std::optional<std::string> GroupIdOf(ConversationsFacade* facade, const std::string& thread_id) {
  auto thread = facade ? facade->GetThread(thread_id) : Roe<std::optional<Thread>>(std::optional<Thread>{});
  if (!thread || !*thread || (*thread)->kind != ThreadKind::Group || !(*thread)->group_id) {
    return std::nullopt;
  }
  return *(*thread)->group_id;
}

/** The roster a group chat's mentions are judged against now; none for a chat that is not a group. */
std::optional<MentionRoster> RosterOfGroupThread(ConversationsFacade* facade, const std::string& thread_id) {
  const std::optional<std::string> group_id = GroupIdOf(facade, thread_id);
  if (!group_id) {
    return std::nullopt;
  }
  MentionRoster roster;
  const GroupPreset preset = facade->GroupPresetOf(*group_id).valueOr(GroupPreset::Open);
  if (auto members = facade->ListGroupRoster(*group_id)) {
    for (const GroupRosterMember& member : *members) {
      roster.members.insert(member.member_identity);
      if (GroupAllows(GroupAction::MentionEveryone, member.role, preset)) {
        roster.everyone_senders.insert(member.member_identity);
      }
    }
  }
  // The owner the signed roster names (G012), whatever role a stale row says.
  if (auto owner = facade->OwnerIdentity(*group_id); owner && !owner->empty()) {
    roster.everyone_senders.insert(*owner);
  }
  if (auto identity = facade->GetIdentity()) {
    roster.local_account = identity->account_id;
  }
  return roster;
}

} // namespace

bool ChatPresenter::SendsWithMentions(const std::string& thread_id, const std::string& text,
                                      const std::vector<TextSpan>& spans) {
  return KeepsMentionSpans(text, spans) && GroupIdOf(facade_, thread_id);
}

bool ChatPresenter::KeepsMentionSpans(const std::string& text, const std::vector<TextSpan>& spans) {
  return !spans.empty() && !ParseAtAiPrefix(text).is_ai_invoke;
}

Roe<void> ChatPresenter::SendWithMentions(const std::string& thread_id, const std::string& text,
                                          std::vector<TextSpan> spans) {
  if (!facade_) {
    return Error("Messaging not ready");
  }
  auto sent = facade_->SendGroupText(thread_id, text, std::move(spans));
  if (!sent) {
    return sent.error();
  }
  return {};
}

std::optional<MentionRoster> ChatPresenter::MentionRosterOf(const std::string& thread_id) const {
  return RosterOfGroupThread(facade_, thread_id);
}

std::optional<std::vector<int64_t>> ChatPresenter::GroupOthersJoinedAt(const std::string& thread_id) const {
  const std::optional<std::string> group_id = GroupIdOf(facade_, thread_id);
  if (!group_id) {
    return std::nullopt;
  }
  const auto identity = facade_->GetIdentity();
  std::vector<int64_t> joined;
  if (auto members = facade_->ListGroupRoster(*group_id)) {
    for (const GroupRosterMember& member : *members) {
      if (!identity || member.member_identity != identity->account_id) {
        joined.push_back(member.joined_at);
      }
    }
  }
  return joined;
}

std::vector<TextSpan> ChatPresenter::SpansOnRoster(const std::string& thread_id, std::vector<TextSpan> spans) const {
  if (spans.empty()) {
    return spans;
  }
  const std::optional<MentionRoster> roster = MentionRosterOf(thread_id);
  return roster ? KeepMentionsOnRoster(std::move(spans), *roster) : std::vector<TextSpan>{};
}

std::vector<MentionCandidate> ChatPresenter::ReadMentionCandidates(ConversationsFacade* facade,
                                                                   const std::string& thread_id) {
  const std::optional<std::string> group_id = GroupIdOf(facade, thread_id);
  if (!group_id) {
    return {};
  }
  auto members = facade->ListGroupRoster(*group_id);
  const std::optional<MentionRoster> roster = RosterOfGroupThread(facade, thread_id);
  if (!members || !roster || roster->local_account.empty()) {
    return {};
  }
  const auto public_name = [facade](const std::string& account_id) { return facade->MemberPublicNameOf(account_id); };
  // `@everyone` is the owner's and the admins' (G017).
  return AllMentionCandidates(*members, roster->local_account, roster->MayMentionEveryone(roster->local_account),
                              public_name, Tr("chat.mention.everyone_word"));
}

std::optional<std::string> ChatPresenter::MentionedContact(const std::string& message_id, const size_t run_index) {
  const std::string thread_id = facade_ ? facade_->ActiveThreadId() : std::string();
  const std::optional<MentionRoster> roster = thread_id.empty() ? std::nullopt : MentionRosterOf(thread_id);
  if (!roster) {
    return std::nullopt;
  }
  auto message = facade_->GetMessage(thread_id, message_id);
  if (!message || !*message) {
    return std::nullopt;
  }
  const ThreadMessage& shown = **message;
  const std::string sender =
      shown.sender_contact_id == kLocalSelfContactId ? roster->local_account : shown.sender_contact_id;
  const std::vector<MentionRun> runs = EligibleMentionRuns(
      shown.text, MentionTextLimit(shown.text), text_spans::FromPayloadJson(shown.payload_json), *roster, sender);
  if (run_index >= runs.size() || runs[run_index].kind != TextSpanKind::Mention ||
      runs[run_index].account_id == roster->local_account) {
    return std::nullopt;
  }
  auto contact = facade_->FindContactByIdentity(runs[run_index].account_id, mesh::ContactIdKind::Account);
  if (!contact || !*contact) {
    return std::nullopt;
  }
  return (*contact)->id;
}

CloseChatPlan ChatPresenter::PlanClose(const std::string& thread_id) {
  CloseChatPlan plan;
  auto thread = facade_ ? facade_->GetThread(thread_id) : Roe<std::optional<Thread>>(std::optional<Thread>{});
  if (!thread || !*thread) {
    return plan;
  }
  if ((*thread)->kind == ThreadKind::Ai) {
    plan.kind = CloseChatPlan::Kind::DeleteAi;
    return plan;
  }
  if ((*thread)->kind != ThreadKind::Group || !(*thread)->group_id) {
    return plan;
  }
  plan.group_id = *(*thread)->group_id;
  if (facade_->IsGroupDissolved(plan.group_id)) {
    return plan; // G016: the chat of a group that ended is deleted like any chat; nobody is left to tell
  }
  std::string me;
  if (auto identity = facade_->GetIdentity()) {
    me = identity->account_id;
  }
  std::vector<GroupRosterMember> members;
  if (auto roster = facade_->ListGroupRoster(plan.group_id)) {
    members = *roster;
  }
  bool is_owner = false;
  if (auto owner = facade_->IsLocalOwner(plan.group_id)) {
    is_owner = *owner;
  } else {
    // An owner who closes must hand over or dissolve: when the group's record can't be read, trust the roster's role
    // rather than leaving the group without an owner.
    log().warning << "IsLocalOwner failed, using the roster role: " << owner.error().message;
    is_owner = std::any_of(members.begin(), members.end(), [&](const GroupRosterMember& member) {
      return member.member_identity == me && member.role == MemberRole::Owner;
    });
  }
  for (const GroupRosterMember& member : members) {
    if (member.member_identity != me && !facade_->IsMemberUnreachable(plan.group_id, member.member_identity)) {
      plan.successors.push_back(member.member_identity);
    }
  }
  if (is_owner) {
    // Solo, or only unreachable peers: no transfer into a ghost roster — the group ends instead (G016).
    plan.kind = plan.successors.empty() ? CloseChatPlan::Kind::Dissolve : CloseChatPlan::Kind::LeaveAsOwner;
    return plan;
  }
  bool owner_on_roster = false;
  if (auto owner_id = facade_->OwnerIdentity(plan.group_id)) {
    owner_on_roster = std::any_of(members.begin(), members.end(),
                                  [&](const GroupRosterMember& member) { return member.member_identity == *owner_id; });
  }
  // Not the owner: leave — unless the group is an orphaned or solo shell (no owner on the roster, or
  // nobody reachable): then drop it here. Covers "both sides solo, neither is owner".
  plan.kind = plan.successors.empty() || !owner_on_roster ? CloseChatPlan::Kind::Dismiss : CloseChatPlan::Kind::Leave;
  if (plan.kind != CloseChatPlan::Kind::LeaveAsOwner) {
    plan.successors.clear();
  }
  return plan;
}

OwnerLeaveSheet BuildOwnerLeaveSheet(const std::string& thread_id, const CloseChatPlan& plan,
                                     const std::function<std::string(const std::string&)>& name_of) {
  OwnerLeaveSheet sheet;
  if (plan.kind != CloseChatPlan::Kind::LeaveAsOwner && plan.kind != CloseChatPlan::Kind::Dissolve) {
    return sheet;
  }
  sheet.thread_id = thread_id;
  sheet.group_id = plan.group_id;
  for (const std::string& identity : plan.successors) {
    std::string name = name_of ? name_of(identity) : std::string();
    sheet.candidates.push_back({identity, name.empty() ? ShortPersonId(identity) : name});
  }
  std::stable_sort(sheet.candidates.begin(), sheet.candidates.end(),
                   [](const OwnerLeaveCandidate& a, const OwnerLeaveCandidate& b) { return a.name < b.name; });
  return sheet;
}

std::string HandOverConfirmText(const std::string& name) {
  return Tr("group_leave.confirm", {{"name", name}});
}

std::string HandOverGoneText(const std::string& name) {
  return Tr("group_leave.gone", {{"name", name}});
}

bool HandOverStillPossible(const CloseChatPlan& plan, const std::string& successor) {
  return plan.kind == CloseChatPlan::Kind::LeaveAsOwner &&
         std::find(plan.successors.begin(), plan.successors.end(), successor) != plan.successors.end();
}

OwnerLeaveSheet ChatPresenter::OwnerLeaveSheetOf(const std::string& thread_id) {
  if (!facade_) {
    return {};
  }
  CloseChatPlan plan = PlanClose(thread_id);
  // Never this device's own row (the demo app's groups store the local self id rather than the account id).
  std::erase(plan.successors, std::string(kLocalSelfContactId));
  std::unordered_map<std::string, std::string> contact_of;
  if (!plan.group_id.empty()) {
    if (auto roster = facade_->ListGroupRoster(plan.group_id)) {
      for (const GroupRosterMember& member : *roster) {
        contact_of[member.member_identity] = member.contact_id;
      }
    }
  }
  const auto contact_for = [this, &contact_of](const std::string& identity) {
    std::optional<Contact> contact;
    if (auto it = contact_of.find(identity); it != contact_of.end() && !it->second.empty()) {
      if (auto loaded = facade_->GetContact(it->second); loaded && *loaded) {
        contact = **loaded;
      }
    }
    if (!contact) {
      if (auto found = facade_->FindContactByIdentity(identity, mesh::ContactIdKind::Account); found && *found) {
        contact = **found;
      }
    }
    return contact;
  };
  OwnerLeaveSheet sheet = BuildOwnerLeaveSheet(thread_id, plan, [this, &contact_for](const std::string& identity) {
    // The name the member list shows: the contact's, else the nickname on their card.
    const std::optional<Contact> contact = contact_for(identity);
    if (contact) {
      if (std::string title = FormatContactTitle(*contact); !title.empty()) {
        return title;
      }
    }
    return facade_->KeptCardNickname(identity);
  });
  // The same colour seed as the member list shows for the same person.
  for (OwnerLeaveCandidate& candidate : sheet.candidates) {
    const std::optional<Contact> contact = contact_for(candidate.identity);
    candidate.stable_id = contact ? ContactAvatarStableId(*contact) : candidate.identity;
  }
  return sheet;
}

bool ChatPresenter::CanHandOverTo(const std::string& thread_id, const std::string& successor) {
  return facade_ && HandOverStillPossible(PlanClose(thread_id), successor);
}

Roe<void> ChatPresenter::CloseThread(const std::string& thread_id) {
  if (!facade_) {
    return Error("Messaging not ready");
  }
  if (auto closed = facade_->CloseThread(thread_id); !closed) {
    return closed.error();
  }
  ForgetThread(thread_id);
  Refresh();
  return {};
}

Roe<void> ChatPresenter::LeaveGroupAndClose(const std::string& thread_id, const std::string& group_id) {
  if (!facade_) {
    return Error("Messaging not ready");
  }
  if (auto left = facade_->LeaveGroup(group_id); !left) {
    return DismissGroupAndClose(thread_id, group_id);
  }
  return CloseThread(thread_id);
}

Roe<void> ChatPresenter::DismissGroupAndClose(const std::string& thread_id, const std::string& group_id) {
  if (!facade_) {
    return Error("Messaging not ready");
  }
  (void)facade_->DismissLocalGroup(group_id);
  return CloseThread(thread_id);
}

Roe<void> ChatPresenter::DissolveGroup(const std::string& group_id) {
  if (!facade_) {
    return Error("Messaging not ready");
  }
  if (auto dissolved = facade_->DissolveGroup(group_id); !dissolved) {
    return dissolved.error();
  }
  Refresh();
  return {};
}

Roe<void> ChatPresenter::HandOverAndClose(const std::string& thread_id, const std::string& group_id,
                                          const std::string& successor) {
  if (!facade_) {
    return Error("Messaging not ready");
  }
  if (auto left = facade_->LeaveAsOwner(group_id, successor); !left) {
    return left.error();
  }
  return CloseThread(thread_id);
}

void ChatPresenter::ForgetCachedPrefs() {
  prefs_.reset();
}

namespace {

/** Milliseconds of a monotonic clock: a forward's retries, polls and offers. */
int64_t SteadyNowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

/** What decides whether `thread` is somewhere to forward to, read from the messaging layer now. */
ForwardCandidate ForwardCandidateOf(ConversationsFacade* facade, const Thread& thread, const std::string& my_account,
                                    const std::string& support_account) {
  ForwardCandidate candidate;
  candidate.thread = thread;
  candidate.facts.my_account = my_account;
  candidate.facts.support_account = support_account;
  if (thread.kind == ThreadKind::Group) {
    // Still in it (not removed or left) and not ended by its owner; a group still checking its members answers the
    // send itself (MeshDeliveryOrchestrator::SendGroupMessage refuses it before storing anything).
    candidate.facts.in_group = thread.group_id && facade->LocalGroupRole(*thread.group_id);
    candidate.facts.group_dissolved = thread.group_id && facade->IsGroupDissolved(*thread.group_id);
  } else if (thread.kind == ThreadKind::Direct) {
    const PeerDisplayLabel label = facade->ResolveThreadLabel(thread);
    candidate.title = label.title;
    if (label.contact_id) {
      candidate.contact_id = *label.contact_id;
      auto contact = facade->GetContact(*label.contact_id);
      if (contact && *contact) {
        candidate.facts.saved_contact = true;
        candidate.facts.blocked = (*contact)->trust == TrustLevel::Blocked;
      }
    }
  }
  if (thread.kind == ThreadKind::Group) {
    candidate.title = facade->ResolveThreadLabel(thread).title;
  }
  return candidate;
}

std::string MyAccountOf(ConversationsFacade* facade) {
  const auto identity = facade->GetIdentity();
  return identity ? identity->account_id : std::string();
}

/** What `thread_id` is as somewhere to forward to now (ClassifyForwardTarget on what the messaging layer says). */
ForwardTargetKind ForwardTargetOf(ConversationsFacade* facade, const std::string& thread_id) {
  auto found = facade->GetThread(thread_id);
  if (!found || !*found) {
    return ForwardTargetKind::Unavailable;
  }
  const ForwardCandidate candidate =
      ForwardCandidateOf(facade, **found, MyAccountOf(facade), facade->SupportAccountId());
  return ClassifyForwardTarget(candidate.thread, candidate.facts);
}

/** Every chat that could be a target, and every saved contact with no chat yet (undecided: the presenter classifies). */
std::vector<ForwardCandidate> ForwardCandidatesOf(ConversationsFacade* facade) {
  std::vector<ForwardCandidate> out;
  const std::string me = MyAccountOf(facade);
  const std::string support = facade->SupportAccountId();
  std::set<std::string> contacts_with_a_chat;
  if (auto threads = facade->ListThreads()) {
    for (const Thread& thread : *threads) {
      if (thread.kind == ThreadKind::Ai || !thread.listed) {
        continue; // an unlisted chat is one a group's membership events made; its person is listed as a contact below
      }
      ForwardCandidate candidate = ForwardCandidateOf(facade, thread, me, support);
      candidate.subtitle = {};
      if (!candidate.contact_id.empty()) {
        contacts_with_a_chat.insert(candidate.contact_id);
      }
      out.push_back(std::move(candidate));
    }
  }
  if (auto contacts = facade->SearchLocalContacts("")) {
    for (const Contact& contact : *contacts) {
      if (contacts_with_a_chat.count(contact.id) > 0) {
        continue;
      }
      const DirectChatTarget target = DirectChatTargetFromContact(contact, ThreadChannel::E2ePublic);
      if (target.peer_identity_value.empty()) {
        continue;
      }
      ForwardCandidate candidate;
      candidate.thread.kind = ThreadKind::Direct;
      candidate.thread.peer_identity_kind = target.peer_identity_kind;
      candidate.thread.peer_identity_value = target.peer_identity_value;
      candidate.contact_id = contact.id;
      candidate.title = FormatContactTitle(contact);
      candidate.facts.saved_contact = true;
      candidate.facts.blocked = contact.trust == TrustLevel::Blocked;
      candidate.facts.my_account = me;
      candidate.facts.support_account = support;
      out.push_back(std::move(candidate));
    }
  }
  return out;
}

ForwardPorts FacadeForwardPorts(ConversationsFacade* facade) {
  ForwardPorts ports;
  ports.active_thread = [facade]() { return facade->ActiveThreadId(); };
  ports.get_message = [facade](const std::string& thread_id,
                               const std::string& message_id) -> std::optional<ThreadMessage> {
    auto found = facade->GetMessage(thread_id, message_id);
    if (!found || !found->has_value()) {
      return std::nullopt;
    }
    return **found;
  };
  ports.target_of = [facade](const std::string& thread_id) { return ForwardTargetOf(facade, thread_id); };
  ports.account_id = [facade]() { return MyAccountOf(facade); };
  ports.candidates = [facade]() { return ForwardCandidatesOf(facade); };
  ports.direct_thread_of = [facade](const std::string& contact_id) {
    if (auto contact = facade->GetContact(contact_id); contact && *contact) {
      facade->RegisterContactDirectEndpoints(**contact);
    }
    auto thread = facade->FindOrCreateDirectThread(contact_id, ThreadChannel::E2ePublic);
    return thread ? thread->id : std::string();
  };
  ports.send_user = [facade](const std::string& thread_id, const std::string& text, SendRelayOptions options) {
    return facade->SendUserMessage(thread_id, text, std::move(options));
  };
  ports.send_group = [facade](const std::string& thread_id, const std::string& text, SendRelayOptions options) {
    return facade->SendGroupMessage(thread_id, text, std::move(options));
  };
  ports.messaging_ready = [facade]() { return facade->Snapshot().messaging_ready; };
  ports.contact_can_receive = [facade](const std::string& contact_id) {
    auto contact = facade->GetContact(contact_id);
    return contact && *contact && (*contact)->trust != TrustLevel::Blocked;
  };
  ports.local_bytes = [facade](const std::vector<uint8_t>& content_hash) {
    return facade->AttachmentStoredBytes(content_hash);
  };
  ports.load_plaintext = [facade](const std::vector<uint8_t>& content_hash) {
    return facade->StoredAttachmentPlaintext(content_hash);
  };
  ports.send_attachment = [facade](const std::string& thread_id, OutgoingAttachment attachment,
                                   std::function<void(Roe<ThreadMessage>)> on_done,
                                   std::function<bool(uint64_t, uint64_t)> progress) {
    // The messaging layer answers from a worker (or at once, for a refusal): the run is only ever told on the UI thread.
    facade->SendAttachmentAsync(
        thread_id, std::move(attachment),
        [on_done = std::move(on_done)](Roe<ThreadMessage> sent) {
          AppRuntime::PostUI([on_done, sent = std::move(sent)]() { on_done(sent); });
        },
        std::move(progress));
  };
  // The ids of the encrypted copies held for a retry in this chat (OutgoingAttachmentStore, via the hub), read on the UI
  // thread like ChatController does. A send that fails after staging leaves one; the device's pace refusal, which comes
  // before anything is staged, leaves none: that is how the run tells a server 429 from the pace.
  ports.staged_attachments = [facade](const std::string& thread_id) -> std::optional<std::vector<std::string>> {
    const auto records = facade->PendingOutgoingAttachmentsChecked(thread_id);
    if (!records) {
      return std::nullopt; // locked, or the list could not be read: not the same as "nothing staged"
    }
    std::vector<std::string> ids;
    for (const OutgoingAttachmentRecord& record : *records) {
      ids.push_back(record.id);
    }
    return ids;
  };
  ports.now_ms = []() { return SteadyNowMs(); };
  ports.after = [](const int64_t delay_ms, std::function<void()> task) {
    AppRuntime::ScheduleCoordinatorOneShot(std::chrono::milliseconds(std::max<int64_t>(delay_ms, 1)),
                                           [task = std::move(task)]() { AppRuntime::PostUI(task); });
  };
  return ports;
}

/** Sends per posted batch: a forward is at most 30 messages to 3 chats, and the UI thread gets a turn between batches. */
constexpr size_t kForwardSendsPerBatch = 10;

} // namespace

ContactCardPorts FacadeContactCardPorts(ConversationsFacade* facade) {
  ContactCardPorts ports;
  ports.active_thread = [facade]() { return facade->ActiveThreadId(); };
  ports.contacts = [facade]() {
    auto contacts = facade->SearchLocalContacts("");
    return contacts ? *contacts : std::vector<Contact>();
  };
  ports.thread = [facade](const std::string& thread_id) -> std::optional<Thread> {
    auto found = facade->GetThread(thread_id);
    return found && *found ? std::optional<Thread>(**found) : std::nullopt;
  };
  ports.my_account = [facade]() { return MyAccountOf(facade); };
  ports.support_account = [facade]() { return facade->SupportAccountId(); };
  ports.send_held = [facade](const std::string& thread_id) { return facade->ChatSendHeld(thread_id); };
  ports.share = [facade](const std::string& thread_id, const std::string& contact_id) {
    return facade->ShareContactStaged(thread_id, contact_id);
  };
  ports.refresh_card = [facade](const std::string& contact_id, std::function<void(bool)> done) {
    // The answer comes on a worker or I/O thread; the retry belongs on the UI thread.
    facade->RefreshContactCard(
        contact_id, [done = std::move(done)](const bool kept) { AppRuntime::PostUI([done, kept]() { done(kept); }); });
  };
  ports.get_message = [facade](const std::string& thread_id,
                               const std::string& message_id) -> std::optional<ThreadMessage> {
    auto found = facade->GetMessage(thread_id, message_id);
    return found && found->has_value() ? std::optional<ThreadMessage>(**found) : std::nullopt;
  };
  ports.check_card = [facade](const ChatContactCardFields& card) { return facade->CheckContactCard(card); };
  return ports;
}

const ForwardPorts& ChatPresenter::ForwardPortsNow() {
  static const ForwardPorts kNone;
  if (forward_ports_) {
    return *forward_ports_;
  }
  if (!facade_) {
    return kNone;
  }
  if (!facade_ports_) {
    facade_ports_ = FacadeForwardPorts(facade_);
  }
  return *facade_ports_;
}

ContactCardPorts ChatPresenter::ContactCardPortsNow() {
  if (card_ports_) {
    return *card_ports_;
  }
  return facade_ ? FacadeContactCardPorts(facade_) : ContactCardPorts();
}

bool ChatPresenter::ContactCardSendHeld(const std::string& thread_id) {
  const ContactCardPorts ports = ContactCardPortsNow();
  return ports.send_held && ports.send_held(thread_id);
}

std::vector<ForwardTarget> ChatPresenter::ContactCardCandidates(const std::string& thread_id) {
  return pbr::ContactCardCandidates(ContactCardPortsNow(), thread_id);
}

void ChatPresenter::SendContactCards(const std::string& thread_id, std::vector<std::string> contact_ids,
                                     std::function<void(const ContactCardSendResult&)> done) {
  pbr::SendContactCards(
      ContactCardPortsNow(), thread_id, std::move(contact_ids),
      card_worker_post_ ? card_worker_post_
                        : [](std::function<void()> task) { AppRuntime::PostWorkerNormal(std::move(task)); },
      card_post_ ? card_post_ : [](std::function<void()> task) { AppRuntime::PostUI(std::move(task)); },
      [alive = std::weak_ptr<int>(alive_), token = std::weak_ptr<int>(card_run_token_)]() {
        return !alive.expired() && !token.expired();
      },
      std::move(done));
}

ContactCardOpen ChatPresenter::OpenContactCard(const std::string& message_id) {
  const ContactCardPorts ports = ContactCardPortsNow();
  const std::string thread_id = ports.active_thread ? ports.active_thread() : std::string();
  if (thread_id.empty() || message_id.empty()) {
    return {};
  }
  return InspectContactCard(ports, thread_id, message_id);
}

std::vector<ForwardTarget> ChatPresenter::ForwardTargets() {
  const ForwardPorts& ports = ForwardPortsNow();
  std::vector<ForwardTarget> targets;
  if (!ports.candidates) {
    return targets;
  }
  for (const ForwardCandidate& candidate : ports.candidates()) {
    const ForwardTargetKind kind = ClassifyForwardTarget(candidate.thread, candidate.facts);
    if (kind == ForwardTargetKind::Unavailable) {
      continue;
    }
    ForwardTarget target;
    target.thread_id = candidate.thread.id;
    target.contact_id = candidate.contact_id;
    target.title = candidate.title;
    target.subtitle = candidate.subtitle;
    target.group = kind == ForwardTargetKind::Group;
    target.updated_at = candidate.thread.updated_at;
    targets.push_back(std::move(target));
  }
  return OrderForwardTargets(std::move(targets));
}

std::string ChatPresenter::ForwardPreview(const std::function<std::string(size_t count)>& count_text) {
  const ForwardPorts& ports = ForwardPortsNow();
  std::vector<ThreadMessage> messages;
  for (const std::string& id : forward_selection_.Ids()) {
    if (std::optional<ThreadMessage> row =
            ports.get_message ? ports.get_message(forward_selection_.Thread(), id) : std::nullopt) {
      messages.push_back(std::move(*row));
    }
  }
  return ForwardPreviewText(messages, count_text);
}

bool ChatPresenter::CanForward(const std::string& message_id) {
  const ForwardPorts& ports = ForwardPortsNow();
  if (message_id.empty() || !ports.active_thread || !ports.get_message) {
    return false;
  }
  const std::string thread_id = ports.active_thread();
  const std::optional<ThreadMessage> row = thread_id.empty() ? std::nullopt : ports.get_message(thread_id, message_id);
  return row && CanForwardMessage(*row);
}

bool ChatPresenter::BeginForwardSelection(const std::string& message_id) {
  if (forward_run_ || !CanForward(message_id)) {
    return false;
  }
  forward_selection_.Begin(ForwardPortsNow().active_thread(), message_id);
  return true;
}

ChatPresenter::ForwardTick ChatPresenter::ToggleForwardSelection(const std::string& message_id) {
  if (!forward_selection_.Active()) {
    return ForwardTick::NotChoosing;
  }
  if (forward_selection_.Has(message_id)) {
    forward_selection_.Flip(message_id);
    return ForwardTick::Deselected;
  }
  // Chosen from the chat that choosing began in, whatever else is open now.
  const ForwardPorts& ports = ForwardPortsNow();
  const std::optional<ThreadMessage> row =
      ports.get_message ? ports.get_message(forward_selection_.Thread(), message_id) : std::nullopt;
  if (!row || !CanForwardMessage(*row)) {
    return ForwardTick::NotForwardable;
  }
  return forward_selection_.Flip(message_id) == ForwardSelection::Toggle::LimitReached ? ForwardTick::LimitReached
                                                                                       : ForwardTick::Selected;
}

void ChatPresenter::ForwardSelected(std::vector<std::string> targets, std::function<void(const ForwardResult&)> done) {
  std::vector<ForwardTarget> chats;
  for (std::string& id : targets) {
    ForwardTarget target;
    target.thread_id = std::move(id);
    chats.push_back(std::move(target));
  }
  ForwardSelectedTo(std::move(chats), std::move(done));
}

void ChatPresenter::ForwardSelectedTo(std::vector<ForwardTarget> targets,
                                      std::function<void(const ForwardResult&)> done) {
  const auto refuse = [&done](const ForwardRefusal why = ForwardRefusal::None) {
    ForwardResult none;
    none.nothing_sent = true;
    none.refusal = why;
    if (done) {
      done(none);
    }
  };
  if (targets.size() > kMaxForwardTargets) {
    refuse(); // too many chats: told at once, the choosing is left as it is
    return;
  }
  bool page = false;
  std::set<std::string> uploadable;
  if (!forward_run_ && !forward_selection_.Ids().empty() && !targets.empty() && targets.size() <= kMaxForwardTargets) {
    // The limits first, with the choosing left as it is: the person takes some away and sends again.
    const ForwardCheck check = CheckForward();
    if (check.refusal != ForwardRefusal::None) {
      refuse(check.refusal);
      return;
    }
    for (const ForwardItemFacts& item : check.items) {
      if (item.kind != ForwardItemKind::Text && item.kind != ForwardItemKind::Card && item.has_local_bytes) {
        uploadable.insert(item.message_id); // only what was counted is ever uploaded
      }
    }
    page = check.uploads > 0; // the one test for "this forward uploads something": the call refusal and the page
  }
  std::vector<std::string> ids = forward_selection_.Ids();
  const std::string source = forward_selection_.Thread();
  forward_selection_.Clear();
  if (forward_run_ || ids.empty() || targets.empty() || targets.size() > kMaxForwardTargets) {
    refuse();
    return;
  }
  ForwardPorts ports = ForwardPortsNow();
  if (!ports.get_message || !ports.target_of || !ports.send_user || !ports.send_group ||
      (ports.messaging_ready && !ports.messaging_ready())) {
    refuse();
    return;
  }
  forward_run_account_ = ports.account_id ? ports.account_id() : std::string();
  forward_has_page_ = page;
  forward_done_ = std::move(done);
  forward_run_ =
      std::make_shared<ForwardRun>(std::move(ports), source, std::move(ids), std::move(targets), std::move(uploadable));
  forward_run_->SetWake([this, alive = std::weak_ptr<int>(alive_), weak = std::weak_ptr<ForwardRun>(forward_run_)]() {
    // An attachment's answer or a timer: always on a later UI task, never inside the run's own Step. It may come after
    // this presenter is gone (the run's cell outlives it): then nothing of the presenter is touched, not even to post.
    if (!alive.lock()) {
      return;
    }
    PostForwardTask([this, alive, weak]() {
      if (auto run = weak.lock(); run && alive.lock()) {
        OnForwardWake(run);
      }
    });
  });
  PostForwardBatch(forward_epoch_, forward_run_);
}

void ChatPresenter::PostForwardTask(std::function<void()> task) {
  if (forward_post_) {
    forward_post_(std::move(task));
  } else {
    AppRuntime::PostUI(std::move(task));
  }
}

void ChatPresenter::OnForwardWake(const std::shared_ptr<ForwardRun>& run) {
  if (run == forward_run_) {
    if (!forward_batch_queued_) {
      PostForwardBatch(forward_epoch_, run);
    }
    return;
  }
  if (run == forward_interrupted_run_) {
    run->Collect(); // the item that was under way when it stopped: only the count changes
  }
  const bool orphaned = std::any_of(forward_orphans_.begin(), forward_orphans_.end(),
                                    [&run](const ForwardOrphan& orphan) { return orphan.run == run; });
  if (orphaned) {
    run->Collect(); // a let-go upload answered: it no longer keeps the composer busy
    NoteForwardUploadSlot();
  }
}

void ChatPresenter::PostForwardBatch(const uint64_t epoch, std::shared_ptr<ForwardRun> run) {
  forward_batch_queued_ = true;
  auto batch = [this, alive = std::weak_ptr<int>(alive_), epoch, run]() mutable {
    if (!alive.lock() || epoch != forward_epoch_) {
      return; // stopped from outside: no port is called, and nobody is told (AbortForward kept what to say)
    }
    forward_batch_queued_ = false;
    // Asked before every send, not only when a screen noticed: a lock or a teardown that came before this queued
    // batch got its turn stops it here, and no send is called into a messaging that cannot take it.
    bool messaging_lost = false;
    const auto valid = [this, epoch, &messaging_lost]() {
      if (epoch != forward_epoch_) {
        return false;
      }
      const ForwardPorts& now = ForwardPortsNow();
      if (now.messaging_ready && !now.messaging_ready()) {
        messaging_lost = true;
        return false;
      }
      return true;
    };
    const ForwardRun::State state = run->Step(kForwardSendsPerBatch, valid);
    if (state == ForwardRun::State::Running) {
      PostForwardBatch(epoch, std::move(run));
      return;
    }
    if (state == ForwardRun::State::Waiting) {
      return; // an attachment's answer or a timer wakes it (SetWake)
    }
    if (state == ForwardRun::State::Aborted) {
      if (messaging_lost) {
        AbortForward(); // what was sent stays, "only part was forwarded" is told on the next chat
      }
      return; // else AbortForward has already taken the run away
    }
    const ForwardResult result = run->Result();
    const bool had_page = forward_has_page_;
    forward_run_.reset();
    MetricsLine("chat.forward")
        .Add("messages", run->MessageCount())
        .Add("targets", run->TargetCount())
        .Add("skipped_messages", result.skipped_messages)
        .Add("skipped_targets", result.skipped_targets)
        .Add("attachments", result.attachments)
        .Add("attachments_failed", result.attachments_failed)
        .Emit();
    auto done = std::move(forward_done_);
    forward_done_ = nullptr;
    if (done) {
      done(result);
    }
    if (had_page) {
      NoteForwardUploadSlot(); // the run's upload (or its wait for the pace) is over
    }
  };
  PostForwardTask(std::move(batch));
}

ForwardCheck ChatPresenter::CheckForward() {
  const ForwardPorts& ports = ForwardPortsNow();
  std::vector<ForwardItemFacts> items;
  for (const std::string& id : forward_selection_.Ids()) {
    std::optional<ThreadMessage> row =
        ports.get_message ? ports.get_message(forward_selection_.Thread(), id) : std::nullopt;
    if (!row || !CanForwardMessage(*row)) {
      continue;
    }
    ForwardItemFacts item;
    item.message_id = id;
    item.kind = ForwardKindOf(*row);
    if (row->content_type == ChatContentType::Attachment) {
      if (auto fields = ChatPayloadCodec::DecodeAttachmentJson(row->payload_json)) {
        item.byte_length = fields->byte_length;
        item.mime = fields->mime;
        item.filename = fields->filename;
        item.content_hash = fields->content_hash;
        // A stat of the content store: the bytes are not read, let alone decrypted, to know whether they are here.
        item.has_local_bytes = ports.local_bytes && ports.local_bytes(fields->content_hash) > 0;
      }
    }
    items.push_back(std::move(item));
  }
  const bool busy = (forward_attachment_busy_ && forward_attachment_busy_()) || ForwardUploadBusy();
  ForwardCheck check = CheckForwardLimits(std::move(items), busy);
  if (check.refusal == ForwardRefusal::None && check.uploads > 0 && forward_call_active_ && forward_call_active_()) {
    check.refusal = ForwardRefusal::CallActive;
  }
  return check;
}

bool ChatPresenter::IsAttachmentMessage(const std::string& message_id) {
  const ForwardPorts& ports = ForwardPortsNow();
  if (message_id.empty() || !ports.active_thread || !ports.get_message) {
    return false;
  }
  const std::string thread_id = ports.active_thread();
  const std::optional<ThreadMessage> row = thread_id.empty() ? std::nullopt : ports.get_message(thread_id, message_id);
  return row && row->content_type == ChatContentType::Attachment;
}

bool ChatPresenter::ForwardHasProgressPage() const {
  return forward_run_ && forward_has_page_;
}

ForwardProgress ChatPresenter::ForwardProgressNow() const {
  return forward_run_ ? forward_run_->Progress() : ForwardProgress{};
}

void ChatPresenter::CancelForward(const ForwardStop kind) {
  if (!forward_run_ || (kind != ForwardStop::Cancelled && kind != ForwardStop::Tapped)) {
    return;
  }
  forward_run_->Stop(kind);
  if (kind == ForwardStop::Tapped && forward_run_->InFlight()) {
    // The page is gone, so nobody can press "Close": if the upload never answers, the run must not block new forwards
    // for ever. After a minute it is let go like a Close (a late answer then finds nobody to tell).
    const ForwardPorts& ports = ForwardPortsNow();
    if (ports.after) {
      ports.after(kForwardNoticeWaitMs,
                  [this, alive = std::weak_ptr<int>(alive_), weak = std::weak_ptr<ForwardRun>(forward_run_)]() {
                    if (auto run = weak.lock(); run && alive.lock() && run == forward_run_) {
                      CloseForward();
                    }
                  });
    }
  }
  OnForwardWake(forward_run_); // Done at once when nothing is under way, else when its answer comes
}

void ChatPresenter::CloseForward() {
  if (!forward_run_ || !forward_run_->Progress().can_close) {
    return;
  }
  // Leaves like a Cancel that got its answer, with what went out: told through `done`. The item that never answered is
  // not counted failed (it may yet have gone); an answer that comes later changes nothing anyone sees.
  ++forward_epoch_;
  forward_batch_queued_ = false;
  const bool had_page = forward_has_page_;
  std::shared_ptr<ForwardRun> run = std::move(forward_run_);
  forward_run_.reset();
  run->Stop(ForwardStop::Abandoned);
  KeepWhileUploading(run);
  auto done = std::move(forward_done_);
  forward_done_ = nullptr;
  if (done) {
    done(run->Result());
  }
  if (had_page) {
    NoteForwardUploadSlot();
  }
}

void ChatPresenter::NoteAppEnteredBackground() {
  // Only a forward with a progress page is stopped: the page keeps the screen on, so the app going to the background
  // means the person left. A text-only forward is queued in a moment, and a choosing in progress is theirs to finish.
  if (ForwardHasProgressPage()) {
    StopForwardRun(ForwardStop::Interrupted);
  }
}

void ChatPresenter::NoteForwardSourceGone(const std::string& thread_id) {
  if (ForwardHasProgressPage() && forward_run_->SourceThread() == thread_id) {
    StopForwardRun(ForwardStop::SourceGone);
  }
}

void ChatPresenter::AbortForward() {
  AbortContactCardSend();     // a contact-card send under way sends no more cards
  forward_selection_.Clear(); // a lock, a sign-out, messaging gone: the choosing goes too
  StopForwardRun(ForwardStop::Interrupted);
}

void ChatPresenter::StopForwardRun(const ForwardStop kind) {
  if (!forward_run_) {
    return;
  }
  ++forward_epoch_;
  forward_batch_queued_ = false;
  const bool had_page = forward_has_page_;
  std::shared_ptr<ForwardRun> run = std::move(forward_run_);
  forward_run_.reset();
  forward_done_ = nullptr;
  run->Stop(kind);
  KeepWhileUploading(run);
  if (had_page) {
    NoteForwardUploadSlot();
  }
  const ForwardResult& result = run->Result();
  if (kind == ForwardStop::SourceGone) {
    // Told now, where the user is looking: the chat it belonged to is gone.
    if (forward_notice_sink_) {
      forward_notice_sink_({kind, result.forwarded, result.total_items});
    }
    return;
  }
  // Part of it went out (a chat may have only some of the messages), or an item is still under way that may yet have:
  // the next time the user is in a chat, say so.
  if (result.forwarded > 0 || run->InFlight()) {
    forward_interrupted_ = true;
    forward_interrupted_account_ = forward_run_account_;
    forward_interrupted_run_ = std::move(run);
    forward_interrupted_at_ms_ = ForwardPortsNow().now_ms ? ForwardPortsNow().now_ms() : SteadyNowMs();
  }
}

void ChatPresenter::KeepWhileUploading(const std::shared_ptr<ForwardRun>& run) {
  if (!run) {
    return;
  }
  // An answer that is already in is counted first (a stop may have beaten the batch that would have collected it): a run
  // that stopped has only its books to settle here, nothing is retried or started.
  run->Collect();
  if (!run->InFlight()) {
    return;
  }
  const ForwardPorts& ports = ForwardPortsNow();
  const int64_t since = ports.now_ms ? ports.now_ms() : SteadyNowMs();
  forward_orphans_.push_back({run, since});
  if (ports.after) {
    // The bound: nobody may ask ForwardUploadBusy when it runs out, so the host is told from here.
    ports.after(
        kForwardOrphanBusyMs, [this, alive = std::weak_ptr<int>(alive_), weak = std::weak_ptr<ForwardRun>(run)]() {
          const auto run = weak.lock();
          if (!run || !alive.lock()) {
            return;
          }
          const bool still_kept = std::any_of(forward_orphans_.begin(), forward_orphans_.end(),
                                              [&run](const ForwardOrphan& orphan) { return orphan.run == run; });
          if (still_kept) {
            NoteForwardUploadSlot();
          }
        });
  }
}

void ChatPresenter::NoteForwardUploadSlot() {
  if (forward_upload_freed_ && !ForwardUploadBusy()) {
    forward_upload_freed_();
  }
}

bool ChatPresenter::ForwardUploadBusy() const {
  if (forward_run_ && (forward_run_->InFlight() || forward_run_->Progress().waiting_for_pace)) {
    return true; // under way, or waiting out the device's send pace to go again: nothing else may upload meanwhile
  }
  if (forward_orphans_.empty()) {
    return false;
  }
  const ForwardPorts* ports = forward_ports_ ? &*forward_ports_ : (facade_ports_ ? &*facade_ports_ : nullptr);
  const int64_t now = ports && ports->now_ms ? ports->now_ms() : SteadyNowMs();
  // Answered ones go; one the messaging layer never answers stops counting after kForwardOrphanBusyMs.
  std::erase_if(forward_orphans_, [now](const ForwardOrphan& orphan) {
    return !orphan.run->InFlight() || now - orphan.since_ms >= kForwardOrphanBusyMs;
  });
  return !forward_orphans_.empty();
}

bool ChatPresenter::ForwardNoticePending() {
  if (!forward_interrupted_ || !forward_interrupted_run_) {
    return false;
  }
  const ForwardPorts& ports = ForwardPortsNow();
  const std::string account = ports.account_id ? ports.account_id() : std::string();
  if (account != forward_interrupted_account_) {
    return false;
  }
  const ForwardRun& run = *forward_interrupted_run_;
  // The item under way answers in a while (a phone may only wake it when the app is back); not for ever.
  const int64_t now = ports.now_ms ? ports.now_ms() : SteadyNowMs();
  return run.InFlight() && now - forward_interrupted_at_ms_ < kForwardNoticeWaitMs;
}

std::optional<ChatPresenter::ForwardNotice> ChatPresenter::TakeForwardNotice() {
  if (!forward_interrupted_) {
    return std::nullopt;
  }
  const ForwardPorts& ports = ForwardPortsNow();
  const std::string account = ports.account_id ? ports.account_id() : std::string();
  if (account != forward_interrupted_account_) {
    return std::nullopt; // another account (or none yet) is looking: it stays for the account it belongs to
  }
  if (ForwardNoticePending()) {
    return std::nullopt;
  }
  forward_interrupted_ = false;
  std::shared_ptr<ForwardRun> run = std::move(forward_interrupted_run_);
  forward_interrupted_run_.reset();
  if (!run) {
    return ForwardNotice{ForwardStop::Interrupted, 0, 0};
  }
  const ForwardResult& result = run->Result();
  if (result.forwarded == 0) {
    return std::nullopt; // the item that was under way did not go out either: nothing was forwarded
  }
  return ForwardNotice{result.stop, result.forwarded, result.total_items};
}

bool ChatPresenter::TakeForwardInterrupted() {
  return TakeForwardNotice().has_value();
}

void ChatPresenter::ForgetThread(const std::string& thread_id) {
  NoteForwardSourceGone(thread_id);
  if (forward_selection_.Active() && forward_selection_.Thread() == thread_id) {
    forward_selection_.Clear();
  }
  if (prefs_) {
    prefs_->erase(thread_id);
  }
}

} // namespace pbr
