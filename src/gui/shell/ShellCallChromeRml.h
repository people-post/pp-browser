#pragma once

#include "lib/ui/ShellTypes.h"

#include <chrono>
#include <string>
#include "common/PbrCompat.h"

namespace pbr {

/** The fixed height (dp) of the wide layout's in-call card once connected (DEV/PLAN-desktop-call-ui.md C). */
inline constexpr int kCallCardHeightDp = 100;
/**
 * The height of the wide layout's incoming-call card and of the in-call card before connect (mockup call-desktop-2026-12-02,
 * "来电" and "接通中"): our avatar and theirs with the path between, the name, the line and the three steps. The ring's card
 * and the connecting card are the same height and shape, so answering moves nothing under them; only at connect the card
 * shrinks to kCallCardHeightDp.
 */
inline constexpr int kCallCardConnectingHeightDp = 160;
/** After the incoming-call card first shows, its answer / decline keys ignore clicks for this long (PinGateController's
 *  kChoiceTapGuard precedent): a click aimed at the page under it as the card slides in must not answer a call. */
inline constexpr std::chrono::milliseconds kCallRingTapGuard{600};
/** After the in-call card replaces an answered incoming-call card in the same place (End where Answer was), its End /
 *  Cancel / Leave ignore presses that begin within this long (dimmed meanwhile): the second click of a double-click on
 *  Answer must not hang up the call it answered. Longer than a double-click's two clicks are apart. */
inline constexpr std::chrono::milliseconds kCallAnsweredEndGuard{600};
/**
 * The wide call picture's keys and toggles fade after this long with no pointer movement over the picture and no key
 * pressed (mockup call-desktop-2026-12-02: "几秒不动会淡出"; no number given there). Hang-up stays (the red line).
 */
inline constexpr std::chrono::milliseconds kCallPictureKeysIdle{3000};
/** A press on a faded key, or on one shown by a move this recent (a touch tap is the move and the press at once), only
 *  brings the keys back: an invisible key never acts (kCallRingTapGuard's precedent). */
inline constexpr std::chrono::milliseconds kCallPictureKeysWakeGuard{300};

/**
 * The call chrome's markup, bound to the window model's call_* fields: what ShellHost mounts into
 * #shell-call-ring-mount and #shell-call-in-progress-mount. Empty when that chrome is not up.
 */
std::string CallRingRml(const ShellState& state);
/**
 * The wide layout's incoming-call card in its floating form: the same card (CallRingRml), centred at the top of the
 * window with no scrim, for #shell-call-ring-mount while the pane's top is covered (CallRingCardCovered). Empty when no
 * ring is up or on the phone layout.
 */
std::string CallRingFloatRml(const ShellState& state);
/**
 * Wide layout: the main pane's top is covered, so the incoming-call card cannot sit in the pane's call slot and floats
 * at the top of the window instead: a pushed page is up (CallPaneCoveredByPage), an overlay layer or a dialog is open,
 * the call picture fills the window, or the photo viewer is up (`photo_viewer_open`, which ShellHost knows). False on
 * the phone layout.
 */
bool CallRingCardCovered(const ShellState& state, bool photo_viewer_open);
/**
 * Wide layout: a pushed page (the transient stack: Blocked people, Groups, a contact...) fills the window at z 30, over
 * the main pane and its call slot. While one is up the in-call card floats at the window's top in
 * #shell-call-in-progress-mount (z 45, above the page) and the ring's card in #shell-call-ring-mount; the pane's slot
 * holds nothing (no picture under the page either). False on the phone layout.
 */
bool CallPaneCoveredByPage(const ShellState& state);
/**
 * Wide layout, the call's picture in its chat (DEV/PLAN-desktop-call-ui.md C-2): two thirds of the chat column (header
 * included), never so tall that less than kCallPictureReserveDp is left under it for the transcript and the composer
 * (a single-line composer bar with its margin, and two message rows). The composer growing over more lines does not
 * move it (the reserve is a constant, not the composer measured). The RCSS does the sizing (components.rcss, "The
 * call's picture"); these are its numbers, and CallPictureHeightDp the height they give a chat column `pane_height_dp`
 * tall (for tests and docs).
 */
inline constexpr int kCallPictureComposerDp = 76; // the single-line composer bar (64dp) and its 12dp bottom margin
inline constexpr int kCallPictureMessageRowDp = 44;
inline constexpr int kCallPictureReserveDp = kCallPictureComposerDp + 2 * kCallPictureMessageRowDp;
inline constexpr int kChatHeaderHeightDp = 64;
int CallPictureHeightDp(int pane_height_dp);
/**
 * Fill window keeps the call's own chat as a narrow strip on the right (mockup call-desktop-2026-12-02, "铺满窗口": a
 * 1280-wide window, the picture 960 wide): the chat pane narrowed to this width, the picture over the rest.
 */
inline constexpr int kCallChatStripWidthDp = 320;

/**
 * The group's tile grid in the call's picture (DEV/PLAN-desktop-call-ui.md D) for `others` people besides us: 2 -> 2
 * columns, 3-4 -> 2, 5-6 -> 3, 7-8 -> 4, more -> 4 with extra rows. `rows_fit`: how many rows share the area's height,
 * 1 for a single row (sized as two, centred), 2 for two rows, else 3 (ten to twelve others fill it with three rows, and
 * still more rows scroll). One other: one column (the tile is not squeezed to half the width of a lonely call).
 */
struct CallGridShape {
  int cols = 2;
  int rows_fit = 2;
};
CallGridShape CallGridShapeFor(int others);

/** What the wide layout's call slot of the current main pane holds for the call going on. */
enum class CallSlotContent {
  None,
  /** The in-call card (every page; the call's own chat while the picture is collapsed, fills the window, or there is
   *  no video). */
  Card,
  /** The call's picture with its own keys, in place of the card: the call's own chat, video, two thirds or the column. */
  Picture,
};
/** `in_call_chat`: the main pane is the chat the call belongs to. None on the phone layout and with no call. */
CallSlotContent CallSlotContentFor(const ShellState& state, bool in_call_chat);
/** Either side's camera is on (or coming): the call has a picture to show. */
bool CallHasVideo(const CallInProgressState& call);
/** Wide layout: the call's picture fills the window (the full-window layer in #shell-call-in-progress-mount). */
bool CallPictureFillsWindow(const ShellState& state);
/** The wide layout's markup for the current main pane's call slot under the ring card: CallSlotContentFor's card or
 *  picture, with a group's offers and the guest rows under the card. "" for None. */
std::string CallLiveSlotRml(const ShellState& state, bool in_call_chat);
/** Where the in-call card has a Show video key (written into the markup): the call's own chat with its picture
 *  collapsed, or a call with no chat here (its picture's only place is the full window). The key shows while the call
 *  has video (bound: `call_in_progress_has_video`, review F4). */
bool CallVideoKeyPlace(const ShellState& state, bool in_call_chat);
/** The Show video key is on the card and shown now: CallVideoKeyPlace and CallHasVideo. */
bool CallShowsVideoKey(const ShellState& state, bool in_call_chat);

/**
 * Review F2: the wide call cards in a main pane's slot follow the PANE's width, not the window's (the main pane can be
 * 420dp, or 240dp with the side panel open: wide.rcss). As it narrows they give way in this order - the avatars (the
 * pair, the caller's, ours), then the keys' words (icon-only keys, still 44dp targets), then the secondary keys fold
 * into More (Show video, Speaker, Camera, Add people, More's own items; a video ring's voice answer becomes a small
 * key) with the tall cards' words above their keys - and never Mute and End (a call) or Decline and the answer (a
 * ring). ShellHost measures the pane after each layout and sets the fit's classes on the slot's mount (a class, never
 * a remount): `call-fit--no-avatars`, `call-fit--icons`, `call-fit--folded`, cumulative.
 */
enum class CallCardFit { Full = 0, NoAvatars = 1, IconKeys = 2, Folded = 3 };
/** The narrowest pane (dp) each form fits in; a narrower pane than `icon_keys` gets Folded. */
struct CallCardWidths {
  int full = 0;
  int no_avatars = 0;
  int icon_keys = 0;
};
/** How much wider than its edge the pane must be before a card takes a wider form again: a width sitting on an edge
 *  and jittering by a dp or two never flips the card back and forth. */
inline constexpr int kCallCardFitHysteresisDp = 8;
/** The incoming-call card's widths (the window's width decides the pair's path, components.rcss). */
CallCardWidths CallRingCardWidths(const ShellState& state, float window_dp);
/** The slot's call going on: the in-call card's widths, or the picture's key strip's (CallSlotContentFor). */
CallCardWidths CallLiveSlotWidths(const ShellState& state, bool in_call_chat, float window_dp);
/** The form for a pane `pane_dp` wide: narrower at once, wider only past the edge by kCallCardFitHysteresisDp. */
CallCardFit CallCardFitFor(float pane_dp, const CallCardWidths& widths, CallCardFit previous);
/**
 * The in-call chrome for #shell-call-in-progress-mount: the phone's call page, or the phone's minimised chip (top right
 * until it is dragged, then docked on a side at its height — #166 — or tucked on the edge as a small handle, #189); on
 * the wide layout only the picture filling the window (CallPictureFillsWindow), else nothing (the card is in the slot).
 */
std::string CallInProgressRml(const ShellState& state);
/**
 * #166: the top (dp) the minimised chip's markup gives a dropped chip: where the gesture last put it for this place
 * (kept in the band), else its share of the band with the heights last measured; < 0: no height known, no top.
 */
float MinimizedChipTopDp(const ShellState& state);
/** A ring or a live call is up: the frame loop runs often enough for its pulses and meters (kLiveChromeFrameIntervalSec). */
bool CallChromeWantsLiveFrames(const ShellState& state);

} // namespace pbr
