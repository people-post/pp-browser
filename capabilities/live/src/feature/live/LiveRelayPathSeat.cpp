// LiveRelayPath's seat: taking it (the attach, on the session's relay or this device's own), its commit (the generation
// fence, the engine's start for the seat, the seat live) and keeping it (the reattach attempt after a lost transport).
// From calls' CallHopPath (live-sessions S5); the product's checks, key and words are asked of its ILiveRelayPathHost.
#include "feature/live/LiveRelayPath.h"

#include "common/live/MediaSessionsOwner.h"
#include "common/runtime/AppRuntime.h"

#include <utility>
#include "common/PbrCompat.h"

namespace pbr {

// --- The seat ---------------------------------------------------------------------------------------------------------

void LiveRelayPath::SetSeated(const bool on) {
  seated_ = on;
  if (seated_flag_) {
    seated_flag_->store(on, std::memory_order_release);
  }
}

void LiveRelayPath::LeaveSeat() {
  if (seat_.HasRelay()) {
    seat_.Detach();
  }
  SetSeated(false);
  LeaveRelay();
}

void LiveRelayPath::MoveSeat(LiveSeatAttach at, std::function<void(Roe<void>)> done) {
  if (Seated() && AttachedRelay() != at.target.relay_peer_id) {
    LeaveSeat();
  }
  TakeSeat(std::move(at), std::move(done));
}

void LiveRelayPath::Stop() {
  CancelFlights();
  if (Seated() && seat_.HasRelay()) {
    seat_.Detach();
  }
  SetSeated(false);
  ReleaseFlight();
  LeaveRelay();
  ClearPendingMove();
  channel_.ResetStreams();
  StopLivenessWatch();
  ResetRecovery();
}

void LiveRelayPath::ForgetSeat() {
  SetSeated(false);
  remote_seat_.reset();
  remote_seat_active_ = false;
}

void LiveRelayPath::AnnounceSeat(const LiveSeatNotice& target) {
  if (!Seated() || channel_.LocalStreamId() == 0) {
    return;
  }
  if (!ports_.self || !ports_.self()) {
    return; // this device unknown: no "everyone but us" to tell
  }
  log().info << "announce seat stream=" << channel_.LocalStreamId() << " session=" << session_;
  // Announced now and once more while the seat stays the one announced (the path manager's repeat).
  Announce(LiveSeatNotice{target.relay_peer_id, target.relay_addr, channel_.LocalStreamId()});
}

void LiveRelayPath::Defer(std::function<void()> step) {
  // A step runs as the next event, never inside the flow that reported it.
  PP_ASSERT_ON_OWNER(kMediaSessionsOwner);
  outbox_.Emit(live_relay_path_event::Continue{steps_.Store(std::move(step))});
}

void LiveRelayPath::TakeSeat(LiveSeatAttach at, std::function<void(Roe<void>)> done) {
  if (mesh::IMediaRelayClient* relay = seat_.Relay()) {
    if (auto local_pid = relay->LocalPeerIdBase58()) {
      at.own_relay = *local_pid == at.target.relay_peer_id;
    }
  }
  if (at.own_relay) {
    TakeOwnRelaySeat(std::move(at), std::move(done));
  } else {
    TakeSeatThroughRelay(std::move(at), std::move(done));
  }
}

std::function<void(mesh::MediaDataFrame)> LiveRelayPath::FrameSink(const LiveSeatAttach& at) {
  return channel_.MakeFrameSink(keys_, at.frames_ready);
}

void LiveRelayPath::TakeOwnRelaySeat(LiveSeatAttach at, std::function<void(Roe<void>)> done) {
  mesh::IMediaRelayClient* relay = seat_.Relay();
  if (!host_->MayHostSeats() || !relay->IsStarted()) {
    log().warning << "seat refused on our own relay (hosts=" << (host_->MayHostSeats() ? 1 : 0)
                  << " started=" << (relay->IsStarted() ? 1 : 0) << ")";
    done(host_->Failure(LiveErrorCode::LocalRelayUnavailable));
    return;
  }
  log().info << "seat on our own relay session=" << session_;
  auto attached = relay->AttachAsLocalHop(session_, FrameSink(at));
  if (!attached || !attached->ok) {
    done(Error(attached ? attached->error : attached.error().message));
    return;
  }
  done(CommitSeat(at, host_->OwnRelayUpBps()));
}

void LiveRelayPath::TakeSeatThroughRelay(LiveSeatAttach at, std::function<void(Roe<void>)> done) {
  if (at.target.relay_addr.empty()) {
    at.target.relay_addr = host_->RelayAddr(at.target.relay_peer_id);
  }
  mesh::MediaRelayAttachHooks hooks;
  hooks.accept_quote = policy_.QuoteGate(session_);
  hooks.on_frame = FrameSink(at);
  AttachThroughSeat(std::move(at), std::move(hooks), std::move(done), /*reattach=*/false);
}

void LiveRelayPath::AttachThroughSeat(LiveSeatAttach at, mesh::MediaRelayAttachHooks hooks,
                                      std::function<void(Roe<void>)> done, const bool reattach) {
  const mesh::MediaRelayAttachRequest request = host_->SeatRequest(at.target);
  // The commit (the engine, adaptation, the seat's state) is owner state: the relay's answer — success or failure —
  // comes back as the seat's event, never run on its I/O thread.
  seat_.Attach(request, std::move(hooks),
               [this, pending = std::make_shared<LiveSeatAttach>(std::move(at)), done = std::move(done),
                reattach](const live_seat_event::Attached& answer) {
                 if (!answer.ok) {
                   done(Error(answer.error));
                   return;
                 }
                 done(reattach ? CommitReattach(*pending, answer.a_up_bps) : CommitSeat(*pending, answer.a_up_bps));
               });
}

void LiveRelayPath::OnSeatEvent(LiveRelaySeatEvent& event) {
  if (auto* attached = std::get_if<live_seat_event::Attached>(&event)) {
    seat_.OnAttached(*attached);
  } else if (auto* lost = std::get_if<live_seat_event::TransportLost>(&event)) {
    if (seat_.IsCurrent(*lost)) {
      OnSeatLost();
    }
  }
}

// --- The commit -------------------------------------------------------------------------------------------------------

Roe<void> LiveRelayPath::CommitSeat(const LiveSeatAttach& at, const int64_t up_bps) {
  channel_.MakeLive(keys_); // a rotation from now on reaches the ring this attach's frames use
  host_->OnSeatAnswered(at, up_bps);
  if (auto admitted = host_->Admits(at); !admitted) {
    seat_.Detach();
    return admitted;
  }
  const bool gen_current = IsGenerationCurrent(at.gen_at_start);
  if (!gen_current) {
    log().info << "seat attach of a stale flight want=" << at.gen_at_start << " have=" << Generation()
               << " session=" << session_ << " seated=" << (Seated() ? 1 : 0)
               << " media=" << engine_.RunningSessionForLog();
  }
  // Parallel attaches for one session (duplicate notices, a re-pick) must not re-start the engine: a send swap or a
  // detach clears what it receives. Once the session's engine runs, skip the start when it runs on this relay, or when
  // this attach is stale (a newer flight owns the generation). A deliberate move (current generation, another relay)
  // still re-points the engine's send, so it follows the new seat.
  const bool engine_live = engine_.Runs();
  const bool same_relay = !AttachedRelay().empty() && AttachedRelay() == at.target.relay_peer_id;
  if (engine_live && (same_relay || !gen_current)) {
    log().info << "seat attach: engine already live session=" << session_ << " relay=" << at.target.relay_peer_id
               << " attached=" << AttachedRelay() << " same_relay=" << (same_relay ? 1 : 0)
               << " gen_current=" << (gen_current ? 1 : 0);
    MarkSeatLive(at, /*fresh_start=*/false);
    log().info << "seat attach done session=" << session_ << " relay=" << at.target.relay_peer_id;
    return {};
  }
  // Superseded: a newer flight owns another relay — no start (and no detach: that would cut the newer attach).
  if (!gen_current && !AttachingRelay().empty() && AttachingRelay() != at.target.relay_peer_id) {
    log().info << "seat attach superseded session=" << session_ << " want=" << at.target.relay_peer_id
               << " in_flight=" << AttachingRelay();
    return {};
  }
  // A stale attach (across stops and starts) proceeds only while it still owns the flight.
  if (!gen_current && !engine_live && !OwnsAttachFlight(at)) {
    log().info << "seat attach aborted (stale, no flight) session=" << session_ << " want=" << at.gen_at_start
               << " have=" << Generation() << " flight_gen=" << FlightGeneration() << " attaching=" << AttachingRelay();
    seat_.Detach();
    return Error("attach aborted");
  }
  if (auto started = StartSeatMedia(at); !started) {
    return started;
  }
  MarkSeatLive(at, /*fresh_start=*/true);
  log().info << "seat attach done session=" << session_ << " relay=" << at.target.relay_peer_id;
  return {};
}

bool LiveRelayPath::OwnsAttachFlight(const LiveSeatAttach& at) const {
  return OwnsFlight(at.gen_at_start) || (!AttachingRelay().empty() && AttachingRelay() == at.target.relay_peer_id) ||
         // A stop may bump the generation while the session still waits to be told its relay.
         AttachWaiting();
}

Roe<void> LiveRelayPath::StartSeatMedia(const LiveSeatAttach& at) {
  if (!at.own_relay) {
    seat_.StartReading();
    log().info << "seat reading frames session=" << session_;
  }
  log().info << "seat starts the engine session=" << session_ << " pub_stream=" << channel_.LocalStreamId();
  if (!host_->HoldsMedia()) {
    seat_.Detach();
    return Error("no live call for media " + session_);
  }
  if (auto started = host_->StartEngine(channel_.MakeSendFn()); !started) {
    log().info << "seat attach aborted at the engine's start (" << started.error().message << ") session=" << session_;
    seat_.Detach();
    SetSeated(false);
    return started.error();
  }
  if (!host_->SessionActive()) {
    log().info << "seat attach aborted after the engine's start (inactive) session=" << session_
               << " gen_want=" << at.gen_at_start << " gen_have=" << Generation();
    seat_.Detach();
    host_->StopEngine("hop attach aborted: call inactive");
    SetSeated(false);
    return Error("attach aborted");
  }
  return {};
}

void LiveRelayPath::MarkSeatLive(const LiveSeatAttach& at, const bool fresh_start) {
  at.frames_ready->store(true, std::memory_order_release);
  SetSeated(true);
  SetAttachedRelay(at.target.relay_peer_id);
  SetAttachingRelay({});
  if (!at.own_relay) {
    remote_seat_ = at.target;
    remote_seat_active_ = true;
    ResetAttempts();
  } else if (fresh_start) {
    remote_seat_.reset();
    remote_seat_active_ = false;
  }
  OnSignal(at.target, Seated());
  SyncSubscriptions(Seated());
  AnnounceSeat(at.target);
  ClearAttachWait();
  host_->RefreshAdaptation();
  host_->ReleaseClaim(at.target.relay_peer_id);
  StartLivenessWatch();
  host_->OnSeatLive(at, fresh_start);
}

// --- The reattach after a lost transport -------------------------------------------------------------------------------

bool LiveRelayPath::MayReattach() const {
  if (!Seated() || InFlight() || AttemptInFlight()) {
    return false;
  }
  mesh::IMediaRelayClient* relay = seat_.Relay();
  if (!relay || relay->IsLocalHopAttached()) {
    return false;
  }
  return remote_seat_ && remote_seat_active_ && engine_.Runs();
}

void LiveRelayPath::OnSeatLost() {
  if (!MayReattach()) {
    return;
  }
  if (QuickAttemptsSpent()) {
    if (SteadyRetryPending()) {
      return;
    }
    log().warning << "reattach: quick attempts spent=" << Attempts() << ", again every " << SteadyRetry().count()
                  << " ms session=" << session_;
    // The session reads Reconnecting (nothing flows) while it keeps trying at a steady pace: a phone out of coverage
    // comes back without its network moving, and waiting for a move left it out for good (lab: group_call_on_the_road).
    host_->OnReattachSlow();
    ScheduleSteadyRetry();
    return;
  }
  StartReattachAttempt();
}

void LiveRelayPath::OnReattachRetry(const bool steady) {
  // Another attach brought the transport back meanwhile: nothing to retry.
  if (mesh::IMediaRelayClient* relay = seat_.Relay(); relay && relay->IsAttached()) {
    return;
  }
  if (!steady) {
    OnSeatLost();
    return;
  }
  if (MayReattach()) {
    StartReattachAttempt();
  }
}

void LiveRelayPath::OnNetworkMoved() {
  if (!remote_seat_ || !remote_seat_active_) {
    return;
  }
  // Attempts spent while the network was down say nothing about the network now: a fresh budget, and a reattach that
  // had stopped tries again (a retry still pending picks the budget up).
  if (RestartRecovery()) {
    log().info << "reattach again: the local network moved session=" << session_;
    OnSeatLost();
  }
}

void LiveRelayPath::StartReattachAttempt() {
  const int attempt = BeginAttempt();
  const uint64_t gen = Generation();
  log().warning << "seat transport lost — reattach attempt=" << attempt << " relay=" << remote_seat_->relay_peer_id
                << " session=" << session_;
  host_->OnReattaching(attempt);
  // The completion runs on the owner (from the attach's event, or a deferred early failure).
  Defer([this, gen, attempt]() {
    Reattach([this, gen, attempt](Roe<void> ok) {
      AttemptEnded();
      if (!IsGenerationCurrent(gen)) {
        return;
      }
      if (ok) {
        log().info << "reattach ok session=" << session_;
        AttemptSucceeded();
        host_->OnReattached();
        return;
      }
      log().warning << "reattach failed attempt=" << attempt << " err=" << ok.error().message
                    << " session=" << session_;
      if (AttemptFailed(attempt) == LiveRetryAfterFailure::SteadyPace) {
        OnReattachRetry(/*steady=*/false); // spent: the steady pace from this failure on, as a backoff's end would
      }
    });
  });
}

void LiveRelayPath::Reattach(std::function<void(Roe<void>)> done) {
  LiveSeatAttach at;
  at.target = remote_seat_ ? *remote_seat_ : LiveSeatNotice{};
  at.gen_at_start = Generation();
  if (!seat_.Relay() || !seat_.HasDial()) {
    done(Error("media_relay not available"));
    return;
  }
  if (!LiveOnSeat()) {
    done(Error("sfu not active"));
    return;
  }
  if (at.target.relay_peer_id.empty()) {
    done(Error("missing hop_peer_id"));
    return;
  }
  if (auto local_pid = seat_.Relay()->LocalPeerIdBase58(); local_pid && *local_pid == at.target.relay_peer_id) {
    done(Error("guest reattach is remote-hop only"));
    return;
  }
  if (auto keyed = host_->LoadKey(at); !keyed) {
    done(keyed.error());
    return;
  }
  // The engine is already live: frames flow as soon as the relay session is back.
  at.frames_ready->store(true, std::memory_order_release);
  channel_.MakeLive(keys_);
  host_->InstallCurrentKey(); // a rotation that arrived while the transport was down
  log().info << "reattach begin session=" << session_ << " relay=" << at.target.relay_peer_id;
  if (at.target.relay_addr.empty()) {
    at.target.relay_addr = host_->RelayAddr(at.target.relay_peer_id);
  }
  mesh::MediaRelayAttachHooks hooks;
  hooks.accept_quote = policy_.QuoteGate(session_);
  hooks.still_wanted = [this, gen = at.gen_at_start]() { return IsGenerationCurrent(gen); };
  hooks.on_frame = FrameSink(at);
  AttachThroughSeat(std::move(at), std::move(hooks), std::move(done), /*reattach=*/true);
}

Roe<void> LiveRelayPath::CommitReattach(const LiveSeatAttach& at, const int64_t up_bps) {
  PP_ASSERT_ON_OWNER(kMediaSessionsOwner);
  if (!IsGenerationCurrent(at.gen_at_start)) {
    seat_.Detach();
    return Error("reattach aborted");
  }
  if (channel_.LocalStreamId() == 0) {
    channel_.SetLocalStreamId(host_->LocalStream());
  }
  seat_.StartReading();
  SetQuotedUpBps(up_bps);
  remote_seat_ = at.target;
  remote_seat_active_ = true;
  OnSignal(at.target, Seated());
  SyncSubscriptions(Seated());
  AnnounceSeat(at.target);
  host_->RefreshAdaptation();
  log().info << "reattach done session=" << session_ << " relay=" << at.target.relay_peer_id;
  return {};
}

} // namespace pbr
