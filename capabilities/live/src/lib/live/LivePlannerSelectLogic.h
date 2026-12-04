#pragma once

#include <cstddef>

namespace pbr {

/**
 * Pure N→planner selection (V037/V038/V050).
 * N=2 → Bridge (direct/punch/circuit); N≥3 → Topology (SoftMigrate / media_relay).
 * CallSessionManager must not re-encode these trees on every Accept path.
 *
 * N is the **joined** count on every side (V050): ringing / invited participants never arm the
 * hop planner — the initiator counts joined when an accept lands, and an invitee's roster may be
 * a snapshot, so counting ringing rows made the first acceptor's path depend on invite order.
 *
 * Threshold matches `LiveTopology::ShouldUseMediaRelay` (joined_count >= 3) without
 * taking a lib/media peer edge.
 */
inline bool ShouldArmRelayPlanner(size_t joined_count) {
  return joined_count >= 3;
}

struct LiveExpectGroupRelayInput {
  size_t joined_count = 0;
  bool has_relay_hint = false;
  bool relay_attached = false;
  bool awaiting_relay_recovery = false;
};

/** Bridge SoftMigrate EOF / chrome: expect hop path for this call. */
inline bool ShouldExpectGroupRelayMigration(const LiveExpectGroupRelayInput& in) {
  if (in.awaiting_relay_recovery || in.relay_attached) {
    return true;
  }
  if (ShouldArmRelayPlanner(in.joined_count)) {
    return true;
  }
  return in.has_relay_hint;
}

struct LiveRelayCapNudgeInput {
  bool media_relay_newly_true = false;
  size_t joined_count = 0;
  bool relay_attach_wait_active = false;
  bool relay_attached = false;
  bool already_on_relay_for_session = false;
};

/**
 * After learning media_relay=true for a peer: SoftMigrate re-pick only for N≥3 / attach-wait.
 * Plain 1:1 must stay Direct (dogfood: PreferLocal SoftMigrate while answerer DirectConnecting).
 */
inline bool ShouldNudgeSoftMigrateOnRelayCap(const LiveRelayCapNudgeInput& in) {
  if (!in.media_relay_newly_true) {
    return false;
  }
  if (in.already_on_relay_for_session) {
    return false;
  }
  if (in.relay_attached && !in.relay_attach_wait_active) {
    return false;
  }
  if (ShouldArmRelayPlanner(in.joined_count)) {
    return true;
  }
  return in.relay_attach_wait_active;
}

} // namespace pbr
