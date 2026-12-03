#include "lib/media/MediaEngineAdapter.h"

#include <utility>
#include "common/PbrCompat.h"

namespace pbr {

Roe<void> MediaEngineAdapter::StartDuplex(const std::string& session_id, MediaPacketSendFn send) {
  return engine_.StartDuplex(session_id, std::move(send));
}

void MediaEngineAdapter::Stop() {
  engine_.Stop();
}

bool MediaEngineAdapter::IsActive() const {
  return engine_.IsActive();
}

bool MediaEngineAdapter::IsPacketMode() const {
  return engine_.IsPacketMode();
}

std::string MediaEngineAdapter::ActiveSessionId() const {
  return engine_.ActiveSessionId();
}

int64_t MediaEngineAdapter::StartedAtMs() const {
  return engine_.StartedAtMs();
}

void MediaEngineAdapter::OnInboundPacket(const MediaPacket& packet) {
  engine_.OnInboundPacket(packet);
}

void MediaEngineAdapter::ReleaseRemoteStream(const uint32_t stream_id) {
  engine_.ReleaseRemoteStream(stream_id);
}

void MediaEngineAdapter::NoteOutboundDrop() {
  engine_.NoteOutboundDrop();
}

void MediaEngineAdapter::NoteUplinkBudget(const int64_t per_user_up_bps) {
  engine_.NoteUplinkBudget(per_user_up_bps);
}

void MediaEngineAdapter::ApplyTargets(const MediaTargets& targets) {
  engine_.ApplyTargets(targets);
}

void MediaEngineAdapter::SetMuted(const bool muted) {
  engine_.SetMuted(muted);
}

bool MediaEngineAdapter::IsMuted() const {
  return engine_.IsMuted();
}

Roe<void> MediaEngineAdapter::SetCameraEnabled(const bool enabled, const int display_rotation_degrees) {
  return engine_.SetCameraEnabled(enabled, display_rotation_degrees);
}

bool MediaEngineAdapter::IsCameraEnabled() const {
  return engine_.IsCameraEnabled();
}

bool MediaEngineAdapter::HasLocalCapture() const {
  return engine_.HasLocalCapture();
}

void MediaEngineAdapter::RequestVideoKeyframe() {
  engine_.RequestVideoKeyframe();
}

double MediaEngineAdapter::PathPressure() const {
  return engine_.PathPressure();
}

MediaEngineHealth MediaEngineAdapter::HealthSnapshot() const {
  return engine_.HealthSnapshot();
}

} // namespace pbr
