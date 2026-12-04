#pragma once

#include "common/Error.h"
#include "common/Module.h"
#include "mesh/reach/CircuitR1Hint.h"
#include "mesh/reach/SignalingPunchExchange.h"
#include "lib/calls/CallTypes.h"
#include "feature/calls/CallControlClient.h"

#include <functional>
#include <optional>
#include <utility>
#include <string>
#include <vector>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

/**
 * Call-control as the carrier of the mesh's reach signals to the active call's peer: the signaled
 * punch (H012, `SignalingPunchExchange`), our circuit R1 (H011, `CircuitR1Hint`) and our caps after
 * a mobility change (K005). Inbound ones for a call that is not the active one are ignored. Owned by
 * CallSessionManager. Calls owner.
 */
class CallReachSignals : public Module {
public:
  /** The call session side (CallDevice binds). */
  struct CallPorts {
    std::function<std::optional<std::string>()> active_call_id;
    /**
     * The participant `call_id`'s pair is with — who the pair's signals go to (live-sessions S5c: addressed by
     * participant; calls: the one other participant of the call's live session).
     */
    std::function<std::optional<std::string>(const std::string& call_id)> pair_participant;
    std::function<std::string()> local_identity;
    std::function<std::optional<CallPeerCaps>()> local_caps;
    std::function<std::vector<std::string>()> local_listen_addrs;
    std::function<std::string()> local_peer_id;
    /** projects/privacy T1: answer a signalling punch only from peers this allows (unset = all). */
    std::function<bool(const std::string& peer)> may_learn_our_address;
    std::function<void(const std::string& key, const std::vector<std::string>& addrs)> register_listen;
    /** A participant's caps changed mid-call. */
    std::function<void(const std::string& call_id, const std::string& identity, const CallPeerCaps& caps)> on_peer_caps;
  };
  /** The mesh side (the call stack binds). */
  struct MeshPorts {
    std::function<void(const std::vector<std::string>& peer_addrs, int window_ms, mesh::SignalingPunchExchange::DoneFn)>
        punch_burst;
    std::function<std::vector<std::string>()> local_punch_addrs;
    std::function<void(const std::string& r1)> prefer_late_reserve;
  };

  explicit CallReachSignals(CallControlClient& control);

  void SetCallPorts(CallPorts ports);
  void SetMeshPorts(MeshPorts ports);

  /** H011: tell the active call's pair participant our R1 (kept until there is one). */
  void AnnounceCircuitR1(const std::string& r1) { r1_.Announce(r1); }
  void FlushCircuitR1() { r1_.Flush(); }
  /** H012: exchange punch candidates with the active call's pair participant. */
  void RequestSignalingPunch(const std::string& target_peer_id, const std::vector<std::string>& my_addrs,
                             mesh::SignalingPunchExchange::DoneFn done) {
    punch_.Request(target_peer_id, my_addrs, std::move(done));
  }
  /** K005: our caps changed mid-call — tell the active call's pair participant. */
  void AnnounceCapsUpdate();

  Roe<void> HandleInboundCircuitR1(const std::string& detail_json);
  Roe<void> HandleInboundCapsUpdate(const std::string& detail_json);
  Roe<void> HandleInboundPunchOffer(const std::string& detail_json, const std::string& sender_identity);
  Roe<void> HandleInboundPunchAnswer(const std::string& detail_json);

private:
  /** The active call and the participant its pair is with; nullopt when there is none. */
  std::optional<std::pair<std::string, std::string>> ActivePairParticipant() const;
  bool IsActiveCall(const std::string& call_id) const;
  Roe<void> SendPunch(CallControlType type, const mesh::PunchSignal& signal);
  void BindExchangePorts();

  CallControlClient& control_;
  CallPorts call_;
  MeshPorts mesh_;
  mesh::SignalingPunchExchange punch_;
  mesh::CircuitR1Hint r1_;
};

} // namespace pbr
