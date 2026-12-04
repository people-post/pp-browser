#pragma once

#include "feature/live/ILiveSignals.h"
#include "lib/calls/CallLiveSignalWire.h"

#include "common/Error.h"
#include "common/Module.h"

#include <functional>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

/** The control lane calls' signals ride (the device's; a call's group path binds its own from its host ports). */
struct CallLiveSignalsPorts {
  std::function<Roe<std::string>()> local_account_identity;
  /** To every joined participant of `call_id` but `skip_identity` (this device). */
  std::function<Roe<void>(const std::string& call_id, CallControlType type, const std::string& detail_json,
                          const std::string& display, const std::string& skip_identity)>
      fan_out_joined;
  std::function<Roe<void>(const std::string& peer_identity, CallControlType type, const std::string& detail_json,
                          const std::string& display)>
      send_direct;
};

/**
 * Calls' answer to live's `ILiveSignals` (live-sessions S5, DESIGN § Wire): each signal as today's `call_*` message
 * (`EncodeCallLiveSignal`, byte for byte), fanned out to the call's joined roster when no one is named, else sent to
 * each one named. Fire and forget, as before: a send that fails is logged, never retried here.
 */
class CallLiveSignals final : public ILiveSignals, public Module {
public:
  CallLiveSignals();
  void SetPorts(CallLiveSignalsPorts ports) { ports_ = std::move(ports); }

  void Send(const LiveSessionId& call_id, const std::vector<LiveParticipantId>& to, LiveSignal signal) override;

private:
  CallLiveSignalsPorts ports_;
};

} // namespace pbr
