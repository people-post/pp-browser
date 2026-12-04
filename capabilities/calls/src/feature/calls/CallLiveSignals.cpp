#include "feature/calls/CallLiveSignals.h"

namespace pbr {

CallLiveSignals::CallLiveSignals() {
  redirectLogger("CallLiveSignals");
}

void CallLiveSignals::Send(const LiveSessionId& call_id, const std::vector<LiveParticipantId>& to, LiveSignal signal) {
  auto local = ports_.local_account_identity ? ports_.local_account_identity() : Roe<std::string>(Error("unbound"));
  if (to.empty()) {
    // Fanned out from this device: without its account there is no "everyone but me" (nothing goes, as before).
    if (!local || !ports_.fan_out_joined) {
      return;
    }
    auto wire = EncodeCallLiveSignal(call_id, *local, {}, signal);
    if (!wire) {
      return;
    }
    (void)ports_.fan_out_joined(call_id, wire->type, wire->detail_json, wire->display, *local);
    return;
  }
  if (!ports_.send_direct) {
    return;
  }
  for (const LiveParticipantId& recipient : to) {
    auto wire = EncodeCallLiveSignal(call_id, local ? *local : std::string(), recipient, signal);
    if (!wire) {
      return;
    }
    if (auto sent = ports_.send_direct(recipient, wire->type, wire->detail_json, wire->display); !sent) {
      log().debug << LiveSignalName(signal) << " to " << recipient << " not sent: " << sent.error().message
                  << " call_id=" << call_id;
    }
  }
}

} // namespace pbr
