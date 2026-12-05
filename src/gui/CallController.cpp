#include <stdexcept>
#include "gui/CallController.h"

#include <chrono>

#include "foundation/i18n/LocalizationService.h"
#include "lib/media/AudioSession.h"
#include "lib/live/LiveAdaptation.h"
#include "lib/media/IMediaView.h"
#include "lib/media/CameraCaptureOrientation.h"
#include "lib/media/DeviceVitals.h"
#include "lib/media/ThreadCpu.h"
#include "gui/UiFrameStats.h"
#include "gui/shell/ShellBaseHide.h"
#include "common/live/LiveHealth.h"
#include "lib/calls/CallTypes.h"
#include "lib/calls/CallHopAttachLogic.h"
#include "lib/calls/CallScreen.h"
#include "core/people/AvatarGlyph.h"
#include "core/people/ContactTypes.h"
#include "core/runtime/AppLifecycle.h"
#include "gui/CallVideoFrameWake.h"
#include "gui/CallRosterCache.h"
#include "gui/CallVideoTiles.h"
#include "foundation/platform/ui/RmlUi_Backend.h"
#include "common/runtime/AppRuntime.h"
#include "foundation/platform/CallSystemUi.h"
#include "foundation/platform/DeviceRinger.h"
#include "foundation/platform/DeviceScreenState.h"
#include "foundation/platform/IAssetLocator.h"
#include "foundation/platform/OngoingCallService.h"
#include "core/product/Platform.h"
#include "foundation/platform/PlatformLifecycleEvents.h"
#include "foundation/platform/os/OsAppState.h"
#include "foundation/platform/ILocalNotifier.h"
#include "foundation/platform/PendingNotificationTap.h"
#include "gui/CallStatusHint.h"
#include "feature/presenters/CallCardLine.h"
#include "feature/presenters/CallQualityText.h"
#include "feature/presenters/CallRingSteps.h"
#include "feature/presenters/CallRingerOutput.h"
#include "feature/presenters/CallStepScroll.h"
#include "feature/presenters/CallStoryList.h"
#include "lib/ui/ShellTypes.h"
#include "feature/calls/CallFunctionalPorts.h"
#include "lib/calls/CallLifecycleTypes.h"
#include "feature/calls/CallUiBackend.h"
#include "gui/CallChromeSync.h"
#include "gui/CallDemoScenes.h"
#include "gui/chat/MessageTimeLabel.h"
#include "core/product/DevTools.h"
#include "gui/CallMetricsTracker.h"
#include "lib/ui/CallConflictCopy.h"
#include "lib/calls/CallMediaErrorText.h"
#include "lib/ui/PaymentFeedback.h"
#include "gui/contacts/PeoplePickerNotifyPorts.h"
#include "CallVideoTileRenderer.h"
#include "gui/UserFeedback.h"

#include "lib/pricing/PricingTypes.h"

#include "common/Utilities.h"

#include <ui/Core.h>
#include <ui/base/SystemInterface.h>

#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <map>
#include <sstream>
#include <string>
#include <vector>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

CallController::CallController()
    : system_call_screen_(
          ICallSystemUi::Instance(),
          {
              .accept = [this](const std::string& call_id,
                               const bool voice_only) { (void)presenter_.Accept(voice_only, call_id); },
              .decline = [this]() { (void)presenter_.Decline(); },
              .leave = [this]() { (void)presenter_.Leave(); },
              .toggle_mute = [this]() { ToggleMute(); },
              .display_name = [this](const std::string& identity) { return CallerNameFor(identity).label; },
              .now_ms = {},
              // The ring came back from the phone's call screen, or went to it: draw it where it is now.
              .ring_moved = [this]() { Render(); },
              .screen_state = []() { return ReadDeviceScreenState(); },
              .pin_locked = [this]() { return pin_locked_ && pin_locked_(); },
              .audio_managed = [](const bool managed) { AudioSession::SetSystemManaged(managed); },
              .audio_activated = [](const bool active) { AudioSession::NotifySystemActivation(active); },
          }),
      local_hold_(LocalHoldPorts()) {
  redirectLogger("CallController");
  CallRingtone::SetRingSoundPath(IAssetLocator::Instance().Resolve("sounds/call_ring.wav"));
  // The incoming ringtone follows the phone's ringer (silent, vibrate, Do Not Disturb, volume 0); the ringback does not.
  ringtone_.SetOutputPorts(
      {.read = [this]() { return ReadRingOutput(); }, .vibrate = [](const bool on) { SetDeviceRingVibration(on); }});
  CallPresenter::Callbacks callbacks;
  callbacks.on_changed = [this]() { Render(); };
  callbacks.notify = [this](const CallNotice& notice) { ShowNotice(notice); };
  callbacks.open_group_picker = [this](const std::string& thread_id, const bool video) {
    OpenGroupCallPicker(thread_id, video);
  };
  callbacks.open_add_people = [this](const std::string& call_id) {
    if (people_picker_notify_.open_for_call_add_guest) {
      people_picker_notify_.open_for_call_add_guest(call_id);
    }
  };
  callbacks.open_make_group = [this](const std::string& call_id) {
    if (people_picker_notify_.open_for_call_make_group) {
      people_picker_notify_.open_for_call_make_group(call_id);
    }
  };
  callbacks.on_ring_started = [this](const std::string& call_id, const bool video) {
    const int64_t now = util::MonotonicNowMs();
    EmitMetrics(metrics_.NoteRing(call_id, video, now, Vitals(now)));
  };
  callbacks.on_outbound_started = [this](const std::string& call_id, const bool video) {
    const int64_t now = util::MonotonicNowMs();
    EmitMetrics(metrics_.NoteOutbound(call_id, video, now, Vitals(now)));
  };
  callbacks.on_accept = [this](const std::string& call_id, const bool voice_only) {
    metrics_.NoteAccept(call_id, voice_only, util::MonotonicNowMs());
  };
  callbacks.on_decline = [this](const std::string& call_id) { metrics_.NoteDecline(call_id); };
  callbacks.confirm_end_current_call = [](std::function<void(bool)> answer) {
    // "End and call" in the danger colour: it ends the live call (Kenneth 2026-11-09).
    UserFeedback::ConfirmDestructive(Tr("call.replace.title"), Tr("call.replace.body"), std::move(answer),
                                     Tr("call.replace.action"));
  };
  callbacks.on_hold_here = [this]() { return local_hold_.OnHold(); };
  callbacks.app_foreground = []() { return AppLifecycle::IsForeground(); };
  // The camera: the user's wish lives in the hold; the presenter only reads it and reports what closed the camera.
  callbacks.camera_wanted = [this]() { return local_hold_.WantsCameraOn(); };
  callbacks.auto_camera_on = [this]() {
    SyncLocalHold(); // the hold must know this call before it takes the wish
    local_hold_.OnAutoCameraOn(PlatformLifecycleEvents::MonoMs());
  };
  callbacks.camera_closed_by_engine = [this]() {
    local_hold_.OnCameraClosedByEngine(PlatformLifecycleEvents::MonoMs());
  };
  callbacks.camera_closed_by_policy = [this]() { local_hold_.OnCameraClosedByUs(PlatformLifecycleEvents::MonoMs()); };
  callbacks.show_current_call = [this]() {
    if (chrome_mode_ == CallChromeMode::Minimized) {
      RestoreChromeFromMinimized();
    }
  };
  presenter_.BindCallbacks(std::move(callbacks));
  // Mobile: the camera's rest and return follow the real background / return edges (CallLocalHold, B225).
  background_listener_ = AppLifecycle::AddBackgroundListener([this]() { OnAppBackground(); });
  foreground_listener_ = AppLifecycle::AddForegroundListener([this]() { OnAppForeground(); });
  entered_background_listener_ =
      PlatformLifecycleEvents::AddEnteredBackgroundListener([this]() { OnDidEnterBackground(); });
  will_enter_foreground_listener_ =
      PlatformLifecycleEvents::AddWillEnterForegroundListener([this]() { OnWillEnterForeground(); });
  did_enter_foreground_listener_ =
      PlatformLifecycleEvents::AddDidEnterForegroundListener([this]() { OnDidEnterForeground(); });
  OngoingCallService::SetHangUpHandler([this]() {
    // The screen's call, or the engine's call the screen lost: Leave takes the engine's id when it has none.
    if (OngoingCallWanted(!presenter_.ActiveCallId().empty(), EngineCallNotLeft().open)) {
      log().info << "hang up from the ongoing-call notification";
      (void)presenter_.Leave();
    }
  });
}

CallController::~CallController() {
  ReleaseScreenAwake("ended");
  AppRuntime::CancelCoordinatorTimer(ring_timer_);
  OngoingCallService::SetHangUpHandler({});
  AppLifecycle::RemoveListener(background_listener_);
  AppLifecycle::RemoveListener(foreground_listener_);
  PlatformLifecycleEvents::RemoveListener(entered_background_listener_);
  PlatformLifecycleEvents::RemoveListener(will_enter_foreground_listener_);
  PlatformLifecycleEvents::RemoveListener(did_enter_foreground_listener_);
}

EngineCall CallController::EngineCallNow() {
  auto* backend = Backend();
  return backend ? EngineCallOf(*backend->State()) : EngineCall{};
}

EngineCall CallController::EngineCallNotLeft() {
  EngineCall engine = EngineCallNow();
  if (engine.open && engine.call_id == presenter_.LeavingCallId()) {
    engine.open = false; // hung up here: its media is being stopped (the guard retries if it stays open)
  }
  return engine;
}

void CallController::SyncOngoingCall() {
  const bool screen_call = !presenter_.ActiveCallId().empty();
  const bool engine_call = EngineCallNotLeft().open;
  const bool on = OngoingCallWanted(screen_call, engine_call);
  const std::string title = on ? std::string(in_call_.phone_title.c_str()) : std::string();
  if (on == ongoing_call_on_ && title == ongoing_call_title_) {
    return;
  }
  if (on != ongoing_call_on_) {
    log().info << "ongoing call " << (on ? "on" : "off") << " screen_call=" << (screen_call ? 1 : 0)
               << " engine_call=" << (engine_call ? 1 : 0);
  }
  ongoing_call_on_ = on;
  ongoing_call_title_ = title;
  OngoingCallService::SetOngoingCall(on, title);
}

namespace {
constexpr ShareWord kScreenAwakeReasons[] = {"video_call", "ended", "hold", "no_video"};
} // namespace

void CallController::SyncScreenAwake() {
  const CallScreen& screen = presenter_.Screen();
  const std::string& call_id = presenter_.ActiveCallId();
  auto* backend = Backend();
  CallScreenAwakeFacts facts;
  facts.has_call = !call_id.empty() && call_id != presenter_.LeavingCallId();
  // A failed call's page stays up; a camera preview there must not hold the screen.
  facts.failed =
      screen.status == CallScreen::Status::CouldntConnect || screen.status == CallScreen::Status::Disconnected;
  // Not yet live: calling out / connecting.
  facts.connected = screen.status != CallScreen::Status::Calling && screen.status != CallScreen::Status::Connecting &&
                    screen.status != CallScreen::Status::SettingUpGroup &&
                    screen.status != CallScreen::Status::WaitingForMediaPath;
  facts.video_mode = screen.video;
  // The wish, not the device: while the camera waits its turn the user has already "turned it on" and the screen
  // must not go dark first (B225).
  facts.camera_on = backend && backend->Available() && local_hold_.WantsCameraOn();
  // A peer's picture on screen: a group's tiles (their live streams), else the 1:1 stage (the presenter's decision).
  facts.remote_video = in_call_.remote_video;
  if (in_call_.show_roster) {
    facts.remote_video = std::any_of(in_call_.roster.begin(), in_call_.roster.end(),
                                     [](const CallRosterParticipantState& row) { return row.has_remote_video; });
  }
  facts.on_hold = local_hold_.OnHold();
  // Ringing: an incoming call on screen, also over a live call (then the page is looked at, not held to the ear).
  facts.ringing = screen.kind == CallScreen::Kind::Ringing;
  facts.placed_here = screen.kind == CallScreen::Kind::InCall && screen.placed_here;
  SyncProximityScreenOff(CallWantsProximityScreenOff(facts));
  screen_awake_reason_ = CallScreenAwakeReason(facts);
  if (screen_awake_.Set(CallWantsScreenOn(facts), util::MonotonicNowMs())) {
    MetricsLine("screen.keep_on")
        .Add("on", screen_awake_.On())
        .Pick("reason", screen_awake_reason_, kScreenAwakeReasons)
        .Emit();
  }
}

void CallController::SyncProximityScreenOff(const bool want) {
  const int64_t now = util::MonotonicNowMs();
  if (want != proximity_wanted_) {
    proximity_wanted_ = want;
    proximity_next_ms_ = now + kProximityRecheckMs;
    SetProximityScreenOff(want);
  } else if (want && now >= proximity_next_ms_) {
    // The output route may have changed (headphones, Bluetooth): the platform re-reads it, and writes only on a change.
    proximity_next_ms_ = now + kProximityRecheckMs;
    SetProximityScreenOff(true);
  }
}

void CallController::ReleaseScreenAwake(const char* reason) {
  proximity_wanted_ = false;
  SetProximityScreenOff(false); // no call, no sensor: whatever path ends the call or the window passes here
  screen_awake_reason_ = reason;
  if (screen_awake_.ForceOff()) {
    MetricsLine("screen.keep_on").Add("on", false).Pick("reason", reason, kScreenAwakeReasons).Emit();
  }
}

CallLocalHold::Ports CallController::LocalHoldPorts() {
  CallLocalHold::Ports ports;
  ports.mic_muted = [this]() {
    auto* backend = Backend();
    return backend && backend->Available() && backend->Media().IsMuted();
  };
  ports.engine_camera_on = [this]() {
    auto* backend = Backend();
    return backend && backend->Available() && backend->Media().IsCameraEnabled();
  };
  ports.publish_hold = [this](const bool on_hold, const std::optional<bool> mute, std::function<void(Roe<void>)> done) {
    auto* backend = Backend();
    if (!backend || !backend->Available()) {
      done(Error("calls unavailable"));
      return;
    }
    backend->SetLocalOnHold(on_hold, mute, std::move(done));
  };
  ports.set_mic_muted = [this](const bool muted) {
    if (auto* backend = Backend(); backend && backend->Available()) {
      backend->SetLocalAudioMuted(muted);
    }
  };
  ports.set_camera_enabled = [this](const bool enabled, std::function<void(Roe<void>)> done) {
    auto* backend = Backend();
    if (!backend || !backend->Available()) {
      if (done) {
        done(Error("calls unavailable"));
      }
      return;
    }
    backend->SetLocalVideoEnabled(enabled, std::move(done));
  };
  ports.pause_camera = [this]() {
    if (auto* backend = Backend(); backend && backend->Available()) {
      backend->SetLocalVideoPaused(true);
    }
  };
  // The backend's reason is English technical text (the hold logged it): the user sees a plain sentence.
  ports.camera_open_failed = [this]() { presenter_.ReportCameraToggleFailed(); };
  ports.note = [](const std::string& key) { UserFeedback::Note(Tr(key)); };
  return ports;
}

void CallController::SyncLocalHold() {
  auto* backend = Backend();
  const bool in_call = backend && backend->Available() && !presenter_.ActiveCallId().empty();
  // Only phones have an inactive / background app that moves the camera; a desktop is always settled (its restore and
  // focus events are not lifecycle edges).
  const bool mobile = Platform::IsMobile();
  local_hold_.Sync({.call_id = in_call ? presenter_.ActiveCallId() : std::string(),
                    .audio_taken = in_call && AudioSession::IsInterrupted(),
                    .foreground = !mobile || AppLifecycle::IsForeground(),
                    // AppLifecycle starts visible and iOS sends no did-enter-background to a app launched in the
                    // background (a VoIP push while locked): the OS's own answer is the other half.
                    .visible = !mobile || (AppLifecycle::IsVisible() && os::AppShownNow()),
                    .open_needs_active = Platform::Detect() == PlatformKind::IOS,
                    .now_ms = util::MonotonicNowMs(),
                    .mono_ms = PlatformLifecycleEvents::MonoMs()});
}

void CallController::OnAppBackground() {
  // The app rings and the user left: the phone's call screen takes the ring now, not only at the next timer tick (a
  // UI thread paused in the background never runs it). Not IsVisible(): it clears only after this listener (Android
  // sends both at onPause, and only Android has the phone's call screen).
  system_call_screen_.Reevaluate(false);
  if (Platform::IsMobile()) {
    local_hold_.OnInactive(); // lock-screen flicker, Control Center, a banner, Face ID: the camera stays as it is
  }
}

void CallController::OnAppForeground() {
  // The call may have ended while in the background: write the current wanted value once, whatever was compared last.
  SetProximityScreenOff(proximity_wanted_);
  // Back in front with the phone's call screen ringing for us: its settle time counts from now (the timer hands over).
  system_call_screen_.Reevaluate(AppLifecycle::IsVisible());
}

void CallController::OnDidEnterBackground() {
  if (!Platform::IsMobile()) {
    return;
  }
  // The callback is the one place that runs in the background: the camera rests here, not at a later tick.
  // The background flag first: a tick that read the gate as expired would open the device on the way out.
  local_hold_.OnEnteredBackground(PlatformLifecycleEvents::MonoMs());
  SyncLocalHold();
}

void CallController::OnWillEnterForeground() {
  if (Platform::IsMobile()) {
    local_hold_.OnWillEnterForeground();
  }
}

void CallController::OnDidEnterForeground() {
  if (Platform::IsMobile()) {
    local_hold_.OnActive(PlatformLifecycleEvents::MonoMs());
  }
}

namespace {

/** One key for an avatar written into the call page's markup: a change remounts it. */
std::string AvatarKey(const bool group, const bool has_avatar, const ui::String& src, const ui::String& letter,
                      const int tone) {
  return std::string(group ? "g" : "p") + (has_avatar ? std::string(src.c_str()) : std::string(letter.c_str())) + "|" +
         std::to_string(tone);
}

/** The ring page's three bound lines and our own avatar: a change dirties them. */
std::string RingStepsKey(const CallRingState& ring) {
  return std::string(ring.step1.c_str()) + "|" + ring.step2.c_str() + "|" + ring.step3.c_str() + "|" +
         (ring.step2_current ? "c" : "-") + (ring.step3_done ? "d" : "-") + (ring.show_steps ? "s" : "-") + "|" +
         AvatarKey(false, ring.self_has_avatar, ring.self_avatar_src, ring.self_avatar_letter, ring.self_avatar_tone);
}

/** What the story page writes into its markup: the row count, the lead rows and the spark's side (the list's shape).
 *  Which row is reached, the words and the scroll are bound and not part of it. */
std::string StoryShapeKey(const CallInProgressState& in_call) {
  std::string key = std::to_string(in_call.story_step_count) + (in_call.story_inbound ? "in" : "out");
  for (const std::string& line : in_call.story_lead) {
    key += "|" + line;
  }
  return key;
}

std::string RosterKey(const std::vector<CallRosterParticipantState>& roster) {
  std::string key;
  for (const CallRosterParticipantState& p : roster) {
    key += std::string(p.name.c_str()) + "|" + p.stream_id.c_str() + "|" + (p.audio_muted ? "m" : "-") +
           (p.video_enabled ? "v" : "-") + (p.has_remote_video ? "r" : "-") + (p.on_hold ? "h" : "-") +
           (p.video_paused ? "p" : "-") + (p.reconnecting ? "c" : "-") + (p.camera_resuming ? "w" : "-") +
           (p.guest ? "g" : "-") + (p.avatar_unknown ? "u" : "-") +
           AvatarKey(false, p.has_avatar, p.avatar_src, p.avatar_letter, p.avatar_tone) + ";";
  }
  return key;
}

/** The rows whose speaking ring is on, in one key (kept out of RosterKey: a ring change dirties only the rows). */
std::string SpeakingKey(const std::vector<CallRosterParticipantState>& roster) {
  std::string key;
  for (const CallRosterParticipantState& p : roster) {
    if (p.speaking) {
      key += std::string(p.stream_id.c_str()) + ";";
    }
  }
  return key;
}

/** V062: the guest rows' words and buttons in one key (they are written into the markup: a change remounts). */
std::string GuestActionsKey(const std::vector<CallGuestActionState>& rows) {
  std::string key;
  for (const CallGuestActionState& row : rows) {
    key += std::string(row.identity.c_str()) + "|" + row.line.c_str() + "|" + row.add_to_group_label.c_str() + "|" +
           (row.can_remove ? "r" : "-") + ";";
  }
  return key;
}

CallChromeLayer CaptureCallChrome(const CallRingState& ring, const CallInProgressState& in_call, const bool phone) {
  return {
      .ring_active = ring.active,
      .in_call_active = in_call.active,
      .ring_pulse = ring.pulse,
      .in_call_muted = in_call.muted,
      .in_call_camera_on = in_call.camera_on,
      .in_call_camera_front = in_call.camera_front,
      .in_call_camera_resuming = in_call.camera_resuming,
      .in_call_video_paused = in_call.video_paused,
      .in_call_speaker_on = in_call.speaker_on,
      .in_call_stage_visible = in_call.stage_visible,
      .in_call_remote_video = in_call.remote_video,
      .in_call_local_preview = in_call.local_preview,
      .ring_conflict = ring.conflict,
      .ring_show_pricing = ring.show_pricing,
      .ring_accept_charge_enabled = ring.accept_charge_enabled,
      .ring_call_id = ring.call_id.c_str(),
      .in_call_id = in_call.call_id.c_str(),
      .in_call_subtitle = in_call.subtitle.c_str(),
      .in_call_subtitle_warning = in_call.subtitle_warning,
      .in_call_thread_id = in_call.thread_id.c_str(),
      .in_call_card_status = in_call.card_status.c_str(),
      .in_call_card_note = in_call.card_note.c_str(),
      .in_call_card_dim = in_call.card_dim,
      .ring_caller_label = ring.caller_label.c_str(),
      .ring_media_label = ring.media_label.c_str(),
      .ring_eyebrow = ring.eyebrow.c_str(),
      .ring_conflict_hint = ring.conflict_hint.c_str(),
      .ring_guest_hint = ring.guest_hint.c_str(),
      .ring_accept_label = ring.accept_label.c_str(),
      .ring_voice_answer_label = ring.voice_answer_label.c_str(),
      .ring_decline_label = ring.decline_label.c_str(),
      .ring_pricing_label = ring.pricing_label.c_str(),
      .ring_accept_charge_label = ring.accept_charge_label.c_str(),
      .ring_accept_charge_hint = ring.accept_charge_hint.c_str(),
      .ring_accept_short = ring.accept_short.c_str(),
      .ring_voice_short = ring.voice_short.c_str(),
      .in_call_title = in_call.title.c_str(),
      .in_call_mic_level = in_call.mic_level,
      .in_call_peer_level = in_call.peer_level,
      .in_call_mic_hint = in_call.mic_hint.c_str(),
      .in_call_peer_hint = in_call.peer_hint.c_str(),
      .in_call_elapsed = in_call.elapsed.c_str(),
      .in_call_peer_label = in_call.peer_label.c_str(),
      .in_call_remote_placeholder = in_call.remote_placeholder.c_str(),
      .in_call_show_roster = in_call.show_roster,
      .in_call_show_invite = in_call.show_invite,
      .in_call_show_make_group = in_call.show_make_group,
      .in_call_group_invite = in_call.group_invite_text.c_str(),
      .in_call_guests = GuestActionsKey(in_call.guest_actions),
      .in_call_show_retry = in_call.show_retry,
      .in_call_calling = in_call.calling,
      .in_call_show_speaker = in_call.show_speaker,
      .in_call_show_camera = in_call.show_camera,
      .in_call_show_flip = in_call.show_flip,
      .in_call_participant_count = in_call.participant_count,
      .in_call_status_hint = in_call.status_hint.c_str(),
      .in_call_mode = in_call.mode,
      .in_call_spotlight = in_call.spotlight_stream.c_str(),
      .in_call_spotlight_fill = in_call.spotlight_fill,
      .in_call_spotlight_fit_auto = in_call.spotlight_fit_auto,
      .in_call_minimized_side = in_call.minimized_side,
      .in_call_minimized_y_permille = in_call.minimized_y_permille,
      .in_call_minimized_tucked = in_call.minimized_tucked,
      .in_call_quality_bars = in_call.quality_bars,
      .in_call_quality_ok = in_call.quality_ok,
      .in_call_quality_warn = in_call.quality_warn,
      .in_call_quality_error = in_call.quality_error,
      .in_call_quality_label = in_call.quality_label.c_str(),
      .in_call_quality_hint = in_call.quality_hint.c_str(),
      .in_call_show_debug_subtitle = in_call.show_debug_subtitle,
      .in_call_debug_subtitle = in_call.debug_subtitle.c_str(),
      .in_call_roster = RosterKey(in_call.roster),
      .in_call_speaking = SpeakingKey(in_call.roster), // the phone's tiles and the desktop's cards both ring
      .phone = phone,
      .ring_phone_title = ring.phone_title.c_str(),
      .ring_phone_subtitle = ring.phone_subtitle.c_str(),
      .ring_avatar = AvatarKey(ring.group, ring.has_avatar, ring.avatar_src, ring.avatar_letter, ring.avatar_tone),
      .ring_awaiting_invite = ring.awaiting_invite,
      .ring_caller_unknown = ring.caller_unknown,
      .ring_group = ring.group,
      .ring_video_allowed = ring.video_allowed,
      .ring_steps = RingStepsKey(ring),
      .in_call_phone_title = in_call.phone_title.c_str(),
      .in_call_video = in_call.video,
      .in_call_avatars = AvatarKey(false, in_call.peer_has_avatar, in_call.peer_avatar_src, in_call.peer_avatar_letter,
                                   in_call.peer_avatar_tone) +
                         (in_call.peer_unknown ? "u" : "-") +
                         AvatarKey(false, in_call.self_has_avatar, in_call.self_avatar_src, in_call.self_avatar_letter,
                                   in_call.self_avatar_tone),
      .in_call_phone_failed = in_call.phone_failed,
      .in_call_failed_text = in_call.failed_text.c_str(),
      .in_call_offer_redial = in_call.offer_redial,
      .in_call_failed_kept = in_call.failed_kept,
      .in_call_story_active = in_call.story_active,
      .in_call_story_stage = in_call.story_stage,
      .in_call_story_steps = std::string(in_call.story_step1.c_str()) + "|" + in_call.story_step2.c_str() + "|" +
                             in_call.story_step3.c_str() + std::string("|") + in_call.story_step4.c_str() + "|" +
                             in_call.story_step5.c_str(),
      .in_call_story_scroll = std::string(in_call.story_offset.c_str()) + "|" + in_call.story_clip.c_str(),
      .in_call_story_shape = StoryShapeKey(in_call),
      .in_call_story_sheet_open = in_call.story_sheet_open,
      .in_call_story_lines = in_call.story_lines,
      .in_call_story_how = in_call.story_how.c_str(),
      .in_call_result_text = in_call.result_text.c_str(),
      .in_call_result_fading = in_call.result_fading,
      .in_call_signal_shown = in_call.signal_shown,
      .in_call_signal_bars = in_call.signal_bars,
      .in_call_signal_tone = in_call.signal_tone,
      .in_call_signal_word = in_call.signal_word.c_str(),
      .in_call_notice_text = in_call.notice_text.c_str(),
      .in_call_notice_fading = in_call.notice_fading,
      .in_call_reconnect_text = in_call.reconnect_text.c_str(),
      .in_call_reconnect_ok = in_call.reconnect_ok,
      .in_call_reconnect_fading = in_call.reconnect_fading,
      .in_call_reconnect_dim = in_call.reconnect_dim,
  };
}

/** "1.8" from tenths of a second. */
std::string FormatTenths(const int64_t tenths) {
  return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10);
}

int QuantizeAudioLevel(float level) {
  if (level < 0.008f) {
    return 0;
  }
  if (level < 0.03f) {
    return 1;
  }
  if (level < 0.08f) {
    return 2;
  }
  if (level < 0.18f) {
    return 3;
  }
  if (level < 0.35f) {
    return 4;
  }
  return 5;
}

std::string LevelHint(int level, bool remote, bool muted) {
  if (muted && !remote) {
    return Tr("call.level.muted");
  }
  if (level <= 0) {
    return remote ? Tr("call.level.quiet") : Tr("call.level.silent");
  }
  if (level <= 2) {
    return Tr("call.level.speaking");
  }
  return Tr("call.level.loud");
}

/** UI demo only: a stand-in camera picture (the simulator has none), a top-to-bottom blend of two colours. */
CallVideoTileRenderer::Frame DemoCameraFrame(const uint64_t seq, const uint8_t top[3], const uint8_t bottom[3]) {
  CallVideoTileRenderer::Frame frame;
  frame.width = 90;
  frame.height = 160;
  frame.seq = seq;
  frame.rgba.resize(static_cast<size_t>(frame.width) * frame.height * 4);
  for (int y = 0; y < frame.height; ++y) {
    for (int x = 0; x < frame.width; ++x) {
      uint8_t* px = &frame.rgba[(static_cast<size_t>(y) * frame.width + x) * 4];
      for (int c = 0; c < 3; ++c) {
        px[c] = static_cast<uint8_t>(top[c] + (bottom[c] - top[c]) * y / (frame.height - 1));
      }
      px[3] = 255;
    }
  }
  return frame;
}

std::string ComposeP2pStatusHint(bool missing_mic, bool seed_unreachable) {
  std::string hint;
  for (const char* key : P2pStatusHintKeys(missing_mic, seed_unreachable)) {
    const std::string line = Tr(key);
    if (line.empty()) {
      continue;
    }
    if (!hint.empty()) {
      hint += " ";
    }
    hint += line;
  }
  return hint;
}

std::string ComposeGroupCallStatusHint() {
  return Tr("call.hint.group_media");
}

/** The remote stage's words where there is no picture ("": none). */
const char* PlaceholderKey(const CallStagePlaceholder placeholder) {
  switch (placeholder) {
    case CallStagePlaceholder::StartingVideo:
      return "call.placeholder.starting_video";
    case CallStagePlaceholder::CameraOff:
      return "call.placeholder.camera_off";
    case CallStagePlaceholder::CameraPaused:
      return "call.placeholder.camera_paused";
    case CallStagePlaceholder::None:
      break;
  }
  return "";
}

} // namespace

void CallController::BindCallPorts(CallFunctionalPorts ports) {
  call_ports_ = ports;
  presenter_.BindPorts(std::move(ports));
}

void CallController::BindShellCallChrome(ShellCallChromePorts ports) {
  shell_call_chrome_ = std::move(ports);
}

void CallController::BindPeerLinkRefresh(std::function<void()> callback) {
  peer_link_refresh_ = std::move(callback);
}

void CallController::BindOpenThread(std::function<void(const std::string& thread_id)> callback) {
  open_thread_ = std::move(callback);
}

void CallController::BindThreadExists(std::function<bool(const std::string& thread_id)> callback) {
  thread_exists_ = std::move(callback);
}

void CallController::BindPinLocked(std::function<bool()> pin_locked) {
  pin_locked_ = std::move(pin_locked);
}

void CallController::BindCallUiShown(std::function<void()> callback) {
  call_ui_shown_ = std::move(callback);
}

void CallController::BindPeoplePickerNotify(PeoplePickerNotifyPorts ports) {
  people_picker_notify_ = std::move(ports);
}

CallUiBackend* CallController::Backend() {
  return presenter_.Backend();
}

void CallController::BindToMessaging() {
  presenter_.BindToMessaging();
}

void CallController::Tick() {
  if constexpr (kUiDemoBuild) {
    if (RenderDemoScene(util::MonotonicNowMs())) {
      return; // the demo app's scripted call (PP_DEMO_CALL) stands in for the presenter
    }
  }
  presenter_.Tick();     // expired rings; the in-call screen (Calling… / timer / levels) every frame
  GuardCallUiAttach();   // after the refresh: a call the screen still lost is the guard's
  StepWakePlaceholder(); // before the ring's pulse / ringtone below: it may start or end the ring page
  const int64_t now = util::MonotonicNowMs();
  // The phone ring page has no pulse of its own (no dirty, no forced frame), but its pair's spark is an RCSS animation
  // that runs continuously while the page is up, so the 1:1 phone ring page redraws at the display rate (at most the
  // ring's 60 s; the owner accepted that cost).
  if (ring_.active && !phone_layout_) {
    if (now - last_pulse_toggle_ms_ >= 600) {
      ring_.pulse = !ring_.pulse;
      last_pulse_toggle_ms_ = now;
      SyncShellState();
    }
  }
  if (ring_.active && shell_call_chrome_.call_page_height_dp &&
      shell_call_chrome_.call_page_height_dp() != ring_page_height_dp_) {
    // A rotation / resize / safe-area change: the room for the three lines is decided again (no work otherwise).
    const bool before = ring_.show_steps;
    FillRingShowSteps();
    if (ring_.show_steps != before) {
      SyncShellState();
    }
  }
  SyncRingtone();
  SyncLocalHold();
  SyncOngoingCall();
  SyncScreenAwake();
  EndDisconnectedCall(now);
  if (metrics_.Tracking()) {
    auto* backend = Backend();
    const bool call_live = (ring_.active && !ring_.awaiting_invite) || !presenter_.ActiveCallId().empty() ||
                           (backend && backend->Available() && backend->Phase() != CallPhase::Idle);
    EmitMetrics(metrics_.Tick(call_live, now, Vitals(now)));
    EmitPerfThreads(now);
  } else {
    perf_sample_ms_ = 0;
    perf_thread_cpu_.clear();
  }
  // UI-stuck probe only while a call is tracked (a thread posting a ping every 500 ms).
  if (metrics_.Tracking() && !ui_probe_.Running()) {
    ui_probe_.Start([](std::function<void()> task) { AppRuntime::PostUI(std::move(task)); },
                    [this](int64_t latency_ms) { EmitMetrics(metrics_.NoteUiLatency(latency_ms)); });
  } else if (!metrics_.Tracking() && ui_probe_.Running()) {
    ui_probe_.Stop();
  }
}

void CallController::BindVideoFrameWake(IMediaView& media) {
  if (video_wake_bound_ == &media) {
    return;
  }
  video_wake_bound_ = &media;
  // Any thread (the camera's, a decoder's): a new frame to draw. Nothing else wakes the frame loop for it. At most
  // one wake per frame at 15 fps; a frame held back in a window is woken for when it ends (a coordinator one-shot
  // that holds only the gate, never this controller).
  auto gate = CallVideoFrameWake::Create([] { return CallVideoFrameWake::SteadyNowMs(); },
                                         [](const int64_t delay_ms, std::function<void()> fire) {
                                           AppRuntime::ScheduleCoordinatorOneShot(std::chrono::milliseconds(delay_ms),
                                                                                  std::move(fire));
                                         },
                                         [] {
                                           UiCostCounters::Instance().AddVideoWake();
                                           Backend::RequestForceFrame();
                                         });
  media.SetOnVideoFrame([gate = std::move(gate)]() { gate->OnFrame(); });
}

const DeviceVitals& CallController::Vitals(const int64_t now_ms) {
  // UIDevice / getrusage: every couple of seconds is plenty for power and thermal trends.
  if (vitals_read_ms_ == 0 || now_ms - vitals_read_ms_ >= 2000) {
    vitals_ = ReadDeviceVitals();
    vitals_read_ms_ = now_ms;
  }
  return vitals_;
}

void CallController::EmitPerfThreads(const int64_t now_ms) {
  constexpr int64_t kPerfIntervalMs = 10000;
  if (perf_sample_ms_ != 0 && now_ms - perf_sample_ms_ < kPerfIntervalMs) {
    return;
  }
  const DeviceVitals vitals = ReadDeviceVitals();
  const std::vector<ThreadCpuSample> threads = ReadThreadCpu();
  const auto top = TopThreadCpuDeltas(threads, perf_thread_cpu_, 8);
  const auto top_raw = TopThreadCpuDeltasByOwnName(threads, perf_thread_cpu_raw_, 12);
  const double prev_proc_cpu_s = perf_proc_cpu_s_;
  const int64_t prev_sample_ms = perf_sample_ms_;
  perf_proc_cpu_s_ = vitals.cpu_s;
  perf_sample_ms_ = now_ms;
  const UiFrameTotals frames = UiFrameStats::TakeAndReset();
  const UiCostTotals cost = UiCostCounters::Instance().TakeAndReset();
  const long long force_frame_requests = Backend::TakeForceFrameRequests();
  const Backend::ProcessEventsCounts pe = Backend::TakeProcessEventsCounts();
  if (prev_sample_ms == 0) {
    return; // the first sample only sets the baseline
  }
  static constexpr ShareWord kKeys[] = {"t1", "t2", "t3", "t4", "t5", "t6", "t7", "t8"};
  static constexpr ShareWord kMsKeys[] = {"t1_ms", "t2_ms", "t3_ms", "t4_ms", "t5_ms", "t6_ms", "t7_ms", "t8_ms"};
  MetricsLine line("perf.threads");
  line.Add("interval_ms", now_ms - prev_sample_ms)
      .Add("proc_cpu_ms",
           (vitals.cpu_s >= 0 && prev_proc_cpu_s >= 0) ? (vitals.cpu_s - prev_proc_cpu_s) * 1000.0 : -1.0)
      .Add("thermal", vitals.thermal)
      .Add("battery", vitals.battery_pct)
      .Add("charging", vitals.charging)
      .Add("video_on", camera_engine_on_)
      .Add("remote_video", in_call_.remote_video)
      .Add("frames", frames.frames)
      .Add("layout_ms", static_cast<double>(frames.layout_us) / 1000.0)
      .Add("render_ms", static_cast<double>(frames.render_us) / 1000.0)
      .Add("call_tick_ms", static_cast<double>(cost.call_tick_us) / 1000.0)
      .Add("chat_update_ms", static_cast<double>(cost.chat_update_us) / 1000.0)
      .Add("shell_update_ms", static_cast<double>(cost.shell_update_us) / 1000.0)
      .Add("ctx_update_ms", static_cast<double>(cost.ctx_update_us) / 1000.0)
      .Add("roster_ms", static_cast<double>(cost.roster_us) / 1000.0)
      .Add("tiles_ms", static_cast<double>(cost.tiles_us) / 1000.0)
      .Add("roster_builds", cost.roster_builds)
      .Add("icon_lookups", cost.icon_lookups)
      .Add("frame_copies", cost.frame_copies)
      .Add("frame_copies_stale", cost.frame_copies_stale)
      .Add("video_wakes", cost.video_wakes)
      .Add("chrome_force_frames_remount", cost.chrome_force_frames_remount)
      .Add("chrome_force_frames_dirty", cost.chrome_force_frames_dirty)
      .Add("chrome_force_frames_parts", cost.chrome_force_frames_parts)
      .Add("chrome_force_frames_levels", cost.chrome_force_frames_levels)
      .Add("ui_tasks", cost.ui_tasks)
      .Add("loops", cost.loops)
      .Add("force_frame_requests", static_cast<int64_t>(force_frame_requests))
      .Add("pe_flag", static_cast<int64_t>(pe.flag))
      .Add("pe_event_first", static_cast<int64_t>(pe.event_first))
      .Add("pe_event_waited", static_cast<int64_t>(pe.event_waited))
      .Add("pe_timeout", static_cast<int64_t>(pe.timeout))
      .Add("pe_flag_waited", static_cast<int64_t>(pe.flag_waited))
      .Add("pe_wake_swallowed", static_cast<int64_t>(pe.wake_swallowed))
      .Add("base_hidden", ShellBaseHide::Hidden());
  for (size_t i = 0; i < top.size(); ++i) {
    line.Pick(kKeys[i], top[i].name, kKnownThreadNames).Add(kMsKeys[i], top[i].ms);
  }
  line.Emit();
  // Every thread by its own name (network, worker pools, system queues) — the developer log only, which is
  // never uploaded; the shareable line above folds unknown names into "other".
  std::ostringstream raw;
  raw << "perf.threads.raw interval_ms=" << (now_ms - prev_sample_ms) << " threads=" << threads.size();
  for (const ThreadCpuDelta& t : top_raw) {
    raw << ' ' << t.name << '=' << static_cast<int64_t>(t.ms + 0.5);
  }
  log().info << raw.str();
}

void CallController::EmitMetrics(const std::vector<ShareableLine>& lines) {
  for (const ShareableLine& line : lines) {
    line.Emit();
  }
}

void CallController::OnCallWake() {
  presenter_.OnCallWake();
}

void CallController::OnMessagingReady() {
  system_call_screen_.OnMessagingReady();
  presenter_.NoteMessagingReady(); // the vault is unlocked: the connecting page's no-ring clock starts
}

void CallController::StepWakePlaceholder() {
  // Read here (not the last Render's): before the vault is unlocked nothing has rendered yet.
  phone_layout_ = shell_call_chrome_.phone_layout && shell_call_chrome_.phone_layout();
  const CallPresenter::WakeStep step = presenter_.StepWakePlaceholder(phone_layout_);
  if (step.ring == CallPresenter::WakeRing::Show) {
    if (!ring_.awaiting_invite) {
      RenderAwaitingRing();
    } else {
      // The page is up: once the vault unlocks our own avatar can be read; it replaces the letter in place. Only
      // when the identity changed: reading the avatar is disk I/O, not for every frame.
      if (ring_self_watch_.Changed(LocalIdentity())) {
        FillRingSelfAvatar();
        SyncShellState();
      }
    }
  } else if (step.ring == CallPresenter::WakeRing::Clear && ring_.awaiting_invite) {
    ClearRing();
    SyncShellState();
  }
  if (step.outcome != CallWakePlaceholder::Outcome::None) {
    EmitWakeRingMetric(step);
  }
}

void CallController::RenderAwaitingRing() {
  const CallScreen no_call; // no conflict, no price, voice: the plain Accept / Decline words
  const CallConflictCopy copy = MakeCallConflictCopy(false, {});
  ring_ = {};
  ring_.active = true;
  ring_.awaiting_invite = true;
  ring_.accept_label = copy.accept_label;
  ring_.decline_label = copy.decline_label;
  FillRingAnswerLabels(no_call);
  ring_.phone_title = Tr("call.ring.awaiting.name").c_str();
  ring_.avatar_letter = ""; // the blank default avatar, no "?"
  FillRingSteps(true, "", CallRingMedia::Unknown);
  FillRingSelfAvatar();
  FillRingShowSteps();
  SyncShellState();
  SyncRingtone();
}

void CallController::EmitWakeRingMetric(const CallPresenter::WakeStep& view) {
  MetricsLine line("call.wake_ring");
  line.Add("outcome", CallWakePlaceholder::OutcomeWord(view.outcome));
  line.Add("shown_ms", view.shown_ms);
  if (view.ready_ms) {
    line.Add("ready_ms", *view.ready_ms);
  }
  line.Emit();
}

void CallController::ClearRing() {
  ring_ = {};
  ringtone_.Stop();
}

void CallController::PrepareForShutdown() {
  ReleaseScreenAwake("ended"); // the window is still up: the OS's sleep comes back before SDL quits
  if (!AppRuntime::CurrentlyOnUI()) {
    log().warning << "PrepareForShutdown off UI thread";
  }
  ring_ = {};
  ui_probe_.Stop();
  AppRuntime::CancelCoordinatorTimer(ring_timer_);
  ring_timer_ = 0;
  // Budgeted join before SDL_Quit — do not hang product quit on SDL device close.
  if (!ringtone_.StopAndJoin(CallRingtone::kDefaultShutdownJoinBudget)) {
    log().warning << "PrepareForShutdown: ringtone join budget exceeded — detached";
  }
  if (!ringback_.StopAndJoin(CallRingtone::kDefaultShutdownJoinBudget)) {
    log().warning << "PrepareForShutdown: ringback join budget exceeded — detached";
  }
}

void CallController::ClearInCall() {
  chrome_mode_ = CallChromeMode::Expanded;
  restore_mode_ = CallChromeMode::Expanded;
  minimized_side_ = 0;
  minimized_y_permille_ = 0;
  minimized_tucked_ = false;
  chrome_mode_call_id_.clear();
  last_media_health_log_ms_ = 0;
  last_debug_subtitle_ = {};
  audio_fault_gate_.Reset();
  last_story_notice_ = CallStoryNotice::None;
  story_sheet_open_ = false;
  group_titles_.clear();
  roster_cache_.Clear();
  in_call_ = {};
  CallVideoTileRenderer::Instance().Clear();
}

void CallController::HideInCallChrome() {
  in_call_ = {};
  CallVideoTileRenderer::Instance().Clear();
}

void CallController::ApplyChromeModeToState(CallInProgressState& in_call) {
  in_call.mode = chrome_mode_;
  in_call.mode_str = CallChromeModeName(chrome_mode_);
  in_call.minimized_side = minimized_side_;
  in_call.minimized_y_permille = minimized_y_permille_;
  in_call.minimized_tucked = minimized_tucked_;
}

void CallController::SetChromeMode(CallChromeMode mode) {
  if (!AppRuntime::CurrentlyOnUI()) {
    AppRuntime::PostUI([this, mode]() { SetChromeMode(mode); });
    return;
  }
  if (in_call_.failed_kept) {
    return; // the kept failed page has no call to shrink to the chip (the page's pull-down lands here too)
  }
  if (mode == CallChromeMode::Minimized) {
    if (chrome_mode_ != CallChromeMode::Minimized) {
      restore_mode_ = chrome_mode_ == CallChromeMode::Immersive ? CallChromeMode::Immersive : CallChromeMode::Expanded;
    }
  } else {
    restore_mode_ = mode;
  }
  if (chrome_mode_ == mode) {
    return;
  }
  chrome_mode_ = mode;
  if (in_call_.active) {
    chrome_mode_call_id_ = in_call_.call_id.c_str();
    ApplyChromeModeToState(in_call_);
    SyncShellState();
  }
}

void CallController::MinimizeChrome() {
  SetChromeMode(CallChromeMode::Minimized);
}

void CallController::ApplySpotlightToState(CallInProgressState& in_call) {
  const std::string spotlit = ResolveCallSpotlight(in_call.roster, in_call.show_roster, spotlight_choice_);
  if (!spotlight_choice_.stream.empty() && spotlit != spotlight_choice_.stream) {
    spotlight_choice_.stream.clear(); // they left the call
  }
  in_call.spotlight_stream = spotlit.c_str();
  in_call.spotlight_fill = spotlight_fill_;
  in_call.spotlight_fit_auto = spotlight_fit_auto_;
  for (CallRosterParticipantState& row : in_call.roster) {
    row.speaking =
        std::binary_search(speaking_shown_.begin(), speaking_shown_.end(), std::string(row.stream_id.c_str()));
  }
  in_call.spotlight_rows.clear();
  in_call.strip_rows.clear();
  if (!spotlit.empty()) {
    for (const CallRosterParticipantState& row : in_call.roster) {
      (spotlit == row.stream_id.c_str() ? in_call.spotlight_rows : in_call.strip_rows).push_back(row);
    }
  }
}

void CallController::SpotlightParticipant(const std::string& stream_id) {
  if (!AppRuntime::CurrentlyOnUI()) {
    AppRuntime::PostUI([this, stream_id]() { SpotlightParticipant(stream_id); });
    return;
  }
  spotlight_choice_.stream = stream_id;
  spotlight_choice_.grid = false;
  spotlight_fill_ = true;
  spotlight_fit_auto_ = true;
  ResyncSpotlight();
}

void CallController::SpotlightGrid() {
  if (!AppRuntime::CurrentlyOnUI()) {
    AppRuntime::PostUI([this]() { SpotlightGrid(); });
    return;
  }
  spotlight_choice_ = {.grid = true};
  ResyncSpotlight();
}

void CallController::ToggleSpotlightFill() {
  if (!AppRuntime::CurrentlyOnUI()) {
    AppRuntime::PostUI([this]() { ToggleSpotlightFill(); });
    return;
  }
  spotlight_fill_ = !spotlight_fill_;
  spotlight_fit_auto_ = false;
  ResyncSpotlight();
}

void CallController::ChooseSpotlightFill(const bool fill) {
  if (!AppRuntime::CurrentlyOnUI()) {
    AppRuntime::PostUI([this, fill]() { ChooseSpotlightFill(fill); });
    return;
  }
  spotlight_fill_ = fill;
  spotlight_fit_auto_ = false;
  ResyncSpotlight();
}

void CallController::NoteActiveSpeaker(const MediaEngineHealth& engine, const float self_level, const int64_t now_ms) {
  if (!in_call_.show_roster) {
    return; // 1:1: the peer is spotlit anyway
  }
  std::vector<std::pair<std::string, float>> levels;
  levels.reserve(engine.streams.size());
  for (const MediaStreamHealth& stream : engine.streams) {
    levels.emplace_back(std::to_string(stream.stream_id), stream.peak_level);
  }
  active_speaker_.Update(levels, now_ms); // keeps the debounce; the spotlight no longer follows it (V069)

  // The speaking rings: the others by their streams, we by our microphone. A change shows at most every
  // kSpeakingRingRefreshMs; it dirties the rows only (CallChromeSync).
  if (self_level >= CallActiveSpeaker::kSpeakingLevel) {
    self_heard_ms_ = now_ms;
  }
  std::vector<std::string> speaking = active_speaker_.Speaking(now_ms);
  if (self_heard_ms_ != 0 && now_ms - self_heard_ms_ <= CallActiveSpeaker::kSpeakingRingMs) {
    for (const CallRosterParticipantState& row : in_call_.roster) {
      if (row.is_local) {
        speaking.emplace_back(row.stream_id.c_str());
      }
    }
    std::sort(speaking.begin(), speaking.end());
  }
  bool rings_changed = false;
  if (speaking != speaking_shown_ && now_ms - speaking_shown_ms_ >= kSpeakingRingRefreshMs) {
    speaking_shown_ = std::move(speaking);
    speaking_shown_ms_ = now_ms;
    rings_changed = true;
  }
  if (rings_changed) {
    ApplySpotlightToState(in_call_); // the render's SyncShellState pushes it
  }
}

void CallController::ResyncSpotlight() {
  if (in_call_.active) {
    ApplySpotlightToState(in_call_);
    SyncShellState();
  }
}

void CallController::RestoreChromeFromMinimized() {
  SetChromeMode(restore_mode_ == CallChromeMode::Immersive ? CallChromeMode::Immersive : CallChromeMode::Expanded);
}

void CallController::SetMinimizedPlace(int side, int y_permille, bool tucked) {
  if (!AppRuntime::CurrentlyOnUI()) {
    AppRuntime::PostUI([this, side, y_permille, tucked]() { SetMinimizedPlace(side, y_permille, tucked); });
    return;
  }
  const int clamped_side = std::clamp(side, 0, 2);
  const int clamped_y = clamped_side == 0 ? 0 : std::clamp(y_permille, 0, 1000);
  const bool clamped_tucked = tucked && clamped_side != 0;
  if (minimized_side_ == clamped_side && minimized_y_permille_ == clamped_y && minimized_tucked_ == clamped_tucked) {
    return;
  }
  minimized_side_ = clamped_side;
  minimized_y_permille_ = clamped_y;
  minimized_tucked_ = clamped_tucked;
  if (in_call_.active) {
    in_call_.minimized_side = minimized_side_;
    in_call_.minimized_y_permille = minimized_y_permille_;
    in_call_.minimized_tucked = minimized_tucked_;
    SyncShellState();
  }
}

void CallController::SyncShellState() {
  if (!AppRuntime::CurrentlyOnUI()) {
    AppRuntime::PostUI([this]() { SyncShellState(); });
    return;
  }
  // Every call screen of the app passes here: tell once when one comes up, whether or not the chrome gate lets a
  // snapshot through below.
  // Two edges, so a ring over a call, or a ring replacing a kept failed page, is an appearance too (the listener's
  // close is idempotent: an extra notification, e.g. on answer, changes nothing).
  const bool ring_turned_on = ring_.active && !ring_ui_visible_;
  const bool call_turned_on = in_call_.active && !in_call_ui_visible_;
  ring_ui_visible_ = ring_.active;
  in_call_ui_visible_ = in_call_.active;
  if ((ring_turned_on || call_turned_on) && call_ui_shown_) {
    call_ui_shown_();
  }
  if (!shell_call_chrome_.apply_snapshot) {
    return;
  }
  const CallChromeLayer next = CaptureCallChrome(ring_, in_call_, phone_layout_);
  const CallChromeUpdate update = chrome_gate_.Decide(next, std::chrono::steady_clock::now());

  if (update == CallChromeUpdate::None) {
    return;
  }
  // ShellHost copies snapshot then remount / DirtyCallChrome / force-frame.
  shell_call_chrome_.apply_snapshot({ring_, in_call_}, update);
}

void CallController::SyncRingtone() {
  if (!AppRuntime::CurrentlyOnUI()) {
    AppRuntime::PostUI([this]() { SyncRingtone(); });
    return;
  }
  // CallRingtone::Stop is async (never joins on Accept/UI) so mobile is safe — see
  // CallRingtone.cpp Samsung Accept hang notes. Do not skip playback here.
  // The phone's own call screen rings it: the app's stays quiet.
  const bool should_ring = ring_.active && !system_call_screen_.SystemRings(presenter_.Screen().ring_call_id);
  if (should_ring && !ringtone_.IsPlaying()) {
    ringer_logged_.clear(); // each ring logs the phone's ringer once
    ringtone_.Start();
  } else if (!should_ring && ringtone_.IsPlaying()) {
    ringtone_.Stop();
  }

  // Caller-side ringback: only while the callee has not answered (OutboundCalling) and
  // no incoming ring is showing and media has not started yet.
  auto* backend = Backend();
  const bool should_ringback = !should_ring && backend && backend->Available() &&
                               backend->Phase() == CallPhase::OutboundCalling && !backend->Media().IsActive();
  if (should_ringback && !ringback_.IsPlaying()) {
    ringback_.Start();
  } else if (!should_ringback && ringback_.IsPlaying()) {
    StopRingback(backend);
  }
  SyncRingTimer();
}

void CallController::SyncRingTimer() {
  const bool wanted = system_call_screen_.WantsRingTimer(ringtone_.IsPlaying());
  if (wanted && ring_timer_ == 0) {
    ring_timer_ = AppRuntime::ScheduleCoordinatorRepeating(
        kRingTimerInterval, [this]() { AppRuntime::PostUI([this]() { OnRingTimer(); }); });
  } else if (!wanted && ring_timer_ != 0) {
    AppRuntime::CancelCoordinatorTimer(ring_timer_);
    ring_timer_ = 0;
  }
}

void CallController::OnRingTimer() {
  if (ring_timer_ == 0) {
    return; // stopped after this tick was posted
  }
  system_call_screen_.Reevaluate(AppLifecycle::IsVisible()); // may redraw (Render): the ring moved
  ringtone_.Refresh();
  SyncRingTimer();
}

CallRingtone::Output CallController::ReadRingOutput() {
  const std::optional<DeviceRingerReading> reading = ReadDeviceRinger();
  std::string seen = "unread";
  if (reading) {
    seen = "mode=" + std::to_string(reading->ringer_mode) + " filter=" + std::to_string(reading->interruption_filter) +
           " ring_volume=" + std::to_string(reading->ring_volume);
  }
  if (seen != ringer_logged_) {
    ringer_logged_ = seen;
    log().info << "phone ringer " << seen;
  }
  const CallRingerOutput out = CallRingerOutputFor(reading);
  return {.sound = out.sound, .vibrate = out.vibrate};
}

void CallController::StopRingback(CallUiBackend* backend) {
  const bool ringback_was_playing = ringback_.IsPlaying();
  if (!ringback_was_playing) {
    return;
  }
  // The ringback worker itself owns activate/release of the audio session (see
  // CallRingtone::RunLoop) — a fast cancel could otherwise race a Deactivate() here
  // against the worker's own ActivateForVoip() and leave the phone in VoIP mode.
  // The engine owns the session once media is active — release unless the call engine
  // is actually active and owns it (a null/unavailable backend means nobody else does).
  const bool release = !(backend && backend->Available() && backend->Media().IsActive());
  ringback_.SetReleaseSessionOnStop(release);
  ringback_.Stop();
}

std::string CallController::DisplayNameForIdentity(const std::string& identity) const {
  if (identity.empty() || !call_ports_.find_contact_by_identity) {
    return {};
  }
  if (auto contact = call_ports_.find_contact_by_identity(identity, mesh::ContactIdKind::Account)) {
    if (*contact) {
      std::string name = (*contact)->display_name.empty() ? (*contact)->server_nickname : (*contact)->display_name;
      if (!name.empty()) {
        return name;
      }
    }
  }
  return {}; // nothing known: the callers say "Stranger" (CallerNameFor), never the account id
}

CallerName CallController::CallerNameFor(const std::string& identity) const {
  return MakeCallerName(DisplayNameForIdentity(identity));
}

std::string CallController::PeerLabelFor(const std::string& identity) const {
  return PeerLabel(identity, DisplayNameForIdentity(identity));
}

std::string CallController::FormatTimer(const int64_t since_ms, const int64_t now_ms) {
  if (since_ms <= 0) {
    return {};
  }
  return FormatMinSec((now_ms - since_ms) / 1000);
}

std::string CallController::FormatMinSec(const int64_t seconds) {
  const int64_t sec = std::max<int64_t>(0, seconds);
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%lld:%02lld", static_cast<long long>(sec / 60), static_cast<long long>(sec % 60));
  return buf;
}

void CallController::RefreshPendingRing() {
  presenter_.Refresh();
}

// A notice's words for the user: its locale key when the feature gave one, else transport text
// ("call-media: peer not reached [...]") mapped to a plain sentence and logged raw (B89); payment
// errors keep their own mapping. A dropped call never gets here: its call screen says it (K014).
std::string CallController::NoticeUserText(const CallNotice& notice) const {
  if (!notice.key.empty()) {
    return Tr(notice.key);
  }
  if (!notice.user.empty()) {
    return notice.user; // calls worded it (a group path's sentence, a refusing owner's)
  }
  if (const char* key = CallMediaErrorUserKey(notice.text)) {
    log().info << "call media error shown as " << key << " raw=" << notice.text;
    return Tr(key);
  }
  return PaymentErrorUserMessage(notice.text);
}

void CallController::ShowNotice(const CallNotice& notice) {
  switch (notice.kind) {
    case CallNotice::Kind::Error:
      UserFeedback::Fail(NoticeUserText(notice));
      return;
    case CallNotice::Kind::PeerEnded:
    case CallNotice::Kind::PeerDeclined: {
      const bool declined = notice.kind == CallNotice::Kind::PeerDeclined;
      const std::string name = PeerLabelFor(notice.identity);
      const char* named = declined ? "call.status.declined_by_peer" : "call.status.ended_by_peer";
      const char* unknown = declined ? "call.status.declined_by_peer_unknown" : "call.status.ended_by_peer_unknown";
      UserFeedback::Ok(name.empty() ? Tr(unknown) : Tr(named, {{"name", name}}));
      return;
    }
    case CallNotice::Kind::GuestJoined: {
      const std::string name = CallerNameFor(notice.identity).label;
      const std::string local =
          call_ports_.local_account_identity ? call_ports_.local_account_identity().value_or("") : "";
      if (!local.empty() && notice.brought_by == local) {
        UserFeedback::Ok(Tr("call.guest.joined_yours", {{"name", name}}));
        return;
      }
      UserFeedback::Ok(Tr("call.guest.joined", {{"name", name}, {"bringer", CallerNameFor(notice.brought_by).label}}));
      return;
    }
    case CallNotice::Kind::ParticipantLost:
      UserFeedback::Note(Tr("call.notice.lost_connection", {{"name", CallerNameFor(notice.identity).label}}));
      return;
    case CallNotice::Kind::IncomingCall: {
      if (system_call_screen_.TakesRing(AppLifecycle::IsVisible(), notice.conflict)) {
        return; // the phone's own call screen rings it (Android's call notification)
      }
      const std::string caller = DisplayNameForIdentity(notice.identity);
      if (notice.conflict) {
        // V064: over a call, the alert says who is calling and which call answering ends, as the ring does.
        const CallConflictCopy copy = MakeCallConflictCopy(
            true, ConflictNames(PeerLabelFor(notice.identity), true, notice.ending, util::MonotonicNowMs()));
        ILocalNotifier::Instance().NotifyIncoming(copy.title, copy.hint, "");
        return;
      }
      // No contact name: "Stranger is calling you"; no identity at all: "Someone is calling you".
      const std::string body = !caller.empty()            ? Tr("call.notify.body_named", {{"name", caller}})
                               : !notice.identity.empty() ? Tr("call.notify.body_stranger")
                                                          : Tr("call.notify.body_unknown");
      ILocalNotifier::Instance().NotifyIncoming(Tr("call.notify.title"), body, "");
      return;
    }
    case CallNotice::Kind::CallBack:
      OfferCallBack(notice.ending);
      return;
    case CallNotice::Kind::CallBlocked:
      UserFeedback::Note(Tr(notice.key));
      return;
    case CallNotice::Kind::Hint:
      if (notice.alarm) {
        UserFeedback::Fail(Tr(notice.key));
      } else {
        UserFeedback::Note(Tr(notice.key));
      }
      return;
    case CallNotice::Kind::HintWithdrawn:
      UserFeedback::DismissToastWithMessage(Tr(notice.key)); // only our own sentence; a pill that replaced it stays
      return;
  }
}

void CallController::OfferCallBack(const CallScreen::EndingCall& ended) {
  std::string name = PeerLabelFor(ended.peer_identity);
  if (name.empty()) {
    name = Tr("call.label.them");
  }
  const std::string thread_id = ended.thread_id;
  const bool video = ended.video;
  UserFeedback::Confirm(
      Tr("call.call_back.title", {{"name", name}}), Tr("call.call_back.body", {{"name", name}}),
      [this, thread_id, video](const bool call) {
        if (call) {
          (void)presenter_.CallFromChat(thread_id, video); // as the chat's call button: joins, or voice without video
        }
      },
      Tr("call.call_back.action"));
}

void CallController::Render() {
  phone_layout_ = shell_call_chrome_.phone_layout && shell_call_chrome_.phone_layout();
  const CallScreen& screen = presenter_.Screen();
  const int64_t now_ms = util::MonotonicNowMs(); // one clock for everything this render words (the call's times)
  // Visible, not foreground: an overlay (the system's own call screen, Control Center) makes iOS resign the app
  // active, which is not a reason to move a ring to the system screen.
  system_call_screen_.Sync(screen, presenter_.ActiveCallId(), AppLifecycle::IsVisible());
  // The chat header shows "In call": tell it when the call on screen changes.
  if (screen.kind != header_kind_ || presenter_.ActiveCallId() != header_call_id_) {
    header_kind_ = screen.kind;
    header_call_id_ = presenter_.ActiveCallId();
    if (peer_link_refresh_) {
      peer_link_refresh_();
    }
  }
  if (screen.kind != CallScreen::Kind::Ringing) {
    system_ring_notified_id_.clear();
  }
  if (in_call_.failed_kept && screen.kind != CallScreen::Kind::None) {
    ClearInCall(); // a call or a ring takes the kept failed page's place: nothing of that page carries over
  }
  switch (screen.kind) {
    case CallScreen::Kind::Answering:
      RenderAnswering(screen, presenter_.MediaScreen(), now_ms);
      return;
    case CallScreen::Kind::Ringing:
      if (system_call_screen_.SystemRings(screen.ring_call_id)) {
        // The phone's own call screen rings it (Android's call notification, P014): one ring, not the app's dialog too.
        ClearRing();
        SyncShellState();
        SyncRingtone();
        // The phone's own screen now covers the app: that is a call screen coming up too (the app's ring never is).
        const std::string ring_key = screen.ring_call_id.empty() ? "system" : screen.ring_call_id;
        if (system_ring_notified_id_ != ring_key) {
          system_ring_notified_id_ = ring_key;
          if (call_ui_shown_) {
            call_ui_shown_();
          }
        }
      } else {
        system_ring_notified_id_.clear();
        RenderRing(screen, now_ms);
      }
      // The ring of a tapped call alert (its call id, or the first ring for a push without one): land on its chat
      // once; a stale tap expires unused.
      if (open_thread_ && !screen.thread_id.empty() &&
          PendingNotificationTap::Instance().TakeCallRoute(screen.ring_call_id, PendingNotificationTap::Clock::now())) {
        AppRuntime::PostUI([this, thread_id = screen.thread_id]() { open_thread_(thread_id); });
      }
      return;
    case CallScreen::Kind::InCall:
      if (auto* backend = Backend(); backend && backend->Available()) {
        RenderInCall(screen, presenter_.MediaScreen(), *backend, now_ms);
      }
      return;
    case CallScreen::Kind::None:
      if (!presenter_.ActiveCallId().empty()) {
        // Still in a call (a ring over it was answered or declined): only the ring goes; the call's
        // chrome mode stays as the user left it.
        ClearRing();
        SyncShellState();
        return;
      }
      if (const std::optional<CallFailedPage>& page = presenter_.FailedPage()) {
        RenderFailedPage(*page, now_ms);
        return;
      }
      ClearInCall();
      // "Incoming call, connecting…" has no call screen behind it: only StepWakePlaceholder takes it down.
      if (!ring_.awaiting_invite) {
        ClearRing();
      }
      SyncShellState();
      return;
  }
}

void CallController::RenderFailedPage(const CallFailedPage& page, const int64_t now_ms) {
  if (!in_call_.failed_kept) {
    ClearInCall(); // the call's chrome (its mode, the chip's place, the tiles) went with the call
  }
  if (!ring_.awaiting_invite) {
    ClearRing();
  }
  // The live failed page's words and buttons, drawn from the kept page: a page, not a call (no media, no meters).
  CallScreen shown;
  shown.kind = CallScreen::Kind::InCall;
  shown.status = CallScreen::Status::CouldntConnect;
  shown.call_id = page.call_id;
  shown.peer_identity = page.peer_identity;
  shown.thread_id = page.thread_id;
  shown.video = page.video;
  shown.hint = CallScreen::Hint::DirectConnect;
  shown.hint_missing_mic = page.hint_missing_mic;
  shown.hint_seed_unreachable = page.hint_seed_unreachable;
  auto& in_call = in_call_;
  in_call.active = true;
  in_call.failed_kept = true;
  in_call.call_id = "";
  in_call.title = page.video ? Tr("call.title.video").c_str() : Tr("call.title.voice").c_str();
  in_call.peer_label = CallerNameFor(page.peer_identity).label.c_str();
  in_call.subtitle = Tr("call.status.couldnt_connect").c_str();
  in_call.subtitle_warning = false;
  in_call.status_hint = StatusHintText(shown.hint, shown).c_str();
  in_call.quality_hint = "";
  in_call.show_retry = true; // the desktop bar's icon: Call again
  in_call.show_invite = false;
  in_call.show_speaker = false;
  in_call.show_camera = false;
  in_call.show_flip = false;
  in_call.calling = false;
  in_call.thread_id = page.thread_id.c_str();
  ApplyChromeModeToState(in_call);
  FillPhoneCallFields(shown, now_ms);
  in_call.card_status = in_call.failed_text;
  in_call.card_note = in_call.status_hint;
  in_call.card_dim = false;
  SyncShellState();
}

void CallController::RenderAnswering(const CallScreen& screen, const CallMediaScreen& frame, const int64_t now_ms) {
  // Accept in flight (CALLS.md): the ring is gone; a Connecting bar so Accept does not look hung.
  ClearRing();
  in_call_.active = true;
  in_call_.call_id = screen.ring_call_id;
  in_call_.subtitle = Tr("call.status.connecting").c_str();
  in_call_.subtitle_warning = false;
  in_call_.title = screen.ring_video ? Tr("call.title.video").c_str() : Tr("call.title.voice").c_str();
  in_call_.peer_label = CallerNameFor(screen.caller_identity).label.c_str();
  // Answered with video: switch to the video stage right away (see CallMediaFrame::kVideoStartMs).
  in_call_.stage_visible = screen.answered_video;
  in_call_.remote_video = false;
  in_call_.remote_placeholder = screen.answered_video ? Tr("call.placeholder.starting_video").c_str() : "";
  in_call_.show_speaker = screen.show_speaker;
  in_call_.speaker_on = screen.speaker_on;
  in_call_.thread_id = screen.thread_id.c_str();
  // The answer's story from here ("You answered", setting up the encrypted line), in the layout the call will keep: a
  // group's grid from the start, so it does not flash the 1:1 page first. The phone page and the desktop's call card
  // (DEV/PLAN-desktop-call-ui.md C-1: its line is the current step) both tell it.
  in_call_.show_roster = screen.ring_group;
  if (screen.ring_group) {
    in_call_.title = screen.ring_video ? Tr("call.title.group_video").c_str() : Tr("call.title.group_voice").c_str();
  }
  ResetChromeForCall(screen.ring_call_id, screen.ring_group || phone_layout_);
  ApplyChromeModeToState(in_call_);
  FillPhoneCallFields(screen, now_ms);
  ApplyConnectStory(frame);
  ApplyCardLine(frame);
  SyncShellState();
  SyncRingtone();
}

void CallController::RenderRing(const CallScreen& screen, const int64_t now_ms) {
  const std::string caller_label = CallerNameFor(screen.caller_identity).label;
  const CallConflictCopy copy =
      MakeCallConflictCopy(screen.conflict, ConflictNames(caller_label, screen.conflict, screen.ending, now_ms));

  // Hide the in-call bar while ringing a *different* call (the call itself stays active).
  HideInCallChrome();

  ring_.active = true;
  ring_.awaiting_invite = false; // the placeholder page, if it was up, is overwritten in place
  ring_.conflict = screen.conflict;
  ring_.call_id = screen.ring_call_id;
  ring_.thread_id = screen.thread_id.c_str();
  ring_.caller_label = caller_label;
  ring_.video_allowed = screen.ring_video;
  // M6: headline just says what kind of call this is; the voice-answer button covers the choice. Over a call it
  // says who is calling (V064: the hint under it, which call answering ends).
  if (!copy.title.empty()) {
    ring_.media_label = copy.title;
  } else {
    ring_.media_label =
        screen.ring_video ? Tr("call.ring.incoming_video").c_str() : Tr("call.ring.incoming_voice").c_str();
  }
  ring_.eyebrow = copy.eyebrow;
  ring_.conflict_hint = copy.hint;
  // V062 5: brought in as a guest — joining shows them to everyone in the call.
  ring_.guest_hint =
      screen.ring_guest ? Tr("call.ring.guest_notice", {{"count", std::to_string(screen.ring_people)}}).c_str() : "";
  ring_.accept_label = copy.accept_label;
  ring_.decline_label = copy.decline_label;
  FillRingAnswerLabels(screen);
  FillRingPhoneFields(screen, caller_label, now_ms);
  FillRingShowSteps();
  SyncShellState();
  SyncRingtone();
}

void CallController::FillRingShowSteps() {
  // The three lines give way first on a short page (never the price, conflict or guest text). Read from ring_ itself,
  // so the awaiting page (nothing but the plain 1:1 blocks) and a real ring use one rule.
  ring_page_height_dp_ = shell_call_chrome_.call_page_height_dp ? shell_call_chrome_.call_page_height_dp() : 0;
  ring_.show_steps = CallRingShowsSteps({.page_height_dp = ring_page_height_dp_,
                                         .group = ring_.group,
                                         .conflict = ring_.conflict,
                                         .guest = !ring_.guest_hint.empty(),
                                         .pricing = ring_.show_pricing,
                                         .charge_enabled = ring_.accept_charge_enabled});
}

void CallController::FillRingAnswerLabels(const CallScreen& screen) {
  // V035: video ring offers a voice-answer alternative; the primary button reads
  // "Video answer" so it's clear Accept keeps the camera option (conflict wording unchanged).
  if (ring_.video_allowed && !screen.conflict) {
    ring_.accept_label = Tr("call.ring.accept_video").c_str();
  }
  FillRingPricing(screen);
  // I2/M3: voice-answer button label — conflict wording wins over pricing when both apply.
  if (screen.conflict) {
    ring_.voice_answer_label = Tr("call.ring.end_and_accept_voice").c_str();
  } else if (ring_.show_pricing) {
    ring_.voice_answer_label = Tr("call.ring.voice_answer_free").c_str();
  } else {
    ring_.voice_answer_label = Tr("call.ring.accept_voice").c_str();
  }
  // Short labels for the round icon buttons (WeChat-style ring redesign) — same
  // conflict-wins-over-pricing precedence as the long labels above.
  if (screen.conflict) {
    ring_.accept_short = Tr("call.ring.short.end_and_accept").c_str();
    ring_.voice_short = Tr("call.ring.short.end_and_accept_voice").c_str();
  } else if (ring_.show_pricing) {
    ring_.accept_short = Tr("call.ring.short.accept_free").c_str();
    ring_.voice_short = Tr("call.ring.short.voice_answer_free").c_str();
  } else if (ring_.video_allowed) {
    ring_.accept_short = Tr("call.ring.short.video").c_str();
    ring_.voice_short = Tr("call.ring.short.voice").c_str();
  } else {
    ring_.accept_short = Tr("call.ring.short.accept").c_str();
    ring_.voice_short = Tr("call.ring.short.voice").c_str();
  }
}

void CallController::FillRingPricing(const CallScreen& screen) {
  // P001: show waive / take-all when inviter offered a positive initiation amount.
  ring_.show_pricing = screen.offer_minor > 0;
  ring_.accept_charge_enabled = screen.charge_enabled;
  if (!ring_.show_pricing) {
    ring_.pricing_label.clear();
    ring_.accept_charge_label.clear();
    ring_.accept_charge_hint.clear();
    return;
  }
  const std::string amount = std::to_string(screen.offer_minor);
  ring_.pricing_label =
      Tr("call.pricing.offer", {{"amount", amount}, {"currency", kPricingCurrencyDisplayName}}).c_str();
  ring_.accept_charge_label =
      Tr("call.ring.accept_charge", {{"amount", amount}, {"currency", kPricingCurrencyDisplayName}}).c_str();
  ring_.accept_charge_hint = Tr("call.ring.accept_charge_disabled_hint").c_str();
  ring_.accept_label =
      screen.conflict ? Tr("call.ring.end_and_accept_free").c_str() : Tr("call.ring.accept_free").c_str();
}

void CallController::RenderInCall(const CallScreen& screen, const CallMediaScreen& frame, CallUiBackend& backend,
                                  const int64_t now_ms) {
  ClearRing();
  FillInCallFromScreen(screen, now_ms);
  IMediaView& media = backend.Media();
  BindVideoFrameWake(media);
  ApplyLocalMedia(media, frame);
  ApplyVideo(media, backend, frame, now_ms);
  ApplyLevels(media);
  ApplyStatusLine(screen, frame, now_ms);
  ApplyMediaHealth(media, backend, frame, now_ms);
  ApplyConnectStory(frame);
  ApplyCardLine(frame);
  LogSubtitleChange(screen, backend);
  SyncShellState();
}

void CallController::LogSubtitleChange(const CallScreen& screen, CallUiBackend& backend) {
  const std::string sub = in_call_.subtitle.c_str();
  if (sub == logged_subtitle_) {
    return;
  }
  logged_subtitle_ = sub;
  // The line can name the peer ("<name> put you on hold"): its length only, never its words (DEV/PLAN-send-run-logs).
  log().info << "in-call subtitle_len=" << sub.size() << " phase=" << CallPhaseName(backend.Phase())
             << " status=" << CallMediaStatusName(backend.MediaStatus())
             << " screen=" << CallScreenStatusName(screen.status)
             << " media_live=" << (backend.MediaChromeLive() ? 1 : 0)
             << " media_active=" << (backend.Media().IsActive() ? 1 : 0);
}

void CallController::FillInCallFromScreen(const CallScreen& screen, const int64_t now_ms) {
  auto& in_call = in_call_;
  in_call.active = true;
  in_call.call_id = screen.call_id;
  in_call.thread_id = screen.thread_id.c_str();
  in_call.muted = screen.muted;
  in_call.show_speaker = screen.show_speaker;
  in_call.speaker_on = screen.speaker_on;
  in_call.participant_count = static_cast<int>(screen.members.size());
  in_call.show_roster = screen.group;
  in_call.show_invite = screen.show_invite;
  in_call.show_make_group = screen.show_make_group;
  in_call.group_invite_text =
      screen.group_invite
          ? Tr("call.group_invite.banner", {{"name", CallerNameFor(screen.group_invite->maker_identity).label},
                                            {"group", screen.group_invite->group_title}})
                .c_str()
          : "";
  FillGuestActions(in_call, screen);
  FillRoster(in_call, screen, now_ms);
  ResetChromeForCall(screen.call_id, in_call.show_roster || phone_layout_); // phones: the full call page
  ApplyChromeModeToState(in_call);
  ApplySpotlightToState(in_call);

  if (in_call.show_roster) {
    in_call.title = screen.video ? Tr("call.title.group_video").c_str() : Tr("call.title.group_voice").c_str();
  } else {
    in_call.title = screen.video ? Tr("call.title.video").c_str() : Tr("call.title.voice").c_str();
  }
  const std::string peer_label = screen.peer_identity.empty()
                                     ? Tr("call.label.them")
                                     : roster_cache_.Name(screen.peer_identity, now_ms, RosterLookups()).label;
  in_call.peer_label = in_call.show_roster ? Tr("call.label.others").c_str() : peer_label.c_str();
  in_call.show_retry = screen.show_retry;
  in_call.calling = ShowsCancelCall(screen);
  FillPhoneCallFields(screen, now_ms);
}

void CallController::FillRoster(CallInProgressState& in_call, const CallScreen& screen, const int64_t now_ms) {
  UiCostTimer cost_timer(&UiCostCounters::AddRosterUs);
  UiCostCounters::Instance().AddRosterBuild();
  roster_cache_.ForCall(screen.call_id);
  FillCallRoster(in_call.roster, screen.members, Tr("call.label.you"), roster_cache_, now_ms, RosterLookups());
}

CallRosterCache::Lookups CallController::RosterLookups() const {
  return {.name = [this](const std::string& identity) { return CallerNameFor(identity); },
          .icon = [this](const std::string& identity) { return IconPath(identity); }};
}

void CallController::ResetChromeForCall(const std::string& call_id, const bool full_page) {
  // V031: pick the default once per call; the user's mode holds across ticks.
  if (chrome_mode_call_id_ == call_id) {
    return;
  }
  chrome_mode_ = DefaultCallChromeMode(full_page);
  restore_mode_ = chrome_mode_;
  chrome_mode_call_id_ = call_id;
  spotlight_choice_ = {};
  spotlight_fill_ = true;
  spotlight_fit_auto_ = true;
  active_speaker_.Reset();
  speaking_shown_.clear();
  speaking_shown_ms_ = 0;
  self_heard_ms_ = 0;
}

std::string CallController::IconPath(const std::string& identity) const {
  UiCostCounters::Instance().AddIconLookup();
  return call_ports_.identity_icon_local_path && !identity.empty() ? call_ports_.identity_icon_local_path(identity)
                                                                   : std::string();
}

bool CallController::CallFromChat(const std::string& thread_id, const bool want_video) {
  return presenter_.CallFromChat(thread_id, want_video);
}

bool CallController::StartCallWithInvitees(const std::string& thread_id, const bool video_allowed,
                                           const std::vector<std::string>& invitee_identities) {
  return presenter_.StartCallWithInvitees(thread_id, video_allowed, invitee_identities);
}

bool CallController::CallJoinableInThread(const std::string& thread_id) {
  return presenter_.CallJoinableInThread(thread_id);
}

std::string CallController::CallJoinBarText(const std::string& thread_id) {
  const CallJoinBar bar = presenter_.JoinBarInThread(thread_id);
  if (!bar.shown) {
    return {};
  }
  std::string text = Tr(bar.text_key);
  if (bar.joined > 0) {
    text += " · " + Tr("chat.call_bar.people", {{"count", std::to_string(bar.joined)}});
  }
  return text;
}

void CallController::OpenGroupCallPicker(const std::string& thread_id, const bool video_allowed) {
  if (people_picker_notify_.open_for_group_call) {
    people_picker_notify_.open_for_group_call(thread_id, video_allowed);
  }
}

void CallController::OpenMidCallInvitePicker() {
  presenter_.OpenAddPeople();
}

void CallController::OpenMakeGroup() {
  presenter_.OpenMakeGroup();
}

void CallController::JoinGroupInvite() {
  presenter_.JoinGroupInvite();
}

void CallController::PutOffGroupInvite() {
  presenter_.PutOffGroupInvite();
}

void CallController::FillGuestActions(CallInProgressState& in_call, const CallScreen& screen) {
  in_call.guest_actions.clear();
  const std::string local = call_ports_.local_account_identity ? call_ports_.local_account_identity().value_or("") : "";
  for (const CallScreen::Member& member : screen.members) {
    if (!member.guest || (!member.can_remove && !member.can_add_to_group)) {
      continue;
    }
    const std::string name = CallerNameFor(member.identity).label;
    CallGuestActionState row;
    row.identity = member.identity.c_str();
    if (!local.empty() && member.brought_by == local) {
      row.line = Tr("call.guest.line_yours", {{"name", name}}).c_str();
    } else {
      row.line = Tr("call.guest.line", {{"name", name}, {"bringer", CallerNameFor(member.brought_by).label}}).c_str();
    }
    if (member.can_add_to_group) {
      row.add_to_group_label = Tr("call.guest.add_to_group", {{"name", name}}).c_str();
    }
    row.can_remove = member.can_remove;
    in_call.guest_actions.push_back(std::move(row));
  }
}

void CallController::RemoveGuestFromCall(const std::string& identity) {
  const std::string name = CallerNameFor(identity).label;
  UserFeedback::Confirm(
      Tr("call.guest.remove_title", {{"name", name}}), Tr("call.guest.remove_message"),
      [this, identity](const bool ok) {
        if (ok) {
          presenter_.RemoveFromCall(identity);
        }
      },
      Tr("call.guest.remove_ok"));
}

void CallController::AddGuestToGroup(const std::string& identity) {
  const std::string name = CallerNameFor(identity).label;
  presenter_.AddGuestToGroup(identity, [name](Roe<void> invited) {
    if (invited) {
      UserFeedback::Ok(Tr("call.guest.invited_to_group", {{"name", name}}));
    }
  });
}

void CallController::InviteIdentitiesToActiveCall(const std::vector<std::string>& invitee_identities) {
  presenter_.InviteToActiveCall(invitee_identities);
}

bool CallController::VideoCallAvailable() {
  return presenter_.VideoCallAvailable();
}

void CallController::AcceptIncoming() {
  EndDemoScene();
  const std::string thread_id = ring_.thread_id.c_str(); // read first: answering clears the ring
  OpenChatOfAnswered(presenter_.Accept(false), thread_id);
}

void CallController::AcceptIncomingVoiceOnly() {
  EndDemoScene();
  const std::string thread_id = ring_.thread_id.c_str();
  OpenChatOfAnswered(presenter_.Accept(true), thread_id);
}

void CallController::AcceptIncomingWithCharge() {
  const std::string thread_id = ring_.thread_id.c_str();
  OpenChatOfAnswered(presenter_.AcceptWithCharge(), thread_id);
}

void CallController::OpenCallChat() {
  if (!AppRuntime::CurrentlyOnUI()) {
    AppRuntime::PostUI([this]() { OpenCallChat(); });
    return;
  }
  const std::string thread_id = in_call_.thread_id.c_str();
  if (in_call_.active && !thread_id.empty() && open_thread_ && (!thread_exists_ || thread_exists_(thread_id))) {
    open_thread_(thread_id);
  }
}

void CallController::OpenChatOfAnswered(const std::string& answered_call_id, const std::string& thread_id) {
  // The desktop's call lives in the chat it belongs to (DEV/PLAN-desktop-call-ui.md B): a call answered opens it, over
  // nothing left open (another chat's picture-send layer must not end up sending into this one). The phone's call page
  // is full screen and stays as it is. Nothing answered, or no chat for this call (a guest in a group this device has no
  // chat for): nothing moves.
  const bool phone = shell_call_chrome_.phone_layout && shell_call_chrome_.phone_layout();
  if (answered_call_id.empty() || thread_id.empty() || phone || !open_thread_) {
    return;
  }
  // After the click handler that answered has returned: closing the layers and opening the chat rebuild the shell, and
  // the card under the click must not be destroyed mid-dispatch (RemountCallChrome posts for the same reason).
  AppRuntime::PostUI([this, thread_id]() {
    if (thread_exists_ && !thread_exists_(thread_id)) {
      return; // the chat was deleted meanwhile: no empty chat page
    }
    if (shell_call_chrome_.close_all_layers) {
      shell_call_chrome_.close_all_layers();
    }
    if (open_thread_) {
      open_thread_(thread_id);
    }
  });
}

void CallController::DeclineIncoming() {
  EndDemoScene();
  (void)presenter_.Decline();
}

// A call that was connected and then lost its path for good says "disconnected" for a moment
// and closes by itself; one that never connected stays open so the user can retry (B89).
void CallController::EndDisconnectedCall(const int64_t now_ms) {
  const CallScreen& screen = presenter_.Screen();
  if (screen.kind != CallScreen::Kind::InCall || screen.status != CallScreen::Status::Disconnected) {
    disconnected_since_ms_ = 0;
    return;
  }
  if (disconnected_since_ms_ == 0) {
    disconnected_since_ms_ = now_ms;
    return;
  }
  if (now_ms - disconnected_since_ms_ >= kDisconnectedCloseMs) {
    log().info << "call closed by itself after a failed reconnect call_id=" << screen.call_id;
    disconnected_since_ms_ = 0;
    LeaveActive();
  }
}

void CallController::LeaveActive() {
  EndDemoScene();
  (void)presenter_.Leave();
  StopRingback(Backend());
}

void CallController::RetryConnect() {
  presenter_.Retry();
}

void CallController::RedialCall() {
  presenter_.Redial();
}

// On hold (another call has the audio) PP muted the mic and paused the camera itself; a tap on those buttons meanwhile
// hands the choice to the user (the end of the hold then changes nothing) — never a locked button (Kenneth 2026-11-06:
// if the OS never says the hold ended, the user must be able to unmute by hand).
void CallController::ToggleMute() {
  local_hold_.OnMuteTapped();
  presenter_.ToggleMute();
}

void CallController::ToggleCamera() {
  // Turning it off needs no check; turning it on asks whether the call allows video. The wish flips at once (the
  // button shows it); the device follows through CallLocalHold's gate (B225).
  if (!local_hold_.WantsCameraOn() && !presenter_.CanTurnCameraOn()) {
    return;
  }
  SyncLocalHold();
  local_hold_.OnCameraTapped(PlatformLifecycleEvents::MonoMs());
  presenter_.Refresh();
}

void CallController::FlipCamera() {
  presenter_.FlipCamera();
}

void CallController::ToggleSpeaker() {
  presenter_.ToggleSpeaker();
}

void CallController::SetDevRouteReorderSkip(std::function<bool()> skip) {
  presenter_.SetDevRouteReorderSkip(std::move(skip));
}

void CallController::SetDevDetachUi(std::function<bool()> detach) {
  presenter_.SetDevDetachUi(std::move(detach));
}

namespace {

/** call.ui_detached (DEV/PLAN-client-metrics.md): the phase and what happened, never an id. */
void EmitUiDetached(const char* phase, const ShareWord result) {
  static constexpr ShareWord kPhases[] = {"Idle",         "Ringing",      "Accepting",       "OutboundCalling",
                                          "JoinedLocal",  "MediaPending", "MediaConnecting", "InCall",
                                          "ConnectFailed"};
  MetricsLine line("call.ui_detached");
  line.Pick("phase", phase, kPhases);
  line.Add("result", result);
  line.Emit();
}

} // namespace

void CallController::GuardCallUiAttach() {
  auto* backend = Backend();
  const EngineCall engine = EngineCallNow(); // one snapshot
  CallUiAttachGuard::Input in;
  in.engine_open = engine.open;
  in.engine_call_id = engine.open ? engine.call_id : std::string();
  in.ui_call_id = presenter_.ActiveCallId();
  in.leaving_call_id = presenter_.LeavingCallId();
  in.steady_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
          .count();
  const CallUiAttachGuard::Step step = ui_attach_guard_.Feed(in);
  if (!step.report_detached && !step.hang_up && !step.stop_again) {
    return;
  }
  const char* phase = CallPhaseName(engine.phase);
  if (step.report_detached) {
    log().warning << "call screen lost the engine's call phase=" << phase << " screen_call=" << in.ui_call_id
                  << " call_id=" << step.call_id;
    EmitUiDetached(phase, "detached");
  }
  if (step.hang_up) {
    if constexpr (kCallUiDetachedHangsUp) {
      log().error << "call screen could not take the call back: hanging up so no mic stays open unseen phase=" << phase
                  << " call_id=" << step.call_id;
      // The engine's call by its id (the screen may hold another): StopCallMedia first (no store), then LeaveClicked.
      presenter_.HangUpEngineCall(step.call_id);
      UserFeedback::Note(Tr("call.ended_safety"));
    } else {
      log().error << "call screen could not take the call back (log only, not hung up) phase=" << phase
                  << " call_id=" << step.call_id;
    }
  }
  if (step.stop_again && kCallUiDetachedHangsUp) {
    log().error << "hung-up call still open in the engine: stopping its media again phase=" << phase
                << " call_id=" << step.call_id;
    EmitUiDetached(phase, "stop_failed");
    if (backend && backend->Available()) {
      backend->StopCallMedia(step.call_id);
    }
  }
}

void CallController::ApplyLocalMedia(IMediaView& media, const CallMediaScreen& frame) {
  auto& in_call = in_call_;
  in_call.muted = media.IsMuted();
  // The button is the user's wish (B225); the flip button, the sensors and the energy sample are about the device.
  in_call.camera_on = local_hold_.WantsCameraOn();
  camera_engine_on_ = media.IsCameraEnabled();
  // Wanted but not on (waiting its turn, or resting in the background): our own tile says so.
  const bool resuming = local_hold_.CameraResuming();
  in_call.camera_resuming = resuming;
  for (auto* rows : {&in_call.roster, &in_call.spotlight_rows, &in_call.strip_rows}) {
    for (CallRosterParticipantState& row : *rows) {
      row.camera_resuming = row.is_local && resuming;
    }
  }
  // The facing actually open (it changes when the other camera has opened, not on the tap): the flip button is lit
  // while the front camera is in use (#83).
  in_call.camera_front = camera_engine_on_ && media.CameraFrontFacing();
  SyncCameraRotation(media, camera_engine_on_);
  in_call.show_speaker = AudioSession::SupportsSpeakerToggle();
  in_call.speaker_on = presenter_.SpeakerShownOn();
  in_call.show_camera = frame.media.show_camera;
  in_call.show_flip = ShowsCameraFlip(Platform::IsMobile(), in_call.show_camera, camera_engine_on_);
  in_call.on_hold = frame.media.on_hold;
  in_call.video_paused = frame.media.video_send_paused;
}

void CallController::SyncCameraRotation(IMediaView& media, const bool camera_open) {
  if (camera_open && CameraRotationFollowsDevice()) {
    // iOS: video follows the phone's physical orientation (read on UI, per tick).
    const int rotation = CameraDisplayRotationDegrees();
    if (rotation != pushed_camera_rotation_) {
      media.UpdateCameraDisplayRotation(rotation);
      pushed_camera_rotation_ = rotation;
    }
  } else if (!camera_open && pushed_camera_rotation_ != -1) {
    StopCameraOrientationTracking(); // camera off: don't keep the motion sensors running
    pushed_camera_rotation_ = -1;
  }
}

void CallController::ApplyVideo(IMediaView& media, CallUiBackend& backend, const CallMediaScreen& frame,
                                const int64_t now_ms) {
  auto& in_call = in_call_;
  in_call.remote_video = frame.media.remote_video;
  if (!in_call.remote_video) {
    CallVideoTileRenderer::Instance().ClearRemote();
  }
  {
    UiCostTimer cost_timer(&UiCostCounters::AddTilesUs);
    SubmitVideoTiles(media, now_ms);
    SubmitRosterTiles(media);
  }
  ApplySpotlightToState(in_call); // the spotlight / strip copies take the rows' new video flags
  RequestVideoRefreshes(media, backend, frame.media, now_ms);
  in_call.stage_visible = frame.media.stage_visible || in_call.local_preview;
  const char* placeholder = PlaceholderKey(frame.media.placeholder);
  in_call.remote_placeholder = placeholder[0] ? Tr(placeholder).c_str() : "";
}

bool CallController::PictureOnScreen() const {
  return !shell_call_chrome_.call_picture_on_screen || shell_call_chrome_.call_picture_on_screen();
}

void CallController::SubmitVideoTiles(IMediaView& media, const int64_t now_ms) {
  auto& in_call = in_call_;
  if (!PictureOnScreen()) {
    // Desktop, the picture not on screen (another page, collapsed): nothing is copied out of the engine or uploaded.
    // Our own camera still counts as video for the card's line (CallCardLine) and the picture's coming back.
    in_call.local_preview = in_call.camera_on;
    metrics_.NoteVideoFrame(in_call.local_preview, false, in_call.remote_video, false, now_ms);
    return;
  }
  // Copied only when the tile does not already hold the frame (CallVideoTiles.h): most frames find nothing new.
  const CallVideoTilesShown shown =
      SubmitCallVideoTiles(media, CallVideoTileRenderer::Instance(), in_call.remote_video);
  in_call.local_preview = shown.local_preview;
  metrics_.NoteVideoFrame(in_call.local_preview, shown.self_new, in_call.remote_video, shown.peer_new, now_ms);
}

void CallController::SubmitRosterTiles(IMediaView& media) {
  const bool on_screen = PictureOnScreen();
  // The group's tiles: only those in view are copied (a tile scrolled out of the picture's area waits for its return).
  std::optional<std::vector<uint32_t>> in_view;
  if (on_screen && shell_call_chrome_.call_visible_peer_streams) {
    in_view = shell_call_chrome_.call_visible_peer_streams();
  }
  SubmitCallRosterTiles(media, CallVideoTileRenderer::Instance(), in_call_.roster, on_screen,
                        in_view ? &*in_view : nullptr);
}

void CallController::RequestVideoRefreshes(IMediaView& media, CallUiBackend& backend, const CallMediaDecision& media_d,
                                           const int64_t now_ms) {
  const std::string& call_id = presenter_.ActiveCallId();
  if (call_id.empty()) {
    return;
  }
  // A decoder that failed (or a first gap) asks its sender for a key frame.
  for (const uint32_t stream : media.TakePendingVideoRefreshStreamIds()) {
    for (const CallRosterParticipantState& row : in_call_.roster) {
      if (!row.is_local && RowStream(row) == stream) {
        backend.RequestVideoRefresh(call_id, row.identity.c_str());
        break;
      }
    }
  }
  if (!(media_d.video_missing || media_d.remote_stalling) || now_ms - last_video_refresh_ms_ < 2000) {
    return;
  }
  // A stalled or missing picture: ask for a key frame at most every 2 s.
  last_video_refresh_ms_ = now_ms;
  if (in_call_.show_roster) {
    for (const CallRosterParticipantState& row : in_call_.roster) {
      if (!row.is_local && row.video_enabled && !row.has_remote_video) {
        backend.RequestVideoRefresh(call_id, row.identity.c_str());
      }
    }
  } else if (auto peer = backend.PeerIdentityForCall(call_id); peer && peer->has_value()) {
    backend.RequestVideoRefresh(call_id, **peer);
  }
}

void CallController::ApplyLevels(IMediaView& media) {
  auto& in_call = in_call_;
  const bool muted = in_call.muted;
  in_call.mic_level = muted ? 0 : QuantizeAudioLevel(media.LocalInputLevel());
  in_call.peer_level = QuantizeAudioLevel(media.RemoteOutputLevel());
  if (!media.HasLocalCapture() && !muted) {
    in_call.mic_hint = Tr("call.level.silent").c_str();
  } else {
    in_call.mic_hint = LevelHint(in_call.mic_level, false, muted).c_str();
  }
  in_call.peer_hint = LevelHint(in_call.peer_level, true, false).c_str();
}

void CallController::ApplyStatusLine(const CallScreen& screen, const CallMediaScreen& frame, const int64_t now_ms) {
  auto& in_call = in_call_;
  in_call.elapsed = FormatTimer(frame.timer_since_ms, now_ms).c_str();
  in_call.subtitle = StatusLineText(frame.line, screen, now_ms).c_str();
  in_call.subtitle_warning = frame.line.warning;
  in_call.status_hint = StatusHintText(frame.line.hint, screen).c_str();
  // The middle line as the presenter decided (a 1:1 call: never; the pills say it — DEV/PLAN-call-failed-redial.md 9).
  in_call.quality_hint = frame.center_hint_key.empty() ? "" : Tr(frame.center_hint_key).c_str();
}

std::string CallController::StatusLineText(const CallStatusLine& line, const CallScreen& screen,
                                           const int64_t now_ms) const {
  using Kind = CallStatusLine::Kind;
  std::string text;
  switch (line.kind) {
    case Kind::Words:
      text = Tr(line.key);
      break;
    case Kind::Timer:
      text = FormatTimer(line.since_ms, now_ms);
      if (text.empty() && !line.key.empty()) {
        text = Tr(line.key);
      }
      break;
    case Kind::Activity:
      text = screen.activity;
      break;
    case Kind::Countdown:
      text = Tr(line.key, {{"time", FormatMinSec((line.until_ms - now_ms + 999) / 1000)}});
      break;
    case Kind::Participants:
      text = Tr(line.key, {{"count", std::to_string(line.count)}, {"elapsed", FormatTimer(line.since_ms, now_ms)}});
      break;
    case Kind::PeerOnHold: {
      const std::string name = PeerLabelFor(screen.peer_identity);
      text = name.empty() ? Tr(line.fallback_key) : Tr(line.key, {{"name", name}});
      break;
    }
  }
  return text;
}

std::string CallController::StatusHintText(const CallScreen::Hint hint, const CallScreen& screen) {
  switch (hint) {
    case CallScreen::Hint::GroupMedia:
      return ComposeGroupCallStatusHint();
    case CallScreen::Hint::DirectConnect:
      return ComposeP2pStatusHint(screen.hint_missing_mic, screen.hint_seed_unreachable);
    case CallScreen::Hint::None:
      break;
  }
  return {};
}

void CallController::ApplyMediaHealth(IMediaView& media, CallUiBackend& backend, const CallMediaScreen& frame,
                                      const int64_t now_ms) {
  auto& in_call = in_call_;
  const LiveHealthView& view = frame.health;
  NoteActiveSpeaker(view.engine, in_call.muted ? 0.f : media.LocalInputLevel(), now_ms);
  NoteMediaMetrics(backend, frame, now_ms);
  in_call.quality_bars = view.quality_bars;
  // The network's grade, not the page's: a closed microphone (NoMic) is not a bad line (B233).
  const LivePathQuality network = view.network_quality;
  in_call.quality_ok = network <= LivePathQuality::Good;
  in_call.quality_warn = network == LivePathQuality::Fair;
  in_call.quality_error = network == LivePathQuality::Poor || network == LivePathQuality::NoAudio ||
                          network == LivePathQuality::Reconnecting;
  const char* label_key = CallPathQualityLabelKey(view.quality);
  in_call.quality_label = label_key && label_key[0] ? Tr(label_key).c_str() : "";
  ApplyDebugSubtitle(media, view, now_ms);
  if (now_ms - last_media_health_log_ms_ >= 2000) {
    last_media_health_log_ms_ = now_ms;
    log().info << FormatMediaHealthLogLine(view, now_ms, presenter_.ActiveCallId());
    // Same 2 s point as the line above, which also runs while the app is in the background: a video thread stuck in
    // the camera's frame fetch (B225) is told once per spell, whatever the app is doing.
    const int64_t stuck_ms =
        VideoThreadStuckMs(view.engine.video_fetch_ms, view.engine.video_stage, view.engine.video_stage_ms);
    const bool stuck = stuck_ms > 0;
    if (stuck && !video_thread_stuck_) {
      static constexpr ShareWord kStages[] = {"idle",          "wait_camera",  "open_camera", "configure_encoder",
                                              "reset_encoder", "close_camera", "set_bitrate", "wait_frame",
                                              "convert",       "encode",       "send",        "sleep"};
      log().warning << "video thread stuck stage=" << view.engine.video_stage
                    << " stage_ms=" << view.engine.video_stage_ms << " fetch_ms=" << view.engine.video_fetch_ms;
      MetricsLine("call.video_thread_stuck")
          .Pick("stage", view.engine.video_stage, kStages)
          .Add("stuck_ms", stuck_ms)
          .Emit();
    }
    video_thread_stuck_ = stuck;
  }
  // Toast only real, lasting audio faults (Kenneth 2026-09-28: the old toasts fired on every dip — "Poor" on a jitter
  // spike, "can't hear the other side" in the second before the first audio arrived). Network quality stays visible
  // in the signal bars; an audio fault must persist for CallAudioFaultToastGate::kAudioFaultToastMs and toasts at
  // most once per call.
  // NoMic (B233) is not counted: the presenter's pill says it, and this gate speaks once per call — a NoMic that used
  // the turn would silence a later real "no audio".
  const bool audio_fault = view.quality == LivePathQuality::NoAudio || view.asymmetry != LiveAudioAsymmetry::None;
  if (audio_fault_gate_.Update(presenter_.ActiveCallId(), audio_fault, now_ms)) {
    if (!frame.hint_key.empty()) {
      // A 1:1 call's hint is the presenter's pill (hint_pilled). A group's: the phone layout already shows it as the
      // centered line; don't say it twice. The gate stays consumed.
      if (!frame.hint_pilled &&
          CallAudioFaultToastGate::ShouldToastHint(frame.hint_shown, in_call.status_hint.empty())) {
        UserFeedback::Fail(Tr(frame.hint_key));
      }
    } else if (label_key && label_key[0]) {
      UserFeedback::Fail(Tr(label_key));
    }
  }
}

void CallController::NoteMediaMetrics(CallUiBackend& backend, const CallMediaScreen& frame, const int64_t now_ms) {
  if (!metrics_.Tracking() || now_ms - last_metrics_media_ms_ < 500) {
    return;
  }
  last_metrics_media_ms_ = now_ms;
  CallMetricsTracker::MediaTick tick;
  tick.connected = backend.MediaChromeLive();
  tick.path = frame.health.path_kind;
  tick.quality = frame.health.quality;
  tick.health = frame.health.engine;
  EmitMetrics(metrics_.NoteMedia(presenter_.ActiveCallId(), tick, now_ms, Vitals(now_ms)));
}

void CallController::ApplyDebugSubtitle(IMediaView& media, const LiveHealthView& view, const int64_t now_ms) {
  auto& in_call = in_call_;
  const bool diagnostics = call_ports_.call_diagnostics_enabled && call_ports_.call_diagnostics_enabled();
  in_call.show_debug_subtitle = diagnostics && media.IsActive();
  if (!in_call.show_debug_subtitle) {
    in_call.debug_subtitle = "";
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  if (in_call.debug_subtitle.empty() || now - last_debug_subtitle_ >= kDebugSubtitleInterval) {
    in_call.debug_subtitle = FormatLiveDebugSubtitle(view, now_ms).c_str();
    last_debug_subtitle_ = now;
  }
}

void CallController::ShowCallDetails() {
  if (!AppRuntime::CurrentlyOnUI()) {
    AppRuntime::PostUI([this]() { ShowCallDetails(); });
    return;
  }
  if (phone_layout_ && in_call_.active) {
    // Phones: the signal bar opens (and its sheet's X, scrim and drag close) "how this call got through".
    story_sheet_open_ = !story_sheet_open_;
    in_call_.story_sheet_open = story_sheet_open_ && !in_call_.phone_failed;
    FillStoryLines(MediaShown().story);
    SyncShellState();
    return;
  }
  BindToMessaging();
  auto* backend = Backend();
  if (!backend || !backend->Available() || !in_call_.active) {
    return;
  }
  const CallMediaScreen& frame = presenter_.MediaScreen();
  const bool diagnostics = call_ports_.call_diagnostics_enabled && call_ports_.call_diagnostics_enabled();
  const std::string body = FormatLiveDetailsText(frame.health, util::MonotonicNowMs(), diagnostics, DetailsCopy(frame));
  UserFeedback::Confirm(
      Tr("call.details.title"), body,
      [body](const bool ok) {
        if (!ok) {
          return;
        }
        if (ui::SystemInterface* system = ui::GetSystemInterface()) {
          system->SetClipboardText(body.c_str());
          UserFeedback::Ok(Tr("call.details.copied"));
        }
      },
      Tr("call.details.copy"));
}

LiveDetailsCopy CallController::DetailsCopy(const CallMediaScreen& frame) const {
  const auto& in_call = in_call_;
  const LiveHealthView& view = frame.health;
  LiveDetailsCopy copy;
  copy.elapsed = in_call.elapsed.empty() ? std::string(in_call.subtitle.c_str()) : std::string(in_call.elapsed.c_str());
  const char* path_key = CallPathWordKey(view.path_kind);
  copy.path_label = Tr(path_key[0] ? path_key : "call.details.path.direct");
  copy.quality_label = Tr(CallPathQualityDetailsLabelKey(view.quality));
  copy.mic_label = LevelHint(in_call.mic_level, false, in_call.muted);
  copy.incoming_label = LevelHint(in_call.peer_level, true, false);
  if (!frame.hint_key.empty()) {
    copy.asymmetry_hint = Tr(frame.hint_key);
  }
  if (view.link.available && view.link.rtt_ms >= 0) {
    copy.network_label = Tr("call.details.network.rtt", {{"ms", std::to_string(view.link.rtt_ms)}});
    if (view.link.resend_pct >= 0.0) {
      char pct[16];
      std::snprintf(pct, sizeof(pct), "%.1f", view.link.resend_pct);
      copy.network_label += " · " + Tr("call.details.network.resend", {{"pct", pct}});
    }
  }
  copy.session_id = presenter_.ActiveCallId();
  copy.duration_heading = Tr("call.details.duration");
  copy.path_heading = Tr("call.details.path");
  copy.quality_heading = Tr("call.details.quality");
  copy.mic_heading = Tr("call.details.mic");
  copy.incoming_heading = Tr("call.details.incoming");
  copy.note_heading = Tr("call.details.note");
  copy.network_heading = Tr("call.details.network");
  copy.diagnostics_heading = Tr("call.details.diagnostics");
  copy.session_heading = "call_id"; // the diagnostics' own label, as it always read
  return copy;
}

bool CallController::RenderDemoScene(const int64_t now_ms) {
  static const std::pair<std::string, int64_t> spec = []() {
    const char* env = std::getenv("PP_DEMO_CALL");
    return env && env[0] ? ParseDemoCallScene(env) : std::pair<std::string, int64_t>{};
  }();
  if (spec.first.empty()) {
    return false;
  }
  if (demo_started_ms_ == 0) {
    demo_started_ms_ = now_ms - spec.second;
  }
  if (demo_ended_) {
    return true;
  }
  const DemoCallFrame f = DemoCallSceneAt(spec.first, now_ms - demo_started_ms_, now_ms);
  if (!f.valid) {
    return false;
  }
  phone_layout_ = shell_call_chrome_.phone_layout && shell_call_chrome_.phone_layout();
  if (f.call_back) {
    // V064: the call taken is over; its place offers the call End & accept ended back (once).
    if (!demo_call_back_offered_) {
      demo_call_back_offered_ = true;
      ClearInCall();
      ClearRing();
      SyncShellState();
      OfferCallBack(*f.call_back);
    }
    return true;
  }
  if (f.awaiting_invite) {
    if (!ring_.awaiting_invite) {
      RenderAwaitingRing(); // built directly, as the tapped alert would, without PendingNotificationTap
    }
    ringtone_.Stop();
    return true;
  }
  switch (f.screen.kind) {
    case CallScreen::Kind::Ringing:
      RenderRing(f.screen, now_ms);
      ringtone_.Stop();
      return true;
    case CallScreen::Kind::Answering:
      RenderAnswering(f.screen, demo_media_.StepAnswering(f.screen, now_ms, util::NowUnixMs()), now_ms);
      ringtone_.Stop();
      return true;
    case CallScreen::Kind::InCall:
      RenderDemoInCall(f, now_ms);
      return true;
    case CallScreen::Kind::None:
      break;
  }
  return false;
}

void CallController::RenderDemoInCall(const DemoCallFrame& f, const int64_t now_ms) {
  ClearRing();
  // The scene's made-up media through the presenter's own decisions (status line, hold, reconnect, story).
  CallMediaFacts facts = DemoCallMediaFacts(f, now_ms);
  facts.wall_ms = util::NowUnixMs(); // the story's time of day
  const CallMediaScreen& frame = demo_media_.Step(f.screen, facts, DemoCallHealth(f));
  FillInCallFromScreen(f.screen, now_ms);
  in_call_.stage_visible = f.video_stage;
  in_call_.show_camera = true;
  in_call_.camera_on = f.video_stage;
  in_call_.camera_front = f.video_stage;
  in_call_.show_flip = f.video_stage;
  in_call_.remote_placeholder = "";
  in_call_.on_hold = frame.media.on_hold;
  ApplyStatusLine(f.screen, frame, now_ms);
  ApplyConnectStory(frame);
  ApplyCardLine(frame);
  MediaEngineHealth engine; // the scene's made-up levels, for the speaking rings and the spotlight
  for (const auto& [identity, level] : f.levels) {
    for (const CallRosterParticipantState& row : in_call_.roster) {
      if (identity == row.identity.c_str()) {
        engine.streams.push_back({.stream_id = RowStream(row), .peak_level = level});
      }
    }
  }
  NoteActiveSpeaker(engine, f.self_level, now_ms);
  if (f.video_stage) {
    SubmitDemoCameras(f.screen.status == CallScreen::Status::Connected && !frame.media.on_hold, now_ms);
  }
  SyncShellState();
}

void CallController::SubmitDemoCameras(const bool peer_shown, const int64_t now_ms) {
  // Stand-in cameras, ours blue and theirs warm, so the 1:1 swap shows on the simulator.
  in_call_.local_preview = true;
  in_call_.remote_video = peer_shown;
  if (now_ms - demo_frames_ms_ < 1000) {
    return;
  }
  const uint64_t seq = static_cast<uint64_t>(now_ms);
  static constexpr uint8_t kSelfTop[3] = {40, 90, 200}, kSelfBottom[3] = {20, 30, 70};
  static constexpr uint8_t kPeerTop[3] = {230, 140, 60}, kPeerBottom[3] = {120, 40, 90};
  CallVideoTileRenderer::Instance().SubmitLocalFrame(DemoCameraFrame(seq, kSelfTop, kSelfBottom));
  if (peer_shown) {
    CallVideoTileRenderer::Instance().SubmitRemoteFrame(DemoCameraFrame(seq, kPeerTop, kPeerBottom));
  } else {
    CallVideoTileRenderer::Instance().ClearRemote();
  }
  demo_frames_ms_ = now_ms;
}

void CallController::EndDemoScene() {
  if constexpr (kUiDemoBuild) {
    if (demo_started_ms_ != 0 && !demo_ended_) {
      demo_ended_ = true;
      ClearInCall();
      ClearRing();
      SyncShellState();
    }
  }
}

CallConflictNames CallController::ConflictNames(const std::string& caller_label, const bool conflict,
                                                const CallScreen::EndingCall& ending, const int64_t now_ms) {
  CallConflictNames names;
  names.caller = caller_label;
  if (!conflict) {
    return names;
  }
  names.same_peer = ending.same_peer;
  names.ending_group = ending.group;
  // A group's call: the group's name; a 1:1 call: its peer's.
  names.ending = ending.group ? GroupTitle(ending.thread_id, now_ms) : PeerLabelFor(ending.peer_identity);
  return names;
}

std::string CallController::GroupTitle(const std::string& thread_id, const int64_t now_ms) {
  if (thread_id.empty() || !call_ports_.get_thread) {
    return {};
  }
  // Read again every kGroupTitleReadMs (a rename shows; a thread not readable yet is tried again), per thread: a ring
  // over a call reads both the ringing group's name and the ending one's.
  GroupTitleRead& read = group_titles_[thread_id];
  if (!read.title.empty() && now_ms - read.read_ms < kGroupTitleReadMs) {
    return read.title;
  }
  read.read_ms = now_ms;
  read.title.clear();
  if (auto thread = call_ports_.get_thread(thread_id); thread && *thread) {
    read.title = (*thread)->local_title.empty() ? (*thread)->title : (*thread)->local_title;
  }
  return read.title;
}

void CallController::FillRingPhoneFields(const CallScreen& screen, const std::string& caller_label,
                                         const int64_t now_ms) {
  ring_.group = screen.ring_group;
  rung_call_id_ = screen.ring_call_id; // every ring shown, group or 1:1: RenderStorySteps reads this call's kind
  rung_video_ = screen.ring_video;
  if (screen.ring_group) {
    std::string title = GroupTitle(screen.thread_id, now_ms);
    ring_.phone_title = (title.empty() ? caller_label : title).c_str();
    ring_.phone_subtitle =
        Tr(screen.ring_video ? "call.ring.phone.group_video" : "call.ring.phone.group_voice", {{"name", caller_label}})
            .c_str();
    ring_.has_avatar = false;
    ring_.avatar_src = "";
    ring_.avatar_letter = "";
    ring_.avatar_tone = 2;
    ring_.caller_unknown = false;
    FillRingSteps(false, ring_.phone_title.c_str(), CallRingMedia::Unknown); // a group keeps its subtitle
    FillRingSelfAvatar();
    return;
  }
  ring_.phone_title = caller_label.c_str();
  ring_.phone_subtitle = Tr(screen.ring_video ? "call.ring.phone.video" : "call.ring.phone.voice").c_str();
  const AvatarGlyph glyph = MakeAvatarGlyph(caller_label, screen.caller_identity);
  ring_.avatar_letter = glyph.letter.c_str();
  ring_.avatar_tone = glyph.tone;
  const std::string photo = IconPath(screen.caller_identity);
  ring_.has_avatar = !photo.empty();
  ring_.avatar_src = photo.c_str();
  ring_.caller_unknown = CallerNameFor(screen.caller_identity).unknown && photo.empty();
  FillRingSteps(false, caller_label, screen.ring_video ? CallRingMedia::Video : CallRingMedia::Voice);
  FillRingSelfAvatar();
}

namespace {

/** Our avatar fields, the same names on the ring and the in-call state. */
template <class State>
void SetSelfAvatar(State& state, const AvatarGlyph& glyph, const std::string& photo) {
  state.self_avatar_letter = glyph.letter.c_str();
  state.self_avatar_tone = glyph.tone;
  state.self_has_avatar = !photo.empty();
  state.self_avatar_src = photo.c_str();
}

std::string RingStepText(const CallRingStep& step) {
  return step.key.empty() ? step.text : Tr(step.key);
}

} // namespace

void CallController::FillRingSteps(const bool awaiting_invite, const std::string& caller, const CallRingMedia media) {
  const auto steps = CallRingSteps(awaiting_invite, caller, media);
  ring_.step1 = RingStepText(steps[0]).c_str();
  ring_.step2 = RingStepText(steps[1]).c_str();
  ring_.step3 = RingStepText(steps[2]).c_str();
  ring_.step2_current = steps[1].state == CallRingStep::State::Current;
  ring_.step3_done = steps[2].state == CallRingStep::State::Done;
}

std::string CallController::LocalIdentity() const {
  return call_ports_.local_account_identity ? call_ports_.local_account_identity().value_or(std::string{})
                                            : std::string{};
}

void CallController::FillRingSelfAvatar() {
  // No local identity before the unlock: the letter of "You" and tone 0, replaced in place once it is readable.
  const std::string self = LocalIdentity();
  ring_self_watch_.Remember(self);
  SetSelfAvatar(ring_, MakeAvatarGlyph(Tr("call.label.you"), self), IconPath(self));
}

void CallController::FillPhoneCallFields(const CallScreen& screen, const int64_t now_ms) {
  auto& in_call = in_call_;
  const bool answering = screen.kind == CallScreen::Kind::Answering;
  const bool group = answering ? screen.ring_group : screen.group;
  const std::string& peer = answering ? screen.caller_identity : screen.peer_identity;
  in_call.video = answering ? screen.answered_video : screen.video;
  // Every frame: names and photos come from the call's cache (CallRosterCache), not from disk each time.
  roster_cache_.ForCall(screen.call_id);
  const CallRosterCache::Lookups lookups = RosterLookups();
  const CallerName caller =
      peer.empty() ? CallerName{.label = {}, .unknown = false} : roster_cache_.Name(peer, now_ms, lookups);
  const std::string& name = caller.label;
  if (group) {
    const std::string title = GroupTitle(screen.thread_id, now_ms);
    in_call.phone_title = title.empty() ? in_call.title : title.c_str();
  } else {
    in_call.phone_title =
        name.empty() ? Tr("call.label.them").c_str() : name.c_str(); // a peer unknown by name reads "Stranger"
  }
  const AvatarGlyph peer_glyph = MakeAvatarGlyph(name, peer);
  in_call.peer_avatar_letter = peer_glyph.letter.c_str();
  in_call.peer_avatar_tone = peer_glyph.tone;
  const std::string peer_photo = roster_cache_.Icon(peer, now_ms, lookups);
  in_call.peer_has_avatar = !peer_photo.empty();
  in_call.peer_avatar_src = peer_photo.c_str();
  in_call.peer_unknown = !group && caller.unknown && peer_photo.empty();
  FillSelfAvatar(screen, now_ms);

  // Couldn't connect / disconnected: the failure page says it plainly; why is in the log (#31 / #37).
  using Status = CallScreen::Status;
  in_call.phone_failed =
      !answering && (screen.status == Status::CouldntConnect || screen.status == Status::Disconnected);
  in_call.offer_redial = !answering && OffersRedial(screen);
  if (screen.status == Status::Disconnected) {
    in_call.failed_text = Tr("call.status.disconnected").c_str();
  } else if (group || screen.hint_missing_mic) {
    in_call.failed_text = Tr("call.status.couldnt_connect").c_str();
  } else {
    in_call.failed_text = Tr("call.error.peer_unreachable").c_str();
  }
  in_call.story_sheet_open = story_sheet_open_ && !in_call.phone_failed;
}

void CallController::FillSelfAvatar(const CallScreen& screen, const int64_t now_ms) {
  std::string self;
  for (const CallScreen::Member& member : screen.members) {
    if (member.is_local) {
      self = member.identity;
    }
  }
  if (self.empty() && call_ports_.local_account_identity) {
    self = call_ports_.local_account_identity().value_or(std::string{});
  }
  SetSelfAvatar(in_call_, MakeAvatarGlyph(Tr("call.label.you"), self),
                roster_cache_.Icon(self, now_ms, RosterLookups()));
}

void CallController::ApplyConnectStory(const CallMediaScreen& frame) {
  // Both layouts: the phone page draws all of it, the desktop's call card its current step (ApplyCardLine).
  const CallStoryView& v = frame.story;
  in_call_.story_active = v.connecting && !in_call_.phone_failed;
  RenderStorySteps(v);
  RenderStorySignal(v);
  RenderReconnectCapsule(frame.reconnect);
  if (story_sheet_open_) {
    FillStoryLines(v);
  }
}

void CallController::RenderStorySteps(const CallStoryView& v) {
  auto& in_call = in_call_;
  const std::string name = in_call.phone_title.c_str();
  const CallStorySteps steps = CallStoryLines(v, in_call.show_roster);
  in_call.story_step_count = static_cast<int>(steps.keys.size());
  in_call.story_stage = steps.shown;
  // Which lead rows, the spark's side and the scroll are the presenter's (PlanCallStoryList); this renders them.
  // The kind the call rang with; the answering page only knows what was accepted for a ring this device did not see.
  const bool video = std::string(in_call.call_id.c_str()) == rung_call_id_ ? rung_video_ : in_call.video;
  const int page_dp = shell_call_chrome_.call_page_height_dp ? shell_call_chrome_.call_page_height_dp() : 0;
  const CallStoryList plan =
      PlanCallStoryList({.view = v,
                         .story_active = in_call.story_active,
                         .group = in_call.show_roster,
                         .video_stage = in_call.stage_visible,
                         .caller = name,
                         .media = video ? CallRingMedia::Video : CallRingMedia::Voice,
                         .page_height_dp = page_dp,
                         .hint_shown = !in_call.status_hint.empty() || !in_call.quality_hint.empty(),
                         .debug_shown = in_call.show_debug_subtitle});
  in_call.story_inbound = plan.inbound;
  in_call.story_lead.clear();
  for (const CallRingStep& lead : plan.lead) {
    in_call.story_lead.push_back(RingStepText(lead));
  }
  in_call.story_offset =
      (plan.scroll_rows > 0 ? "-" + std::to_string(plan.scroll_rows * call_page_dp::kStepRow) + "dp" : "0dp").c_str();
  in_call.story_clip = (plan.clip_dp > 0 ? std::to_string(plan.clip_dp) + "dp" : "auto").c_str();
  ui::String* const shown[] = {&in_call.story_step1, &in_call.story_step2, &in_call.story_step3, &in_call.story_step4,
                               &in_call.story_step5};
  for (size_t i = 0; i < std::size(shown); ++i) {
    *shown[i] = i < steps.keys.size() ? Tr(steps.keys[i], {{"name", name}}).c_str() : "";
  }
}

void CallController::RenderStorySignal(const CallStoryView& v) {
  auto& in_call = in_call_;
  in_call.result_text = v.result_shown ? Tr("call.story.result", {{"how", Tr(CallRouteResultKey(v.result_route))},
                                                                  {"seconds", FormatTenths(v.connect_tenths)}})
                                             .c_str()
                                       : "";
  in_call.result_fading = v.result_shown && v.result_fading;
  in_call.signal_shown = v.signal_shown && !in_call.phone_failed;
  in_call.signal_bars = v.signal_bars;
  in_call.signal_tone = v.signal_tone == CallSignalTone::Good ? 0 : (v.signal_tone == CallSignalTone::Fair ? 1 : 2);
  const char* word = CallSignalWordKey(v.signal_quality);
  in_call.signal_word = word[0] ? Tr(word).c_str() : "";
  // "The line got slower" goes to the standard bottom pill, once each time the story raises it (the throttle in
  // CallConnectStory keeps raises >= 30 s apart, so the None gap between two raises is always seen); other notices
  // stay in the top strip.
  if (v.notice == CallStoryNotice::Slow && last_story_notice_ != CallStoryNotice::Slow) {
    UserFeedback::Note(Tr(CallStoryNoticeKey(CallStoryNotice::Slow)));
  }
  last_story_notice_ = v.notice;
  const char* notice = v.notice == CallStoryNotice::Slow ? "" : CallStoryNoticeKey(v.notice);
  in_call.notice_text = notice[0] ? Tr(notice).c_str() : "";
  in_call.notice_fading = v.notice_fading;
}

void CallController::RenderReconnectCapsule(const CallReconnectView& rc) {
  const char* key = CallReconnectKey(rc.kind);
  in_call_.reconnect_text = key[0] ? Tr(key).c_str() : "";
  in_call_.reconnect_ok = rc.kind == CallReconnectKind::Restored;
  in_call_.reconnect_fading = rc.fading;
  in_call_.reconnect_dim = rc.timer_dim;
}

void CallController::ApplyCardLine(const CallMediaScreen& frame) {
  auto& in_call = in_call_;
  if (in_call.phone_failed) {
    in_call.card_status = in_call.failed_text;
    in_call.card_note = in_call.status_hint;
    in_call.card_dim = false;
    return;
  }
  const CallCardLine line = DecideCallCardLine({
      .connecting = frame.story.connecting,
      .line = frame.line.kind,
      .on_hold = frame.media.on_hold,
      .reconnecting =
          frame.reconnect.kind == CallReconnectKind::Reconnecting || frame.reconnect.kind == CallReconnectKind::Offline,
      .video = in_call.stage_visible,
      .group = in_call.show_roster,
      .route = frame.story.route,
      .hint = !in_call.status_hint.empty() || !in_call.quality_hint.empty(),
      .video_paused = frame.media.video_send_paused,
  });
  switch (line.kind) {
    case CallCardLineKind::Step: {
      const ui::String* const steps[] = {&in_call.story_step1, &in_call.story_step2, &in_call.story_step3,
                                         &in_call.story_step4, &in_call.story_step5};
      const int count = std::clamp(in_call.story_step_count, 1, 5);
      in_call.card_status = *steps[std::clamp(in_call.story_stage, 0, count - 1)];
      if (in_call.card_status.empty()) {
        in_call.card_status = in_call.subtitle;
      }
      // The taller card's three rows (DEV/PLAN-desktop-call-ui.md, mockup "接通中"): which steps, which is current.
      const CallCardSteps rows = DecideCallCardSteps(count, in_call.story_stage);
      ui::String* const card_rows[] = {&in_call.card_step1, &in_call.card_step2, &in_call.card_step3};
      for (int i = 0; i < 3; ++i) {
        *card_rows[i] = rows.first + i < count ? *steps[rows.first + i] : ui::String{};
      }
      in_call.card_step_current = rows.current;
      break;
    }
    case CallCardLineKind::Live:
      in_call.card_status = line.status_key[0] && !in_call.elapsed.empty()
                                ? Tr(line.status_key, {{"elapsed", in_call.elapsed.c_str()}}).c_str()
                                : in_call.subtitle;
      break;
    case CallCardLineKind::Reason:
      in_call.card_status = in_call.subtitle;
      break;
  }
  if (line.note_is_hint) {
    in_call.card_note = !in_call.status_hint.empty() ? in_call.status_hint : in_call.quality_hint;
  } else {
    in_call.card_note = line.note_key[0] ? Tr(line.note_key).c_str() : "";
  }
  in_call.card_dim = line.dim;
}

void CallController::FillStoryLines(const CallStoryView& v) {
  auto& in_call = in_call_;
  const std::string name = in_call.phone_title.c_str();
  const bool group = in_call.show_roster;
  in_call.story_lines.clear();
  for (size_t i = 0; i < v.events.size(); ++i) {
    const CallStoryEvent& event = v.events[i];
    CallStoryLine line;
    if (i == 0 || (event.at_ms == 0 && event.call_ms < 0)) {
      // Where the story starts (or a call found already live): the time of day, never a "0.0 s".
      line.time = MessageClockLabel(event.wall_ms);
    } else if (event.call_ms >= 0) {
      line.time = FormatMinSec(event.call_ms / 1000); // after connect: on the call's clock
    } else {
      line.time = Tr("call.story.seconds", {{"seconds", FormatTenths((event.at_ms + 50) / 100)}});
    }
    using Kind = CallStoryEvent::Kind;
    switch (event.kind) {
      case Kind::Placed:
        line.text = Tr("call.story.event.placed", {{"name", name}});
        break;
      case Kind::Answered:
        line.text = Tr(group ? "call.story.event.joined" : "call.story.event.answered");
        break;
      case Kind::PeerAnswered:
        line.text = Tr("call.story.event.peer_answered", {{"name", name}});
        break;
      case Kind::Connected:
        line.text = Tr(group ? "call.story.event.group_connected" : CallRouteEventKey(event.route));
        line.secure = true;
        break;
      case Kind::Encrypted:
        line.text = Tr(group ? "call.story.event.group_encrypted" : "call.story.event.encrypted");
        line.secure = true;
        break;
      case Kind::Closer:
        line.text = Tr("call.story.event.closer", {{"name", name}});
        line.secure = true;
        break;
    }
    in_call.story_lines.push_back(std::move(line));
  }
  in_call.story_how = Tr(CallRouteHowKey(v.route)).c_str();
}

} // namespace pbr
