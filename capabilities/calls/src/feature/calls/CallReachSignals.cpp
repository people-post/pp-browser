#include "feature/calls/CallReachSignals.h"

#include "lib/calls/CallLiveSignalWire.h"

#include "feature/live/LiveConnectDiag.h"
#include "lib/calls/CallControlCodec.h"
#include "lib/live/LiveMobility.h"

#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

CallReachSignals::CallReachSignals(CallControlClient& control) : control_(control) {
  redirectLogger("CallReachSignals");
  BindExchangePorts();
}

void CallReachSignals::SetCallPorts(CallPorts ports) {
  call_ = std::move(ports);
}

void CallReachSignals::SetMeshPorts(MeshPorts ports) {
  mesh_ = std::move(ports);
}

void CallReachSignals::BindExchangePorts() {
  // The exchange's ports read call_ / mesh_ at use: either side may be (re)bound later.
  mesh::SignalingPunchExchange::Ports punch;
  punch.send_offer = [this](const mesh::PunchSignal& offer) {
    return SendPunch(CallControlType::CallPunchOffer, offer);
  };
  punch.send_answer = [this](const mesh::PunchSignal& answer) {
    return SendPunch(CallControlType::CallPunchAnswer, answer);
  };
  punch.burst = [this](const std::vector<std::string>& addrs, int window_ms,
                       mesh::SignalingPunchExchange::DoneFn done) {
    if (!mesh_.punch_burst) {
      done(Error("signaling punch burst unavailable"));
      return;
    }
    // The result may come from another thread; the line needs only the call, the window and the clock.
    const auto active = ActivePairParticipant();
    if (!active || !LiveDiagBudget::Shared().Allow(active->first, LiveDiagEvent::Punch)) {
      mesh_.punch_burst(addrs, window_ms, std::move(done));
      return;
    }
    LivePunchLine("burst_start", active->first, window_ms, addrs.size(), 0).Emit();
    mesh_.punch_burst(
        addrs, window_ms,
        [call_id = active->first, window_ms, count = addrs.size(), started = std::chrono::steady_clock::now(),
         done = std::move(done)](Roe<void> result) {
          const auto ms =
              std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
          if (LiveDiagBudget::Shared().Allow(call_id, LiveDiagEvent::Punch)) {
            LivePunchLine(result ? ShareWord("burst_ok") : ShareWord("burst_fail"), call_id, window_ms, count, ms)
                .Emit();
          }
          done(std::move(result));
        });
  };
  punch.register_listen = [this](const std::string& key, const std::vector<std::string>& addrs) {
    if (call_.register_listen) {
      call_.register_listen(key, addrs);
    }
  };
  punch.local_candidates = [this]() {
    std::vector<std::string> addrs = mesh_.local_punch_addrs ? mesh_.local_punch_addrs() : std::vector<std::string>{};
    if (addrs.empty() && call_.local_listen_addrs) {
      addrs = call_.local_listen_addrs();
    }
    return addrs;
  };
  punch.local_peer_id = [this]() { return call_.local_peer_id ? call_.local_peer_id() : std::string{}; };
  // The authenticated signalling sender only: the offer's peer_id is self-declared (PR 249 review).
  punch.may_answer = [this](const std::string& sender_key) {
    return !call_.may_learn_our_address || call_.may_learn_our_address(sender_key);
  };
  punch_.SetPorts(std::move(punch));

  mesh::CircuitR1Hint::Ports r1;
  r1.send = [this](const std::string& circuit_r1) {
    auto target = ActivePairParticipant();
    if (!target) {
      log().debug << "circuit R1 pending (no active call's pair participant) r1=" << circuit_r1;
      return false;
    }
    CallCircuitR1Detail detail;
    detail.call_id = target->first;
    detail.circuit_r1 = circuit_r1;
    auto encoded = CallControlCodec::EncodeCircuitR1(detail);
    if (!encoded) {
      return false;
    }
    if (auto sent = control_.SendDirect(target->second, CallControlType::CallCircuitR1, *encoded, ""); !sent) {
      log().warning << "CallCircuitR1 send failed call_id=" << target->first << " err=" << sent.error().message;
      return false;
    }
    log().info << "CallCircuitR1 sent call_id=" << target->first << " peer=" << target->second << " r1=" << circuit_r1;
    if (LiveDiagBudget::Shared().Allow(target->first, LiveDiagEvent::Relay)) {
      LiveRelayLine("out", target->first, circuit_r1).Emit();
    }
    return true;
  };
  r1.prefer_late_reserve = [this](const std::string& circuit_r1) {
    if (mesh_.prefer_late_reserve) {
      mesh_.prefer_late_reserve(circuit_r1);
    }
  };
  r1_.SetPorts(std::move(r1));
}

std::optional<std::pair<std::string, std::string>> CallReachSignals::ActivePairParticipant() const {
  const auto call_id = call_.active_call_id ? call_.active_call_id() : std::nullopt;
  if (!call_id || call_id->empty() || !call_.pair_participant) {
    return std::nullopt;
  }
  auto peer = call_.pair_participant(*call_id);
  if (!peer || peer->empty()) {
    return std::nullopt;
  }
  return std::make_pair(*call_id, *peer);
}

bool CallReachSignals::IsActiveCall(const std::string& call_id) const {
  const auto active = call_.active_call_id ? call_.active_call_id() : std::nullopt;
  return active && *active == call_id;
}

Roe<void> CallReachSignals::SendPunch(const CallControlType type, const mesh::PunchSignal& signal) {
  auto target = ActivePairParticipant();
  if (!target) {
    return Error("signaling punch: no active call's pair participant");
  }
  // Live's punch on calls' wire (call_punch_offer / call_punch_answer).
  LivePunch punch;
  punch.offer = type == CallControlType::CallPunchOffer;
  punch.epoch_id = signal.epoch_id;
  punch.window_ms = signal.window_ms;
  punch.addrs = signal.addrs;
  punch.peer_id = signal.peer_id;
  auto wire = EncodeCallLiveSignal(target->first, {}, target->second, punch);
  if (!wire) {
    return wire.error();
  }
  if (auto sent = control_.SendDirect(target->second, wire->type, wire->detail_json, wire->display); !sent) {
    return sent.error();
  }
  log().info << (type == CallControlType::CallPunchOffer ? "CallPunchOffer" : "CallPunchAnswer")
             << " sent call_id=" << target->first << " peer=" << target->second << " epoch=" << signal.epoch_id;
  if (LiveDiagBudget::Shared().Allow(target->first, LiveDiagEvent::Punch)) {
    LivePunchLine(type == CallControlType::CallPunchOffer ? ShareWord("offer_out") : ShareWord("answer_out"),
                  target->first, signal.window_ms, signal.addrs.size(), 0)
        .Emit();
  }
  return {};
}

void CallReachSignals::AnnounceCapsUpdate() {
  auto target = ActivePairParticipant();
  const auto caps = call_.local_caps ? call_.local_caps() : std::nullopt;
  if (!target || !caps) {
    return;
  }
  CallCapsUpdateDetail detail;
  detail.call_id = target->first;
  if (call_.local_identity) {
    detail.identity = call_.local_identity();
  }
  detail.caps = *caps;
  auto encoded = CallControlCodec::EncodeCapsUpdate(detail);
  if (!encoded) {
    return;
  }
  if (auto sent = control_.SendDirect(target->second, CallControlType::CallCapsUpdate, *encoded, ""); !sent) {
    log().warning << "caps update send failed call_id=" << target->first << " err=" << sent.error().message;
    return;
  }
  log().info << "caps update sent call_id=" << target->first << " mobility=" << MobilityClassWire(detail.caps.mobility);
}

Roe<void> CallReachSignals::HandleInboundCircuitR1(const std::string& detail_json) {
  auto decoded = CallControlCodec::DecodeCircuitR1(detail_json);
  if (!decoded) {
    return decoded.error();
  }
  if (!IsActiveCall(decoded->call_id)) {
    log().info << "CallCircuitR1 ignored; no matching active call call_id=" << decoded->call_id
               << " r1=" << decoded->circuit_r1;
    return {};
  }
  log().info << "CallCircuitR1 inbound call_id=" << decoded->call_id << " r1=" << decoded->circuit_r1;
  if (LiveDiagBudget::Shared().Allow(decoded->call_id, LiveDiagEvent::Relay)) {
    LiveRelayLine("in", decoded->call_id, decoded->circuit_r1).Emit();
  }
  r1_.OnInbound(decoded->circuit_r1);
  return {};
}

Roe<void> CallReachSignals::HandleInboundCapsUpdate(const std::string& detail_json) {
  auto decoded = CallControlCodec::DecodeCapsUpdate(detail_json);
  if (!decoded) {
    return decoded.error();
  }
  if (!IsActiveCall(decoded->call_id)) {
    return {}; // not our live call: nothing to re-plan
  }
  log().info << "caps update inbound call_id=" << decoded->call_id
             << " mobility=" << MobilityClassWire(decoded->caps.mobility);
  if (call_.on_peer_caps) {
    call_.on_peer_caps(decoded->call_id, decoded->identity, decoded->caps);
  }
  return {};
}

namespace {

mesh::PunchSignal SignalFromDetail(CallPunchDetail detail) {
  mesh::PunchSignal signal;
  signal.epoch_id = std::move(detail.epoch_id);
  signal.window_ms = detail.window_ms;
  signal.addrs = std::move(detail.addrs);
  signal.peer_id = std::move(detail.peer_id);
  return signal;
}

} // namespace

Roe<void> CallReachSignals::HandleInboundPunchOffer(const std::string& detail_json,
                                                    const std::string& sender_identity) {
  auto decoded = CallControlCodec::DecodePunch(detail_json);
  if (!decoded) {
    return decoded.error();
  }
  if (!IsActiveCall(decoded->call_id)) {
    log().info << "CallPunchOffer ignored; no matching active call call_id=" << decoded->call_id;
    return {};
  }
  if (LiveDiagBudget::Shared().Allow(decoded->call_id, LiveDiagEvent::Punch)) {
    LivePunchLine("offer_in", decoded->call_id, decoded->window_ms, decoded->addrs.size(), 0).Emit();
  }
  return punch_.OnOffer(SignalFromDetail(std::move(*decoded)), sender_identity);
}

Roe<void> CallReachSignals::HandleInboundPunchAnswer(const std::string& detail_json) {
  auto decoded = CallControlCodec::DecodePunch(detail_json);
  if (!decoded) {
    return decoded.error();
  }
  if (IsActiveCall(decoded->call_id) && LiveDiagBudget::Shared().Allow(decoded->call_id, LiveDiagEvent::Punch)) {
    LivePunchLine("answer_in", decoded->call_id, decoded->window_ms, decoded->addrs.size(), 0).Emit();
  }
  return punch_.OnAnswer(SignalFromDetail(std::move(*decoded)));
}

} // namespace pbr
