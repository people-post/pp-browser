#pragma once

#include "common/media_engine/IMediaSessionEngine.h"

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr::live_testing {

/**
 * The engine port as a session drives it (IMediaSessionEngine), headless: one running session, and what reached it —
 * packets in, streams released, drops, the uplink budget, targets. Any thread (the data plane's tests call it from
 * several).
 */
class FakeSessionEngine final : public IMediaSessionEngine {
public:
  Roe<void> StartDuplex(const std::string& session_id, MediaPacketSendFn /*send*/) override {
    std::lock_guard lock(mu_);
    running_ = session_id;
    return {};
  }
  void Stop() override {
    std::lock_guard lock(mu_);
    running_.clear();
  }
  bool IsActive() const override {
    std::lock_guard lock(mu_);
    return !running_.empty();
  }
  bool IsPacketMode() const override { return IsActive(); }
  std::string ActiveSessionId() const override {
    std::lock_guard lock(mu_);
    return running_;
  }
  int64_t StartedAtMs() const override { return IsActive() ? 1 : 0; }

  void OnInboundPacket(const MediaPacket& packet) override {
    std::lock_guard lock(mu_);
    inbound_.push_back(packet.stream_id);
  }
  void ReleaseRemoteStream(uint32_t stream_id) override {
    std::lock_guard lock(mu_);
    released_.push_back(stream_id);
  }
  void NoteOutboundDrop() override {
    std::lock_guard lock(mu_);
    ++drops_;
  }
  void NoteUplinkBudget(int64_t per_user_up_bps) override {
    std::lock_guard lock(mu_);
    budget_ = per_user_up_bps;
  }
  void ApplyTargets(const MediaTargets& /*targets*/) override {
    std::lock_guard lock(mu_);
    ++targets_;
  }

  void SetMuted(bool /*muted*/) override {}
  bool IsMuted() const override { return false; }
  Roe<void> SetCameraEnabled(bool /*enabled*/, int /*display_rotation_degrees*/) override { return {}; }
  bool IsCameraEnabled() const override { return false; }
  bool HasLocalCapture() const override { return true; }
  void RequestVideoKeyframe() override {}

  double PathPressure() const override { return 0.0; }
  MediaEngineHealth HealthSnapshot() const override { return {}; }

  /** The streams of the packets that reached the session, in order. */
  std::vector<uint32_t> Inbound() const {
    std::lock_guard lock(mu_);
    return inbound_;
  }
  std::vector<uint32_t> Released() const {
    std::lock_guard lock(mu_);
    return released_;
  }
  uint64_t Drops() const {
    std::lock_guard lock(mu_);
    return drops_;
  }
  int64_t Budget() const {
    std::lock_guard lock(mu_);
    return budget_;
  }
  int Targets() const {
    std::lock_guard lock(mu_);
    return targets_;
  }

private:
  mutable std::mutex mu_;
  std::string running_;
  std::vector<uint32_t> inbound_;
  std::vector<uint32_t> released_;
  uint64_t drops_ = 0;
  int64_t budget_ = 0;
  int targets_ = 0;
};

} // namespace pbr::live_testing
