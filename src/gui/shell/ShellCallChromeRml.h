#pragma once

#include "lib/ui/ShellTypes.h"

#include <chrono>
#include <string>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * The fixed height (dp) of the wide layout's call cards: the incoming-call card now, the in-call card too (DEV/PLAN-
 * desktop-call-ui.md B and C), so the card that replaces the other never moves what is under it.
 */
inline constexpr int kCallCardHeightDp = 100;
/** After the incoming-call card first shows, its answer / decline keys ignore clicks for this long (PinGateController's
 *  kChoiceTapGuard precedent): a click aimed at the page under it as the card slides in must not answer a call. */
inline constexpr std::chrono::milliseconds kCallRingTapGuard{600};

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
 * at the top of the window instead: an overlay layer or a dialog is open, the call picture fills the window, or the
 * photo viewer is up (`photo_viewer_open`, which ShellHost knows). False on the phone layout.
 */
bool CallRingCardCovered(const ShellState& state, bool photo_viewer_open);
/**
 * The in-call chrome in its mode: Expanded (top bar), Immersive (people grid), Minimized (the chip: top right until it
 * is dragged, then docked on a side at its height — #166 — or tucked on the edge as a small handle, #189).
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
