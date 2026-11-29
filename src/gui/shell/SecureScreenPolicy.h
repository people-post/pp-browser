#pragma once

#include "foundation/data/SessionStore.h"

#include <functional>

namespace pbr {

/** What SecureScreen is told for one frame (P012). */
struct SecureScreenDecision {
  bool secret = false;
  bool legible = false;
};

/**
 * raw = the PIN gate or the Account & security page is up. The recovery phrase on screen is protected whatever the
 * Screen protection switch says; the switch only governs the rest of raw.
 */
inline SecureScreenDecision DecideSecureScreen(const bool pin_gate_active, const bool secret_page,
                                               const bool recovery_phrase_shown, const bool protection_on) {
  const bool raw = pin_gate_active || secret_page;
  const bool legible = raw && recovery_phrase_shown;
  return {.secret = raw && (protection_on || legible), .legible = legible};
}

/** The switch as the app installs it: the profile preference held by the store, read each frame. */
inline std::function<bool()> ScreenProtectionOnFrom(const SessionStore& store) {
  return [&store]() { return store.Snapshot().profile_prefs.screen_protection; };
}

} // namespace pbr
