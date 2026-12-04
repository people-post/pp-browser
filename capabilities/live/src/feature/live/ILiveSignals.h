#pragma once

#include "lib/live/LiveIds.h"
#include "lib/live/LiveSignal.h"

#include <vector>

namespace pbr {

/**
 * How a live session's control reaches its participants (live-sessions DESIGN § Ports, LS001): the product's carrier,
 * fire and forget. Live speaks `LiveSignal`s; the product maps each to its wire (calls: the `call_*` control
 * messages, unchanged byte for byte, DESIGN § Wire) and sends it the way its control goes. Inbound, the product decodes
 * its wire, decides what is its own (who picks a relay, who may join), and hands the session what is the session's.
 *
 * Owner only (`kMediaSessionsOwner`); the product's object outlives every session it is lent to.
 */
class ILiveSignals {
public:
  virtual ~ILiveSignals() = default;
  /**
   * Tell `to` (participants, by the product's names) `signal` about session `session`. Empty `to`: every other
   * participant the product counts in the session now (calls: the call's joined roster but this device).
   */
  virtual void Send(const LiveSessionId& session, const std::vector<LiveParticipantId>& to, LiveSignal signal) = 0;
};

} // namespace pbr
