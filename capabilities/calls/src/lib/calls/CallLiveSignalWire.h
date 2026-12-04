#pragma once

#include "lib/calls/CallTypes.h"
#include "lib/live/LiveSignal.h"

#include "common/Error.h"

#include <string>
#include "common/PbrCompat.h"

namespace pbr {

/** A live session's signal as calls put it on their control lane: the message type, its JSON, the envelope's text. */
struct CallLiveSignalWire {
  CallControlType type = CallControlType::CallSfuAttach;
  std::string detail_json;
  /** The envelope's display text, as each sender passed it before (live-sessions S5: unchanged). */
  std::string display;
};

/**
 * Calls' wire for live's signals (live-sessions DESIGN § Wire; S5, unchanged byte for byte — `call_path_signal_pins_test`
 * pins both): a seat notice is `call_sfu_attach`, a seat's trouble `call_sfu_attach_failed` (V029), a refused seat
 * `call_hop_refuse` (its words calls', in the current language), a punch `call_punch_offer` / `call_punch_answer`, a
 * pair given up `call_connect_give_up` (H013), a keyframe wanted `call_video_refresh`, caps `call_caps_update`
 * (V030, K005). `local_identity` is this device's account (the trouble's, the give-up's and the caps' sender);
 * `recipient` the account it goes to (a refresh names its publisher so; empty when fanned out).
 */
Roe<CallLiveSignalWire> EncodeCallLiveSignal(const std::string& call_id, const std::string& local_identity,
                                             const std::string& recipient, const LiveSignal& signal);

} // namespace pbr
