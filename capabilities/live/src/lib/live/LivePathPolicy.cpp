#include "lib/live/LivePathPolicy.h"

#include <algorithm>

namespace pbr {

LivePathPolicy DecideCallPathPolicy(const MobilityClass local, const MobilityClass remote) {
  LivePathPolicy policy;
  const bool any_mobile = local == MobilityClass::Mobile || remote == MobilityClass::Mobile;
  const bool any_unknown = local == MobilityClass::Unknown || remote == MobilityClass::Unknown;
  if (any_mobile) {
    // A mobile end rebinds: a punched path dies with the next NAT mapping. The relay carries the
    // call; direct dialing still runs (a reachable peer needs no punch), but the circuit the call
    // anchors on is built beside it, not after the dial's budget (#577).
    policy.punch_at_start = false;
    policy.race_circuit_at_start = true;
    policy.upgrade_to_direct = false;
    policy.relay_role = LiveRelayRole::Anchor;
    policy.standby_priority = LiveStandbyPriority::High;
    return policy;
  }
  // Stationary / Unknown pairs punch (Unknown as Stationary); Unknown keeps a high standby priority.
  policy.standby_priority = any_unknown ? LiveStandbyPriority::High : LiveStandbyPriority::Low;
  return policy;
}

LiveStandbyPriority StandbyPriorityFor(const LivePathPolicy& policy, const bool punched) {
  if (!punched) {
    return policy.standby_priority;
  }
  return std::max(policy.standby_priority, LiveStandbyPriority::Medium);
}

const char* LiveRelayRoleName(const LiveRelayRole role) {
  return role == LiveRelayRole::Anchor ? "anchor" : "standby";
}

const char* LiveStandbyPriorityName(const LiveStandbyPriority priority) {
  switch (priority) {
    case LiveStandbyPriority::High:
      return "high";
    case LiveStandbyPriority::Medium:
      return "medium";
    case LiveStandbyPriority::Low:
      break;
  }
  return "low";
}

LivePathPolicy RelayOnlyPolicy(LivePathPolicy policy) {
  policy.relay_only = true;
  policy.punch_at_start = false;
  policy.race_circuit_at_start = false; // no direct dial to race: the circuit is the only reach
  policy.upgrade_to_direct = false;
  policy.relay_role = LiveRelayRole::Anchor;
  policy.want_relay_standby = false; // the relay is the primary, not a standby
  return policy;
}

} // namespace pbr
