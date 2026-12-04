#pragma once

#include "domain/transport/ILiveTransport.h"
#include "feature/live/testing/InboundHelloFake.h"
#include "mesh/reach/MeshReachPorts.h"

#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr::live_testing {

// Fakes for a pair path's tests (live's LivePairPath, calls' doorway): a dial registry whose links the test says, a
// circuit reach that brings the link back, and a pair transport whose bundles open (or fail, or hang) as the test says.

class FakePairDial final : public mesh::IDialRegistry {
public:
  Roe<void> RegisterEndpoint(const std::string& /*peer*/, const std::string& /*ma*/) override { return {}; }
  bool IsDialable(const std::string& /*peer*/) const override { return false; }
  bool IsConnected(const std::string& peer_key) const override {
    std::lock_guard lock(mu);
    return connected.count(peer_key) > 0;
  }
  std::optional<std::string> PreferredMultiaddr(const std::string& /*peer*/) const override { return std::nullopt; }
  void ClearDialBackoff(const std::string& /*peer*/) override {}
  void AbortInflightDial(const std::string& /*peer*/) override { ++abort_calls; }
  void DropLink(const std::string& peer_key) override {
    std::lock_guard lock(mu);
    ++drop_calls;
    connected.erase(peer_key);
  }
  void ClearPeerCircuitHop(const std::string& /*peer*/) override {}

  mutable std::mutex mu;
  std::unordered_set<std::string> connected;
  int drop_calls = 0;
  int abort_calls = 0;
};

/** Punch/circuit that re-establishes the link, so a fresh-link redial can succeed. */
class FakePairCircuitReach final : public mesh::ICircuitHopReach {
public:
  explicit FakePairCircuitReach(FakePairDial& dial) : dial_(dial) {}
  mesh::CircuitReachRoe TryEnsureHopReachable(const std::string& /*hop*/) override { return {}; }
  mesh::CircuitReachRoe TryEnsurePeerReachable(const std::string& /*peer*/) override { return {}; }
  void TryEnsurePeerReachableAsync(const std::string& peer_key, mesh::CircuitReachDone on_done,
                                   bool /*allow_circuit*/) override {
    {
      std::lock_guard lock(dial_.mu);
      dial_.connected.insert(peer_key);
    }
    on_done({});
  }

private:
  FakePairDial& dial_;
};

class FakePairTransport final : public ILiveTransport {
public:
  void Start() override {}
  void Stop() override {}
  void SetInboundHandler(LiveInboundHandler handler) override { inbound.Set(std::move(handler)); }
  void ClearInboundHandler() override { inbound.Clear(); }
  /** Deliver a hello the way the transport's IO hop does and wait for the owner's answer. */
  bool DeliverHello(LivePairConnectParams& params, LivePairCallbacks& cbs) {
    return inbound.DeliverAndWait(params, cbs);
  }
  bool IsActive() const override { return active; }
  LivePairConnectParams ActiveParams() const override { return active_params; }
  LivePairSessionPhase Phase() const override {
    return active ? LivePairSessionPhase::MediaReady : LivePairSessionPhase::Idle;
  }
  void Detach(const std::string& /*session_id*/) override {
    active = false;
    ++detach_calls;
  }
  void DetachAll() override { Detach({}); }
  /** Decided here, as the Amp transport decides on its IO strand: a leg live by now stays. */
  void DetachUnlessActive(const std::string& session_id) override {
    ++detach_unless_active_calls;
    if (hello_admitted_before_detach) {
      active = true; // the peer's hello, admitted on the transport's strand just before the detach runs there
    }
    if (!active) {
      Detach(session_id);
    }
  }
  void ConnectAsync(const LivePairConnectParams& params, LivePairCallbacks /*cbs*/,
                    std::function<void(LiveTransportRoe)> on_done, int /*timeout_ms*/) override {
    ++connect_calls;
    if (hang_first_n > 0) {
      --hang_first_n;
      pending = std::move(on_done);
      return;
    }
    if (fail_first_n > 0) {
      --fail_first_n;
      on_done(LiveTransportFailure::Of(fail_code, fail_message));
      if (after_fail) {
        after_fail(connect_calls);
      }
      return;
    }
    active = true;
    active_params = params;
    on_done({});
  }
  LiveTransportRoe Connect(const LivePairConnectParams&, LivePairCallbacks, int) override { return {}; }
  Roe<void> SendAudio(const std::vector<uint8_t>&, uint32_t, uint8_t) override { return {}; }
  Roe<void> SendMedia(uint8_t, const std::vector<uint8_t>&, uint32_t, uint8_t, uint64_t, uint32_t) override {
    return {};
  }

  bool active = false;
  LivePairConnectParams active_params;
  int connect_calls = 0;
  int detach_calls = 0;
  int detach_unless_active_calls = 0;
  /** A hello lands after the attempt could read IsActive() and before its clean start runs on the transport. */
  bool hello_admitted_before_detach = false;
  int fail_first_n = 0;
  int hang_first_n = 0;
  std::string fail_message = "amp call-media: hello rejected";
  LiveTransportErr fail_code = LiveTransportErr::HelloRejected;
  std::function<void(LiveTransportRoe)> pending;
  test::InboundHelloFake inbound;
  /** Runs on the UI thread right after a failed completion was delivered (attempt number). */
  std::function<void(int attempt)> after_fail;
};

} // namespace pbr::live_testing
