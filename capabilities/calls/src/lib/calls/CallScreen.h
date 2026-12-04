#pragma once

#include "lib/calls/CallLifecycleTypes.h"
#include "lib/live/LiveMediaClaim.h"

#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace pbr {

/**
 * G022: an invite to a group someone in this call made "with everyone here", still waiting on this device. The call
 * shows it as a banner (Join / Not now); messaging holds the invite itself (the product layer hands it over).
 */
struct CallGroupInvite {
  /** The invite's id (its nonce): what Join accepts. */
  std::string invite_id;
  std::string group_title;
  /** Who made the group (an account id). */
  std::string maker_identity;

  bool operator==(const CallGroupInvite&) const = default;
};

/**
 * The call surface as the user sees it, decided without a GUI (CallPresenter). The desktop and
 * mobile chrome render it (CallController: words, avatars, video); pp-app-probe reports it to the
 * app lab. Semantic only: no translated text except the call stack's own activity line.
 */
struct CallScreen {
  enum class Kind { None, Ringing, Answering, InCall };
  /** The in-call status line. */
  enum class Status {
    Calling,
    Connecting,
    SettingUpGroup,
    WaitingForMediaPath,
    Connected,
    Reconnecting,
    SendingOnly,
    CouldntConnect,
    /** Was connected, then lost its path for good: the screen closes by itself (B89). */
    Disconnected,
    /** The call stack's own words (`activity`), e.g. a path switch in progress. */
    Activity,
    /** A group call everyone else left: this device waits for them until `alone_until_ms` (V053). */
    WaitingForOthers,
  };
  /** What the status line explains below itself. */
  enum class Hint { None, DirectConnect, GroupMedia };

  struct Member {
    std::string identity;
    bool is_local = false;
    /** The stream they publish on, as the call's live session holds it (LS007: the screen never hashes it; 0: none). */
    uint32_t stream_id = 0;
    bool audio_muted = false;
    bool video_enabled = false;
    /** V060: the roster row's (the OS has their audio / their camera paused in the background). */
    bool on_hold = false;
    bool video_paused = false;
    /**
     * V067: nothing has arrived from them for a few seconds (their app or network may be gone): the tile reads
     * "Reconnecting…", dimmed, and their last picture is not shown as live.
     */
    bool reconnecting = false;
    /** V062: a guest in the group's call (the tile reads "Guest"), and the member who brought them. */
    bool guest = false;
    std::string brought_by;
    /** V062: this device may take them out of the call ("Remove from call…": the owner and admins, a guest). */
    bool can_remove = false;
    /** V062 4: this device may invite them to the group ("Add {name} to the group"). */
    bool can_add_to_group = false;
  };

  Kind kind = Kind::None;

  // Ringing / Answering: the invite on screen.
  std::string ring_call_id;
  std::string caller_identity;
  bool ring_video = false;
  /** Ringing over a call this device is in: answering ends that one (`ending`). */
  bool conflict = false;
  /** The call a conflict ring's answer ends (V064): its ring says who with, and "Call back" offers it again. */
  struct EndingCall {
    std::string call_id;
    /** A 1:1 call's peer (a group's: one of its people); empty when not known. */
    std::string peer_identity;
    /** The ringing call's caller is that peer (they are calling back). */
    bool same_peer = false;
    /** A group's call: the ring names the group (`thread_id`'s title). */
    bool group = false;
    std::string thread_id;
    bool video = false;

    bool operator==(const EndingCall&) const = default;
  };
  EndingCall ending;
  /** P001: the caller's initiation offer (0: none) and whether the take-all answer can be offered. */
  int64_t offer_minor = 0;
  bool charge_enabled = false;
  /** Answering: answered with video (the camera comes on once connected). */
  bool answered_video = false;
  /** Ringing / Answering: a group's call (the phone ring shows the group, and who started it). */
  bool ring_group = false;
  /**
   * V062 5: the ring brings this device in as a guest of a group's call: "Joining shows you to the N people in this
   * call" (`ring_people`: the others joined in it).
   */
  bool ring_guest = false;
  int ring_people = 0;

  // InCall
  std::string call_id;
  bool video = false;
  /** The roster shows: a group's call, or more than two in it. */
  bool group = false;
  std::vector<Member> members;
  /** The 1:1 peer. */
  std::string peer_identity;
  /** This device started the call (the session's initiator is the local account); else it answered or joined. */
  bool placed_here = false;
  /** This device's chat the call belongs to (the group's, or the DM): local only; the phone page names the group. */
  std::string thread_id;
  bool muted = false;
  bool show_speaker = false;
  bool speaker_on = false;
  bool show_retry = false;
  bool show_invite = false;
  /** G022: "Make a group…" (OffersMakeGroup). */
  bool show_make_group = false;
  /** G022: the banner of a group made in this call that this device may join (none: no banner). */
  std::optional<CallGroupInvite> group_invite;
  bool media_connected = false;
  /** Media was live at some point in this call. */
  bool was_connected = false;
  /** WaitingForOthers: when this device leaves by itself, util::MonotonicNowMs (0: not waiting). */
  int64_t alone_until_ms = 0;
  Status status = Status::Calling;
  std::string activity;
  /** The call timer (Connected / Reconnecting), util::MonotonicNowMs; 0: none. */
  int64_t connected_at_ms = 0;
  Hint hint = Hint::None;
  bool hint_missing_mic = false;
  bool hint_seed_unreachable = false;

  bool operator==(const CallScreen&) const = default;
};

const char* CallScreenKindName(CallScreen::Kind kind);
const char* CallScreenStatusName(CallScreen::Status status);

/**
 * The status line gives way to "N participants · elapsed": a group's screen with someone in it, while its
 * media is live — and while the group sets itself up again after having been live (someone joining
 * or rejoining moves the media path: SettingUpGroup / WaitingForMediaPath / Connecting), so the one
 * who just came in is not hidden behind "setting up". Lines the user needs to read keep the line:
 * an activity, reconnecting, sending only, couldn't connect, disconnected, or a call not yet live.
 */
bool ShowsParticipantCount(const CallScreen& screen);

/**
 * The labelled Cancel button: an outgoing call still ringing the others (on screen, never live, still "Calling").
 * Its tap is the End button's (CallPresenter::Leave): with nobody in yet the call ends for everyone it rang.
 */
bool ShowsCancelCall(const CallScreen& screen);

/**
 * The camera button: needs a video encoder and a path that allows video — but never hides while the
 * camera is on. The path verdict follows live jitter pressure and flaps (B130: on a relayed cellular
 * call it crossed the limit 5 s in and took the off switch and the flip button away from a camera
 * that kept sending).
 */
bool ShowsCameraButton(bool encoder_available, bool path_allows_video, bool camera_on);

/** The flip (front / rear camera) button: phones only, next to a shown camera button that is on. */
bool ShowsCameraFlip(bool mobile, bool show_camera, bool camera_on);

/**
 * The call this device was answering or in went away by itself (not by the user's End — that clears
 * the screen first — and not because someone else ended it) while it had never been live and still
 * read as connecting or couldn't connect: the stack gave up and hung up (the attach-wait ran out).
 * The user is told once ("couldn't connect, hung up automatically").
 */
bool EndedWithoutConnecting(const CallScreen& before, const CallScreen& after, bool remote_ended);

/** The group call this device waited alone in went away at the end of the wait: it left by itself. */
bool EndedAlone(const CallScreen& before, const CallScreen& after, int64_t now_ms);

/**
 * V067: who lost connection between two frames of the same call: shown as reconnecting in `before`, gone from the
 * call's people in `after` (taken as gone — or their leave came while they were quiet). Not us, not a call that ended.
 */
std::vector<std::string> LostConnection(const CallScreen& before, const CallScreen& after);

/** G022: "Make a group…" shows once this many are in a call (the local device included). */
inline constexpr size_t kMakeGroupMinPeople = 3;

/**
 * G022: the call screen offers "Make a group…": a call not tied to a group (`origin_group_id` empty — it started 1:1
 * and grew) with kMakeGroupMinPeople or more joined. Any participant may; they become the group's owner.
 */
bool OffersMakeGroup(bool tied_to_group, size_t joined);

/**
 * G022: the banner the call shows: the first of `waiting` (the invites made in this call, oldest first) that the user
 * has not put off with "Not now" (`not_now`: invite ids). None: no banner.
 */
std::optional<CallGroupInvite> PickGroupInviteBanner(const std::vector<CallGroupInvite>& waiting,
                                                     const std::set<std::string>& not_now);

/** A live group call in which nothing arrives from anyone for this long ends (B97). */
inline constexpr int64_t kGroupNoMediaEndMs = 30'000;
/** Media heard this recently counts as arriving. */
inline constexpr int64_t kMediaArrivingWindowMs = 2'000;
/** The sweep that ends the alone wait may run this much after the countdown reads 0:00. */
inline constexpr int64_t kAloneEndLagMs = 2'000;

/** One call's "nothing arrives" count, stepped on every refresh (CallPresenter). */
struct NoMediaWatch {
  std::string call_id;
  /** Since when nothing has arrived (0: not counting). */
  int64_t silent_since_ms = 0;
  int64_t last_step_ms = 0;
};

struct NoMediaSample {
  std::string call_id;
  bool group = false;
  /** The call's media is live (not connecting, moving or reconnecting: those pause the count). */
  bool media_live = false;
  /** Others in the call besides this device (none: the wait-alone rule applies instead). */
  size_t others_joined = 0;
  /** Last audio or video from anyone (0: none yet). A muted peer still sends (silent frames). */
  int64_t last_rx_ms = 0;
  int64_t now_ms = 0;
  /**
   * V067: the call's group path watches each participant on its own (on the hop): it takes each one who goes quiet as
   * gone, the last one too (then the wait-alone rule applies), so this count stays out of it.
   */
  bool participants_watched = false;
};

/**
 * True when the call should end: live, others in it, nothing from any of them for kGroupNoMediaEndMs, and nobody
 * watching each participant (V067: a group call on its 1:1 path).
 */
bool StepNoMediaWatch(NoMediaWatch& watch, const NoMediaSample& sample);

/** What the in-call status decision reads. */
struct InCallSignals {
  /** The 1:1 mesh path could not be set up (the call stack's "couldn't connect"). */
  bool direct_connect_failed = false;
  bool direct_missing_mic = false;
  bool direct_seed_unreachable = false;
  /** Why the hop path is being recovered (None: it is not). */
  CallRecovery recovery = CallRecovery::None;
  /** The call is on the group (hop) path — the call's path, not the engine's packet mode (1:1 uses it too). */
  bool on_hop = false;
  bool group_context = false;
  bool media_chrome_live = false;
  CallMediaStatus media_status = CallMediaStatus::None;
  bool media_active = false;
  /** The call stack's activity line (empty: none). */
  std::string activity;
  /** Media was live at some point in this call (a later failure is "disconnected", not "couldn't connect"). */
  bool was_connected = false;
};

struct InCallStatus {
  CallScreen::Status status = CallScreen::Status::Calling;
  bool media_connected = false;
  bool show_retry = false;
  /** False: the "add people" button is hidden (a call that could not connect). */
  bool show_invite = true;
  CallScreen::Hint hint = CallScreen::Hint::None;
  /** The activity line is spent (media is live): the stack's activity is to be cleared. */
  bool activity_spent = false;
  /** The call timer runs (Connected / Reconnecting). */
  bool show_elapsed = false;
};

/** The in-call status line and the buttons that go with it (V037: Live wins; activity in flight). */
InCallStatus DecideInCallStatus(const InCallSignals& signals);

} // namespace pbr
