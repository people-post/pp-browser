#pragma once

#include "common/live/LiveHealth.h"

namespace pbr {

/**
 * The call screen's words for live's media health (live-sessions S5b, LS005: live reports codes and levels, the app
 * words them): the locale keys for a path's quality and a one-way audio hint. Moved from live's LiveHealth.
 */

/** The quality line's key (empty when Excellent / Good, and for NoMic: the network is fine — the chrome may omit it). */
const char* CallPathQualityLabelKey(LivePathQuality q);
/** The call details sheet's key for the quality (always non-empty). */
const char* CallPathQualityDetailsLabelKey(LivePathQuality q);
/** The coaching hint's key for one-way audio (empty when None; the voice wording — callers pick the video one). */
const char* CallAudioAsymmetryHintKey(LiveAudioAsymmetry a);

} // namespace pbr
