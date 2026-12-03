#include "lib/calls/CallLiveSignalWire.h"

#include "lib/calls/CallControlCodec.h"
#include "core/types/Localized.h"

#include <type_traits>
#include <variant>

namespace pbr {

namespace {

Roe<CallLiveSignalWire> Wire(const CallControlType type, Roe<std::string> json, std::string display = {}) {
  if (!json) {
    return json.error();
  }
  return CallLiveSignalWire{type, std::move(*json), std::move(display)};
}

const char* RefusalReasonWire(const LiveSeatRefusal reason) {
  switch (reason) {
    case LiveSeatRefusal::NoSharedRelay:
      return "no_shared_hop";
  }
  return "no_shared_hop";
}

} // namespace

Roe<CallLiveSignalWire> EncodeCallLiveSignal(const std::string& call_id, const std::string& local_identity,
                                             const std::string& recipient, const LiveSignal& signal) {
  return std::visit(
      [&](const auto& s) -> Roe<CallLiveSignalWire> {
        using S = std::decay_t<decltype(s)>;
        if constexpr (std::is_same_v<S, LiveSeatNotice>) {
          CallSfuAttachDetail attach; // a fan-out never carries a quote id (BuildSfuAttachFanout)
          attach.call_id = call_id;
          attach.hop_peer_id = s.relay_peer_id;
          attach.hop_multiaddr = s.relay_addr;
          attach.publisher_stream_id = s.stream_id;
          return Wire(CallControlType::CallSfuAttach, CallControlCodec::EncodeSfuAttach(attach), "Call SFU attach");
        } else if constexpr (std::is_same_v<S, LiveSeatTrouble>) {
          CallSfuAttachFailedDetail failed;
          failed.call_id = call_id;
          failed.identity = local_identity;
          failed.failed_hop_peer_id = s.relay_peer_id;
          failed.error = s.error;
          failed.preferred_hop_peer_ids = s.reachable;
          return Wire(CallControlType::CallSfuAttachFailed, CallControlCodec::EncodeSfuAttachFailed(failed),
                      "Call hop attach failed");
        } else if constexpr (std::is_same_v<S, LiveSeatRefused>) {
          // The refused guest reads the owner's sentence (V029): calls' words, in this device's language.
          CallHopRefuseDetail refuse;
          refuse.call_id = call_id;
          refuse.identity = s.who;
          refuse.reason = RefusalReasonWire(s.reason);
          refuse.message = Localized("call.error.hop_unreachable_guest");
          std::string display = refuse.message;
          return Wire(CallControlType::CallHopRefuse, CallControlCodec::EncodeHopRefuse(refuse), std::move(display));
        } else if constexpr (std::is_same_v<S, LivePunch>) {
          CallPunchDetail punch;
          punch.call_id = call_id;
          punch.epoch_id = s.epoch_id;
          punch.window_ms = s.window_ms;
          punch.addrs = s.addrs;
          punch.peer_id = s.peer_id;
          return Wire(s.offer ? CallControlType::CallPunchOffer : CallControlType::CallPunchAnswer,
                      CallControlCodec::EncodePunch(punch));
        } else if constexpr (std::is_same_v<S, LiveGaveUpReaching>) {
          CallConnectGiveUpDetail give_up;
          give_up.call_id = call_id;
          give_up.identity = local_identity;
          return Wire(CallControlType::CallConnectGiveUp, CallControlCodec::EncodeConnectGiveUp(give_up));
        } else if constexpr (std::is_same_v<S, LiveKeyframeWanted>) {
          CallVideoRefreshDetail refresh; // names the publisher it goes to (V034)
          refresh.call_id = call_id;
          refresh.identity = recipient;
          return Wire(CallControlType::CallVideoRefresh, CallControlCodec::EncodeVideoRefresh(refresh));
        } else if constexpr (std::is_same_v<S, LiveCaps>) {
          CallCapsUpdateDetail caps;
          caps.call_id = call_id;
          caps.identity = local_identity;
          caps.caps.media_relay = s.hosts_relay;
          caps.caps.mobility = s.mobility;
          return Wire(CallControlType::CallCapsUpdate, CallControlCodec::EncodeCapsUpdate(caps));
        } else {
          static_assert(!sizeof(S), "a wire for every LiveSignal");
        }
      },
      signal);
}

} // namespace pbr
