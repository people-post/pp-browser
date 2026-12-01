#include <stdexcept>
#include "gui/contacts/PeoplePickerController.h"

#include "lib/conversation/GroupPermissions.h"

#include "common/thread/ThreadRecordTypes.h"

#include "foundation/error/AppError.h"
#include "foundation/i18n/LocalizationService.h"
#include "foundation/platform/Platform.h"
#include "lib/calls/CallSessionLogic.h"
#include "lib/calls/CallTypes.h"
#include "lib/delivery/DirectChatTargetFromContact.h"
#include "lib/conversation/GroupTypes.h"
#include "common/thread/ThreadTypes.h"
#include "lib/people/ContactJson.h"
#include "lib/people/ContactTypes.h"
#include "lib/people/PeerDisplayLabel.h"
#include "lib/people/PeopleLookupFailure.h"
#include "lib/ui/ContextMenuHost.h"
#include "common/ValueJson.h"
#include "common/Utilities.h"
#include "lib/ui/ShellTypes.h"
#include "lib/people/ContactReachability.h"
#include "gui/CallActionsPorts.h"
#include "gui/ChatSessionPorts.h"
#include "gui/shell/DataModelHost.h"
#include "gui/FlowCoordinatorPorts.h"
#include "gui/UnlockEnsurePorts.h"
#include "gui/UserFeedback.h"

#include <algorithm>
#include <cctype>
#include <optional>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {
namespace {

constexpr const char* kStepSelect = "select";
constexpr const char* kStepName = "name";

bool ContactIsSelectable(const Contact& contact, const MessagingContactsPorts* ports) {
  if (contact.trust == TrustLevel::Blocked) {
    return false;
  }
  const DirectChatTarget target = DirectChatTargetFromContact(contact, ThreadChannel::E2ePublic);
  if (target.peer_identity_value.empty()) {
    return false;
  }
  if (ports != nullptr && ports->snapshot && ports->snapshot().messaging_ready && ports->is_contact_reachable) {
    return ports->is_contact_reachable(contact);
  }
  if (target.peer_identity_kind == ContactIdKindToString(mesh::ContactIdKind::PeerId) && contact.multiaddrs.empty()) {
    return false;
  }
  return true;
}

std::string ContactSubtitle(const Contact& contact) {
  for (const mesh::ContactId& id : contact.ids) {
    if (id.kind == mesh::ContactIdKind::Account && id.primary) {
      return ShortPersonId(id.value);
    }
  }
  for (const mesh::ContactId& id : contact.ids) {
    if (id.kind == mesh::ContactIdKind::PeerId) {
      return ShortPersonId(id.value);
    }
  }
  if (!contact.server_nickname.empty() && contact.server_nickname != contact.display_name) {
    return contact.server_nickname;
  }
  return {};
}

bool ContainsIgnoreCase(const std::string& hay, const std::string& query_lower) {
  if (query_lower.empty()) {
    return true;
  }
  std::string lower = hay;
  std::transform(lower.begin(), lower.end(), lower.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return lower.find(query_lower) != std::string::npos;
}

bool MatchesQuery(const Contact& contact, const std::string& query_lower) {
  if (query_lower.empty()) {
    return true;
  }
  if (ContainsIgnoreCase(contact.display_name, query_lower) ||
      ContainsIgnoreCase(contact.server_nickname, query_lower)) {
    return true;
  }
  for (const mesh::ContactId& id : contact.ids) {
    if (ContainsIgnoreCase(id.value, query_lower)) {
      return true;
    }
  }
  return false;
}

bool MatchesIdentityQuery(const std::string& title, const std::string& identity, const std::string& query_lower) {
  if (query_lower.empty()) {
    return true;
  }
  return ContainsIgnoreCase(title, query_lower) || ContainsIgnoreCase(identity, query_lower);
}

} // namespace

PeoplePickerController* PeoplePickerController::installed_instance_ = nullptr;

void PeoplePickerController::InstallInstance(PeoplePickerController& controller) {
  installed_instance_ = &controller;
}

void PeoplePickerController::ClearInstance() {
  installed_instance_ = nullptr;
}

PeoplePickerController& PeoplePickerController::Instance() {
  if (!installed_instance_) {
    throw std::runtime_error("PeoplePickerController not installed");
  }
  return *installed_instance_;
}

PeoplePickerController::PeoplePickerController() {
  redirectLogger("PeoplePickerController");
}
void PeoplePickerController::BindContactsPorts(MessagingContactsPorts ports) {
  contacts_ports_ = std::move(ports);
}

void PeoplePickerController::BindPickerPorts(MessagingPeoplePickerPorts ports) {
  picker_ports_ = std::move(ports);
}

void PeoplePickerController::BindUnlockEnsure(UnlockEnsurePorts ports) {
  unlock_ensure_ = std::move(ports);
}

void PeoplePickerController::BindChatPorts(ChatSessionPorts ports) {
  chat_ports_ = std::move(ports);
}

void PeoplePickerController::BindFlowCoordinator(FlowCoordinatorPorts ports) {
  flow_coordinator_ = std::move(ports);
}

void PeoplePickerController::BindCallActions(CallActionsPorts ports) {
  call_actions_ = std::move(ports);
}

void PeoplePickerController::BindShellNavigation(ShellNavigationPorts ports) {
  shell_navigation_ = std::move(ports);
}

void PeoplePickerController::BindShellFeedback(ShellFeedbackPorts ports) {
  shell_feedback_ = std::move(ports);
}

void PeoplePickerController::BindContactsNotify(ContactsNotifyPorts ports) {
  contacts_notify_ = std::move(ports);
}

void PeoplePickerController::BindSurfaceNotify(PeoplePickerSurfaceNotifyPorts ports) {
  surface_notify_ = std::move(ports);
}

PeoplePickerSurfaceSnapshot PeoplePickerController::BuildSurfaceSnapshot() const {
  PeoplePickerSurfaceSnapshot snap;
  snap.overlay_open = layer_id_ >= 0;
  return snap;
}

void PeoplePickerController::NotifySurfaceChanged() {
  if (surface_notify_.push_surface) {
    surface_notify_.push_surface(BuildSurfaceSnapshot());
  }
}

void PeoplePickerController::ShowToast(const std::string& message, const ToastDuration duration) {
  if (shell_feedback_.show_toast) {
    shell_feedback_.show_toast(message, duration);
  }
}

bool PeoplePickerController::MessagingInitialized() const {
  return contacts_ports_.snapshot && contacts_ports_.snapshot().initialized;
}

bool PeoplePickerController::MessagingReady() const {
  return contacts_ports_.snapshot && contacts_ports_.snapshot().messaging_ready;
}

bool PeoplePickerController::RegisterModel(ui::Context* context) {
  if (!context) {
    return false;
  }
  context_ = context;

  return DataModelHost::Instance().Register(context, "people_picker", [this](ui::DataModelConstructor& ctor) {
    auto& controller = *this;
    if (auto row_handle = ctor.RegisterStruct<PickerRow>()) {
      row_handle.RegisterMember("id", &PickerRow::id);
      row_handle.RegisterMember("title", &PickerRow::title);
      row_handle.RegisterMember("subtitle", &PickerRow::subtitle);
      row_handle.RegisterMember("selected", &PickerRow::selected);
      row_handle.RegisterMember("locked", &PickerRow::locked);
      row_handle.RegisterMember("disabled", &PickerRow::disabled);
    }
    if (auto item_handle = ctor.RegisterStruct<PreviewItemRow>()) {
      item_handle.RegisterMember("icon", &PreviewItemRow::icon);
      item_handle.RegisterMember("thumb", &PreviewItemRow::thumb);
      item_handle.RegisterMember("label", &PreviewItemRow::label);
      item_handle.RegisterMember("grey", &PreviewItemRow::grey);
    }
    if (auto member_handle = ctor.RegisterStruct<MemberSummaryRow>()) {
      member_handle.RegisterMember("title", &MemberSummaryRow::title);
    }
    ctor.RegisterArray<std::vector<PickerRow>>();
    ctor.RegisterArray<std::vector<MemberSummaryRow>>();
    ctor.RegisterArray<std::vector<PreviewItemRow>>();
    ctor.Bind("preview_items", &controller.preview_items_);
    ctor.Bind("preview_note", &controller.preview_note_);
    ctor.Bind("choose_refusal", &controller.choose_refusal_);
    ctor.Bind("rows", &controller.rows_);
    ctor.Bind("member_summary", &controller.member_summary_);
    ctor.Bind("search_query", &controller.search_query_);
    ctor.Bind("title", &controller.title_);
    ctor.Bind("step", &controller.step_);
    ctor.Bind("group_title", &controller.group_title_);
    ctor.Bind("group_title_help", &controller.group_title_help_);
    ctor.Bind("cta_label", &controller.cta_label_);
    ctor.Bind("cta_enabled", &controller.cta_enabled_);
    ctor.Bind("empty_hint", &controller.empty_hint_);
    ctor.Bind("full_hint", &controller.full_hint_);
    ctor.Bind("invite_hint", &controller.invite_hint_);
    ctor.Bind("show_checks", &controller.show_checks_);
    ctor.Bind("show_cta", &controller.show_cta_);
    ctor.Bind("show_add_members", &controller.show_add_members_);
    ctor.Bind("show_preview", &controller.show_preview_);
    ctor.Bind("preview_text", &controller.preview_text_);
    ctor.Bind("choose_mode", &controller.choose_mode_);
    ctor.Bind("show_call_video_option", &controller.show_call_video_option_);
    ctor.Bind("call_video_allowed", &controller.call_video_allowed_);
    ctor.BindEventCallback("toggle_contact", &PeoplePickerController::ToggleContactCallback);
    ctor.BindEventCallback("on_search_changed", &PeoplePickerController::OnSearchChangedCallback);
    ctor.BindEventCallback("confirm_picker", &PeoplePickerController::ConfirmCallback);
    ctor.BindEventCallback("cancel_picker", &PeoplePickerController::CancelCallback);
    ctor.BindEventCallback("back_picker", &PeoplePickerController::BackCallback);
    ctor.BindEventCallback("create_group", &PeoplePickerController::CreateGroupCallback);
    ctor.BindEventCallback("add_members", &PeoplePickerController::AddMembersCallback);
  });
}

void PeoplePickerController::OpenFree() {
  Open(PeoplePickerMode::Free, {});
}

void PeoplePickerController::OpenFromDm(const std::string& locked_contact_id) {
  if (locked_contact_id.empty()) {
    UserFeedback::Fail(Tr("people_picker.err.no_contact"));
    NotifySurfaceChanged();
    return;
  }
  Open(PeoplePickerMode::FromDm, {locked_contact_id});
}

void PeoplePickerController::OpenForGroupCall(const std::string& thread_id, const bool video_allowed) {
  if (!MessagingInitialized() || !picker_ports_.get_thread) {
    UserFeedback::Fail(Tr("people_picker.err.messaging_not_ready"));
    return;
  }
  auto thread = picker_ports_.get_thread(thread_id);
  if (!thread || !*thread || (*thread)->kind != ThreadKind::Group || !(*thread)->group_id) {
    UserFeedback::Fail(Tr("people_picker.err.group_required"));
    return;
  }
  Close();
  mode_ = PeoplePickerMode::GroupCall;
  call_thread_id_ = thread_id;
  call_id_.clear();
  // I1: carry the caller's voice/video menu choice into the picker's checkbox (still editable).
  call_video_allowed_ = video_allowed;
  show_call_video_option_ = true;
  locked_ids_.clear();
  selected_ids_.clear();
  identity_for_contact_.clear();
  search_query_ = "";
  step_ = kStepSelect;
  title_ = Tr("people_picker.title_group_call").c_str();
  empty_hint_ = Tr("people_picker.empty_group_call").c_str();
  SyncGroupCallRows();
  for (PickerRow& row : rows_) {
    selected_ids_.insert(row.id.c_str());
    row.selected = true;
  }
  UpdateCta();
  DirtyAll();
  PaneSpec spec;
  spec.key = "people_picker";
  spec.page_sheet = true;
  layer_id_ = shell_navigation_.push_layer ? shell_navigation_.push_layer(spec) : -1;
  RegisterFlow();
  NotifySurfaceChanged();
}

void PeoplePickerController::OpenForGroupMembers(const std::string& thread_id) {
  if (!MessagingInitialized() || !picker_ports_.get_thread || !picker_ports_.list_group_roster) {
    UserFeedback::Fail(Tr("people_picker.err.messaging_not_ready"));
    return;
  }
  auto thread = picker_ports_.get_thread(thread_id);
  if (!thread || !*thread || (*thread)->kind != ThreadKind::Group || !(*thread)->group_id) {
    UserFeedback::Fail(Tr("people_picker.err.group_required"));
    return;
  }
  Close();
  mode_ = PeoplePickerMode::GroupMembers;
  group_thread_id_ = thread_id;
  group_id_ = *(*thread)->group_id;
  group_sending_ = false;
  show_checks_ = false;
  show_cta_ = false;
  show_call_video_option_ = false;
  selected_ids_.clear();
  search_query_ = "";
  step_ = kStepSelect;
  title_ = Tr("people_picker.title_group_members").c_str();
  empty_hint_ = Tr("people_picker.empty_group_call").c_str();
  SyncGroupMemberRows();
  UpdateCta();
  DirtyAll();
  PaneSpec spec;
  spec.key = "people_picker";
  spec.page_sheet = true;
  layer_id_ = shell_navigation_.push_layer ? shell_navigation_.push_layer(spec) : -1;
  RegisterFlow();
  NotifySurfaceChanged();
}

void PeoplePickerController::OpenForGroupAddMembers(const std::string& thread_id) {
  if (!MessagingInitialized() || !picker_ports_.get_thread) {
    UserFeedback::Fail(Tr("people_picker.err.messaging_not_ready"));
    return;
  }
  auto thread = picker_ports_.get_thread(thread_id);
  if (!thread || !*thread || (*thread)->kind != ThreadKind::Group || !(*thread)->group_id) {
    UserFeedback::Fail(Tr("people_picker.err.group_required"));
    return;
  }
  Close();
  group_id_ = *(*thread)->group_id;
  group_thread_id_ = thread_id;
  OpenForGroupAddMember();
  add_returns_to_list_ = false;
}

void PeoplePickerController::OpenForGroupAddMember() {
  const std::string group_id = group_id_;
  const std::string thread_id = group_thread_id_;
  Close();
  add_returns_to_list_ = true;
  mode_ = PeoplePickerMode::GroupAddMember;
  group_id_ = group_id;
  group_thread_id_ = thread_id;
  group_sending_ = false;
  show_checks_ = true;
  show_cta_ = true;
  show_call_video_option_ = false;
  selected_ids_.clear();
  search_query_ = "";
  step_ = kStepSelect;
  title_ = Tr("people_picker.add_members").c_str();
  empty_hint_ = Tr("people_picker.empty_group_add").c_str();
  SyncGroupAddRows();
  UpdateCta();
  DirtyAll();
  PaneSpec spec;
  spec.key = "people_picker";
  spec.page_sheet = true;
  layer_id_ = shell_navigation_.push_layer ? shell_navigation_.push_layer(spec) : -1;
  RegisterFlow();
  NotifySurfaceChanged();
}

void PeoplePickerController::OpenForCallAddGuest(const std::string& call_id) {
  if (!MessagingInitialized() || call_id.empty()) {
    UserFeedback::Fail(Tr("people_picker.err.calls_unavailable"));
    return;
  }
  Close();
  mode_ = PeoplePickerMode::CallAddGuest;
  call_thread_id_.clear();
  call_id_ = call_id;
  call_video_allowed_ = false;
  show_call_video_option_ = false;
  locked_ids_.clear();
  selected_ids_.clear();
  identity_for_contact_.clear();
  search_query_ = "";
  step_ = kStepSelect;
  title_ = Tr("people_picker.title_call_add_guest").c_str();
  empty_hint_ = Tr("people_picker.empty").c_str();
  SyncCallAddGuestRows();
  UpdateCta();
  DirtyAll();
  PaneSpec spec;
  spec.key = "people_picker";
  spec.page_sheet = true;
  layer_id_ = shell_navigation_.push_layer ? shell_navigation_.push_layer(spec) : -1;
  RegisterFlow();
  NotifySurfaceChanged();
}

void PeoplePickerController::OpenForCallMakeGroup(const std::string& call_id) {
  if (!MessagingInitialized() || call_id.empty() || !picker_ports_.create_group_from_call) {
    UserFeedback::Fail(Tr("people_picker.err.calls_unavailable"));
    return;
  }
  Close();
  mode_ = PeoplePickerMode::CallMakeGroup;
  call_id_ = call_id;
  search_query_ = "";
  step_ = kStepSelect;
  title_ = SelectStepTitle().c_str();
  empty_hint_ = Tr("people_picker.empty").c_str();
  SyncCallMakeGroupRows();
  for (PickerRow& row : rows_) {
    selected_ids_.insert(row.id.c_str()); // everyone in the call to start with
    row.selected = true;
  }
  UpdateCta();
  DirtyAll();
  PaneSpec spec;
  spec.key = "people_picker";
  spec.page_sheet = true;
  layer_id_ = shell_navigation_.push_layer ? shell_navigation_.push_layer(spec) : -1;
  RegisterFlow();
  NotifySurfaceChanged();
}

void PeoplePickerController::OpenForResult(PeoplePickerChooseOptions options, PeoplePickerChooseDone done,
                                           std::function<void()> cancel) {
  if (!MessagingInitialized()) {
    UserFeedback::Fail(Tr("people_picker.err.messaging_not_ready"));
    if (cancel) {
      cancel(); // the caller's Forward button must not wait for a picker that never opened
    }
    return;
  }
  Open(PeoplePickerMode::ChooseTargets, {},
       [this, options = std::move(options), done = std::move(done), cancel = std::move(cancel)]() mutable {
         choose_options_ = std::move(options);
         choose_done_ = std::move(done);
         choose_cancel_ = std::move(cancel);
         choose_all_ = choose_options_.list ? choose_options_.list() : std::vector<ForwardTarget>{};
         preview_text_ = choose_options_.preview.c_str();
         preview_items_.clear();
         for (const ChoosePreviewItem& item : choose_options_.preview_items) {
           PreviewItemRow row;
           row.icon = item.icon.c_str();
           row.thumb = item.thumb_src.c_str();
           row.label = item.label.c_str();
           row.grey = item.grey;
           preview_items_.push_back(std::move(row));
         }
         preview_note_ = choose_options_.preview_note.c_str();
         choose_refusal_ = "";
         show_preview_ = !choose_options_.preview.empty() || !choose_options_.preview_items.empty();
         choose_mode_ = true;
         empty_hint_ = "";
       });
}

void PeoplePickerController::Open(PeoplePickerMode mode, std::unordered_set<std::string> locked_ids,
                                  std::function<void()> prepare) {
  if (!MessagingInitialized()) {
    UserFeedback::Fail(Tr("people_picker.err.messaging_not_ready"));
    NotifySurfaceChanged();
    return;
  }

  Close();

  call_thread_id_.clear();
  call_id_.clear();
  call_video_allowed_ = false;
  show_call_video_option_ = false;
  identity_for_contact_.clear();
  mode_ = mode;
  locked_ids_ = std::move(locked_ids);
  selected_ids_ = locked_ids_;
  search_query_ = "";
  step_ = kStepSelect;
  group_title_ = Tr("people_picker.default_group_title").c_str();
  group_title_help_ = Tr("people_picker.group_title_help").c_str();
  pending_member_ids_.clear();
  member_summary_.clear();
  empty_hint_ = Tr("people_picker.empty").c_str();
  if (prepare) {
    prepare();
  }
  title_ = SelectStepTitle().c_str();

  if (mode_ == PeoplePickerMode::ChooseTargets) {
    SyncChooseRows();
  } else {
    SyncRows();
  }
  UpdateCta();
  DirtyAll();

  PaneSpec spec;
  spec.key = "people_picker";
  // On the phone every picker is an iOS page sheet (Kenneth 2026-11-04); desktop keeps the centred panel.
  spec.page_sheet = true;
  if (mode_ == PeoplePickerMode::ChooseTargets && Platform::IsDesktop()) {
    // Forward to, on a computer: a centred card (people_picker_wide) in the modal frame. The other pickers keep the
    // phone's page, which a file path in rml_path keeps from being swapped for a `_wide` view.
    spec.rml_path = "people_picker_wide";
    spec.modal = true;
  }
  layer_id_ = shell_navigation_.push_layer ? shell_navigation_.push_layer(spec) : -1;
  RegisterFlow();
  NotifySurfaceChanged();
}

void PeoplePickerController::RegisterFlow() {
  if (!flow_coordinator_.begin_modal) {
    return;
  }
  flow_coordinator_.begin_modal(
      layer_id_,
      [this]() {
        if (step_ == kStepName) {
          GoBackToSelect();
          return true;
        }
        return false;
      },
      [this]() { OnFlowDismissed(); });
}

void PeoplePickerController::CloseChooseTargets() {
  if (mode_ == PeoplePickerMode::ChooseTargets && layer_id_ >= 0) {
    Close();
    NotifySurfaceChanged();
  }
}

void PeoplePickerController::UpdateChoosePreviewItems(const std::vector<ChoosePreviewItem>& items) {
  if (mode_ != PeoplePickerMode::ChooseTargets || layer_id_ < 0 || !choose_mode_ ||
      items.size() != preview_items_.size()) {
    return;
  }
  choose_options_.preview_items = items;
  for (size_t i = 0; i < items.size(); ++i) {
    preview_items_[i].thumb = items[i].thumb_src.c_str();
  }
  DataModelHost::Instance().Dirty("people_picker", "preview_items");
}

void PeoplePickerController::Close() {
  if (flow_coordinator_.end_modal) {
    flow_coordinator_.end_modal();
  }
  const int closing_id = layer_id_;
  layer_id_ = -1;
  ResetState();
  if (closing_id >= 0) {
    shell_navigation_.close_layer(closing_id);
  }
  DirtyAll();
}

void PeoplePickerController::OnFlowDismissed() {
  layer_id_ = -1;
  const std::function<void()> cancel = mode_ == PeoplePickerMode::ChooseTargets ? std::move(choose_cancel_) : nullptr;
  ResetState();
  DirtyAll();
  NotifySurfaceChanged();
  if (cancel) {
    cancel();
  }
}

void PeoplePickerController::ResetState() {
  ++invite_batch_; // a batch still in flight must not act on whatever opens next
  rows_.clear();
  member_summary_.clear();
  selected_ids_.clear();
  locked_ids_.clear();
  pending_member_ids_.clear();
  call_thread_id_.clear();
  call_id_.clear();
  call_video_allowed_ = false;
  show_call_video_option_ = false;
  identity_for_contact_.clear();
  group_id_.clear();
  group_thread_id_.clear();
  group_is_owner_ = false;
  group_sending_ = false;
  group_roster_count_ = 0;
  member_rows_.clear();
  choose_options_ = {};
  choose_done_ = nullptr;
  choose_cancel_ = nullptr;
  choose_all_.clear();
  preview_text_ = "";
  preview_items_.clear();
  preview_note_ = "";
  choose_refusal_ = "";
  show_preview_ = false;
  choose_mode_ = false;
  show_checks_ = true;
  show_cta_ = true;
  show_add_members_ = false;
  full_hint_ = "";
  invite_hint_ = "";
  search_query_ = "";
  step_ = kStepSelect;
  group_title_ = Tr("people_picker.default_group_title").c_str();
  group_title_help_ = Tr("people_picker.group_title_help").c_str();
  cta_enabled_ = false;
  empty_hint_ = Tr("people_picker.empty").c_str();
}

void PeoplePickerController::SyncRows() {
  rows_.clear();
  if (!MessagingInitialized() || !contacts_ports_.list_contacts) {
    return;
  }

  auto stored = contacts_ports_.list_contacts();
  if (!stored) {
    return;
  }

  std::string query = search_query_.c_str();
  std::transform(query.begin(), query.end(), query.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

  std::vector<Contact> candidates;
  candidates.reserve(stored->size());
  for (const Contact& contact : *stored) {
    const bool locked = locked_ids_.count(contact.id) > 0;
    if (!locked && !ContactIsSelectable(contact, MessagingReady() ? &contacts_ports_ : nullptr)) {
      continue;
    }
    if (!MatchesQuery(contact, query)) {
      continue;
    }
    candidates.push_back(contact);
  }

  for (const std::string& locked_id : locked_ids_) {
    const bool present =
        std::any_of(candidates.begin(), candidates.end(), [&](const Contact& c) { return c.id == locked_id; });
    if (present) {
      continue;
    }
    if (contacts_ports_.get_contact) {
      auto contact = contacts_ports_.get_contact(locked_id);
      if (contact && *contact) {
        candidates.push_back(**contact);
      }
    }
  }

  std::sort(candidates.begin(), candidates.end(),
            [](const Contact& a, const Contact& b) { return FormatContactTitle(a) < FormatContactTitle(b); });

  rows_.reserve(candidates.size());
  for (const Contact& contact : candidates) {
    PickerRow row;
    row.id = contact.id.c_str();
    row.title = FormatContactTitle(contact).c_str();
    if (row.title.empty()) {
      row.title = Tr("people_picker.unnamed").c_str();
    }
    row.subtitle = ContactSubtitle(contact).c_str();
    row.locked = locked_ids_.count(contact.id) > 0;
    row.selected = selected_ids_.count(contact.id) > 0 || row.locked;
    if (row.locked) {
      selected_ids_.insert(contact.id);
    }
    rows_.push_back(std::move(row));
  }
}

void PeoplePickerController::SyncChooseRows() {
  rows_.clear();
  std::string query = search_query_.c_str();
  std::transform(query.begin(), query.end(), query.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  const bool full = selected_ids_.size() >= choose_options_.max_targets;
  for (const ForwardTarget& target : choose_all_) {
    if (!ContainsIgnoreCase(target.title, query) && !ContainsIgnoreCase(target.subtitle, query)) {
      continue;
    }
    PickerRow row;
    row.id = target.Key().c_str();
    row.title = target.title.empty() ? Tr("people_picker.unnamed").c_str() : target.title.c_str();
    row.subtitle = target.subtitle.c_str();
    row.selected = selected_ids_.count(target.Key()) > 0;
    row.disabled = full && !row.selected; // greyed once the limit is reached
    rows_.push_back(std::move(row));
  }
}

void PeoplePickerController::OnToggleChoose(const std::string& key) {
  if (selected_ids_.count(key) > 0) {
    selected_ids_.erase(key);
  } else {
    if (selected_ids_.size() >= choose_options_.max_targets) {
      ShowToast(choose_options_.limit_message); // the pill says why this one cannot be chosen
      return;
    }
    selected_ids_.insert(key);
  }
  SyncChooseRows();
  UpdateCta();
  DirtyAll();
}

void PeoplePickerController::OnChooseConfirm() {
  std::vector<ForwardTarget> chosen;
  for (const ForwardTarget& target : choose_all_) {
    if (selected_ids_.count(target.Key()) > 0) {
      chosen.push_back(target);
    }
  }
  PeoplePickerChooseDone done = std::move(choose_done_);
  choose_done_ = nullptr;
  Close(); // closes first, then hands the choice back: the host is looking at its chat when it runs
  NotifySurfaceChanged();
  if (done && !chosen.empty()) {
    done(std::move(chosen));
  }
}

void PeoplePickerController::SyncGroupCallRows() {
  rows_.clear();
  identity_for_contact_.clear();
  if (!MessagingInitialized() || call_thread_id_.empty() || !picker_ports_.get_thread ||
      !picker_ports_.list_group_roster) {
    return;
  }
  auto thread = picker_ports_.get_thread(call_thread_id_);
  if (!thread || !*thread || !(*thread)->group_id) {
    return;
  }
  auto roster = picker_ports_.list_group_roster(*(*thread)->group_id);
  if (!roster) {
    return;
  }
  std::string local_identity;
  if (picker_ports_.local_account_identity) {
    if (auto identity = picker_ports_.local_account_identity()) {
      local_identity = *identity;
    }
  }
  std::string query = search_query_.c_str();
  std::transform(query.begin(), query.end(), query.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

  struct RowCandidate {
    std::string identity;
    std::string title;
    std::string subtitle;
  };
  std::vector<RowCandidate> candidates;
  for (const GroupRosterMember& member : *roster) {
    if (member.member_identity.empty() || member.member_identity == local_identity) {
      continue;
    }
    const std::string& identity = member.member_identity;

    std::optional<Contact> contact;
    if (!member.contact_id.empty() && contacts_ports_.get_contact) {
      if (auto loaded = contacts_ports_.get_contact(member.contact_id); loaded && *loaded) {
        contact = **loaded;
      }
    }
    if (!contact && picker_ports_.find_contact_by_identity) {
      if (auto found = picker_ports_.find_contact_by_identity(identity, mesh::ContactIdKind::Account);
          found && *found) {
        contact = **found;
      }
    }
    if (contact && contact->trust == TrustLevel::Blocked) {
      continue;
    }

    RowCandidate candidate;
    candidate.identity = identity;
    if (contact) {
      candidate.title = FormatContactTitle(*contact);
      candidate.subtitle = ContactSubtitle(*contact);
      if (!MatchesQuery(*contact, query) && !ContainsIgnoreCase(identity, query)) {
        continue;
      }
    } else {
      candidate.title = ShortPersonId(identity);
      if (!MatchesIdentityQuery(candidate.title, identity, query)) {
        continue;
      }
    }
    if (candidate.title.empty()) {
      candidate.title = Tr("people_picker.unnamed");
    }
    candidates.push_back(std::move(candidate));
  }
  std::sort(candidates.begin(), candidates.end(),
            [](const RowCandidate& a, const RowCandidate& b) { return a.title < b.title; });

  rows_.reserve(candidates.size());
  for (const RowCandidate& candidate : candidates) {
    PickerRow row;
    row.id = candidate.identity.c_str();
    row.title = candidate.title.c_str();
    row.subtitle = candidate.subtitle.c_str();
    row.locked = false;
    row.selected = selected_ids_.count(candidate.identity) > 0;
    identity_for_contact_[candidate.identity] = candidate.identity;
    rows_.push_back(std::move(row));
  }
}

std::optional<Contact> PeoplePickerController::ContactForMember(const GroupRosterMember& member) const {
  if (!member.contact_id.empty() && contacts_ports_.get_contact) {
    if (auto loaded = contacts_ports_.get_contact(member.contact_id); loaded && *loaded) {
      return **loaded;
    }
  }
  if (picker_ports_.find_contact_by_identity) {
    if (auto found = picker_ports_.find_contact_by_identity(member.member_identity, mesh::ContactIdKind::Account);
        found && *found) {
      return **found;
    }
  }
  return std::nullopt;
}

void PeoplePickerController::SyncGroupMemberRows() {
  rows_.clear();
  member_rows_.clear();
  show_add_members_ = false;
  if (!MessagingInitialized() || group_id_.empty() || !picker_ports_.list_group_roster) {
    return;
  }
  auto roster = picker_ports_.list_group_roster(group_id_);
  if (!roster) {
    return;
  }
  group_roster_count_ = static_cast<int>(roster->size());
  std::string local_identity;
  if (picker_ports_.local_account_identity) {
    if (auto identity = picker_ports_.local_account_identity()) {
      local_identity = *identity;
    }
  }
  local_identity_ = local_identity;
  // The engine decides by the group's recorded owner; the roster's role column can disagree.
  group_is_owner_ = false;
  if (picker_ports_.is_local_owner) {
    if (auto owner = picker_ports_.is_local_owner(group_id_)) {
      group_is_owner_ = *owner;
    }
  }
  group_viewer_role_ = group_is_owner_ ? MemberRole::Owner : ViewerRoleIn(group_id_);
  group_preset_ = PresetOf(group_id_);
  show_add_members_ = GroupAllows(GroupAction::Invite, group_viewer_role_, group_preset_); // G019
  std::unordered_set<std::string> unreachable;
  if (picker_ports_.list_unreachable_members) {
    for (const std::string& identity : picker_ports_.list_unreachable_members(group_id_)) {
      unreachable.insert(identity);
    }
  }
  std::string query = search_query_.c_str();
  std::transform(query.begin(), query.end(), query.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

  std::vector<GroupMemberRow> members;
  std::optional<GroupMemberRow> self_row;
  for (const GroupRosterMember& member : *roster) {
    if (member.member_identity.empty()) {
      continue;
    }
    if (member.member_identity == local_identity) {
      GroupMemberRow self = BuildGroupMemberRow(member, std::nullopt, false);
      self.title = Tr("people_picker.you");
      if (MatchesIdentityQuery(self.title, self.identity, query)) {
        self_row = std::move(self);
      }
      continue;
    }
    const std::optional<Contact> contact = ContactForMember(member);
    const std::string card_nickname = !contact && picker_ports_.kept_card_nickname
                                          ? picker_ports_.kept_card_nickname(member.member_identity)
                                          : std::string();
    GroupMemberRow row =
        BuildGroupMemberRow(member, contact, unreachable.count(member.member_identity) > 0, card_nickname);
    if (!MatchesIdentityQuery(row.title, row.identity, query)) {
      continue;
    }
    members.push_back(std::move(row));
  }
  SortGroupMemberRows(members);
  // This device's own row first, so the list counts the same people as "N members".
  if (self_row) {
    members.insert(members.begin(), std::move(*self_row));
  }
  FillGroupAccountability(members, *roster,
                          [this](const std::string& account) { return RemovedByCount(group_id_, account); });
  rows_.reserve(members.size());
  for (GroupMemberRow& member : members) {
    PickerRow row;
    row.id = member.identity.c_str();
    row.title = member.title.c_str();
    std::string subtitle;
    if (member.is_owner) {
      subtitle = Tr("people_picker.badge_owner");
    } else if (member.is_admin) {
      subtitle = Tr("people_picker.badge_admin");
    }
    if (member.unreachable) {
      subtitle += (subtitle.empty() ? "" : " · ") + Tr("people_picker.badge_unreachable");
    }
    if (!member.added_by.empty()) {
      // G019 5: who brought each member in.
      const std::string by = member.added_by == local_identity
                                 ? Tr("people_picker.added_by_you")
                                 : Tr("people_picker.added_by", {{"name", member.added_by_title}});
      subtitle += (subtitle.empty() ? "" : " · ") + by;
    }
    row.subtitle = subtitle.c_str();
    rows_.push_back(std::move(row));
    member_rows_[member.identity] = std::move(member);
  }
  // Invites this device sent that nobody has accepted yet (the owner's, or a member's, G019): below the members, never
  // counted as members.
  if (picker_ports_.list_invited_waiting) {
    std::unordered_set<std::string> roster_identities;
    for (const GroupRosterMember& member : *roster) {
      roster_identities.insert(member.member_identity);
    }
    const int64_t now_ms = util::NowUnixMs();
    std::vector<GroupMemberRow> invited;
    // One row a person, for the newest invite: a re-invite leaves the older one pending too.
    std::vector<PendingGroupInvite> waiting = picker_ports_.list_invited_waiting(group_id_);
    std::stable_sort(waiting.begin(), waiting.end(), [](const PendingGroupInvite& a, const PendingGroupInvite& b) {
      return a.created_at > b.created_at;
    });
    std::unordered_set<std::string> listed;
    for (const PendingGroupInvite& invite : waiting) {
      if (invite.invitee_identity.empty() || invite.invitee_identity == local_identity ||
          !listed.insert(invite.invitee_identity).second) {
        continue;
      }
      GroupRosterMember as_member;
      as_member.member_identity = invite.invitee_identity;
      const std::optional<Contact> contact = ContactForMember(as_member);
      const std::string card_nickname = !contact && picker_ports_.kept_card_nickname
                                            ? picker_ports_.kept_card_nickname(invite.invitee_identity)
                                            : std::string();
      std::optional<GroupMemberRow> row = BuildInvitedRow(invite, roster_identities, contact, now_ms, card_nickname);
      if (row && MatchesIdentityQuery(row->title, row->identity, query)) {
        invited.push_back(std::move(*row));
      }
    }
    std::stable_sort(invited.begin(), invited.end(),
                     [](const GroupMemberRow& a, const GroupMemberRow& b) { return a.title < b.title; });
    for (GroupMemberRow& member : invited) {
      PickerRow row;
      row.id = member.identity.c_str();
      row.title = member.title.c_str();
      row.subtitle = Tr(member.invited_stale ? "people_picker.invited_stale" : "people_picker.invited_waiting").c_str();
      rows_.push_back(std::move(row));
      member_rows_[member.identity] = std::move(member);
    }
  }
}

void PeoplePickerController::SyncGroupAddRows() {
  rows_.clear();
  member_rows_.clear();
  show_add_members_ = false;
  if (!MessagingInitialized() || group_id_.empty() || !contacts_ports_.list_contacts ||
      !picker_ports_.list_group_roster) {
    return;
  }
  auto roster = picker_ports_.list_group_roster(group_id_);
  auto stored = contacts_ports_.list_contacts();
  if (!roster || !stored) {
    return;
  }
  group_roster_count_ = static_cast<int>(roster->size());
  std::string local_identity;
  if (picker_ports_.local_account_identity) {
    if (auto identity = picker_ports_.local_account_identity()) {
      local_identity = *identity;
    }
  }
  std::unordered_set<std::string> roster_identities;
  for (const GroupRosterMember& member : *roster) {
    roster_identities.insert(member.member_identity);
  }
  std::unordered_set<std::string> invited_identities;
  if (picker_ports_.list_invited_waiting) {
    for (const PendingGroupInvite& invite : picker_ports_.list_invited_waiting(group_id_)) {
      invited_identities.insert(invite.invitee_identity);
    }
  }
  std::string query = search_query_.c_str();
  std::transform(query.begin(), query.end(), query.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

  std::vector<Contact> selectable;
  std::vector<AddMemberCandidate> candidates;
  for (const Contact& contact : *stored) {
    if (!ContactIsSelectable(contact, MessagingReady() ? &contacts_ports_ : nullptr) || !MatchesQuery(contact, query)) {
      continue;
    }
    candidates.push_back(
        {contact.id, DirectChatTargetFromContact(contact, ThreadChannel::E2ePublic).peer_identity_value});
    selectable.push_back(contact);
  }
  const std::vector<std::string> ids = AddMemberCandidateIds(candidates, roster_identities, local_identity);
  std::unordered_set<std::string> invited_contact_ids; // invited, no answer yet: still pickable, marked
  for (const AddMemberCandidate& candidate : candidates) {
    if (invited_identities.count(candidate.identity) > 0) {
      invited_contact_ids.insert(candidate.contact_id);
    }
  }
  std::vector<Contact> shown;
  for (const Contact& contact : selectable) {
    if (std::find(ids.begin(), ids.end(), contact.id) != ids.end()) {
      shown.push_back(contact);
    }
  }
  std::sort(shown.begin(), shown.end(),
            [](const Contact& a, const Contact& b) { return FormatContactTitle(a) < FormatContactTitle(b); });
  rows_.reserve(shown.size());
  for (const Contact& contact : shown) {
    PickerRow row;
    row.id = contact.id.c_str();
    row.title = FormatContactTitle(contact).c_str();
    if (row.title.empty()) {
      row.title = Tr("people_picker.unnamed").c_str();
    }
    row.subtitle = invited_contact_ids.count(contact.id) > 0 ? Tr("people_picker.already_invited").c_str()
                                                             : ContactSubtitle(contact).c_str();
    row.selected = selected_ids_.count(contact.id) > 0;
    rows_.push_back(std::move(row));
  }
}

void PeoplePickerController::RefreshGroupAddLimit() {
  const int selected = FreeSelectedCount();
  for (PickerRow& row : rows_) {
    row.disabled = GroupAddRowDisabled(group_roster_count_, selected, row.selected);
  }
  full_hint_ = GroupIsFull(group_roster_count_, selected)
                   ? Tr("people_picker.group_full", {{"max", std::to_string(kGroupMemberLimit)}}).c_str()
                   : "";
}

void PeoplePickerController::SyncCallAddGuestRows() {
  rows_.clear();
  identity_for_contact_.clear();
  if (!MessagingInitialized() || call_id_.empty() || !call_actions_.invite_identities ||
      !contacts_ports_.list_contacts || !picker_ports_.list_call_participants) {
    return;
  }
  std::unordered_set<std::string> joined_identities;
  if (auto participants = picker_ports_.list_call_participants(call_id_)) {
    for (const CallParticipant& row : *participants) {
      joined_identities.insert(row.identity);
    }
  }

  auto stored = contacts_ports_.list_contacts();
  if (!stored) {
    return;
  }
  std::string query = search_query_.c_str();
  std::transform(query.begin(), query.end(), query.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

  std::vector<Contact> candidates;
  for (const Contact& contact : *stored) {
    if (!ContactIsSelectable(contact, MessagingReady() ? &contacts_ports_ : nullptr)) {
      continue;
    }
    const DirectChatTarget target = DirectChatTargetFromContact(contact, ThreadChannel::E2ePublic);
    if (target.peer_identity_value.empty()) {
      continue;
    }
    // Joined only — Left/Declined remain selectable for re-invite after eject/drop.
    if (joined_identities.count(target.peer_identity_value) > 0) {
      continue;
    }
    // V062 2: in a group's call, someone outside the group only for a member the preset lets bring guests.
    if (call_actions_.may_add_to_call && !call_actions_.may_add_to_call(target.peer_identity_value)) {
      continue;
    }
    if (!MatchesQuery(contact, query)) {
      continue;
    }
    candidates.push_back(contact);
  }
  std::sort(candidates.begin(), candidates.end(),
            [](const Contact& a, const Contact& b) { return FormatContactTitle(a) < FormatContactTitle(b); });

  rows_.reserve(candidates.size());
  for (const Contact& contact : candidates) {
    const DirectChatTarget target = DirectChatTargetFromContact(contact, ThreadChannel::E2ePublic);
    PickerRow row;
    row.id = contact.id.c_str();
    row.title = FormatContactTitle(contact).c_str();
    if (row.title.empty()) {
      row.title = Tr("people_picker.unnamed").c_str();
    }
    row.subtitle = ContactSubtitle(contact).c_str();
    row.locked = false;
    row.selected = selected_ids_.count(contact.id) > 0;
    identity_for_contact_[contact.id] = target.peer_identity_value;
    rows_.push_back(std::move(row));
  }
}

void PeoplePickerController::SyncCallMakeGroupRows() {
  rows_.clear();
  if (!MessagingInitialized() || call_id_.empty() || !picker_ports_.list_call_participants) {
    return;
  }
  std::vector<std::string> joined;
  if (auto participants = picker_ports_.list_call_participants(call_id_)) {
    for (const CallParticipant& row : *participants) {
      joined.push_back(row.identity);
    }
  }
  std::string self;
  if (picker_ports_.local_account_identity) {
    self = picker_ports_.local_account_identity().value_or("");
  }
  std::string query = search_query_.c_str();
  std::transform(query.begin(), query.end(), query.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  for (const std::string& identity : CallMakeGroupPick(joined, self)) {
    const std::string title = CallMemberName(identity);
    if (!MatchesIdentityQuery(title, identity, query)) {
      continue;
    }
    PickerRow row;
    row.id = identity.c_str();
    row.title = title.c_str();
    std::optional<Contact> contact;
    if (picker_ports_.find_contact_by_identity) {
      if (auto found = picker_ports_.find_contact_by_identity(identity, mesh::ContactIdKind::Account); found) {
        contact = *found;
      }
    }
    row.subtitle = contact ? ContactSubtitle(*contact).c_str() : Tr("people_picker.in_this_call").c_str();
    row.selected = selected_ids_.count(identity) > 0;
    rows_.push_back(std::move(row));
  }
}

std::string PeoplePickerController::CallMemberName(const std::string& identity) const {
  if (picker_ports_.find_contact_by_identity) {
    if (auto contact = picker_ports_.find_contact_by_identity(identity, mesh::ContactIdKind::Account);
        contact && *contact) {
      if (std::string title = FormatContactTitle(**contact); !title.empty()) {
        return title;
      }
    }
  }
  if (picker_ports_.kept_card_nickname) {
    if (std::string nickname = picker_ports_.kept_card_nickname(identity); !nickname.empty()) {
      return nickname;
    }
  }
  return Tr("people_picker.unnamed");
}

std::string PeoplePickerController::DefaultGroupTitleFor(const std::vector<std::string>& ids) const {
  const std::string fallback = Tr("people_picker.default_group_title");
  if (mode_ != PeoplePickerMode::CallMakeGroup) {
    return fallback;
  }
  // The group's name is everyone's: the maker's own public name first, then the people picked.
  std::vector<std::string> names;
  names.push_back(picker_ports_.local_nickname ? picker_ports_.local_nickname() : std::string());
  for (const std::string& identity : ids) {
    names.push_back(CallMemberName(identity));
  }
  return DefaultCallGroupTitle(names, Tr("people_picker.name_separator"), fallback);
}

std::string PeoplePickerController::SelectStepTitle() const {
  switch (mode_) {
    case PeoplePickerMode::FromDm:
      return Tr("people_picker.title_add");
    case PeoplePickerMode::CallMakeGroup:
      return Tr("people_picker.title_call_make_group");
    case PeoplePickerMode::ChooseTargets:
      return choose_options_.title;
    default:
      return Tr("people_picker.title");
  }
}

void PeoplePickerController::UpdateCta() {
  const PeoplePickerCta cta = ComputePeoplePickerCta(mode_, FreeSelectedCount(), group_sending_);
  cta_enabled_ = cta != PeoplePickerCta::Disabled && cta != PeoplePickerCta::Inviting;
  if (mode_ == PeoplePickerMode::ChooseTargets) {
    // The forward's limits depend on how many chats are ticked: the host says why Send is off, and it stays off.
    const std::string why = choose_options_.refusal ? choose_options_.refusal(selected_ids_.size()) : std::string();
    choose_refusal_ = why.c_str();
    cta_enabled_ = cta_enabled_ && why.empty();
  }
  invite_hint_ = ShowInviteNeedsContactHint(cta, mode_) ? Tr("people_picker.invite_needs_contact").c_str() : "";
  if (mode_ == PeoplePickerMode::GroupAddMember) {
    RefreshGroupAddLimit();
  }
  switch (cta) {
    case PeoplePickerCta::Invite:
      cta_label_ = Tr("people_picker.cta_invite", {{"count", std::to_string(FreeSelectedCount())}}).c_str();
      break;
    case PeoplePickerCta::Inviting:
      cta_label_ = Tr("people_picker.cta_inviting").c_str();
      break;
    case PeoplePickerCta::Message:
      cta_label_ = Tr("people_picker.cta_message").c_str();
      break;
    case PeoplePickerCta::Send:
      cta_label_ = choose_options_.send_label.c_str();
      break;
    case PeoplePickerCta::CreateGroup:
      cta_label_ = Tr("people_picker.cta_next").c_str();
      break;
    case PeoplePickerCta::StartCall:
      if (mode_ == PeoplePickerMode::CallAddGuest) {
        cta_label_ = Tr("people_picker.cta_invite_to_call").c_str();
      } else {
        cta_label_ = Tr("people_picker.cta_start_call").c_str();
      }
      break;
    case PeoplePickerCta::Disabled:
    default:
      cta_label_ = Tr("people_picker.cta_select").c_str();
      break;
  }
  if (mode_ == PeoplePickerMode::ChooseTargets) {
    cta_label_ = choose_options_.send_label.c_str(); // the same word with nothing ticked (the button is greyed)
  }
}

int PeoplePickerController::FreeSelectedCount() const {
  int count = 0;
  for (const std::string& id : selected_ids_) {
    if (locked_ids_.count(id) == 0) {
      ++count;
    }
  }
  return count;
}

std::vector<std::string> PeoplePickerController::SelectedContactIds() const {
  std::vector<std::string> ids;
  ids.reserve(selected_ids_.size());
  for (const PickerRow& row : rows_) {
    if (selected_ids_.count(row.id.c_str()) > 0 || row.locked) {
      ids.push_back(row.id.c_str());
    }
  }
  for (const std::string& locked_id : locked_ids_) {
    if (std::find(ids.begin(), ids.end(), locked_id) == ids.end()) {
      ids.push_back(locked_id);
    }
  }
  for (const std::string& id : selected_ids_) {
    if (std::find(ids.begin(), ids.end(), id) == ids.end()) {
      ids.push_back(id);
    }
  }
  return ids;
}

std::vector<std::string> PeoplePickerController::SelectedInviteIdentities() const {
  std::vector<std::string> identities;
  for (const std::string& contact_id : SelectedContactIds()) {
    auto it = identity_for_contact_.find(contact_id);
    if (it != identity_for_contact_.end() && !it->second.empty()) {
      identities.push_back(it->second);
    }
  }
  return identities;
}

std::string PeoplePickerController::TitleForContactId(const std::string& contact_id) const {
  for (const PickerRow& row : rows_) {
    if (row.id.c_str() == contact_id) {
      return row.title.c_str();
    }
  }
  if (contacts_ports_.snapshot && contacts_ports_.snapshot().initialized && contacts_ports_.get_contact) {
    if (auto contact = contacts_ports_.get_contact(contact_id)) {
      if (*contact) {
        const std::string title = FormatContactTitle(**contact);
        return title.empty() ? Tr("people_picker.unnamed") : title;
      }
    }
  }
  return Tr("people_picker.unnamed");
}

std::string PeoplePickerController::TrimTitle(std::string title) const {
  while (!title.empty() && std::isspace(static_cast<unsigned char>(title.front()))) {
    title.erase(title.begin());
  }
  while (!title.empty() && std::isspace(static_cast<unsigned char>(title.back()))) {
    title.pop_back();
  }
  if (title.empty()) {
    title = Tr("people_picker.default_group_title");
  }
  return title;
}

void PeoplePickerController::DirtyAll() {
  auto& host = DataModelHost::Instance();
  host.Dirty("people_picker", "rows");
  host.Dirty("people_picker", "member_summary");
  host.Dirty("people_picker", "search_query");
  host.Dirty("people_picker", "title");
  host.Dirty("people_picker", "step");
  host.Dirty("people_picker", "group_title");
  host.Dirty("people_picker", "group_title_help");
  host.Dirty("people_picker", "cta_label");
  host.Dirty("people_picker", "cta_enabled");
  host.Dirty("people_picker", "empty_hint");
  host.Dirty("people_picker", "full_hint");
  host.Dirty("people_picker", "invite_hint");
  host.Dirty("people_picker", "show_checks");
  host.Dirty("people_picker", "show_cta");
  host.Dirty("people_picker", "show_add_members");
  host.Dirty("people_picker", "show_preview");
  host.Dirty("people_picker", "preview_text");
  host.Dirty("people_picker", "preview_items");
  host.Dirty("people_picker", "preview_note");
  host.Dirty("people_picker", "choose_refusal");
  host.Dirty("people_picker", "choose_mode");
}

void PeoplePickerController::ToggleContactCallback(ui::DataModelHandle /*model*/, ui::Event& ev,
                                                   const ui::VariantList& args) {
  if (args.empty() || args[0].GetType() != ui::Variant::STRING) {
    return;
  }
  PeoplePickerController& self = Instance();
  const std::string id(args[0].Get<ui::String>().c_str());
  if (self.mode_ == PeoplePickerMode::GroupMembers) {
    self.OnMemberTapped(id, MenuPositionBelowEvent(ev));
    return;
  }
  self.OnToggleContact(id);
}

void PeoplePickerController::AddMembersCallback(ui::DataModelHandle /*model*/, ui::Event& /*ev*/,
                                                const ui::VariantList& /*args*/) {
  Instance().OpenForGroupAddMember();
}

void PeoplePickerController::OnSearchChangedCallback(ui::DataModelHandle /*model*/, ui::Event& /*ev*/,
                                                     const ui::VariantList& /*args*/) {
  Instance().OnSearchChanged();
}

void PeoplePickerController::ConfirmCallback(ui::DataModelHandle /*model*/, ui::Event& /*ev*/,
                                             const ui::VariantList& /*args*/) {
  Instance().OnConfirm();
}

void PeoplePickerController::CancelCallback(ui::DataModelHandle /*model*/, ui::Event& /*ev*/,
                                            const ui::VariantList& /*args*/) {
  Instance().OnCancel();
}

void PeoplePickerController::BackCallback(ui::DataModelHandle /*model*/, ui::Event& /*ev*/,
                                          const ui::VariantList& /*args*/) {
  Instance().OnBack();
}

void PeoplePickerController::CreateGroupCallback(ui::DataModelHandle /*model*/, ui::Event& /*ev*/,
                                                 const ui::VariantList& /*args*/) {
  Instance().OnCreateGroup();
}

void PeoplePickerController::OnToggleContact(const std::string& contact_id) {
  if (contact_id.empty() || locked_ids_.count(contact_id) > 0 || group_sending_) {
    return;
  }
  if (mode_ == PeoplePickerMode::ChooseTargets) {
    OnToggleChoose(contact_id);
    return;
  }
  if (selected_ids_.count(contact_id) > 0) {
    selected_ids_.erase(contact_id);
  } else {
    if (mode_ == PeoplePickerMode::GroupAddMember &&
        GroupAddRowDisabled(group_roster_count_, FreeSelectedCount(), false)) {
      return;
    }
    selected_ids_.insert(contact_id);
  }
  for (PickerRow& row : rows_) {
    if (row.id.c_str() == contact_id) {
      row.selected = selected_ids_.count(contact_id) > 0;
      break;
    }
  }
  UpdateCta();
  DirtyAll();
}

void PeoplePickerController::OnSearchChanged() {
  if (mode_ == PeoplePickerMode::GroupCall) {
    SyncGroupCallRows();
  } else if (mode_ == PeoplePickerMode::CallAddGuest) {
    SyncCallAddGuestRows();
  } else if (mode_ == PeoplePickerMode::CallMakeGroup) {
    SyncCallMakeGroupRows();
  } else if (mode_ == PeoplePickerMode::GroupMembers) {
    SyncGroupMemberRows();
  } else if (mode_ == PeoplePickerMode::GroupAddMember) {
    SyncGroupAddRows();
  } else if (mode_ == PeoplePickerMode::ChooseTargets) {
    SyncChooseRows();
  } else {
    SyncRows();
  }
  UpdateCta();
  DirtyAll();
}

void PeoplePickerController::CloseAddMembers() {
  const std::string thread_id = group_thread_id_;
  const bool from_list = mode_ == PeoplePickerMode::GroupAddMember && !thread_id.empty() && add_returns_to_list_;
  Close();
  if (from_list) {
    OpenForGroupMembers(thread_id); // Add members is only opened from the member list
  }
}

void PeoplePickerController::OnCancel() {
  if (mode_ == PeoplePickerMode::ChooseTargets) {
    const std::function<void()> cancel = std::move(choose_cancel_);
    Close();
    NotifySurfaceChanged();
    if (cancel) {
      cancel();
    }
    return;
  }
  CloseAddMembers();
  NotifySurfaceChanged();
}

void PeoplePickerController::OnBack() {
  if (step_ == kStepName) {
    GoBackToSelect();
    NotifySurfaceChanged();
  }
}

void PeoplePickerController::OnConfirm() {
  if (!cta_enabled_) {
    return;
  }
  const PeoplePickerCta cta = ComputePeoplePickerCta(mode_, FreeSelectedCount(), group_sending_);
  if (cta == PeoplePickerCta::Send) {
    OnChooseConfirm();
    return;
  }
  if (cta == PeoplePickerCta::Invite) {
    OnInviteMembers();
    return;
  }
  if (cta == PeoplePickerCta::StartCall) {
    OnStartCall();
    return;
  }
  const std::vector<std::string> ids = SelectedContactIds();
  if (cta == PeoplePickerCta::Message) {
    if (ids.size() != 1) {
      return;
    }
    StartDirectMessage(ids.front());
    return;
  }
  if (cta == PeoplePickerCta::CreateGroup) {
    if (ids.size() < MinGroupPick(mode_)) {
      return;
    }
    AdvanceToNameStep(ids);
    NotifySurfaceChanged();
  }
}

void PeoplePickerController::OnStartCall() {
  if (!call_actions_.invite_identities && !call_actions_.start_with_invitees) {
    UserFeedback::Fail(Tr("people_picker.err.calls_unavailable"));
    return;
  }
  const std::vector<std::string> identities = SelectedInviteIdentities();
  if (identities.empty()) {
    UserFeedback::Fail(Tr("people_picker.err.select_one"));
    return;
  }
  if (picker_ports_.list_call_participants) {
    size_t joined = 1;
    if (mode_ == PeoplePickerMode::CallAddGuest && !call_id_.empty()) {
      if (auto count = picker_ports_.list_call_participants(call_id_)) {
        joined = count->size();
      }
      if (!CallSessionLogic::CanAcceptJoin(joined + identities.size() - 1)) {
        UserFeedback::Fail(Tr("people_picker.err.call_full"));
        return;
      }
    } else if (mode_ == PeoplePickerMode::GroupCall) {
      if (!CallSessionLogic::CanAcceptJoin(identities.size())) {
        UserFeedback::Fail(Tr("people_picker.err.too_many"));
        return;
      }
    }
  }
  // Close()/ResetState clears call_* fields — capture before dismissing the picker.
  const PeoplePickerMode mode = mode_;
  const std::string call_thread_id = call_thread_id_;
  const bool call_video_allowed = call_video_allowed_;
  Close();
  NotifySurfaceChanged();
  if (mode == PeoplePickerMode::CallAddGuest) {
    if (call_actions_.invite_identities) {
      call_actions_.invite_identities(identities);
    }
    return;
  }
  if (mode == PeoplePickerMode::GroupCall) {
    if (call_actions_.start_with_invitees) {
      (void)call_actions_.start_with_invitees(call_thread_id, call_video_allowed, identities);
    }
  }
}

void PeoplePickerController::OnInviteMembers() {
  if (group_sending_ || group_id_.empty() || !picker_ports_.invite_members_async) {
    return;
  }
  // Everyone picked, also those a later search hides.
  std::vector<std::string> contact_ids(selected_ids_.begin(), selected_ids_.end());
  std::unordered_map<std::string, std::string> names;
  for (const std::string& contact_id : contact_ids) {
    if (contacts_ports_.get_contact) {
      if (auto loaded = contacts_ports_.get_contact(contact_id); loaded && *loaded) {
        names[contact_id] = FormatContactTitle(**loaded);
      }
    }
  }
  if (contact_ids.empty()) {
    return;
  }
  group_sending_ = true;
  const uint64_t batch = ++invite_batch_;
  UpdateCta();
  DirtyAll();
  const std::string group_id = group_id_;
  picker_ports_.invite_members_async(group_id, std::move(contact_ids),
                                     [this, batch, group_id, names](GroupInviteBatchResult result) {
                                       OnInviteFinished(batch, group_id, names, result);
                                     });
}

void PeoplePickerController::OnInviteFinished(const uint64_t batch, const std::string& group_id,
                                              const std::unordered_map<std::string, std::string>& names,
                                              const GroupInviteBatchResult& result) {
  const bool still_here =
      layer_id_ >= 0 && mode_ == PeoplePickerMode::GroupAddMember && group_id_ == group_id && invite_batch_ == batch;
  if (still_here) {
    group_sending_ = false;
  }
  // All sent: nothing to add, the sheet closing says it. Some failed: the toast names who.
  if (!result.failed.empty()) {
    std::string failed_names;
    for (const auto& [contact_id, reason] : result.failed) {
      if (!failed_names.empty()) {
        failed_names += ", ";
      }
      auto it = names.find(contact_id);
      failed_names += it != names.end() ? it->second : Tr("people_picker.unnamed");
      log().warning << "Group invite not sent: " << reason;
    }
    ShowToast(Tr("people_picker.invite_partial", {{"ok", std::to_string(result.sent.size())},
                                                  {"failed", std::to_string(result.failed.size())},
                                                  {"names", failed_names}}),
              ToastDuration::Long);
  }
  if (still_here) {
    CloseAddMembers();
  }
  NotifySurfaceChanged();
}

void PeoplePickerController::OnMemberTapped(const std::string& identity, const ui::Vector2i menu_position) {
  auto found = member_rows_.find(identity);
  if (found == member_rows_.end()) {
    return;
  }
  const GroupMemberRow row = found->second;
  if (CompactLayout()) {
    ShowMemberTap(row, group_id_, group_viewer_role_,
                  row.identity == local_identity_ || row.identity == kLocalSelfContactId);
    return;
  }
  if (row.identity == local_identity_) {
    return;
  }
  // A member who taps a contact goes straight to the chat with them; an admin gets the menu (it may remove them).
  const bool may_remove = MayRemoveGroupMember(row, group_viewer_role_, group_preset_);
  const GroupMemberTap tap = DecideGroupMemberTap(row, false, group_viewer_role_, group_preset_);
  const bool bulk = std::any_of(tap.admin_actions.begin(), tap.admin_actions.end(), [](GroupMemberAction a) {
    return a == GroupMemberAction::RemoveEveryoneAdded || a == GroupMemberAction::ReinviteEveryoneRemoved;
  });
  if (!group_is_owner_ && !may_remove && !bulk && row.IsContact()) {
    StartDirectMessage(row.contact_id);
    return;
  }
  std::vector<ContextMenuAction> actions;
  if (row.IsContact()) {
    actions.push_back({"member_message", Tr("people_picker.cta_message"), nullptr,
                       [this, contact_id = row.contact_id]() { StartDirectMessage(contact_id); },
                       "../icons/message.svg"});
  } else {
    actions.push_back({"member_add_contact", Tr("people_picker.add_as_contact"), nullptr,
                       [this, row]() { AddMemberAsContact(row); }, "../icons/contacts.svg"});
  }
  if (group_is_owner_) {
    // A member already in the group needs no invite; resend only to someone still waiting or out of reach.
    if (row.IsContact() && (row.invited || row.unreachable)) {
      actions.push_back({"member_reinvite", Tr("people_picker.reinvite"), nullptr,
                         [this, group_id = group_id_, row]() { ReinviteMember(group_id, row); }, "../icons/group.svg"});
    }
    if (!row.invited && !row.is_owner) {
      actions.push_back({row.is_admin ? "member_remove_admin" : "member_make_admin",
                         Tr(row.is_admin ? "people_picker.remove_admin" : "people_picker.make_admin"), nullptr,
                         [this, group_id = group_id_, row]() { SetMemberAdmin(group_id, row, !row.is_admin); },
                         "../icons/v2/shield.svg"});
    }
  }
  if (may_remove) {
    actions.push_back({"member_remove", Tr("people_picker.remove_from_group"), nullptr,
                       [this, group_id = group_id_, row]() { RemoveMember(group_id, row); }, "../icons/trash.svg",
                       true});
  }
  // G020 6: the bulk remedies.
  for (const GroupMemberAction action : tap.admin_actions) {
    if (action == GroupMemberAction::ReinviteEveryoneRemoved) {
      actions.push_back(
          {"member_reinvite_removed", Tr("people_picker.reinvite_everyone_removed", {{"name", row.title}}), nullptr,
           [this, group_id = group_id_, row]() { ReinviteEveryoneRemovedBy(group_id, row); }, "../icons/group.svg"});
    } else if (action == GroupMemberAction::RemoveEveryoneAdded) {
      actions.push_back({"member_remove_added", Tr("people_picker.remove_everyone_added", {{"name", row.title}}),
                         nullptr, [this, group_id = group_id_, row]() { RemoveEveryoneAddedBy(group_id, row); },
                         "../icons/trash.svg", true});
    }
  }
  ContextMenuHost::Instance().ShowActions(menu_position, std::move(actions));
}

bool PeoplePickerController::CompactLayout() const {
  return shell_navigation_.snapshot && shell_navigation_.snapshot().layout_mode == LayoutMode::Compact;
}

std::optional<PeoplePickerController::MemberInGroup> PeoplePickerController::FindMemberInGroup(
    const std::string& thread_id, const std::function<bool(const GroupRosterMember&)>& matches) const {
  if (!MessagingInitialized() || !picker_ports_.get_thread || !picker_ports_.list_group_roster) {
    return std::nullopt;
  }
  auto thread = picker_ports_.get_thread(thread_id);
  if (!thread || !*thread || (*thread)->kind != ThreadKind::Group || !(*thread)->group_id) {
    return std::nullopt;
  }
  MemberInGroup found;
  found.group_id = *(*thread)->group_id;
  auto roster = picker_ports_.list_group_roster(found.group_id);
  if (!roster) {
    return std::nullopt;
  }
  const auto member = std::find_if(roster->begin(), roster->end(), matches);
  if (member == roster->end()) {
    return std::nullopt;
  }
  const std::string& identity = member->member_identity;
  std::string local_identity;
  if (picker_ports_.local_account_identity) {
    if (auto local = picker_ports_.local_account_identity()) {
      local_identity = *local;
    }
  }
  if (picker_ports_.is_local_owner) {
    if (auto owner = picker_ports_.is_local_owner(found.group_id); owner && *owner) {
      found.viewer_role = MemberRole::Owner;
    }
  }
  if (found.viewer_role != MemberRole::Owner) {
    found.viewer_role = ViewerRoleIn(found.group_id);
  }
  found.preset = PresetOf(found.group_id);
  bool unreachable = false;
  if (picker_ports_.list_unreachable_members) {
    const std::vector<std::string> list = picker_ports_.list_unreachable_members(found.group_id);
    unreachable = std::find(list.begin(), list.end(), identity) != list.end();
  }
  const std::optional<Contact> contact = ContactForMember(*member);
  const std::string nickname =
      !contact && picker_ports_.kept_card_nickname ? picker_ports_.kept_card_nickname(identity) : std::string();
  found.row = BuildGroupMemberRow(*member, contact, unreachable, nickname);
  std::vector<GroupMemberRow> one{found.row};
  FillGroupAccountability(
      one, *roster, [this, &found](const std::string& account) { return RemovedByCount(found.group_id, account); });
  found.row = std::move(one.front());
  found.is_self = identity == local_identity || identity == kLocalSelfContactId;
  return found;
}

void PeoplePickerController::TapGroupMember(const std::string& thread_id, const std::string& identity) {
  if (identity.empty()) {
    return;
  }
  const auto found =
      FindMemberInGroup(thread_id, [&identity](const GroupRosterMember& m) { return m.member_identity == identity; });
  if (found) {
    ShowMemberTap(found->row, found->group_id, found->viewer_role, found->is_self);
  }
}

void PeoplePickerController::OfferGroupAdmin(const std::string& thread_id, const std::string& sender) {
  if (sender.empty()) {
    return;
  }
  // The sender is the account id of someone who is not a contact, or the contact's id.
  const auto found = FindMemberInGroup(thread_id, [this, &sender](const GroupRosterMember& m) {
    if (m.member_identity == sender || (!m.contact_id.empty() && m.contact_id == sender)) {
      return true;
    }
    const std::optional<Contact> contact = ContactForMember(m);
    return contact && contact->id == sender;
  });
  if (!found) {
    return;
  }
  OfferAdminCard(DecideGroupMemberTap(found->row, found->is_self, found->viewer_role, found->preset), found->group_id,
                 found->row);
}

void PeoplePickerController::ShowMemberTap(const GroupMemberRow& row, const std::string& group_id,
                                           const MemberRole viewer_role, const bool is_self) {
  const GroupMemberTap tap = DecideGroupMemberTap(row, is_self, viewer_role, PresetOf(group_id));
  if (tap.kind == GroupMemberTap::Kind::Nothing) {
    return;
  }
  // Everyone, the owner too, goes to the profile (Kenneth 2026-11-04); the owner's has the admin card at its bottom.
  OpenMemberProfile(row);
  OfferAdminCard(tap, group_id, row);
}

void PeoplePickerController::OfferAdminCard(const GroupMemberTap& tap, const std::string& group_id,
                                            const GroupMemberRow& row) {
  if (group_id.empty() || !contacts_notify_.set_group_admin) {
    return;
  }
  GroupAdminCard card;
  // The "In this group" row: their role, and who brought them in (the same words as the member list).
  card.role_text = Tr(row.is_owner   ? "people_picker.badge_owner"
                      : row.is_admin ? "people_picker.badge_admin"
                                     : "contacts.group_role_member");
  std::string local_identity;
  if (picker_ports_.local_account_identity) {
    if (auto identity = picker_ports_.local_account_identity()) {
      local_identity = *identity;
    }
  }
  if (!row.added_by.empty()) {
    card.role_text +=
        " · " + (row.added_by == local_identity ? Tr("people_picker.added_by_you")
                                                : Tr("people_picker.added_by", {{"name", row.added_by_title}}));
  }
  for (const GroupMemberAction action : tap.admin_actions) {
    switch (action) {
      case GroupMemberAction::Reinvite:
        card.can_reinvite = true;
        card.reinvite = [this, group_id, row]() { ReinviteMember(group_id, row); };
        break;
      case GroupMemberAction::MakeAdmin:
      case GroupMemberAction::RemoveAdmin: {
        const bool admin = action == GroupMemberAction::MakeAdmin;
        card.can_set_admin = true;
        card.is_admin = !admin;
        card.set_admin = [this, group_id, row, admin]() { SetMemberAdmin(group_id, row, admin); };
        break;
      }
      case GroupMemberAction::Remove:
        card.can_remove = true;
        card.remove = [this, group_id, row](std::function<void()> done) {
          RemoveMember(group_id, row, std::move(done));
        };
        break;
      case GroupMemberAction::RemoveEveryoneAdded:
        card.remove_added_label = Tr("people_picker.remove_everyone_added", {{"name", row.title}});
        card.remove_added = [this, group_id, row]() { RemoveEveryoneAddedBy(group_id, row); };
        break;
      case GroupMemberAction::ReinviteEveryoneRemoved:
        card.reinvite_removed_label = Tr("people_picker.reinvite_everyone_removed", {{"name", row.title}});
        card.reinvite_removed = [this, group_id, row]() { ReinviteEveryoneRemovedBy(group_id, row); };
        break;
    }
  }
  switch (tap.reinvite_note) {
    case GroupReinviteNote::NotJoined:
      card.reinvite_note = Tr("contacts.group_admin.not_joined");
      break;
    case GroupReinviteNote::Unreachable:
      card.reinvite_note = Tr("group_info.unreachable");
      break;
    case GroupReinviteNote::None:
      break;
  }
  contacts_notify_.set_group_admin(std::move(card));
}

void PeoplePickerController::OpenMemberProfile(const GroupMemberRow& row) {
  if (row.IsContact()) {
    if (contacts_notify_.select_contact_sheet) {
      contacts_notify_.select_contact_sheet(row.contact_id);
    }
    return;
  }
  if (contacts_notify_.show_member_sheet) {
    contacts_notify_.show_member_sheet(row.identity, row.title, std::string(), /*from_dm=*/false);
  }
}

void PeoplePickerController::ReinviteMember(const std::string& group_id, const GroupMemberRow& row) {
  if (group_id.empty() || !picker_ports_.invite_members_async) {
    return;
  }
  picker_ports_.invite_members_async(
      group_id, {row.contact_id}, [this, name = row.title](GroupInviteBatchResult result) {
        if (!result.failed.empty()) {
          log().warning << "Group re-invite not sent: " << result.failed.front().second;
          ShowToast(Tr("people_picker.invite_partial", {{"ok", "0"}, {"failed", "1"}, {"names", name}}),
                    ToastDuration::Long);
          return;
        }
        if (mode_ == PeoplePickerMode::GroupMembers) {
          SyncGroupMemberRows();
          NotifySurfaceChanged();
        }
      });
}

void PeoplePickerController::SetMemberAdmin(const std::string& group_id, const GroupMemberRow& row, const bool admin) {
  if (group_id.empty() || !picker_ports_.set_member_role) {
    return;
  }
  if (auto set = picker_ports_.set_member_role(group_id, row.identity, admin ? MemberRole::Admin : MemberRole::Member);
      !set) {
    UserFeedback::Fail(set.error().message);
    return;
  }
  // The person's page keeps its card, now offering the other way round.
  GroupMemberRow updated = row;
  updated.is_admin = admin;
  OfferAdminCard(DecideGroupMemberTap(updated, false, MemberRole::Owner, PresetOf(group_id)), group_id, updated);
  if (contacts_ports_.notify_thread_changed) {
    contacts_ports_.notify_thread_changed();
  }
  if (layer_id_ >= 0 && mode_ == PeoplePickerMode::GroupMembers && group_id_ == group_id) {
    SyncGroupMemberRows();
    DirtyAll();
  }
  NotifySurfaceChanged();
}

void PeoplePickerController::RemoveMember(const std::string& group_id, const GroupMemberRow& row,
                                          std::function<void()> removed) {
  if (!shell_feedback_.show_confirm_destructive) {
    return;
  }
  shell_feedback_.show_confirm_destructive(
      Tr("chat.group.remove_member_title"), Tr("chat.group.remove_member_confirm", {{"name", row.title}}),
      [this, group_id, identity = row.identity, name = row.title, removed = std::move(removed)](const bool ok) {
        if (!ok || group_id.empty() || !picker_ports_.remove_member_by_identity) {
          return;
        }
        if (auto removed = picker_ports_.remove_member_by_identity(group_id, identity); !removed) {
          UserFeedback::Fail(removed.error().message);
          return;
        }
        if (contacts_ports_.notify_thread_changed) {
          contacts_ports_.notify_thread_changed();
        }
        if (layer_id_ >= 0 && mode_ == PeoplePickerMode::GroupMembers && group_id_ == group_id) {
          SyncGroupMemberRows();
          DirtyAll();
        }
        NotifySurfaceChanged();
        if (removed) {
          removed();
        }
      },
      {});
}

MemberRole PeoplePickerController::ViewerRoleIn(const std::string& group_id) const {
  if (picker_ports_.local_group_role) {
    return picker_ports_.local_group_role(group_id).value_or(MemberRole::Member);
  }
  return MemberRole::Member;
}

GroupPreset PeoplePickerController::PresetOf(const std::string& group_id) const {
  return picker_ports_.group_preset ? picker_ports_.group_preset(group_id) : GroupPreset::Open;
}

size_t PeoplePickerController::RemovedByCount(const std::string& group_id, const std::string& account) const {
  return picker_ports_.accounts_removed_by ? picker_ports_.accounts_removed_by(group_id, account).size() : 0;
}

void PeoplePickerController::RemoveEveryoneAddedBy(const std::string& group_id, const GroupMemberRow& row) {
  if (!shell_feedback_.show_confirm_destructive || !picker_ports_.remove_everyone_added_by) {
    return;
  }
  shell_feedback_.show_confirm_destructive(
      Tr("people_picker.remove_everyone_added_title"),
      Tr("people_picker.remove_everyone_added_confirm",
         {{"name", row.title}, {"count", std::to_string(row.added_count)}}),
      [this, group_id, identity = row.identity](const bool ok) {
        if (!ok) {
          return;
        }
        auto removed = picker_ports_.remove_everyone_added_by(group_id, identity);
        if (!removed) {
          UserFeedback::Fail(removed.error().message);
          return;
        }
        AfterGroupChange(group_id);
      },
      Tr("people_picker.remove_everyone_added_ok"));
}

void PeoplePickerController::ReinviteEveryoneRemovedBy(const std::string& group_id, const GroupMemberRow& row) {
  if (!shell_feedback_.show_confirm || !picker_ports_.reinvite_everyone_removed_by) {
    return;
  }
  shell_feedback_.show_confirm(
      Tr("people_picker.reinvite_everyone_removed_title"),
      Tr("people_picker.reinvite_everyone_removed_confirm",
         {{"name", row.title}, {"count", std::to_string(row.removed_count)}}),
      [this, group_id, identity = row.identity](const bool ok) {
        if (!ok) {
          return;
        }
        auto invited = picker_ports_.reinvite_everyone_removed_by(group_id, identity);
        if (!invited) {
          UserFeedback::Fail(invited.error().message);
          return;
        }
        AfterGroupChange(group_id);
      },
      Tr("people_picker.reinvite_everyone_removed_ok"));
}

void PeoplePickerController::AfterGroupChange(const std::string& group_id) {
  if (contacts_ports_.notify_thread_changed) {
    contacts_ports_.notify_thread_changed();
  }
  if (layer_id_ >= 0 && mode_ == PeoplePickerMode::GroupMembers && group_id_ == group_id) {
    SyncGroupMemberRows();
    DirtyAll();
  }
  NotifySurfaceChanged();
}

void PeoplePickerController::AddMemberAsContact(const GroupMemberRow& row) {
  if (!picker_ports_.dispatch_action_async) {
    return;
  }
  // Keys come from the client's own directory lookup for this account id, never from the group.
  Object payload;
  payload.set("type", "add_contact");
  payload.set("account_id", row.identity);
  picker_ports_.dispatch_action_async(
      DumpJson(payload), [this, name = row.title](Roe<std::optional<std::string>> added) {
        if (!added) {
          switch (ClassifyPeopleLookupError(added.error())) {
            case PeopleLookupFailure::NotFound:
              UserFeedback::Fail(Tr("contacts.err.user_not_found"));
              break;
            case PeopleLookupFailure::DirectoryUnreachable:
              UserFeedback::Fail(Tr("contacts.err.directory_unreachable"));
              break;
            case PeopleLookupFailure::Other:
              log().warning << "Add member as contact failed: " << AppError::Log(added.error());
              UserFeedback::Fail(Tr("contacts.err.add"));
              break;
          }
          return;
        }
        ShowToast(Tr("contacts.added", {{"name", name}}));
        if (layer_id_ >= 0 && mode_ == PeoplePickerMode::GroupMembers) {
          SyncGroupMemberRows();
          DirtyAll();
        }
        NotifySurfaceChanged();
      });
}

void PeoplePickerController::AdvanceToNameStep(const std::vector<std::string>& member_contact_ids) {
  pending_member_ids_ = member_contact_ids;
  member_summary_.clear();
  member_summary_.reserve(member_contact_ids.size());
  for (const std::string& contact_id : member_contact_ids) {
    MemberSummaryRow row;
    row.title = TitleForContactId(contact_id).c_str();
    member_summary_.push_back(std::move(row));
  }
  step_ = kStepName;
  title_ = Tr("people_picker.group_title_prompt").c_str();
  group_title_ = DefaultGroupTitleFor(member_contact_ids).c_str();
  DirtyAll();
}

void PeoplePickerController::GoBackToSelect() {
  step_ = kStepSelect;
  pending_member_ids_.clear();
  member_summary_.clear();
  title_ = SelectStepTitle().c_str();
  UpdateCta();
  DirtyAll();
}

void PeoplePickerController::OnCreateGroup() {
  if (pending_member_ids_.size() < MinGroupPick(mode_)) {
    return;
  }
  CreateGroupWithTitle(pending_member_ids_, group_title_.c_str());
}

void PeoplePickerController::FinishOpenThread() {
  Close();
  if (shell_navigation_.close_page_sheets) {
    shell_navigation_.close_page_sheets(); // a chat opened from sheets stacked over each other: all of them go
  }
  if (shell_navigation_.select_nav_tab) {
    shell_navigation_.select_nav_tab(NavTab::Sessions);
  }
  if (shell_navigation_.set_primary_pane) {
    shell_navigation_.set_primary_pane("chat");
  }
  if (chat_ports_.finalize_thread_display) {
    chat_ports_.finalize_thread_display();
  }
  NotifySurfaceChanged();
}

void PeoplePickerController::StartDirectMessage(const std::string& contact_id) {
  // The everyday chat, same as "Message" on the contact page (not the safety-code chat).
  auto contact = contacts_ports_.get_contact ? contacts_ports_.get_contact(contact_id)
                                             : Roe<std::optional<Contact>>::error(Error("contacts port unavailable"));
  if (contact && *contact && contacts_ports_.register_contact_direct_endpoints) {
    contacts_ports_.register_contact_direct_endpoints(**contact);
  }
  auto thread = contacts_ports_.find_or_create_direct_thread
                    ? contacts_ports_.find_or_create_direct_thread(contact_id, ThreadChannel::E2ePublic)
                    : Roe<Thread>::error(Error("contacts port unavailable"));
  if (!thread) {
    UserFeedback::Fail(thread.error().message);
    NotifySurfaceChanged();
    return;
  }
  if (contacts_ports_.warm_peer_for_thread) {
    contacts_ports_.warm_peer_for_thread(thread->id);
  }
  FinishOpenThread();
}

void PeoplePickerController::CreateGroupWithTitle(const std::vector<std::string>& member_contact_ids,
                                                  std::string title) {
  if (!unlock_ensure_.ensure_unlocked) {
    return;
  }
  // G022: from a call the pick is accounts, and the group is made "during the call" (its invites say which).
  const std::string from_call = mode_ == PeoplePickerMode::CallMakeGroup ? call_id_ : std::string();
  unlock_ensure_.ensure_unlocked(
      [this, member_contact_ids, from_call, title = TrimTitle(std::move(title))](const bool unlocked) {
        if (!unlocked) {
          ShowToast(Tr("people_picker.pin_required"));
          NotifySurfaceChanged();
          return;
        }
        Roe<Thread> thread = Roe<Thread>::error(Error("picker port unavailable"));
        if (!from_call.empty() && picker_ports_.create_group_from_call) {
          thread = picker_ports_.create_group_from_call(title, from_call, member_contact_ids);
        } else if (from_call.empty() && picker_ports_.create_group) {
          thread = picker_ports_.create_group(title, member_contact_ids);
        }
        if (!thread) {
          UserFeedback::Fail(thread.error().message);
          NotifySurfaceChanged();
          return;
        }
        FinishOpenThread();
      });
}

} // namespace pbr
