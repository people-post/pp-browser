#include "lib/live/LivePathPolicy.h"

#include <algorithm>

namespace pbr {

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
