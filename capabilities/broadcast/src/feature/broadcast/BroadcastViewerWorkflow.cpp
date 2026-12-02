#include "feature/broadcast/BroadcastViewerWorkflow.h"
#include "mesh/types/MediaChannel.h"

#include "mesh/l4/shared/MediaFrame.h"
#include "lib/broadcast/BroadcastJoinTicket.h"
#include "lib/media/VideoLevelProfile.h"
#include "lib/broadcast/BroadcastMedia.h"
#include "lib/broadcast/BroadcastRecovery.h"
#include "lib/live/LiveSession.h"
#include "domain/call_media/LiveRelayAttach.h"

#include "common/Logger.h"
#include "common/MeshAlias.h"

#include <algorithm>
#include <atomic>
#include <type_traits>
#include <utility>

namespace pbr {
namespace {

logging::Logger& ViewerLog() {
  static logging::Logger log = logging::getLogger("BroadcastViewer");
  return log;
}

constexpr int64_t kAudioDownBps = 64000;

} // namespace

Roe<BroadcastWatchTarget> BroadcastWatchTargetFromTip(const PeerAnnounceTip& tip) {
  if (!TipIsProgramKind(tip)) {
    return Error("not a program tip");
  }
  if (tip.state != PeerAnnounceState::Live) {
    return Error("program is not live");
  }
  if (tip.peer_id.empty() || tip.program_id.empty() || tip.join_handle.empty()) {
    return Error("live tip without publisher / program / join handle");
  }
  BroadcastWatchTarget target;
  target.publisher_peer_id = tip.peer_id;
  target.program_id = tip.program_id;
  target.join_handle = tip.join_handle;
  if (!tip.hop_peer_id.empty()) {
    target.hops.push_back(tip.hop_peer_id);
  }
  target.video_levels = tip.video_levels;
  for (const auto& hop : tip.l1_hop_peer_ids) {
    if (!hop.empty() && std::find(target.hops.begin(), target.hops.end(), hop) == target.hops.end()) {
      target.hops.push_back(hop);
    }
  }
  return target;
}

/** Immutable per attach; `live` gates delivery. Runs on the mesh IO thread. */
struct BroadcastViewerWorkflow::FrameSink {
  std::atomic<bool> live{false};
  ByteVector key;
  std::string context;
  uint32_t epoch = 1;
  uint32_t stream_id = 0;
  MediaEngine* engine = nullptr;
  std::atomic<uint64_t> rejected{0};

  void OnFrame(const mesh::MediaDataFrame& frame) {
    if (!live.load(std::memory_order_acquire) || frame.stream_id != stream_id) {
      return;
    }
    auto opened = mesh::OpenMediaFrame(key, context, epoch, frame);
    if (!opened) {
      rejected.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    MediaEngine::MediaPacket packet;
    packet.stream_id = stream_id;
    packet.channel_id = frame.channel_id;
    packet.seq = frame.seq;
    packet.mark = frame.mark;
    packet.instance = frame.instance;
    packet.capture_ts = frame.capture_ts;
    packet.payload = std::move(*opened);
    engine->OnInboundPacket(packet);
  }
};

const char* BroadcastViewerWorkflow::PhaseName(Phase phase) {
  switch (phase) {
    case Phase::Idle:
      return "Idle";
    case Phase::Ticket:
      return "Ticket";
    case Phase::Admission:
      return "Admission";
    case Phase::Attaching:
      return "Attaching";
    case Phase::Listening:
      return "Listening";
    case Phase::Recovering:
      return "Recovering";
    case Phase::Failed:
      return "Failed";
  }
  return "?";
}

BroadcastViewerWorkflow::BroadcastViewerWorkflow(BroadcastViewerPorts ports) : ports_(std::move(ports)) {}

BroadcastViewerWorkflow::~BroadcastViewerWorkflow() {
  NewWatch();
  Teardown();
}

void BroadcastViewerWorkflow::NewWatch() {
  ++watch_;
  current_watch_->store(watch_, std::memory_order_release);
  outbox_.Cancel(readmit_timer_);
  outbox_.Cancel(stable_timer_);
  outbox_.Cancel(give_up_timer_);
}

void BroadcastViewerWorkflow::Handle(ViewerEvent& event) {
  std::visit(
      [this](auto& e) {
        using E = std::decay_t<decltype(e)>;
        if (!Current(e.watch)) {
          return; // an older watch's result
        }
        if constexpr (std::is_same_v<E, viewer_event::Reached>) {
          if (!e.reached) {
            Fail("publisher unreachable: " + e.reached.error().message);
            return;
          }
          RequestTicket();
        } else if constexpr (std::is_same_v<E, viewer_event::Ticket>) {
          OnTicket(std::move(e.response));
        } else if constexpr (std::is_same_v<E, viewer_event::Admission>) {
          OnAdmission(e.hop, std::move(e.result));
        } else if constexpr (std::is_same_v<E, viewer_event::Attached>) {
          OnAttached(e.hop, std::move(e.attached));
        } else if constexpr (std::is_same_v<E, viewer_event::SessionEnded>) {
          OnSessionEnded(e.loss);
        } else if constexpr (std::is_same_v<E, viewer_event::ReadmitDue>) {
          if (readmit_timer_ != 0) {
            readmit_timer_ = 0;
            readmitting_ = true;
            ladder_ = std::make_unique<BroadcastViewerLadder>(MakeLadder());
            RunLadder(ladder_->Start());
          }
        } else if constexpr (std::is_same_v<E, viewer_event::ListeningStable>) {
          if (stable_timer_ != 0) {
            stable_timer_ = 0;
            backoff_step_ = 0;
          }
        } else if constexpr (std::is_same_v<E, viewer_event::NoMedia>) {
          if (give_up_timer_ != 0) {
            give_up_timer_ = 0;
            Fail("stream interrupted: no media for " +
                 std::to_string(std::chrono::duration_cast<std::chrono::seconds>(kBroadcastViewerGiveUp).count()) +
                 " s");
          }
        } else {
          static_assert(!sizeof(E), "handle every ViewerEvent");
        }
      },
      event);
}

void BroadcastViewerWorkflow::SetPhase(Phase phase, std::string hop) {
  status_.phase = phase;
  status_.hop = std::move(hop);
  ViewerLog().info << "phase=" << PhaseName(phase) << " program=" << status_.target.program_id
                   << " hop=" << status_.hop;
  if (on_status_changed_) {
    on_status_changed_();
  }
}

Roe<void> BroadcastViewerWorkflow::Watch(BroadcastWatchTarget target) {
  if (target.publisher_peer_id.empty() || target.program_id.empty() || target.join_handle.empty()) {
    return Error("watch target needs publisher, program and join handle");
  }
  if (!ports_.engine || !ports_.relay.relay || !ports_.relay.dial || !ports_.request_ticket || !outbox_.IsBound()) {
    return Error("broadcast viewing unavailable (media relay / engine not wired)");
  }
  NewWatch();
  Teardown();
  status_ = Status{};
  status_.target = std::move(target);
  status_.video_level = ChooseWatchVideoLevel(status_.target.video_levels, ports_.preferred_video_level);
  FetchTicket();
  return {};
}

void BroadcastViewerWorkflow::Stop() {
  NewWatch();
  Teardown();
  const bool was_idle = status_.phase == Phase::Idle;
  status_ = Status{};
  if (!was_idle && on_status_changed_) {
    on_status_changed_();
  }
}

void BroadcastViewerWorkflow::Fail(const std::string& error) {
  ViewerLog().warning << "watch failed program=" << status_.target.program_id << ": " << error;
  NewWatch();
  Teardown();
  status_.error = error;
  SetPhase(Phase::Failed, status_.hop);
}

void BroadcastViewerWorkflow::Teardown() {
  if (sink_) {
    sink_->live.store(false, std::memory_order_release);
  }
  mesh::IMediaRelayClient* relay = ports_.relay.relay;
  if (relay && lost_observer_ != 0) {
    relay->RemoveClientTransportLostObserver(lost_observer_);
  }
  lost_observer_ = 0;
  if (relay && attached_) {
    relay->Detach();
  }
  attached_ = false;
  if (engine_started_ && ports_.engine) {
    ports_.engine->Stop();
  }
  engine_started_ = false;
  backoff_step_ = 0;
  readmitting_ = false;
  sink_.reset();
  ladder_.reset();
  ticket_json_.clear();
  ticket_hop_.clear();
  media_key_.clear();
}

// --- ticket -----------------------------------------------------------------------------------

void BroadcastViewerWorkflow::FetchTicket() {
  SetPhase(Phase::Ticket);
  if (!ports_.reach_peer) {
    RequestTicket();
    return;
  }
  ports_.reach_peer(status_.target.publisher_peer_id,
                    [outbox = outbox_, watch = watch_](mesh::PeerReachCoordinator::ReachRoe reached) {
                      outbox.Emit(viewer_event::Reached{watch, std::move(reached)});
                    });
}

void BroadcastViewerWorkflow::RequestTicket() {
  BroadcastTicketRequest req;
  req.program_id = status_.target.program_id;
  req.join_handle = status_.target.join_handle;
  req.viewer_peer_id = ports_.local_peer_id ? ports_.local_peer_id() : std::string();
  ports_.request_ticket(status_.target.publisher_peer_id, req,
                        [outbox = outbox_, watch = watch_](Roe<BroadcastTicketResponse> response) {
                          outbox.Emit(viewer_event::Ticket{watch, std::move(response)});
                        });
}

void BroadcastViewerWorkflow::OnTicket(Roe<BroadcastTicketResponse> response) {
  if (!response) {
    Fail("ticket request failed: " + response.error().message);
    return;
  }
  if (!response->ok || !response->ticket) {
    Fail("publisher refused a ticket: " + (response->error.empty() ? std::string("no ticket") : response->error));
    return;
  }
  const BroadcastJoinTicket& ticket = *response->ticket;
  const auto& target = status_.target;
  if (ticket.program_id != target.program_id || ticket.join_handle != target.join_handle ||
      ticket.publisher_peer_id != target.publisher_peer_id) {
    Fail("ticket is for another program");
    return;
  }
  const auto publisher_key = ports_.publisher_key ? ports_.publisher_key(target.publisher_peer_id) : std::nullopt;
  if (!publisher_key) {
    Fail("publisher key unknown (no signed announce)");
    return;
  }
  const int64_t now = ports_.now_ms ? ports_.now_ms() : 0;
  const std::string viewer = ports_.local_peer_id ? ports_.local_peer_id() : std::string();
  auto key = ExtractBroadcastMediaKey(ticket, *publisher_key, now, viewer);
  if (!key) {
    Fail("ticket rejected: " + key.error().message);
    return;
  }
  auto json = EncodeBroadcastJoinTicketJson(ticket);
  if (!json) {
    Fail("ticket encode: " + json.error().message);
    return;
  }
  media_key_ = key->key_bytes;
  media_epoch_ = key->media_epoch;
  ticket_json_ = std::move(*json);
  ticket_hop_ = ticket.hop_peer_id;
  ladder_ = std::make_unique<BroadcastViewerLadder>(MakeLadder());
  RunLadder(ladder_->Start());
}

// --- admission ladder ---------------------------------------------------------------------------

BroadcastViewerLadder BroadcastViewerWorkflow::MakeLadder() const {
  std::vector<std::string> candidates = status_.target.hops;
  if (!ticket_hop_.empty()) {
    candidates.push_back(ticket_hop_);
  }
  return BroadcastViewerLadder(std::move(candidates));
}

void BroadcastViewerWorkflow::RunLadder(BroadcastViewerLadder::Step step) {
  switch (step.action) {
    case BroadcastViewerLadder::Action::Ask:
      AskAdmission(step.hop);
      return;
    case BroadcastViewerLadder::Action::Attach:
      Attach(step.hop);
      return;
    case BroadcastViewerLadder::Action::GiveUp:
      if (readmitting_) {
        ViewerLog().info << "no relay admitted this viewer (" << step.reason << "); still recovering";
        BackOffAndReadmit(); // until the give-up window (B010); the first admission fails at once
        return;
      }
      Fail("no relay admitted this viewer: " + step.reason);
      return;
  }
}

void BroadcastViewerWorkflow::AskAdmission(const std::string& hop) {
  SetPhase(Phase::Admission, hop);
  if (!ports_.request_admission) {
    RunLadder(ladder_->OnNoAdmissionService(hop));
    return;
  }
  BroadcastViewerAttachRequest request;
  request.program_id = status_.target.program_id;
  request.join_handle = status_.target.join_handle;
  request.viewer_peer_id = ports_.local_peer_id ? ports_.local_peer_id() : std::string();
  request.ticket_json = ticket_json_;
  request.redirect_budget = ladder_->RedirectBudget();
  request.path_stamp = ladder_->PathStamp();
  ports_.request_admission(hop, request,
                           [outbox = outbox_, watch = watch_, hop](Roe<BroadcastViewerAttachResult> result) {
                             outbox.Emit(viewer_event::Admission{watch, hop, std::move(result)});
                           });
}

void BroadcastViewerWorkflow::OnAdmission(const std::string& hop, Roe<BroadcastViewerAttachResult> result) {
  if (!result) {
    ViewerLog().info << "hop " << hop << " has no admission service (" << result.error().message
                     << ") — attaching directly";
    RunLadder(ladder_->OnNoAdmissionService(hop));
    return;
  }
  switch (result->action) {
    case BroadcastLadderViewerAction::Admit:
      RunLadder(ladder_->OnAdmitted(hop, result->admitted_hop_peer_id));
      return;
    case BroadcastLadderViewerAction::Redirect:
      RunLadder(ladder_->OnRedirect(hop, result->redirect_peer_ids, result->redirect_budget_remaining));
      return;
    case BroadcastLadderViewerAction::Refuse:
      RunLadder(ladder_->OnRefused(hop, result->refuse_reason));
      return;
  }
}

// --- attach + listen ----------------------------------------------------------------------------

void BroadcastViewerWorkflow::Attach(const std::string& hop) {
  mesh::IMediaRelayClient* relay = ports_.relay.relay;
  if (relay->IsAttached() || relay->IsLocalHopAttached()) {
    // One media_relay client session per mesh host today (L013); a call holds it.
    Fail("media relay client in use by a call");
    return;
  }
  SetPhase(Phase::Attaching, hop);
  const auto& target = status_.target;
  sink_ = std::make_shared<FrameSink>();
  sink_->key = media_key_;
  sink_->context = BroadcastMediaFrameContext(target.program_id, target.join_handle);
  sink_->epoch = media_epoch_;
  sink_->stream_id = BroadcastPublisherStreamId(target.publisher_peer_id);
  sink_->engine = ports_.engine;

  // A viewer subscribes: down audio and its video level, up nothing.
  int64_t down_bps = kAudioDownBps;
  if (status_.video_level != 0) {
    down_bps += ProfileForVideoLevel(static_cast<uint8_t>(status_.video_level)).target_bps;
  }
  mesh::MediaRelayAttachRequest request =
      ToMediaRelayAttachRequest(MakeLiveRelaySeatRequest(LiveRole::Subscriber, target.join_handle, 1, 0, down_bps), hop,
                                ports_.hop_multiaddr ? ports_.hop_multiaddr(hop) : std::string());
  request.quote.video_levels.clear(); // receive-only: publishes no video (B009)

  mesh::MediaRelayAttachHooks hooks;
  hooks.accept_quote = [](const mesh::MediaRelayQuote& quote) -> Roe<void> {
    if (quote.rate > 0) {
      return Error("paid relays are not supported for broadcast yet");
    }
    return {};
  };
  hooks.still_wanted = [current = current_watch_, watch = watch_]() {
    return current->load(std::memory_order_acquire) == watch;
  };
  hooks.on_frame = [sink = sink_](mesh::MediaDataFrame frame) { sink->OnFrame(frame); };

  // A Stop while AcceptAndAttach is on the wire makes this watch stale; the relay may still attach —
  // detach it then so the client session does not leak. (A call attaching in that same window would
  // be detached too; l4c stops watching before a call takes media.)
  mesh::AttachToMediaRelayAsync(ports_.relay, std::move(request), std::move(hooks),
                                [relay, outbox = outbox_, current = current_watch_, watch = watch_,
                                 hop](mesh::MediaRelayRoe<mesh::MediaRelayAttached> attached) {
                                  if (attached && current->load(std::memory_order_acquire) != watch) {
                                    relay->Detach();
                                    return;
                                  }
                                  outbox.Emit(viewer_event::Attached{watch, hop, std::move(attached)});
                                });
}

void BroadcastViewerWorkflow::OnAttached(const std::string& hop,
                                         mesh::MediaRelayRoe<mesh::MediaRelayAttached> attached) {
  if (!attached) {
    ViewerLog().info << "attach to " << hop << " failed: " << attached.error().message;
    RunLadder(ladder_->OnAttachFailed(hop, attached.error().message));
    return;
  }
  attached_ = true;
  StartListening(hop);
}

void BroadcastViewerWorkflow::StartListening(const std::string& hop) {
  mesh::IMediaRelayClient* relay = ports_.relay.relay;
  if (auto started = ports_.engine->Start(status_.target.join_handle, MediaEngine::SessionSpec::PlaybackOnly(), {});
      !started) {
    Fail("playback: " + started.error().message);
    return;
  }
  engine_started_ = true;
  relay->StartClientFrameReader();
  if (auto subscribed = relay->Subscribe(sink_->stream_id, mesh::kMediaChannelAudio); !subscribed) {
    Fail("subscribe: " + subscribed.error().message);
    return;
  }
  if (status_.video_level != 0) {
    const auto video = mesh::VideoChannel(static_cast<uint8_t>(status_.video_level));
    if (auto subscribed = relay->Subscribe(sink_->stream_id, video); !subscribed) {
      Fail("subscribe video: " + subscribed.error().message);
      return;
    }
  }
  if (lost_observer_ == 0) {
    lost_observer_ =
        relay->AddClientTransportLostObserver([outbox = outbox_, watch = watch_](mesh::MediaRelayClientLoss loss) {
          outbox.Emit(viewer_event::SessionEnded{watch, loss});
        });
  }
  sink_->live.store(true, std::memory_order_release);
  readmitting_ = false;
  outbox_.Cancel(give_up_timer_);
  if (backoff_step_ > 0) {
    // Back after a recovery: the back-off starts over once the watch listens for the window (B010).
    outbox_.Cancel(stable_timer_);
    stable_timer_ = outbox_.After(kBroadcastRecoveryStableWindow, viewer_event::ListeningStable{watch_});
  }
  SetPhase(Phase::Listening, hop);
}

// --- recovery -------------------------------------------------------------------------------------

void BroadcastViewerWorkflow::OnSessionEnded(mesh::MediaRelayClientLoss loss) {
  if (status_.phase != Phase::Listening || !attached_) {
    return;
  }
  // Our observer is removed before our own Detach, so any end here is not ours. Transport loss →
  // re-admit; replaced / detached by a call → re-admission finds the client busy and fails clearly.
  ViewerLog().info << "relay session ended ("
                   << (loss == mesh::MediaRelayClientLoss::TransportLost ? "lost"
                       : loss == mesh::MediaRelayClientLoss::Replaced    ? "replaced"
                                                                         : "detached")
                   << ") program=" << status_.target.program_id;
  Recover();
}

void BroadcastViewerWorkflow::Recover() {
  attached_ = false;
  if (sink_) {
    sink_->live.store(false, std::memory_order_release);
  }
  outbox_.Cancel(stable_timer_);
  if (give_up_timer_ == 0) {
    give_up_timer_ = outbox_.After(kBroadcastViewerGiveUp, viewer_event::NoMedia{watch_});
  }
  BackOffAndReadmit();
}

void BroadcastViewerWorkflow::BackOffAndReadmit() {
  const auto wait = BroadcastRecoveryBackoff(backoff_step_);
  backoff_step_ = std::min(backoff_step_ + 1, kBroadcastRecoveryBackoffSteps.size());
  ++status_.recoveries;
  SetPhase(Phase::Recovering, status_.hop);
  readmit_timer_ = outbox_.After(wait, viewer_event::ReadmitDue{watch_});
}

} // namespace pbr
