#pragma once

#include "amp/link/MeshRuntime.h"
#include "domain/transport/LiveLinkCoordinator.h"
#include "domain/transport/ILiveTransport.h"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * Amp call-media transport over LiveLinkCoordinator ([A020]/ [A021]).
 * Prefer ConnectAsync — MeshHost MeshPump drives Amp; sync Connect is for tests/harnesses.
 */
class LiveAmpTransport : public ILiveTransport {
public:
  using IoPump = std::function<void()>;

  /** `timer_clock`: the legs' timers (LiveLinkCoordinator) — MonotonicClock::Process() in the product. */
  LiveAmpTransport(pp::amp::MeshRuntime& runtime, const pp::adp::Clock& timer_clock, IoPump io_pump);
  ~LiveAmpTransport() override;

  LiveAmpTransport(const LiveAmpTransport&) = delete;
  LiveAmpTransport& operator=(const LiveAmpTransport&) = delete;

  void Start() override;
  void Stop() override;

  void SetInboundHandler(LiveInboundHandler handler) override;
  void ClearInboundHandler() override;

  bool IsActive() const override;
  LivePairConnectParams ActiveParams() const override;
  LivePairSessionPhase Phase() const override;
  LiveLinkKind ActiveLinkKind() const override;
  std::string ActiveRemotePeerId() const override;
  LiveLinkCounters ActiveLinkCounters() const override;
  void MigrateTo(LiveLinkKind kind, std::function<void(Roe<void>)> done) override;
  LiveLinkKind StandbyLinkKind() const override;
  void SetAutoMigrateToDirect(bool allow) override;
  void AddStandby(LiveLinkKind kind, std::function<void(Roe<void>)> done) override;
  void Detach(const std::string& session_id) override;
  void DetachUnlessActive(const std::string& session_id) override;
  void DetachAll() override;
  void HangUp(const std::string& session_id) override;

  void ConnectAsync(const LivePairConnectParams& params, LivePairCallbacks callbacks,
                    std::function<void(LiveTransportRoe)> on_done, int timeout_ms = 15000) override;

  LiveTransportRoe Connect(const LivePairConnectParams& params, LivePairCallbacks callbacks,
                           int timeout_ms = 15000) override;

  Roe<void> SendAudio(const std::vector<uint8_t>& opus_payload, uint32_t seq, uint8_t mark = 0) override;
  Roe<void> SendMedia(uint8_t channel, const std::vector<uint8_t>& payload, uint32_t seq, uint8_t mark = 0,
                      uint64_t instance = 0, uint32_t capture_ts = 0) override;

  LiveLinkCoordinator& Coordinator() { return coordinator_; }

private:
  LiveLinkId ActiveLinkId() const;
  /** `session_id` is gone: drop the leg it left, unless the transport already serves another call. */
  void ForgetSession(const std::string& session_id);

  LiveLinkCoordinator coordinator_;
  IoPump io_pump_;
  mutable std::mutex mu_;
  LiveLinkId active_leg_{};
  LivePairConnectParams active_params_;
  std::atomic<bool> started_{false};
  /** Answers may arrive after this transport is gone (they are posted); they skip its state then. */
  std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
};

} // namespace pbr
