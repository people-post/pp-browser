#pragma once

#include "common/media_engine/IMediaSessionEngine.h"
#include "lib/media/MediaEngine.h"

#include <cstdint>
#include <string>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * The media engine behind the neutral session port (live-sessions S3, LS005): each call forwards to `MediaEngine` as
 * it is, so a live session's code needs only media's headless common layer. Whoever builds an engine builds its adapter
 * beside it (the calls stack today); the engine must outlive it. Any thread, as the engine.
 */
class MediaEngineAdapter final : public IMediaSessionEngine {
public:
  explicit MediaEngineAdapter(MediaEngine& engine) : engine_(engine) {}
  MediaEngineAdapter(const MediaEngineAdapter&) = delete;
  MediaEngineAdapter& operator=(const MediaEngineAdapter&) = delete;

  /** The engine it adapts (the screen's side, IMediaView, is read there). */
  MediaEngine& Engine() const { return engine_; }

  Roe<void> StartDuplex(const std::string& session_id, MediaPacketSendFn send) override;
  void Stop() override;
  bool IsActive() const override;
  bool IsPacketMode() const override;
  std::string ActiveSessionId() const override;
  int64_t StartedAtMs() const override;

  void OnInboundPacket(const MediaPacket& packet) override;
  void ReleaseRemoteStream(uint32_t stream_id) override;
  void NoteOutboundDrop() override;
  void NoteUplinkBudget(int64_t per_user_up_bps) override;
  void ApplyTargets(const MediaTargets& targets) override;

  void SetMuted(bool muted) override;
  bool IsMuted() const override;
  Roe<void> SetCameraEnabled(bool enabled, int display_rotation_degrees) override;
  bool IsCameraEnabled() const override;
  bool HasLocalCapture() const override;
  void RequestVideoKeyframe() override;

  double PathPressure() const override;
  MediaEngineHealth HealthSnapshot() const override;

private:
  MediaEngine& engine_;
};

} // namespace pbr
