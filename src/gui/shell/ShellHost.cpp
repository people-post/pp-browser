#include <chrono>
#include <stdexcept>
#include <utility>
#include "gui/shell/ShellHost.h"
#include "gui/chat/PhotoPreview.h"

#include "lib/ui/DataEvent.h"
#include "core/runtime/AppLifecycle.h"
#include "core/runtime/FramePacing.h"

#include "core/base/Diag.h"
#include "core/base/Metrics.h"
#include "foundation/i18n/LocalizationService.h"
#include "common/runtime/AppRuntime.h"
#include "common/PbrCompat.h"
#include "foundation/platform/ui/DesktopWindowChrome.h"
#include "core/crypto/LinkHandshake.h"
#include "core/product/Platform.h"
#include "foundation/platform/PlatformShare.h"
#include "foundation/platform/ScreenKeyboard.h"
#include "foundation/platform/ScreenKeyboardGeometry.h"
#include "foundation/platform/UikitWindowGeometry.h"
#include "foundation/platform/SecureScreen.h"
#include "foundation/platform/ui/PlatformNavigation.h"
#include "lib/ui/ContextMenuHost.h"
#include "lib/ui/RmlVariantHelpers.h"
#include "feature/conversations/MessagingShellPorts.h"
#include "gui/shell/DataModelHost.h"
#include "gui/CallActionsPorts.h"
#include "gui/FlowCoordinatorPorts.h"
#include "gui/PinGateActionPorts.h"
#include "gui/QrDisplay.h"
#include "gui/shell/RmlMount.h"
#include "gui/shell/MascotFigure.h"
#include "gui/shell/MascotLook.h"
#include "gui/shell/ShellLayoutRml.h"
#include "gui/shell/ShellStatusbar.h"
#include "gui/shell/ShellBaseHide.h"
#include "gui/UiFrameStats.h"
#include "gui/shell/ShellCallChromeRml.h"
#include "gui/shell/ShellFeedback.h"
#include "lib/ui/ShellInterruption.h"
#include "lib/ui/ShellLayout.h"
#include "lib/ui/UiEditSession.h"
#include "lib/ui/ViewCatalog.h"

#include "foundation/platform/ui/RmlUi_Backend.h"
#include "ElementCallVideoTile.h"

#include <ui/dom/Context.h>
#include <ui/Core.h>
#include <ui/data/DataModelHandle.h>
#include <ui/dom/Element.h>
#include <ui/dom/ElementDocument.h>
#include <ui/base/Log.h>
#include <ui/base/SystemInterface.h>

#include <algorithm>
#include <cstdlib>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string_view>
#include <exception>
#include <limits>
#include <optional>
#include <sstream>
#include <string>

#if UI_SDL_VERSION_MAJOR >= 3
#include <SDL3/SDL.h>
#endif

namespace pbr {

namespace {

NavTab NavTabFromString(const ui::String& value) {
  if (value == "contacts") {
    return NavTab::Contacts;
  }
  if (value == "sessions") {
    return NavTab::Sessions;
  }
  if (value == "me") {
    return NavTab::Me;
  }
  return NavTab::Home;
}

/** Bottom inset at or above this is treated as IME (not home-indicator only). */
constexpr int kImeLatchMinDp = ShellLayout::kImeLatchMinDp;
/** Wide layout: the icon rail's width (wide.rcss .shell-nav-rail) and the result pill's distance above the status bar. */
constexpr float kWideRailDp = 64.f;
constexpr float kWideToastBottomDp = 96.f;

/** Page push / back slide (DESIGN-pp-ui §7); keep equal to the 0.3s in components.rcss. */
constexpr int kPageSlideMs = 300;
constexpr int64_t kSlowSyncLayoutMs = 30; // two 60 Hz frames
/** Fallback emoji panel height when the OSK has never been shown this session. */
constexpr int kDefaultEmojiKeyboardPanelDp = 280;
/** The AI drawer's bottom strip above the home indicator (.ai-drawer-strip / .ai-drawer-count height in components.rcss). */
constexpr float kAiDrawerStripDp = 40.f;

/** System back on the Settings home with no chat thread under it: true goes to the chat page; false leaves it to the
 *  platform (the app exits, as on the AI and chat root pages). Awaiting the owner's decision: flip this one line. */
constexpr bool kSystemBackLeavesSettingsHome = true;

} // namespace

ShellHost::ShellHost() {
  redirectLogger("ShellHost");
  state_.desktop_computer = Platform::IsDesktop();
}

void ShellHost::BindShellMessaging(MessagingShellPorts ports) {
  shell_messaging_ports_ = std::move(ports);
}

void ShellHost::SetShowAdvancedSettings(bool shown) {
  statusbar_.SetAdvanced(shown);
}

void ShellHost::BindPinGateActions(PinGateActionPorts ports) {
  pin_gate_actions_ = std::move(ports);
}

void ShellHost::BindFlowCoordinator(FlowCoordinatorPorts ports) {
  flow_coordinator_ = std::move(ports);
}

void ShellHost::BindCallActions(CallActionsPorts ports) {
  call_actions_ = std::move(ports);
}

void ShellHost::BindScanAction(std::function<void()> action) {
  scan_action_ = std::move(action);
}

bool ShellHost::RegisterWindowModel(ui::Context* context) {
  return DataModelHost::Instance().Register(context, "window", [this](ui::DataModelConstructor& ctor) {
    ShellHost& host = *this;
    if (auto toast_handle = ctor.RegisterStruct<ToastEntry>()) {
      toast_handle.RegisterMember("id", &ToastEntry::id);
      toast_handle.RegisterMember("message", &ToastEntry::message);
    }
    ctor.RegisterArray<std::vector<ToastEntry>>();

    ctor.Bind("layout_mode", &host.state_.layout_mode_str);
    ctor.Bind("nav_tab", &host.state_.nav_tab_str);
    ctor.Bind("nav_bar_tab", &host.state_.nav_bar_tab_str);
    ctor.Bind("compact_chat_open", &host.state_.compact_chat_open);
    ctor.Bind("ai_drawer_open", &host.state_.ai_drawer_open);
    ctor.Bind("auxiliary_open", &host.state_.auxiliary_open);
    ctor.Bind("sidebar_collapsed", &host.state_.sidebar_collapsed);
    ctor.Bind("large_title_collapsed", &host.state_.large_title_collapsed);
    ctor.Bind("chats_link_state", &host.state_.chats_link_state);
    ctor.Bind("chats_link_text", &host.state_.chats_link_text);
    ctor.Bind("auxiliary_available", &host.state_.auxiliary_available);
    ctor.Bind("transient_active", &host.state_.transient_active);
    ctor.Bind("banner_message", &host.state_.banner_message);
    ctor.Bind("drop_hint_visible", &host.state_.drop_hint_visible);
    ctor.Bind("drop_hint_text", &host.state_.drop_hint_text);
    ctor.Bind("drop_hint_can", &host.state_.drop_hint_can);
    ctor.Bind("drop_hint_prefix", &host.state_.drop_hint_prefix);
    ctor.Bind("drop_hint_name", &host.state_.drop_hint_name);
    ctor.Bind("drop_hint_suffix", &host.state_.drop_hint_suffix);
    ctor.Bind("window_title", &host.state_.window_title);
    ctor.Bind("toasts", &host.state_.toasts);
    ctor.Bind("dialog_active", &host.state_.dialog.active);
    ctor.Bind("dialog_title", &host.state_.dialog.title);
    ctor.Bind("dialog_message", &host.state_.dialog.message);
    ctor.Bind("dialog_show_cancel", &host.state_.dialog.show_cancel);
    ctor.Bind("dialog_show_checkbox", &host.state_.dialog.show_checkbox);
    ctor.Bind("dialog_checkbox_label", &host.state_.dialog.checkbox_label);
    ctor.Bind("dialog_checkbox_checked", &host.state_.dialog.checkbox_checked);
    ctor.Bind("dialog_show_prompt", &host.state_.dialog.show_prompt);
    ctor.Bind("dialog_prompt_value", &host.state_.dialog.prompt_value);
    ctor.Bind("dialog_note_line", &host.state_.dialog.note_line);
    ctor.Bind("dialog_note_text", &host.state_.dialog.note_text);
    ctor.Bind("dialog_note_open", &host.state_.dialog.note_open);
    ctor.Bind("pin_gate_active", &host.state_.pin_gate.active);
    ctor.Bind("pin_gate_identity_fork_mode", &host.state_.pin_gate.identity_fork_mode);
    ctor.Bind("pin_gate_chooser_mode", &host.state_.pin_gate.chooser_mode);
    ctor.Bind("pin_gate_create_mode", &host.state_.pin_gate.create_mode);
    ctor.Bind("pin_gate_link_paste_mode", &host.state_.pin_gate.link_paste_mode);
    ctor.Bind("pin_gate_phrase_flow", &host.state_.pin_gate.phrase_flow);
    ctor.Bind("pin_gate_payload_hidden", &host.state_.pin_gate.payload_hidden);
    ctor.Bind("pin_gate_link_offer_qr_rml", &host.state_.pin_gate.link_offer_qr);
    ctor.Bind("pin_gate_link_offer_code", &host.state_.pin_gate.link_offer_code);
    ctor.Bind("pin_gate_link_can_scan", &host.state_.pin_gate.link_can_scan);
    ctor.Bind("pin_gate_link_valid", &host.state_.pin_gate.link_valid);
    ctor.Bind("pin_gate_link_qr_side", &host.state_.pin_gate.link_qr_side);
    ctor.Bind("pin_gate_saved_copy_name", &host.state_.pin_gate.saved_copy_name);
    ctor.Bind("pin_gate_unlock_mode", &host.state_.pin_gate.unlock_mode);
    ctor.Bind("pin_gate_forgot_open", &host.state_.pin_gate.forgot_open);
    ctor.Bind("pin_gate_waiting_device_unlock", &host.state_.pin_gate.waiting_device_unlock);
    ctor.Bind("pin_gate_verify_mode", &host.state_.pin_gate.verify_mode);
    ctor.Bind("pin_gate_change_mode", &host.state_.pin_gate.change_mode);
    ctor.Bind("pin_gate_ask_confirm", &host.state_.pin_gate.ask_confirm);
    ctor.Bind("pin_gate_keypad", &host.state_.pin_gate.keypad);
    ctor.Bind("pin_gate_keypad_busy", &host.state_.pin_gate.keypad_busy);
    ctor.Bind("pin_gate_keypad_slots", &host.state_.pin_gate.keypad_slots);
    ctor.Bind("pin_gate_keypad_filled", &host.state_.pin_gate.keypad_filled);
    ctor.Bind("pin_gate_keypad_ok_shown", &host.state_.pin_gate.keypad_ok_shown);
    ctor.Bind("pin_gate_keypad_text_label", &host.state_.pin_gate.keypad_text_label);
    ctor.Bind("pin_gate_keypad_offered", &host.state_.pin_gate.keypad_offered);
    ctor.Bind("pin_gate_biometric_key", &host.state_.pin_gate.biometric_key);
    ctor.Bind("pin_gate_biometric_kind", &host.state_.pin_gate.biometric_kind);
    ctor.Bind("pin_gate_biometric_hint", &host.state_.pin_gate.biometric_hint);
    ctor.Bind("pin_gate_biometric_first", &host.state_.pin_gate.biometric_first);
    ctor.Bind("pin_gate_title", &host.state_.pin_gate.title);
    ctor.Bind("pin_gate_message", &host.state_.pin_gate.message);
    ctor.Bind("pin_gate_error", &host.state_.pin_gate.error);
    ctor.Bind("pin_gate_pin", &host.state_.pin_gate.pin);
    ctor.Bind("pin_gate_pin_confirm", &host.state_.pin_gate.pin_confirm);
    ctor.Bind("pin_gate_link_payload", &host.state_.pin_gate.link_payload);
    ctor.Bind("call_ring_active", &host.state_.call_ring.active);
    ctor.Bind("call_ring_pulse", &host.state_.call_ring.pulse);
    ctor.Bind("call_ring_awaiting_invite", &host.state_.call_ring.awaiting_invite);
    ctor.Bind("call_ring_conflict", &host.state_.call_ring.conflict);
    ctor.Bind("call_ring_caller", &host.state_.call_ring.caller_label);
    ctor.Bind("call_ring_media", &host.state_.call_ring.media_label);
    ctor.Bind("call_ring_eyebrow", &host.state_.call_ring.eyebrow);
    ctor.Bind("call_ring_conflict_hint", &host.state_.call_ring.conflict_hint);
    ctor.Bind("call_ring_accept_label", &host.state_.call_ring.accept_label);
    ctor.Bind("call_ring_voice_answer_label", &host.state_.call_ring.voice_answer_label);
    ctor.Bind("call_ring_video_allowed", &host.state_.call_ring.video_allowed);
    ctor.Bind("call_ring_decline_label", &host.state_.call_ring.decline_label);
    ctor.Bind("call_ring_show_pricing", &host.state_.call_ring.show_pricing);
    ctor.Bind("call_ring_pricing_label", &host.state_.call_ring.pricing_label);
    ctor.Bind("call_ring_accept_charge_label", &host.state_.call_ring.accept_charge_label);
    ctor.Bind("call_ring_accept_charge_enabled", &host.state_.call_ring.accept_charge_enabled);
    ctor.Bind("call_ring_accept_charge_hint", &host.state_.call_ring.accept_charge_hint);
    ctor.Bind("call_ring_accept_short", &host.state_.call_ring.accept_short);
    ctor.Bind("call_ring_voice_short", &host.state_.call_ring.voice_short);
    ctor.Bind("call_ring_guest_hint", &host.state_.call_ring.guest_hint);
    ctor.Bind("call_ring_locked", &host.state_.call_ring_locked);
    ctor.Bind("call_in_progress_active", &host.state_.call_in_progress.active);
    ctor.Bind("call_in_progress_title", &host.state_.call_in_progress.title);
    ctor.Bind("call_in_progress_subtitle", &host.state_.call_in_progress.subtitle);
    ctor.Bind("call_in_progress_on_hold", &host.state_.call_in_progress.on_hold);
    ctor.Bind("call_in_progress_status_hint", &host.state_.call_in_progress.status_hint);
    ctor.Bind("call_in_progress_mic_level", &host.state_.call_in_progress.mic_level);
    ctor.Bind("call_in_progress_peer_level", &host.state_.call_in_progress.peer_level);
    ctor.Bind("call_in_progress_mic_hint", &host.state_.call_in_progress.mic_hint);
    ctor.Bind("call_in_progress_peer_hint", &host.state_.call_in_progress.peer_hint);
    ctor.Bind("call_in_progress_muted", &host.state_.call_in_progress.muted);
    ctor.Bind("call_in_progress_camera_on", &host.state_.call_in_progress.camera_on);
    ctor.Bind("call_in_progress_camera_resuming", &host.state_.call_in_progress.camera_resuming);
    ctor.Bind("call_in_progress_video_paused", &host.state_.call_in_progress.video_paused);
    ctor.Bind("call_in_progress_camera_front", &host.state_.call_in_progress.camera_front);
    ctor.Bind("call_in_progress_speaker_on", &host.state_.call_in_progress.speaker_on);
    ctor.Bind("call_in_progress_stage_visible", &host.state_.call_in_progress.stage_visible);
    ctor.Bind("call_in_progress_remote_video", &host.state_.call_in_progress.remote_video);
    ctor.Bind("call_in_progress_local_preview", &host.state_.call_in_progress.local_preview);
    ctor.Bind("call_in_progress_elapsed", &host.state_.call_in_progress.elapsed);
    ctor.Bind("call_in_progress_peer_label", &host.state_.call_in_progress.peer_label);
    ctor.Bind("call_in_progress_remote_placeholder", &host.state_.call_in_progress.remote_placeholder);
    ctor.Bind("call_in_progress_show_roster", &host.state_.call_in_progress.show_roster);
    ctor.Bind("call_in_progress_show_invite", &host.state_.call_in_progress.show_invite);
    ctor.Bind("call_in_progress_show_retry", &host.state_.call_in_progress.show_retry);
    ctor.Bind("call_in_progress_calling", &host.state_.call_in_progress.calling);
    ctor.Bind("call_in_progress_show_speaker", &host.state_.call_in_progress.show_speaker);
    ctor.Bind("call_in_progress_show_camera", &host.state_.call_in_progress.show_camera);
    ctor.Bind("call_in_progress_show_flip", &host.state_.call_in_progress.show_flip);
    ctor.Bind("call_in_progress_participant_count", &host.state_.call_in_progress.participant_count);
    ctor.Bind("call_in_progress_grid_cols", &host.state_.call_in_progress.grid_cols);
    ctor.Bind("call_in_progress_has_video", &host.state_.call_in_progress.has_video);
    ctor.Bind("call_in_progress_grid_rows_fit", &host.state_.call_in_progress.grid_rows_fit);
    ctor.Bind("call_in_progress_mode", &host.state_.call_in_progress.mode_str);
    ctor.Bind("call_in_progress_minimized_side", &host.state_.call_in_progress.minimized_side);
    ctor.Bind("call_in_progress_minimized_y_permille", &host.state_.call_in_progress.minimized_y_permille);
    ctor.Bind("call_in_progress_minimized_tucked", &host.state_.call_in_progress.minimized_tucked);
    ctor.Bind("call_in_progress_quality_bars", &host.state_.call_in_progress.quality_bars);
    ctor.Bind("call_in_progress_quality_ok", &host.state_.call_in_progress.quality_ok);
    ctor.Bind("call_in_progress_quality_warn", &host.state_.call_in_progress.quality_warn);
    ctor.Bind("call_in_progress_quality_error", &host.state_.call_in_progress.quality_error);
    ctor.Bind("call_in_progress_quality_label", &host.state_.call_in_progress.quality_label);
    ctor.Bind("call_in_progress_quality_hint", &host.state_.call_in_progress.quality_hint);
    ctor.Bind("call_in_progress_show_debug_subtitle", &host.state_.call_in_progress.show_debug_subtitle);
    ctor.Bind("call_in_progress_debug_subtitle", &host.state_.call_in_progress.debug_subtitle);
    // The phone call page (ShellCallChromeRml): names and the story's steps (remounted), and the parts that dirty
    // only themselves (CallChromeChangedVariables).
    ctor.Bind("call_ring_phone_title", &host.state_.call_ring.phone_title);
    ctor.Bind("call_ring_phone_subtitle", &host.state_.call_ring.phone_subtitle);
    // The ring page's avatar is bound so a name / photo arriving while the page stays up is a dirty, not a remount.
    ctor.Bind("call_ring_caller_unknown", &host.state_.call_ring.caller_unknown);
    ctor.Bind("call_ring_group", &host.state_.call_ring.group);
    ctor.Bind("call_ring_has_avatar", &host.state_.call_ring.has_avatar);
    ctor.Bind("call_ring_avatar_src", &host.state_.call_ring.avatar_src);
    ctor.Bind("call_ring_avatar_letter", &host.state_.call_ring.avatar_letter);
    ctor.Bind("call_ring_avatar_tone", &host.state_.call_ring.avatar_tone);
    ctor.Bind("call_ring_step1", &host.state_.call_ring.step1);
    ctor.Bind("call_ring_step2", &host.state_.call_ring.step2);
    ctor.Bind("call_ring_step3", &host.state_.call_ring.step3);
    ctor.Bind("call_ring_step2_current", &host.state_.call_ring.step2_current);
    ctor.Bind("call_ring_step3_done", &host.state_.call_ring.step3_done);
    ctor.Bind("call_ring_show_steps", &host.state_.call_ring.show_steps);
    ctor.Bind("call_ring_self_has_avatar", &host.state_.call_ring.self_has_avatar);
    ctor.Bind("call_ring_self_avatar_src", &host.state_.call_ring.self_avatar_src);
    ctor.Bind("call_ring_self_avatar_letter", &host.state_.call_ring.self_avatar_letter);
    ctor.Bind("call_ring_self_avatar_tone", &host.state_.call_ring.self_avatar_tone);
    ctor.Bind("call_in_progress_phone_title", &host.state_.call_in_progress.phone_title);
    ctor.Bind("call_in_progress_failed_text", &host.state_.call_in_progress.failed_text);
    ctor.Bind("call_in_progress_story_stage", &host.state_.call_in_progress.story_stage);
    ctor.Bind("call_in_progress_story_offset", &host.state_.call_in_progress.story_offset);
    ctor.Bind("call_in_progress_story_clip", &host.state_.call_in_progress.story_clip);
    ctor.Bind("call_in_progress_story_step1", &host.state_.call_in_progress.story_step1);
    ctor.Bind("call_in_progress_story_step2", &host.state_.call_in_progress.story_step2);
    ctor.Bind("call_in_progress_story_step3", &host.state_.call_in_progress.story_step3);
    ctor.Bind("call_in_progress_story_step4", &host.state_.call_in_progress.story_step4);
    ctor.Bind("call_in_progress_story_step5", &host.state_.call_in_progress.story_step5);
    ctor.Bind("call_in_progress_result_text", &host.state_.call_in_progress.result_text);
    ctor.Bind("call_in_progress_result_fading", &host.state_.call_in_progress.result_fading);
    ctor.Bind("call_in_progress_signal_shown", &host.state_.call_in_progress.signal_shown);
    ctor.Bind("call_in_progress_signal_bars", &host.state_.call_in_progress.signal_bars);
    ctor.Bind("call_in_progress_signal_tone", &host.state_.call_in_progress.signal_tone);
    ctor.Bind("call_in_progress_signal_word", &host.state_.call_in_progress.signal_word);
    ctor.Bind("call_in_progress_notice_text", &host.state_.call_in_progress.notice_text);
    ctor.Bind("call_in_progress_notice_fading", &host.state_.call_in_progress.notice_fading);
    ctor.Bind("call_in_progress_reconnect_text", &host.state_.call_in_progress.reconnect_text);
    ctor.Bind("call_in_progress_reconnect_ok", &host.state_.call_in_progress.reconnect_ok);
    ctor.Bind("call_in_progress_reconnect_fading", &host.state_.call_in_progress.reconnect_fading);
    ctor.Bind("call_in_progress_reconnect_dim", &host.state_.call_in_progress.reconnect_dim);
    ctor.Bind("call_in_progress_subtitle_warning", &host.state_.call_in_progress.subtitle_warning);
    // The wide layout's in-call card and picture (DEV/PLAN-desktop-call-ui.md C): the status line, its sentence, the
    // dimmed avatar.
    ctor.Bind("call_in_progress_card_status", &host.state_.call_in_progress.card_status);
    ctor.Bind("call_in_progress_card_note", &host.state_.call_in_progress.card_note);
    ctor.Bind("call_in_progress_card_dim", &host.state_.call_in_progress.card_dim);
    // Before connect, the taller card's three steps and which is current.
    ctor.Bind("call_in_progress_card_step1", &host.state_.call_in_progress.card_step1);
    ctor.Bind("call_in_progress_card_step2", &host.state_.call_in_progress.card_step2);
    ctor.Bind("call_in_progress_card_step3", &host.state_.call_in_progress.card_step3);
    ctor.Bind("call_in_progress_card_step_current", &host.state_.call_in_progress.card_step_current);
    if (auto roster_handle = ctor.RegisterStruct<CallRosterParticipantState>()) {
      roster_handle.RegisterMember("name", &CallRosterParticipantState::name);
      roster_handle.RegisterMember("stream_id", &CallRosterParticipantState::stream_id);
      roster_handle.RegisterMember("audio_muted", &CallRosterParticipantState::audio_muted);
      roster_handle.RegisterMember("video_enabled", &CallRosterParticipantState::video_enabled);
      roster_handle.RegisterMember("is_local", &CallRosterParticipantState::is_local);
      roster_handle.RegisterMember("has_remote_video", &CallRosterParticipantState::has_remote_video);
      roster_handle.RegisterMember("has_avatar", &CallRosterParticipantState::has_avatar);
      roster_handle.RegisterMember("avatar_src", &CallRosterParticipantState::avatar_src);
      roster_handle.RegisterMember("avatar_letter", &CallRosterParticipantState::avatar_letter);
      roster_handle.RegisterMember("avatar_tone", &CallRosterParticipantState::avatar_tone);
      roster_handle.RegisterMember("avatar_unknown", &CallRosterParticipantState::avatar_unknown);
      roster_handle.RegisterMember("speaking", &CallRosterParticipantState::speaking);
      roster_handle.RegisterMember("on_hold", &CallRosterParticipantState::on_hold);
      roster_handle.RegisterMember("video_paused", &CallRosterParticipantState::video_paused);
      roster_handle.RegisterMember("reconnecting", &CallRosterParticipantState::reconnecting);
      roster_handle.RegisterMember("camera_resuming", &CallRosterParticipantState::camera_resuming);
      roster_handle.RegisterMember("guest", &CallRosterParticipantState::guest);
    }
    ctor.RegisterArray<std::vector<CallRosterParticipantState>>();
    ctor.Bind("call_in_progress_roster", &host.state_.call_in_progress.roster);
    ctor.Bind("call_in_progress_spotlight_rows", &host.state_.call_in_progress.spotlight_rows);
    ctor.Bind("call_in_progress_strip_rows", &host.state_.call_in_progress.strip_rows);
    ctor.Bind("activity_visible", &host.state_.activity_visible);
    statusbar_.Bind(ctor);
    ctor.Bind("titlebar_visible", &host.state_.titlebar_visible);
    ctor.Bind("titlebar_traffic_lights", &host.state_.titlebar_traffic_lights);
    ctor.Bind("window_maximized", &host.state_.window_maximized);
    ctor.Bind("window_corners_small", &host.state_.window_corners_small);
    ctor.Bind("fonts_ready", &host.state_.fonts_ready);
    ctor.Bind("unlock_in_progress", &host.state_.unlock_in_progress);
    ctor.Bind("startup_cover_visible", &host.state_.startup_cover_visible);
    ctor.Bind("ai_dot_shown", &host.state_.ai_dot_shown);
    ctor.Bind("ai_dot_look", &host.state_.ai_dot_look);
    ctor.Bind("ai_dot_size", &host.state_.ai_dot_size);
    ctor.Bind("ai_dot_idle", &host.state_.ai_dot_idle);
    ctor.Bind("ai_dot_asleep", &host.state_.ai_dot_asleep);

    if (auto badge_handle = ctor.RegisterStruct<NavBadgeState>()) {
      badge_handle.RegisterMember("sessions_unread", &NavBadgeState::sessions_unread);
      badge_handle.RegisterMember("contacts_unread", &NavBadgeState::contacts_unread);
      badge_handle.RegisterMember("sessions_unread_display", &NavBadgeState::sessions_unread_display);
      badge_handle.RegisterMember("contacts_unread_display", &NavBadgeState::contacts_unread_display);
    }
    ctor.Bind("nav_badges", &host.state_.nav_badges);
    // Top-level scalars: DirtyVariable("nav_badges") alone has not been reliable for data-if/data-rml
    // on nested struct members (Android needed remount/tab switches). Mirror the fields as scalars.
    ctor.Bind("nav_sessions_unread", &host.state_.nav_badges.sessions_unread);
    ctor.Bind("nav_contacts_unread", &host.state_.nav_badges.contacts_unread);
    ctor.Bind("nav_sessions_unread_display", &host.state_.nav_badges.sessions_unread_display);
    ctor.Bind("nav_contacts_unread_display", &host.state_.nav_badges.contacts_unread_display);
    ctor.Bind("nav_sessions_call", &host.state_.nav_badges.sessions_call);

    ctor.BindEventCallback("toggle_sidebar", DataEvent<>([this]() { ToggleSidebarCollapsed(); }));
    ctor.BindEventCallback("toggle_auxiliary", DataEvent<>([this]() { ToggleAuxiliary(); }));
    ctor.BindEventCallback("open_auxiliary", DataEvent<>([this]() { OpenAuxiliary(); }));
    ctor.BindEventCallback("close_ask_side", DataEvent<>([this]() { CloseAskSide(/*by_user=*/true); }));
    ctor.BindEventCallback("select_nav_tab",
                           DataEvent<std::string>([this](const std::string& tab) { OnNavTabClicked(tab); }));
    ctor.BindEventCallback("compact_chat_back", DataEvent<>([this]() {
                             RequestDismiss(DismissStyle::Instant, DismissTarget::CompactChatOverlay);
                           }));
    ctor.BindEventCallback("hidden_tab_back", DataEvent<>([this]() { HiddenTabBack(); }));
    ctor.BindEventCallback("open_ai_drawer", DataEvent<>([this]() { OpenAiDrawer(); }));
    ctor.BindEventCallback("close_ai_drawer", DataEvent<>([this]() { CloseAiDrawer(); }));
    ctor.BindEventCallback("open_scan_qr", DataEvent<>([this]() {
                             if (scan_action_) {
                               scan_action_();
                             }
                           }));
    ctor.BindEventCallback("transient_back",
                           DataEvent<>([this]() { RequestDismiss(DismissStyle::Instant, DismissTarget::Transient); }));
    ctor.BindEventCallback("close_layer", DataEvent<int>([this](int layer_id) {
                             // The top page sheet slides down (scrim tap, close button); everything else closes at once.
                             if (TopPageSheet() && state_.overlay_stack.back().id == layer_id) {
                               RequestDismiss(DismissStyle::Animated, DismissTarget::OverlayLayer);
                               return;
                             }
                             CloseLayer(layer_id);
                           }));
    ctor.BindEventCallback("photo_preview_close",
                           DataEvent<>([this]() { MountOverlayBody(kPhotoPreviewMountId, {}); }));
    ctor.BindEventCallback("dismiss_banner", DataEvent<>([this]() { DismissBanner(); }));
    ctor.BindEventCallback("dialog_ok", DataEvent<>([this]() { DialogOk(); }));
    ctor.BindEventCallback("dialog_cancel", DataEvent<>([this]() { DialogCancel(); }));
    ctor.BindEventCallback("dialog_toggle_checkbox", DataEvent<>([this]() { DialogToggleCheckbox(); }));
    ctor.BindEventCallback("dialog_toggle_note", DataEvent<>([this]() { DialogToggleNote(); }));
    ctor.BindEventCallback("pin_gate_submit", DataEvent<>([this]() { PinGateSubmit(); }));
    ctor.BindEventCallback("pin_gate_paste", DataEvent<>([this]() { PinGatePaste(); }));
    ctor.BindEventCallback("pin_gate_clear_payload", DataEvent<>([this]() { PinGateClearPayload(); }));
    ctor.BindEventCallback("pin_gate_copy_offer", DataEvent<>([this]() { PinGateCopyOffer(); }));
    ctor.BindEventCallback("pin_gate_scan_reply", DataEvent<>([this]() {
                             if (pin_gate_actions_.on_scan_reply) {
                               pin_gate_actions_.on_scan_reply();
                             }
                           }));
    ctor.BindEventCallback("pin_gate_cancel", DataEvent<>([this]() { PinGateCancel(); }));
    ctor.BindEventCallback("pin_gate_set_pin", DataEvent<>([this]() { PinGateSetPin(); }));
    ctor.BindEventCallback("pin_gate_use_default", DataEvent<>([this]() { PinGateUseDefault(); }));
    ctor.BindEventCallback("pin_gate_identity_new", DataEvent<>([this]() { PinGateIdentityNew(); }));
    ctor.BindEventCallback("pin_gate_identity_link", DataEvent<>([this]() { PinGateIdentityLink(); }));
    ctor.BindEventCallback("pin_gate_identity_phrase", DataEvent<>([this]() { PinGateIdentityPhrase(); }));
    ctor.BindEventCallback("pin_gate_use_saved_copy", DataEvent<>([this]() { PinGateUseSavedCopy(); }));
    ctor.BindEventCallback("pin_gate_forgot_toggle", DataEvent<>([this]() { PinGateForgotToggle(); }));
    ctor.BindEventCallback("pin_gate_use_pin_instead", DataEvent<>([this]() { PinGateUsePinInstead(); }));
    ctor.BindEventCallback("pin_gate_key", DataEvent<int>([this](const int digit) {
                             if (pin_gate_actions_.on_key) {
                               pin_gate_actions_.on_key(digit);
                             }
                           }));
    ctor.BindEventCallback("pin_gate_backspace", DataEvent<>([this]() {
                             if (pin_gate_actions_.on_backspace) {
                               pin_gate_actions_.on_backspace();
                             }
                           }));
    ctor.BindEventCallback("pin_gate_ok", DataEvent<>([this]() {
                             if (pin_gate_actions_.on_keypad_ok) {
                               pin_gate_actions_.on_keypad_ok();
                             }
                           }));
    ctor.BindEventCallback("pin_gate_use_text", DataEvent<>([this]() {
                             if (pin_gate_actions_.on_use_text) {
                               pin_gate_actions_.on_use_text();
                             }
                           }));
    ctor.BindEventCallback("pin_gate_use_keypad", DataEvent<>([this]() {
                             if (pin_gate_actions_.on_use_keypad) {
                               pin_gate_actions_.on_use_keypad();
                             }
                           }));
    ctor.BindEventCallback("pin_gate_biometric", DataEvent<>([this]() {
                             if (pin_gate_actions_.on_biometric) {
                               pin_gate_actions_.on_biometric();
                             }
                           }));
    ctor.BindEventCallback("pin_gate_use_pin", DataEvent<>([this]() {
                             if (pin_gate_actions_.on_use_pin) {
                               pin_gate_actions_.on_use_pin();
                             }
                           }));
    ctor.BindEventCallback("call_accept", DataEvent<>([this]() { CallAccept(); }));
    ctor.BindEventCallback("call_accept_voice", DataEvent<>([this]() { CallAcceptVoice(); }));
    ctor.BindEventCallback("call_accept_charge", DataEvent<>([this]() { CallAcceptCharge(); }));
    ctor.BindEventCallback("call_decline", DataEvent<>([this]() { CallDecline(); }));
    ctor.BindEventCallback("call_leave", DataEvent<>([this]() { CallLeave(); }));
    ctor.BindEventCallback("call_retry", DataEvent<>([this]() { CallRetry(); }));
    ctor.BindEventCallback("call_redial", DataEvent<>([this]() { CallRedial(); }));
    ctor.BindEventCallback("call_mute", DataEvent<>([this]() { CallMute(); }));
    ctor.BindEventCallback("call_camera", DataEvent<>([this]() { CallCamera(); }));
    ctor.BindEventCallback("call_flip_camera", DataEvent<>([this]() { CallFlipCamera(); }));
    ctor.BindEventCallback("call_speaker", DataEvent<>([this]() { CallSpeaker(); }));
    ctor.BindEventCallback("call_invite", DataEvent<>([this]() { CallInvite(); }));
    // G022: "Make a group…"; the group banner's Join / Not now.
    ctor.BindEventCallback("call_make_group", DataEvent<>([this]() {
                             if (call_actions_.make_group_from_call) {
                               call_actions_.make_group_from_call();
                             }
                           }));
    ctor.BindEventCallback("call_group_join", DataEvent<>([this]() {
                             if (call_actions_.join_call_group_invite) {
                               call_actions_.join_call_group_invite();
                             }
                           }));
    ctor.BindEventCallback("call_group_not_now", DataEvent<>([this]() {
                             if (call_actions_.put_off_call_group_invite) {
                               call_actions_.put_off_call_group_invite();
                             }
                           }));
    // V062: a guest's "Remove from call…" (it asks first) and "Add {name} to the group".
    ctor.BindEventCallback("call_guest_remove", DataEvent<std::string>([this](const std::string& identity) {
                             if (call_actions_.remove_call_guest) {
                               call_actions_.remove_call_guest(identity);
                             }
                           }));
    ctor.BindEventCallback("call_guest_add_to_group", DataEvent<std::string>([this](const std::string& identity) {
                             if (call_actions_.add_call_guest_to_group) {
                               call_actions_.add_call_guest_to_group(identity);
                             }
                           }));
    ctor.BindEventCallback("call_minimize", DataEvent<>([this]() { CallMinimize(); }));
    // The wide layout's in-call card and picture (DEV/PLAN-desktop-call-ui.md C): the card's blank area, "More", and the
    // picture's sizes (Show video: two thirds in the call's chat, or the full window for a call with no chat).
    ctor.BindEventCallback("call_card_open", [this](ui::DataModelHandle, ui::Event& event, const ui::VariantList&) {
      CallCardOpen(event);
    });
    ctor.BindEventCallback("call_more",
                           [this](ui::DataModelHandle, ui::Event& event, const ui::VariantList&) { CallMore(event); });
    ctor.BindEventCallback("call_picture_show", DataEvent<>([this]() {
                             SetCallPicture(InCallChat() ? CallPicture::TwoThirds : CallPicture::FillWindow);
                           }));
    ctor.BindEventCallback("call_picture_hide", DataEvent<>([this]() { SetCallPicture(CallPicture::Collapsed); }));
    ctor.BindEventCallback("call_picture_fill_column",
                           DataEvent<>([this]() { SetCallPicture(CallPicture::FillColumn); }));
    ctor.BindEventCallback("call_picture_fill_window",
                           DataEvent<>([this]() { SetCallPicture(CallPicture::FillWindow); }));
    ctor.BindEventCallback("call_picture_restore", DataEvent<>([this]() { SetCallPicture(CallPicture::TwoThirds); }));
    ctor.BindEventCallback("call_strip_toggle", DataEvent<>([this]() { ToggleCallStrip(); }));
    ctor.BindEventCallback("call_spotlight", DataEvent<std::string>([this](const std::string& stream_id) {
                             if (call_actions_.spotlight_participant) {
                               call_actions_.spotlight_participant(stream_id);
                             }
                           }));
    ctor.BindEventCallback("call_spotlight_grid", DataEvent<>([this]() {
                             if (call_actions_.spotlight_grid) {
                               call_actions_.spotlight_grid();
                             }
                           }));
    ctor.BindEventCallback("call_spotlight_fit", DataEvent<>([this]() { CallSpotlightFit(); }));
    ctor.BindEventCallback("call_restore", DataEvent<>([this]() { CallRestore(); }));
    ctor.BindEventCallback("call_details", DataEvent<>([this]() { CallDetails(); }));
    ctor.BindEventCallback("titlebar_minimize", DataEvent<>([this]() { TitlebarMinimize(); }));
    ctor.BindEventCallback("titlebar_toggle_maximize", DataEvent<>([this]() { TitlebarToggleMaximize(); }));
    ctor.BindEventCallback("titlebar_close", DataEvent<>([this]() { TitlebarClose(); }));
  });
}

void ShellHost::Initialize(ui::Context* context) {
  context_ = context;
  state_ = {};
  state_.layout_mode = LayoutMode::Expanded;
  state_.titlebar_visible = DesktopWindowChrome::Enabled();
  state_.window_title = Tr("app.name").c_str();
  state_.titlebar_traffic_lights = DesktopWindowChrome::ControlsLeading();
  state_.window_maximized = DesktopWindowChrome::IsMaximized();
  ShellLayout::SyncLayoutModeString(state_);
  ShellLayout::SyncNavTabString(state_);
  statusbar_.RefreshVisibility();
  last_synced_mode_ = LayoutMode::Expanded;
  next_pane_id_ = 1;
  next_overlay_id_ = 1;
  elapsed_ms_ = 0.f;
  pending_dismiss_.reset();
  local_back_stack_.clear();
  tab_before_hidden_ = NavTab::Sessions;
  DetachDismissGestures();
  saved_focus_id_.clear();
  sync_pending_ = false;
  restore_focus_after_sync_ = false;
  PlatformNavigation::SetDismissHandler([this] { return HandleDismiss(); });
  if (tap_cover_release_after_sync_) {
    FinishTapCoverRelease(); // the pending sync is dropped above: its deferred release must not wait for it
  }
  ai_dot_.SetCallbacks({.on_tap =
                            [this]() {
                              if (on_ai_dot_tap_) {
                                on_ai_dot_tap_();
                              }
                            },
                        .on_moved =
                            [this](const AiDotPlace& place, const bool tucked) {
                              if (on_ai_dot_moved_) {
                                on_ai_dot_moved_(place.left, place.y_permille, tucked);
                              }
                            },
                        .dirty = [this]() { DirtyAiDot(); }});
  if (state_.titlebar_traffic_lights) {
    // Leading traffic lights: ~8+12×3+8×2+8 ≈ 68dp (native-like spacing).
    config_.titlebar_controls_width_dp = 68.f;
  }
  if (state_.titlebar_visible) {
    DesktopWindowChrome::Install();
    DesktopWindowChrome::SetLayout(config_.titlebar_height_dp, config_.titlebar_controls_width_dp, 5.f,
                                   state_.titlebar_traffic_lights);
    state_.window_corners_small = DesktopWindowChrome::SystemRoundsCorners(); // Install asked (Windows 11)
  }
}

ui::Element* ShellHost::ShellRoot() const {
  if (!context_ || context_->GetNumDocuments() == 0) {
    return nullptr;
  }
  return context_->GetDocument(0)->GetElementById("shell-root");
}

int ShellHost::AllocatePaneId() {
  return next_pane_id_++;
}

int ShellHost::AllocateOverlayId() {
  return next_overlay_id_++;
}

const PaneState* ShellHost::FindPane(const std::string& key) const {
  for (const PaneState& pane : state_.panes) {
    if (pane.spec.key == key) {
      return &pane;
    }
  }
  return nullptr;
}

void ShellHost::RegisterPane(const PaneSpec& spec) {
  if (FindPane(spec.key)) {
    return;
  }
  PaneState pane;
  pane.spec = spec;
  pane.id = AllocatePaneId();
  state_.panes.push_back(std::move(pane));
}

void ShellHost::SetAuxiliaryAvailable(bool available) {
  const bool was_available = state_.auxiliary_available;
  state_.auxiliary_available = available;
  if (!available) {
    state_.auxiliary_open = false;
  }
  DirtyNavChrome();
  // Compact: callers open the sheet via OpenAuxiliary() when appropriate. Do not toast
  // "tap Preview" here — that message stuck on mobile when the fake frame clock stalled,
  // and it conflicts with auto-open. Expanded still opens the side pane immediately.
  if (available && !was_available && state_.layout_mode == LayoutMode::Expanded) {
    state_.auxiliary_open = true;
    RequestSyncLayout();
  }
}

void ShellHost::OpenAuxiliary() {
  if (!state_.auxiliary_available) {
    return;
  }
  state_.auxiliary_open = true;
  RequestSyncLayout();
}

void ShellHost::CloseAuxiliary() {
  state_.auxiliary_open = false;
  RequestSyncLayout();
}

bool ShellHost::AskSideSlotShown() const {
  return state_.layout_mode == LayoutMode::Expanded && state_.primary_pane_key == "chat";
}

bool ShellHost::OpenAskSide() {
  if (state_.layout_mode != LayoutMode::Expanded || !AskSideSlotShown()) {
    return false;
  }
  if (state_.ask_side_open) {
    return true;
  }
  state_.ask_side_open = true;
  RefreshAskSide(/*opening=*/true);
  if (on_ask_side_changed_) {
    on_ask_side_changed_(true);
  }
  return true;
}

void ShellHost::CloseAskSide(const bool by_user) {
  if (!state_.ask_side_open) {
    return;
  }
  state_.ask_side_open = false;
  state_.ask_side_drawer = false;
  RefreshAskSide(/*opening=*/false, /*refocus_chat=*/by_user);
  if (on_ask_side_changed_) {
    on_ask_side_changed_(false);
  }
}

void ShellHost::RefreshAskSide(const bool opening, const bool refocus_chat) {
  if (!context_ || context_->GetNumDocuments() == 0) {
    return;
  }
  ui::ElementDocument* doc = context_->GetDocument(0);
  ui::Element* slot = doc->GetElementById("shell-ask-side");
  if (!slot) {
    return; // no chat shown: the slot is drawn (open) by the next layout that has one
  }
  if (state_.ask_side_open) {
    if (opening) {
      (void)ApplyAskSideFit(doc, /*opening=*/true);
    }
    slot->SetClass("shell-ask-side--open", true);
    slot->SetClass("shell-ask-side--drawer", state_.ask_side_drawer);
    if (ui::Element* mount = doc->GetElementById("shell-ask-side-mount"); mount && mount->GetNumChildren() == 0) {
      const std::string body = ViewCatalog::LoadBody("ask_ai");
      if (!body.empty()) {
        RmlMount::MountInner(mount, body);
      }
    }
    if (opening) {
      // The field takes the typing at once; the view is in the DOM after the mount above.
      AppRuntime::PostUI([this]() {
        if (!state_.ask_side_open || !context_ || context_->GetNumDocuments() == 0) {
          return;
        }
        if (ui::Element* input = context_->GetDocument(0)->GetElementById("ask-ai-input")) {
          input->Focus();
        }
      });
    }
    return;
  }
  slot->SetClass("shell-ask-side--open", false);
  slot->SetClass("shell-ask-side--drawer", false);
  (void)ApplyAskSideDrawerEdges(slot, nullptr, 1.f); // not a drawer any more: the measured edges go
  // Never clear the view from inside its own click (its "Open in AI chat" closes the panel): the next UI turn.
  AppRuntime::PostUI([this, refocus_chat]() {
    if (state_.ask_side_open || !context_ || context_->GetNumDocuments() == 0) {
      return;
    }
    ui::ElementDocument* later = context_->GetDocument(0);
    if (ui::Element* mount = later->GetElementById("shell-ask-side-mount"); mount && mount->GetNumChildren() > 0) {
      RmlMount::MountInner(mount, {});
    }
    // Back to typing in the chat, only when the user closed the panel (its button, Escape) with a chat showing: a
    // close the user did not start (a layout switch, moving into an AI chat, "Open in AI chat") leaves focus alone.
    if (refocus_chat && AskSideSlotShown()) {
      if (ui::Element* draft = later->GetElementById("draft-input")) {
        draft->Focus();
      }
    }
  });
}

bool ShellHost::ApplyAskSideFit(ui::ElementDocument* doc, const bool opening) {
  if (!doc || !context_ || !state_.ask_side_open || state_.layout_mode != LayoutMode::Expanded) {
    return false;
  }
  ui::Element* slot = doc->GetElementById("shell-ask-side");
  ui::Element* row = slot ? slot->GetParentNode() : nullptr;
  if (!row) {
    return false;
  }
  const float ratio =
      context_->GetDensityIndependentPixelRatio() > 0.f ? context_->GetDensityIndependentPixelRatio() : 1.f;
  const auto width_dp = [ratio](ui::Element* element) {
    return element->GetBox().GetSize(ui::BoxArea::Border).x / ratio;
  };
  const float row_dp = width_dp(row);
  if (row_dp <= 0.f) {
    return false; // not laid out yet
  }
  // What the conversation column would be with the panel beside it and the list at its narrowest: the row, less every
  // other column (the nav rail, the splitters, an auxiliary pane), less the list's floor and the panel. Read from the
  // row, not from the conversation pane, so the answer does not move with the mode it picks.
  ui::Element* primary = doc->GetElementById("pane-chat");
  ui::Element* list = doc->GetElementById("shell-nav-content-mount");
  float others_dp = 0.f;
  for (int i = 0; i < row->GetNumChildren(); ++i) {
    ui::Element* child = row->GetChild(i);
    // The splitters straddle the neighbouring panes' borders (negative margins): they take no room of their own.
    if (child != slot && child != primary && child != list && !child->IsClassSet("shell-splitter")) {
      others_dp += width_dp(child);
    }
  }
  const float list_floor_dp = list && width_dp(list) > 0.f ? static_cast<float>(ShellLayout::kSidebarMinWidthDp) : 0.f;
  const float conversation_dp = row_dp - others_dp - list_floor_dp - static_cast<float>(ShellLayout::kAskSideWidthDp);
  const bool drawer = ShellLayout::AskSideIsDrawer(
      conversation_dp, opening ? std::nullopt : std::optional<bool>(state_.ask_side_drawer));
  bool changed = false;
  if (drawer != state_.ask_side_drawer) {
    state_.ask_side_drawer = drawer;
    slot->SetClass("shell-ask-side--drawer", drawer);
    changed = true;
  }
  return ApplyAskSideDrawerEdges(slot, primary, ratio) || changed;
}

bool ShellHost::ApplyAskSideDrawerEdges(ui::Element* slot, ui::Element* conversation, const float ratio) {
  // A drawer is absolutely placed in the window's layer, so its right and bottom are measured: the right edge is the
  // conversation's (not the window's: a contact-detail pane may sit on the right of it) and the bottom is the top of
  // the composer strip (so the drawer never covers the Send button). Not a drawer: the inline edges go.
  std::pair<int, int> edges{-1, -1};
  if (state_.ask_side_drawer && conversation) {
    ui::Element* layer = slot->GetOffsetParent();
    if (layer) {
      const ui::Vector2f layer_at = layer->GetAbsoluteOffset(ui::BoxArea::Padding);
      const ui::Vector2f layer_size = layer->GetBox().GetSize(ui::BoxArea::Padding);
      const ui::Vector2f chat_at = conversation->GetAbsoluteOffset(ui::BoxArea::Border);
      const ui::Vector2f chat_size = conversation->GetBox().GetSize(ui::BoxArea::Border);
      float strip_top = chat_at.y + chat_size.y;
      for (int i = 0; i < conversation->GetNumChildren(); ++i) {
        if (ui::Element* child = conversation->GetChild(i); child->IsClassSet("shell-pane-composer-bar")) {
          strip_top = std::min(strip_top, child->GetAbsoluteOffset(ui::BoxArea::Border).y);
        }
      }
      edges.first =
          std::max(0, static_cast<int>(std::lround((layer_at.x + layer_size.x - chat_at.x - chat_size.x) / ratio)));
      edges.second = std::max(0, static_cast<int>(std::lround((layer_at.y + layer_size.y - strip_top) / ratio)));
    }
  }
  // What is applied is kept on the slot itself (an attribute), so a layout that draws the slot anew starts clean.
  const std::string applied =
      edges.first < 0 ? std::string() : std::to_string(edges.first) + "," + std::to_string(edges.second);
  if (applied == slot->GetAttribute("ask-edges", ui::String()).c_str()) {
    return false;
  }
  slot->SetAttribute("ask-edges", applied.c_str());
  if (edges.first < 0) {
    slot->RemoveProperty("right");
    slot->RemoveProperty("bottom");
  } else {
    slot->SetProperty("right", (std::to_string(edges.first) + "dp").c_str());
    slot->SetProperty("bottom", (std::to_string(edges.second) + "dp").c_str());
  }
  return true;
}

void ShellHost::ClearTabContext(const bool keep_compact_chat) {
  if (!keep_compact_chat) {
    state_.primary_pane_key.clear();
    state_.compact_chat_open = false;
    CloseAskSideWhenNoChat();
  }
  state_.auxiliary_open = false;
  while (!state_.transient_stack.empty()) {
    PopTransient(); // each pushed page is told it is gone (New chat / Add contact flags), top first
  }
  state_.transient_active = false;
  state_.secret_page_open = false;
  pending_dismiss_.reset();
  local_back_stack_.clear();
  DetachDismissGestures();
  CloseAiDrawer();
}

void ShellHost::SetPrimaryPane(const std::string& key) {
  state_.primary_pane_key = key.c_str();
  CloseAskSideWhenNoChat();
  RequestSyncLayout();
}

void ShellHost::CloseAskSideWhenNoChat() {
  // The side panel belongs to the chat pane: with Home, Contacts or Settings in its place nobody can see it, so it
  // closes (the phone's dot panel is a sheet that must be closed before leaving). Its owner hears it closed, so
  // nothing keeps treating it as on screen (an unread mark held back for an answer nobody sees).
  if (state_.ask_side_open && state_.layout_mode == LayoutMode::Expanded && state_.primary_pane_key != "chat") {
    CloseAskSide();
  }
}

void ShellHost::ClearPrimaryPane() {
  SetPrimaryPane("");
}

void ShellHost::SelectNavTab(NavTab tab) {
  if (state_.unlock_in_progress && tab != NavTab::Home) {
    ShellFeedback::ShowToast(state_, Tr("startup.still_preparing"));
    DirtyFeedback();
    return;
  }
  // The AI drawer never outlives a tab pick, whichever tab (DEV/PLAN-minimal-nav.md C).
  CloseAiDrawer();
  const bool tab_changed = state_.nav_tab != tab;
  bool chat_shown_again = false;
  if (tab_changed) {
    // Phones (DEV/PLAN-minimal-nav.md A): entering a hidden tab (Me, Contacts) from a tab in the bar remembers that
    // tab, whichever way it was entered (avatar, invite link, the AI opening Settings); hidden to hidden keeps it.
    // Remembered in every layout: a window narrowed to the phone layout on Settings still goes back to that tab.
    // A chat overlay open on that tab stays open under the hidden tab's page, and is there again on the way back.
    const bool compact = state_.layout_mode == LayoutMode::Compact;
    const bool from_hidden = ShellLayout::IsHiddenTabOnCompact(state_.nav_tab);
    const bool to_hidden = ShellLayout::IsHiddenTabOnCompact(tab);
    if (to_hidden && !from_hidden) {
      tab_before_hidden_ = state_.nav_tab;
    }
    const bool keep_compact_chat =
        compact && state_.compact_chat_open && (to_hidden || (from_hidden && tab == tab_before_hidden_));
    chat_shown_again = keep_compact_chat && from_hidden && !to_hidden;
    ClearTabContext(keep_compact_chat);
    // The new root page opens at its top, large title showing.
    SetLargeTitleCollapsed(false);
  }
  // The wide layout's AI tab with a conversation open: picking AI again goes back to the AI home (the phone's second tap
  // on AI opens its conversation drawer; here the list is always beside the page, so the tap leaves the conversation).
  const bool back_to_ai_home = !tab_changed && tab == NavTab::Home && state_.layout_mode == LayoutMode::Expanded &&
                               !state_.primary_pane_key.empty() && state_.primary_pane_key != "home";
  state_.nav_tab = tab;
  ShellLayout::SyncNavTabString(state_);
  RefreshCallIndicators(); // the Chats icon's call dot is for the other tabs
  // The tab bar highlights the tab a hidden tab's page (Settings) was entered from.
  state_.nav_bar_tab_str = ShellLayout::NavTabString(tab == NavTab::Contacts ? tab_before_hidden_ : tab);
  DataModelHost::Instance().Dirty("window", "nav_bar_tab");
  if ((tab_changed || back_to_ai_home) && on_nav_tab_changed_) {
    on_nav_tab_changed_(tab);
  }
  if (chat_shown_again && on_compact_chat_shown_again_) {
    // Messages that came while the hidden tab covered the chat were not on screen; they are now.
    on_compact_chat_shown_again_();
  }
  RequestSyncLayout();
}

void ShellHost::SetSecretPageOpen(const bool open) {
  if (state_.secret_page_open == open) {
    return;
  }
  state_.secret_page_open = open;
  // The tab bar goes (or comes back) with the page: layout and bar are rebuilt.
  RequestSyncLayout();
}

void ShellHost::HiddenTabBack() {
  if (!ShellLayout::HiddenTabShown(state_)) {
    return;
  }
  // Settings with no chat under it is a root page of the bar: its system back lands on the chat page.
  SelectNavTab(ShellLayout::HiddenTabHasBack(state_) ? tab_before_hidden_ : NavTab::Sessions);
}

void ShellHost::OpenAiDrawer() {
  if (state_.layout_mode != LayoutMode::Compact || state_.ai_drawer_open) {
    return;
  }
  // The keyboard would stay up over the list (and the composer under the scrim would keep typing).
  ReleaseKeyboard();
  state_.ai_drawer_open = true;
  drawer_enter_pending_ = true;
  DataModelHost::Instance().Dirty("window", "ai_drawer_open");
  RemountAiDrawer();
}

void ShellHost::CloseAiDrawer() {
  if (!state_.ai_drawer_open) {
    return;
  }
  state_.ai_drawer_open = false;
  drawer_enter_pending_ = false;
  // Released now: a picked row's click is still being dispatched, and its DOM goes on the next UI turn.
  drawer_session_swipe_.Detach();
  DataModelHost::Instance().Dirty("window", "ai_drawer_open");
  RemountAiDrawer();
}

void ShellHost::ReleaseKeyboard() {
  if (context_) {
    if (ui::Element* focused = context_->GetFocusElement()) {
      focused->Blur();
    }
  }
  if (ui::SystemInterface* system = ui::GetSystemInterface()) {
    system->DeactivateKeyboard();
  }
  if (bottom_chrome_open_) {
    ClearBottomChrome();
  }
  // The platform reports the keyboard gone a moment later; the page lays out without it now.
  if (state_.safe_area_bottom_dp >= kImeLatchMinDp) {
    state_.safe_area_bottom_dp = safe_area_bottom_from_prefs_dp_;
    ApplySafeAreaLayout();
  }
}

void ShellHost::RemountAiDrawer() {
  if (!context_) {
    return;
  }
  if (remount_ai_drawer_pending_) {
    Backend::RequestForceFrame();
    return;
  }
  // Never MountInner from inside a click (the ✕, the scrim, a row): that destroys the event target mid-dispatch.
  remount_ai_drawer_pending_ = true;
  AppRuntime::PostUI([this]() { FlushRemountAiDrawer(); });
  Backend::RequestForceFrame();
}

void ShellHost::FlushRemountAiDrawer() {
  if (!remount_ai_drawer_pending_) {
    return;
  }
  remount_ai_drawer_pending_ = false;
  RemountAiDrawerNow();
}

void ShellHost::RemountAiDrawerNow() {
  drawer_session_swipe_.Detach();
  if (!context_ || context_->GetNumDocuments() == 0) {
    return;
  }
  ui::ElementDocument* doc = context_->GetDocument(0);
  ui::Element* host = doc->GetElementById("shell-ai-drawer-host");
  if (!host) {
    return;
  }
  const std::string html = Rml().AiDrawer();
  RmlMount::MountInner(host, html);
  if (html.empty()) {
    drawer_enter_pending_ = false;
    AttachDrawerOpenGesture();
    return;
  }
  drawer_open_gesture_.Detach();
  MountAiDrawer();
  if (ui::Element* layer = host->GetFirstChild(); layer && std::exchange(drawer_enter_pending_, false)) {
    layer->SetClass("shell-drawer-layer--enter", true); // slides in (and the scrim fades in) once, when opened
  }
  ApplySafeAreaLayout(); // its bottom row clears the home indicator
}

void ShellHost::MountAiDrawer() {
  if (!context_ || context_->GetNumDocuments() == 0) {
    return;
  }
  ui::ElementDocument* doc = context_->GetDocument(0);
  ui::Element* target = doc->GetElementById("shell-ai-drawer-mount");
  if (!target) {
    return;
  }
  const std::string body = ViewCatalog::LoadBody("ai_drawer");
  if (body.empty()) {
    return;
  }
  RmlMount::MountInner(target, body);
  // The drawer's list has its own id (the AI page's inline list stays in the DOM, hidden): its rows swipe the same.
  if (ui::Element* list = doc->GetElementById("ai-drawer-sessions")) {
    drawer_session_swipe_.Attach(list, context_, [this](const std::string& thread_id, SessionSwipeAction action) {
      if (on_session_swipe_action_) {
        on_session_swipe_action_(thread_id, action);
      }
    });
  }
}

void ShellHost::AttachDrawerOpenGesture() {
  drawer_open_gesture_.Detach();
  if (!context_ || context_->GetNumDocuments() == 0 || state_.layout_mode != LayoutMode::Compact ||
      state_.nav_tab != NavTab::Home || state_.compact_chat_open) {
    return;
  }
  // The AI page's minimal block (home.rml #home-landing); with the 动态 widgets shown it is only the dock, so the
  // drag is not offered there (the bar's ☰ still is).
  ui::Element* landing = context_->GetDocument(0)->GetElementById("home-landing");
  if (!landing) {
    return;
  }
  ui::ObserverPtr<ui::Element> landing_ptr = landing->GetObserverPtr();
  drawer_open_gesture_.Attach(
      landing, context_, {},
      [this, landing_ptr]() {
        return HomeRootShown() && landing_ptr && landing_ptr->IsClassSet("home-landing--minimal");
      },
      [this]() { OpenAiDrawer(); });
}

bool ShellHost::HomeRootShown() const {
  return state_.layout_mode == LayoutMode::Compact && state_.nav_tab == NavTab::Home && !state_.compact_chat_open &&
         state_.transient_stack.empty() && state_.overlay_stack.empty() && !state_.ai_drawer_open;
}

bool ShellHost::HiddenTabRootShown() const {
  return ShellLayout::HiddenTabHasBack(state_) && local_back_stack_.empty() &&
         ShellInterruption::Top(state_) == InterruptionKind::None;
}

bool ShellHost::SettingsHomeRootShown() const {
  return ShellLayout::HiddenTabShown(state_) && !ShellLayout::HiddenTabHasBack(state_) && local_back_stack_.empty() &&
         ShellInterruption::Top(state_) == InterruptionKind::None;
}

void ShellHost::SetLargeTitleCollapsed(const bool collapsed) {
  if (state_.large_title_collapsed == collapsed) {
    return;
  }
  state_.large_title_collapsed = collapsed;
  DataModelHost::Instance().Dirty("window", "large_title_collapsed");
}

void ShellHost::SetChatsLink(const ChatsLink link) {
  ui::String state;
  const char* text_key = nullptr;
  switch (link) {
    case ChatsLink::Online:
      state = "ok";
      text_key = "shell.chats.link_online";
      break;
    case ChatsLink::Connecting:
      state = "connecting";
      text_key = "shell.chats.link_connecting";
      break;
    case ChatsLink::Offline:
      state = "offline";
      text_key = "shell.chats.link_offline";
      break;
    case ChatsLink::Unknown:
      break;
  }
  const ui::String text = text_key ? ui::String(Tr(text_key).c_str()) : ui::String();
  if (state_.chats_link_state == state && state_.chats_link_text == text) {
    return;
  }
  state_.chats_link_state = state;
  state_.chats_link_text = text;
  DataModelHost::Instance().Dirty("window", "chats_link_state");
  DataModelHost::Instance().Dirty("window", "chats_link_text");
}

void ShellHost::OpenCompactChat() {
  if (state_.layout_mode != LayoutMode::Compact) {
    return;
  }
  // A conversation picked in the AI drawer (or opened any other way) closes it.
  CloseAiDrawer();
  // A notification tap's chat (and only that one) is there at once when the cover goes, not sliding in over the page
  // left behind.
  if (!state_.compact_chat_open && !(tapped_chat_opening_ && tap_cover_.Armed())) {
    page_enter_pending_id_ = "shell-chat-overlay";
  }
  state_.compact_chat_open = true;
  if (pending_dismiss_ && pending_dismiss_->target == DismissTarget::CompactChatOverlay) {
    pending_dismiss_.reset();
  }
  RequestSyncLayout();
}

void ShellHost::CloseCompactChat() {
  if (!state_.compact_chat_open) {
    return;
  }
  state_.compact_chat_open = false;
  if (pending_dismiss_ && pending_dismiss_->target == DismissTarget::CompactChatOverlay) {
    pending_dismiss_.reset();
  }
  DetachDismissGestures();
  RequestSyncLayout();
}

void ShellHost::SetSidebarPrefs(int width_dp, bool collapsed) {
  const int clamped = ShellLayout::ClampSidebarWidthDp(width_dp);
  if (state_.sidebar_width_dp == clamped && state_.sidebar_collapsed == collapsed) {
    return;
  }
  state_.sidebar_width_dp = clamped;
  state_.sidebar_collapsed = collapsed;
  // The shell may already be mounted with the defaults; remount so the pane and the splitter's
  // starting width use the stored values.
  DirtyNavChrome();
  RequestSyncLayout();
}

void ShellHost::SetOnSidebarChanged(std::function<void(int width_dp, bool collapsed)> callback) {
  on_sidebar_changed_ = std::move(callback);
}

void ShellHost::SetAuxiliaryWidthPref(int width_dp) {
  const int clamped = ShellLayout::ClampAuxiliaryWidthDp(width_dp);
  if (state_.auxiliary_width_dp == clamped) {
    return;
  }
  state_.auxiliary_width_dp = clamped;
  // Remount so an already-open auxiliary pane and the splitter's starting width use the stored value.
  RequestSyncLayout();
}

void ShellHost::SetOnAuxiliaryWidthChanged(std::function<void(int width_dp)> callback) {
  on_auxiliary_width_changed_ = std::move(callback);
}

void ShellHost::NotifySidebarChanged() {
  if (on_sidebar_changed_) {
    on_sidebar_changed_(state_.sidebar_width_dp, state_.sidebar_collapsed);
  }
}

void ShellHost::ToggleSidebarCollapsed() {
  if (state_.layout_mode != LayoutMode::Expanded || !ShellLayout::ExpandedTabHasSecondary(state_.nav_tab)) {
    return;
  }
  state_.sidebar_collapsed = !state_.sidebar_collapsed;
  NotifySidebarChanged();
  DirtyNavChrome();
  RequestSyncLayout();
}

void ShellHost::ToggleAuxiliary() {
  if (!state_.auxiliary_available) {
    return;
  }
  state_.auxiliary_open = !state_.auxiliary_open;
  RequestSyncLayout();
}

void ShellHost::PushTransient(const PaneSpec& spec) {
  CloseAiDrawer();
  PaneState pane;
  pane.spec = spec;
  pane.spec.role = PaneRole::Transient;
  pane.id = AllocatePaneId();
  state_.transient_stack.push_back(std::move(pane));
  state_.transient_active = true;
  page_enter_pending_id_ = "shell-transient-layer";
  RequestSyncLayout();
}

void ShellHost::PopTransient() {
  if (state_.transient_stack.empty()) {
    return;
  }
  const std::string popped_key = state_.transient_stack.back().spec.key;
  state_.transient_stack.pop_back();
  state_.transient_active = !state_.transient_stack.empty();
  if (on_transient_popped_) {
    on_transient_popped_(popped_key);
  }
  RequestSyncLayout();
}

int ShellHost::PushLayer(const PaneSpec& spec) {
  CloseAiDrawer();
  OverlayEntry entry;
  entry.id = AllocateOverlayId();
  entry.kind = OverlayKind::Generic;
  entry.key = spec.key;
  entry.rml_path = spec.rml_path.empty() ? ViewCatalog::ResolvePath(spec.key) : spec.rml_path;
  entry.page_sheet = spec.page_sheet;
  entry.full_screen = spec.full_screen;
  entry.sheet_detent = spec.sheet_detent;
  entry.modal = spec.modal;
  if (entry.page_sheet && state_.layout_mode == LayoutMode::Compact) {
    sheet_enter_pending_id_ = "shell-page-sheet-" + std::to_string(entry.id);
  }
  state_.overlay_stack.push_back(std::move(entry));
  if (!spec.return_focus_id.empty()) {
    saved_focus_id_ = spec.return_focus_id.c_str();
  } else {
    SaveFocus();
  }
  if (spec.modal && context_) {
    // A modal panel takes the keyboard: whatever was typing behind it (the composer) stops receiving keys. The focus
    // saved above comes back when the layer closes.
    if (ui::Element* focus = context_->GetFocusElement()) {
      focus->Blur();
    }
  }
  RequestSyncLayout();
  return state_.overlay_stack.back().id;
}

void ShellHost::SetSheetDetent(const int layer_id, const SheetDetent detent) {
  for (OverlayEntry& entry : state_.overlay_stack) {
    if (entry.id != layer_id || !entry.page_sheet) {
      continue;
    }
    entry.sheet_detent = detent;
    const bool keyboard_up = !bottom_chrome_open_ && state_.safe_area_bottom_dp >= kImeLatchMinDp;
    if (detent != SheetDetent::Full && keyboard_up) {
      // Dragged down while typing: the keyboard goes, or the sheet would stay full height.
      if (context_ && context_->GetFocusElement()) {
        context_->GetFocusElement()->Blur();
      }
      if (ui::SystemInterface* system = ui::GetSystemInterface()) {
        system->DeactivateKeyboard();
      }
    }
    ApplySafeAreaLayout();
    return;
  }
}

void ShellHost::CloseLayer(int layer_id) {
  if (state_.overlay_stack.empty()) {
    return;
  }
  const int closing_id = layer_id < 0 ? state_.overlay_stack.back().id : layer_id;
  if (flow_coordinator_.notify_layer_closing) {
    flow_coordinator_.notify_layer_closing(closing_id);
  }
  if (layer_id < 0) {
    state_.overlay_stack.pop_back();
  } else {
    state_.overlay_stack.erase(std::remove_if(state_.overlay_stack.begin(), state_.overlay_stack.end(),
                                              [layer_id](const OverlayEntry& entry) { return entry.id == layer_id; }),
                               state_.overlay_stack.end());
  }
  auto [first, last] = layer_closed_watchers_.equal_range(closing_id);
  std::vector<std::function<void()>> watchers;
  for (auto it = first; it != last; ++it) {
    watchers.push_back(std::move(it->second));
  }
  layer_closed_watchers_.erase(first, last);
  for (auto& closed : watchers) {
    if (closed) {
      closed();
    }
  }
  RequestSyncLayout(true);
}

void ShellHost::SetWindowTitle(const std::string& title) {
  if (state_.window_title == title.c_str()) {
    return;
  }
  state_.window_title = title.c_str();
  DataModelHost::Instance().Dirty("window", "window_title");
}

void ShellHost::SetDropHint(const std::string& text, const std::optional<NameWords>& words) {
  const bool visible = !text.empty();
  const bool can = visible && words.has_value();
  const NameWords parts = can ? *words : NameWords{};
  if (state_.drop_hint_visible == visible && state_.drop_hint_text == text.c_str() && state_.drop_hint_can == can &&
      state_.drop_hint_prefix == parts.prefix.c_str() && state_.drop_hint_name == parts.name.c_str() &&
      state_.drop_hint_suffix == parts.suffix.c_str()) {
    return;
  }
  state_.drop_hint_visible = visible;
  state_.drop_hint_text = text.c_str();
  state_.drop_hint_can = can;
  state_.drop_hint_prefix = parts.prefix.c_str();
  state_.drop_hint_name = parts.name.c_str();
  state_.drop_hint_suffix = parts.suffix.c_str();
  for (const char* field : {"drop_hint_visible", "drop_hint_text", "drop_hint_can", "drop_hint_prefix",
                            "drop_hint_name", "drop_hint_suffix"}) {
    DataModelHost::Instance().Dirty("window", field);
  }
}

void ShellHost::CloseAllLayers() {
  while (!state_.overlay_stack.empty()) {
    CloseLayer(-1);
  }
}

void ShellHost::WatchLayerClosed(const int layer_id, std::function<void()> closed) {
  if (HasLayer(layer_id) && closed) {
    layer_closed_watchers_.emplace(layer_id, std::move(closed));
  }
}

bool ShellHost::HasLayer(const int layer_id) const {
  return std::any_of(state_.overlay_stack.begin(), state_.overlay_stack.end(),
                     [layer_id](const OverlayEntry& entry) { return entry.id == layer_id; });
}

void ShellHost::ClosePageSheets() {
  std::vector<int> sheets;
  for (auto it = state_.overlay_stack.rbegin(); it != state_.overlay_stack.rend(); ++it) {
    if (it->page_sheet) {
      sheets.push_back(it->id);
    }
  }
  for (const int id : sheets) {
    CloseLayer(id);
  }
}

DismissTarget ShellHost::ResolveDismissTarget() const {
  if (!local_back_stack_.empty()) {
    return DismissTarget::LocalBack;
  }
  switch (ShellInterruption::Top(state_)) {
    case InterruptionKind::OverlayLayer:
      return DismissTarget::OverlayLayer;
    case InterruptionKind::Transient:
      return DismissTarget::Transient;
    case InterruptionKind::AuxiliarySheet:
      return DismissTarget::AuxiliarySheet;
    case InterruptionKind::CompactChatOverlay:
      return DismissTarget::CompactChatOverlay;
    case InterruptionKind::None:
      // A hidden tab's root page (phone Me / Contacts) goes back to the tab it came from.
      if (HiddenTabRootShown()) {
        return DismissTarget::HiddenTab;
      }
      return kSystemBackLeavesSettingsHome && SettingsHomeRootShown() ? DismissTarget::HiddenTab : DismissTarget::None;
    case InterruptionKind::Dialog:
    case InterruptionKind::PinGate:
    case InterruptionKind::CallRing:
    case InterruptionKind::LiveSessionOn:
      return DismissTarget::None;
  }
  return DismissTarget::None;
}

ui::Element* ShellHost::PageElementFor(DismissTarget target) const {
  if (state_.layout_mode != LayoutMode::Compact || !context_ || context_->GetNumDocuments() == 0) {
    return nullptr;
  }
  const char* id = nullptr;
  switch (target) {
    case DismissTarget::LocalBack:
      if (!local_back_stack_.empty() && local_back_stack_.back().id == "settings_detail") {
        id = "settings-detail-view";
      } else if (!local_back_stack_.empty() && local_back_stack_.back().id == "settings_subpage") {
        id = "settings-subpage-view";
      }
      break;
    case DismissTarget::Transient:
      id = "shell-transient-layer";
      break;
    case DismissTarget::CompactChatOverlay:
      id = "shell-chat-overlay";
      break;
    case DismissTarget::HiddenTab:
      id = "shell-nav-page";
      break;
    case DismissTarget::OverlayLayer:
      if (TopPageSheet()) {
        const std::string sheet_id = "shell-page-sheet-" + std::to_string(state_.overlay_stack.back().id);
        return context_->GetDocument(0)->GetElementById(sheet_id.c_str());
      }
      break;
    default:
      break;
  }
  return id ? context_->GetDocument(0)->GetElementById(id) : nullptr;
}

bool ShellHost::TopPageSheet() const {
  return state_.layout_mode == LayoutMode::Compact && !state_.overlay_stack.empty() &&
         state_.overlay_stack.back().page_sheet;
}

void ShellHost::PlayPageEnter(const char* element_id) {
  if (state_.layout_mode != LayoutMode::Compact || !context_ || context_->GetNumDocuments() == 0) {
    return;
  }
  if (ui::Element* page = context_->GetDocument(0)->GetElementById(element_id)) {
    page->SetClass("shell-page-enter", true);
  }
}

void ShellHost::BeginAnimatedDismiss(DismissTarget target) {
  if (target == DismissTarget::HiddenTab && !ShellLayout::HiddenTabHasBack(state_)) {
    // Settings home as a root page: nothing is under it to slide away from.
    CommitDismiss(target);
    return;
  }
  int delay_ms = 220;
  const bool gesture_started = std::exchange(slide_out_started_, false);
  if (ui::Element* page = PageElementFor(target)) {
    delay_ms = kPageSlideMs;
    if (!gesture_started && target == DismissTarget::OverlayLayer) {
      // Page sheet (scrim tap, close button): slide it down, as a released swipe does.
      const float ratio = context_->GetDensityIndependentPixelRatio();
      const float height_px = page->GetBox().GetSize(ui::BoxArea::Border).y;
      const float height_dp = ratio > 0.f && height_px > 0.f ? height_px / ratio : 800.f;
      page->SetClass("shell-page-sheet-enter", false);
      page->SetClass("shell-swipe-dragging", false);
      const std::string value = "translateY(" + std::to_string(static_cast<int>(height_dp)) + "dp)";
      page->SetProperty("transform", value.c_str());
    } else if (!gesture_started) {
      // Back button / key: slide the page out to the right with the same 0.3s transition a released swipe uses.
      // The drag class (transition: none) and the enter animation must be gone for the transition to run.
      const float ratio = context_->GetDensityIndependentPixelRatio();
      const float width_px = page->GetBox().GetSize(ui::BoxArea::Border).x;
      const float width_dp = ratio > 0.f && width_px > 0.f ? width_px / ratio : state_.shell_width_dp;
      page->SetClass("shell-page-enter", false);
      page->SetClass("shell-swipe-dragging", false);
      const std::string value = "translateX(" + std::to_string(static_cast<int>(width_dp)) + "dp)";
      page->SetProperty("transform", value.c_str());
    }
  }
  pending_dismiss_ = PendingDismiss{
      .target = target,
      .at = std::chrono::steady_clock::now() + std::chrono::milliseconds(delay_ms),
  };
}

void ShellHost::CommitDismiss(DismissTarget target) {
  pending_dismiss_.reset();
  switch (target) {
    case DismissTarget::None:
      return;
    case DismissTarget::LocalBack: {
      if (local_back_stack_.empty()) {
        return;
      }
      LocalBackEntry entry = std::move(local_back_stack_.back());
      local_back_stack_.pop_back();
      if (entry.commit) {
        entry.commit();
      }
      // commit schedules RefreshDismissGestures after the detail DOM updates.
      DirtyNavChrome();
      return;
    }
    case DismissTarget::CompactChatOverlay:
      CloseCompactChat();
      return;
    case DismissTarget::AuxiliarySheet:
      CloseAuxiliary();
      return;
    case DismissTarget::Transient:
      PopTransient();
      return;
    case DismissTarget::OverlayLayer:
      CloseLayer();
      return;
    case DismissTarget::HiddenTab:
      HiddenTabBack();
      return;
  }
}

bool ShellHost::RequestDismiss(DismissStyle style, DismissTarget force) {
  if (pending_dismiss_) {
    return true;
  }
  const DismissTarget target = (force != DismissTarget::None) ? force : ResolveDismissTarget();
  if (target == DismissTarget::None) {
    return false;
  }
  if (style == DismissStyle::Animated) {
    BeginAnimatedDismiss(target);
    return true;
  }
  CommitDismiss(target);
  return true;
}

bool ShellHost::HandleDismiss() {
  if (ContextMenuHost::Instance().HandleDismiss()) {
    return true;
  }
  if (state_.statusbar_popover_open) {
    statusbar_.ClosePopover();
    return true;
  }
  if (state_.dialog.active) {
    if (state_.dialog.show_cancel) {
      ShellFeedback::DialogCancel(state_);
    } else {
      ShellFeedback::DialogOk(state_);
    }
    return true;
  }
  if (state_.pin_gate.active) {
    if (state_.pin_gate.create_mode || state_.pin_gate.chooser_mode || state_.pin_gate.identity_fork_mode ||
        state_.pin_gate.link_paste_mode || state_.pin_gate.verify_mode || state_.pin_gate.change_mode) {
      if (pin_gate_actions_.on_cancel) {
        pin_gate_actions_.on_cancel();
      }
    }
    // Unlock: consume Escape without dismissing or quitting.
    return true;
  }
  if (state_.call_in_progress.active && state_.call_in_progress.failed_kept) {
    // DEV/PLAN-call-failed-redial.md 6: the failure page kept with no call behind it — back / Escape is its Try later.
    if (call_actions_.leave_active) {
      call_actions_.leave_active();
    }
    return true;
  }
  // A group call with someone spotlit: back / Escape returns to the grid (V069). After an open dialog (above), before
  // the rest. Then (wide layout) the call's picture filling the window or the chat column goes back to its two thirds
  // (DEV/PLAN-desktop-call-ui.md C-2). One Escape does one thing; a layer open over the wide layout closes first.
  const bool wide = state_.layout_mode != LayoutMode::Compact;
  const bool wide_layer_open = wide && !state_.overlay_stack.empty();
  if (!wide_layer_open && state_.call_in_progress.active && state_.call_in_progress.show_roster &&
      (wide || state_.call_in_progress.mode != CallChromeMode::Minimized) &&
      !state_.call_in_progress.spotlight_stream.empty() && call_actions_.spotlight_grid) {
    call_actions_.spotlight_grid();
    return true;
  }
  if (wide && !wide_layer_open && state_.call_in_progress.active &&
      (state_.call_picture == CallPicture::FillWindow || state_.call_picture == CallPicture::FillColumn)) {
    SetCallPicture(CallPicture::TwoThirds);
    return true;
  }
  // Phone back order (Android system back, Escape; DEV/PLAN-minimal-nav.md A / C): what is drawn over the drawer
  // (a menu, a dialog, the PIN gate) closes first; then (1) the AI drawer, and nothing else with it.
  if (state_.ai_drawer_open) {
    CloseAiDrawer();
    return true;
  }
  if (bottom_chrome_open_) {
    if (on_bottom_chrome_dismissed_) {
      on_bottom_chrome_dismissed_();
    } else {
      ClearBottomChrome();
    }
    return true;
  }
  if (flow_coordinator_.handle_dismiss && flow_coordinator_.handle_dismiss()) {
    RequestSyncLayout();
    return true;
  }
  // The wide chat's ask-AI panel: after every layer, dialog and pushed page, before the rest.
  if (state_.ask_side_open && AskSideSlotShown() && state_.overlay_stack.empty() && state_.transient_stack.empty()) {
    CloseAskSide(/*by_user=*/true);
    return true;
  }
  // Then RequestDismiss: (2) a settings page (local back), a layer, a pushed page, the auxiliary sheet or the chat
  // overlay; (3) a hidden tab's root page back to its tab (HiddenTab); (4) nothing left: the caller's own
  // (PlatformNavigation minimises on phones).
  return RequestDismiss(DismissStyle::Instant);
}

void ShellHost::PushLocalBack(const std::string& id, std::function<void()> commit) {
  if (id.empty()) {
    return;
  }
  ClearLocalBack(id);
  local_back_stack_.push_back(LocalBackEntry{id, std::move(commit)});
  RefreshDismissGestures();
  if (id == "settings_detail") {
    PlayPageEnter("settings-detail-view"); // the inline detail is already in the DOM here
  } else if (id == "settings_subpage") {
    PlayPageEnter("settings-subpage-view"); // likewise the page pushed over a settings section
  }
}

bool ShellHost::ClearLocalBack(const std::string& id) {
  const auto before = local_back_stack_.size();
  local_back_stack_.erase(std::remove_if(local_back_stack_.begin(), local_back_stack_.end(),
                                         [&id](const LocalBackEntry& entry) { return entry.id == id; }),
                          local_back_stack_.end());
  if (local_back_stack_.size() != before) {
    if (pending_dismiss_ && pending_dismiss_->target == DismissTarget::LocalBack) {
      pending_dismiss_.reset();
    }
    RefreshDismissGestures();
    return true;
  }
  return false;
}

bool ShellHost::HasLocalBack(const std::string& id) const {
  return std::any_of(local_back_stack_.begin(), local_back_stack_.end(),
                     [&id](const LocalBackEntry& entry) { return entry.id == id; });
}

void ShellHost::RefreshDismissGestures() {
  DetachDismissGestures();
  AttachSwipeBackGesture();
}

void ShellHost::DirtyNavChrome() {
  DataModelHost::Instance().Dirty("window", "layout_mode");
  DataModelHost::Instance().Dirty("window", "nav_tab");
  DataModelHost::Instance().Dirty("window", "nav_badges");
  DataModelHost::Instance().Dirty("window", "nav_sessions_unread");
  DataModelHost::Instance().Dirty("window", "nav_contacts_unread");
  DataModelHost::Instance().Dirty("window", "nav_sessions_unread_display");
  DataModelHost::Instance().Dirty("window", "nav_contacts_unread_display");
  DataModelHost::Instance().Dirty("window", "nav_sessions_call");
  DataModelHost::Instance().Dirty("window", "compact_chat_open");
  DataModelHost::Instance().Dirty("window", "auxiliary_open");
  DataModelHost::Instance().Dirty("window", "sidebar_collapsed");
  DataModelHost::Instance().Dirty("window", "large_title_collapsed");
  DataModelHost::Instance().Dirty("window", "auxiliary_available");
  DataModelHost::Instance().Dirty("window", "transient_active");
}

void ShellHost::DirtyFeedback() {
  DataModelHost::Instance().Dirty("window", "banner_message");
  DataModelHost::Instance().Dirty("window", "toasts");
  DataModelHost::Instance().Dirty("window", "dialog_active");
  DataModelHost::Instance().Dirty("window", "dialog_title");
  DataModelHost::Instance().Dirty("window", "dialog_message");
  DataModelHost::Instance().Dirty("window", "dialog_show_cancel");
  DataModelHost::Instance().Dirty("window", "dialog_show_checkbox");
  DataModelHost::Instance().Dirty("window", "dialog_checkbox_label");
  DataModelHost::Instance().Dirty("window", "dialog_checkbox_checked");
  DataModelHost::Instance().Dirty("window", "dialog_show_prompt");
  DataModelHost::Instance().Dirty("window", "dialog_prompt_value");
  DataModelHost::Instance().Dirty("window", "dialog_note_line");
  DataModelHost::Instance().Dirty("window", "dialog_note_text");
  DataModelHost::Instance().Dirty("window", "dialog_note_open");
}

void ShellHost::DirtyPinGate() {
  DataModelHost::Instance().Dirty("window", "pin_gate_active");
  DataModelHost::Instance().Dirty("window", "pin_gate_identity_fork_mode");
  DataModelHost::Instance().Dirty("window", "pin_gate_chooser_mode");
  DataModelHost::Instance().Dirty("window", "pin_gate_create_mode");
  DataModelHost::Instance().Dirty("window", "pin_gate_link_paste_mode");
  DataModelHost::Instance().Dirty("window", "pin_gate_phrase_flow");
  DataModelHost::Instance().Dirty("window", "pin_gate_link_offer_qr_rml");
  DataModelHost::Instance().Dirty("window", "pin_gate_link_offer_code");
  DataModelHost::Instance().Dirty("window", "pin_gate_link_can_scan");
  DataModelHost::Instance().Dirty("window", "pin_gate_link_valid");
  DataModelHost::Instance().Dirty("window", "pin_gate_link_qr_side");
  DataModelHost::Instance().Dirty("window", "pin_gate_saved_copy_name");
  DataModelHost::Instance().Dirty("window", "pin_gate_unlock_mode");
  DataModelHost::Instance().Dirty("window", "pin_gate_forgot_open");
  DataModelHost::Instance().Dirty("window", "pin_gate_waiting_device_unlock");
  DataModelHost::Instance().Dirty("window", "pin_gate_verify_mode");
  DataModelHost::Instance().Dirty("window", "pin_gate_change_mode");
  DataModelHost::Instance().Dirty("window", "pin_gate_ask_confirm");
  DataModelHost::Instance().Dirty("window", "pin_gate_keypad");
  DataModelHost::Instance().Dirty("window", "pin_gate_keypad_busy");
  DataModelHost::Instance().Dirty("window", "pin_gate_keypad_slots");
  DataModelHost::Instance().Dirty("window", "pin_gate_keypad_filled");
  DataModelHost::Instance().Dirty("window", "pin_gate_keypad_ok_shown");
  DataModelHost::Instance().Dirty("window", "pin_gate_keypad_text_label");
  DataModelHost::Instance().Dirty("window", "pin_gate_keypad_offered");
  DataModelHost::Instance().Dirty("window", "pin_gate_biometric_key");
  DataModelHost::Instance().Dirty("window", "pin_gate_biometric_kind");
  DataModelHost::Instance().Dirty("window", "pin_gate_biometric_hint");
  DataModelHost::Instance().Dirty("window", "pin_gate_biometric_first");
  DataModelHost::Instance().Dirty("window", "pin_gate_title");
  DataModelHost::Instance().Dirty("window", "pin_gate_message");
  DataModelHost::Instance().Dirty("window", "pin_gate_error");
  DataModelHost::Instance().Dirty("window", "pin_gate_pin");
  DataModelHost::Instance().Dirty("window", "pin_gate_pin_confirm");
  DataModelHost::Instance().Dirty("window", "pin_gate_link_payload");
  DataModelHost::Instance().Dirty("window", "unlock_in_progress");
  DataModelHost::Instance().Dirty("window", "startup_cover_visible");
}

void ShellHost::DirtyWindow() {
  DirtyNavChrome();
  DirtyFeedback();
  DirtyPinGate();
  DirtyCallChrome();
  DirtyAiDot();
  statusbar_.Dirty();
}

void ShellHost::DirtyAiDot() {
  DataModelHost::Instance().Dirty("window", "ai_dot_shown");
  DataModelHost::Instance().Dirty("window", "ai_dot_look");
  DataModelHost::Instance().Dirty("window", "ai_dot_size");
  DataModelHost::Instance().Dirty("window", "ai_dot_idle");
  DataModelHost::Instance().Dirty("window", "ai_dot_asleep");
}

AiDotScene ShellHost::AiDotSceneNow() const {
  AiDotScene scene;
  scene.enabled = state_.ai_dot_enabled;
  scene.phone = state_.layout_mode == LayoutMode::Compact;
  // A ring or the call screen hides the dot; a call minimised to its bar keeps it (Kenneth 2026-11-06: ask the AI
  // while on a call).
  scene.call = state_.call_ring.active ||
               (state_.call_in_progress.active && state_.call_in_progress.mode != CallChromeMode::Minimized);
  scene.pin_gate = state_.pin_gate.active;
  // The startup cover, the onboarding wizard and a picture preview cover the whole screen.
  scene.cover = state_.startup_cover_visible || !overlay_bodies_.empty();
  scene.secret_page = secret_page_ && secret_page_();
  scene.layer_open = !state_.overlay_stack.empty();
  for (const OverlayEntry& overlay : state_.overlay_stack) {
    scene.scanning = scene.scanning || overlay.full_screen;
  }
  scene.keyboard_up = bottom_chrome_open_ || state_.safe_area_bottom_dp >= kImeLatchMinDp;
  return scene;
}

bool ShellHost::ResolveAiDotLook() {
  // The dot is drawn with the artwork of the pref's look; "auto" is the day's (LookForDate), asked again on every
  // call so a day that turned over while the app was open changes it.
  const char parts = PartsFor(ResolveLookToday(ai_dot_look_pref_));
  const ui::String next(1, parts);
  if (state_.ai_dot_look == next) {
    return false;
  }
  state_.ai_dot_look = next;
  return true;
}

void ShellHost::SetAiDot(const bool enabled, const std::string& look, const std::string& size) {
  const std::string next_pref = IsLookPref(look) ? look : "auto";
  const ui::String next_size = size == "s" || size == "l" ? size.c_str() : "m";
  home_mascot_.SetLookPref(next_pref);
  const bool pref_changed = next_pref != ai_dot_look_pref_;
  ai_dot_look_pref_ = next_pref;
  const bool look_changed = ResolveAiDotLook();
  if (state_.ai_dot_enabled == enabled && !pref_changed && !look_changed && state_.ai_dot_size == next_size) {
    return;
  }
  state_.ai_dot_enabled = enabled;
  state_.ai_dot_size = next_size;
  DirtyAiDot();
  Backend::RequestForceFrame();
}

void ShellHost::SetHomeAnimatedLogo(const bool animated) {
  if (home_mascot_.Animated() == animated) {
    return;
  }
  home_mascot_.SetAnimated(animated);
  Backend::RequestForceFrame();
}

void ShellHost::SetAiDotPlace(const bool left, const int y_permille, const bool tucked) {
  state_.ai_dot_left = left;
  state_.ai_dot_tucked = tucked;
  state_.ai_dot_y_permille = std::clamp(y_permille, 0, 1000);
}

void ShellHost::SetOnAiDotTap(std::function<void()> callback) {
  on_ai_dot_tap_ = std::move(callback);
}

void ShellHost::SetOnAiDotMoved(std::function<void(bool left, int y_permille, bool tucked)> callback) {
  on_ai_dot_moved_ = std::move(callback);
}

void ShellHost::SetSecretLegible(std::function<bool()> showing) {
  secret_legible_ = std::move(showing);
}

void ShellHost::SetSecretPage(std::function<bool()> showing) {
  secret_page_ = std::move(showing);
}

void ShellHost::DirtyCallChrome() {
  DataModelHost::Instance().Dirty("window", "call_ring_active");
  DataModelHost::Instance().Dirty("window", "call_ring_pulse");
  DataModelHost::Instance().Dirty("window", "call_ring_awaiting_invite");
  DataModelHost::Instance().Dirty("window", "call_ring_conflict");
  DataModelHost::Instance().Dirty("window", "call_ring_caller");
  DataModelHost::Instance().Dirty("window", "call_ring_media");
  DataModelHost::Instance().Dirty("window", "call_ring_eyebrow");
  DataModelHost::Instance().Dirty("window", "call_ring_conflict_hint");
  DataModelHost::Instance().Dirty("window", "call_ring_accept_label");
  DataModelHost::Instance().Dirty("window", "call_ring_voice_answer_label");
  DataModelHost::Instance().Dirty("window", "call_ring_video_allowed");
  DataModelHost::Instance().Dirty("window", "call_ring_decline_label");
  DataModelHost::Instance().Dirty("window", "call_ring_show_pricing");
  DataModelHost::Instance().Dirty("window", "call_ring_pricing_label");
  DataModelHost::Instance().Dirty("window", "call_ring_accept_charge_label");
  DataModelHost::Instance().Dirty("window", "call_ring_accept_charge_enabled");
  DataModelHost::Instance().Dirty("window", "call_ring_accept_charge_hint");
  DataModelHost::Instance().Dirty("window", "call_ring_accept_short");
  DataModelHost::Instance().Dirty("window", "call_ring_voice_short");
  DataModelHost::Instance().Dirty("window", "call_ring_guest_hint");
  DataModelHost::Instance().Dirty("window", "call_ring_locked");
  DataModelHost::Instance().Dirty("window", "call_in_progress_active");
  DataModelHost::Instance().Dirty("window", "call_in_progress_title");
  DataModelHost::Instance().Dirty("window", "call_in_progress_subtitle");
  DataModelHost::Instance().Dirty("window", "call_in_progress_subtitle_warning");
  DataModelHost::Instance().Dirty("window", "call_in_progress_on_hold");
  DataModelHost::Instance().Dirty("window", "call_in_progress_status_hint");
  for (const char* name : kCallLevelVariables) { // the same list LevelsOnly dirties
    DataModelHost::Instance().Dirty("window", name);
  }
  DataModelHost::Instance().Dirty("window", "call_in_progress_muted");
  DataModelHost::Instance().Dirty("window", "call_in_progress_camera_on");
  DataModelHost::Instance().Dirty("window", "call_in_progress_camera_resuming");
  DataModelHost::Instance().Dirty("window", "call_in_progress_video_paused");
  DataModelHost::Instance().Dirty("window", "call_in_progress_camera_front");
  DataModelHost::Instance().Dirty("window", "call_in_progress_speaker_on");
  DataModelHost::Instance().Dirty("window", "call_in_progress_stage_visible");
  DataModelHost::Instance().Dirty("window", "call_in_progress_remote_video");
  DataModelHost::Instance().Dirty("window", "call_in_progress_local_preview");
  DataModelHost::Instance().Dirty("window", "call_in_progress_elapsed");
  DataModelHost::Instance().Dirty("window", "call_in_progress_peer_label");
  DataModelHost::Instance().Dirty("window", "call_in_progress_remote_placeholder");
  DataModelHost::Instance().Dirty("window", "call_in_progress_show_roster");
  DataModelHost::Instance().Dirty("window", "call_in_progress_show_invite");
  DataModelHost::Instance().Dirty("window", "call_in_progress_show_retry");
  DataModelHost::Instance().Dirty("window", "call_in_progress_calling");
  DataModelHost::Instance().Dirty("window", "call_in_progress_show_speaker");
  DataModelHost::Instance().Dirty("window", "call_in_progress_show_camera");
  DataModelHost::Instance().Dirty("window", "call_in_progress_show_flip");
  DataModelHost::Instance().Dirty("window", "call_in_progress_participant_count");
  DataModelHost::Instance().Dirty("window", "call_in_progress_grid_cols");
  DataModelHost::Instance().Dirty("window", "call_in_progress_has_video");
  DataModelHost::Instance().Dirty("window", "call_in_progress_grid_rows_fit");
  DataModelHost::Instance().Dirty("window", "call_in_progress_roster");
  DataModelHost::Instance().Dirty("window", "call_in_progress_spotlight_rows");
  DataModelHost::Instance().Dirty("window", "call_in_progress_strip_rows");
  DataModelHost::Instance().Dirty("window", "call_in_progress_quality_bars");
  DataModelHost::Instance().Dirty("window", "call_in_progress_quality_ok");
  DataModelHost::Instance().Dirty("window", "call_in_progress_quality_warn");
  DataModelHost::Instance().Dirty("window", "call_in_progress_quality_error");
  DataModelHost::Instance().Dirty("window", "call_in_progress_quality_label");
  DataModelHost::Instance().Dirty("window", "call_in_progress_quality_hint");
  DataModelHost::Instance().Dirty("window", "call_in_progress_show_debug_subtitle");
  DataModelHost::Instance().Dirty("window", "call_in_progress_debug_subtitle");
  DataModelHost::Instance().Dirty("window", "call_in_progress_minimized_side");
  DataModelHost::Instance().Dirty("window", "call_in_progress_minimized_y_permille");
  DataModelHost::Instance().Dirty("window", "call_in_progress_minimized_tucked");
  for (const char* name : {"call_ring_phone_title",
                           "call_ring_phone_subtitle",
                           "call_ring_caller_unknown",
                           "call_ring_group",
                           "call_ring_has_avatar",
                           "call_ring_avatar_src",
                           "call_ring_avatar_letter",
                           "call_ring_avatar_tone",
                           "call_ring_step1",
                           "call_ring_step2",
                           "call_ring_step3",
                           "call_ring_step2_current",
                           "call_ring_step3_done",
                           "call_ring_show_steps",
                           "call_ring_self_has_avatar",
                           "call_ring_self_avatar_src",
                           "call_ring_self_avatar_letter",
                           "call_ring_self_avatar_tone",
                           "call_in_progress_phone_title",
                           "call_in_progress_failed_text",
                           "call_in_progress_story_stage",
                           "call_in_progress_story_offset",
                           "call_in_progress_story_clip",
                           "call_in_progress_story_step1",
                           "call_in_progress_story_step2",
                           "call_in_progress_story_step3",
                           "call_in_progress_story_step4",
                           "call_in_progress_story_step5",
                           "call_in_progress_result_text",
                           "call_in_progress_result_fading",
                           "call_in_progress_signal_shown",
                           "call_in_progress_signal_bars",
                           "call_in_progress_signal_tone",
                           "call_in_progress_signal_word",
                           "call_in_progress_notice_text",
                           "call_in_progress_notice_fading",
                           "call_in_progress_reconnect_text",
                           "call_in_progress_reconnect_ok",
                           "call_in_progress_reconnect_fading",
                           "call_in_progress_reconnect_dim",
                           "call_in_progress_subtitle_warning",
                           "call_in_progress_card_status",
                           "call_in_progress_card_note",
                           "call_in_progress_card_dim",
                           "call_in_progress_card_step1",
                           "call_in_progress_card_step2",
                           "call_in_progress_card_step3",
                           "call_in_progress_card_step_current"}) {
    DataModelHost::Instance().Dirty("window", name);
  }
}

int ShellHost::CallPageHeightDp() const {
  if (!context_) {
    return 0;
  }
  const float ratio = context_->GetDensityIndependentPixelRatio();
  const float window_dp = static_cast<float>(context_->GetDimensions().y) / (ratio > 0.f ? ratio : 1.f);
  // The page's own padding: ApplySafeAreaLayout gives it the status bar on top and the bottom inset below.
  return std::max(0, static_cast<int>(std::lround(window_dp)) - std::max(0, state_.safe_area_top_dp) -
                         std::max(0, state_.safe_area_bottom_dp));
}

void ShellHost::ApplyCallChromeSnapshot(const CallChromeSnapshot& snapshot, CallChromeUpdate update) {
  // The parts that changed, read before the copy: LevelsOnly / PartsOnly dirty exactly these (B146).
  const std::vector<const char*> changed =
      update == CallChromeUpdate::LevelsOnly || update == CallChromeUpdate::PartsOnly
          ? CallChromeChangedVariables(state_.call_in_progress, snapshot.in_progress)
          : std::vector<const char*>{};
  const bool awaiting_changed = state_.call_ring.awaiting_invite != snapshot.ring.awaiting_invite;
  const bool ring_was_active = state_.call_ring.active;
  const ui::String ring_was_call = state_.call_ring.call_id;
  const bool had_video = state_.call_in_progress.has_video;
  state_.call_ring = snapshot.ring;
  state_.call_in_progress = snapshot.in_progress;
  RefreshCallIndicators();
  // Bound (the wide card's Show video key and status icon): dirtied whenever it changes, whatever the update is
  // (review F4: the camera, the remote video and the roster's flags only dirty their own values).
  state_.call_in_progress.has_video = CallHasVideo(state_.call_in_progress);
  if (state_.call_in_progress.has_video != had_video) {
    DataModelHost::Instance().Dirty("window", "call_in_progress_has_video");
  }
  {
    // What the call picture's keys must stay up for: a ring, the line coming back, our video held back, a hint to act on.
    const CallInProgressState& call = state_.call_in_progress;
    picture_keys_.SetAttention(state_.call_ring.active || call.video_paused || call.card_dim ||
                               (!call.reconnect_text.empty() && !call.reconnect_ok) || !call.status_hint.empty());
  }
  {
    // The group's tile grid follows the number of others (the roster has us too).
    const auto& roster = state_.call_in_progress.roster;
    const CallGridShape shape = CallGridShapeFor(static_cast<int>(std::count_if(
        roster.begin(), roster.end(), [](const CallRosterParticipantState& row) { return !row.is_local; })));
    state_.call_in_progress.grid_cols = shape.cols;
    state_.call_in_progress.grid_rows_fit = shape.rows_fit;
  }
  // The picture's size is the call's: a new call (or none) starts again at two thirds (DEV/PLAN-desktop-call-ui.md C-2).
  const std::string call_id = state_.call_in_progress.active ? state_.call_in_progress.call_id.c_str() : "";
  if (call_id != call_picture_call_id_) {
    call_picture_call_id_ = call_id;
    state_.call_picture = CallPicture::TwoThirds;
    state_.call_strip_hidden = false; // the call's chat strip shows by default, for each call
  }
  if (state_.layout_mode != LayoutMode::Compact) {
    if (!state_.call_ring.active) {
      ring_guard_on_ = false;
      state_.call_ring_locked = false;
    } else if (!ring_was_active || (!ring_was_call.empty() && !state_.call_ring.call_id.empty() &&
                                    ring_was_call != state_.call_ring.call_id)) {
      // A ring's card shows for the first time: no click counts for a moment, and a picture preview (above the ring's
      // layer) is closed so the card can be seen.
      StartRingTapGuard();
      if (PhotoViewerOpen()) {
        MountOverlayBody(kPhotoPreviewMountId, {});
      }
    }
  }
  // The call page is no longer full screen (ended, hung up, cleared, shrunk to its chip): the pages under it show at
  // once, without waiting for the remount below. Hiding waits for the remount (ApplySafeAreaLayout), so the page is
  // mounted before what it covers goes.
  if (ShellBaseHide::Hidden() && !ShellBaseHide::ShouldHide(state_) && context_ && context_->GetNumDocuments() > 0) {
    ShellBaseHide::Apply(context_, context_->GetDocument(0), false);
  }
  ReconcileStartupCover(); // an active ring takes the logo cover away
  if (awaiting_changed && state_.pin_gate.active) {
    RemountPinGateChrome(); // its layer class (clear scrim, card on the bottom edge) follows the awaiting page
  }
  // A ring or the call screen covers the page: the drawer does not wait under it (the minimised call chip leaves it).
  if (snapshot.ring.active || (snapshot.in_progress.active && snapshot.in_progress.mode != CallChromeMode::Minimized)) {
    CloseAiDrawer();
  }
  // Wide layout: the card becoming the picture or back (a camera came on in a group, the call ended) changes the slot's
  // markup, whatever else the update is.
  // The card's own markup also depends on whether the open chat is the call's (its Show video key): that is part of it.
  if (update != CallChromeUpdate::Remount && state_.layout_mode != LayoutMode::Compact &&
      (CallSlotContentNow() != live_slot_content_ || InCallChat() != live_slot_in_call_chat_)) {
    update = CallChromeUpdate::Remount;
  }
  // Layer appear/disappear: mount into #shell-call-*-mount only (never full SyncLayout —
  // that remounts chat panes and broke Samsung Accept hit-testing).
  if (update == CallChromeUpdate::Remount) {
    RemountCallChrome();
  } else if (update == CallChromeUpdate::DirtyOnly) {
    DirtyCallChrome();
  } else if (update == CallChromeUpdate::LevelsOnly || update == CallChromeUpdate::PartsOnly) {
    // Meters, clock, signal, result line, pill: dirtying the whole call group here re-laid the call screen every
    // frame (B146); each changed variable goes alone.
    for (const char* name : changed) {
      DataModelHost::Instance().Dirty("window", name);
    }
  }
  // Force Present so ring/accept chrome is not held behind idle wait (THREADING.md UI delivery).
  UiCostCounters::Instance().AddChromeForceFrame(update);
  Backend::RequestForceFrame();
}

void ShellHost::ApplyPinGateState(const PinGateState& state) {
  state_.pin_gate = state;
  if (state.link_paste_mode && state_.desktop_computer) {
    // A desktop computer's link page is sized from the window's height and width (QrDisplay.h LinkComputerLayoutFor).
    const LinkComputerLayout layout = LinkComputerLayoutFor(context_);
    state_.link_two_columns = layout.two_columns;
    state_.pin_gate.link_qr_side = (std::to_string(layout.side_dp) + "dp").c_str();
  } else if (state.link_paste_mode) {
    state_.pin_gate.link_qr_side = LinkQrDisplayFor(state_.layout_mode == LayoutMode::Compact, context_).css.c_str();
  }
  ReconcileStartupCover();
}

// A window resized under the link page: the code's side follows the new height and width, and a window that crossed
// the two-column width gets the other markup. (The page is mounted once; nothing else would redo it.)
void ShellHost::ResizeComputerLinkPage(ui::Context* context) {
  if (!state_.desktop_computer || !state_.pin_gate.active || !state_.pin_gate.link_paste_mode ||
      state_.pin_gate.phrase_flow) {
    return;
  }
  const LinkComputerLayout layout = LinkComputerLayoutFor(context);
  const ui::String side = (std::to_string(layout.side_dp) + "dp").c_str();
  const bool columns_changed = layout.two_columns != state_.link_two_columns;
  if (!columns_changed && side == state_.pin_gate.link_qr_side) {
    return;
  }
  state_.link_two_columns = layout.two_columns;
  state_.pin_gate.link_qr_side = side;
  if (columns_changed) {
    RemountPinGateChrome();
  } else {
    DataModelHost::Instance().Dirty("window", "pin_gate_link_qr_side");
  }
}

void ShellHost::ReconcileStartupCover() {
  // Cold-start only: once arm is settled and unlock is idle, never re-show (mid-session
  // EnsureUnlocked / messaging prepare must not flash the logo).
  if (!startup_cover_armed_ && !state_.unlock_in_progress) {
    startup_cover_enabled_ = false;
  }
  // PIN / identity chooser must be reachable; logo cover only masks silent prepare. A ring page (the tapped call
  // alert's placeholder included) is what the person came for: no logo over it.
  const bool startup_shown = StartupLogoWanted();
  // A notification tap's chat not open yet: the same cover stands in for the page left behind.
  const bool show = startup_shown || tap_cover_.Visible(TapCoverScreenNow(startup_shown));
  if (state_.startup_cover_visible == show) {
    return;
  }
  state_.startup_cover_visible = show;
  DataModelHost::Instance().Dirty("window", "startup_cover_visible");
  Backend::RequestForceFrame();
}

void ShellHost::SettleStartupCoverArm() {
  startup_cover_armed_ = false;
  ReconcileStartupCover();
}

bool ShellHost::StartupLogoWanted() const {
  // PIN / identity chooser must be reachable; logo cover only masks silent prepare. A ring page (the tapped call
  // alert's placeholder included) is what the person came for: no logo over it.
  return startup_cover_enabled_ && !state_.pin_gate.active && !state_.call_ring.active &&
         (startup_cover_armed_ || state_.unlock_in_progress);
}

TapCoverScreen ShellHost::TapCoverScreenNow(const bool startup_shown) const {
  TapCoverScreen screen;
  screen.foreground = tap_cover_foreground_ ? tap_cover_foreground_() : AppLifecycle::IsForeground();
  screen.held_elsewhere = startup_shown || state_.pin_gate.active;
  screen.call = state_.call_ring.active || state_.call_in_progress.active;
  return screen;
}

void ShellHost::TickTapCover(const NotificationTapCover::Clock::time_point now) {
  if (!tap_cover_.Armed()) {
    return;
  }
  switch (tap_cover_.Evaluate(TapCoverScreenNow(StartupLogoWanted()), now)) {
    case NotificationTapCover::Step::Expired:
      // Today's behaviour from here: the page left behind, the chat once its message syncs.
      tap_cover_release_after_sync_ = false;
      DiagLine("notification.tap").Add("what", "cover_timeout").Emit();
      break;
    case NotificationTapCover::Step::Released:
      tap_cover_release_after_sync_ = false;
      DiagLine("notification.tap").Add("what", "cover_call").Emit();
      break;
    case NotificationTapCover::Step::Shown:
    case NotificationTapCover::Step::Hidden:
      break;
  }
  ReconcileStartupCover();
}

void ShellHost::ArmTapCover() {
  tap_cover_.Arm();
  tap_cover_release_after_sync_ = false;
  DiagLine("notification.tap").Add("what", "cover_armed").Emit();
  ReconcileStartupCover();
}

void ShellHost::ReleaseTapCover() {
  if (!tap_cover_.Armed()) {
    return;
  }
  if (sync_pending_) {
    tap_cover_release_after_sync_ = true; // the chat's layout is built first: no frame of the page under it
    return;
  }
  FinishTapCoverRelease();
}

void ShellHost::FinishTapCoverRelease() {
  tap_cover_release_after_sync_ = false;
  if (tap_cover_.Release()) {
    DiagLine("notification.tap").Add("what", "cover_released").Emit();
  }
  ReconcileStartupCover();
}

void ShellHost::ClearForTappedChat() {
  // Only while the tap's cover holds: nothing has been shown since the tap. Later (the hold ran out, the person is
  // using the app) the chat opens as it always did, over nothing closed.
  if (state_.layout_mode != LayoutMode::Compact || !tap_cover_.Armed()) {
    return;
  }
  // Never torn down around: a live or ringing call's screen, the PIN gate (the chat opens after it), and a system modal
  // in flight (a share sheet, the Files export, the photo picker: the OS owns it). Today's behaviour from there.
  const bool os_modal_up = tap_cover_os_modal_ ? tap_cover_os_modal_() : PlatformSystemModalUp(Backend::GetWindow());
  if (state_.call_ring.active || state_.call_in_progress.active || state_.pin_gate.active || os_modal_up) {
    return;
  }
  std::vector<int> layers;
  for (auto it = state_.overlay_stack.rbegin(); it != state_.overlay_stack.rend(); ++it) {
    layers.push_back(it->id);
  }
  for (const int id : layers) {
    if (HasLayer(id)) { // an owner's close may have taken another with it
      CloseLayer(id);
    }
  }
  if (ShellLayout::IsHiddenTabOnCompact(state_.nav_tab)) {
    // A chat left open under Settings / Contacts is not shown again on the way: the tapped one replaces it.
    CloseCompactChat();
    SelectNavTab(NavTab::Sessions);
  } else {
    ClearTabContext(/*keep_compact_chat=*/true); // pushed pages and the drawer; the chat page is reused
  }
  RequestSyncLayout(false, "tapped_chat");
}

void ShellHost::RequestRemountNavRail() {
  AppRuntime::PostUI([this]() {
    ShellHost& host = *this;
    // Compact chat overlay omits the rail from the DOM.
    if (host.state_.layout_mode == LayoutMode::Compact && host.state_.compact_chat_open) {
      return;
    }
    host.MountNavRail();
    host.DirtyNavChrome();
  });
}

void ShellHost::SetActivityVisible(bool visible) {
  SetActivity(visible);
}

void ShellHost::SetActivity(bool visible, const ui::String& /*message*/) {
  // The busy strip only; the status bar no longer repeats the AI's activity text (it shows above the composer).
  state_.activity_visible = visible;
  statusbar_.Dirty();
}

void ShellHost::SetOnBeforeTransientMount(std::function<void(const std::string& key)> callback) {
  on_before_transient_mount_ = std::move(callback);
}

void ShellHost::SetOnTransientMounted(std::function<void(const std::string& key)> callback) {
  on_transient_mounted_ = std::move(callback);
}

void ShellHost::SetOnTransientPopped(std::function<void(const std::string& key)> callback) {
  on_transient_popped_ = std::move(callback);
}

void ShellHost::SetOnCompactChatShownAgain(std::function<void()> callback) {
  on_compact_chat_shown_again_ = std::move(callback);
}

void ShellHost::SetOnNavTabChanged(std::function<void(NavTab tab)> callback) {
  on_nav_tab_changed_ = std::move(callback);
}

void ShellHost::SaveFocus() {
  saved_focus_id_.clear();
  if (!context_) {
    return;
  }
  if (ui::Element* focus = context_->GetFocusElement()) {
    saved_focus_id_ = focus->GetId();
  }
}

void ShellHost::RestoreFocus() {
  if (!context_ || saved_focus_id_.empty() || context_->GetNumDocuments() == 0) {
    saved_focus_id_.clear();
    return;
  }
  ui::ElementDocument* doc = context_->GetDocument(0);
  if (ui::Element* element = doc->GetElementById(saved_focus_id_)) {
    if (!ShellBaseHide::InHiddenLayer(doc, element)) { // not under a full-screen call page: no keyboard over the call
      element->Focus();
    }
  }
  saved_focus_id_.clear();
}

void ShellHost::RequestSyncLayout(bool restore_focus_after, const char* reason, const std::source_location where) {
  std::string who = reason && reason[0] ? std::string(reason) : std::string();
  if (who.empty()) {
    // The call site, file name only (the full path is the build machine's).
    const std::string_view file = where.file_name();
    const size_t slash = file.find_last_of("/\\");
    who = std::string(slash == std::string_view::npos ? file : file.substr(slash + 1)) + ":" +
          std::to_string(where.line());
  }
  log().debug << "RequestSyncLayout reason=" << who << " pending=" << (sync_pending_ ? 1 : 0)
              << " restore_focus=" << (restore_focus_after ? 1 : 0);
  if (pending_sync_requests_++ == 0) {
    pending_sync_reason_ = who;
  }
  if (restore_focus_after) {
    restore_focus_after_sync_ = true;
  }
  if (sync_pending_) {
    // Flush already queued — still poke the event loop (X11 WaitEventTimeout could ignore
    // timeout; Sessions-tab click was previously the only unblock).
    Backend::RequestForceFrame();
    return;
  }
  sync_pending_ = true;
  // Always defer: SyncLayout remounts the shell DOM. Flushing synchronously from a click
  // handler (e.g. compact_chat_back) destroys the target element mid-dispatch and crashes.
  AppRuntime::PostUI([this]() { FlushPendingSyncLayout(); });
  Backend::RequestForceFrame();
}

void ShellHost::FlushPendingSyncLayout() {
  if (!sync_pending_) {
    return;
  }
  sync_pending_ = false;
  running_sync_reason_ = std::exchange(pending_sync_reason_, std::string());
  running_sync_requests_ = std::exchange(pending_sync_requests_, 0);
  try {
    SyncLayout();
  } catch (const std::exception& e) {
    log().error << "SyncLayout failed: " << e.what();
  } catch (...) {
    log().error << "SyncLayout failed with unknown exception";
  }
  if (tap_cover_release_after_sync_) {
    FinishTapCoverRelease(); // the tapped chat's layout is built: same frame
  }
  if (restore_focus_after_sync_) {
    restore_focus_after_sync_ = false;
    RestoreFocus();
  }
}

void ShellHost::ApplyLayoutModeFromContext(ui::Context* context) {
  if (!context) {
    return;
  }
  const float dp_ratio = context->GetDensityIndependentPixelRatio();
  const float width_dp = static_cast<float>(context->GetDimensions().x) / dp_ratio;
  state_.shell_width_dp = width_dp;
  state_.layout_mode = ShellLayout::ForDevice(width_dp, IsIpadDevice(), config_.compact_breakpoint_dp);
  ShellLayout::SyncLayoutModeString(state_);
  ContextMenuHost::Instance().SetCompactLayout(state_.layout_mode == LayoutMode::Compact);
}

void ShellHost::SetOnLayoutModeChanged(std::function<void(LayoutMode mode)> callback) {
  on_layout_mode_changed_ = std::move(callback);
}

void ShellHost::SetOnCallRowsChanged(std::function<void()> callback) {
  on_call_rows_changed_ = std::move(callback);
}

void ShellHost::SetOnCallClockChanged(std::function<void()> callback) {
  on_call_clock_changed_ = std::move(callback);
}

void ShellHost::RefreshCallIndicators() {
  const bool wide = state_.layout_mode != LayoutMode::Compact;
  const CallRingState& ring = state_.call_ring;
  const CallInProgressState& call = state_.call_in_progress;
  const bool dot = wide && (ring.active || call.active) && state_.nav_tab != NavTab::Sessions;
  if (state_.nav_badges.sessions_call != dot) {
    state_.nav_badges.sessions_call = dot;
    DataModelHost::Instance().Dirty("window", "nav_sessions_call");
  }
  // Which rows are marked: walked again only when that changes (review F6(e)); the phone's list has no marks, so its
  // key never changes after the layout's own.
  const std::string key = !wide ? std::string("n")
                                : std::string("w") + (ring.active ? "r" : "-") + (ring.video_allowed ? "v" : "-") +
                                      "|" + (ring.active ? ring.thread_id.c_str() : "") + "|" +
                                      (call.active ? call.thread_id.c_str() : "");
  const bool rows_changed = key != call_rows_key_;
  if (rows_changed) {
    call_rows_key_ = key;
    if (on_call_rows_changed_) {
      on_call_rows_changed_(); // it writes the call row's text with the clock as it is now
    }
  }
  // The running time: the call row's one text, no walk; the wide layout's call in a chat only.
  const std::string clock = wide && call.active && !call.thread_id.empty() ? call.elapsed.c_str() : "";
  if (clock != call_clock_key_) {
    call_clock_key_ = clock;
    if (!rows_changed && !clock.empty() && on_call_clock_changed_) {
      on_call_clock_changed_();
    }
  }
}

void ShellHost::SetOnViewportResized(std::function<void()> callback) {
  on_viewport_resized_ = std::move(callback);
}

void ShellHost::SetOnSyncLayoutMeasured(std::function<void(int64_t ms)> callback) {
  on_sync_layout_measured_ = std::move(callback);
}

void ShellHost::SetOnLayoutSynced(std::function<void()> callback) {
  on_layout_synced_ = std::move(callback);
}

void ShellHost::SetOnSessionSwipeAction(SessionSwipeGesture::ActionCallback callback) {
  on_session_swipe_action_ = std::move(callback);
}

void ShellHost::SetOnNewChatSwipeAction(SessionSwipeGesture::NamedActionCallback callback) {
  on_new_chat_swipe_action_ = std::move(callback);
}

void ShellHost::SetSafeAreaInsetsFromPrefs(int top_dp, int bottom_dp) {
  safe_area_top_from_prefs_dp_ = std::max(0, top_dp);
  safe_area_bottom_from_prefs_dp_ = std::max(0, bottom_dp);
  state_.safe_area_top_dp = std::max(state_.safe_area_top_dp, safe_area_top_from_prefs_dp_);
  state_.safe_area_bottom_dp = std::max(state_.safe_area_bottom_dp, safe_area_bottom_from_prefs_dp_);
  ApplySafeAreaLayout();
}

ShellHost::SafeAreaFromSdl ShellHost::ReadSafeAreaFromSdl() {
  SafeAreaFromSdl insets{};
#if UI_SDL_VERSION_MAJOR >= 3
  // SDL_GetWindowSafeArea is in window coordinates (points on iOS, pixels on Android).
  // RmlUi "dp" values are multiplied by display scale into framebuffer pixels — convert
  // so both platforms clear the same physical inset.
  SDL_Window* window = Backend::GetWindow();
  if (!window) {
    return insets;
  }
  SDL_Rect safe{};
  if (!SDL_GetWindowSafeArea(window, &safe)) {
    return insets;
  }
  int win_w = 0;
  int win_h = 0;
  if (!SDL_GetWindowSize(window, &win_w, &win_h) || win_h <= 0) {
    return insets;
  }
  const float density = SDL_GetWindowPixelDensity(window);
  const float display_scale = SDL_GetWindowDisplayScale(window);
  // context_px = window_units * density; dp = context_px / display_scale
  const float window_to_dp = (display_scale > 0.f) ? ((density > 0.f ? density : 1.f) / display_scale) : 1.f;
  // iPadOS 26+ in a window: the window controls sit in the top-left corner, outside SDL's safe area.
  const int top_win = std::max({0, safe.y, WindowControlsTopInset(window)});
  // iOS leaves the on-screen keyboard out of the safe area; it is reported separately (0 elsewhere).
  const int safe_bottom_win = std::max(0, win_h - (safe.y + safe.h));
  insets.window_w = win_w;
  insets.window_h = win_h;
  insets.keyboard_win = std::max(0, ScreenKeyboardHeight());
  insets.keyboard_top_win = win_h - insets.keyboard_win;
  // iPhone, and the iPad without a measurable input: the input bar is docked on the shell's bottom edge, which without
  // a keyboard is the safe area's bottom; the shell goes up by just what puts that edge on the keyboard's top (no gap).
  // Same numbers as max(safe bottom, keyboard).
  insets.input_bottom_win = win_h - safe_bottom_win;
  if (IsIpadDevice()) {
    MeasureKeyboardInput(insets, density > 0.f ? density : 1.f);
  }
  insets.lift_win = std::string_view(insets.input_source) == "bar"
                        ? std::clamp(insets.bar_lift_win, 0, win_h)
                        : KeyboardLift(win_h, insets.keyboard_top_win, insets.input_bottom_win, 0);
  const int bottom_win = safe_bottom_win + insets.lift_win;
  insets.top_dp = static_cast<int>(static_cast<float>(top_win) * window_to_dp + 0.5f);
  insets.bottom_dp = static_cast<int>(static_cast<float>(bottom_win) * window_to_dp + 0.5f);
  insets.keyboard_dp = static_cast<int>(static_cast<float>(insets.lift_win) * window_to_dp + 0.5f);
#endif
  return insets;
}

void ShellHost::MeasureKeyboardInput(SafeAreaFromSdl& insets, float px_per_win) {
  if (insets.keyboard_win <= 0) {
    keyboard_field_ = nullptr;
    bar_target_ = BarTarget{};
    return;
  }
  ui::Element* focus = context_ ? context_->GetFocusElement() : nullptr;
  ui::ElementDocument* doc = context_ && context_->GetNumDocuments() > 0 ? context_->GetDocument(0) : nullptr;
  if (!focus || focus == doc || focus->GetTagName() == "body") {
    insets.input_source = "shell";
    return;
  }
  auto bottom_win = [px_per_win](ui::Element* element) {
    const float px =
        element->GetAbsoluteOffset(ui::BoxArea::Border).y + element->GetBox().GetSize(ui::BoxArea::Border).y;
    return static_cast<int>(std::lround(px / px_per_win));
  };
  ui::Element* bar = focus;
  while (bar && !bar->IsClassSet("prompt-composer") && !bar->IsClassSet("ask-ai-composer")) {
    bar = bar->GetParentNode();
  }
  bool in_shell_root = false;
  for (ui::Element* e = bar; e; e = e->GetParentNode()) {
    if (e->GetId() == "shell-root") {
      in_shell_root = true;
      break;
    }
  }
  const bool home_keeps_place = state_.layout_mode == LayoutMode::Compact && HomeDockApplies();
  if (bar && in_shell_root && !home_keeps_place && !bottom_chrome_open_) {
    // The chat input bar in #shell-root: the lift is settled on it only when its target moves (the keyboard's top, the
    // bar's height when it grows a line, the bar, the layout, the window); a keystroke that changes none of these
    // leaves the lift alone (SettleBarLift).
    insets.input_source = "bar";
    insets.focus_bottom_win = bottom_win(bar);
    const BarTarget target{bar,
                           insets.keyboard_top_win,
                           static_cast<int>(std::lround(bar->GetBox().GetSize(ui::BoxArea::Border).y / px_per_win)),
                           state_.layout_mode,
                           insets.window_w,
                           insets.window_h};
    const bool target_changed = target.bar != bar_target_.bar || target.keyboard_top != bar_target_.keyboard_top ||
                                std::abs(target.bar_h - bar_target_.bar_h) >= 1 || target.mode != bar_target_.mode ||
                                target.window_w != bar_target_.window_w || target.window_h != bar_target_.window_h;
    bar_target_ = target;
    insets.bar_lift_win = SettleBarLift(bar_settle_, layout_passes_, keyboard_lift_applied_win_,
                                        insets.focus_bottom_win, insets.keyboard_top_win, target_changed);
    insets.input_bottom_win = insets.keyboard_top_win + insets.bar_lift_win; // the unlifted bottom that lift implies
    keyboard_field_ = nullptr;
    return;
  }
  bar_target_ = BarTarget{};
  if (bar) {
    // A bar the lift does not move (the AI Home's, one outside the shell, under the emoji sheet): as before.
    insets.input_source = "shell";
    keyboard_field_ = nullptr;
    return;
  }
  // Another text field (a search box, a setting): decided once per focus, from where it is. Above the keyboard it stays
  // where it is and nothing is lifted; covered, the shell goes up as before.
  insets.focus_bottom_win = bottom_win(focus);
  if (keyboard_field_ != focus) {
    keyboard_field_ = focus;
    keyboard_field_covered_ = insets.focus_bottom_win > insets.keyboard_top_win;
  }
  if (keyboard_field_covered_) {
    insets.input_source = "field_covered";
  } else {
    insets.input_source = "field";
    insets.input_bottom_win = insets.focus_bottom_win;
  }
}

void ShellHost::RefreshSafeAreaInsets(ui::Context* context) {
  (void)context;
  // iOS: SDL resizes its view away from the window on every keyboard change and every caret move (SDL_SetTextInputArea
  // -> updateKeyboard, w/h swapped on iPadOS 27) until the next frame puts it back. Sizes and the pixel density read
  // meanwhile are wrong (11-17 iPad log: the bar measured 528 instead of 393, the lift jumped to 286 on each keystroke):
  // keep the insets of the last good frame.
  if (!UikitViewFillsWindow(Backend::GetWindow())) {
    return;
  }
  const SafeAreaFromSdl sdl = ReadSafeAreaFromSdl();
  const std::string keyboard_events = TakeScreenKeyboardEvents();
  const bool lift_changed = sdl.keyboard_dp != logged_keyboard_dp_ && (sdl.keyboard_dp > 0 || logged_keyboard_dp_ > 0);
  const bool source_changed = std::string_view(sdl.input_source) != logged_input_source_;
  if (lift_changed || source_changed || !keyboard_events.empty()) {
    // iOS: INFO when the lift or what it is measured from changes; the keyboard notifications (iPad) alone at DEBUG.
    std::ostringstream out;
    out << "keyboard lift pt=" << sdl.lift_win << " dp=" << sdl.keyboard_dp
        << " events=" << (keyboard_events.empty() ? "-" : keyboard_events) << " cover_pt=" << sdl.keyboard_win
        << " kb_top_pt=" << sdl.keyboard_top_win << " input=" << sdl.input_source
        << " input_bottom_pt=" << sdl.input_bottom_win << " focus_bottom_pt=" << sdl.focus_bottom_win
        << " applied_pt=" << keyboard_lift_applied_win_ << " settling=" << bar_settle_.settling
        << " step=" << bar_settle_.steps << " sdl_window=" << sdl.window_w << "x" << sdl.window_h
        << " bottom_dp=" << sdl.bottom_dp << " latch=" << (sdl.bottom_dp >= kImeLatchMinDp)
        << " layout=" << ShellLayout::LayoutModeString(state_.layout_mode) << " " << DescribeScreenKeyboard();
    if (lift_changed || source_changed) {
      log().info << out.str();
    } else {
      log().debug << out.str();
    }
  }
  logged_keyboard_dp_ = sdl.keyboard_dp;
  logged_input_source_ = sdl.input_source;
  if (bar_settle_.settling) {
    // The bar's new place is measured on the next frame: ask for it even when idle.
    Backend::RequestForceFrame();
  }
  keyboard_lift_applied_win_ = sdl.lift_win;
  if (sdl.bottom_dp >= kImeLatchMinDp) {
    last_ime_bottom_dp_ = sdl.bottom_dp;
    if (bottom_chrome_open_ && !bottom_chrome_fixed_height_) {
      bottom_chrome_height_dp_ = std::max(bottom_chrome_height_dp_, last_ime_bottom_dp_);
    }
  }

  if (IsIpadDevice() &&
      safe_area_settle_.Observe(std::chrono::steady_clock::now(), sdl.window_w, sdl.window_h, sdl.top_dp)) {
    // The window controls' inset settles after the first frames and raises no event: read it again on the next frame.
    Backend::RequestForceFrame();
  }
  const int effective_top = std::max(sdl.top_dp, safe_area_top_from_prefs_dp_);
  int effective_bottom = std::max(sdl.bottom_dp, safe_area_bottom_from_prefs_dp_);
  if (bottom_chrome_open_) {
    // Keep the shell lifted at the bottom-chrome height while the OSK is dismissed.
    effective_bottom = std::max(effective_bottom, bottom_chrome_height_dp_);
  }
  if (effective_top == state_.safe_area_top_dp && effective_bottom == state_.safe_area_bottom_dp) {
    if (bottom_chrome_open_) {
      ApplySafeAreaLayout();
    }
    return;
  }
  state_.safe_area_top_dp = effective_top;
  state_.safe_area_bottom_dp = effective_bottom;
  ApplySafeAreaLayout();
}

bool ShellHost::UsesBottomChromePresentation() const {
  return Platform::IsMobile() || state_.layout_mode == LayoutMode::Compact;
}

void ShellHost::SetOnBottomChromeDismissed(std::function<void()> callback) {
  on_bottom_chrome_dismissed_ = std::move(callback);
}

bool ShellHost::SetBottomChrome(const BottomChromeSpec& spec) {
  if (!UsesBottomChromePresentation() || spec.key.empty()) {
    return false;
  }
  if (ui::SystemInterface* system = ui::GetSystemInterface()) {
    system->DeactivateKeyboard();
  }
  bottom_chrome_open_ = true;
  bottom_chrome_key_ = spec.key;
  bottom_chrome_rml_path_ = spec.rml_path.empty() ? ViewCatalog::ResolvePath(spec.key) : spec.rml_path;
  bottom_chrome_fixed_height_ = false;
  bottom_chrome_height_dp_ = std::max(last_ime_bottom_dp_ > 0 ? last_ime_bottom_dp_ : 0, kDefaultEmojiKeyboardPanelDp);
  if (spec.height_share > 0.f && context_) {
    const float ratio = context_->GetDensityIndependentPixelRatio();
    const float window_dp = static_cast<float>(context_->GetDimensions().y) / (ratio > 0.f ? ratio : 1.f);
    bottom_chrome_height_dp_ = static_cast<int>(std::lround(window_dp * spec.height_share));
    bottom_chrome_fixed_height_ = true;
  }
  state_.safe_area_bottom_dp = std::max(state_.safe_area_bottom_dp, bottom_chrome_height_dp_);
  RemountBottomChrome();
  ApplySafeAreaLayout();
  Backend::RequestForceFrame();
  return true;
}

void ShellHost::ClearBottomChrome() {
  if (!bottom_chrome_open_) {
    return;
  }
  bottom_chrome_open_ = false;
  bottom_chrome_height_dp_ = 0;
  bottom_chrome_fixed_height_ = false;
  bottom_chrome_key_.clear();
  bottom_chrome_rml_path_.clear();
  RemountBottomChrome();
  // Re-read SDL insets now that the synthetic panel is gone.
  RefreshSafeAreaInsets(context_);
  Backend::RequestForceFrame();
}

void ShellHost::ApplySafeAreaLayout() {
  if (!context_ || context_->GetNumDocuments() == 0) {
    return;
  }
  const float titlebar_dp = state_.titlebar_visible ? config_.titlebar_height_dp : 0.f;
  // Bottom chrome paints in a sibling of #shell-root. Keep the document
  // full-bleed and lift #shell-root by the panel height so nav stays above it
  // (same visual as OSK document-bottom inset).
  const int layout_bottom = bottom_chrome_open_ ? 0 : state_.safe_area_bottom_dp;
  // Only a keyboard-sized inset: the home-indicator inset is already part of the menus' own margins.
  ContextMenuHost::Instance().SetBottomInsetDp(state_.safe_area_bottom_dp >= kImeLatchMinDp ? state_.safe_area_bottom_dp
                                                                                            : 0);
  // The phone's small sheet reaches the screen bottom like the page sheets: its rows clear the home indicator.
  ContextMenuHost::Instance().SetHomeIndicatorDp(
      state_.safe_area_bottom_dp >= kImeLatchMinDp ? 0 : state_.safe_area_bottom_dp);
  CompactBottomSurface bottom_surface = CompactBottomSurface::None;
  if (state_.layout_mode == LayoutMode::Compact) {
    // A hidden tab's page (Me, Contacts) has no tab bar: like a pushed page it reaches the screen bottom itself.
    // Settings (and the pages pushed from it) keep the tab bar (TODO #200).
    bottom_surface = ShellLayout::SettingsTabBarShown(state_) ? CompactBottomSurface::TabBar
                     : !state_.transient_stack.empty() || ShellLayout::HiddenTabShown(state_)
                         ? CompactBottomSurface::Page
                     : state_.compact_chat_open ? CompactBottomSurface::Composer
                                                : CompactBottomSurface::TabBar;
  }
  CompactChromeLayout layout = ShellLayout::ComputeCompactChromeLayout(
      config_, state_.safe_area_top_dp, layout_bottom, titlebar_dp, bottom_surface, bottom_chrome_open_);
  if (state_.layout_mode == LayoutMode::Expanded) {
    ShellLayout::ExtendExpandedToWindowBottom(layout, layout_bottom);
  }
  ui::ElementDocument* doc = context_->GetDocument(0);
  // The layers under a full-screen phone call page: from the call page now, every time the shell is synced or the call
  // remounted (never toggled on events).
  ShellBaseHide::Apply(context_, doc, ShellBaseHide::ShouldHide(state_));

  auto set_dp = [](ui::Element* element, const char* property, float value_dp) {
    if (!element) {
      return;
    }
    const std::string value = std::to_string(static_cast<int>(value_dp)) + "dp";
    element->SetProperty(property, value.c_str());
  };

  // Body stays full-bleed at the top so the theme background paints under the
  // translucent status bar. Content + chrome are inset via content_top_dp.
  set_dp(doc, "top", layout.shell_top_dp);
  set_dp(doc, "bottom", layout.shell_bottom_dp);
  set_dp(doc->GetElementById("shell-root"), "top", layout.content_top_dp);
  const float statusbar_dp = state_.statusbar_visible ? config_.statusbar_height_dp : 0.f;
  const float bottom_chrome_dp = bottom_chrome_open_ ? static_cast<float>(bottom_chrome_height_dp_) : 0.f;
  // Lift shell-root above the bottom chrome (nav chrome lives inside shell-root) and, with a keyboard up, above the
  // keyboard — the body itself stays full-bleed so its background paints behind the keyboard's rounded corners.
  // The AI Home does not follow the keyboard / emoji sheet (TODO #204): it stays where it is and they just cover its
  // lower part (the chips); see HomeDockLift. Every other page keeps the full lift.
  const bool home_keeps_place = state_.layout_mode == LayoutMode::Compact && HomeDockApplies();
  const float root_bottom_dp =
      statusbar_dp + (home_keeps_place ? 0.f : bottom_chrome_dp + layout.content_bottom_inset_dp);
  set_dp(doc->GetElementById("shell-root"), "bottom", root_bottom_dp);
  set_dp(doc->GetElementById("shell-chrome"), "padding-top", layout.content_top_dp);
  set_dp(doc->GetElementById("shell-statusbar-strip"), "height", layout.content_top_dp);
  // A modal desktop panel is up: the status bar drops under its window-wide scrim (wide.rcss, .shell-body--modal).
  doc->SetClass("shell-body--modal", state_.layout_mode == LayoutMode::Expanded &&
                                         std::any_of(state_.overlay_stack.begin(), state_.overlay_stack.end(),
                                                     [](const OverlayEntry& overlay) { return overlay.modal; }));
  if (ui::Element* strip = doc->GetElementById("shell-statusbar-strip")) {
    // The strip takes the colour of the page under it, so the inset does not end in a line: the Home root's dock, the
    // grouped Me page, New chat's grouped page, Add contact's bar (one rule each, colors.rcss.tmpl). Anything else (the
    // Chats bar with its own material, a chat) keeps the body colour.
    std::string surface;
    if (state_.layout_mode == LayoutMode::Compact && state_.overlay_stack.empty()) {
      if (!state_.transient_stack.empty()) {
        surface = state_.transient_stack.back().spec.key;
      } else if (!state_.compact_chat_open && state_.nav_tab == NavTab::Home) {
        surface = "home";
      } else if (!state_.compact_chat_open && state_.nav_tab == NavTab::Me) {
        surface = "me";
      }
    }
    ui::Element* bottom = doc->GetElementById("shell-home-indicator-strip");
    for (const char* known : {"home", "me", "new_chat", "add_contact"}) {
      strip->SetClass(std::string("shell-statusbar-strip--") + known, surface == known);
      if (bottom) {
        bottom->SetClass(std::string("shell-home-indicator-strip--") + known, surface == known);
      }
    }
    // Under a page with no bottom bar the page ends above the home indicator (padding below): the band covers it.
    set_dp(bottom, "height", bottom_surface == CompactBottomSurface::Page ? layout.bottom_surface_padding_dp : 0.f);
  }
  if (ui::Element* toasts = doc->GetElementById("shell-toast-stack")) {
    if (bottom_surface != CompactBottomSurface::None) {
      // Phone: a centred pill above the tab bar / composer (the chrome fills the body, see components.rcss).
      toasts->RemoveProperty("left"); // the wide layout's offset, left over after a resize across the breakpoint
      toasts->SetProperty("top", "auto");
      set_dp(toasts, "bottom", layout.toast_bottom_dp);
    } else if (state_.layout_mode == LayoutMode::Expanded) {
      // Wide: a centred pill at the bottom of the content area (wide.rcss), over the status bar and the composer.
      // The columns to its left (icon rail, list) move its left edge so it centres on the conversation.
      float left_dp = kWideRailDp;
      if (ShellLayout::SecondaryPaneShown(state_)) {
        ui::Element* list = doc->GetElementById("shell-nav-content-mount");
        const float list_dp = list ? list->GetOffsetWidth() / context_->GetDensityIndependentPixelRatio() : 0.f;
        left_dp += list_dp > 0.f ? list_dp : static_cast<float>(state_.sidebar_width_dp);
      }
      toasts->SetProperty("top", "auto");
      set_dp(toasts, "left", left_dp);
      set_dp(toasts, "bottom", statusbar_dp + kWideToastBottomDp + layout.content_bottom_inset_dp);
    } else {
      // Absolute toast stack is positioned from the chrome top edge (ignores padding).
      toasts->RemoveProperty("left");
      toasts->RemoveProperty("bottom");
      set_dp(toasts, "top", 8.f + layout.content_top_dp);
    }
  }

  if (state_.titlebar_visible) {
    DesktopWindowChrome::SetLayout(config_.titlebar_height_dp, config_.titlebar_controls_width_dp, 5.f,
                                   state_.titlebar_traffic_lights);
  }

  if (ui::Element* panel = doc->GetElementById("shell-emoji-keyboard-panel")) {
    set_dp(panel, "height",
           bottom_chrome_dp > 0.f ? bottom_chrome_dp : static_cast<float>(kDefaultEmojiKeyboardPanelDp));
  }

  if (state_.layout_mode == LayoutMode::Expanded) {
    // The send-preview tray rises from the conversation's own bottom edge, so its layer (the dim and the tray) spans the
    // conversation column only: the frame takes the column's left and right edges. The scrim under it still covers the
    // window, so the rail and the lists stay out of reach while the page is open.
    for (const OverlayEntry& overlay : state_.overlay_stack) {
      if (overlay.modal) {
        // A modal desktop panel covers the whole window: its scrim and the stage that centres the frame reach out of
        // #shell-root (the engine's `fixed` is relative to the nearest positioned ancestor) over the title bar's strip
        // and the status bar. The window buttons of the title bar sit above them (z-index).
        for (const char* part : {"shell-modal-scrim-", "shell-modal-stage-"}) {
          ui::Element* element = doc->GetElementById((part + std::to_string(overlay.id)).c_str());
          set_dp(element, "top", -layout.content_top_dp);
          set_dp(element, "bottom", -root_bottom_dp);
        }
      }
      if (overlay.key != "picture_send") {
        continue;
      }
      ui::Element* frame = doc->GetElementById(("shell-frame-" + std::to_string(overlay.id)).c_str());
      ui::Element* pane = doc->GetElementById("pane-chat");
      ui::Element* layer = frame ? frame->GetParentNode() : nullptr;
      if (!frame || !pane || !layer) {
        continue;
      }
      const float ratio = std::max(context_->GetDensityIndependentPixelRatio(), 0.5f);
      const float layer_left = layer->GetAbsoluteOffset(ui::BoxArea::Border).x;
      const float layer_right = layer_left + layer->GetBox().GetSize(ui::BoxArea::Border).x;
      const float pane_left = pane->GetAbsoluteOffset(ui::BoxArea::Border).x;
      const float pane_right = pane_left + pane->GetBox().GetSize(ui::BoxArea::Border).x;
      set_dp(frame, "left", std::max(0.f, (pane_left - layer_left) / ratio));
      set_dp(frame, "right", std::max(0.f, (layer_right - pane_right) / ratio));
    }
  }
  if (state_.layout_mode != LayoutMode::Compact) {
    return;
  }
  // The bottom surface owns the home-indicator strip (padding keeps its controls above the inset).
  const float strip_dp = layout.bottom_surface_padding_dp;
  // Nav page only needs nav-height padding; shell-root bottom already clears the bottom chrome. Chats scrolls under
  // the tab bar (its scroller pads itself past it), so its page clears the home-indicator strip only; Home's dock sits
  // above the bar. A hidden tab's page (no tab bar) pads by the strip alone, like a pushed page.
  const float scrolls_under_bar_dp = state_.nav_tab == NavTab::Home ? 0.f : config_.compact_nav_height_dp;
  set_dp(doc->GetElementById("shell-nav-page"), "padding-bottom",
         ShellLayout::HiddenTabShown(state_) ? strip_dp
                                             : std::max(0.f, layout.content_padding_bottom_dp - scrolls_under_bar_dp));
  set_dp(doc->GetElementById("shell-bottom-chrome"), "bottom", layout.chrome_bottom_dp);
  set_dp(doc->GetElementById("shell-bottom-chrome"), "padding-bottom",
         bottom_surface == CompactBottomSurface::TabBar ? strip_dp : 0.f);
  // Keyboard up, or an emoji/attachment panel open, over a tab-bar page: hide the nav tab bar so the keyboard / panel
  // covers it (the content's own composer stays above it). Only fires for the TabBar surface, so a chat's composer is
  // untouched.
  if (ui::Element* bottom_chrome = doc->GetElementById("shell-bottom-chrome")) {
    if (layout.tab_bar_hidden) {
      bottom_chrome->SetProperty("display", "none");
    } else {
      bottom_chrome->RemoveProperty("display");
    }
  }
  set_dp(doc->GetElementById("shell-composer-mount"), "padding-bottom",
         bottom_surface == CompactBottomSurface::Composer ? strip_dp : 0.f);
  // A page pushed from Settings ends above the tab bar that stays over it.
  set_dp(doc->GetElementById("shell-transient-layer"), "padding-bottom",
         bottom_surface == CompactBottomSurface::Page ? strip_dp
         : ShellLayout::SettingsTabBarShown(state_)   ? layout.content_padding_bottom_dp
                                                      : 0.f);
  // The AI drawer reaches the screen bottom over the tab bar. Its bottom strip is kAiDrawerStripDp plus the home
  // indicator; the count text sits in the 40dp above the indicator; the list's end spacer is as tall as the strip so
  // the last row scrolls clear of it (the engine leaves a scroller's bottom padding out of its scroll height).
  set_dp(doc->GetElementById("shell-ai-drawer-mount"), "padding-bottom", 0.f);
  set_dp(doc->GetElementById("ai-drawer-list-end"), "height", strip_dp + kAiDrawerStripDp);
  set_dp(doc->GetElementById("ai-drawer-strip"), "height", strip_dp + kAiDrawerStripDp);
  set_dp(doc->GetElementById("ai-drawer-count"), "bottom", strip_dp);
  // Page sheets reach the screen bottom: their content clears the home indicator (not the keyboard: the body
  // already shrinks above it).
  // A sheet shows full height while the keyboard is up, and its own stop again once it is down.
  const bool keyboard_up = !bottom_chrome_open_ && state_.safe_area_bottom_dp >= kImeLatchMinDp;
  for (const OverlayEntry& overlay : state_.overlay_stack) {
    if (overlay.full_screen) {
      // Edge to edge: the layer reaches up under the status bar (#shell-root starts below it; a narrow desktop
      // window's own title bar stays uncovered) and down to the screen bottom; its body keeps the view's controls
      // clear of both.
      const float status_bar_dp = static_cast<float>(std::max(0, state_.safe_area_top_dp));
      const std::string layer_id = "shell-full-screen-" + std::to_string(overlay.id);
      set_dp(doc->GetElementById(layer_id.c_str()), "top", -status_bar_dp);
      const std::string body_id = "overlay-body-" + std::to_string(overlay.id);
      ui::Element* body = doc->GetElementById(body_id.c_str());
      set_dp(body, "padding-top", status_bar_dp);
      if (overlay.key == "picture_send") {
        // The page draws its own bottom safe area, so its colour runs to the screen edge (no strip of the shell's).
        set_dp(body, "padding-bottom", 0.f);
        set_dp(doc->GetElementById("ps-safe-bottom"), "height", strip_dp);
      } else {
        set_dp(body, "padding-bottom", strip_dp);
      }
      continue;
    }
    if (overlay.page_sheet) {
      const std::string sheet_id = "shell-page-sheet-" + std::to_string(overlay.id);
      ui::Element* sheet = doc->GetElementById(sheet_id.c_str());
      if (overlay.key == "ask_ai") {
        // The ask-AI panel's frosted input bar runs down to the sheet's bottom edge; its content clears the home
        // indicator (Kenneth 2026-11-07: one bar, no band under it).
        set_dp(sheet, "padding-bottom", 0.f);
        set_dp(doc->GetElementById("ask-ai-composer"), "padding-bottom", strip_dp);
      } else {
        set_dp(sheet, "padding-bottom", strip_dp);
      }
      if (sheet) {
        const SheetDetent shown = PageSheetModel::Shown(overlay.sheet_detent, keyboard_up);
        const bool half = shown == SheetDetent::Half;
        const bool small = shown == SheetDetent::Small;
        sheet->SetClass("shell-page-sheet--large", shown == SheetDetent::Large);
        sheet->SetClass("shell-page-sheet--half", half);
        sheet->SetClass("shell-page-sheet--small", small);
        if (ui::Element* layer = sheet->GetParentNode()) {
          layer->SetClass("shell-layer-sheet--half", half);
          layer->SetClass("shell-layer-sheet--small", small);
        }
      }
    }
  }
  // The phone call page and ring are edge to edge like the scanner: up under the status bar, down to the screen bottom;
  // their content keeps clear of both.
  for (const char* id : {"call-phone-page", "call-phone-ring"}) {
    if (ui::Element* page = doc->GetElementById(id)) {
      const float status_bar_dp = static_cast<float>(std::max(0, state_.safe_area_top_dp));
      set_dp(page, "top", -status_bar_dp);
      set_dp(page, "padding-top", status_bar_dp);
      set_dp(page, "padding-bottom", strip_dp);
    }
  }
  if (ui::Element* sheet = doc->GetElementById("call-story-sheet")) {
    set_dp(sheet, "padding-bottom", strip_dp);
  }
  // Auxiliary sheet sits above the nav rail.
  set_dp(doc->GetElementById("shell-auxiliary-sheet"), "bottom", layout.sheet_bottom_dp);
  // Chat overlay fills shell-root (already lifted); no extra bottom inset.
  set_dp(doc->GetElementById("shell-chat-overlay"), "bottom", 0.f);
  set_dp(doc->GetElementById("shell-chat-overlay"), "padding-bottom", 0.f);
  SyncHomeDock(doc, home_keeps_place);
  DiagHomeDock(statusbar_dp + (home_keeps_place ? 0.f : bottom_chrome_dp + layout.content_bottom_inset_dp));
}

// True when the keyboard / emoji sheet is up over the AI Home page and the unlifted Home layout was measured for this
// window height (SyncHomeDock, while nothing was up). Without a measurement the page is lifted as before.
namespace {
constexpr ShareWord kDockWhy[] = {"ok",        "no_latch", "not_home", "chat_open",     "drawer",
                                  "transient", "overlay",  "no_cache", "window_changed"};
constexpr ShareWord kDockWhat[] = {"cache", "skip"};
constexpr ShareWord kDockSkipWhy[] = {"ok",        "covered", "not_home",    "chat_open",        "drawer",
                                      "transient", "overlay", "not_minimal", "landing_height_0", "no_card"};
} // namespace

const char* ShellHost::HomeDockWhy() const {
  const bool covered = bottom_chrome_open_ || state_.safe_area_bottom_dp >= kImeLatchMinDp;
  if (!covered || !context_) {
    return "no_latch";
  }
  if (state_.nav_tab != NavTab::Home) {
    return "not_home";
  }
  if (state_.compact_chat_open) {
    return "chat_open";
  }
  if (state_.ai_drawer_open) {
    return "drawer";
  }
  if (!state_.transient_stack.empty()) {
    return "transient";
  }
  if (!state_.overlay_stack.empty()) {
    return "overlay";
  }
  if (home_cache_landing_h_dp_ <= 0.f) {
    return "no_cache";
  }
  const float ratio = context_->GetDensityIndependentPixelRatio();
  const float window_dp = static_cast<float>(context_->GetDimensions().y) / (ratio > 0.f ? ratio : 1.f);
  return std::fabs(window_dp - home_cache_window_dp_) < 0.5f ? "ok" : "window_changed";
}

bool ShellHost::HomeDockApplies() const {
  return std::string_view(HomeDockWhy()) == "ok";
}

// Diagnostics for TODO #204 (home.dock): one line whenever the lift decision on the AI Home changes.
void ShellHost::DiagHomeDock(const float applied_lift_dp) {
  if (state_.layout_mode != LayoutMode::Compact || state_.nav_tab != NavTab::Home || !context_) {
    return;
  }
  const float ratio = context_->GetDensityIndependentPixelRatio();
  const float win_h = static_cast<float>(context_->GetDimensions().y) / (ratio > 0.f ? ratio : 1.f);
  const bool cached = home_cache_landing_h_dp_ > 0.f;
  const bool latch = state_.safe_area_bottom_dp >= kImeLatchMinDp;
  const char* why = HomeDockWhy();
  char key[256];
  std::snprintf(key, sizeof(key), "%d|%d|%s|%d|%d|%d|%d|%d|%d|%d", latch, bottom_chrome_open_, why,
                state_.safe_area_bottom_dp, bottom_chrome_height_dp_, static_cast<int>(std::lround(win_h)),
                cached ? static_cast<int>(std::lround(home_cache_landing_h_dp_)) : -1,
                cached ? static_cast<int>(std::lround(home_cache_card_bottom_dp_)) : -1,
                cached ? static_cast<int>(std::lround(home_cache_window_dp_)) : -1,
                static_cast<int>(std::lround(applied_lift_dp)));
  if (home_dock_last_diag_ == key) {
    return;
  }
  home_dock_last_diag_ = key;
  DiagLine("home.dock")
      .Add("what", "lift")
      .Add("latch", latch)
      .Add("sheet", bottom_chrome_open_)
      .Add("applies", std::string_view(why) == "ok")
      .Pick("why", why, kDockWhy)
      .Add("safe_bottom", state_.safe_area_bottom_dp)
      .Add("sheet_dp", bottom_chrome_height_dp_)
      .Add("win_h", static_cast<int>(std::lround(win_h)))
      .Add("cached_h", cached ? static_cast<int>(std::lround(home_cache_landing_h_dp_)) : -1)
      .Add("cached_card_bottom", cached ? static_cast<int>(std::lround(home_cache_card_bottom_dp_)) : -1)
      .Add("cached_win_h", cached ? static_cast<int>(std::lround(home_cache_window_dp_)) : -1)
      .Add("lift", static_cast<int>(std::lround(applied_lift_dp)))
      .Emit();
}

// Home block under the keyboard / sheet (TODO #204). The measurements come from the layout with nothing up (cached while
// it is the page's layout, never taken while a lift is in effect). Keyboard up: #shell-root is not lifted
// (HomeDockApplies), the landing keeps its cached height (the hidden tab bar's room is not handed to it, so nothing
// re-centres) and the keyboard simply covers the chips. If that would cover the card (card bottom + 8dp > keyboard
// top, short screens) the inner block is moved up by exactly the overlap.
void ShellHost::SyncHomeDock(ui::ElementDocument* doc, const bool dock) {
  if (!doc || !context_ || state_.layout_mode != LayoutMode::Compact) {
    return;
  }
  ui::Element* landing = doc->GetElementById("home-landing");
  if (!landing) {
    return;
  }
  ui::ElementList inners;
  landing->GetElementsByClassName(inners, "home-landing-inner");
  ui::Element* inner = inners.empty() ? nullptr : inners.front();
  const auto clear = [&]() {
    landing->RemoveProperty("height");
    landing->RemoveProperty("flex");
    if (inner) {
      inner->RemoveProperty("top");
      inner->RemoveProperty("position");
    }
  };
  if (dock && inner) {
    const float ratio = context_->GetDensityIndependentPixelRatio();
    const float window_dp = static_cast<float>(context_->GetDimensions().y) / (ratio > 0.f ? ratio : 1.f);
    const float lift = bottom_chrome_open_ ? static_cast<float>(bottom_chrome_height_dp_)
                                           : static_cast<float>(state_.safe_area_bottom_dp);
    const float keyboard_top = window_dp - lift;
    landing->SetProperty("flex", "none");
    landing->SetProperty("height",
                         (std::to_string(static_cast<int>(std::lround(home_cache_landing_h_dp_))) + "dp").c_str());
    constexpr float kGapAboveKeyboardDp = 8.f;
    const float overlap = home_cache_card_bottom_dp_ + kGapAboveKeyboardDp - keyboard_top;
    if (overlap > 0.5f) {
      inner->SetProperty("position", "relative");
      inner->SetProperty("top", (std::to_string(-static_cast<int>(std::lround(overlap))) + "dp").c_str());
    } else {
      inner->RemoveProperty("top");
      inner->RemoveProperty("position");
    }
    return;
  }
  clear();
  const bool covered = bottom_chrome_open_ || state_.safe_area_bottom_dp >= kImeLatchMinDp;
  if (covered || state_.nav_tab != NavTab::Home || state_.compact_chat_open || state_.ai_drawer_open ||
      !state_.transient_stack.empty() || !state_.overlay_stack.empty() ||
      !landing->IsClassSet("home-landing--minimal")) {
    DiagHomeCache("skip",
                  covered                           ? "covered"
                  : state_.nav_tab != NavTab::Home  ? "not_home"
                  : state_.compact_chat_open        ? "chat_open"
                  : state_.ai_drawer_open           ? "drawer"
                  : !state_.transient_stack.empty() ? "transient"
                  : !state_.overlay_stack.empty()   ? "overlay"
                                                    : "not_minimal",
                  0.f, 0.f);
    return; // measure only the plain layout, with the Home page showing
  }
  ui::Element* card = nullptr;
  ui::ElementList cards;
  landing->GetElementsByClassName(cards, "prompt-composer");
  if (!cards.empty()) {
    card = cards.front();
  }
  // Layout sizes and offsets are in pixels; the cache and everything applied from it are dp. The pin and the block's
  // offset were removed above, and GetAbsoluteOffset runs a layout pass first, so the sizes read below are the natural
  // ones — never the pinned height of the previous covered state.
  const float ratio_raw = context_->GetDensityIndependentPixelRatio();
  const float ratio = ratio_raw > 0.f ? ratio_raw : 1.f;
  const float landing_top_px = landing->GetAbsoluteOffset(ui::BoxArea::Border).y;
  (void)landing_top_px;
  const float height = landing->GetBox().GetSize(ui::BoxArea::Border).y / ratio;
  const float window_dp = static_cast<float>(context_->GetDimensions().y) / ratio;
  if (height <= 0.f || !card) {
    DiagHomeCache("skip", height <= 0.f ? "landing_height_0" : "no_card", height, 0.f);
    return;
  }
  if (height > window_dp + 0.5f) {
    home_cache_landing_h_dp_ = 0.f; // can only be a stale or pinned size: no cache is better than a wrong one
    DiagHomeCache("skip", "landing_height_0", height, 0.f);
    return;
  }
  home_cache_window_dp_ = window_dp;
  home_cache_landing_h_dp_ = height;
  home_cache_card_bottom_dp_ =
      (card->GetAbsoluteOffset(ui::BoxArea::Border).y + card->GetBox().GetSize(ui::BoxArea::Border).y) / ratio;
  DiagHomeCache("cache", "ok", height, home_cache_card_bottom_dp_);
}

// home.dock what=cache|skip: a measurement taken (or refused, and why); only when it differs from the last one.
void ShellHost::DiagHomeCache(const char* what, const char* why, const float landing_h, const float card_bottom) {
  char key[128];
  std::snprintf(key, sizeof(key), "%s|%s|%d|%d", what, why, static_cast<int>(std::lround(landing_h)),
                static_cast<int>(std::lround(card_bottom)));
  if (home_dock_last_cache_diag_ == key) {
    return;
  }
  home_dock_last_cache_diag_ = key;
  DiagLine("home.dock")
      .Pick("what", what, kDockWhat)
      .Pick("why", why, kDockSkipWhy)
      .Add("landing_h", static_cast<int>(std::lround(landing_h)))
      .Add("card_bottom", static_cast<int>(std::lround(card_bottom)))
      .Emit();
}

bool ShellHost::ChromeFrostEnabled() const {
  return !state_.reduce_transparency && state_.compact_chrome_frost;
}

void ShellHost::SyncChromeMaterialPrefs(bool reduce_transparency, bool compact_chrome_frost) {
  if (state_.reduce_transparency == reduce_transparency && state_.compact_chrome_frost == compact_chrome_frost) {
    return;
  }
  state_.reduce_transparency = reduce_transparency;
  state_.compact_chrome_frost = compact_chrome_frost;
  RequestSyncLayout();
}

ShellHost::ChromePrefs ShellHost::ProjectChrome(const ProfilePreferences& prefs) {
  return {.theme = prefs.theme,
          .appearance = prefs.appearance,
          .reduce_transparency = prefs.reduce_transparency,
          .compact_chrome_frost = prefs.compact_chrome_frost,
          .ai_dot = prefs.ai_dot_shown,
          .ai_dot_look = prefs.ai_dot_look,
          .ai_dot_size = prefs.ai_dot_size,
          .home_animated_logo = prefs.home_animated_logo};
}

void ShellHost::Apply(const ChromePrefs& prefs) {
  SyncChromeMaterialPrefs(prefs.reduce_transparency, prefs.compact_chrome_frost);
  SetAiDot(prefs.ai_dot, prefs.ai_dot_look, prefs.ai_dot_size);
  SetHomeAnimatedLogo(prefs.home_animated_logo);
}

void ShellHost::OnLayoutModeChanged() {
  statusbar_.RefreshVisibility();
  RefreshCallIndicators();
  if (state_.layout_mode == LayoutMode::Expanded) {
    state_.compact_chat_open = false;
    if (pending_dismiss_ && pending_dismiss_->target == DismissTarget::CompactChatOverlay) {
      pending_dismiss_.reset();
    }
    DetachDismissGestures();
    CloseAiDrawer(); // the desktop has no drawer: its list is in the panes
  }
  if (on_layout_mode_changed_) {
    on_layout_mode_changed_(state_.layout_mode);
  }
}

ShellLayoutRml ShellHost::Rml() const {
  return ShellLayoutRml(state_, bottom_chrome_open_, bottom_chrome_key_);
}

const char* ShellHost::NavContentKey() const {
  return state_.layout_mode == LayoutMode::Expanded ? ShellLayout::ExpandedNavContentKey(state_.nav_tab)
                                                    : ShellLayout::NavContentKey(state_.nav_tab);
}

void ShellHost::MountNavRail() {
  if (!context_ || context_->GetNumDocuments() == 0) {
    return;
  }
  ui::Element* target = context_->GetDocument(0)->GetElementById("shell-nav-rail-mount");
  if (!target) {
    return;
  }
  const std::string body = ViewCatalog::LoadBody("nav_rail");
  if (!body.empty()) {
    RmlMount::MountInner(target, body);
  }
}

void ShellHost::MountNavContent() {
  if (!context_ || context_->GetNumDocuments() == 0) {
    return;
  }
  const char* key = NavContentKey();
  if (!key) {
    return;
  }
  ui::Element* target = context_->GetDocument(0)->GetElementById(("pane-body-" + std::string(key)).c_str());
  if (!target) {
    return;
  }
  const std::string body =
      ViewCatalog::LoadBody(ViewCatalog::KeyForLayout(key, state_.layout_mode == LayoutMode::Expanded));
  if (!body.empty()) {
    RmlMount::MountInner(target, body);
  }
}

void ShellHost::MountComposer() {
  if (!context_ || context_->GetNumDocuments() == 0) {
    return;
  }
  ui::ElementDocument* doc = context_->GetDocument(0);
  const std::string body = ViewCatalog::LoadBody("composer");
  if (body.empty()) {
    return;
  }
  // A pane in the wide layout gets the desktop composer; the Home landing keeps the shared one.
  const std::string wide_body = ViewCatalog::LoadBody(ViewCatalog::KeyForLayout("composer", true));

  // The Home landing mounts the composer inside the home view, centered above the chips (desktop and phone).
  // In the wide layout an AI conversation opened from the AI list is the primary pane; its composer is that pane's.
  const bool wide_ai_chat_open = state_.layout_mode == LayoutMode::Expanded && state_.primary_pane_key == "chat";
  if (state_.nav_tab == NavTab::Home && !state_.compact_chat_open && !wide_ai_chat_open) {
    if (ui::Element* target = doc->GetElementById("home-composer-mount")) {
      RmlMount::MountInner(target, body);
    }
    return;
  }

  const PaneState* composer_pane = nullptr;
  if (state_.layout_mode == LayoutMode::Expanded) {
    if (!state_.primary_pane_key.empty()) {
      composer_pane = FindPane(state_.primary_pane_key.c_str());
    }
  } else {
    composer_pane = FindPane("chat");
  }
  if (!composer_pane || !composer_pane->spec.provides_composer) {
    return;
  }

  if (state_.layout_mode == LayoutMode::Expanded) {
    ui::Element* target = doc->GetElementById(("pane-composer-" + composer_pane->spec.key).c_str());
    if (target) {
      RmlMount::MountInner(target, wide_body);
    }
    return;
  }

  if (!state_.compact_chat_open) {
    return;
  }
  ui::Element* target = doc->GetElementById("shell-composer-mount");
  if (target) {
    RmlMount::MountInner(target, body);
  }
}

void ShellHost::DetachDismissGestures() {
  new_chat_swipe_.Detach(); // the New chat page's own swipe; the Chats list's one is not touched
  swipe_back_gesture_.Detach();
  page_sheet_gesture_.Detach();
  gesture_axis_lock_.Unlock();
}

void ShellHost::AttachSwipeBackGesture() {
  if (!context_ || context_->GetNumDocuments() == 0) {
    return;
  }
  ui::ElementDocument* doc = context_->GetDocument(0);
  ShellSwipeBackGesture::AttachOptions options;
  options.width_dp_fallback = state_.shell_width_dp;
  options.dragging_class = "shell-swipe-dragging";
  options.axis_lock = &gesture_axis_lock_;
  // Chat overlay keeps the 28dp edge strip (horizontal swipes on messages are reserved for reply-quote);
  // the settings detail and transient pages accept a right-swipe from anywhere (vertical drags still scroll).
  options.require_edge = true;
  // Settings is made of button rows: its edge strip starts the swipe even where a row is under the finger.
  options.edge_over_buttons = state_.nav_tab == NavTab::Me;
  const auto slide_out = [this](DismissTarget target) {
    slide_out_started_ = true; // the released swipe's transition is the slide-out
    RequestDismiss(DismissStyle::Animated, target);
    slide_out_started_ = false; // BeginAnimatedDismiss consumed it; an early return must not leave it set
  };

  if (TopPageSheet()) {
    // A page sheet covers everything under it: its swipe-down is the only dismiss gesture.
    if (ui::Element* sheet = PageElementFor(DismissTarget::OverlayLayer)) {
      ShellPageSheetGesture::Options sheet_options;
      const int sheet_layer_id = state_.overlay_stack.back().id;
      sheet_options.shown_detent = [this, sheet_layer_id]() {
        const bool keyboard_up = !bottom_chrome_open_ && state_.safe_area_bottom_dp >= kImeLatchMinDp;
        for (const OverlayEntry& entry : state_.overlay_stack) {
          if (entry.id == sheet_layer_id) {
            return PageSheetModel::Shown(entry.sheet_detent, keyboard_up);
          }
        }
        return SheetDetent::Full;
      };
      sheet_options.on_detent = [this, sheet_layer_id](const SheetDetent detent) {
        SetSheetDetent(sheet_layer_id, detent);
      };
      page_sheet_gesture_.Attach(
          sheet, context_, [slide_out]() { slide_out(DismissTarget::OverlayLayer); }, std::move(sheet_options));
    }
    return;
  }

  if (state_.layout_mode == LayoutMode::Compact && !state_.overlay_stack.empty() &&
      state_.overlay_stack.back().full_screen &&
      (state_.overlay_stack.back().key == "avatar_view" || state_.overlay_stack.back().key == "picture_send")) {
    // The photo viewer (a picture opened large from a profile or a contact page) and the picture preview page (pictures
    // picked to send): an edge swipe closes it (the preview page's close is its Back).
    const std::string viewer_id = "shell-full-screen-" + std::to_string(state_.overlay_stack.back().id);
    if (ui::Element* viewer = doc->GetElementById(viewer_id.c_str())) {
      swipe_back_gesture_.Attach(viewer, context_, std::move(options),
                                 [slide_out]() { slide_out(DismissTarget::OverlayLayer); });
    }
    return;
  }

  if (HasLocalBack("settings_subpage")) {
    // A page pushed over a settings section (Security > Change PIN): it slides, the section stays under it.
    ui::Element* page = doc->GetElementById("settings-subpage-view");
    ui::Element* listen = doc->GetElementById("pane-body-settings");
    if (page && listen) {
      options.chrome_classes = {"settings-detail-header", "settings-back-btn", "shell-back-btn"};
      options.transform_target = page;
      options.content_root = page;
      options.require_edge = false;
      swipe_back_gesture_.Attach(listen, context_, std::move(options),
                                 [slide_out]() { slide_out(DismissTarget::LocalBack); });
      return;
    }
  }

  if (HasLocalBack("settings_detail")) {
    ui::Element* detail = doc->GetElementById("settings-detail-view");
    // Listen on the pane body (full page width) so the 12dp settings-panel padding
    // and true screen-left edge still arm swipe-back; slide only the detail view.
    ui::Element* listen = doc->GetElementById("pane-body-settings");
    if (detail && listen) {
      options.chrome_classes = {"settings-detail-header", "settings-back-btn", "shell-back-btn"};
      options.transform_target = detail;
      options.content_root = detail;
      options.require_edge = false;
      swipe_back_gesture_.Attach(listen, context_, std::move(options),
                                 [slide_out]() { slide_out(DismissTarget::LocalBack); });
      return;
    }
  }

  if (!state_.transient_stack.empty()) {
    if (state_.layout_mode == LayoutMode::Compact && state_.transient_stack.back().spec.key == "new_chat") {
      if (ui::Element* list = doc->GetElementById("new-chat-list")) {
        new_chat_swipe_.AttachNamed(list, context_, [this](const std::string& contact_id, const std::string& action) {
          if (on_new_chat_swipe_action_) {
            on_new_chat_swipe_action_(contact_id, action);
          }
        });
        // An open contact row claims the drags that start on it (they slide it back): the page must not slide too.
        options.ignore_press = [this](ui::Element* target) { return new_chat_swipe_.OpenRowHolds(target); };
      }
    }
    if (ui::Element* layer = doc->GetElementById("shell-transient-layer")) {
      options.chrome_classes = {"shell-transient-chrome", "shell-back-btn"};
      options.axis_lock = nullptr; // no sheet competition on transient
      options.require_edge = false;
      swipe_back_gesture_.Attach(layer, context_, std::move(options),
                                 [slide_out]() { slide_out(DismissTarget::Transient); });
      return;
    }
  }

  if (HiddenTabRootShown() || (kSystemBackLeavesSettingsHome && SettingsHomeRootShown())) {
    // Phone Contacts / Settings home: an edge swipe goes back to the tab it came from, or to the chat thread under
    // Settings; Settings with nothing under it goes to the chat list (rows keep their own swipes).
    if (ui::Element* page = doc->GetElementById("shell-nav-page")) {
      options.chrome_classes = {"shell-circle-btn"};
      swipe_back_gesture_.Attach(page, context_, std::move(options),
                                 [slide_out]() { slide_out(DismissTarget::HiddenTab); });
    }
    return;
  }

  if (state_.layout_mode == LayoutMode::Compact && state_.compact_chat_open) {
    if (ui::Element* overlay = doc->GetElementById("shell-chat-overlay")) {
      options.chrome_classes = {"shell-chat-overlay-chrome", "shell-back-btn"};
      options.axis_lock = nullptr;
      swipe_back_gesture_.Attach(overlay, context_, std::move(options),
                                 [slide_out]() { slide_out(DismissTarget::CompactChatOverlay); });
    }
  }
}

void ShellHost::MountPaneBodies() {
  auto mount_key = [this](const std::string& key) {
    if (!context_ || context_->GetNumDocuments() == 0) {
      return;
    }
    ui::ElementDocument* doc = context_->GetDocument(0);
    ui::Element* target = doc->GetElementById(("pane-body-" + key).c_str());
    if (!target) {
      return;
    }
    const std::string body =
        ViewCatalog::LoadBody(ViewCatalog::KeyForLayout(key, state_.layout_mode == LayoutMode::Expanded));
    if (body.empty()) {
      // Avoid silent blank panes (common when packaged asset reads fail).
      ui::Log::Message(ui::Log::LT_ERROR, "ShellHost: failed to load view body for '%s'", key.c_str());
      return;
    }
    RmlMount::MountInner(target, body);
  };

  DetachDismissGestures();
  MountNavRail();
  MountNavContent();

  if (state_.layout_mode == LayoutMode::Expanded) {
    ui::String primary_key = state_.primary_pane_key;
    if (primary_key.empty() && state_.nav_tab == NavTab::Home) {
      primary_key = "home";
    }
    if (!primary_key.empty()) {
      mount_key(primary_key.c_str());
      if (primary_key == "chat" && state_.ask_side_open && context_ && context_->GetNumDocuments() > 0) {
        if (ui::Element* mount = context_->GetDocument(0)->GetElementById("shell-ask-side-mount")) {
          const std::string body = ViewCatalog::LoadBody("ask_ai");
          if (!body.empty()) {
            RmlMount::MountInner(mount, body);
          }
        }
      }
      if (primary_key == "home") {
        MountComposer();
      } else if (const PaneState* pane = FindPane(primary_key.c_str())) {
        if (pane->spec.provides_composer) {
          MountComposer();
        }
      }
    }
  } else if (state_.compact_chat_open && !ShellLayout::HiddenTabShown(state_)) {
    if (state_.nav_tab == NavTab::Sessions) {
      mount_key("sidebar");
    }
    mount_key("chat");
    MountComposer();
  } else if (state_.nav_tab == NavTab::Home) {
    // Phones: the minimal Home shows the ask-AI field above the chips (Kenneth 2026-11-05).
    mount_key("home");
    MountComposer();
  }

  if (state_.auxiliary_open) {
    mount_key("preview");
  }

  if (!state_.transient_stack.empty()) {
    const std::string& transient_key = state_.transient_stack.back().spec.key;
    if (on_before_transient_mount_) {
      on_before_transient_mount_(transient_key);
    }
    mount_key(transient_key);
    if (on_transient_mounted_) {
      on_transient_mounted_(transient_key);
    }
  }
  for (const OverlayEntry& overlay : state_.overlay_stack) {
    if (!context_ || context_->GetNumDocuments() == 0) {
      continue;
    }
    ui::Element* target =
        context_->GetDocument(0)->GetElementById(("overlay-body-" + std::to_string(overlay.id)).c_str());
    if (!target) {
      continue;
    }
    // A page with its own layout for the wide window (the send-preview and the news reader: a card centred over the
    // conversation) has a `<key>_wide` view; same model, same events. An rml_path that is a file path has none.
    const std::string body =
        ViewCatalog::LoadBody(ViewCatalog::KeyForLayout(overlay.rml_path, state_.layout_mode == LayoutMode::Expanded));
    if (!body.empty()) {
      RmlMount::MountInner(target, body);
    }
  }

  RemountBottomChromeNow();
  RefreshDismissGestures();
}

void ShellHost::RemountBottomChrome() {
  if (remount_bottom_chrome_pending_) {
    Backend::RequestForceFrame();
    return;
  }
  remount_bottom_chrome_pending_ = true;
  AppRuntime::PostUI([this]() { FlushRemountBottomChrome(); });
  Backend::RequestForceFrame();
}

void ShellHost::FlushRemountBottomChrome() {
  if (!remount_bottom_chrome_pending_) {
    return;
  }
  remount_bottom_chrome_pending_ = false;
  RemountBottomChromeNow();
}

void ShellHost::RemountBottomChromeNow() {
  if (!context_ || context_->GetNumDocuments() == 0) {
    return;
  }
  ui::ElementDocument* doc = context_->GetDocument(0);
  ui::Element* mount = doc->GetElementById("shell-emoji-keyboard-mount");
  if (!mount) {
    return;
  }
  const std::string html = Rml().BottomChrome();
  RmlMount::MountInner(mount, html);
  if (!html.empty()) {
    ui::Element* target = doc->GetElementById("shell-bottom-chrome-body");
    if (target && !bottom_chrome_rml_path_.empty()) {
      const std::string body = ViewCatalog::LoadBody(bottom_chrome_rml_path_);
      if (!body.empty()) {
        RmlMount::MountInner(target, body);
      }
    }
  }
  ApplySafeAreaLayout();
}

void ShellHost::SyncLayout() {
  // Taken before any early return, so a skipped flush cannot leave its reason for the next direct call.
  const std::string reason = std::exchange(running_sync_reason_, std::string("direct"));
  const int requests = std::exchange(running_sync_requests_, 1);
  ui::Element* root = ShellRoot();
  if (!root) {
    return;
  }
  // The whole shell DOM is rebuilt here, on the UI thread. Report the slow ones with who asked, so the
  // requests that did not need a full rebuild can be found (device logs: 75-230 ms each on a phone).
  const auto started = std::chrono::steady_clock::now();
  struct Report {
    std::chrono::steady_clock::time_point started;
    const std::string& reason;
    int requests;
    logging::Logger& log;
    const std::function<void(int64_t ms)>& measured;
    ~Report() {
      // Also runs while a failed rebuild unwinds: diagnostics must never turn that into a terminate.
      try {
        const auto ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
        if (measured) {
          measured(static_cast<int64_t>(ms));
        }
        if (ms >= kSlowSyncLayoutMs) {
          // Who asked is a call site or a reason key: the developer log's, not the shareable metric's.
          log.info << "slow SyncLayout ms=" << ms << " reason=" << reason << " requests=" << requests;
          MetricsLine("shell.sync_layout_slow")
              .Add("ms", static_cast<int64_t>(ms))
              .Add("requests", static_cast<int64_t>(requests))
              .Emit();
        }
      } catch (...) {
      }
    }
  } report{started, reason, requests, log(), on_sync_layout_measured_};
  // Nestable remount gate: field blur/change commits must not run until settle.
  UiEditSession::Instance().BeginRemount();
  const LayoutMode mode = state_.layout_mode;
  splitter_drag_.Detach();
  aux_splitter_drag_.Detach();
  large_title_scroll_.Detach();
  nav_bar_scroll_.Detach();
  favorites_snap_.Detach();
  session_swipe_.Detach();
  drawer_session_swipe_.Detach();
  drawer_open_gesture_.Detach();
  RmlMount::MountInner(root, Rml().ShellRoot());
  last_synced_mode_ = mode;
  MountPaneBodies();
  AttachSplitterDrag();
  AttachLargeTitleScroll();
  if (state_.layout_mode == LayoutMode::Compact && context_->GetNumDocuments() > 0) {
    nav_bar_scroll_.Attach(context_->GetDocument(0));
    favorites_snap_.Attach(context_->GetDocument(0));
  }
  remount_call_chrome_pending_ = false;
  remount_dialog_chrome_pending_ = false;
  remount_pin_gate_chrome_pending_ = false;
  remount_ai_drawer_pending_ = false;
  // The rebuilt root has an empty drawer host: the drawer (and its row swipes) again while open, else the AI page's
  // drag that opens it.
  RemountAiDrawerNow();
  RemountDialogChromeNow();
  RemountCallChromeNow();
  RemountPinGateChromeNow();
  RemountOverlayBodiesNow();
  DirtyWindow();
  if (state_.auxiliary_open) {
    DataModelHost::Instance().Dirty("shell", "working_set_active");
    DataModelHost::Instance().Dirty("shell", "working_set_title");
    DataModelHost::Instance().Dirty("shell", "working_set_subtitle");
    DataModelHost::Instance().Dirty("shell", "working_set_rml");
    DataModelHost::Instance().Dirty("shell", "working_set");
  }

  if (on_layout_synced_) {
    on_layout_synced_();
  }
  ApplySafeAreaLayout();
  if (!page_enter_pending_id_.empty()) {
    PlayPageEnter(std::exchange(page_enter_pending_id_, std::string()).c_str());
  }
  if (!sheet_enter_pending_id_.empty()) {
    const std::string sheet_id = std::exchange(sheet_enter_pending_id_, std::string());
    if (ui::Element* sheet = context_ && context_->GetNumDocuments() > 0
                                 ? context_->GetDocument(0)->GetElementById(sheet_id.c_str())
                                 : nullptr) {
      sheet->SetClass("shell-page-sheet-enter", true);
    }
  }
  // Spurious change/blur can land on the next UI turn after remount.
  AppRuntime::PostUI([]() { UiEditSession::Instance().EndRemount(); });
}

void ShellHost::AttachSplitterDrag() {
  if (!context_ || context_->GetNumDocuments() == 0) {
    return;
  }
  ui::ElementDocument* doc = context_->GetDocument(0);
  AttachAuxiliarySplitterDrag(doc);
  if (!ShellLayout::SecondaryPaneShown(state_)) {
    return;
  }
  ui::Element* handle = doc ? doc->GetElementById("shell-pane-splitter") : nullptr;
  ui::Element* pane = doc ? doc->GetElementById("shell-nav-content-mount") : nullptr;
  if (!handle || !pane) {
    return;
  }
  splitter_drag_.Attach(handle, pane, context_, state_.sidebar_width_dp, ShellSplitterDrag::Edge::Right,
                        ShellLayout::kSidebarMinWidthDp, ShellLayout::kSidebarMaxWidthDp, [this](int width_dp) {
                          state_.sidebar_width_dp = width_dp;
                          NotifySidebarChanged();
                        });
}

void ShellHost::AttachLargeTitleScroll() {
  if (!context_ || context_->GetNumDocuments() == 0 || state_.layout_mode != LayoutMode::Compact) {
    SetLargeTitleCollapsed(false);
    return;
  }
  ui::ElementDocument* doc = context_->GetDocument(0);
  ui::Element* page = doc ? doc->GetElementById("shell-nav-page") : nullptr;
  if (!page) {
    SetLargeTitleCollapsed(false);
    return;
  }
  // The attach reads the restored scroll position, so a remount that kept the page scrolled keeps it collapsed.
  SetLargeTitleCollapsed(false);
  large_title_scroll_.Attach(page, [this](bool collapsed) { SetLargeTitleCollapsed(collapsed); });
  session_swipe_.Attach(page, context_, [this](const std::string& thread_id, SessionSwipeAction action) {
    if (on_session_swipe_action_) {
      on_session_swipe_action_(thread_id, action);
    }
  });
}

void ShellHost::AttachAuxiliarySplitterDrag(ui::ElementDocument* doc) {
  if (!doc || state_.layout_mode != LayoutMode::Expanded || !state_.auxiliary_open) {
    return;
  }
  ui::Element* handle = doc->GetElementById("shell-aux-splitter");
  ui::Element* pane = nullptr;
  for (const PaneState& candidate : state_.panes) {
    if (candidate.spec.role == PaneRole::Auxiliary) {
      pane = doc->GetElementById(ui::String("pane-") + candidate.spec.key);
    }
  }
  if (!handle || !pane) {
    return;
  }
  aux_splitter_drag_.Attach(handle, pane, context_, state_.auxiliary_width_dp, ShellSplitterDrag::Edge::Left,
                            ShellLayout::kAuxiliaryMinWidthDp, ShellLayout::kAuxiliaryMaxWidthDp, [this](int width_dp) {
                              state_.auxiliary_width_dp = width_dp;
                              if (on_auxiliary_width_changed_) {
                                on_auxiliary_width_changed_(width_dp);
                              }
                            });
}

void ShellHost::RemountCallChrome() {
  // Never MountInner from inside an Rml click (Leave/Accept) — that destroys the event target
  // mid-dispatch (same class of crash as sync SyncLayout from a button).
  if (remount_call_chrome_pending_) {
    Backend::RequestForceFrame();
    return;
  }
  remount_call_chrome_pending_ = true;
  AppRuntime::PostUI([this]() { FlushRemountCallChrome(); });
  Backend::RequestForceFrame();
}

void ShellHost::FlushRemountCallChrome() {
  if (!remount_call_chrome_pending_) {
    return;
  }
  remount_call_chrome_pending_ = false;
  RemountCallChromeNow();
  // MountInner binds data views after any Dirty applied while remount was pending — dirty again
  // next UI turn so Connected/elapsed replace baked Connecting… text through the text bindings.
  AppRuntime::PostUI([this]() {
    DirtyCallChrome();
    Backend::RequestForceFrame();
  });
}

void ShellHost::DetachCallChromeGesture() {
  call_chrome_gesture_.Detach();
  call_story_sheet_gesture_.Detach();
}

void ShellHost::AttachCallChromeGesture() {
  DetachCallChromeGesture();
  if (!context_ || context_->GetNumDocuments() == 0 || !state_.call_in_progress.active) {
    return;
  }
  ui::ElementDocument* doc = context_->GetDocument(0);
  if (!doc) {
    return;
  }
  const bool phone = state_.layout_mode == LayoutMode::Compact;
  if (!phone) {
    return; // the wide layout's card and picture have keys, no drags (DEV/PLAN-desktop-call-ui.md C-1)
  }
  // Minimized: the chip itself, so drag / tap don't need the full-screen layer and the chip is what is placed.
  ui::Element* root = CallChromeGestureElement(doc, state_.call_in_progress.mode);
  if (!root) {
    return;
  }
  ShellCallChromeGesture::Callbacks callbacks;
  callbacks.on_expand = [this]() {
    // Phones have no top-bar mode: pulling the full call page down shrinks the call to its corner chip.
    if (call_actions_.minimize_chrome) {
      call_actions_.minimize_chrome();
    }
  };
  callbacks.on_restore = [this]() {
    if (call_actions_.restore_chrome_from_minimized) {
      call_actions_.restore_chrome_from_minimized();
    }
  };
  callbacks.on_chip_place = [this](int side, int y_permille, bool tucked) {
    if (call_actions_.set_minimized_place) {
      call_actions_.set_minimized_place(side, y_permille, tucked);
    }
  };
  callbacks.on_chip_released = [this]() {
    // A remount held back while the gesture owned the chip (RemountCallChromeNow) runs now: after its slide, or a
    // press that ended with no drop. Held again until the dropped place is back.
    if (call_chip_rebuild_held_) {
      RemountCallChrome();
    }
  };
  // The phone page is full screen in both open modes: it takes the full page's pull-down, never "tap outside".
  const CallChromeMode gesture_mode = state_.call_in_progress.mode == CallChromeMode::Expanded
                                          ? CallChromeMode::Immersive
                                          : state_.call_in_progress.mode;
  call_chrome_gesture_.Attach(root, context_, gesture_mode, std::move(callbacks), &gesture_axis_lock_);
  AttachCallStorySheetGesture();
}

void ShellHost::AttachCallStorySheetGesture() {
  call_story_sheet_gesture_.Detach();
  ui::ElementDocument* doc = context_ && context_->GetNumDocuments() > 0 ? context_->GetDocument(0) : nullptr;
  ui::Element* sheet = doc ? doc->GetElementById("call-story-sheet") : nullptr;
  if (!sheet) {
    return;
  }
  // The phone sheet rules (DESIGN-pp-ui 8.14): opens at Large, dragged between the stops, let go low it closes.
  ShellPageSheetGesture::Options options;
  options.shown_detent = [this]() { return call_story_sheet_detent_; };
  options.on_detent = [this](const SheetDetent detent) {
    call_story_sheet_detent_ = detent;
    ApplyCallStorySheetDetent();
  };
  call_story_sheet_gesture_.Attach(
      sheet, context_,
      [this]() {
        if (call_actions_.show_call_details) {
          call_actions_.show_call_details(); // toggles the sheet closed
        }
      },
      std::move(options));
  ApplyCallStorySheetDetent();
}

void ShellHost::ApplyCallStorySheetDetent() {
  ui::ElementDocument* doc = context_ && context_->GetNumDocuments() > 0 ? context_->GetDocument(0) : nullptr;
  ui::Element* sheet = doc ? doc->GetElementById("call-story-sheet") : nullptr;
  if (!sheet) {
    return;
  }
  const SheetDetent detent = call_story_sheet_detent_;
  sheet->SetClass("shell-page-sheet--large", detent == SheetDetent::Large);
  sheet->SetClass("shell-page-sheet--half", detent == SheetDetent::Half);
  sheet->SetClass("shell-page-sheet--small", detent == SheetDetent::Small);
  if (ui::Element* layer = sheet->GetParentNode()) {
    layer->SetClass("shell-layer-sheet--half", detent == SheetDetent::Half);
    layer->SetClass("shell-layer-sheet--small", detent == SheetDetent::Small);
  }
}

void ShellHost::RemountCallChromeNow() {
  if (!context_ || context_->GetNumDocuments() == 0) {
    return;
  }
  ui::ElementDocument* doc = context_->GetDocument(0);
  if (!doc) {
    return;
  }
  MeasureCallChip(doc);
  // #166: the minimised chip a drag still owns — pressed, sliding to its side, or dropped at a place the call state
  // has not taken yet — stays as it is: rebuilt from the state now it would jump back where it was. Only its text is
  // dirtied (it is all bound); the rebuild runs when the gesture lets go (on_chip_released: the slide ended, a press
  // ended with no drop, or it was detached) or the place comes back (that state change is a Remount of its own). A
  // new mode, call or layout is never held: the chip is not kept then.
  const bool hold_chip = KeepMinimizedChipOnRemount(
      state_.call_in_progress, doc->GetElementById("shell-call-minimized-chip"), call_chrome_gesture_);
  DiagCallChipRemount(doc, hold_chip);
  if (hold_chip) {
    call_chip_rebuild_held_ = true;
    MountRingCard(doc);
    DirtyCallChrome();
    return;
  }
  call_chip_rebuild_held_ = false;
  DetachCallChromeGesture();
  // The sheet opens at Large each time it opens (DESIGN-pp-ui 8.14); a remount while it stays open keeps its stop.
  if (!state_.call_in_progress.story_sheet_open) {
    call_story_sheet_detent_ = SheetDetent::Large;
  }
  ApplyCallStrip(doc); // first: the toggle's words (Hide chat / Show chat) read whether the strip shows
  MountRingCard(doc);
  MountLiveSlot(doc);
  if (ui::Element* bar_mount = doc->GetElementById("shell-call-in-progress-mount")) {
    // The wide layout's floating card (a pushed page over the pane, or no slot) and the full-window picture are left
    // alone when their markup is what is already there, as the slot's card is: a remount never rebuilds a key under a
    // press. The phone's pages are mounted again as they always were.
    const std::string markup = CallInProgressRml(state_);
    const bool wide = state_.layout_mode != LayoutMode::Compact;
    const bool in_place = wide && in_progress_markup_wide_ && in_progress_markup_ == markup &&
                          (bar_mount->GetNumChildren() > 0) == !markup.empty();
    if (!in_place) {
      RmlMount::MountInner(bar_mount, markup);
    }
    in_progress_markup_ = markup;
    in_progress_markup_wide_ = wide;
  }
  // The wide picture's keys show again on a fresh mount and fade when still (CallPictureKeys).
  picture_keys_.Attach(doc);
  call_key_press_.Attach(doc); // the wide cards' keys are rebuilt by every SyncLayout (review F5)
  picture_keys_.Remounted(state_.layout_mode != LayoutMode::Compact && state_.call_in_progress.active &&
                          CallPictureOnScreen());
  DirtyCallChrome();
  AttachCallChromeGesture();
  ApplySafeAreaLayout(); // the phone call page reaches under the status bar and clears the home indicator
}

bool ShellHost::PhotoViewerOpen() const {
  const auto it = overlay_bodies_.find(kPhotoPreviewMountId);
  return it != overlay_bodies_.end() && !it->second.empty();
}

void ShellHost::StartRingTapGuard() {
  ring_guard_on_ = true;
  ring_guard_until_ = RingGuardNow() + kCallRingTapGuard;
  state_.call_ring_locked = true;
}

bool ShellHost::RingTapGuarded() const {
  return ring_guard_on_ && state_.call_ring.active && RingGuardNow() < ring_guard_until_;
}

void ShellHost::TickPictureKeys() {
  picture_keys_.Tick();
}

void ShellHost::TickRingTapGuard() {
  if (!ring_guard_on_ || RingGuardNow() < ring_guard_until_) {
    return;
  }
  ring_guard_on_ = false;
  if (state_.call_ring_locked) {
    state_.call_ring_locked = false;
    DataModelHost::Instance().Dirty("window", "call_ring_locked");
    Backend::RequestForceFrame();
  }
}

void ShellHost::MountRingCard(ui::ElementDocument* doc) {
  ui::Element* ring_mount = doc->GetElementById("shell-call-ring-mount");
  if (state_.layout_mode == LayoutMode::Compact) {
    if (ring_mount) {
      RmlMount::MountInner(ring_mount, CallRingRml(state_)); // the phone's ring page, as it always was
    }
    return;
  }
  // The wide layout: one card, in the current main pane's call slot, or - while the top of that pane is covered - at the
  // top of the window. The card's markup is constant (every change is a bound value), so a remount that finds it already
  // where it belongs leaves it alone: its keys are never rebuilt under a press, and the ring never restarts.
  const std::string key = ShellLayoutRml::CallSlotKey(state_);
  ui::Element* slot = key.empty() ? nullptr : doc->GetElementById(("pane-call-ring-" + key).c_str());
  const bool floating = CallRingCardCovered(state_, PhotoViewerOpen()) || !slot;
  ui::Element* target = floating ? ring_mount : slot;
  ui::Element* other = floating ? slot : ring_mount;
  const std::string markup = !state_.call_ring.active ? std::string{}
                             : floating               ? CallRingFloatRml(state_)
                                                      : CallRingRml(state_);
  if (other && other->GetNumChildren() > 0) {
    RmlMount::MountInner(other, {});
  }
  if (!target) {
    return;
  }
  const bool in_place = (target->GetNumChildren() > 0) == !markup.empty() && ring_card_markup_ == markup;
  if (!in_place) {
    RmlMount::MountInner(target, markup);
    ring_card_markup_ = markup;
  }
  (void)ApplyCallCardFits(doc, false); // a slot rebuilt by a SyncLayout gets its form before it is laid out
}

namespace {

void SetCallCardFitClasses(ui::Element* mount, const CallCardFit fit) {
  const int level = static_cast<int>(fit);
  const std::pair<const char*, bool> classes[] = {
      {"call-fit--no-avatars", level >= 1}, {"call-fit--icons", level >= 2}, {"call-fit--folded", level >= 3}};
  for (const auto& [cls, on] : classes) {
    if (mount->IsClassSet(cls) != on) {
      mount->SetClass(cls, on);
    }
  }
}

} // namespace

bool ShellHost::ApplyCallCardFits(ui::ElementDocument* doc, const bool measure) {
  if (!doc || !context_ || state_.layout_mode == LayoutMode::Compact) {
    return false;
  }
  const std::string key = ShellLayoutRml::CallSlotKey(state_);
  ui::Element* ring = key.empty() ? nullptr : doc->GetElementById(("pane-call-ring-" + key).c_str());
  ui::Element* live = key.empty() ? nullptr : doc->GetElementById(("pane-call-live-" + key).c_str());
  if (!ring && !live) {
    return false;
  }
  const float ratio =
      context_->GetDensityIndependentPixelRatio() > 0.f ? context_->GetDensityIndependentPixelRatio() : 1.f;
  if (measure) {
    // The pane, not the slot or the card: its width is the row's, whatever the card in it needs (it hides overflow), so
    // a form changing never changes what is measured.
    for (ui::Element* up = live ? live : ring; up; up = up->GetParentNode()) {
      if (up->IsClassSet("shell-pane")) {
        const float width_dp = up->GetBox().GetSize(ui::BoxArea::Border).x / ratio;
        if (width_dp > 0.f) {
          call_pane_dp_ = width_dp;
        }
        break;
      }
    }
  }
  if (call_pane_dp_ <= 0.f) {
    return false; // not laid out yet: the full forms until the first layout says otherwise
  }
  const float window_dp = static_cast<float>(context_->GetDimensions().x) / ratio;
  bool changed = false;
  if (ring && ring->GetNumChildren() > 0) {
    const CallCardFit fit = CallCardFitFor(call_pane_dp_, CallRingCardWidths(state_, window_dp), ring_card_fit_);
    changed = changed || fit != ring_card_fit_;
    ring_card_fit_ = fit;
  }
  if (live && live->GetNumChildren() == 0) {
    live_card_fit_ = CallCardFit::Full; // nothing in the slot (a page over it, the picture filling the window): no fold
  }
  if (live && live->GetNumChildren() > 0) {
    const CallCardFit fit =
        CallCardFitFor(call_pane_dp_, CallLiveSlotWidths(state_, InCallChat(), window_dp), live_card_fit_);
    changed = changed || fit != live_card_fit_;
    live_card_fit_ = fit;
  }
  if (ring) {
    SetCallCardFitClasses(ring, ring_card_fit_);
  }
  if (live) {
    SetCallCardFitClasses(live, live_card_fit_);
  }
  return changed;
}

bool ShellHost::InCallChat() const {
  const CallInProgressState& call = state_.call_in_progress;
  if (!call.active || call.thread_id.empty() || ShellLayoutRml::CallSlotKey(state_) != "chat" || !open_chat_thread_) {
    return false;
  }
  return open_chat_thread_() == call.thread_id.c_str();
}

CallSlotContent ShellHost::CallSlotContentNow() const {
  // A pushed page over the pane: its slot holds nothing (the card floats over the page, CallInProgressRml).
  return CallPaneCoveredByPage(state_) ? CallSlotContent::None : CallSlotContentFor(state_, InCallChat());
}

void ShellHost::MountLiveSlot(ui::ElementDocument* doc) {
  const std::string key = ShellLayoutRml::CallSlotKey(state_);
  ui::Element* live = key.empty() ? nullptr : doc->GetElementById(("pane-call-live-" + key).c_str());
  const bool in_call_chat = InCallChat();
  const CallSlotContent content = CallSlotContentNow();
  live_slot_in_call_chat_ = in_call_chat;
  live_slot_content_ = content; // what the slot should hold, mounted or not: only a change of it asks for a remount
  if (!live) {
    live_slot_markup_.clear();
    return;
  }
  // The picture's size is the RCSS's (components.rcss "The call's picture"): the slot takes two thirds of the chat
  // column, the transcript keeps its reserve; filling the column, the transcript and the composer go.
  const bool picture = content == CallSlotContent::Picture;
  ui::Element* slot = live->GetParentNode();
  if (slot) {
    slot->SetClass("shell-pane-call-slot--picture", picture);
  }
  for (ui::Element* up = slot; up; up = up->GetParentNode()) {
    if (up->IsClassSet("shell-pane")) {
      up->SetClass("shell-pane--call-picture", picture);
      up->SetClass("shell-pane--call-fill", picture && state_.call_picture == CallPicture::FillColumn);
      break;
    }
  }
  const std::string markup = content == CallSlotContent::None ? std::string{} : CallLiveSlotRml(state_, in_call_chat);
  const bool in_place = (live->GetNumChildren() > 0) == !markup.empty() && live_slot_markup_ == markup;
  if (!in_place) {
    RmlMount::MountInner(live, markup);
    live_slot_markup_ = markup;
  }
  (void)ApplyCallCardFits(doc, false); // its form from the pane's last width, before its first layout
}

bool ShellHost::CallPictureOnScreen() const {
  if (state_.layout_mode == LayoutMode::Compact) {
    return true;
  }
  return CallPictureFillsWindow(state_) || CallSlotContentNow() == CallSlotContent::Picture;
}

std::optional<std::vector<uint32_t>> ShellHost::CallVisiblePeerStreams() const {
  if (state_.layout_mode == LayoutMode::Compact || !context_ || context_->GetNumDocuments() == 0) {
    return std::nullopt;
  }
  ui::ElementDocument* doc = context_->GetDocument(0);
  ui::Element* picture = doc ? doc->GetElementById("call-window-picture") : nullptr;
  if (!picture && doc) {
    picture = doc->GetElementById("call-picture");
  }
  if (!picture) {
    return std::nullopt;
  }
  ui::ElementList tiles;
  picture->GetElementsByTagName(tiles, "call-video-tile");
  std::vector<uint32_t> streams;
  for (ui::Element* tile : tiles) {
    if (tile->GetAttribute<ui::String>("tile", "") != "peer" || !tile->IsVisible(true)) {
      continue;
    }
    // The tile's box cut by every box around it up to the picture: the grid / strip areas clip what scrolls out of them.
    const ui::Vector2f at = tile->GetAbsoluteOffset(ui::BoxArea::Border);
    const ui::Vector2f size = tile->GetBox().GetSize(ui::BoxArea::Border);
    float left = at.x;
    float top = at.y;
    float right = at.x + size.x;
    float bottom = at.y + size.y;
    for (ui::Element* up = tile->GetParentNode(); up; up = up == picture ? nullptr : up->GetParentNode()) {
      const ui::Vector2f up_at = up->GetAbsoluteOffset(ui::BoxArea::Padding);
      const ui::Vector2f up_size = up->GetBox().GetSize(ui::BoxArea::Padding);
      left = std::max(left, up_at.x);
      top = std::max(top, up_at.y);
      right = std::min(right, up_at.x + up_size.x);
      bottom = std::min(bottom, up_at.y + up_size.y);
    }
    if (right - left >= 1.f && bottom - top >= 1.f) {
      streams.push_back(
          static_cast<uint32_t>(std::strtoul(tile->GetAttribute<ui::String>("stream", "0").c_str(), nullptr, 10)));
    }
  }
  return streams;
}

void ShellHost::SetCallPicture(const CallPicture picture) {
  if (state_.layout_mode == LayoutMode::Compact || !state_.call_in_progress.active || state_.call_picture == picture) {
    return;
  }
  state_.call_picture = picture;
  // The full window keeps the call's own chat as its strip: from another page, that chat opens first (as the card's
  // click does); the strip shows once it is the main pane (ApplyCallStrip on the remount that follows).
  if (picture == CallPicture::FillWindow && !state_.call_in_progress.thread_id.empty() && !InCallChat() &&
      call_actions_.open_call_chat) {
    call_actions_.open_call_chat();
  }
  RemountCallChrome();
}

void ShellHost::ToggleCallStrip() {
  // Hide chat when the strip shows. Show chat otherwise - also when another chat or page is the main pane: the strip is
  // the call's chat only, so that chat opens first (the strip shows once it is the main pane: ApplyCallStrip).
  if (state_.call_strip_shown) {
    SetCallStripHidden(true);
    return;
  }
  state_.call_strip_hidden = false;
  if (!InCallChat() && call_actions_.open_call_chat) {
    call_actions_.open_call_chat();
  }
  RemountCallChrome();
}

void ShellHost::SetCallStripHidden(const bool hidden) {
  if (state_.call_strip_hidden == hidden) {
    return;
  }
  state_.call_strip_hidden = hidden;
  RemountCallChrome(); // the toggle's words, and the strip (ApplyCallStrip)
}

void ShellHost::ApplyCallStrip(ui::ElementDocument* doc) {
  // Fill window with the call's chat beside it (mockup "铺满窗口"): no icon rail, no list, the main pane - the call's
  // own chat, the one chat view with its transcript and composer - narrowed to kCallChatStripWidthDp on the right and
  // the picture over the rest (components.rcss, .shell-body--call-strip). A class on the body: no pane is remounted, so
  // the composer keeps its focus and its text and the transcript its place.
  const bool shown = CallPictureFillsWindow(state_) && !state_.call_strip_hidden && InCallChat();
  state_.call_strip_shown = shown;
  if (doc && doc->IsClassSet("shell-body--call-strip") != shown) {
    doc->SetClass("shell-body--call-strip", shown);
  }
}

void ShellHost::SetOpenChatThread(std::function<std::string()> thread_id) {
  open_chat_thread_ = std::move(thread_id);
}

void ShellHost::DiagCallChipRemount(ui::ElementDocument* doc, const bool held) {
  const CallInProgressState& call = state_.call_in_progress;
  // The chip is the phone's: a wide window keeps the mode a phone layout left but shows the card.
  const bool minimized =
      call.active && call.mode == CallChromeMode::Minimized && state_.layout_mode == LayoutMode::Compact;
  if (!minimized && !diag_chip_minimized_) {
    return; // only the minimised chip's remounts, and the one that leaves it
  }
  DiagLine line("call.chip");
  line.Add("what", "remount").Add("held", held);
  if (minimized != diag_chip_minimized_) {
    line.Add("reason", "mode");
  } else if (call.minimized_side != diag_chip_side_ || call.minimized_y_permille != diag_chip_y_ ||
             call.minimized_tucked != diag_chip_tucked_) {
    line.Add("reason", "place");
  } else {
    line.Add("reason", "other");
  }
  line.Add("minimized", minimized).Add("side", call.minimized_side).Add("y", call.minimized_y_permille);
  if (call.minimized_tucked && call.minimized_side != 0) {
    line.Add("form", "handle");
  } else {
    line.Add("form", "bar");
  }
  line.Add("area_h", static_cast<int>(std::lround(state_.call_chip_layout.area_height_dp)))
      .Add("chip_h", static_cast<int>(std::lround(state_.call_chip_layout.chip_height_dp)));
  const float top = call.minimized_side == 0 ? -1.f : MinimizedChipTopDp(state_);
  if (call.minimized_side == 0) {
    line.Add("rendered_top", "corner");
  } else if (top < 0.f) {
    line.Add("rendered_top", "none");
  } else {
    line.Add("rendered_top", static_cast<int>(std::lround(top)));
  }
  line.Add("chip_on_screen", doc && doc->GetElementById("shell-call-minimized-chip") != nullptr)
      .Add("settling", call_chrome_gesture_.IsSettling())
      .Emit();
  diag_chip_minimized_ = minimized;
  diag_chip_side_ = call.minimized_side;
  diag_chip_y_ = call.minimized_y_permille;
  diag_chip_tucked_ = call.minimized_tucked;
}

void ShellHost::MeasureCallChip(ui::ElementDocument* doc) {
  const float ratio = context_ ? context_->GetDensityIndependentPixelRatio() : 1.f;
  if (!doc || ratio <= 0.f) {
    return;
  }
  // The chip's layer fills the call mount (components.rcss .shell-layer-call-minimized), which is always there.
  if (ui::Element* mount = doc->GetElementById("shell-call-in-progress-mount")) {
    const float height = mount->GetBox().GetSize(ui::BoxArea::Padding).y;
    if (height > 0.f) {
      state_.call_chip_layout.area_height_dp = height / ratio;
    }
  }
  if (ui::Element* chip = doc->GetElementById("shell-call-minimized-chip")) {
    const float height = chip->GetBox().GetSize(ui::BoxArea::Border).y;
    if (height > 0.f) {
      state_.call_chip_layout.chip_height_dp = height / ratio;
    }
  }
  // Where the gesture last put a dropped chip (at the drop: the slide's end), with the heights it measured then: a
  // rebuild lands exactly there, mid-slide or after, whatever the elements above measured (0 before a layout).
  RememberCallChipLayout(call_chrome_gesture_, state_.call_chip_layout);
}

void ShellHost::RemountDialogChrome() {
  if (remount_dialog_chrome_pending_) {
    Backend::RequestForceFrame();
    return;
  }
  remount_dialog_chrome_pending_ = true;
  AppRuntime::PostUI([this]() { FlushRemountDialogChrome(); });
  Backend::RequestForceFrame();
}

void ShellHost::FlushRemountDialogChrome() {
  if (!remount_dialog_chrome_pending_) {
    return;
  }
  remount_dialog_chrome_pending_ = false;
  RemountDialogChromeNow();
  AppRuntime::PostUI([this]() {
    DirtyFeedback();
    Backend::RequestForceFrame();
  });
}

void ShellHost::RemountDialogChromeNow() {
  if (!context_ || context_->GetNumDocuments() == 0) {
    return;
  }
  ui::ElementDocument* doc = context_->GetDocument(0);
  if (!doc) {
    return;
  }
  if (ui::Element* mount = doc->GetElementById("shell-dialog-mount")) {
    RmlMount::MountInner(mount, Rml().Dialog());
  }
  DirtyFeedback();
  if (state_.call_ring.active && state_.layout_mode != LayoutMode::Compact) {
    MountRingCard(doc); // a dialog opened or closed: the ring's card moves between the pane and the window's top
  }
}

void ShellHost::MountOverlayBody(const std::string& mount_id, const std::string& body) {
  // The picture spinner's mount is above the ring's: on the wide layout it would hide the ring's card, so none comes up
  // while a ring is (the system viewer still opens). Clearing one is never held back.
  if (mount_id == kPhotoPreviewMountId && !body.empty() && state_.call_ring.active &&
      state_.layout_mode != LayoutMode::Compact) {
    return;
  }
  // Remembered so SyncLayout can put it back: the wizard mounted right after unlock was wiped by
  // the full shell rebuild that follows (session list load / language apply) — fresh install on
  // the iPhone went straight to an empty home screen (Kenneth 2026-10-13).
  if (body.empty()) {
    overlay_bodies_.erase(mount_id);
  } else {
    overlay_bodies_[mount_id] = body;
  }
  // Deferred like the PIN gate: a click handler may still be mid-dispatch inside the old overlay.
  AppRuntime::PostUI([this, mount_id, body]() {
    ShellHost& shell = *this;
    if (!shell.context_ || shell.context_->GetNumDocuments() == 0) {
      return;
    }
    ui::ElementDocument* doc = shell.context_->GetDocument(0);
    if (!doc) {
      return;
    }
    if (ui::Element* mount = doc->GetElementById(mount_id.c_str())) {
      RmlMount::MountInner(mount, body);
    }
    if (mount_id == kPhotoPreviewMountId && shell.state_.call_ring.active &&
        shell.state_.layout_mode != LayoutMode::Compact) {
      shell.MountRingCard(doc); // the picture preview came up or went: the ring's card moves with it
    }
    Backend::RequestForceFrame();
  });
  Backend::RequestForceFrame();
}

void ShellHost::RemountPinGateChrome() {
  if (remount_pin_gate_chrome_pending_) {
    Backend::RequestForceFrame();
    return;
  }
  remount_pin_gate_chrome_pending_ = true;
  AppRuntime::PostUI([this]() { FlushRemountPinGateChrome(); });
  Backend::RequestForceFrame();
}

void ShellHost::FlushRemountPinGateChrome() {
  if (!remount_pin_gate_chrome_pending_) {
    return;
  }
  remount_pin_gate_chrome_pending_ = false;
  RemountPinGateChromeNow();
  AppRuntime::PostUI([this]() {
    DirtyPinGate();
    Backend::RequestForceFrame();
  });
}

void ShellHost::RemountOverlayBodiesNow() {
  if (overlay_bodies_.empty() || !context_ || context_->GetNumDocuments() == 0) {
    return;
  }
  ui::ElementDocument* doc = context_->GetDocument(0);
  if (!doc) {
    return;
  }
  for (const auto& [mount_id, body] : overlay_bodies_) {
    if (ui::Element* mount = doc->GetElementById(mount_id.c_str())) {
      RmlMount::MountInner(mount, body);
    }
  }
}

void ShellHost::RemountPinGateChromeNow() {
  if (!context_ || context_->GetNumDocuments() == 0) {
    return;
  }
  ui::ElementDocument* doc = context_->GetDocument(0);
  if (!doc) {
    return;
  }
  if (ui::Element* mount = doc->GetElementById("shell-pin-gate-mount")) {
    RmlMount::MountInner(mount, Rml().PinGate());
  }
  // Field mode: the PIN field has the focus as the gate comes up, so the keyboard is there without a tap (Kenneth
  // 2026-11-07). The number pad has no field.
  if (ShellLayoutRml::PinGateFocusesField(state_.pin_gate)) {
    if (ui::Element* field = doc->GetElementById(ShellLayoutRml::kPinGateFieldId)) {
      field->Focus();
    }
  }
  DirtyPinGate();
}

void ShellHost::Update(ui::Context* context) {
  // Wall clock: power-save WaitEventTimeout can sleep up to ~2s between idle frames, so a
  // fake +=16ms clock made Short toasts linger far too long on idle mobile screens.
  // Must match ShellFeedback::ShowToast's default clock (steady_clock).
  using clock = std::chrono::steady_clock;
  const auto now = clock::now();
  elapsed_ms_ = ShellFeedback::NowMs();
  const size_t toast_count_before = state_.toasts.size();
  ShellFeedback::ExpireToasts(state_, elapsed_ms_);
  const bool banner_gone = ShellFeedback::ExpireBanner(state_, elapsed_ms_);
  if (state_.toasts.size() != toast_count_before || banner_gone) {
    DirtyFeedback();
  }

  if (pending_dismiss_ && now >= pending_dismiss_->at) {
    const DismissTarget target = pending_dismiss_->target;
    pending_dismiss_.reset();
    CommitDismiss(target);
  }
  TickTapCover(tap_cover_now_ ? tap_cover_now_() : NotificationTapCover::Clock::now());
  TickRingTapGuard();
  call_key_press_.EndRelease();
  TickPictureKeys();

  const LayoutMode previous = state_.layout_mode;
  ApplyLayoutModeFromContext(context);
  RefreshSafeAreaInsets(context);
  if (context->GetDimensions().x != viewport_width_px_ || context->GetDimensions().y != viewport_height_px_) {
    viewport_width_px_ = context->GetDimensions().x;
    viewport_height_px_ = context->GetDimensions().y;
    if (on_viewport_resized_) {
      on_viewport_resized_();
    }
    ResizeComputerLinkPage(context);
  }
  if (previous != state_.layout_mode) {
    if (state_.layout_mode == LayoutMode::Compact && state_.ask_side_open) {
      CloseAskSide(); // the phone has its own sheet; the side panel does not follow into the narrow layout
    }
    OnLayoutModeChanged();
    SaveFocus();
    SyncLayout();
    RestoreFocus();
    return;
  }
  statusbar_.RefreshCluster();
  if (state_.titlebar_visible) {
    const bool maximized = DesktopWindowChrome::IsMaximized();
    if (maximized != state_.window_maximized) {
      state_.window_maximized = maximized;
      DesktopWindowChrome::RefreshAppearance();
      state_.window_corners_small = DesktopWindowChrome::SystemRoundsCorners();
      statusbar_.Dirty();
    }
  }
  if (const int64_t look_now_ms =
          std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
              .count();
      look_now_ms - ai_dot_look_checked_ms_ >= 60000) {
    ai_dot_look_checked_ms_ = look_now_ms;
    if (ResolveAiDotLook()) {
      DirtyAiDot();
    }
  }
  ai_dot_.Update(context, AiDotSceneNow());
  {
    // The Home's mascot moves by itself only while the Home is on screen with nothing over it (the dot's own scene,
    // minus its settings), and the app in front: a suspended app is caught by the model's missed-action rule.
    AiDotScene scene = AiDotSceneNow();
    scene.enabled = true;
    home_mascot_.SetActive(state_.nav_tab == NavTab::Home && AiDotModel::Shown(scene));
    // The Christmas scene (snow, blinking, the sleigh act) lives only while the Home is on screen, on any layout, with
    // the app in front; the keyboard keeps it (ShellHomeMascot::SceneOnScreen).
    home_mascot_.SetOnScreen(
        ShellHomeMascot::SceneOnScreen(state_.nav_tab == NavTab::Home, scene, AppLifecycle::IsForeground()));
  }
  home_mascot_.Update(context);
  call_chrome_gesture_.Reflow(state_.call_in_progress);
  favorites_snap_.Update(ShellFavoritesSnap::NowSeconds());
  SyncSecureScreen();
}

void ShellHost::SyncSecureScreen() {
  const bool secret = state_.pin_gate.active || (secret_page_ && secret_page_());
  if (secret != secret_on_screen_) {
    secret_on_screen_ = secret;
    SecureScreen::SetSecretOnScreen(secret);
  }
  const bool legible = secret && secret_legible_ && secret_legible_();
  if (legible != secret_legible_on_) {
    secret_legible_on_ = legible;
    SecureScreen::SetSecretLegible(legible);
  }
}

void ShellHost::NotifyFrameEnd(ui::Context* context) {
  if (!context) {
    return;
  }
  ++layout_passes_; // after Context::Update: the bar measured from here on is this pass's (SettleBarLift)

  // The ask-AI side panel: beside or drawer from the row as laid out; a change is laid out on the next frame.
  if (state_.ask_side_open && context->GetNumDocuments() > 0 && ApplyAskSideFit(context->GetDocument(0), false)) {
    context->RequestNextUpdate(0.0);
  }

  using clock = std::chrono::steady_clock;
  const auto now = clock::now();
  double delay_sec = std::numeric_limits<double>::infinity();

  // Review F6(b): the open chat changed with nothing else (a chat opened straight through the messaging layer): the
  // call's slot follows it now (its picture in the call's chat only), not at the next call update. Posted.
  if (state_.layout_mode != LayoutMode::Compact && state_.call_in_progress.active && open_chat_thread_) {
    std::string open = open_chat_thread_();
    if (open != call_open_chat_seen_) {
      call_open_chat_seen_ = std::move(open);
      if (InCallChat() != live_slot_in_call_chat_ || CallSlotContentNow() != live_slot_content_) {
        RemountCallChrome();
      }
    }
  }

  // Review F2: the slot's call cards follow the main pane's width as laid out; a new form is laid out next frame.
  if (state_.layout_mode != LayoutMode::Compact && (state_.call_ring.active || state_.call_in_progress.active) &&
      context->GetNumDocuments() > 0 && ApplyCallCardFits(context->GetDocument(0), true)) {
    delay_sec = 0.0;
  }

  if (pending_dismiss_) {
    const double remaining = std::chrono::duration<double>(pending_dismiss_->at - now).count();
    delay_sec = std::min(delay_sec, std::max(0.0, remaining));
  }

  // A notification tap's hold: one frame when it runs out (Update drops the cover).
  if (const std::optional<NotificationTapCover::Clock::time_point> until = tap_cover_.Until()) {
    const auto tap_now = tap_cover_now_ ? tap_cover_now_() : NotificationTapCover::Clock::now();
    const double remaining = std::chrono::duration<double>(*until - tap_now).count();
    delay_sec = std::min(delay_sec, std::max(0.0, remaining));
  }

  // The call picture's keys fade when they have been still long enough: one frame then.
  if (const std::optional<double> keys_sec = picture_keys_.SecondsUntilDue()) {
    delay_sec = std::min(delay_sec, *keys_sec);
  }

  // The incoming-call card's keys come alive when the tap guard ends: one frame then.
  if (ring_guard_on_) {
    const double remaining = std::chrono::duration<double>(ring_guard_until_ - RingGuardNow()).count();
    delay_sec = std::min(delay_sec, std::max(0.0, remaining));
  }

  const double toast_delay = ShellFeedback::SecondsUntilNextFeedbackExpiry(state_, elapsed_ms_);
  if (toast_delay >= 0.0) {
    delay_sec = std::min(delay_sec, toast_delay);
  }

  // The AI dot's next tuck or idle move: one frame then, nothing in between (its moves are RCSS keyframes).
  if (const std::optional<int64_t> ai_dot_ms = ai_dot_.MsUntilNext()) {
    delay_sec = std::min(delay_sec, static_cast<double>(*ai_dot_ms) / 1000.0);
  }

  if (const std::optional<int64_t> mascot_ms = home_mascot_.MsUntilNext()) {
    delay_sec = std::min(delay_sec, static_cast<double>(*mascot_ms) / 1000.0);
  }

  // Call ring pulse / in-call meters need sub-second frames while overlays are active.
  if (CallChromeWantsLiveFrames(state_)) {
    delay_sec = std::min(delay_sec, kLiveChromeFrameIntervalSec);
  }

  // Home's favourites row: one frame when its scroll has been still long enough to count as at rest.
  if (const std::optional<double> snap_sec = favorites_snap_.SecondsUntilRest(ShellFavoritesSnap::NowSeconds())) {
    delay_sec = std::min(delay_sec, *snap_sec);
  }

  // The drop hint hides itself a second after the last drag position (SdlAppEvents::TickDrop), with no event to wake on.
  if (drop_hint_wake_) {
    if (const std::optional<int64_t> hide_ms = drop_hint_wake_()) {
      delay_sec = std::min(delay_sec, static_cast<double>(*hide_ms) / 1000.0);
    }
  }

  if (std::isfinite(delay_sec)) {
    // Must run after Context::Update — that call resets next_update_timeout to infinity.
    context->RequestNextUpdate(delay_sec);
  }
}

void ShellHost::OnNavTabClicked(const std::string& tab_name) {
  const NavTab tab = NavTabFromString(tab_name.c_str());
  // A nav-rail click on a tab with a secondary pane (including the active tab) brings a collapsed list back.
  if (state_.layout_mode == LayoutMode::Expanded &&
      ShellLayout::SidebarCollapsedAfterNavSelect(state_.sidebar_collapsed, tab) != state_.sidebar_collapsed) {
    state_.sidebar_collapsed = false;
    NotifySidebarChanged();
    DirtyNavChrome();
    RequestSyncLayout();
  }
  // On Settings (and the pages pushed from it) a tab in the bar leaves the whole stack at once, as if Settings had never
  // been opened (TODO #200); SelectNavTab then drops the rest of the tab's context.
  while (ShellLayout::SettingsTabBarShown(state_) && !state_.transient_stack.empty()) {
    PopTransient();
  }
  // A second tap on the selected "Settings" segment goes back to the Settings home, from any sub-page.
  if (tab == NavTab::Me && state_.nav_tab == NavTab::Me && state_.layout_mode == LayoutMode::Compact) {
    while (!local_back_stack_.empty()) {
      CommitDismiss(DismissTarget::LocalBack);
    }
  }
  SelectNavTab(tab);
}

void ShellHost::DismissBanner() {
  ShellFeedback::DismissBanner(state_);
  DirtyFeedback();
}

void ShellHost::DialogOk() {
  ShellFeedback::DialogOk(state_);
}

void ShellHost::DialogCancel() {
  ShellFeedback::DialogCancel(state_);
}

void ShellHost::DialogToggleCheckbox() {
  state_.dialog.checkbox_checked = !state_.dialog.checkbox_checked;
  DirtyFeedback();
}

void ShellHost::DialogToggleNote() {
  ShellFeedback::ToggleDialogNote(state_);
  DirtyFeedback();
}

void ShellHost::PinGateSubmit() {
  if (pin_gate_actions_.on_submit) {
    pin_gate_actions_.on_submit();
  }
}

// A Paste button next to the transfer-code / recovery-phrase box: iOS does not offer a paste menu in this field, so a
// long code could not be entered and the user was forced into a new account (B163). Reads the clipboard directly.
void ShellHost::PinGatePaste() {
  ui::SystemInterface* system = ui::GetSystemInterface();
  if (!system) {
    return;
  }
  ui::String text;
  system->GetClipboardText(text);
  // The link page's reply: an empty clipboard, or text holding no reply code, is said so on the page (an error line)
  // instead of nothing happening; the paste is not kept.
  if (state_.pin_gate.link_paste_mode && !state_.pin_gate.phrase_flow) {
    const char* refused = text.empty() ? "pin.link_paste_empty"
                          : FindLinkPayload(kLinkReplyTextPrefix, std::string(text.c_str(), text.size()))
                              ? nullptr
                              : "pin.link_err_unreadable";
    state_.pin_gate.error = refused != nullptr ? Tr(refused).c_str() : "";
    DataModelHost::Instance().Dirty("window", "pin_gate_error");
    if (refused != nullptr) {
      return;
    }
  } else if (text.empty()) {
    return;
  }
  // B166/B167: data-if only sets display:none, so even a hidden textarea still receives its data-value and shaping a
  // multi-KB string freezes the app. An over-long paste (a transfer code) is therefore kept OUT of the bound
  // link_payload (which the textarea renders) and stored in link_payload_full; submit reads that. A typed or
  // short-pasted 24-word phrase is small and stays in link_payload so it shows and can be corrected.
  const bool too_big = ShellLayout::PinGatePayloadTooBigToRender(state_.pin_gate.phrase_flow, text.size());
  state_.pin_gate.payload_hidden = too_big;
  state_.pin_gate.link_payload_full = too_big ? text : ui::String();
  state_.pin_gate.link_payload = too_big ? ui::String() : text;
  DataModelHost::Instance().Dirty("window", "pin_gate_link_payload");
  DataModelHost::Instance().Dirty("window", "pin_gate_payload_hidden");
}

void ShellHost::PinGateCopyOffer() {
  // The offer is a public key (M027): safe on the clipboard, in a chat, anywhere.
  ui::SystemInterface* system = ui::GetSystemInterface();
  if (!system || state_.pin_gate.link_offer_text.empty()) {
    return;
  }
  system->SetClipboardText(state_.pin_gate.link_offer_text);
  ShellFeedback::ShowToast(state_, Tr("pin.link_offer_copied"));
  DirtyFeedback();
}

void ShellHost::PinGateClearPayload() {
  state_.pin_gate.link_payload = "";
  state_.pin_gate.link_payload_full = "";
  state_.pin_gate.payload_hidden = false;
  DataModelHost::Instance().Dirty("window", "pin_gate_link_payload");
  DataModelHost::Instance().Dirty("window", "pin_gate_payload_hidden");
}

void ShellHost::PinGateCancel() {
  if (pin_gate_actions_.on_cancel) {
    pin_gate_actions_.on_cancel();
  }
}

void ShellHost::PinGateSetPin() {
  if (pin_gate_actions_.on_set_pin) {
    pin_gate_actions_.on_set_pin();
  }
}

void ShellHost::PinGateUseDefault() {
  if (pin_gate_actions_.on_use_default) {
    pin_gate_actions_.on_use_default();
  }
}

void ShellHost::PinGateIdentityNew() {
  if (pin_gate_actions_.on_identity_new) {
    pin_gate_actions_.on_identity_new();
  }
}

void ShellHost::PinGateIdentityLink() {
  if (pin_gate_actions_.on_identity_link) {
    pin_gate_actions_.on_identity_link();
  }
}

void ShellHost::PinGateIdentityPhrase() {
  if (pin_gate_actions_.on_identity_phrase) {
    pin_gate_actions_.on_identity_phrase();
  }
}

void ShellHost::PinGateUseSavedCopy() {
  if (pin_gate_actions_.on_use_saved_copy) {
    pin_gate_actions_.on_use_saved_copy();
  }
}

void ShellHost::PinGateForgotToggle() {
  if (pin_gate_actions_.on_forgot_toggle) {
    pin_gate_actions_.on_forgot_toggle();
  }
}

void ShellHost::PinGateUsePinInstead() {
  if (pin_gate_actions_.on_use_pin_instead) {
    pin_gate_actions_.on_use_pin_instead();
  }
}

void ShellHost::CallAccept() {
  if (state_.call_ring.awaiting_invite || RingTapGuarded()) {
    return; // "Incoming call, connecting…": nothing to answer yet; or the card only just came up
  }
  log().warning << "call_accept click";
  if (call_actions_.accept_incoming) {
    call_actions_.accept_incoming();
  }
}

void ShellHost::CallAcceptVoice() {
  if (state_.call_ring.awaiting_invite || RingTapGuarded()) {
    return;
  }
  log().warning << "call_accept_voice click";
  if (call_actions_.accept_incoming_voice_only) {
    call_actions_.accept_incoming_voice_only();
  }
}

void ShellHost::CallAcceptCharge() {
  if (state_.call_ring.awaiting_invite || RingTapGuarded()) {
    return;
  }
  log().warning << "call_accept_charge click";
  if (call_actions_.accept_incoming_with_charge) {
    call_actions_.accept_incoming_with_charge();
  }
}

void ShellHost::CallDecline() {
  if (state_.call_ring.awaiting_invite || RingTapGuarded()) {
    return;
  }
  if (call_actions_.decline_incoming) {
    call_actions_.decline_incoming();
  }
}

void ShellHost::CallLeave() {
  if (call_actions_.leave_active) {
    call_actions_.leave_active();
  }
}

void ShellHost::CallRetry() {
  if (call_actions_.retry_connect) {
    call_actions_.retry_connect();
  }
}

void ShellHost::CallRedial() {
  if (call_actions_.redial) {
    call_actions_.redial();
  }
}

void ShellHost::CallMute() {
  if (call_actions_.toggle_mute) {
    call_actions_.toggle_mute();
  }
}

void ShellHost::CallCamera() {
  if (call_actions_.toggle_camera) {
    call_actions_.toggle_camera();
  }
}

void ShellHost::CallSpotlightFit() {
  // The desktop, no choice made yet: each frame's shape decides (fit="auto"), so the first choice is the opposite of
  // what the picture shows now. After that, and on the phone, it toggles as before.
  if (state_.layout_mode != LayoutMode::Compact && state_.call_in_progress.spotlight_fit_auto &&
      call_actions_.spotlight_choose_fill) {
    ElementCallVideoTile* tile = SpotlitVideoTile();
    call_actions_.spotlight_choose_fill(!(tile && tile->ShowsFill()));
    return;
  }
  if (call_actions_.spotlight_toggle_fill) {
    call_actions_.spotlight_toggle_fill();
  }
}

ElementCallVideoTile* ShellHost::SpotlitVideoTile() {
  if (!context_ || context_->GetNumDocuments() == 0) {
    return nullptr;
  }
  ui::ElementDocument* doc = context_->GetDocument(0);
  // The picture filling the window first (it covers the chat's), then the chat's; a group's spotlit card, else the 1:1
  // peer's picture.
  for (const char* root_id : {"call-window-picture", "call-picture"}) {
    ui::Element* root = doc ? doc->GetElementById(root_id) : nullptr;
    if (!root || !root->IsVisible(true)) {
      continue;
    }
    ui::ElementList spotlit;
    root->GetElementsByClassName(spotlit, "shell-call-peer-card--spotlit");
    ui::Element* holder = root;
    for (ui::Element* card : spotlit) {
      if (card->IsVisible(true)) {
        holder = card;
        break;
      }
    }
    ui::ElementList tiles;
    holder->GetElementsByTagName(tiles, "call-video-tile");
    for (ui::Element* element : tiles) {
      auto* tile = dynamic_cast<ElementCallVideoTile*>(element);
      if (tile && tile->IsVisible(true) && tile->GetAttribute<ui::String>("tile", "") != "local") {
        return tile;
      }
    }
  }
  return nullptr;
}

void ShellHost::CallFlipCamera() {
  if (call_actions_.flip_camera) {
    call_actions_.flip_camera();
  }
}

void ShellHost::CallSpeaker() {
  if (call_actions_.toggle_speaker) {
    call_actions_.toggle_speaker();
  }
}

void ShellHost::CallInvite() {
  if (call_actions_.open_mid_call_invite_picker) {
    call_actions_.open_mid_call_invite_picker();
  }
}

void ShellHost::CallMinimize() {
  if (call_actions_.minimize_chrome) {
    call_actions_.minimize_chrome();
  }
}

void ShellHost::CallCardOpen(ui::Event& event) {
  // A key's click bubbles up to the card: it is the key's alone.
  for (ui::Element* node = event.GetTargetElement(); node; node = node->GetParentNode()) {
    if (node->GetTagName() == "button") {
      return;
    }
    if (node->GetId() == "call-live-card") {
      break;
    }
  }
  if (call_actions_.open_call_chat) {
    call_actions_.open_call_chat();
  }
}

void ShellHost::CallMore(ui::Event& event) {
  const ui::Element* key = nullptr;
  for (ui::Element* node = event.GetTargetElement(); node && !key; node = node->GetParentNode()) {
    key = node->GetTagName() == "button" ? node : nullptr;
  }
  std::vector<ContextMenuAction> actions = CallMoreActions(key);
  if (actions.empty()) {
    return;
  }
  ContextMenuHost::Instance().ShowActions(MenuPositionBelowEvent(event), std::move(actions));
}

std::vector<ContextMenuAction> ShellHost::CallMoreActions(const ui::Element* key) {
  const CallInProgressState& call = state_.call_in_progress;
  std::vector<ContextMenuAction> actions;
  // Only the card in the pane's slot folds; a floating card and the full-window strip show those keys themselves.
  bool in_slot = false;
  for (const ui::Element* node = key; node && !in_slot; node = node->GetParentNode()) {
    in_slot = node->GetId().rfind("pane-call-live-", 0) == 0;
  }
  if (in_slot && live_card_fit_ == CallCardFit::Folded && state_.layout_mode != LayoutMode::Compact) {
    // A pane too narrow for them folded the secondary keys into More (review F2): they are its first items, in the
    // keys' order. (The overflow key that opens this shows only while folded in the slot.)
    if (CallSlotContentNow() == CallSlotContent::Card && CallShowsVideoKey(state_, InCallChat())) {
      actions.push_back({"call_more_show_video", Tr("call.card.show_video"), nullptr, [this]() {
                           SetCallPicture(InCallChat() ? CallPicture::TwoThirds : CallPicture::FillWindow);
                         }});
    }
    if (!call.failed_kept && call.show_speaker) {
      actions.push_back({"call_more_speaker", Tr("call.control.speaker"), nullptr, [this]() { CallSpeaker(); }});
    }
    if (!call.failed_kept && call.show_camera) {
      actions.push_back({"call_more_camera", Tr(call.camera_on ? "call.control.camera_off" : "call.control.camera_on"),
                         nullptr, [this]() { CallCamera(); }});
    }
    if (!call.failed_kept && call.show_invite) {
      actions.push_back({"call_more_invite", Tr("call.card.add_people"), nullptr, [this]() { CallInvite(); }});
    }
  }
  if (call.show_make_group) {
    actions.push_back({"call_more_make_group", Tr("call.make_group"), nullptr, [this]() {
                         if (call_actions_.make_group_from_call) {
                           call_actions_.make_group_from_call();
                         }
                       }});
  }
  if (call.show_flip) {
    actions.push_back({"call_more_flip", Tr("call.control.flip"), nullptr, [this]() { CallFlipCamera(); }});
  }
  return actions;
}

void ShellHost::CallRestore() {
  if (call_actions_.restore_chrome_from_minimized) {
    call_actions_.restore_chrome_from_minimized();
  }
}

void ShellHost::CallDetails() {
  if (call_actions_.show_call_details) {
    call_actions_.show_call_details();
  }
}

void ShellHost::TitlebarMinimize() {
  DesktopWindowChrome::Minimize();
}

void ShellHost::TitlebarToggleMaximize() {
  DesktopWindowChrome::ToggleMaximize();
  state_.window_maximized = DesktopWindowChrome::IsMaximized();
  statusbar_.Dirty();
}

void ShellHost::TitlebarClose() {
  DesktopWindowChrome::Close();
}

} // namespace pbr
