#include "feature/live/LiveSession.h"

#include "common/live/MediaSessionsOwner.h"
#include "common/runtime/AppRuntime.h"

#include <utility>
#include "common/PbrCompat.h"

namespace pbr {

LiveSession::LiveSession(std::string session_id, IMediaSessionEngine& engine, const ILivePolicy& policy)
    : session_id_(std::move(session_id)),
      engine_(engine),
      policy_(policy),
      engine_handle_(std::make_shared<LiveEngineHandle>(session_id_, engine)),
      liveness_(policy.Liveness(session_id_)) {}

Roe<void> LiveSession::StartEngine(MediaPacketSendFn send) {
  PP_ASSERT_ON_OWNER(kMediaSessionsOwner);
  return engine_.StartDuplex(session_id_, std::move(send));
}

void LiveSession::NoteEngineStarted(const LivePathKind leg) {
  PP_ASSERT_ON_OWNER(kMediaSessionsOwner);
  engine_handle_->NoteStarted(leg);
}

void LiveSession::StopEngine() {
  PP_ASSERT_ON_OWNER(kMediaSessionsOwner);
  engine_.Stop();
}

Roe<void> LiveSession::SetCamera(const bool enabled, const int display_rotation_degrees) {
  return engine_.SetCameraEnabled(enabled, display_rotation_degrees);
}

} // namespace pbr
