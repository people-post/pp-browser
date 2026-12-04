#include "feature/live/LiveSession.h"

#include "common/live/MediaRelayStream.h"
#include "common/live/MediaSessionsOwner.h"
#include "common/runtime/AppRuntime.h"

#include <algorithm>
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

Roe<void> LiveSession::StartEngineFor(const LivePathKind path, MediaPacketSendFn send) {
  PP_ASSERT_ON_OWNER(kMediaSessionsOwner);
  if (claim_ && !claim_->AllowsPathOp(claim_->Acquire(session_id_))) {
    return Error("media seat will not hold call " + session_id_);
  }
  if (auto started = StartEngine(std::move(send)); !started) {
    return started;
  }
  if (claim_) {
    claim_->NoteStart(session_id_);
    // NoteStart bumps the epoch; the session must still hold the claim (a concurrent release lost it).
    if (!claim_->IsBound(session_id_)) {
      StopEngine();
      return Error("media seat lost call " + session_id_ + " during start");
    }
  }
  NoteEngineStarted(path);
  return {};
}

bool LiveSession::MayHandOffPair(LiveMediaClaim::Token* token) const {
  if (!claim_) {
    return true;
  }
  const LiveMediaClaim::Token held = claim_->CurrentToken();
  // Another session took the claim (or none holds it): this session's pair link is not ours to drop now.
  if (held.session_id != session_id_ || !claim_->AllowsPathOp(held)) {
    return false;
  }
  if (token) {
    *token = held;
  }
  return true;
}

LiveRelayPath& LiveSession::OpenRelayPath(LiveRelayPathSpec spec) {
  CloseRelayPath();
  frame_channel_ = std::make_shared<LiveFrameChannel>(session_id_, std::move(spec.frame_context), engine_handle_,
                                                      std::move(spec.send), *spec.clock);
  relay_seat_ = std::make_unique<LiveRelaySeat>(std::move(spec.seat_ports));
  relay_path_ = std::make_unique<LiveRelayPath>(session_id_, *frame_channel_, *relay_seat_, *engine_handle_, keys_,
                                                static_cast<ILiveParticipantsOwner&>(*this), liveness_, *spec.signals,
                                                policy_, *spec.clock);
  relay_path_->SetEvents(events_);
  return *relay_path_;
}

void LiveSession::SetOutbox(OwnerOutbox<LiveEvent> outbox) {
  events_ = std::move(outbox);
  if (relay_path_) {
    relay_path_->SetEvents(events_); // what the relay path finds goes up through the session's outbox
  }
}

void LiveSession::CloseRelayPath() {
  relay_path_.reset();
  relay_seat_.reset();
  frame_channel_.reset();
}

LivePairPath& LiveSession::OpenPairPath(const LivePairPathSpec spec) {
  pair_path_ = std::make_unique<LivePairPath>(session_id_, policy_, *spec.transport, *spec.reach, spec.key_rounds,
                                              spec.key_round);
  return *pair_path_;
}

void LiveSession::TakeSeat(LiveSeatAttach at, std::function<void(Roe<void>)> done) {
  if (!relay_path_) {
    done(Error("no relay path open for session " + session_id_));
    return;
  }
  relay_path_->TakeSeat(std::move(at), std::move(done));
}

void LiveSession::MoveSeat(LiveSeatAttach at, std::function<void(Roe<void>)> done) {
  if (!relay_path_) {
    done(Error("no relay path open for session " + session_id_));
    return;
  }
  relay_path_->MoveSeat(std::move(at), std::move(done));
}

void LiveSession::LeaveSeat() {
  if (relay_path_) {
    relay_path_->LeaveSeat();
  }
}

void LiveSession::StopRelayPath() {
  if (relay_path_) {
    relay_path_->Stop();
  }
}

void LiveSession::ConnectPair(LivePairConnectRequest request, LivePairConnectHooks hooks) {
  if (pair_path_) {
    pair_path_->Start(std::move(request), std::move(hooks));
  }
}

void LiveSession::SetSelf(const LiveParticipantId& self) {
  if (self == self_) {
    return;
  }
  self_ = self;
  local_stream_id_ = self_.empty() ? 0 : PublisherStreamIdForIdentity(self_);
}

uint32_t LiveSession::StreamIdOf(const LiveParticipantId& who) const {
  if (who == self_ && local_stream_id_ != 0) {
    return local_stream_id_;
  }
  if (const LiveParticipant* participant = participants_.Find(who)) {
    return participant->StreamId();
  }
  return PublisherStreamIdForIdentity(who);
}

LiveSessionView LiveSession::View() const {
  LiveSessionView view;
  view.id = session_id_;
  view.local_stream_id = local_stream_id_;
  const std::vector<std::string>& quiet = liveness_.Quiet();
  for (const LiveParticipant* participant : participants_.InSession()) {
    view.participants.push_back({participant->Id(), participant->Role(), participant->StreamId(),
                                 participant->SenderState(),
                                 std::find(quiet.begin(), quiet.end(), participant->Id()) != quiet.end()});
  }
  return view;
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
