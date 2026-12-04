#include "feature/calls/CallMedia.h"

#include "feature/calls/CallDirectPath.h"
#include "feature/calls/CallHopPath.h"
#include "feature/calls/CallLivePolicy.h"

#include "common/Logger.h"

#include <algorithm>
#include <utility>
#include "common/PbrCompat.h"

namespace pbr {
namespace {

logging::Logger& CallMediaLog() {
  static logging::Logger logger = logging::getLogger("CallMedia");
  return logger;
}

const char* PathName(const CallMediaPath path) {
  switch (path) {
    case CallMediaPath::Undecided:
      return "undecided";
    case CallMediaPath::Direct:
      return "direct";
    case CallMediaPath::Hop:
      return "hop";
  }
  return "?";
}

/** The leg a call's path runs on (live's neutral words, LS003): the 1:1 path on the pair leg, the hop on the relay seat. */
LivePathKind LegOf(const CallMediaPath path) {
  switch (path) {
    case CallMediaPath::Direct:
      return LivePathKind::Pair;
    case CallMediaPath::Hop:
      return LivePathKind::RelaySeat;
    case CallMediaPath::Undecided:
      break;
  }
  return LivePathKind::None;
}

} // namespace

CallMedia::CallMedia(std::string call_id, CallMediaResources& resources)
    : call_id_(std::move(call_id)),
      resources_(resources),
      session_(call_id_, *resources.engine, resources.policy ? *resources.policy : CallLivePolicy::Unbound()) {
  session_.SetMediaClaim(resources.seat); // the device's: what the engine's start for a path holds
  if (resources.live_events) {
    session_.SetOutbox(resources.live_events(call_id_)); // the session's events come back here (HandleLiveEvent)
  }
}

CallMedia::~CallMedia() = default;

CallHopPath* CallMedia::Hop() {
  if (!hop_ && resources_.make_hop) {
    hop_serial_ = ++resources_.next_path_serial;
    hop_ = resources_.make_hop(call_id_, hop_serial_, session_, hop_carries_media_);
    if (hop_) {
      CallMediaLog().info << "group path built call_id=" << call_id_ << " serial=" << hop_serial_;
    }
  }
  return hop_.get();
}

CallDirectPath* CallMedia::Direct() {
  if (!direct_ && resources_.make_direct) {
    direct_serial_ = ++resources_.next_path_serial;
    direct_ = resources_.make_direct(call_id_, direct_serial_, session_, hop_carries_media_);
    if (direct_) {
      CallMediaLog().info << "1:1 path built call_id=" << call_id_ << " serial=" << direct_serial_;
    }
  }
  return direct_.get();
}

void CallMedia::DropDirect() {
  direct_.reset();
  direct_serial_ = 0;
}

Roe<void> CallMedia::StartEngine(const CallMediaPath path, MediaPacketSendFn send) {
  if (auto started = session_.StartEngineFor(LegOf(path), std::move(send)); !started) {
    return started;
  }
  CallMediaLog().info << "engine started call_id=" << call_id_ << " path=" << PathName(path);
  return {};
}

void CallMedia::StopEngine(const char* why) {
  const std::string running = session_.EngineRunningSession();
  if (!running.empty() && running != call_id_) {
    // Parity: the stop paths always stopped leftover media (a drifted engine is worse than a stop).
    CallMediaLog().warning << "stopping engine running call_id=" << running << " for call_id=" << call_id_ << " ("
                           << (why ? why : "") << ")";
  }
  session_.StopEngine();
}

Roe<void> CallMedia::BeginDirect(const std::string& peer_identity, const bool offerer) {
  CallDirectPath* direct = Direct();
  if (!direct) {
    return Error("direct media path unavailable");
  }
  session_.HoldMediaClaim();
  CallMediaLog().info << "begin direct call_id=" << call_id_ << " role=" << (offerer ? "offerer" : "answerer");
  direct->ScheduleDirectStart(call_id_, peer_identity, offerer);
  return {};
}

void CallMedia::HoldSeatForHop() {
  session_.HoldMediaClaim();
}

void CallMedia::ReleaseDirect() {
  CallDirectPath* direct = DirectIfBuilt();
  if (!direct) {
    return;
  }
  if (!session_.MediaClaim()) {
    direct->ReleaseDirectTransport();
    return;
  }
  // The session's hand-off: the pair link may go only while this call holds the device's media claim.
  LiveMediaClaim::Token token;
  if (session_.MayHandOffPair(&token)) {
    direct->ReleaseDirectTransport(token);
  }
}

CallMediaPath CallMedia::DecideOnLocalAccept(const size_t n_joined, const std::optional<std::string>& sfu_hint) {
  CallHopPath* hop = Hop();
  const CallMediaPath path =
      hop && hop->OnLocalAcceptJoined(call_id_, n_joined, sfu_hint) ? CallMediaPath::Hop : CallMediaPath::Direct;
  CallMediaLog().info << "local accept call_id=" << call_id_ << " n=" << n_joined
                      << " mode=" << CallMediaPathName(path);
  return path;
}

CallMediaPath CallMedia::DecideOnRemoteAccept(const size_t n_joined, const std::string& joiner_identity,
                                              const CallMediaPath current) {
  CallHopPath* hop = Hop();
  CallMediaPath path = CallMediaPath::Direct;
  if ((hop && hop->OnRemoteAcceptJoined(call_id_, n_joined, joiner_identity)) ||
      (current == CallMediaPath::Hop && !session_.Policy().MayMigrate(call_id_, LiveMigration::RelayToPair))) {
    path = CallMediaPath::Hop; // a group call never goes back to 1:1 (V050)
  }
  CallMediaLog().info << "remote accept call_id=" << call_id_ << " n=" << n_joined << " joiner=" << joiner_identity
                      << " mode=" << CallMediaPathName(path);
  return path;
}

bool CallMedia::HopAttached() const {
  return hop_ && hop_->IsSfuAttached();
}

bool CallMedia::HopInFlight() const {
  return hop_ && hop_->IsAwaitingSfuRecovery();
}

bool CallMedia::ExpectsHop() {
  CallHopPath* hop = Hop(); // the store may already say "group" before the hop path ran
  return hop && hop->ExpectsGroupMedia(call_id_);
}

void CallMedia::ExpectHopAttach() {
  if (CallHopPath* hop = Hop()) {
    hop->BeginSfuAttachWait(call_id_);
  }
}

void CallMedia::SetMuted(const bool muted) {
  session_.SetMuted(muted);
}

Roe<void> CallMedia::SetCamera(const bool enabled, const int display_rotation_degrees) {
  if (hop_) {
    hop_->RefreshAdaptation(call_id_, enabled);
  }
  if (!enabled) {
    (void)session_.SetCamera(false, 0);
    return {};
  }
  return session_.SetCamera(true, display_rotation_degrees);
}

bool CallMedia::CameraOn() const {
  return session_.CameraOn();
}

void CallMedia::RequestKeyframe() {
  session_.RequestKeyframe();
}

Roe<void> CallMedia::Retry() {
  CallDirectPath* direct = DirectIfBuilt();
  return direct ? direct->RetryMeshMedia(call_id_) : Roe<void>(Error("direct media path unavailable"));
}

Roe<void> CallMedia::ResumeFromInbound() {
  CallDirectPath* direct = DirectIfBuilt();
  return direct ? direct->ResumeMeshMediaFromInbound(call_id_) : Roe<void>(Error("direct media path unavailable"));
}

void CallMedia::OnMediaKeyReady() {
  if (direct_) {
    direct_->OnMediaKeyReady(call_id_);
  }
}

void CallMedia::OnMediaKeyInstalled(const CallMediaKeyOrigin origin) {
  if (hop_) {
    hop_->OnMediaKeyInstalled(call_id_, origin);
  }
}

LivePairCallbacks CallMedia::AcceptInbound(const LiveInboundHello& hello) {
  CallDirectPath* direct = Direct();
  return direct ? direct->AcceptInbound(hello) : LivePairCallbacks{};
}

void CallMedia::OnPeerGaveUpReaching() {
  if (direct_) {
    direct_->OnPeerGaveUpReaching(call_id_);
  }
}

void CallMedia::OnPathPolicyChanged() {
  if (direct_) {
    direct_->OnPathPolicyChanged(call_id_);
  }
}

void CallMedia::OnLocalNetworkMoved() {
  if (direct_) {
    direct_->OnLocalNetworkChanged();
  }
  if (hop_) {
    hop_->OnLocalNetworkMoved();
  }
}

void CallMedia::OnJoinedCountObserved(const size_t n_joined) {
  if (CallHopPath* hop = Hop()) {
    hop->OnJoinedCountObserved(call_id_, n_joined);
  }
}

Roe<void> CallMedia::OnInboundSfuAttach(const CallSfuAttachDetail& attach, const std::string& sender) {
  CallHopPath* hop = Hop();
  return hop ? hop->OnInboundSfuAttach(call_id_, attach, sender) : Roe<void>(Error("no group path for the call"));
}

void CallMedia::OnInboundSfuAttachFailed(const CallSfuAttachFailedDetail& detail) {
  if (hop_) {
    hop_->OnInboundSfuAttachFailed(detail);
  }
}

void CallMedia::OnInboundHopRefuse(const CallHopRefuseDetail& detail) {
  if (hop_) {
    hop_->OnInboundHopRefuse(detail);
  }
}

void CallMedia::ClearSfuAttachWait() {
  if (hop_) {
    hop_->ClearSfuAttachWait();
  }
}

void CallMedia::OnPeerMediaRelayCapLearned(const std::string& peer_id) {
  if (hop_) {
    hop_->OnPeerMediaRelayCapLearned(call_id_, peer_id);
  }
}

void CallMedia::OnParticipantGone(const std::string& identity) {
  if (hop_) {
    hop_->OnParticipantGone(call_id_, identity);
  }
}

void CallMedia::SetParticipants(const CallMediaPeople& people) {
  session_.SetSelf(people.self);
  for (const LiveParticipant* participant : session_.Participants().InSession()) {
    const bool still_in = std::any_of(people.others.begin(), people.others.end(),
                                      [&](const CallMediaPeople::Other& o) { return o.identity == participant->Id(); });
    if (!still_in) {
      session_.Remove(participant->Id());
    }
  }
  for (const CallMediaPeople::Other& other : people.others) {
    session_.Admit(other.identity);
    session_.SetSenderState(other.identity, other.sender); // V060: what their roster row says
  }
}

bool CallMedia::IsOnHop() const {
  return hop_ && hop_->IsOnSfuForCall(call_id_);
}

void CallMedia::OnMediaStopped() {
  if (hop_) {
    hop_->OnMediaStopped(call_id_);
  }
}

void CallMedia::StopMedia() {
  if (direct_) {
    direct_->StopMeshMedia(call_id_); // tears the 1:1 path down, engine included
    return;
  }
  if (session_.EngineUp()) {
    session_.StopEngine();
  }
}

void CallMedia::HandleLiveEvent(const LiveEvent& event) {
  if (hop_) {
    hop_->HandleLiveEvent(event); // what the relay path found: calls' words and acts are the group path's
  }
}

void CallMedia::HandleDirectEvent(const uint64_t serial, DirectPathEvent& event) {
  if (direct_ && serial == direct_serial_) {
    direct_->Handle(event);
  }
}

void CallMedia::HandleHopEvent(const uint64_t serial, HopPathEvent& event) {
  if (hop_ && serial == hop_serial_) {
    hop_->Handle(event);
  }
}

CallMedia::View CallMedia::PathsView() const {
  View view;
  if (direct_) {
    view.direct = direct_->Status();
  }
  if (hop_) {
    view.hop_attached = hop_->IsSfuAttached();
    view.hop_in_flight = hop_->IsAwaitingSfuRecovery();
    view.recovery = hop_->Recovery();
    if (view.hop_attached) {
      view.hop_health = hop_->HopHealth();
    }
  }
  return view;
}

} // namespace pbr
