#include "feature/live/LivePairPath.h"

#include "common/runtime/AppRuntime.h"
#include "common/live/MediaSessionsOwner.h"

#include <algorithm>
#include <chrono>
#include <type_traits>
#include <utility>
#include <variant>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {
namespace {

constexpr int kConnectAttempts = 5;
/** Full OpenChannel + hello; 2.5 s was far too short on Android LAN. */
constexpr int kConnectAttemptTimeoutMs = 15000;
/** Drain abandoned stream callbacks before the next attempt. */
constexpr int kRetryDelayMs = 1500;

std::atomic<uint32_t> g_inbound_unbound_drops{0};

/** The receive side logs from the transport's I/O thread (no owner there). */
logging::Logger& ReceiveLog() {
  static logging::Logger logger = logging::getLogger("LivePairPath");
  return logger;
}

} // namespace

LivePairPath::LivePairPath(LiveSessionId session, const ILivePolicy& policy, ILiveTransport& transport,
                           mesh::PeerReachCoordinator& reach, const int key_rounds,
                           const std::chrono::milliseconds key_round)
    : transport_(transport),
      reach_(reach),
      attempt_timeout_ms_(kConnectAttemptTimeoutMs),
      session_(std::move(session)),
      policy_(&policy),
      key_rounds_(key_rounds),
      key_round_(key_round) {
  redirectLogger("LivePairPath");
}

LivePairPath::~LivePairPath() {
  shut_down_.store(true, std::memory_order_release);
  Abort();
}

void LivePairPath::SetConnectOutbox(OwnerOutbox<ConnectEvent> outbox) {
  connect_outbox_ = std::move(outbox);
}

void LivePairPath::Handle(ConnectEvent& event) {
  std::visit(
      [this](auto& e) {
        using E = std::decay_t<decltype(e)>;
        if constexpr (std::is_same_v<E, connect_event::LinkReady>) {
          if (Current(e.seq)) {
            reach_id_ = 0;
            OnLinkReady(e.seq, e.attempt, std::move(e.reached));
          }
        } else if constexpr (std::is_same_v<E, connect_event::AttemptDone>) {
          log().info << "ConnectAsync done attempt=" << e.attempt << " ok=" << (e.connected ? 1 : 0)
                     << (e.connected ? "" : (" err=" + e.connected.error().message));
          OnAttemptFinished(e.seq, e.attempt, std::move(e.connected));
        } else if constexpr (std::is_same_v<E, connect_event::WatchdogDue>) {
          OnWatchdog(e.seq, e.attempt);
        } else if constexpr (std::is_same_v<E, connect_event::RetryDue>) {
          if (retry_timer_id_ != 0 && Current(e.seq)) {
            retry_timer_id_ = 0;
            BeginAttempt(e.seq, e.attempt + 1);
          }
        } else if constexpr (std::is_same_v<E, connect_event::Finished>) {
          // Skipped if Abort / Start ran since — a stale give-up must not tear down a newer session.
          if (Current(e.seq) && hooks_.on_finished) {
            hooks_.on_finished(std::move(e.result));
          }
        } else {
          static_assert(!sizeof(E), "handle every ConnectEvent");
        }
      },
      event);
}

void LivePairPath::SetAttemptTimeoutMsForTest(const int timeout_ms) {
  attempt_timeout_ms_ = timeout_ms > 0 ? timeout_ms : kConnectAttemptTimeoutMs;
}

bool LivePairPath::Current(const uint64_t seq) const {
  return seq_.load(std::memory_order_acquire) == seq && !shut_down_.load(std::memory_order_acquire);
}

bool LivePairPath::MediaReady() const {
  // A bundle merely in hello / AwaitingMedia (glare) is not a connection — only MediaReady is.
  return transport_.Phase() == LivePairSessionPhase::MediaReady;
}

const char* LivePairPath::Role() const {
  return request_.params.offerer ? "offerer" : "answerer";
}

void LivePairPath::CancelTimers() {
  connect_outbox_.Cancel(retry_timer_id_);
  connect_outbox_.Cancel(watchdog_timer_id_);
}

void LivePairPath::Abort() {
  // Sequence state is calls-owner only (no lock).
  PP_ASSERT_ON_OWNER(kMediaSessionsOwner);
  seq_.fetch_add(1, std::memory_order_acq_rel);
  CancelTimers();
  // Completes the pending reach inline; its continuation sees the new sequence and returns.
  if (reach_id_ != 0) {
    reach_.Cancel(std::exchange(reach_id_, 0));
  }
  // The cancelled timers / reach were the completers for InFlight — clear it here.
  inflight_.store(false, std::memory_order_release);
}

void LivePairPath::Shutdown() {
  shut_down_.store(true, std::memory_order_release);
  Abort();
}

void LivePairPath::SetDiagProbe(LiveConnectEnvProbe probe) {
  diag_probe_ = std::move(probe);
}

LiveConnectEnv LivePairPath::DiagEnv() const {
  return diag_probe_ ? diag_probe_(request_.params.peer_key) : LiveConnectEnv{};
}

int64_t LivePairPath::DiagMs() const {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - diag_started_)
      .count();
}

void LivePairPath::Start(LivePairConnectRequest request, LivePairConnectHooks hooks) {
  PP_ASSERT_ON_OWNER(kMediaSessionsOwner);
  Abort();
  if (AppRuntime::IsShuttingDown() || shut_down_.load(std::memory_order_acquire)) {
    log().debug << "Start rejected: shutting down call_id=" << request.params.session_id;
    if (request.callbacks.on_failed) {
      request.callbacks.on_failed(LiveTransportFailure::Of(LiveTransportErr::Aborted, "shutdown in progress"));
    }
    return;
  }
  request_ = std::move(request);
  hooks_ = std::move(hooks);
  fresh_link_next_ = false;
  attempt_reused_link_ = false;
  attempt_current_ = 0;
  inflight_.store(true, std::memory_order_release);
  // V049 / B31: simultaneous open — both roles dial immediately. Carrier / home NAT only pass
  // flows the inside host started. Amp A026 elects one PeerLink; the transport claims one stream.
  reach_.AbandonDial(request_.params.peer_key);
  // The reach the owner's path policy asked for (calls: CallDirectPath::ApplyReachPolicy).
  log().info << "Connect start call_id=" << request_.params.session_id << " peer=" << request_.params.peer_key
             << " role=" << Role() << " exclude_direct=" << (request_.reach.exclude_direct ? 1 : 0)
             << " allow_punch=" << (request_.reach.allow_punch ? 1 : 0)
             << " race_circuit=" << (request_.reach.race_circuit ? 1 : 0);
  diag_started_ = std::chrono::steady_clock::now();
  diag_attempts_ = 0;
  diag_kind_ = mesh::PeerLinkKind::Unknown;
  diag_family_ = 0;
  diag_reach_failed_ = false;
  diag_reach_err_ = mesh::PeerReachCoordinator::Err::Ok;
  diag_why_ = "none";
  if (LiveDiagBudget::Shared().Allow(request_.params.session_id, LiveDiagEvent::Net)) {
    LiveNetLine(request_.params.session_id, request_.params.offerer, DiagEnv()).Emit();
  }
  BeginAttempt(seq_.load(std::memory_order_acquire), 1);
}

void LivePairPath::BeginAttempt(const uint64_t seq, const int attempt) {
  if (!Current(seq)) {
    return;
  }
  if (MediaReady()) {
    Finish(seq, {});
    return;
  }
  mesh::PeerReachRequest reach = request_.reach;
  if (attempt > 1) {
    reach.exclude_direct = false; // one escalation per sequence
  }
  reach.fresh_link = std::exchange(fresh_link_next_, false);
  attempt_reused_link_ = false;
  reach_id_ = reach_.Ensure(std::move(reach),
                            [outbox = connect_outbox_, seq, attempt](mesh::PeerReachCoordinator::ReachRoe reached) {
                              outbox.Emit(connect_event::LinkReady{seq, attempt, std::move(reached)});
                            });
}

void LivePairPath::OnLinkReady(const uint64_t seq, const int attempt, mesh::PeerReachCoordinator::ReachRoe reached) {
  diag_attempts_ = std::max(diag_attempts_, attempt);
  const bool diag_room = LiveDiagBudget::Shared().Allow(request_.params.session_id, LiveDiagEvent::Reach);
  if (!reached) {
    diag_reach_failed_ = true;
    diag_reach_err_ = reached.error().GetCode();
    diag_why_ = ReachWhyWord(reached.error().message);
    if (diag_room) {
      LiveReachFailLine(request_.params.session_id, request_.params.offerer, attempt, reached.error(), DiagMs()).Emit();
    }
    Finish(seq, WrapReachFailure(reached.error()));
    return;
  }
  diag_reach_failed_ = false;
  diag_kind_ = reached->kind;
  diag_family_ = reached->kind == mesh::PeerLinkKind::Relayed ? 0 : DiagEnv().peer_pref_family;
  if (diag_room) {
    LiveReachOkLine(request_.params.session_id, request_.params.offerer, attempt, reached->kind, reached->reused_link,
                    diag_family_, DiagMs())
        .Emit();
  }
  attempt_reused_link_ = reached->reused_link;
  if (hooks_.on_link_ready) {
    hooks_.on_link_ready(reached->kind);
  }
  if (Current(seq)) {
    OpenBundle(seq, attempt);
  }
}

void LivePairPath::OpenBundle(const uint64_t seq, const int attempt) {
  if (MediaReady()) {
    Finish(seq, {});
    return;
  }
  reach_.AbandonDial(request_.params.peer_key);
  if (request_.params.offerer && hooks_.key_needed) {
    hooks_.key_needed(live_event::KeyNeeded{request_.params.peer_key});
    if (!Current(seq)) {
      return;
    }
  }
  // A prior attempt's dead leg goes; a live one stays — the peer's hello may have been admitted on the
  // transport's strand while this attempt reached its link (both roles dial at once, V049).
  transport_.DetachUnlessActive(request_.params.session_id);
  attempt_current_ = attempt;
  log().info << "ConnectAsync attempt=" << attempt << "/" << kConnectAttempts
             << " call_id=" << request_.params.session_id << " peer=" << request_.params.peer_key << " role=" << Role()
             << " timeout_ms=" << attempt_timeout_ms_ << " media_key_len=" << request_.params.media_key.size();
  // Armed before ConnectAsync: a synchronous completion must find (and cancel) it.
  ArmWatchdog(seq, attempt);
  transport_.ConnectAsync(
      request_.params, request_.callbacks,
      [outbox = connect_outbox_, seq, attempt](LiveTransportRoe connected) {
        outbox.Emit(connect_event::AttemptDone{seq, attempt, std::move(connected)});
      },
      attempt_timeout_ms_);
}

void LivePairPath::ArmWatchdog(const uint64_t seq, const int attempt) {
  // CallMediaLeg TickDeadlines may not fire while OpenChannel / dial is stuck on a nested
  // MeshRuntime::Pump (dogfood 19f845 / 612b). B42: the watchdog fails only this attempt — it
  // goes through the normal failure path, so remaining attempts still run.
  connect_outbox_.Cancel(watchdog_timer_id_);
  watchdog_timer_id_ = connect_outbox_.After(std::chrono::milliseconds(attempt_timeout_ms_ + 1000),
                                             connect_event::WatchdogDue{seq, attempt});
}

void LivePairPath::OnWatchdog(const uint64_t seq, const int attempt) {
  if (watchdog_timer_id_ == 0 || !Current(seq) || !InFlight() || attempt_current_ != attempt) {
    return;
  }
  log().warning << "ConnectAsync watchdog call_id=" << request_.params.session_id
                << " peer=" << request_.params.peer_key << " attempt=" << attempt;
  watchdog_timer_id_ = 0;
  // Detach may not deliver on_finished if Mesh IO is wedged — force attempt progress.
  transport_.Detach(request_.params.session_id);
  OnAttemptFinished(seq, attempt,
                    LiveTransportFailure::Of(LiveTransportErr::Timeout, "amp call-media connect timed out (watchdog)"));
}

void LivePairPath::OnAttemptFinished(const uint64_t seq, const int attempt, LiveTransportRoe connected) {
  if (!Current(seq)) {
    // Superseded sequence: drop its bundle (Abort / restart already settled InFlight) — unless
    // a newer sequence is connecting the same session and may adopt it.
    if (!InFlight() || transport_.ActiveParams().session_id != request_.params.session_id) {
      transport_.Detach(request_.params.session_id);
    }
    return;
  }
  // B42: a late completion of an attempt the watchdog already moved past must not re-finish.
  if (attempt != attempt_current_) {
    return;
  }
  connect_outbox_.Cancel(watchdog_timer_id_);
  if (connected || MediaReady()) {
    log().info << "Connect ok call_id=" << request_.params.session_id << " role=" << Role();
    Finish(seq, {});
    return;
  }
  log().warning << "Connect failed attempt=" << attempt << " err=" << connected.error().message;
  reach_.AbandonDial(request_.params.peer_key);
  // B39: the attempt ran on an already-"connected" link, or failed like a dead link — the next
  // reach drops it and redials fresh DialBook candidates instead of reusing the stale PeerLink.
  if (attempt_reused_link_ || connected.error().GetCode() == LiveTransportErr::StaleLink) {
    fresh_link_next_ = true;
    log().info << "next attempt needs a fresh link peer=" << request_.params.peer_key << " attempt=" << attempt;
  }
  if (attempt >= kConnectAttempts) {
    Finish(seq, connected.error());
    return;
  }
  retry_timer_id_ =
      connect_outbox_.After(std::chrono::milliseconds(kRetryDelayMs), connect_event::RetryDue{seq, attempt});
}

LiveTransportFailure LivePairPath::WrapReachFailure(const mesh::PeerReachCoordinator::Failure& child) {
  using ReachErr = mesh::PeerReachCoordinator::Err;
  LiveTransportErr code = LiveTransportErr::Generic;
  switch (child.GetCode()) {
    case ReachErr::Unavailable:
      code = LiveTransportErr::NotStarted;
      break;
    case ReachErr::BadRequest:
      code = LiveTransportErr::BadRequest;
      break;
    case ReachErr::Cancelled:
      code = LiveTransportErr::Aborted;
      break;
    case ReachErr::NoEndpoint:
    case ReachErr::DialInBackoff:
    case ReachErr::DialBusy:
    case ReachErr::Refused:
    case ReachErr::CircuitFailed:
    case ReachErr::NotConnected:
    // The peer answered in another version: not reachable for the session; the diag line says why (version_mismatch).
    case ReachErr::VersionMismatch:
      code = LiveTransportErr::Unreachable;
      break;
    case ReachErr::NoAnswer:
      code = LiveTransportErr::Timeout;
      break;
    case ReachErr::TransportFailed:
      code = LiveTransportErr::StaleLink;
      break;
    case ReachErr::Ok:
    case ReachErr::Generic:
    default:
      break;
  }
  return LiveTransportFailure::Of(code, detail::AppendFrom("call-media: peer not reached", "reach", child.message));
}

void LivePairPath::Finish(const uint64_t seq, LiveTransportRoe result) {
  if (!Current(seq) || !InFlight()) {
    return; // superseded, or already finished (duplicate completion)
  }
  inflight_.store(false, std::memory_order_release);
  CancelTimers();
  if (!result) {
    log().info << "Connect give up call_id=" << request_.params.session_id << " role=" << Role()
               << " err=" << result.error().message;
  }
  if (LiveDiagBudget::Shared().Allow(request_.params.session_id, LiveDiagEvent::Result)) {
    LiveResultFacts facts;
    facts.offerer = request_.params.offerer;
    facts.ok = static_cast<bool>(result);
    facts.attempts = diag_attempts_;
    facts.ms = DiagMs();
    facts.kind = diag_kind_;
    facts.family = diag_family_;
    if (!result) {
      facts.media_err = result.error().GetCode();
      facts.reach_failed = diag_reach_failed_;
      facts.reach_err = diag_reach_err_;
      facts.why = diag_why_;
    }
    LiveResultLine(request_.params.session_id, facts, result ? LiveConnectEnv{} : DiagEnv()).Emit();
  }
  // An event, not inline: the owner's handler may restart or stop the session.
  connect_outbox_.Emit(connect_event::Finished{seq, std::move(result)});
}

void LivePairPath::Receive(ReceiveGate& gate, LiveEngineHandle& engine,
                           const OwnerOutbox<LivePairStreamUnbound>& unbound, const pp::adp::Clock& wait_clock,
                           const std::string& session_id, const uint32_t fixed_stream, const uint8_t channel,
                           const LiveFrameInfo& info, const std::vector<uint8_t>& payload) {
  // The data plane stays on I/O, like the relay seat's frames: only atomics and the engine's thread-safe surface here.
  // Owner state it needs (the bound stream) is published into the gate.
  if (!gate.open.load(std::memory_order_acquire) || !engine.Runs() ||
      (gate.relay_carries_media && gate.relay_carries_media->load(std::memory_order_acquire))) {
    return;
  }
  // Outbound bundles know the dialed participant; inbound ones use the bound (or deferred) stream.
  const uint32_t remote_stream = fixed_stream != 0 ? fixed_stream : gate.remote_stream.load(std::memory_order_acquire);
  if (remote_stream == 0) {
    const int64_t now = wait_clock.NowMs();
    int64_t not_before = gate.rebind_not_before_ms.load(std::memory_order_acquire);
    if (now >= not_before && gate.rebind_not_before_ms.compare_exchange_strong(not_before, now + 250)) {
      unbound.Emit(LivePairStreamUnbound{session_id});
    }
    const uint32_t n = g_inbound_unbound_drops.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n == 1 || (n % 50) == 0) {
      ReceiveLog().warning << "Inbound pair frame dropped: stream not bound yet session=" << session_id
                           << " drops=" << n;
    }
    return;
  }
  MediaPacket pkt;
  pkt.stream_id = remote_stream;
  pkt.channel_id = channel;
  pkt.seq = info.seq;
  pkt.mark = info.mark;
  pkt.instance = info.instance;
  pkt.capture_ts = info.capture_ts;
  pkt.payload = payload;
  (void)engine.Deliver(pkt);
}

} // namespace pbr
