#include "feature/live/LiveEngineHandle.h"

#include "common/PbrCompat.h"

namespace pbr {

bool LiveEngineHandle::Runs() const {
  return engine_.IsActive() && engine_.ActiveSessionId() == session_id_;
}

bool LiveEngineHandle::RunsOn(const LivePathKind leg) const {
  return started_on_.load(std::memory_order_acquire) == leg && Runs();
}

bool LiveEngineHandle::RunsAnother() const {
  if (!engine_.IsActive()) {
    return false;
  }
  const std::string running = engine_.ActiveSessionId();
  return !running.empty() && running != session_id_;
}

bool LiveEngineHandle::Deliver(const MediaPacket& packet) {
  if (!Runs()) {
    return false;
  }
  engine_.OnInboundPacket(packet);
  return true;
}

void LiveEngineHandle::ReleaseRemoteStream(const uint32_t stream_id) {
  if (Runs()) {
    engine_.ReleaseRemoteStream(stream_id);
  }
}

void LiveEngineHandle::NoteOutboundDrop() {
  if (Runs()) {
    engine_.NoteOutboundDrop();
  }
}

void LiveEngineHandle::NoteUplinkBudget(const int64_t per_user_up_bps) {
  if (Runs()) {
    engine_.NoteUplinkBudget(per_user_up_bps);
  }
}

void LiveEngineHandle::ApplyTargets(const MediaTargets& targets) {
  if (Runs()) {
    engine_.ApplyTargets(targets);
  }
}

} // namespace pbr
