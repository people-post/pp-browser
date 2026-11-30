#include "gui/chat/ChatThreadChrome.h"

#include "gui/chat/AiImageAttach.h"
#include "gui/chat/ChatDataModel.h"
#include "gui/chat/PeerLinkText.h"
#include "foundation/crypto/CryptoTypes.h"
#include "foundation/i18n/LocalizationService.h"
#include "foundation/platform/DeploymentProfile.h"
#include "foundation/product/DevTools.h"
#include "common/Logger.h"
#include "common/thread/SyncStateTypes.h"
#include "common/thread/ThreadTypes.h"
#include "lib/people/AvatarGlyph.h"
#include "lib/people/PeerDisplayLabel.h"
#include "feature/presenters/StrangerChat.h"

#include <ui/Core.h>
#include <ui/base/SystemInterface.h>
#include "common/PbrCompat.h"

namespace pbr {

void ChatThreadChrome::BindConversationsFacade(ConversationsFacade* facade) {
  facade_ = facade;
}

void ChatThreadChrome::BindShellNavigation(ShellNavigationPorts ports) {
  shell_navigation_ = std::move(ports);
}

void ChatThreadChrome::BindShellFeedback(ShellFeedbackPorts ports) {
  shell_feedback_ = std::move(ports);
}

namespace {

// The transport's own failure text is for the log; the header shows PeerLinkText instead.
void LogPeerLinkDetail(const std::string& detail) {
  static auto logger = logging::getLogger("ChatThreadChrome");
  static std::string last;
  if (detail == last) {
    return;
  }
  last = detail;
  if (!detail.empty()) {
    logger.debug << "peer link: " << detail;
  }
}

void NotifySurfaceChanged(const std::function<void()>& notify) {
  if (notify) {
    notify();
  }
}

void ShowConfirm(const ShellFeedbackPorts& ports, const std::string& title, const std::string& message,
                 std::function<void(bool)> on_result) {
  if (ports.show_confirm) {
    ports.show_confirm(title, message, std::move(on_result), {});
  }
}

void ShowConfirmWithCheckbox(const ShellFeedbackPorts& ports, const std::string& title, const std::string& message,
                             const std::string& checkbox_label, const bool checkbox_default,
                             std::function<void(bool, bool)> on_result) {
  if (ports.show_confirm_with_checkbox) {
    ports.show_confirm_with_checkbox(title, message, checkbox_label, checkbox_default, std::move(on_result), {});
  }
}

bool PortsMessagingReady(ConversationsFacade* facade) {
  return facade && facade->Snapshot().messaging_ready;
}

std::string ActiveThreadId(ConversationsFacade* facade) {
  return facade ? facade->ActiveThreadId() : std::string{};
}

} // namespace

ChatThreadChrome::ChatThreadChrome(View view, bool& messaging_ready, bool& mesh_ready)
    : view_(view), messaging_ready_(messaging_ready), mesh_ready_(mesh_ready) {}

bool ChatThreadChrome::ShowAttachWithoutThread() const {
  const AiAttachInfo info = ai_attach_info_ ? ai_attach_info_() : AiAttachInfo{};
  return ShowAttachButton({.ai_composer = info.home, .brief_preset = info.brief_preset, .ai_usable = info.ai_usable});
}

void ChatThreadChrome::ResetPanelState() {
  view_.thread_title = "";
  view_.thread_subtitle = "";
  view_.thread_phone_subtitle = "";
  view_.peer_link_status = "";
  view_.peer_link_banner = "";
  view_.show_peer_link = false;
  view_.show_peer_link_banner = false;
  view_.peer_link_direct = false;
  view_.peer_link_via_hop = false;
  view_.peer_link_via_relay = false;
  view_.peer_link_connecting = false;
  view_.peer_link_degraded = false;
  view_.peer_link_failed = false;
  view_.peer_link_ready = false;
  view_.show_retry_peer_dial = false;
  view_.thread_encrypted = false;
  view_.thread_is_ai = false;
  view_.thread_is_private = false;
  view_.thread_is_public = false;
  view_.thread_is_group = false;
  view_.thread_avatar_letter = "";
  view_.thread_avatar_tone = 0;
  view_.thread_icon_src = "";
  view_.thread_has_icon = false;
  view_.compose_disabled = false;
  view_.show_attach_button = ShowAttachWithoutThread();
  view_.show_thread_actions = false;
  view_.show_call_actions = false;
  view_.show_forget_memory = false;
  view_.show_sync_with_peer = false;
  view_.show_thread_menu = false;
  view_.show_search = false;
  view_.show_gap_banner = false;
  view_.show_older_history_hint = false;
  view_.show_compromised_banner = false;
  view_.show_locked_out_banner = false;
  view_.show_psk_setup_banner = false;
  view_.show_psk_import = false;
  view_.psk_has_key = false;
  view_.psk_verified = false;
  view_.psk_fingerprint = "";
  view_.psk_export_b64 = "";
  view_.messages.clear();
  view_.turns.clear();
  view_.has_turns = false;
  view_.use_messages_layout = true;
  view_.draft_placeholder = Tr("chat.ai_thread.placeholder").c_str();
  if (on_scroller_reset_) {
    on_scroller_reset_();
  }
}

void ChatThreadChrome::UpdatePeerLink() {
  view_.peer_link_status = "";
  view_.peer_link_banner = "";
  view_.show_peer_link = false;
  view_.show_peer_link_banner = false;
  view_.peer_link_direct = false;
  view_.peer_link_via_hop = false;
  view_.peer_link_via_relay = false;
  view_.peer_link_connecting = false;
  view_.peer_link_degraded = false;
  view_.peer_link_failed = false;
  view_.peer_link_ready = false;
  view_.show_retry_peer_dial = false;
  if (!messaging_ready_ || !PortsMessagingReady(facade_)) {
    return;
  }
  if (!facade_) {
    return;
  }
  auto thread = facade_->GetActiveThread();
  if (!thread || (thread->kind != ThreadKind::Direct && thread->kind != ThreadKind::Group)) {
    return;
  }
  const bool in_call = facade_->ThreadHasLiveSession(thread->id);
  if (thread->kind == ThreadKind::Group) {
    if (!in_call) {
      return;
    }
    view_.show_peer_link = true;
    view_.peer_link_status = Tr("call.chat.in_call").c_str();
    view_.peer_link_ready = true;
    return;
  }
  const ThreadPeerLinkView link = facade_->GetThreadPeerLink(thread->id);
  const PeerLinkText link_text = PeerLinkStatusVisible(kUiDemoBuild) ? PeerLinkTextFor(link) : PeerLinkText{};
  LogPeerLinkDetail(link.detail);
  view_.show_peer_link = link_text.status_key != nullptr || in_call;
  if (in_call) {
    // Prefer call presence over mesh path label while the call is live.
    view_.peer_link_status = Tr("call.chat.in_call").c_str();
    view_.peer_link_ready = true;
    view_.show_peer_link_banner = false;
    view_.show_retry_peer_dial = false;
    return;
  }
  view_.peer_link_status = link_text.status_key ? Tr(link_text.status_key).c_str() : "";
  view_.show_peer_link_banner = link_text.banner_key != nullptr;
  view_.peer_link_banner = link_text.banner_key ? Tr(link_text.banner_key).c_str() : "";
  view_.show_retry_peer_dial = link_text.show_retry;
  switch (link_text.display_kind) {
    case ThreadPeerPathKind::Direct:
      view_.peer_link_direct = true;
      break;
    case ThreadPeerPathKind::ViaHop:
      view_.peer_link_via_hop = true;
      break;
    case ThreadPeerPathKind::ViaRelay:
      view_.peer_link_via_relay = true;
      break;
    case ThreadPeerPathKind::Connecting:
      view_.peer_link_connecting = true;
      break;
    case ThreadPeerPathKind::Degraded:
      view_.peer_link_degraded = true;
      break;
    case ThreadPeerPathKind::Failed:
      view_.peer_link_failed = true;
      break;
    case ThreadPeerPathKind::Ready:
      view_.peer_link_ready = true;
      break;
    case ThreadPeerPathKind::None:
      break;
  }
}

void ChatThreadChrome::Update() {
  if (!messaging_ready_) {
    return;
  }
  if (!facade_) {
    return;
  }
  if (auto thread = facade_->GetActiveThread()) {
    const PeerDisplayLabel label = facade_ ? facade_->ResolveThreadLabel(*thread) : PeerDisplayLabel{};
    const bool stranger = IsStrangerDirectChat(thread->kind, label);
    view_.thread_title = (stranger ? StrangerChatTitle(label) : label.title).c_str();
    view_.show_stranger_bar = stranger;
    view_.stranger_bar_text = stranger ? StrangerBarText(label).c_str() : "";
    // The stored default AI title is English; show it in the UI language.
    if (thread->kind == ThreadKind::Ai && label.title == "New chat") {
      view_.thread_title = Tr("chat.new_chat").c_str();
    }
    // Same glyph as the chat list row (ChatPresenter): the same title (the stored one, as the row takes it) and the
    // same id, so an AI conversation shows its row's letter and colour too (Kenneth 2026-11-07).
    const AvatarGlyph glyph = MakeAvatarGlyph(label.title, label.stable_id);
    view_.thread_avatar_letter = glyph.letter.c_str();
    view_.thread_avatar_tone = glyph.tone;
    // The person's own photo when it is cached here, else the letter.
    view_.thread_icon_src = "";
    view_.thread_has_icon = false;
    if (thread->kind == ThreadKind::Direct && label.contact_id) {
      const std::string icon_path = facade_->ContactIconPath(*label.contact_id);
      view_.thread_icon_src = icon_path.c_str();
      view_.thread_has_icon = !icon_path.empty();
    }
    view_.thread_encrypted = thread->encrypted;
    const ui::String visual_kind = SessionVisualKind(*thread);
    view_.thread_is_ai = visual_kind == "ai";
    view_.thread_is_private = visual_kind == "private";
    view_.thread_is_public = visual_kind == "public";
    view_.thread_is_group = visual_kind == "group";
    view_.show_peer_sheet = thread->kind == ThreadKind::Direct || thread->kind == ThreadKind::Group;
    // G016: a group the owner dissolved is read-only: no composer, no calls, no attach.
    const bool group_dissolved = thread->kind == ThreadKind::Group && thread->group_id && messaging_ready_ &&
                                 PortsMessagingReady(facade_) && facade_->IsGroupDissolved(*thread->group_id);
    view_.show_call_actions = (thread->kind == ThreadKind::Direct || thread->kind == ThreadKind::Group) &&
                              messaging_ready_ && mesh_ready_ && !group_dissolved;
    const AiAttachInfo ai_info = ai_attach_info_ ? ai_attach_info_() : AiAttachInfo{};
    view_.show_attach_button =
        ShowAttachButton({.peer_thread_attach = view_.show_call_actions && thread->kind != ThreadKind::Ai,
                          .ai_composer = thread->kind == ThreadKind::Ai,
                          .brief_preset = ai_info.brief_preset,
                          .ai_usable = ai_info.ai_usable});
    view_.show_thread_actions = true;
    view_.show_forget_memory = thread->kind == ThreadKind::Ai;
    view_.show_sync_with_peer = false;
    view_.show_gap_banner = false;
    view_.show_older_history_hint = false;
    view_.show_compromised_banner = false;
    view_.show_locked_out_banner = false;
    view_.show_psk_setup_banner = false;
    view_.show_psk_import = false;
    view_.psk_has_key = false;
    view_.psk_verified = false;
    view_.psk_fingerprint = "";
    view_.psk_export_b64 = "";
    if (thread->kind == ThreadKind::Direct && thread->channel == ThreadChannel::E2e) {
      if (facade_) {
        if (auto epoch = facade_->GetChatTargetSessionEpoch(thread->id)) {
          if (facade_) {
            if (auto sync_state = facade_->GetPeerSyncState(thread->id, *epoch)) {
              const bool compromised = sync_state->phase == PeerSyncPhase::Compromised;
              view_.show_compromised_banner = compromised;
              view_.compose_disabled = compromised;
              if (!compromised) {
                view_.show_sync_with_peer = true;
                view_.show_gap_banner = sync_state->phase == PeerSyncPhase::Gap;
                view_.show_older_history_hint = sync_state->loaded_min_seq > sync_state->history_floor_seq + 1;
              }
            } else {
              view_.show_sync_with_peer = true;
            }
          } else {
            view_.show_sync_with_peer = true;
          }
        } else {
          view_.show_sync_with_peer = true;
        }
      } else {
        view_.show_sync_with_peer = true;
      }

      if (!view_.show_compromised_banner) {
        if (!PortsMessagingReady(facade_)) {
          view_.show_psk_setup_banner = true;
          view_.compose_disabled = true;
        } else if (facade_) {
          if (auto status = facade_->GetPskStatus(thread->id)) {
            view_.psk_has_key = status->has_psk;
            view_.psk_verified = status->verified;
            view_.psk_fingerprint = status->fingerprint.c_str();
            view_.show_psk_setup_banner = !status->has_psk || !status->verified;
            if (status->has_psk) {
              if (facade_) {
                if (auto exported = facade_->GetPskExportView(thread->id)) {
                  view_.psk_export_b64 = exported->master_psk_b64.c_str();
                }
              }
            } else if (facade_) {
              if (auto generated = facade_->EnsurePskGenerated(thread->id)) {
                view_.psk_has_key = true;
                view_.psk_fingerprint = generated->fingerprint.c_str();
                view_.psk_export_b64 = generated->master_psk_b64.c_str();
                view_.show_psk_setup_banner = true;
              }
            }
            view_.compose_disabled = !status->has_psk || !status->verified;
          }
        }
      }
    } else if (thread->kind == ThreadKind::Direct && thread->channel == ThreadChannel::E2ePublic) {
      view_.compose_disabled = !PortsMessagingReady(facade_);
      if (facade_) {
        if (auto scope = facade_->GetPublicKeyScope(thread->id)) {
          if (*scope == PublicKeyScope::LockedOut) {
            view_.show_locked_out_banner = true;
            view_.compose_disabled = true;
          }
        }
      }
    } else if (thread->kind == ThreadKind::Group) {
      view_.compose_disabled = !PortsMessagingReady(facade_) || group_dissolved;
    }
    // P001: unpaid initiation floor blocks compose (same gate as outbound send).
    if (!view_.compose_disabled && thread->kind == ThreadKind::Direct && !thread->peer_identity_value.empty() &&
        facade_ && facade_->IsInitiationOutboundBlocked(thread->peer_identity_value)) {
      view_.compose_disabled = true;
      if (view_.status.empty()) {
        // The receiver's price (P001 / MR005): no payment can be made yet, so the alternative is to be added.
        const int64_t floor = facade_->InitiationFloorOf(thread->peer_identity_value);
        view_.status = floor > 0 ? Tr("chat.payment_required.status", {{"price", std::to_string(floor)}}).c_str()
                                 : Tr("call.error.payment_unavailable").c_str();
      }
    }
    // The phone header shows no second line, except a group's member count; the full subtitle stays for the desktop.
    view_.thread_phone_subtitle = "";
    if (thread->kind == ThreadKind::Ai) {
      view_.thread_subtitle = Tr("chat.ai_thread.subtitle").c_str();
      view_.draft_placeholder = Tr("chat.ai_thread.placeholder").c_str();
    } else if (thread->kind == ThreadKind::Direct) {
      if (thread->channel == ThreadChannel::E2ePublic) {
        view_.thread_subtitle = Tr("chat.device_lock.subtitle_all").c_str();
        if (facade_) {
          if (auto scope = facade_->GetPublicKeyScope(thread->id)) {
            if (*scope == PublicKeyScope::DeviceSelf || *scope == PublicKeyScope::DevicePair) {
              view_.thread_subtitle = Tr("chat.device_lock.subtitle_this").c_str();
            } else if (*scope == PublicKeyScope::LockedOut) {
              view_.thread_subtitle = Tr("chat.device_lock.subtitle_locked_out").c_str();
            }
          }
        }
        view_.draft_placeholder = Tr("chat.direct.placeholder").c_str();
      } else if (thread->channel == ThreadChannel::E2e) {
        view_.thread_subtitle = Tr("chat.subtitle.verified_private").c_str();
        view_.draft_placeholder = Tr("chat.direct.placeholder_secure").c_str();
      } else {
        view_.thread_subtitle = Tr("chat.subtitle.direct").c_str();
        view_.draft_placeholder = Tr("chat.direct.placeholder").c_str();
      }
      if (label.trust == PeerLabelTrust::DirectoryUnverified) {
        view_.thread_subtitle = std::string(view_.thread_subtitle.c_str()) + " · " + Tr("chat.subtitle.unverified");
      }
      // Something this peer sent needs a newer app here (U1, U2): said in the header, on the phone too.
      if (facade_ && facade_->PeerNeedsNewerApp(thread->peer_identity_value)) {
        view_.thread_subtitle = std::string(view_.thread_subtitle.c_str()) + " · " + Tr("chat.subtitle.peer_newer_app");
        view_.thread_phone_subtitle = Tr("chat.subtitle.peer_newer_app").c_str();
      }
    } else {
      std::string roster_label = thread->encrypted ? Tr("chat.subtitle.group_e2e") : Tr("chat.subtitle.group");
      if (group_dissolved) {
        roster_label += " · " + Tr("chat.subtitle.dissolved");
      } else if (PortsMessagingReady(facade_) && thread->group_id) {
        if (facade_) {
          if (auto roster = facade_->ListGroupRoster(*thread->group_id)) {
            roster_label += " · " + Tr("chat.subtitle.members", {{"count", std::to_string(roster->size())}});
            view_.thread_phone_subtitle = (roster->size() == 1 ? Tr("chat.subtitle.members_short_one")
                                                               : Tr("chat.subtitle.members_short_many",
                                                                    {{"count", std::to_string(roster->size())}}))
                                              .c_str();
          }
        }
        if (facade_ && facade_->IsOwnerUnreachable(*thread->group_id)) {
          roster_label += " · " + Tr("chat.subtitle.owner_unreachable");
        }
      }
      if (label.shared_title) {
        roster_label = Tr("chat.subtitle.shared", {{"title", *label.shared_title}}) + " · " + roster_label;
      }
      view_.thread_subtitle = roster_label.c_str();
      view_.draft_placeholder =
          Tr(group_dissolved ? "chat.group.dissolved_composer" : "chat.group.placeholder").c_str();
    }
    // Search inside the chat: every open chat (direct, group, AI) once messaging is ready.
    view_.show_search = messaging_ready_;
    view_.show_thread_menu =
        view_.show_thread_actions || view_.show_forget_memory || view_.show_sync_with_peer || view_.show_search;
    UpdatePeerLink();
  } else {
    view_.thread_title = "";
    view_.thread_subtitle = "";
    view_.thread_phone_subtitle = "";
    view_.show_peer_sheet = false;
    view_.show_stranger_bar = false;
    view_.stranger_bar_text = "";
    view_.peer_link_status = "";
    view_.peer_link_banner = "";
    view_.show_peer_link = false;
    view_.show_peer_link_banner = false;
    view_.peer_link_direct = false;
    view_.peer_link_via_hop = false;
    view_.peer_link_via_relay = false;
    view_.peer_link_connecting = false;
    view_.peer_link_degraded = false;
    view_.peer_link_failed = false;
    view_.peer_link_ready = false;
    view_.show_retry_peer_dial = false;
    view_.thread_encrypted = false;
    view_.thread_is_ai = false;
    view_.thread_is_private = false;
    view_.thread_is_public = false;
    view_.thread_is_group = false;
    view_.thread_avatar_letter = "";
    view_.thread_avatar_tone = 0;
    view_.thread_icon_src = "";
    view_.thread_has_icon = false;
    view_.compose_disabled = false;
    view_.show_attach_button = ShowAttachWithoutThread();
    view_.show_thread_actions = false;
    view_.show_peer_sheet = false;
    view_.show_stranger_bar = false;
    view_.stranger_bar_text = "";
    view_.show_call_actions = false;
    view_.show_forget_memory = false;
    view_.show_sync_with_peer = false;
    view_.show_thread_menu = false;
    view_.show_search = false;
    view_.show_gap_banner = false;
    view_.show_older_history_hint = false;
    view_.show_compromised_banner = false;
    view_.show_locked_out_banner = false;
    view_.show_psk_setup_banner = false;
    view_.show_psk_import = false;
    view_.psk_has_key = false;
    view_.psk_verified = false;
    view_.psk_fingerprint = "";
    view_.psk_export_b64 = "";
    view_.draft_placeholder = Tr("chat.ai_thread.placeholder").c_str();
  }
}

bool ChatThreadChrome::MaybePollPeerLink(const std::chrono::steady_clock::time_point now) {
  if (now - last_peer_link_poll_ < std::chrono::milliseconds(400)) {
    return false;
  }
  last_peer_link_poll_ = now;
  if (!messaging_ready_ || !PortsMessagingReady(facade_)) {
    return false;
  }
  if (!facade_) {
    return false;
  }
  auto thread = facade_->GetActiveThread();
  if (!thread || thread->kind != ThreadKind::Direct) {
    return false;
  }
  const ui::String prev_status = view_.peer_link_status;
  const ui::String prev_banner = view_.peer_link_banner;
  const bool prev_show = view_.show_peer_link;
  const bool prev_banner_show = view_.show_peer_link_banner;
  const bool prev_retry = view_.show_retry_peer_dial;
  const bool prev_direct = view_.peer_link_direct;
  const bool prev_hop = view_.peer_link_via_hop;
  const bool prev_relay = view_.peer_link_via_relay;
  const bool prev_connecting = view_.peer_link_connecting;
  const bool prev_degraded = view_.peer_link_degraded;
  const bool prev_failed = view_.peer_link_failed;
  const bool prev_ready = view_.peer_link_ready;
  UpdatePeerLink();
  return view_.peer_link_status != prev_status || view_.peer_link_banner != prev_banner ||
         view_.show_peer_link != prev_show || view_.show_peer_link_banner != prev_banner_show ||
         view_.show_retry_peer_dial != prev_retry || view_.peer_link_direct != prev_direct ||
         view_.peer_link_via_hop != prev_hop || view_.peer_link_via_relay != prev_relay ||
         view_.peer_link_connecting != prev_connecting || view_.peer_link_degraded != prev_degraded ||
         view_.peer_link_failed != prev_failed || view_.peer_link_ready != prev_ready;
}

void ChatThreadChrome::OnRetryPeerDial() {
  if (!messaging_ready_ || !PortsMessagingReady(facade_)) {
    return;
  }
  const std::string thread_id = ActiveThreadId(facade_);
  if (thread_id.empty()) {
    return;
  }
  if (facade_) {
    facade_->RetryPeerDial(thread_id);
  }
  UpdatePeerLink();
  DirtyChatHeader();
}

void ChatThreadChrome::OnLoadOlderHistory() {
  if (!messaging_ready_ || view_.sync_in_progress) {
    return;
  }
  const std::string thread_id = ActiveThreadId(facade_);
  if (thread_id.empty()) {
    return;
  }
  if (!facade_) {
    return;
  }

  view_.sync_in_progress = true;
  view_.status = Tr("chat.sync.loading_older").c_str();
  DirtyChatChrome();

  facade_->ScrollBackfill(thread_id, [this, thread_id](Roe<ChatSyncResult> result) {
    view_.sync_in_progress = false;
    view_.status = "";
    if (!result) {
      view_.status = result.error().message.c_str();
    } else if (result->ingested == 0) {
      view_.show_older_history_hint = false;
    } else if (!view_.messages.empty()) {
      if (capture_scroll_before_prepend_) {
        capture_scroll_before_prepend_();
      }
      const int64_t before = view_.messages.front().display_order;
      if (expand_loaded_min_) {
        expand_loaded_min_(thread_id, before);
      }
    }
    if (refresh_) {
      refresh_();
    }
    DirtyChatChrome();
  });
}

void ChatThreadChrome::OnSyncWithPeer() {
  if (!messaging_ready_ || view_.sync_in_progress) {
    return;
  }
  const std::string thread_id = ActiveThreadId(facade_);
  if (thread_id.empty()) {
    return;
  }
  if (!facade_) {
    return;
  }

  view_.sync_in_progress = true;
  view_.status = Tr("chat.sync.syncing_from_peer").c_str();
  DirtyChatChrome();

  facade_->SyncWithPeer(thread_id, [this](Roe<ChatSyncResult> result) {
    view_.sync_in_progress = false;
    if (result) {
      view_.status = Tr(result->ingested > 0 ? "chat.sync.complete" : "chat.sync.up_to_date").c_str();
    } else {
      view_.status = result.error().message.c_str();
    }
    if (refresh_) {
      refresh_();
    }
    DirtyChatChrome();
    NotifySurfaceChanged(notify_surface_changed_);
  });
}

void ChatThreadChrome::OnRetryGapSync() {
  if (!messaging_ready_ || view_.sync_in_progress) {
    return;
  }
  const std::string thread_id = ActiveThreadId(facade_);
  if (thread_id.empty()) {
    return;
  }
  if (!facade_) {
    return;
  }

  view_.sync_in_progress = true;
  view_.status = Tr("chat.sync.retrying_gap").c_str();
  DirtyChatChrome();

  facade_->RetryGapSync(thread_id, [this](Roe<ChatSyncResult> result) {
    view_.sync_in_progress = false;
    if (result) {
      if (result->ingested > 0 || result->empty_gap_closed) {
        view_.status = Tr("chat.sync.gap_complete").c_str();
      } else {
        view_.status = Tr("chat.sync.gap_none").c_str();
      }
    } else {
      view_.status = result.error().message.c_str();
    }
    if (refresh_) {
      refresh_();
    }
    DirtyChatChrome();
    NotifySurfaceChanged(notify_surface_changed_);
  });
}

void ChatThreadChrome::OnStartNewSecureChat() {
  if (!messaging_ready_ || !with_secrets_) {
    return;
  }
  with_secrets_([this]() {
    const std::string thread_id = ActiveThreadId(facade_);
    if (thread_id.empty()) {
      return;
    }

    ShowConfirm(shell_feedback_, Tr("chat.psk.new_secure_title"), Tr("chat.psk.new_secure_body"),
                [this, thread_id](bool ok) {
                  if (!ok) {
                    return;
                  }
                  if (!facade_) {
                    return;
                  }
                  auto result = facade_->StartNewSecureChat(thread_id);
                  if (!result) {
                    view_.status = result.error().message.c_str();
                  } else {
                    view_.status = Tr("chat.psk.new_secure_done").c_str();
                  }
                  if (refresh_) {
                    refresh_();
                  }
                  DirtyChatChrome();
                  NotifySurfaceChanged(notify_surface_changed_);
                });
  });
}

void ChatThreadChrome::OnPauseIntegrityOnly() {
  if (!messaging_ready_) {
    return;
  }
  const std::string thread_id = ActiveThreadId(facade_);
  if (thread_id.empty()) {
    return;
  }
  if (!facade_) {
    return;
  }

  if (!facade_->PauseIntegrityOnly(thread_id)) {
    return;
  }
  view_.status = Tr("chat.psk.paused").c_str();
  if (refresh_) {
    refresh_();
  }
  DirtyChatHeader();
  NotifySurfaceChanged(notify_surface_changed_);
}

void ChatThreadChrome::OnCopyPskKey() {
  if (!messaging_ready_ || !with_secrets_) {
    return;
  }
  with_secrets_([this]() {
    const std::string thread_id = ActiveThreadId(facade_);
    if (thread_id.empty()) {
      return;
    }
    if (!facade_) {
      return;
    }
    auto exported = facade_->EnsurePskGenerated(thread_id);
    if (!exported) {
      view_.status = exported.error().message.c_str();
      DirtyChatChrome();
      return;
    }
    view_.psk_export_b64 = exported->master_psk_b64.c_str();
    view_.psk_fingerprint = exported->fingerprint.c_str();
    if (ui::SystemInterface* system = ui::GetSystemInterface()) {
      system->SetClipboardText(view_.psk_export_b64);
    }
    view_.status = Tr("chat.psk.key_copied").c_str();
    DirtyChatHeader();
    NotifySurfaceChanged(notify_surface_changed_);
  });
}

void ChatThreadChrome::OnTogglePskImport() {
  view_.show_psk_import = !view_.show_psk_import;
  DirtyChatHeader();
  NotifySurfaceChanged(notify_surface_changed_);
}

void ChatThreadChrome::OnImportPsk() {
  if (!messaging_ready_) {
    return;
  }
  if (!PortsMessagingReady(facade_)) {
    if (with_secrets_) {
      with_secrets_([this]() { OnImportPsk(); });
    }
    return;
  }
  const std::string thread_id = ActiveThreadId(facade_);
  if (thread_id.empty()) {
    return;
  }
  const std::string pasted = view_.psk_import_text.c_str();
  if (pasted.empty()) {
    view_.status = Tr("chat.psk.paste_first").c_str();
    DirtyChatChrome();
    return;
  }

  if (pasted.find('{') != std::string::npos) {
    if (facade_) {
      if (auto imported = facade_->ImportPskBundleJson(thread_id, pasted); !imported) {
        view_.status = imported.error().message.c_str();
      } else {
        view_.psk_import_text = "";
        view_.show_psk_import = false;
        view_.status = Tr("chat.psk.key_installed").c_str();
      }
    }
  } else if (facade_) {
    if (auto imported = facade_->ImportPskRawBase64(thread_id, pasted); !imported) {
      view_.status = imported.error().message.c_str();
    } else {
      view_.psk_import_text = "";
      view_.show_psk_import = false;
      view_.status = Tr("chat.psk.key_installed").c_str();
    }
  }
  if (refresh_) {
    refresh_();
  }
  DirtyChatHeader();
  NotifySurfaceChanged(notify_surface_changed_);
}

void ChatThreadChrome::OnVerifyPsk() {
  if (!messaging_ready_) {
    return;
  }
  if (!PortsMessagingReady(facade_)) {
    if (with_secrets_) {
      with_secrets_([this]() { OnVerifyPsk(); });
    }
    return;
  }
  const std::string thread_id = ActiveThreadId(facade_);
  if (thread_id.empty()) {
    return;
  }

  ShowConfirmWithCheckbox(shell_feedback_, Tr("chat.psk.verify_title"), Tr("chat.psk.verify_body"),
                          Tr("chat.psk.verify_checkbox"), false,
                          [this, thread_id](const bool confirmed, const bool checked) {
                            if (!confirmed || !checked) {
                              return;
                            }
                            if (!facade_) {
                              return;
                            }
                            auto result = facade_->MarkPskVerified(thread_id);
                            if (!result) {
                              view_.status = result.error().message.c_str();
                            } else {
                              view_.status = Tr("chat.psk.verified").c_str();
                            }
                            if (refresh_) {
                              refresh_();
                            }
                            DirtyChatHeader();
                            NotifySurfaceChanged(notify_surface_changed_);
                          });
}

void ChatThreadChrome::OnRotatePskExport() {
  if (!messaging_ready_) {
    return;
  }
  if (!PortsMessagingReady(facade_)) {
    if (with_secrets_) {
      with_secrets_([this]() { OnRotatePskExport(); });
    }
    return;
  }
  const std::string thread_id = ActiveThreadId(facade_);
  if (thread_id.empty()) {
    return;
  }

  ShowConfirm(shell_feedback_, Tr("chat.psk.rotate_title"), Tr("chat.psk.rotate_body"),
              [this, thread_id](const bool ok) {
                if (!ok) {
                  return;
                }
                if (!facade_) {
                  return;
                }
                auto bundle = facade_->RotatePskAndExportBundle(thread_id);
                if (!bundle) {
                  view_.status = bundle.error().message.c_str();
                  DirtyChatChrome();
                  NotifySurfaceChanged(notify_surface_changed_);
                  return;
                }
                if (ui::SystemInterface* system = ui::GetSystemInterface()) {
                  system->SetClipboardText(*bundle);
                }
                if (shell_feedback_.show_toast) {
                  shell_feedback_.show_toast(Tr("chat.psk.rotated_title"),
                                             ToastDuration::Short); // the line below says what to do next
                }
                view_.status = Tr("chat.psk.rotated").c_str();
                if (refresh_) {
                  refresh_();
                }
                DirtyChatHeader();
                NotifySurfaceChanged(notify_surface_changed_);
              });
}

} // namespace pbr
