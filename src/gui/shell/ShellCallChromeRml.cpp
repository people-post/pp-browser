#include "gui/shell/ShellCallChromeRml.h"

#include "foundation/i18n/LocalizationService.h"
#include "feature/presenters/CallStepScroll.h"
#include "gui/shell/ShellLayoutRml.h"
#include "lib/ui/CallChipDock.h"

#include <algorithm>
#include <cstdio>
#include <cmath>
#include <cstring>
#include <sstream>

namespace pbr {

namespace {

/**
 * The call's status line: the words, and before them a small amber warning triangle while the call audio is broken
 * (`call_in_progress_subtitle_warning`). The row is one group that the parent centres or aligns; `row_class` sizes
 * the triangle to the line's height, `p_class` / `p_attrs` are the words' own.
 */
void AppendStatusLine(std::ostringstream& out, const char* row_class, const char* p_class, const char* p_attrs) {
  out << "<div class=\"call-status-row " << row_class << "\">"
      << "<span class=\"call-status-warn\" data-if=\"call_in_progress_subtitle_warning\">"
      << "<svg src=\"../icons/v2/alert-triangle.svg\" width=\"18\" height=\"18\"></svg></span>"
      << "<p class=\"" << p_class << "\" " << p_attrs << ">{{call_in_progress_subtitle}}</p></div>";
}

/** V060: "On hold" with a pause icon, while `when` (a data expression) holds. */
void AppendHoldPill(std::ostringstream& out, const char* when, const char* extra_class) {
  out << "<div class=\"call-hold-pill" << extra_class << "\" data-if=\"" << when << "\">"
      << "<svg src=\"../icons/pause.svg\" width=\"14\" height=\"14\" crop-to-content=\"true\"></svg>"
      << "<span class=\"call-hold-pill-text\">" << Tr("call.placeholder.on_hold") << "</span></div>";
}

/** V067: "Reconnecting…" on a person nothing has come from for a few seconds, while `when` holds. */
void AppendReconnectingPill(std::ostringstream& out, const char* when, const char* extra_class) {
  out << "<div class=\"call-hold-pill call-reconnect-pill" << extra_class << "\" data-if=\"" << when << "\">"
      << "<svg src=\"../icons/sync.svg\" width=\"14\" height=\"14\" crop-to-content=\"true\"></svg>"
      << "<span class=\"call-hold-pill-text\">" << Tr("call.placeholder.reconnecting") << "</span></div>";
}

/**
 * A group call's spotlit tile / card has one small round corner button: fill (cropped) <-> fit (the whole frame). It
 * is a SIBLING of the tile, never inside it: the tile's own click returns to the grid, and a click on a child would
 * bubble up to it. The icon shows what the next tap does. (A 1:1 call keeps its double tap instead: V069.)
 */
void AppendSpotlightFitButton(std::ostringstream& out, const char* button_class, const bool filling) {
  out << "<button class=\"" << button_class << "\" type=\"button\" data-event-click=\"call_spotlight_fit()\">"
      << "<svg src=\"../icons/" << (filling ? "window-minimize" : "window-maximize")
      << ".svg\" width=\"18\" height=\"18\" crop-to-content=\"true\"></svg></button>";
}

/** Where a roster card sits on the wide picture: in a grid cell (the cell takes the events), in the strip, or alone. */
enum class RosterCardPlace { Alone, GridCell, StripCard };

/**
 * One card per row of the bound array `rows` (data-for), with `events` on the card and its tile drawn `tile_fit`
 * ("fit": the whole frame; "fill": cover the tile, cropped).
 */
void AppendRosterCards(std::ostringstream& out, const char* rows, const char* card_class, const char* events,
                       const char* tile_fit, const RosterCardPlace place = RosterCardPlace::Alone) {
  // The grid's cell takes the click and the room (its padding is the gap between tiles); we are the corner window, so
  // we are no tile of the grid or of the strip.
  if (place == RosterCardPlace::GridCell) {
    out << "<div data-for=\"p : " << rows << "\" data-if=\"!p.is_local\" class=\"call-grid-cell\" " << events << ">";
  }
  out << "<div ";
  if (place != RosterCardPlace::GridCell) {
    out << "data-for=\"p : " << rows << "\" ";
  }
  if (place == RosterCardPlace::StripCard) {
    out << "data-if=\"!p.is_local\" ";
  }
  out << "class=\"shell-call-peer-card " << card_class << "\" data-class-shell-call-peer-card--on-hold=\"p.on_hold\" "
      << "data-class-shell-call-peer-card--reconnecting=\"p.reconnecting\" "
      << "data-class-shell-call-peer-card--speaking=\"p.speaking\" "
      << (place == RosterCardPlace::GridCell ? "" : events) << ">";
  out << "<call-video-tile class=\"shell-call-peer-tile\" tile=\"local\" fit=\"" << tile_fit
      << "\" "
         "data-if=\"p.is_local && call_in_progress_local_preview\"></call-video-tile>";
  out << "<call-video-tile class=\"shell-call-peer-tile\" tile=\"peer\" data-attr-stream=\"p.stream_id\" fit=\""
      << tile_fit << "\" data-if=\"!p.is_local && p.has_remote_video\"></call-video-tile>";
  out << "<div class=\"shell-call-peer-avatar\" "
         "data-if=\"!p.has_avatar && ((p.is_local && !call_in_progress_local_preview) || "
         "(!p.is_local && !p.has_remote_video))\" "
         "data-class-avatar-tone-0=\"p.avatar_tone == 0\" "
         "data-class-avatar-tone-1=\"p.avatar_tone == 1\" "
         "data-class-avatar-tone-2=\"p.avatar_tone == 2\" "
         "data-class-avatar-tone-3=\"p.avatar_tone == 3\" "
         "data-class-avatar-tone-4=\"p.avatar_tone == 4\" "
         "data-class-avatar-tone-5=\"p.avatar_tone == 5\" "
         "data-class-avatar-tone-6=\"p.avatar_tone == 6\" "
         "data-class-avatar-tone-7=\"p.avatar_tone == 7\">"
         "<p class=\"avatar-letter\">{{p.avatar_letter}}</p></div>";
  // A photo sits in a round clip frame: the engine does not round an <img>.
  out << "<div class=\"shell-call-peer-avatar shell-call-peer-avatar--photo\" data-if=\"p.has_avatar && "
         "((p.is_local && !call_in_progress_local_preview) || (!p.is_local && !p.has_remote_video))\">"
         "<img class=\"shell-call-peer-avatar-image\" data-attr-src=\"p.avatar_src\"/></div>";
  out << "<p class=\"text-sm shell-call-peer-name\">{{p.name}}</p>";
  out << "<p class=\"text-xs shell-call-peer-stall\" data-if=\"p.guest\">" << Tr("call.guest.label") << "</p>";
  out << "<p class=\"text-xs shell-call-peer-stall\" "
         "data-if=\"!p.is_local && p.video_enabled && !p.has_remote_video && !p.reconnecting\" "
         ">{{call_in_progress_remote_placeholder}}</p>";
  AppendHoldPill(out, "p.on_hold", "");
  AppendReconnectingPill(out, "p.reconnecting && !p.on_hold", "");
  out << "<p class=\"text-xs shell-call-peer-stall\" data-if=\"p.video_paused && !p.is_local && !p.on_hold\">"
      << Tr("call.placeholder.camera_paused") << "</p>";
  out << "<p class=\"text-xs shell-call-peer-stall\" data-if=\"p.is_local && p.camera_resuming\">"
      << Tr("call.placeholder.camera_resuming") << "</p>";
  out << "<div class=\"shell-call-peer-badges row\">";
  out << "<svg data-if=\"p.audio_muted\" src=\"../icons/mic-off.svg\" width=\"14\" height=\"14\" "
         "crop-to-content=\"true\"></svg>";
  out << "<svg data-if=\"p.video_enabled\" src=\"../icons/video.svg\" width=\"14\" height=\"14\" "
         "crop-to-content=\"true\"></svg>";
  out << "</div></div>";
  if (place == RosterCardPlace::GridCell) {
    out << "</div>";
  }
}

/** Text written into the markup (names, the sheet's lines): no tags, no entities, no data expressions. */
std::string Plain(const std::string& text) {
  std::string out;
  out.reserve(text.size());
  for (const char c : text) {
    if (c != '<' && c != '>' && c != '&' && c != '"' && c != '{' && c != '}') {
      out += c;
    }
  }
  return out;
}

/**
 * G022: the banner of a group someone in the call made with everyone here (Join / Not now), else "Make a group…" when
 * the call offers it. `phone`: the phone call page's look (else the desktop bar's). Text is written into the markup.
 */
void AppendGroupOffer(std::ostringstream& out, const CallInProgressState& call, const bool phone) {
  const char* variant = phone ? " call-group-offer--phone" : "";
  if (!call.group_invite_text.empty()) {
    out << "<div class=\"call-group-offer" << variant << "\">";
    out << "<p class=\"call-group-offer-text\">" << Plain(call.group_invite_text.c_str()) << "</p>";
    out << "<div class=\"call-group-offer-actions\">";
    out << "<button class=\"call-group-offer-btn\" type=\"button\" data-event-click=\"call_group_not_now()\">"
        << Tr("call.group_invite.not_now") << "</button>";
    out << "<button class=\"call-group-offer-btn call-group-offer-btn--primary\" type=\"button\" "
           "data-event-click=\"call_group_join()\">"
        << Tr("call.group_invite.join") << "</button>";
    out << "</div></div>";
    return;
  }
  if (call.show_make_group) {
    out << "<div class=\"call-make-group-row" << (phone ? " call-make-group-row--phone" : "") << "\">";
    out << "<button class=\"call-make-group" << (phone ? " call-make-group--phone" : "")
        << "\" type=\"button\" "
           "data-event-click=\"call_make_group()\">"
        << "<svg src=\"../icons/group.svg\" width=\"16\" height=\"16\" crop-to-content=\"true\"></svg>"
        << "<span class=\"call-make-group-label\">" << Tr("call.make_group") << "</span></button></div>";
  }
}

/**
 * V062: the guests this device may do something about — "Erin · Bob's guest" with "Add Erin to the group" and
 * "Remove from call…" (it asks first). `phone`: the phone call page's look. Text is written into the markup.
 */
void AppendGuestActions(std::ostringstream& out, const CallInProgressState& call, const bool phone) {
  for (const CallGuestActionState& guest : call.guest_actions) {
    std::string identity = Plain(guest.identity.c_str());
    std::erase(identity, '\''); // inside a quoted event argument
    out << "<div class=\"call-group-offer" << (phone ? " call-group-offer--phone" : "") << "\">";
    out << "<p class=\"call-group-offer-text\">" << Plain(guest.line.c_str()) << "</p>";
    out << "<div class=\"call-group-offer-actions\">";
    if (!guest.add_to_group_label.empty()) {
      out << "<button class=\"call-group-offer-btn\" type=\"button\" data-event-click=\"call_guest_add_to_group('"
          << identity << "')\">" << Plain(guest.add_to_group_label.c_str()) << "</button>";
    }
    if (guest.can_remove) {
      out << "<button class=\"call-group-offer-btn\" type=\"button\" data-event-click=\"call_guest_remove('" << identity
          << "')\">" << Tr("call.guest.remove") << "</button>";
    }
    out << "</div></div>";
  }
}

/** A round avatar on the phone call pages: the group icon on the group colour, a photo, or the initial. */
void AppendAvatar(std::ostringstream& out, const char* size_class, const bool group, const bool has_photo,
                  const std::string& photo, const std::string& letter, const int tone, const bool unknown = false) {
  if (unknown && !group && !has_photo) { // nobody known: the silhouette (its own circle clip), at the size class
    const char* px = std::strstr(size_class, "--big") ? "120" : std::strstr(size_class, "--pair") ? "76" : "72";
    out << "<div class=\"call-phone-avatar call-phone-avatar--unknown avatar-tone-0 " << size_class << "\">"
        << "<svg src=\"../icons/v2/unknown-caller.svg\" width=\"" << px << "\" height=\"" << px << "\"></svg></div>";
    return;
  }
  if (group) {
    out << "<div class=\"call-phone-avatar call-phone-avatar--group " << size_class << "\">"
        << "<svg src=\"../icons/v2/group.svg\" width=\"48\" height=\"48\"></svg></div>";
    return;
  }
  if (has_photo) {
    // A round clip frame with a plain <img> in it: the engine does not round an <img> itself.
    out << "<div class=\"call-phone-avatar call-phone-avatar--photo " << size_class
        << "\"><img class=\"call-phone-avatar-image\" src=\"" << Plain(photo) << "\"/></div>";
    return;
  }
  out << "<div class=\"call-phone-avatar avatar-tone-" << (tone & 7) << " " << size_class << "\">"
      << "<p class=\"avatar-letter\">" << Plain(letter) << "</p></div>";
}

/**
 * PP's own signal: two dots joined by a line and four bars (DESIGN-pp-ui 8.12, 2026-11-04), not the phone's cell
 * bars. Bound: it changes at most every 500 ms and dirties only its own variables. A tap opens the
 * "how this call got through" sheet; inside the sheet it is the same picture without the tap.
 */
void AppendSignal(std::ostringstream& out, const char* extra_class, const bool tappable) {
  out << "<" << (tappable ? "button type=\"button\" data-event-click=\"call_details()\"" : "div")
      << " class=\"call-phone-signal " << extra_class << "\" "
      << "data-class-call-phone-signal--fair=\"call_in_progress_signal_tone == 1\" "
      << "data-class-call-phone-signal--poor=\"call_in_progress_signal_tone == 2\">";
  out << "<div class=\"call-phone-signal-link\"><div class=\"call-phone-signal-dot\"></div>"
         "<div class=\"call-phone-signal-line\"></div><div class=\"call-phone-signal-dot\"></div></div>";
  out << "<div class=\"call-phone-signal-bars\">";
  for (int i = 1; i <= 4; ++i) {
    out << "<div class=\"call-phone-signal-bar call-phone-signal-bar--" << i << "\" "
        << "data-class-call-phone-signal-bar--on=\"call_in_progress_signal_bars >= " << i << "\"></div>";
  }
  out << "</div>";
  out << "<span class=\"call-phone-signal-word\" data-if=\"call_in_progress_signal_word != ''\">"
         "{{call_in_progress_signal_word}}</span>";
  out << (tappable ? "</button>" : "</div>");
}

/** In a call's head: the signal bar once connected, after the just-connected line has gone. */
void AppendSignalSlot(std::ostringstream& out, const char* extra_class) {
  out << "<div class=\"call-phone-signal-slot\" "
         "data-if=\"call_in_progress_signal_shown && call_in_progress_result_text == ''\">";
  AppendSignal(out, extra_class, true);
  out << "</div>";
}

/**
 * What the user can act on or should know while the call runs (the bar's old status hint: no microphone, the group
 * needs a host, the path being switched; else "you can't hear them"), and, with call diagnostics on, its technical
 * line. Under the status on every phone page.
 */
void AppendHints(std::ostringstream& out) {
  out << "<p class=\"call-phone-hint\" data-if=\"call_in_progress_status_hint != ''\">"
         "{{call_in_progress_status_hint}}</p>";
  out << "<p class=\"call-phone-hint\" data-if=\"call_in_progress_status_hint == '' && "
         "call_in_progress_quality_hint != ''\">{{call_in_progress_quality_hint}}</p>";
  out << "<p class=\"call-phone-debug\" data-if=\"call_in_progress_show_debug_subtitle\">"
         "{{call_in_progress_debug_subtitle}}</p>";
}

/** "Connected directly, 0.9 s" right after connecting; it fades after 4 s (the class's transition). */
void AppendResult(std::ostringstream& out) {
  out << "<div class=\"call-phone-result\" data-if=\"call_in_progress_result_text != ''\" "
         "data-class-call-phone-result--fading=\"call_in_progress_result_fading\">";
  out << "<span class=\"call-phone-result-check\"><svg src=\"../icons/v2/check.svg\" width=\"12\" "
         "height=\"12\"></svg></span>";
  out << "<span class=\"call-phone-result-text\">{{call_in_progress_result_text}}</span></div>";
}

/** The line between the pair's avatars with the spark on it (RCSS keyframes; only while connecting or ringing). */
void AppendPairPath(std::ostringstream& out, const bool inbound) {
  out << "<div class=\"call-phone-pair-path" << (inbound ? " call-phone-pair-path--inbound" : "")
      << "\"><div class=\"call-phone-pair-dots\">";
  for (int i = 0; i < 9; ++i) {
    out << "<div class=\"call-phone-pair-dot\"></div>";
  }
  out << "</div><div class=\"call-phone-pair-spark\"></div></div>";
}

/** Under the pair: "You" small, the other party (`them`: text or a data expression) bigger and bold. */
void AppendPairNames(std::ostringstream& out, const char* them) {
  out << "<div class=\"call-phone-pair-names\"><p class=\"call-phone-pair-name\">" << Tr("call.label.you")
      << "</p><p class=\"call-phone-pair-name call-phone-pair-name--peer\">" << them << "</p></div>";
}

/** One done row (a ✓) with its words written into the markup. */
void AppendDoneStep(std::ostringstream& out, const std::string& text) {
  out << "<div class=\"call-phone-step call-phone-step--done\"><div class=\"call-phone-step-dot\">"
         "<svg src=\"../icons/v2/check.svg\" width=\"12\" height=\"12\"></svg></div>"
         "<p class=\"call-phone-step-text\">"
      << Plain(text) << "</p></div>";
}

/**
 * The connection steps before connect (3 for a group, up to 5 for a 1:1 call), all always shown: the ones passed as ✓
 * (done), the one in progress with its moving dot (current), and the ones not reached yet as plain dots. The rows are a
 * fixed set for the list's shape; which is done / current, its check and its words are bound to the story's stage, so a
 * stage advance is a dirty (the pair's spark and the spinner are not restarted by a remount). A 1:1 answerer's list opens
 * with the `lead` rows the ring page showed (done), inside a clip whose height and list offset are bound too, so the list
 * moves up as the current row reaches the clip's end.
 */
void AppendSteps(std::ostringstream& out, const int count, const std::vector<std::string>& lead = {}) {
  const bool clipped = !lead.empty();
  if (clipped) {
    out << "<div class=\"call-phone-steps-clip\" data-style-height=\"call_in_progress_story_clip\">";
  }
  out << "<div class=\"call-phone-steps\"";
  if (clipped) {
    out << " data-style-margin-top=\"call_in_progress_story_offset\"";
  }
  out << ">";
  for (const std::string& text : lead) {
    AppendDoneStep(out, text);
  }
  const char* vars[] = {"call_in_progress_story_step1", "call_in_progress_story_step2", "call_in_progress_story_step3",
                        "call_in_progress_story_step4", "call_in_progress_story_step5"};
  for (int i = 0; i < count && i < 5; ++i) {
    const std::string stage = "call_in_progress_story_stage";
    out << "<div class=\"call-phone-step\" data-class-call-phone-step--done=\"" << stage << " > " << i
        << "\" data-class-call-phone-step--current=\"" << stage << " == " << i
        << "\"><div class=\"call-phone-step-dot\"><svg data-if=\"" << stage << " > " << i
        << "\" src=\"../icons/v2/check.svg\" width=\"12\" height=\"12\"></svg></div><p "
           "class=\"call-phone-step-text\">{{"
        << vars[i] << "}}</p></div>";
  }
  out << "</div>";
  out << (clipped ? "</div>" : "");
}

/**
 * The ring page's three lines, all bound (the invite arriving turns them over in place): received (always done),
 * joining the network (current until the invite, then done), who is calling (plain until known, then the name).
 */
void AppendRingSteps(std::ostringstream& out) {
  const char* const check = "<svg src=\"../icons/v2/check.svg\" width=\"12\" height=\"12\"></svg>";
  out << "<div class=\"call-phone-steps\" data-if=\"call_ring_show_steps\">";
  out << "<div class=\"call-phone-step call-phone-step--done\"><div class=\"call-phone-step-dot\">" << check
      << "</div><p class=\"call-phone-step-text\">{{call_ring_step1}}</p></div>";
  out << "<div class=\"call-phone-step\" data-class-call-phone-step--current=\"call_ring_step2_current\" "
         "data-class-call-phone-step--done=\"!call_ring_step2_current\"><div class=\"call-phone-step-dot\">"
         "<svg data-if=\"!call_ring_step2_current\" src=\"../icons/v2/check.svg\" width=\"12\" height=\"12\"></svg>"
         "</div><p class=\"call-phone-step-text\">{{call_ring_step2}}</p></div>";
  out << "<div class=\"call-phone-step\" data-class-call-phone-step--done=\"call_ring_step3_done\">"
         "<div class=\"call-phone-step-dot\"><svg data-if=\"call_ring_step3_done\" src=\"../icons/v2/check.svg\" "
         "width=\"12\" height=\"12\"></svg></div><p class=\"call-phone-step-text\">{{call_ring_step3}}</p></div>";
  out << "</div>";
}

/**
 * You on the left, them on the right, the moving spark between. The spark runs from the one who calls to the one who
 * is called: left to right when this device placed the call, right to left (`inbound`) when it is being called.
 */
void AppendPair(std::ostringstream& out, const CallInProgressState& call, const bool inbound) {
  out << "<div class=\"call-phone-pair\">";
  AppendAvatar(out, "call-phone-avatar--pair", false, call.self_has_avatar, call.self_avatar_src.c_str(),
               call.self_avatar_letter.c_str(), call.self_avatar_tone);
  AppendPairPath(out, inbound);
  AppendAvatar(out, "call-phone-avatar--pair", false, call.peer_has_avatar, call.peer_avatar_src.c_str(),
               call.peer_avatar_letter.c_str(), call.peer_avatar_tone, call.peer_unknown);
  out << "</div>";
  AppendPairNames(out, "{{call_in_progress_phone_title}}");
}

void AppendControl(std::ostringstream& out, const char* event, const char* on_var, const std::string& icon_attr,
                   const std::string& label, const char* extra_class = "") {
  out << "<button class=\"call-phone-control " << extra_class << "\" type=\"button\" data-event-click=\"" << event
      << "\"";
  if (on_var) {
    out << " data-class-call-phone-control--on=\"" << on_var << "\"";
  }
  out << "><span class=\"call-phone-control-circle\"><svg " << icon_attr << " width=\"26\" height=\"26\"></svg></span>";
  out << "<span class=\"call-phone-control-label\">" << label << "</span></button>";
}

/** The bar of round buttons at the bottom (mockups 06-CallVoice / 06-CallVideo). */
void AppendControls(std::ostringstream& out, const CallInProgressState& call, const bool video_layout) {
  out << "<div class=\"call-phone-controls\">";
  const auto flip = [&]() {
    if (call.show_flip) {
      // Lit while the front camera is in use, plain on the rear one (#83).
      AppendControl(out, "call_flip_camera()", "call_in_progress_camera_front", "src=\"../icons/v2/camera-flip.svg\"",
                    Tr("call.control.flip"));
    }
  };
  const auto mute = [&]() {
    AppendControl(out, "call_mute()", "call_in_progress_muted",
                  "data-attr-src=\"call_in_progress_muted ? '../icons/v2/mic-off.svg' : '../icons/v2/mic.svg'\"",
                  Tr("call.control.mute"));
  };
  const auto speaker = [&]() {
    if (call.show_speaker) {
      AppendControl(out, "call_speaker()", "call_in_progress_speaker_on",
                    "data-attr-src=\"call_in_progress_speaker_on ? '../icons/v2/speaker.svg' : "
                    "'../icons/v2/speaker-off.svg'\"",
                    Tr("call.control.speaker"));
    }
  };
  const auto camera = [&]() {
    if (call.show_camera) {
      AppendControl(out, "call_camera()", "call_in_progress_camera_on",
                    "data-attr-src=\"call_in_progress_camera_on ? '../icons/v2/video.svg' : "
                    "'../icons/v2/video-off.svg'\"",
                    "<span data-if=\"!call_in_progress_camera_on\">" + Tr("call.control.camera_on") +
                        "</span><span data-if=\"call_in_progress_camera_on\">" + Tr("call.control.camera_off") +
                        "</span>");
    }
  };
  // Couldn't connect but the page stays (the path may still move): Try again sits with the buttons, as on the old bar;
  // a 1:1 call calls again (DEV/PLAN-call-failed-redial.md 4).
  if (call.show_retry) {
    if (call.offer_redial) {
      AppendControl(out, "call_redial()", nullptr, "src=\"../icons/sync.svg\"", Tr("call.failed.redial"));
    } else {
      AppendControl(out, "call_retry()", nullptr, "src=\"../icons/sync.svg\"", Tr("call.failed.retry"));
    }
  }
  if (video_layout) {
    flip();
    mute();
    camera();
    speaker();
  } else {
    mute();
    speaker();
    camera();
    if (call.show_roster) {
      flip(); // the group page draws its own tiles (never the video layout) but flips the camera all the same
    }
  }
  // Still ringing the others: the red button cancels (Kenneth 2026-11-04: a group call he started rang everyone and
  // he saw no way to cancel it); in a group it leaves, else it ends.
  const std::string end_label = call.calling       ? Tr("call.cancel_calling")
                                : call.show_roster ? Tr("call.control.leave")
                                                   : Tr("call.control.end");
  AppendControl(out, "call_leave()", nullptr, "src=\"../icons/v2/phone-hangup-fill.svg\"", end_label,
                "call-phone-control--end");
  out << "</div>";
}

/** "How this call got through": a phone sheet (DESIGN-pp-ui 8.14) over the call page. */
void AppendStorySheet(std::ostringstream& out, const CallInProgressState& call) {
  out << "<div class=\"shell-layer shell-layer-sheet call-phone-sheet-layer\">";
  out << "<div class=\"shell-scrim call-phone-sheet-scrim\" data-event-click=\"call_details()\"></div>";
  out << "<div id=\"call-story-sheet\" class=\"shell-page-sheet shell-page-sheet--large shell-page-sheet-enter "
         "call-phone-sheet\">";
  out << "<div class=\"shell-page-sheet-grabber\"></div>";
  out << "<button class=\"shell-close-btn shell-page-sheet-close\" type=\"button\" data-event-click=\"call_details()\">"
         "<span class=\"sheet-icon-disc\"><svg src=\"../icons/v2/close.svg\" width=\"12\" height=\"12\"></svg>"
         "</span></button>";
  out << "<div class=\"sheet-header\"><p class=\"sheet-title\">" << Tr("call.story.sheet.title") << "</p></div>";
  out << "<div class=\"call-phone-sheet-body\">";
  out << "<p class=\"call-phone-sheet-lead\">" << Tr("call.story.sheet.lead") << "</p>";
  out << "<div class=\"call-phone-timeline\">";
  for (const CallStoryLine& line : call.story_lines) {
    out << "<div class=\"call-phone-event" << (line.secure ? " call-phone-event--secure" : "") << "\">"
        << "<div class=\"call-phone-event-dot\"></div>"
        << "<p class=\"call-phone-event-time\">" << Plain(line.time) << "</p>"
        << "<p class=\"call-phone-event-text\">" << Plain(line.text) << "</p></div>";
  }
  out << "</div>";
  out << "<div class=\"call-phone-sheet-group\">";
  out << "<div class=\"call-phone-kv\"><p class=\"call-phone-kv-key\">" << Tr("call.story.sheet.now") << "</p>";
  AppendSignal(out, "call-phone-signal--sheet", false);
  out << "</div>";
  out << "<div class=\"call-phone-kv\"><p class=\"call-phone-kv-key\">" << Tr("call.story.sheet.how")
      << "</p><p class=\"call-phone-kv-value\">" << Plain(call.story_how.c_str()) << "</p></div>";
  out << "<div class=\"call-phone-kv call-phone-kv--last\"><p class=\"call-phone-kv-key\">"
      << Tr("call.story.sheet.encryption") << "</p><p class=\"call-phone-kv-value\">" << Tr("call.story.sheet.e2e")
      << "</p></div>";
  out << "</div></div></div></div>";
}

/**
 * The group page's people as tiles, one per row of the bound array `rows` (data-for): their camera, else their
 * photo or initial, and their name. `extra_class` sizes them (grid, spotlight, strip), `events` is the tap, `fit` how a
 * camera fills the tile ("fit" / "fill"). With `rings`, whoever speaks gets a ring (p.speaking: bound, refreshed on
 * its own at most every few hundred ms, B146).
 */
void AppendPhoneTiles(std::ostringstream& out, const char* rows, const char* extra_class, const char* events,
                      const char* fit, const bool rings) {
  out << "<div data-for=\"p : " << rows << "\" class=\"call-phone-tile" << extra_class << "\""
      << " data-class-call-phone-tile--on-hold=\"p.on_hold\""
      << " data-class-call-phone-tile--reconnecting=\"p.reconnecting\"";
  if (rings) {
    out << " data-class-call-phone-tile--speaking=\"p.speaking\"";
  }
  out << events << ">";
  out << "<call-video-tile class=\"call-phone-tile-video\" tile=\"local\"" << fit
      << " data-if=\"p.is_local && call_in_progress_local_preview\"></call-video-tile>";
  out << "<call-video-tile class=\"call-phone-tile-video\" tile=\"peer\" data-attr-stream=\"p.stream_id\"" << fit
      << " data-if=\"!p.is_local && p.has_remote_video\"></call-video-tile>";
  const char* no_video = "((p.is_local && !call_in_progress_local_preview) || (!p.is_local && !p.has_remote_video))";
  out << "<div class=\"call-phone-avatar call-phone-avatar--unknown avatar-tone-0 call-phone-avatar--tile\" "
         "data-if=\"p.avatar_unknown && "
      << no_video << "\"><svg src=\"../icons/v2/unknown-caller.svg\" width=\"72\" height=\"72\"></svg></div>";
  out << "<div class=\"call-phone-avatar call-phone-avatar--tile\" data-if=\"!p.has_avatar && !p.avatar_unknown && "
      << no_video << "\"";
  for (int tone = 0; tone < 8; ++tone) {
    out << " data-class-avatar-tone-" << tone << "=\"p.avatar_tone == " << tone << "\"";
  }
  out << "><p class=\"avatar-letter\">{{p.avatar_letter}}</p></div>";
  out << "<div class=\"call-phone-avatar call-phone-avatar--photo call-phone-avatar--tile\" data-if=\"p.has_avatar && "
      << no_video << "\"><img class=\"call-phone-avatar-image\" data-attr-src=\"p.avatar_src\"/></div>";
  out << "<p class=\"call-phone-tile-note\" "
         "data-if=\"!p.is_local && p.video_enabled && !p.has_remote_video && !p.reconnecting\">"
         "{{call_in_progress_remote_placeholder}}</p>";
  AppendHoldPill(out, "p.on_hold", " call-hold-pill--tile");
  AppendReconnectingPill(out, "p.reconnecting && !p.on_hold", " call-hold-pill--tile");
  out << "<p class=\"call-phone-tile-note\" data-if=\"p.video_paused && !p.is_local && !p.on_hold\">"
      << Tr("call.placeholder.camera_paused") << "</p>";
  out << "<p class=\"call-phone-tile-note\" data-if=\"p.is_local && p.camera_resuming\">"
      << Tr("call.placeholder.camera_resuming") << "</p>";
  out << "<div class=\"call-phone-tile-label\"><svg data-if=\"p.audio_muted\" src=\"../icons/v2/mic-off.svg\" "
         "width=\"14\" height=\"14\"></svg><span class=\"call-phone-tile-name\">{{p.name}}</span>"
      << "<span class=\"call-phone-tile-name\" data-if=\"p.guest\">· " << Tr("call.guest.label") << "</span></div>";
  out << "</div>";
}

/** The ring page's hint lines under the names / steps: a call to end first, a guest notice, the price. */
void AppendRingHints(std::ostringstream& out, const CallRingState& ring) {
  out << "<p class=\"call-phone-hint\" data-if=\"call_ring_conflict\">{{call_ring_conflict_hint}}</p>";
  if (!ring.guest_hint.empty()) {
    out << "<p class=\"call-phone-hint\">" << Plain(ring.guest_hint.c_str()) << "</p>"; // V062 5
  }
  out << "<p class=\"call-phone-hint\" data-if=\"call_ring_show_pricing\">{{call_ring_pricing_label}}</p>";
}

/**
 * The phone ring page: the call page's own layout from the first moment (mockup call-flow-1110) so answering changes
 * nothing above the buttons. A 1:1 call: you and them joined by the spark (right to left: they call us), their name
 * big, the three lines, the hints; a group call: the group big, its status, the three lines. Both blocks are always
 * in the markup and switched by `call_ring_group`; every difference between the awaiting page and the real ring is a
 * bound value, so the invite arriving is a dirty, not a remount.
 */
std::string CallRingPhoneRml(const ShellState& state) {
  const CallRingState& ring = state.call_ring;
  std::ostringstream out;
  out << "<div id=\"call-phone-ring\" class=\"shell-layer call-phone call-phone--ring\" data-model=\"window\">";
  out << "<div class=\"call-phone-story call-phone-story--ring\" data-if=\"!call_ring_group\">";
  out << "<div class=\"call-phone-pair\">";
  // Us, on the left: our photo, else the letter (before the unlock there is no profile: "You", a neutral tone).
  out << "<div class=\"call-phone-avatar call-phone-avatar--photo call-phone-avatar--pair\" "
         "data-if=\"call_ring_self_has_avatar\"><img class=\"call-phone-avatar-image\" "
         "data-attr-src=\"call_ring_self_avatar_src\"/></div>";
  out << "<div class=\"call-phone-avatar call-phone-avatar--pair\" data-if=\"!call_ring_self_has_avatar\"";
  for (int tone = 0; tone < 8; ++tone) {
    out << " data-class-avatar-tone-" << tone << "=\"call_ring_self_avatar_tone == " << tone << "\"";
  }
  out << "><p class=\"avatar-letter\">{{call_ring_self_avatar_letter}}</p></div>";
  // The spark runs for as long as the page is up (the owner wants it to keep travelling; the ring lasts 60 s at most).
  AppendPairPath(out, true);
  // Them, on the right: a silhouette while nobody is known (and for a stranger), then photo / letter.
  out << "<div class=\"call-phone-avatar call-phone-avatar--unknown avatar-tone-0 call-phone-avatar--pair\" "
         "data-if=\"call_ring_awaiting_invite || call_ring_caller_unknown\"><svg "
         "src=\"../icons/v2/unknown-caller.svg\" width=\"76\" height=\"76\"></svg></div>";
  out << "<div class=\"call-phone-avatar call-phone-avatar--photo call-phone-avatar--pair\" "
         "data-if=\"!call_ring_awaiting_invite && !call_ring_caller_unknown && call_ring_has_avatar\">"
         "<img class=\"call-phone-avatar-image\" data-attr-src=\"call_ring_avatar_src\"/></div>";
  out << "<div class=\"call-phone-avatar call-phone-avatar--pair\" "
         "data-if=\"!call_ring_awaiting_invite && !call_ring_caller_unknown && !call_ring_has_avatar\"";
  for (int tone = 0; tone < 8; ++tone) {
    out << " data-class-avatar-tone-" << tone << "=\"call_ring_avatar_tone == " << tone << "\"";
  }
  out << "><p class=\"avatar-letter\">{{call_ring_avatar_letter}}</p></div>";
  out << "</div>";
  AppendPairNames(out, "{{call_ring_phone_title}}");
  AppendRingSteps(out);
  AppendRingHints(out, ring);
  out << "</div>";
  out << "<div class=\"call-phone-hero call-phone-hero--ring\" data-if=\"call_ring_group\">";
  out << "<div class=\"call-phone-avatar call-phone-avatar--group call-phone-avatar--big\"><svg "
         "src=\"../icons/v2/group.svg\" width=\"48\" height=\"48\"></svg></div>";
  out << "<p class=\"call-phone-name\">{{call_ring_phone_title}}</p>";
  out << "<p class=\"call-phone-status\">{{call_ring_phone_subtitle}}</p>";
  AppendRingSteps(out);
  AppendRingHints(out, ring);
  out << "</div>";
  // Awaiting the invite the answers are dimmed (a bound class); their handlers are always there and ShellHost
  // ignores them until the real ring.
  const char* const action =
      "call-phone-answer-action\" data-class-call-phone-answer--waiting=\"call_ring_awaiting_invite";
  out << "<div class=\"call-phone-answer\">";
  out << "<div class=\"" << action
      << "\"><button class=\"call-phone-round call-phone-round--decline\" type=\"button\" "
         "data-event-click=\"call_decline()\"><svg src=\"../icons/v2/phone-hangup-fill.svg\" width=\"34\" "
         "height=\"34\"></svg></button>"
         "<p class=\"call-phone-answer-label\">{{call_ring_decline_label}}</p></div>";
  out << "<div class=\"" << action
      << "\" data-if=\"call_ring_video_allowed\"><button class=\"call-phone-round call-phone-round--accept\" "
         "type=\"button\" data-event-click=\"call_accept_voice()\"><svg src=\"../icons/v2/phone.svg\" width=\"30\" "
         "height=\"30\"></svg></button>"
         "<p class=\"call-phone-answer-label\">{{call_ring_voice_answer_label}}</p></div>";
  out << "<div class=\"" << action
      << "\"><button class=\"call-phone-round call-phone-round--accept\" type=\"button\" "
         "data-event-click=\"call_accept()\"><svg width=\"30\" height=\"30\" "
         "data-attr-src=\"call_ring_video_allowed ? '../icons/v2/video.svg' : '../icons/v2/phone.svg'\"></svg></button>"
         "<p class=\"call-phone-answer-label\">{{call_ring_accept_label}}</p></div>";
  out << "</div>";
  out << "<div class=\"call-phone-charge\" data-if=\"call_ring_show_pricing\">";
  out << "<button class=\"call-phone-pill-btn\" type=\"button\" "
         "data-attrif-disabled=\"!call_ring_accept_charge_enabled\" "
         "data-event-click=\"call_accept_charge()\">{{call_ring_accept_charge_label}}</button>";
  out << "<p class=\"call-phone-hint\" "
         "data-if=\"!call_ring_accept_charge_enabled\">{{call_ring_accept_charge_hint}}</p>";
  out << "</div></div>";
  return out.str();
}

/**
 * The phone call page (DESIGN-pp-ui 8.12 with its 2026-11-04 connection story; mockups 06-CallVoice / 06-CallVideo /
 * 06-CallFailed / 06-CallGroupVoice / 06-CallGroupVideo and 08-call-connect-story). Full screen in both open modes;
 * the chevron (or a pull down) shrinks the call to its corner chip. What the story says is decided in
 * CallConnectStory; the animations are RCSS keyframes and exist only in the markup written before connect.
 */
std::string CallPhoneRml(const ShellState& state) {
  const CallInProgressState& call = state.call_in_progress;
  const bool group = call.show_roster;
  const bool video_layout = !group && call.stage_visible && !call.phone_failed;
  // Group, connected: someone spotlit (CallSpotlight.h, V059) fills the area and the others line up in a strip.
  const bool spotlit = group && !call.story_active && !call.phone_failed && !call.spotlight_stream.empty();
  // 1:1 video: our own camera and theirs, which is big; a tap on the small one swaps them (V059).
  std::string self_stream;
  std::string peer_stream;
  for (const CallRosterParticipantState& row : call.roster) {
    (row.is_local ? self_stream : peer_stream) = Plain(row.stream_id.c_str());
  }
  const bool self_big = !group && !self_stream.empty() && call.spotlight_stream.c_str() == self_stream;
  std::ostringstream out;
  out << "<div id=\"shell-call-chrome-root\" class=\"shell-layer shell-layer-call-phone\" data-model=\"window\">";
  out << "<div id=\"call-phone-page\" class=\"call-phone" << (video_layout ? " call-phone--video" : "")
      << (group ? " call-phone--group" : "") << "\">";

  if (video_layout) {
    if (call.story_active) {
      // Before connect: the step card floats on our own camera, dimmed.
      out << "<call-video-tile class=\"call-phone-remote\" tile=\"local\" "
             "data-if=\"call_in_progress_local_preview\"></call-video-tile>";
      out << "<div class=\"call-phone-video-dim\"></div>";
    } else {
      // Swapped: our camera big while it is on (theirs is big again once it goes off).
      if (self_big) {
        out << "<call-video-tile class=\"call-phone-remote\" tile=\"local\" "
               "data-if=\"call_in_progress_local_preview\"></call-video-tile>";
      }
      out << "<call-video-tile class=\"call-phone-remote\" id=\"call-remote-tile\" tile=\"remote\""
          << (self_big ? " data-if=\"!call_in_progress_local_preview\"" : "") << ">";
      out << "<p class=\"call-phone-remote-note\" data-if=\"!call_in_progress_remote_video\">"
             "{{call_in_progress_remote_placeholder}}</p>";
      out << "</call-video-tile>";
      out << "<div class=\"call-phone-video-top\"></div>";
    }
  }

  // Top row: shrink, "end-to-end encrypted", back to the grid (with a spotlight), add people.
  out << "<div class=\"call-phone-top\">";
  const bool invite = call.show_invite && !call.phone_failed;
  const bool wide_sides = spotlit && invite;
  out << (wide_sides ? "<div class=\"call-phone-top-side\">" : "");
  if (call.failed_kept) {
    out << "<div class=\"call-phone-top-spacer\"></div>"; // no call to shrink to the chip: a page, closed by its buttons
  } else {
    out << "<button class=\"call-phone-top-btn\" type=\"button\" data-event-click=\"call_minimize()\">"
           "<svg src=\"../icons/v2/chevron-down.svg\" width=\"26\" height=\"26\"></svg></button>";
  }
  out << (wide_sides ? "</div>" : "");
  out << "<div class=\"call-phone-sealed\"><svg src=\"../icons/v2/lock.svg\" width=\"12\" height=\"12\"></svg>"
         "<span class=\"call-phone-sealed-text\">"
      << Tr("call.top.e2e") << "</span></div>";
  // With a spotlight, the grid button sits before add-people; the chevron's side widens to match, keeping the
  // middle centred.
  if (wide_sides) {
    out << "<div class=\"call-phone-top-side call-phone-top-side--end\">";
  }
  if (spotlit) {
    out << "<button class=\"call-phone-top-btn\" type=\"button\" data-event-click=\"call_spotlight_grid()\">"
           "<svg src=\"../icons/grid.svg\" width=\"22\" height=\"22\"></svg></button>";
  }
  if (invite) {
    out << "<button class=\"call-phone-top-btn\" type=\"button\" data-event-click=\"call_invite()\">"
           "<svg src=\"../icons/v2/user-plus.svg\" width=\"24\" height=\"24\"></svg></button>";
  } else if (!spotlit) {
    out << "<div class=\"call-phone-top-spacer\"></div>";
  }
  if (wide_sides) {
    out << "</div>";
  }
  // The top pill (DESIGN-pp-ui 8.11) hangs under this row: a closer way (the slower-line hint is a bottom pill); gone after 3 s.
  out << "<div class=\"call-phone-notice\" data-if=\"call_in_progress_notice_text != ''\" "
         "data-class-call-phone-notice--fading=\"call_in_progress_notice_fading\">";
  out << "<span class=\"call-phone-notice-icon\"><svg src=\"../icons/v2/info.svg\" width=\"16\" height=\"16\">"
         "</svg></span><p class=\"call-phone-notice-text\">{{call_in_progress_notice_text}}</p></div>";
  out << "</div>";

  if (call.phone_failed) {
    out << "<div class=\"call-phone-hero\">";
    AppendAvatar(out, "call-phone-avatar--big", group, !group && call.peer_has_avatar, call.peer_avatar_src.c_str(),
                 call.peer_avatar_letter.c_str(), call.peer_avatar_tone, !group && call.peer_unknown);
    out << "<p class=\"call-phone-name\">{{call_in_progress_phone_title}}</p>";
    out << "<p class=\"call-phone-status\">{{call_in_progress_failed_text}}</p>";
    out << "<p class=\"call-phone-hint\" data-if=\"call_in_progress_status_hint != ''\">"
           "{{call_in_progress_status_hint}}</p>";
    out << "</div>";
    out << "<div class=\"call-phone-failed-actions\">";
    if (call.offer_redial) {
      // A 1:1 call: call them again, or end it for now (DEV/PLAN-call-failed-redial.md 1); "Try later" is Close's End.
      out << "<button class=\"call-phone-pill-btn call-phone-pill-btn--primary\" type=\"button\" "
             "data-event-click=\"call_redial()\">"
          << Tr("call.failed.redial") << "</button>";
      out << "<button class=\"call-phone-pill-btn\" type=\"button\" data-event-click=\"call_leave()\">"
          << Tr("call.failed.later") << "</button>";
    } else {
      if (call.show_retry) {
        out << "<button class=\"call-phone-pill-btn call-phone-pill-btn--primary\" type=\"button\" "
               "data-event-click=\"call_retry()\">"
            << Tr("call.failed.retry") << "</button>";
      }
      out << "<button class=\"call-phone-pill-btn\" type=\"button\" data-event-click=\"call_leave()\">"
          << Tr("call.failed.close") << "</button>";
    }
    out << "</div></div></div>";
    return out.str();
  }

  if (group) {
    out << "<div class=\"call-phone-head\">";
    out << "<p class=\"call-phone-group-name\">{{call_in_progress_phone_title}}</p>";
    out << "<div class=\"call-phone-sub-row\">";
    AppendStatusLine(out, "call-status-row--sub", "call-phone-sub",
                     "data-class-call-phone-timer--dim=\"call_in_progress_reconnect_dim\"");
    AppendSignalSlot(out, "call-phone-signal--compact");
    out << "</div>";
    AppendHints(out);
    out << "</div>";
    out << "<div class=\"call-phone-group-body\">";
    if (!spotlit) {
      // The 2x2 grid; once connected a tap on someone spotlights them (V059). Before connect: dimmed under the steps.
      out << "<div class=\"call-phone-grid" << (call.story_active ? " call-phone-grid--dim" : "") << "\">";
      AppendPhoneTiles(out, "call_in_progress_roster", "",
                       call.story_active ? "" : " data-event-click=\"call_spotlight(p.stream_id)\"", "",
                       !call.story_active);
      out << "</div>";
    } else {
      // The person the user tapped fills the area; a tap on them goes back to the grid (V069), the corner button
      // toggles whole frame / cropped.
      out << "<div class=\"call-phone-spotlight\">";
      AppendPhoneTiles(out, "call_in_progress_spotlight_rows", " call-phone-tile--spotlit",
                       " data-event-click=\"call_spotlight_grid()\"",
                       call.spotlight_fill ? " fit=\"fill\"" : " fit=\"fit\"", true);
      AppendSpotlightFitButton(out, "call-phone-fit-btn", call.spotlight_fill);
      out << "</div>";
    }
    if (call.story_active) {
      out << "<div class=\"call-phone-story call-phone-story--card call-phone-story--group\"><div "
             "class=\"call-phone-card\">";
      AppendSteps(out, call.story_step_count);
      out << "</div></div>";
    }
    out << "</div>";
    if (spotlit) {
      // Everyone else in a row of small tiles above the buttons; a tap spotlights them instead.
      out << "<div class=\"call-phone-strip\">";
      AppendPhoneTiles(out, "call_in_progress_strip_rows", " call-phone-tile--strip",
                       " data-event-click=\"call_spotlight(p.stream_id)\"", " fit=\"fill\"", true);
      out << "</div>";
    }
  } else if (video_layout && !call.story_active) {
    out << "<div class=\"call-phone-video-body\"><div class=\"call-phone-who\">";
    out << "<p class=\"call-phone-who-name\">{{call_in_progress_phone_title}}</p>";
    AppendHoldPill(out, "call_in_progress_on_hold", " call-hold-pill--who");
    // The connection pill on the timer's row, right after it (as on the group page).
    out << "<div class=\"call-phone-sub-row\">";
    AppendStatusLine(out, "call-status-row--sub", "call-phone-who-status",
                     "data-class-call-phone-timer--dim=\"call_in_progress_reconnect_dim\"");
    AppendSignalSlot(out, "call-phone-signal--compact");
    out << "</div>";
    AppendResult(out);
    AppendHints(out);
    out << "</div>";
    // The small picture: ours, or theirs when swapped; a tap swaps (spotlights the one it shows).
    const std::string swap_to = self_big ? peer_stream : self_stream;
    const std::string swap =
        swap_to.empty() ? std::string{} : " data-event-click=\"call_spotlight('" + swap_to + "')\"";
    out << "<call-video-tile class=\"call-phone-pip\""
        << (self_big ? " tile=\"remote\"" : " id=\"call-local-tile\" tile=\"local\"")
        << " data-if=\"call_in_progress_local_preview\"" << swap << "></call-video-tile>";
    // Our own picture is on its way back (waiting its turn / after the background): the pip's place says so.
    out << "<div class=\"call-phone-pip call-phone-pip--resuming\" "
           "data-if=\"!call_in_progress_local_preview && call_in_progress_camera_resuming\">"
           "<p class=\"call-phone-tile-note\">"
        << Tr("call.placeholder.camera_resuming") << "</p></div></div>";
  } else if (call.story_active) {
    out << "<div class=\"call-phone-story" << (video_layout ? " call-phone-story--card" : "") << "\">";
    out << (video_layout ? "<div class=\"call-phone-card\">" : "");
    AppendPair(out, call, call.story_inbound);
    AppendSteps(out, call.story_step_count, video_layout ? std::vector<std::string>{} : call.story_lead);
    AppendHints(out);
    out << (video_layout ? "</div>" : "");
    out << "</div>";
  } else {
    out << "<div class=\"call-phone-hero\">";
    AppendAvatar(out, "call-phone-avatar--big", false, call.peer_has_avatar, call.peer_avatar_src.c_str(),
                 call.peer_avatar_letter.c_str(), call.peer_avatar_tone, call.peer_unknown);
    out << "<p class=\"call-phone-name\">{{call_in_progress_phone_title}}</p>";
    AppendHoldPill(out, "call_in_progress_on_hold", " call-hold-pill--hero");
    out << "<div class=\"call-phone-sub-row call-phone-sub-row--hero\">";
    AppendStatusLine(out, "call-status-row--hero", "call-phone-status",
                     "data-class-call-phone-timer--dim=\"call_in_progress_reconnect_dim\"");
    AppendSignalSlot(out, "");
    out << "</div>";
    AppendResult(out);
    AppendHints(out);
    out << "</div>";
  }

  // The reconnect capsule (#171) sits at a fixed place just above the button bar; the call page stays as it is.
  out << "<div class=\"call-phone-reconnect-slot\"><div class=\"call-phone-reconnect\" "
         "data-if=\"call_in_progress_reconnect_text != ''\" "
         "data-class-call-phone-reconnect--ok=\"call_in_progress_reconnect_ok\" "
         "data-class-call-phone-reconnect--fading=\"call_in_progress_reconnect_fading\">"
         "<span class=\"call-phone-reconnect-icon\"><svg data-attr-src=\"call_in_progress_reconnect_ok ? "
         "'../icons/v2/check.svg' : '../icons/v2/info.svg'\" width=\"14\" height=\"14\"></svg></span>"
         "<p class=\"call-phone-reconnect-text\">{{call_in_progress_reconnect_text}}</p></div></div>";
  AppendGroupOffer(out, call, true);
  AppendGuestActions(out, call, true);
  AppendControls(out, call, video_layout);
  out << "</div>";
  if (call.story_sheet_open) {
    AppendStorySheet(out, call);
  }
  out << "</div>";
  return out.str();
}

void AppendLivePairPath(std::ostringstream& out, bool inbound); // the connecting card's path (below)

/**
 * The wide layout's incoming-call card (DEV/PLAN-desktop-call-ui.md B; mockup call-desktop-2026-12-02, "来电"): the
 * connecting card's tall form (kCallCardConnectingHeightDp), so answering does not move what is under it, and the phone's
 * ring page: our round avatar, the path with the phone's travelling dot running from the caller to us, theirs (a group:
 * its picture alone), their name, one line of what is calling, the three steps (the phone ring page's own, the current
 * one marked), and the keys left to right: Decline, then the answers (a video ring: voice only, then video; the answer
 * that matches the call is the right-most and the biggest). Everything that changes while it rings is a bound value, so
 * the markup is one constant string per language: a step moving on, the name or the photo arriving never rebuilds the
 * keys (a press and its release must land on the same button). The keys take no keyboard focus, and the card has no
 * Enter / Esc binding and opens no modal: a ring never takes what the person is typing.
 */
std::string CallRingCardRml() {
  const char* const check = "<svg src=\"../icons/v2/check.svg\" width=\"12\" height=\"12\"></svg>";
  std::ostringstream out;
  out << "<div id=\"call-ring-card\" class=\"call-card call-ring-card\" data-model=\"window\" "
         "data-class-call-card--locked=\"call_ring_locked\" "
         "data-class-call-card--waiting=\"call_ring_awaiting_invite\">";
  // The pair, as the phone's ring page and the connecting card have it: us on the left (the photo, else the letter), the
  // path with the dot coming towards us, them on the right (a silhouette for a stranger and while the invite is awaited,
  // a photo, or the letter).
  out << "<div class=\"call-live-avatar-wrap call-live-avatar-wrap--pair\" data-if=\"!call_ring_group\">";
  out << "<div class=\"call-live-avatar call-live-avatar--photo call-live-avatar--self\" "
         "data-if=\"call_ring_self_has_avatar\"><img class=\"call-live-avatar-image\" "
         "data-attr-src=\"call_ring_self_avatar_src\"/></div>";
  out << "<div class=\"call-live-avatar call-live-avatar--self\" data-if=\"!call_ring_self_has_avatar\"";
  for (int tone = 0; tone < 8; ++tone) {
    out << " data-class-avatar-tone-" << tone << "=\"call_ring_self_avatar_tone == " << tone << "\"";
  }
  out << "><p class=\"avatar-letter\">{{call_ring_self_avatar_letter}}</p></div>";
  AppendLivePairPath(out, true);
  out << "<div class=\"call-live-avatar call-live-avatar--unknown avatar-tone-0 call-live-avatar--tall\" "
         "data-if=\"call_ring_awaiting_invite || call_ring_caller_unknown\"><svg "
         "src=\"../icons/v2/unknown-caller.svg\" width=\"46\" height=\"46\"></svg></div>";
  out << "<div class=\"call-live-avatar call-live-avatar--photo call-live-avatar--tall\" "
         "data-if=\"!call_ring_awaiting_invite && !call_ring_caller_unknown && call_ring_has_avatar\"><img "
         "class=\"call-live-avatar-image\" data-attr-src=\"call_ring_avatar_src\"/></div>";
  out << "<div class=\"call-live-avatar call-live-avatar--tall\" "
         "data-if=\"!call_ring_awaiting_invite && !call_ring_caller_unknown && !call_ring_has_avatar\"";
  for (int tone = 0; tone < 8; ++tone) {
    out << " data-class-avatar-tone-" << tone << "=\"call_ring_avatar_tone == " << tone << "\"";
  }
  out << "><p class=\"avatar-letter\">{{call_ring_avatar_letter}}</p></div>";
  out << "</div>";
  // A group: its picture alone, as the connecting card and the phone's ring page have it.
  out << "<div class=\"call-live-avatar-wrap call-live-avatar-wrap--tall\" data-if=\"call_ring_group\"><div "
         "class=\"call-live-avatar call-live-avatar--group avatar-tone-2 call-live-avatar--tall\"><svg "
         "src=\"../icons/v2/group.svg\" width=\"30\" height=\"30\"></svg></div></div>";
  // Who, what, and where it is up to.
  out << "<div class=\"call-card-text\">";
  out << "<p class=\"call-card-name\">{{call_ring_phone_title}}</p>";
  out << "<p class=\"call-card-line\" data-if=\"call_ring_conflict\">{{call_ring_conflict_hint}}</p>";
  out << "<p class=\"call-card-line\" data-if=\"!call_ring_conflict && call_ring_group\">"
         "{{call_ring_phone_subtitle}}</p>";
  out << "<p class=\"call-card-line\" data-if=\"!call_ring_conflict && !call_ring_group\">{{call_ring_media}}</p>";
  // The three steps (the ring page's own, AppendRingSteps' values), or (in their place) the guest notice / the price,
  // which matter more.
  out << "<div class=\"call-live-steps\" data-if=\"call_ring_show_steps && call_ring_guest_hint == '' && "
         "!call_ring_show_pricing\">";
  out << "<div class=\"call-live-step call-live-step--done\"><div class=\"call-live-step-dot\">" << check
      << "</div><p class=\"call-live-step-text\">{{call_ring_step1}}</p></div>";
  out << "<div class=\"call-live-step\" data-class-call-live-step--current=\"call_ring_step2_current\" "
         "data-class-call-live-step--done=\"!call_ring_step2_current\"><div class=\"call-live-step-dot\">"
         "<svg data-if=\"!call_ring_step2_current\" src=\"../icons/v2/check.svg\" width=\"12\" height=\"12\"></svg>"
         "</div><p class=\"call-live-step-text\">{{call_ring_step2}}</p></div>";
  out << "<div class=\"call-live-step\" data-class-call-live-step--done=\"call_ring_step3_done\">"
         "<div class=\"call-live-step-dot\"><svg data-if=\"call_ring_step3_done\" src=\"../icons/v2/check.svg\" "
         "width=\"12\" height=\"12\"></svg></div><p class=\"call-live-step-text\">{{call_ring_step3}}</p></div>";
  out << "</div>";
  out << "<p class=\"call-card-hint\" data-if=\"call_ring_guest_hint != ''\">{{call_ring_guest_hint}}</p>";
  out << "<div class=\"call-card-price\" data-if=\"call_ring_show_pricing\"><p class=\"call-card-hint\">"
         "{{call_ring_pricing_label}}</p><button id=\"call-ring-charge\" class=\"call-card-pill\" type=\"button\" "
         "data-attrif-disabled=\"!call_ring_accept_charge_enabled\" "
         "data-event-click=\"call_accept_charge()\">{{call_ring_accept_charge_label}}</button></div>";
  out << "</div>";
  // The keys. Decline first; the answers sit apart from it (a bigger gap) so a slip lands on the neighbouring answer,
  // not on the other end of the card.
  out << "<div class=\"call-card-keys\">";
  out << "<div class=\"call-card-key\"><button id=\"call-ring-decline\" class=\"call-card-btn call-card-btn--decline\" "
         "type=\"button\" data-event-click=\"call_decline()\"><svg src=\"../icons/v2/phone-hangup-fill.svg\" "
         "width=\"28\" height=\"28\"></svg></button><p class=\"call-card-key-label\">"
      << Tr("call.ring.short.decline") << "</p></div>";
  out << "<div class=\"call-card-answers\">";
  out << "<div class=\"call-card-key\" data-if=\"call_ring_video_allowed\"><button id=\"call-ring-voice\" "
         "class=\"call-card-btn call-card-btn--voice\" type=\"button\" data-event-click=\"call_accept_voice()\"><svg "
         "src=\"../icons/v2/phone.svg\" width=\"22\" height=\"22\"></svg></button>"
         "<p class=\"call-card-key-label\">{{call_ring_voice_short}}</p></div>";
  out << "<div class=\"call-card-key\"><button id=\"call-ring-accept\" class=\"call-card-btn call-card-btn--accept\" "
         "type=\"button\" data-event-click=\"call_accept()\"><svg width=\"26\" height=\"26\" "
         "data-attr-src=\"call_ring_video_allowed ? '../icons/v2/video.svg' : "
         "'../icons/v2/phone.svg'\"></svg></button><p class=\"call-card-key-label call-card-key-label--accept\">"
         "<span data-if=\"call_ring_group && !call_ring_conflict\">"
      << Tr("call.join")
      << "</span><span data-if=\"!call_ring_group || call_ring_conflict\">{{call_ring_accept_short}}</span></p></div>";
  out << "</div></div></div>";
  return out.str();
}

} // namespace

std::string CallRingRml(const ShellState& state) {
  // Mounted into #shell-call-ring-mount when active (RemountCallChrome). Presence = visibility;
  // data-if alone was not flipping Display on idle Present (accept dialog stayed gone).
  if (!state.call_ring.active) {
    return {};
  }
  if (state.layout_mode == LayoutMode::Compact) {
    return CallRingPhoneRml(state);
  }
  return CallRingCardRml();
}

std::string CallRingFloatRml(const ShellState& state) {
  if (!state.call_ring.active || state.layout_mode == LayoutMode::Compact) {
    return {};
  }
  // No scrim and no layer of its own (a layer would take every click in the window): a strip along the top that takes
  // none, and the card in it, which takes its own.
  return "<div class=\"call-ring-float\">" + CallRingCardRml() + "</div>";
}

bool CallRingCardCovered(const ShellState& state, const bool photo_viewer_open) {
  if (state.layout_mode == LayoutMode::Compact) {
    return false;
  }
  return CallPaneCoveredByPage(state) || !state.overlay_stack.empty() || state.dialog.active ||
         CallPictureFillsWindow(state) || photo_viewer_open;
}

bool CallPaneCoveredByPage(const ShellState& state) {
  return state.layout_mode != LayoutMode::Compact && !state.transient_stack.empty();
}

float MinimizedChipTopDp(const ShellState& state) {
  const CallInProgressState& call = state.call_in_progress;
  const CallChipLayout& layout = state.call_chip_layout;
  const CallChipPlace place{call.minimized_side, call.minimized_y_permille, call.minimized_tucked};
  const CallChipArea area{state.shell_width_dp, layout.area_height_dp};
  const bool heights_known = layout.area_height_dp > 0.f && layout.chip_height_dp > 0.f;
  if (layout.top_dp > 0.f && layout.place == place) {
    return heights_known
               ? std::clamp(layout.top_dp, CallChipDock::MinTop(), CallChipDock::MaxTop(area, layout.chip_height_dp))
               : layout.top_dp;
  }
  if (heights_known) {
    return CallChipDock::Place(place, area, 0.f, layout.chip_height_dp).top_dp;
  }
  return -1.f;
}

bool CallChromeWantsLiveFrames(const ShellState& state) {
  return state.call_ring.active || (state.call_in_progress.active && !state.call_in_progress.failed_kept);
}

namespace {

/** The round picture for the call on the wide card / picture: the group's icon, a stranger's silhouette, a photo, the
 *  initial. Written into the markup (the avatars' key remounts the chrome when one changes). */
void AppendLiveAvatar(std::ostringstream& out, const CallInProgressState& call, const char* size_class) {
  const bool group = call.show_roster;
  if (group) {
    out << "<div class=\"call-live-avatar call-live-avatar--group avatar-tone-2 " << size_class
        << "\"><svg src=\"../icons/v2/group.svg\" width=\"30\" height=\"30\"></svg></div>";
  } else if (call.peer_unknown && !call.peer_has_avatar) {
    out << "<div class=\"call-live-avatar call-live-avatar--unknown avatar-tone-0 " << size_class
        << "\"><svg src=\"../icons/v2/unknown-caller.svg\" width=\"46\" height=\"46\"></svg></div>";
  } else if (call.peer_has_avatar) {
    out << "<div class=\"call-live-avatar call-live-avatar--photo " << size_class
        << "\"><img class=\"call-live-avatar-image\" src=\"" << Plain(call.peer_avatar_src.c_str()) << "\"/></div>";
  } else {
    out << "<div class=\"call-live-avatar avatar-tone-" << (call.peer_avatar_tone & 7) << " " << size_class
        << "\"><p class=\"avatar-letter\">" << Plain(call.peer_avatar_letter.c_str()) << "</p></div>";
  }
}

/** One labelled round key of the wide card / picture bar. `id` is written with the bar's prefix. */
void AppendLiveKey(std::ostringstream& out, const std::string& id, const char* event, const char* on_var,
                   const std::string& icon_attr, const std::string& label, const char* extra_class = "",
                   const bool crop_icon = true, const char* key_class = "", const char* key_attrs = "") {
  out << "<div class=\"call-live-key" << (key_class[0] != '\0' ? " " : "") << key_class << "\""
      << (key_attrs[0] != '\0' ? " " : "") << key_attrs << "><button id=\"" << id << "\" class=\"call-live-btn "
      << extra_class << "\" type=\"button\" data-event-click=\"" << event << "\"";
  if (on_var) {
    out << " data-class-call-live-btn--on=\"" << on_var << "\"";
  }
  // An icon whose drawing is not square (a chevron) keeps its own square box: cropped to its content it is stretched.
  out << "><svg " << icon_attr << " width=\"22\" height=\"22\"" << (crop_icon ? " crop-to-content=\"true\"" : "")
      << "></svg></button>"
      << "<p class=\"call-live-key-label\">" << label << "</p></div>";
}

/** "More" has something in it: make a group, flip the camera (ShellHost::CallMore builds the menu). Add people is its own key. */
bool CallHasMore(const CallInProgressState& call) {
  return !call.failed_kept && (call.show_make_group || call.show_flip);
}

/**
 * The wide card's / picture bar's keys, left to right (mockup call-desktop-2026-12-02, 通话卡): Show video (when it
 * applies), Mute, Speaker (where there is an earpiece to switch from), Camera, Add people, More, Try again (a call that could not
 * connect), and End, the one red key, always the right-most (Cancel while it still rings the others, Leave in a group).
 * The kept failed page has nothing to mute: Call again and Close only.
 */
/** The keys that fold into More when the pane is too narrow for them (review F2, CallCardFit::Folded). */
constexpr const char* kFoldKey = "call-live-key--fold";

/** A key AppendLiveKeys writes that a fit can fold into More. */
bool HasFoldingKeys(const CallInProgressState& call, const bool show_video_key) {
  return show_video_key ||
         (!call.failed_kept && (call.show_speaker || call.show_camera || call.show_invite || CallHasMore(call)));
}

void AppendLiveKeys(std::ostringstream& out, const CallInProgressState& call, const std::string& prefix,
                    const bool show_video_key) {
  out << "<div class=\"call-live-keys\">";
  if (show_video_key) {
    // The opposite of the picture's Hide video (chevron-up), never the camera key's glyph next to it.
    AppendLiveKey(out, prefix + "show-video", "call_picture_show()", nullptr, "src=\"../icons/chevron-down.svg\"",
                  Tr("call.card.show_video"), "", false, kFoldKey, "data-if=\"call_in_progress_has_video\"");
  }
  if (!call.failed_kept) {
    AppendLiveKey(out, prefix + "mute", "call_mute()", "call_in_progress_muted",
                  "data-attr-src=\"call_in_progress_muted ? '../icons/v2/mic-off.svg' : '../icons/v2/mic.svg'\"",
                  Tr("call.control.mute"), "", false);
    if (call.show_speaker) {
      AppendLiveKey(out, prefix + "speaker", "call_speaker()", "call_in_progress_speaker_on",
                    "data-attr-src=\"call_in_progress_speaker_on ? '../icons/v2/speaker.svg' : "
                    "'../icons/v2/speaker-off.svg'\"",
                    Tr("call.control.speaker"), "", false, kFoldKey);
    }
    if (call.show_camera) {
      AppendLiveKey(out, prefix + "camera", "call_camera()", "call_in_progress_camera_on",
                    "data-attr-src=\"call_in_progress_camera_on ? '../icons/v2/video.svg' : "
                    "'../icons/v2/video-off.svg'\"",
                    "<span data-if=\"!call_in_progress_camera_on\">" + Tr("call.control.camera_on") +
                        "</span><span data-if=\"call_in_progress_camera_on\">" + Tr("call.control.camera_off") +
                        "</span>",
                    "", false, kFoldKey);
    }
    if (call.show_invite) {
      // The phone's add-people icon (a square drawing: its own box, not cropped).
      AppendLiveKey(out, prefix + "invite", "call_invite()", nullptr, "src=\"../icons/v2/user-plus.svg\"",
                    Tr("call.card.add_people"), "", false, kFoldKey);
    }
    if (CallHasMore(call)) {
      // Three dots: cropped to their content they are stretched into three tall bars, so keep the square box.
      AppendLiveKey(out, prefix + "more", "call_more()", nullptr, "src=\"../icons/more.svg\"", Tr("call.card.more"), "",
                    false, kFoldKey);
    }
  }
  if (HasFoldingKeys(call, show_video_key)) {
    // Shown only while the keys above are folded (RCSS .call-fit--folded): More with what folded into it
    // (ShellHost::CallMore reads the fit).
    AppendLiveKey(out, prefix + "overflow", "call_more()", nullptr, "src=\"../icons/more.svg\"", Tr("call.card.more"),
                  "", false, "call-live-key--overflow");
  }
  if (call.show_retry) {
    AppendLiveKey(out, prefix + "retry", call.offer_redial ? "call_redial()" : "call_retry()", nullptr,
                  "src=\"../icons/sync.svg\"", Tr(call.offer_redial ? "call.failed.redial" : "call.failed.retry"));
  }
  const std::string end_label = call.failed_kept   ? Tr("call.failed.close")
                                : call.calling     ? Tr("call.cancel_calling")
                                : call.show_roster ? Tr("call.control.leave")
                                                   : Tr("call.control.end");
  // Dimmed and dead for a moment after this card replaced an answered ring's card (End where Answer was; review item 1).
  AppendLiveKey(out, prefix + "end", "call_leave()", nullptr, "src=\"../icons/v2/phone-hangup-fill.svg\"", end_label,
                "call-live-btn--end", false, "", "data-class-call-live-key--locked=\"call_end_locked\"");
  out << "</div>";
}

/** Our own round picture (the photo or the initial), the smaller one of the connecting card's pair. */
void AppendSelfAvatar(std::ostringstream& out, const CallInProgressState& call) {
  if (call.self_has_avatar) {
    out << "<div class=\"call-live-avatar call-live-avatar--photo call-live-avatar--self\"><img "
           "class=\"call-live-avatar-image\" src=\""
        << Plain(call.self_avatar_src.c_str()) << "\"/></div>";
  } else {
    out << "<div class=\"call-live-avatar call-live-avatar--self avatar-tone-" << (call.self_avatar_tone & 7)
        << "\"><p class=\"avatar-letter\">" << Plain(call.self_avatar_letter.c_str()) << "</p></div>";
  }
}

/**
 * The line between the connecting card's pair: nine small dots on a fixed 148dp track and the phone's travelling spark
 * (RCSS: the phone's own call-phone-spark keyframes, 126dp across this same track), from the caller to the callee: from
 * us to them, or the mirrored keyframes when we are being called (`inbound`). Style only; nothing here is re-laid-out
 * while it runs.
 */
void AppendLivePairPath(std::ostringstream& out, const bool inbound) {
  out << "<div class=\"call-live-pair-path" << (inbound ? " call-live-pair-path--inbound" : "")
      << "\"><div class=\"call-live-pair-dots\">";
  for (int i = 0; i < 9; ++i) {
    out << "<div class=\"call-live-pair-dot\"></div>";
  }
  out << "</div><div class=\"call-live-pair-spark\"></div></div>";
}

/**
 * The connecting card's body (mockup call-desktop-2026-12-02, "接通中"): us and them (a group: the group's picture alone,
 * mockup "群来电：跳到群聊"), the name, the line ("Calling…", "Connecting…") and three rows of the connection story, the
 * current one marked (CallCardSteps decides which rows; their words and the current row are bound).
 */
void AppendConnectingCardBody(std::ostringstream& out, const CallInProgressState& call) {
  if (call.show_roster) {
    out << "<div class=\"call-live-avatar-wrap call-live-avatar-wrap--tall\">";
    AppendLiveAvatar(out, call, "call-live-avatar--tall");
  } else {
    out << "<div class=\"call-live-avatar-wrap call-live-avatar-wrap--pair\">";
    AppendSelfAvatar(out, call);
    AppendLivePairPath(out, call.story_inbound);
    AppendLiveAvatar(out, call, "call-live-avatar--tall");
  }
  out << "</div>";
  out << "<div class=\"call-card-text\">";
  out << "<p class=\"call-card-name\">{{call_in_progress_phone_title}}</p>";
  out << "<p class=\"call-card-line\">{{call_in_progress_subtitle}}</p>";
  out << "<div class=\"call-live-steps\">";
  for (int row = 0; row < 3; ++row) {
    out << "<div class=\"call-live-step\" data-class-call-live-step--done=\"call_in_progress_card_step_current > "
        << row << "\" data-class-call-live-step--current=\"call_in_progress_card_step_current == " << row
        << "\"><div class=\"call-live-step-dot\"><svg data-if=\"call_in_progress_card_step_current > " << row
        << "\" src=\"../icons/v2/check.svg\" width=\"12\" height=\"12\"></svg></div><p "
           "class=\"call-live-step-text\">{{call_in_progress_card_step"
        << row + 1 << "}}</p></div>";
  }
  out << "</div></div>";
}

/**
 * The wide layout's in-call card (DEV/PLAN-desktop-call-ui.md C-1; mockup "已连接"): one row (kCallCardHeightDp), the round avatar (dimmed while the call waits), the name, one status line and the plain sentence
 * under it, and the keys. A click on its blank area opens the call's chat (ShellHost::CallCardOpen leaves a key's click
 * to the key). Every line is a bound value, so the clock ticking or the line changing never rebuilds a key.
 */
void AppendLiveCard(std::ostringstream& out, const CallInProgressState& call, const bool show_video_key) {
  // Before connect: the taller card (kCallCardConnectingHeightDp). The story starting or ending remounts the call chrome
  // (CallChromeSync), so the form is written into the markup; the steps moving on are bound.
  const bool connecting = call.story_active && !call.failed_kept && !call.phone_failed;
  out << "<div id=\"call-live-card\" class=\"call-card call-live-card"
      << (connecting ? " call-live-card--connecting" : "")
      << "\" data-class-call-live-card--dim=\"call_in_progress_card_dim\" data-event-click=\"call_card_open()\">";
  if (connecting) {
    AppendConnectingCardBody(out, call);
    AppendLiveKeys(out, call, "call-live-", show_video_key);
    out << "</div>";
    return;
  }
  out << "<div class=\"call-live-avatar-wrap\">";
  AppendLiveAvatar(out, call, "call-live-avatar--card");
  out << "</div>";
  out << "<div class=\"call-card-text\">";
  out << "<p class=\"call-card-name\">{{call_in_progress_phone_title}}</p>";
  out << "<div class=\"call-live-status\">";
  // Bound (review F4): a camera coming on or going off needs no remount.
  out << "<svg class=\"call-live-status-video\" src=\"../icons/video.svg\" width=\"14\" height=\"14\" "
         "crop-to-content=\"true\" data-if=\"call_in_progress_has_video\"></svg>";
  out << "<p class=\"call-card-line\">{{call_in_progress_card_status}}</p></div>";
  out << "<p class=\"call-card-hint\" data-if=\"call_in_progress_card_note != ''\">{{call_in_progress_card_note}}</p>";
  out << "</div>";
  AppendLiveKeys(out, call, "call-live-", show_video_key);
  out << "</div>";
}

/** One small pill button on the picture (its toggles): an icon and its words. */
void AppendPictureToggle(std::ostringstream& out, const char* id, const char* event, const char* icon,
                         const std::string& label) {
  out << "<button id=\"" << id << "\" class=\"call-picture-toggle\" type=\"button\" data-event-click=\"" << event
      << "\"><svg src=\"../icons/" << icon << "\" width=\"16\" height=\"16\"></svg>" // its own square box (a chevron)
      << "<span class=\"call-picture-toggle-label\">" << label << "</span></button>";
}

/**
 * The call's picture (DEV/PLAN-desktop-call-ui.md C-2; mockup "视频通话"): a 1:1 call, their camera filling it (cropped,
 * or the whole frame: a double tap toggles, as the full-window layer did - V069), ours small in a corner, their round avatar in the middle while their camera is off; a group, the
 * people's cards as the full-window grid had them (and its spotlight with a strip). Over it: the name with the status
 * line top left, the toggles top right, the keys along the bottom on a see-through strip. `window`: it fills the window
 * (the layer), else it is in the chat (`fill_column`: the whole chat column).
 */
/**
 * The wide picture's spotlit / 1:1 peer tile: the user's fill / fit once chosen; until then each frame's shape decides
 * ("auto", CallVideoFitFills: an upright phone's picture is shown whole). The phone's pages keep fill / fit.
 */
const char* WideTileFit(const CallInProgressState& call) {
  return call.spotlight_fit_auto ? "auto" : call.spotlight_fill ? "fill" : "fit";
}

void AppendPicture(std::ostringstream& out, const ShellState& state, const bool window) {
  const CallInProgressState& call = state.call_in_progress;
  const bool fill_column = !window && state.call_picture == CallPicture::FillColumn;
  out << "<div id=\"" << (window ? "call-window-picture" : "call-picture") << "\" class=\"call-picture"
      << (window ? " call-picture--window" : "") << (fill_column ? " call-picture--column" : "") << "\""
      << (window ? "" : " data-model=\"window\"") << ">"; // the full-window layer carries the model
  if (call.show_roster) {
    if (call.spotlight_stream.empty()) {
      // Equal tiles, the columns by the number of others (the bound classes follow the roster, CallGridShapeFor); a
      // person with no picture is a tile of the same size with the round avatar and the name. Our own picture is the
      // corner window below.
      out << "<div id=\"" << (window ? "call-window-grid-area" : "call-picture-grid-area")
          << "\" class=\"call-picture-grid\"";
      for (const int cols : {1, 2, 3, 4}) {
        out << " data-class-call-picture-grid--c" << cols << "=\"call_in_progress_grid_cols == " << cols << "\"";
      }
      for (const int rows : {1, 2, 3}) {
        out << " data-class-call-picture-grid--r" << rows << "=\"call_in_progress_grid_rows_fit == " << rows << "\"";
      }
      out << ">";
      AppendRosterCards(out, "call_in_progress_roster", "call-tile", "data-event-click=\"call_spotlight(p.stream_id)\"",
                        "auto", RosterCardPlace::GridCell);
      out << "</div>";
    } else {
      out << "<div class=\"call-picture-spotlight\">";
      AppendRosterCards(out, "call_in_progress_spotlight_rows", "shell-call-peer-card--spotlit call-tile",
                        "data-event-click=\"call_spotlight_grid()\"", WideTileFit(call));
      AppendSpotlightFitButton(out, "shell-call-fit-btn", call.spotlight_fill);
      out << "</div>";
      out << "<div class=\"call-picture-strip\">";
      AppendRosterCards(out, "call_in_progress_strip_rows", "shell-call-peer-card--strip call-tile",
                        "data-event-click=\"call_spotlight(p.stream_id)\"", "auto", RosterCardPlace::StripCard);
      out << "</div>";
    }
    // Our own picture: the small window in the corner, as in a 1:1 call.
    out << "<call-video-tile class=\"call-picture-pip\" id=\"" << (window ? "call-window-local" : "call-local-tile")
        << "\" tile=\"local\" data-if=\"call_in_progress_local_preview\"></call-video-tile>";
    out << "<div class=\"call-picture-pip call-picture-pip--resuming\" "
           "data-if=\"!call_in_progress_local_preview && call_in_progress_camera_resuming\"><p "
           "class=\"call-picture-pip-note\">"
        << Tr("call.placeholder.camera_resuming") << "</p></div>";
  } else {
    out << "<call-video-tile class=\"call-picture-remote\" id=\""
        << (window ? "call-window-remote" : "call-remote-tile") << "\" tile=\"remote\" fit=\"" << WideTileFit(call)
        << "\" data-event-dblclick=\"call_spotlight_fit()\" "
           "data-if=\"call_in_progress_remote_video\"></call-video-tile>";
    out << "<div class=\"call-picture-away\" data-if=\"!call_in_progress_remote_video\">";
    AppendLiveAvatar(out, call, "call-live-avatar--big");
    out << "<p class=\"call-picture-away-text\" data-if=\"call_in_progress_remote_placeholder != ''\">"
           "{{call_in_progress_remote_placeholder}}</p></div>";
    out << "<call-video-tile class=\"call-picture-pip\" id=\"" << (window ? "call-window-local" : "call-local-tile")
        << "\" tile=\"local\" data-if=\"call_in_progress_local_preview\"></call-video-tile>";
    out << "<div class=\"call-picture-pip call-picture-pip--resuming\" "
           "data-if=\"!call_in_progress_local_preview && call_in_progress_camera_resuming\"><p "
           "class=\"call-picture-pip-note\">"
        << Tr("call.placeholder.camera_resuming") << "</p></div>";
  }
  out << "<div class=\"call-picture-chip\">"
         "<p class=\"call-picture-chip-name\">{{call_in_progress_phone_title}}</p>"
         "<p class=\"call-picture-chip-status\">{{call_in_progress_card_status}}</p>";
  // The network holds our video back while the camera is on: said in plain words (CallMediaFrame decides).
  out << "<p id=\"" << (window ? "call-window-paused" : "call-picture-paused")
      << "\" class=\"call-picture-chip-note\" data-if=\"call_in_progress_video_paused\">"
      << Tr("call.card.video_paused") << "</p></div>";
  out << "<div class=\"call-picture-toggles\">";
  if (call.show_roster && !call.spotlight_stream.empty()) {
    AppendPictureToggle(out, window ? "call-window-grid" : "call-picture-grid", "call_spotlight_grid()", "grid.svg",
                        Tr("call.picture.grid"));
  }
  if (window) {
    AppendPictureToggle(out, "call-window-restore", "call_picture_restore()", "collapse.svg",
                        Tr("call.picture.restore"));
    // The call's own chat as a strip beside the picture (mockup "铺满窗口"); a call with no chat here has none.
    if (!call.thread_id.empty()) {
      AppendPictureToggle(out, "call-window-strip", "call_strip_toggle()", "chat-strip.svg",
                          Tr(state.call_strip_shown ? "call.picture.hide_chat" : "call.picture.show_chat"));
    }
  } else {
    AppendPictureToggle(out, "call-picture-hide", "call_picture_hide()", "chevron-up.svg", Tr("call.picture.hide"));
    if (fill_column) {
      AppendPictureToggle(out, "call-picture-column", "call_picture_restore()", "window-minimize.svg",
                          Tr("call.picture.restore"));
    } else {
      AppendPictureToggle(out, "call-picture-column", "call_picture_fill_column()", "window-maximize.svg",
                          Tr("call.picture.fill_column"));
    }
    AppendPictureToggle(out, "call-picture-window", "call_picture_fill_window()", "expand.svg",
                        Tr("call.picture.fill_window"));
  }
  out << "</div>";
  out << "<div class=\"call-picture-bar\">";
  AppendLiveKeys(out, call, window ? "call-window-" : "call-picture-", false);
  out << "</div>";
  out << "</div>";
}

} // namespace

CallGridShape CallGridShapeFor(const int others) {
  CallGridShape shape;
  shape.cols = others <= 1 ? 1 : others <= 4 ? 2 : others <= 6 ? 3 : 4;
  const int rows = (std::max(others, 1) + shape.cols - 1) / shape.cols;
  shape.rows_fit = rows <= 1 ? 1 : rows <= 2 ? 2 : 3;
  return shape;
}

int CallPictureHeightDp(const int pane_height_dp) {
  const int two_thirds = static_cast<int>(std::lround(pane_height_dp * 2.0 / 3.0));
  return std::max(0, std::min(two_thirds, pane_height_dp - kChatHeaderHeightDp - kCallPictureReserveDp));
}

bool CallHasVideo(const CallInProgressState& call) {
  if (call.stage_visible || call.camera_on || call.local_preview || call.remote_video) {
    return true;
  }
  return std::any_of(call.roster.begin(), call.roster.end(),
                     [](const CallRosterParticipantState& row) { return row.video_enabled || row.has_remote_video; });
}

bool CallPictureFillsWindow(const ShellState& state) {
  const CallInProgressState& call = state.call_in_progress;
  return state.layout_mode != LayoutMode::Compact && call.active && !call.failed_kept &&
         state.call_picture == CallPicture::FillWindow;
}

CallSlotContent CallSlotContentFor(const ShellState& state, const bool in_call_chat) {
  const CallInProgressState& call = state.call_in_progress;
  if (state.layout_mode == LayoutMode::Compact || !call.active) {
    return CallSlotContent::None;
  }
  const bool picture_here =
      in_call_chat && !call.failed_kept && CallHasVideo(call) &&
      (state.call_picture == CallPicture::TwoThirds || state.call_picture == CallPicture::FillColumn);
  if (in_call_chat && CallPictureFillsWindow(state)) {
    return CallSlotContent::None; // the picture fills the window and this chat is its strip: no card in the strip
  }
  return picture_here ? CallSlotContent::Picture : CallSlotContent::Card;
}

std::string CallLiveSlotRml(const ShellState& state, const bool in_call_chat) {
  const CallSlotContent content = CallSlotContentFor(state, in_call_chat);
  if (content == CallSlotContent::None) {
    return {};
  }
  std::ostringstream out;
  if (content == CallSlotContent::Picture) {
    AppendPicture(out, state, false);
    return out.str();
  }
  const CallInProgressState& call = state.call_in_progress;
  out << "<div class=\"call-live\" data-model=\"window\">";
  AppendLiveCard(out, call, CallVideoKeyPlace(state, in_call_chat)); // shown while there is video (bound)
  AppendGroupOffer(out, call, false);
  AppendGuestActions(out, call, false);
  out << "</div>";
  return out.str();
}

bool CallVideoKeyPlace(const ShellState& state, const bool in_call_chat) {
  // Show video: the call's own chat with its picture collapsed; or a call with no chat on this device (a guest in a
  // group), whose picture has nowhere else to go: straight to the full window.
  const CallInProgressState& call = state.call_in_progress;
  return !call.failed_kept && !CallPictureFillsWindow(state) &&
         ((in_call_chat && state.call_picture == CallPicture::Collapsed) || call.thread_id.empty());
}

bool CallShowsVideoKey(const ShellState& state, const bool in_call_chat) {
  return CallVideoKeyPlace(state, in_call_chat) && CallHasVideo(state.call_in_progress);
}

namespace {

// Review F2: the widths the RCSS gives the slot's cards (components.rcss, "The wide layout's call cards" and the fit
// rules after "The call's picture"). Tests measure the cards at and around every edge these give.
constexpr int kCardChromeDp = 32 + 36 + 2; // .call-card margins (16 + 16), padding (18 + 18), border (1 + 1)
constexpr int kCardGapDp = 12;             // between the avatars, the words and the keys
constexpr int kCardWordsDp = 120;          // the name and the line keep this much, with words on the keys
constexpr int kCardWordsIconsDp = 80;      // and this much beside icon-only keys
constexpr int kLiveKeyDp = 60;             // .call-live-key
constexpr int kLiveKeyIconDp = 48;         // .call-fit--icons .call-live-key
constexpr int kLiveKeyGapDp = 2;           // .call-live-keys
constexpr int kAvatarDp = 56;              // the connected card's avatar
constexpr int kTallAvatarDp = 72;          // a group's picture on the tall cards
constexpr int kPairDp = 172;               // ours, the short path, theirs
constexpr int kPairLongDp = 276;           // ... with the phone's long path, from a 1100dp window
constexpr float kPairLongWindowDp = 1100.f;
constexpr int kPictureBarDp = 16 + 28; // the strip's room in the picture and its own padding
constexpr int kRingKeyDp = 68;         // .call-card-key
constexpr int kRingApartDp = 28;       // Decline to the answers
constexpr int kRingAnswersGapDp = 12;

int LiveKeysDp(const int count, const int key_dp) {
  return count * key_dp + std::max(0, count - 1) * kLiveKeyGapDp;
}

/** The keys AppendLiveKeys shows before any fold (the overflow key is hidden then). */
int LiveKeyCount(const CallInProgressState& call, const bool show_video_key) {
  int count = (show_video_key ? 1 : 0) + (call.show_retry ? 1 : 0) + 1; // End
  if (!call.failed_kept) {
    count += 1 + (call.show_speaker ? 1 : 0) + (call.show_camera ? 1 : 0) + (call.show_invite ? 1 : 0) +
             (CallHasMore(call) ? 1 : 0);
  }
  return count;
}

int PairDp(const float window_dp) {
  return window_dp >= kPairLongWindowDp ? kPairLongDp : kPairDp;
}

} // namespace

CallCardWidths CallRingCardWidths(const ShellState& state, const float window_dp) {
  const CallRingState& ring = state.call_ring;
  const int keys = kRingKeyDp + kRingApartDp + kRingKeyDp + (ring.video_allowed ? kRingAnswersGapDp + kRingKeyDp : 0);
  // Icon-only: the circles' own widths (Decline 56, the voice answer 52, the answer 60), the same gaps.
  const int icon_keys = 56 + kRingApartDp + 60 + (ring.video_allowed ? kRingAnswersGapDp + 52 : 0);
  const int avatars = ring.group ? kTallAvatarDp : PairDp(window_dp);
  CallCardWidths widths;
  widths.no_avatars = kCardChromeDp + kCardGapDp + kCardWordsDp + keys;
  widths.full = widths.no_avatars + avatars + kCardGapDp;
  widths.icon_keys = kCardChromeDp + kCardGapDp + kCardWordsIconsDp + icon_keys;
  return widths;
}

CallCardWidths CallLiveSlotWidths(const ShellState& state, const bool in_call_chat, const float window_dp) {
  const CallInProgressState& call = state.call_in_progress;
  CallCardWidths widths;
  if (CallSlotContentFor(state, in_call_chat) == CallSlotContent::Picture) {
    const int count = LiveKeyCount(call, false);
    widths.full = widths.no_avatars = kPictureBarDp + LiveKeysDp(count, kLiveKeyDp);
    widths.icon_keys = kPictureBarDp + LiveKeysDp(count, kLiveKeyIconDp);
    return widths;
  }
  const int count = LiveKeyCount(call, CallShowsVideoKey(state, in_call_chat));
  const bool connecting = call.story_active && !call.failed_kept && !call.phone_failed;
  const int avatars = !connecting ? kAvatarDp : call.show_roster ? kTallAvatarDp : PairDp(window_dp);
  widths.no_avatars = kCardChromeDp + kCardGapDp + kCardWordsDp + LiveKeysDp(count, kLiveKeyDp);
  widths.full = widths.no_avatars + avatars + kCardGapDp;
  widths.icon_keys = kCardChromeDp + kCardGapDp + kCardWordsIconsDp + LiveKeysDp(count, kLiveKeyIconDp);
  return widths;
}

CallCardFit CallCardFitFor(const float pane_dp, const CallCardWidths& widths, const CallCardFit previous) {
  const auto fitting = [&](const int margin) {
    if (pane_dp >= static_cast<float>(widths.full + margin)) {
      return CallCardFit::Full;
    }
    if (pane_dp >= static_cast<float>(widths.no_avatars + margin)) {
      return CallCardFit::NoAvatars;
    }
    if (pane_dp >= static_cast<float>(widths.icon_keys + margin)) {
      return CallCardFit::IconKeys;
    }
    return CallCardFit::Folded;
  };
  const CallCardFit widest = fitting(0);
  if (static_cast<int>(widest) >= static_cast<int>(previous)) {
    return widest; // narrower (or the same): at once
  }
  // Wider: only as far as the pane clears that form's edge by the margin; the form it has still fits meanwhile.
  return static_cast<CallCardFit>(
      std::min(static_cast<int>(previous), static_cast<int>(fitting(kCallCardFitHysteresisDp))));
}

std::string CallInProgressRml(const ShellState& state) {
  // Mounted into #shell-call-in-progress-mount when active; video tiles still DirtyCallChrome-only.
  if (!state.call_in_progress.active) {
    return {};
  }
  const auto& call = state.call_in_progress;
  if (state.layout_mode != LayoutMode::Compact) {
    // The wide layout's card and picture are in the main pane's call slot (CallLiveSlotRml); here only the picture
    // filling the window, the former full-window call layer, with its own keys (End among them).
    if (!CallPictureFillsWindow(state)) {
      // No call slot for the current pane (an unregistered pane, a tab with no empty state), or a pushed page over the
      // pane and its slot (CallPaneCoveredByPage): the card must still be there, floating at the window's top like the
      // ring's card, with its hang-up key.
      if (ShellLayoutRml::CallSlotKey(state).empty() || CallPaneCoveredByPage(state)) {
        // A ring floats too then (CallRingCardCovered, or no ring slot): the call's card sits right under the ring's
        // card, as in the slot, so the ring never covers Mute and End.
        return std::string("<div class=\"call-ring-float") +
               (state.call_ring.active ? " call-ring-float--under-ring" : "") + "\">" + CallLiveSlotRml(state, false) +
               "</div>";
      }
      return {};
    }
    std::ostringstream out;
    out << "<div id=\"shell-call-chrome-root\" class=\"shell-layer shell-layer-call-immersive\" "
           "data-model=\"window\">";
    AppendPicture(out, state, true);
    out << "</div>";
    return out.str();
  }
  if (call.mode != CallChromeMode::Minimized) {
    return CallPhoneRml(state);
  }
  auto append_quality_chip = [](std::ostringstream& out, const char* extra_class) {
    out << "<button class=\"shell-call-quality " << extra_class
        << "\" type=\"button\" data-event-click=\"call_details()\" "
           "data-class-shell-call-quality--ok=\"call_in_progress_quality_ok\" "
           "data-class-shell-call-quality--warn=\"call_in_progress_quality_warn\" "
           "data-class-shell-call-quality--error=\"call_in_progress_quality_error\">";
    out << "<div class=\"shell-call-quality-bars row\">";
    out << "<div class=\"shell-call-quality-bar shell-call-quality-bar--1\" "
           "data-class-shell-call-quality-bar--on=\"call_in_progress_quality_bars >= 1\"></div>";
    out << "<div class=\"shell-call-quality-bar shell-call-quality-bar--2\" "
           "data-class-shell-call-quality-bar--on=\"call_in_progress_quality_bars >= 2\"></div>";
    out << "<div class=\"shell-call-quality-bar shell-call-quality-bar--3\" "
           "data-class-shell-call-quality-bar--on=\"call_in_progress_quality_bars >= 3\"></div>";
    out << "<div class=\"shell-call-quality-bar shell-call-quality-bar--4\" "
           "data-class-shell-call-quality-bar--on=\"call_in_progress_quality_bars >= 4\"></div>";
    out << "</div>";
    out << "<span class=\"text-xs shell-call-quality-label\" data-if=\"call_in_progress_quality_label != ''\" "
           ">{{call_in_progress_quality_label}}</span>";
    out << "</button>";
  };

  // The phone's minimised chip.
  std::ostringstream out;
  // #189: two forms. The full bar (title, timer, quality, mute, hang-up) and, once thrown to a side edge, the handle.
  const bool tucked = call.minimized_tucked && call.minimized_side != CallChipDock::kSideDefault;
  const char* form_class = !tucked ? ""
                           : call.minimized_side == CallChipDock::kSideLeft
                               ? " shell-call-minimized-chip--handle shell-call-minimized-chip--handle-l"
                               : " shell-call-minimized-chip--handle shell-call-minimized-chip--handle-r";
  out << "<div id=\"shell-call-chrome-root\" class=\"shell-layer shell-layer-call-minimized\" "
         "data-model=\"window\">";
  if (call.minimized_side == CallChipDock::kSideDefault) {
    // Never dragged this call: the default top-right corner, exactly as before #166.
    out << "<div id=\"shell-call-minimized-chip\" class=\"shell-call-minimized-chip row "
           "shell-call-minimized-chip--tr\">";
  } else {
    // #166: dropped on a side. Anchored on its own side, so a chip that grows (the quality words, the mute icon)
    // grows away from the edge, never past it. Its top: where ShellCallChromeGesture last put it for this place
    // (kept in the band), else its height's share of the band (CallChipDock::Place) with the heights last measured;
    // with no height known at all, no top (never the band's top: the chip would show there first, B-#166 device).
    const float top_dp = MinimizedChipTopDp(state);
    char top[32] = "";
    if (top_dp >= 0.f) {
      std::snprintf(top, sizeof(top), "top:%.1fdp;", top_dp);
    }
    const float edge_dp = tucked ? -CallChipDock::kTuckDp : CallChipDock::kEdgeDp;
    char style[112];
    if (call.minimized_side == CallChipDock::kSideLeft) {
      std::snprintf(style, sizeof(style), "left:%.0fdp;right:auto;%sbottom:auto;", edge_dp, top);
    } else {
      std::snprintf(style, sizeof(style), "right:%.0fdp;left:auto;%sbottom:auto;", edge_dp, top);
    }
    out << "<div id=\"shell-call-minimized-chip\" class=\"shell-call-minimized-chip row" << form_class << "\" style=\""
        << style << "\">";
  }
  if (tucked) {
    // #189: the handle: a small coloured phone hanging on the edge, no text. A tap (or a pull away from the edge)
    // brings the full bar back (ShellCallChromeGesture).
    out << "<svg class=\"shell-call-minimized-icon\" src=\"../icons/v2/phone.svg\" width=\"22\" height=\"22\" "
           "crop-to-content=\"true\"></svg>";
    out << "</div></div>"; // the handle, then shell-call-chrome-root
    return out.str();
  }
  out << "<div class=\"shell-call-minimized-main\">";
  out << "<p class=\"text-sm shell-call-minimized-title\">{{call_in_progress_title}}</p>";
  out << "<p class=\"text-xs shell-call-minimized-subtitle\">{{call_in_progress_subtitle}}</p>";
  out << "</div>";
  append_quality_chip(out, "shell-call-quality--compact");
  out << "<button id=\"shell-call-mute-btn\" class=\"shell-call-mute shell-call-mute--compact\" type=\"button\" "
         "data-class-shell-call-mute--on=\"call_in_progress_muted\" data-event-click=\"call_mute()\">";
  out << "<svg id=\"shell-call-mute-icon\" width=\"16\" height=\"16\" crop-to-content=\"true\" "
         "data-attr-src=\"call_in_progress_muted ? '../icons/mic-off.svg' : '../icons/mic.svg'\"></svg>";
  out << "</button>";
  out << "<button class=\"shell-call-leave shell-call-leave--compact\" type=\"button\" "
         "data-event-click=\"call_leave()\">";
  out << "<svg src=\"../icons/phone-hangup.svg\" width=\"16\" height=\"16\" crop-to-content=\"true\"></svg>";
  out << "</button>";
  out << "</div></div>";
  return out.str();
}

} // namespace pbr
