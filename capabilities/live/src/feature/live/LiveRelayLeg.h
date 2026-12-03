#pragma once

#include "feature/live/ILivePolicy.h"
#include "feature/live/ILiveSignals.h"
#include "feature/live/LivePathManager.h"
#include "feature/live/LiveEngineHandle.h"
#include "feature/live/LiveEvents.h"
#include "feature/live/LiveFrameChannel.h"
#include "feature/live/LiveRelaySeat.h"
#include "lib/live/CallMediaAdaptation.h"
#include "lib/live/LiveIds.h"
#include "lib/live/ParticipantLiveness.h"
#include "lib/live/SfuKeyRing.h"
#include "amp/L1/Clock.h"
#include "common/runtime/OwnerOutbox.h"
#include "common/runtime/OwnerSteps.h"
#include "mesh/media_plane/MediaRelayAttach.h"

#include "common/Module.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <variant>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

/** What a relay leg reports to itself (its timer, through its owner's outbox; the owner hands it back). */
namespace live_leg_event {
/** The participants' clocks step (armed as `armed`: a stop since makes it stale). */
struct LivenessDue {
  uint64_t armed = 0;
};
/** A deferred step of the leg's (it runs as the next event, never inside the flow that asked for it). */
struct Continue {
  uint64_t id = 0;
};
} // namespace live_leg_event
using LiveRelayLegEvent = std::variant<live_leg_event::LivenessDue, live_leg_event::Continue>;

/** One attach of the session to a relay seat (the session's relay, or this device's own): what its commit checks. */
struct LiveSeatAttach {
  /** The relay, its address, and the publisher stream the notice that asked for it named. */
  LiveSeatNotice target;
  /** The relay is this device's own (it hosts the session's seats). */
  bool own_relay = false;
  /** The path manager's flight generation, and the product's admission stamp, when the attach began. */
  uint64_t gen_at_start = 0;
  uint64_t stamp_at_start = 0;
  /** The session's key the attach seals with (the product's, loaded by it). */
  uint32_t epoch = 1;
  ByteVector key;
  /** Inbound frames are dropped until the attach is committed. */
  std::shared_ptr<std::atomic<bool>> frames_ready = std::make_shared<std::atomic<bool>>(false);
};

/**
 * What taking and keeping a relay seat asks of the product holding the session (owner only; it outlives the leg). The
 * leg runs the mechanism — the attach on the session's relay or this device's own, the commit's generation fence, the
 * engine's start for the seat, the reattach attempt after a lost transport — and asks here for what is the product's:
 * its key, its seat request and rates, its admission checks, the engine's hold, its words, and what the call does at
 * each step.
 */
class ILiveRelayLegHost {
public:
  virtual ~ILiveRelayLegHost() = default;
  /** The product's key for the attach (`at.epoch`, `at.key`), taken into the session's ring; error: none (fail closed). */
  virtual Roe<void> LoadKey(LiveSeatAttach& at) = 0;
  /** The product's seat request for `target` (its rates, the seat's auth). */
  virtual mesh::MediaRelayAttachRequest SeatRequest(const LiveSeatNotice& target) = 0;
  /** The address the product knows for `relay` (empty: none). */
  virtual std::string RelayAddr(const std::string& relay) = 0;
  /** This device may host the session's seats on its own relay. */
  virtual bool MayHostSeats() = 0;
  /** The uplink a seat on this device's own relay is budgeted (no quote: the product's want). */
  virtual int64_t OwnRelayUpBps() = 0;
  /** This device's publisher stream. */
  virtual uint32_t LocalStream() = 0;
  /** The relay answered an attach (`up_bps`: the quote's uplink): the product's own bookkeeping before the commit. */
  virtual void OnSeatAnswered(const LiveSeatAttach& at, int64_t up_bps) = 0;
  /** The product's admission before the engine starts on the seat; an error aborts the attach (the seat is left). */
  virtual Roe<void> Admits(const LiveSeatAttach& at) = 0;
  /** The product holds the session's media here (there is something to start the engine for). */
  virtual bool HoldsMedia() = 0;
  /** Start (or re-point) the engine for the seat, sending with `send` (the product holds the device's media seat). */
  virtual Roe<void> StartEngine(MediaPacketSendFn send) = 0;
  virtual void StopEngine(const char* why) = 0;
  /** The session is still the one the product runs. */
  virtual bool SessionActive() = 0;
  /** Re-judge adaptation (the product says whether video is allowed). */
  virtual void RefreshAdaptation() = 0;
  /** The attach for `relay` ended its claim on the device's media seat (committed, or failed). */
  virtual void ReleaseClaim(const std::string& relay) = 0;
  /** The seat is live (`fresh`: the engine started for it now, the pair leg may go). */
  virtual void OnSeatLive(const LiveSeatAttach& at, bool fresh) = 0;
  /** The reattach after a lost transport: attempt `attempt` starts; it succeeded. */
  virtual void OnReattaching(int attempt) = 0;
  virtual void OnReattached() = 0;
  /** The reattach's quick attempts are spent: it goes on at the steady pace (the product says so to the user). */
  virtual void OnReattachSlow() = 0;
  /** The session's current key, installed into the ring if a seat's keys are live (one that came while attaching). */
  virtual void InstallCurrentKey() = 0;
  /** The product's error for a failure live names by code (its words). */
  virtual Error Failure(LiveErrorCode code) = 0;
};

/** What a relay leg asks of the product that holds its session. */
struct LiveRelayLegPorts {
  /** Everyone the product counts in the session now, this device included (calls: the joined roster); none: unreadable. */
  std::function<std::optional<std::vector<LiveParticipantId>>()> participants;
  /** This device as the product names it (none: unknown). */
  std::function<std::optional<LiveParticipantId>()> self;
  /** The video channel the leg subscribes the others' streams on (the product's level; calls: the default). */
  uint16_t video_channel = 0;
};

/**
 * A session's leg on a relay seat (live-sessions S5, DESIGN § Components: `LiveRelaySeat`'s streams, `LiveSession`'s
 * participants' liveness): the mechanism around a seat the session already has —
 *
 * - **the streams it carries:** each publisher announced (a seat notice, `OnSignal`) and each participant the product
 *   counts in, subscribed on the seat while it carries the media; a publisher's first subscribe asks it for a keyframe
 *   (`LiveKeyframeWanted`, V034); a participant out of the session loses its stream (`DropParticipant`);
 * - **the participants' liveness (V067):** from the first live attach until the media stops, every `step_ms` of the
 *   product's windows, each participant's last fresh frame and the frames no key opened step the session's clocks; what
 *   the step finds comes back as `LiveEvent`s (who left, who is quiet, cut off, taken as gone, given up), which the
 *   product says in its own words.
 *
 * Which relay, the attach, its recovery and who is in the session are not its: the seat (`LiveRelaySeat`), the path
 * manager (`LivePathManager`) and the product. It holds what it is lent (the session's channel, seat, engine handle,
 * liveness clocks, the product's signals); all of it outlives the leg. Passive (LS006): its timer is a delayed event
 * through its owner's outbox, handed back (`OnLivenessDue`). Owner only (`kMediaSessionsOwner`).
 */
class LiveRelayLeg : public Module {
public:
  LiveRelayLeg(LiveSessionId session, LiveFrameChannel& channel, LiveRelaySeat& seat, LiveEngineHandle& engine,
               std::shared_ptr<SfuKeyRing> keys, ParticipantLivenessWatch& liveness, ILiveSignals& signals,
               LivePathManager& paths, const ILivePolicy& policy, const pp::adp::Clock& clock);
  LiveRelayLeg(const LiveRelayLeg&) = delete;
  LiveRelayLeg& operator=(const LiveRelayLeg&) = delete;

  void SetPorts(LiveRelayLegPorts ports) { ports_ = std::move(ports); }
  /** The product's side of taking and keeping a seat (null: none — no attach completes). */
  void SetHost(ILiveRelayLegHost* host) { host_ = host; }

  // --- The seat ---------------------------------------------------------------------------------------------------------
  /** The seat carries the session's media (owner writes; any thread may read). */
  bool Seated() const { return seated_.load(); }
  void SetSeated(bool on);
  /** A flag mirroring `Seated` that the product's other legs read on their I/O (null: none). */
  void SetSeatedFlag(std::shared_ptr<std::atomic<bool>> flag) { seated_flag_ = std::move(flag); }
  /** Seated, and the engine runs the session. */
  bool LiveOnSeat() const { return Seated() && engine_.Runs(); }
  /** The seat taken on another device's relay, while the session is a guest there (none: own relay, or no seat). */
  const std::optional<LiveSeatNotice>& RemoteSeat() const { return remote_seat_; }
  bool OnRemoteSeat() const { return remote_seat_active_; }
  /** The session's media stopped: no seat, no remote seat. */
  void ForgetSeat();
  /** Announce this device's seat on `target`'s relay (its publisher stream), while seated with a stream. */
  void AnnounceSeat(const LiveSeatNotice& target);
  /**
   * Take the seat `at` names, the product's claim and key done: on this device's own relay, or through the session's
   * relay seat; the commit (the generation fence, the engine's start, the seat live) runs when the relay answers, on
   * the owner; `done` gets its outcome.
   */
  void TakeSeat(LiveSeatAttach at, std::function<void(Roe<void>)> done);
  /** The seat's events, back from the queue: an attach's answer, a transport loss (the reattach). */
  void OnSeatEvent(LiveRelaySeatEvent& event);
  /** A seat's transport was lost (or the mesh's relay client came back without the session): reattach, if a guest. */
  void OnSeatLost();
  /** The reattach's next attempt came due (`steady`: past the quick attempts). */
  void OnReattachRetry(bool steady);
  /** The device's network moved: a guest whose reattach had stopped tries again with a fresh budget. */
  void OnNetworkMoved();
  /** A deferred step of the leg's, back from the queue. */
  void OnContinue(const live_leg_event::Continue& next) { steps_.Run(next.id); }
  /** Where its timer goes (the owner hands it back). */
  void SetOutbox(OwnerOutbox<LiveRelayLegEvent> outbox) { outbox_ = std::move(outbox); }

  // --- The streams it carries ---------------------------------------------------------------------------------------
  /**
   * Subscribe what the seat should carry — the publishers announced, then each participant's stream (this device's
   * aside) — when `seated` (the seat carries the session's media, the owner's word).
   */
  void SyncSubscriptions(bool seated);
  /**
   * A participant's signal, decoded by the product: a seat notice names a publisher's stream, noted (never this
   * device's own) and subscribed when `seated`. Others are not the leg's (the product keeps them).
   */
  void OnSignal(const LiveSignal& signal, bool seated);
  /** `who` is out of the session: its stream and its frames go, its clock is forgotten. False: it is this device. */
  bool DropParticipant(const LiveParticipantId& who);

  // --- The keys (the product mints and sends them; the ring and V068's hold are the session's) -----------------------
  /**
   * An attach takes the session's key `epoch` into the ring: a first attach seals with it at once; a later one finds it
   * held (an older or the same epoch changes nothing, so a superseded attach cannot move the ring back, nor end a
   * rotation's hold, V068).
   */
  void TakeKey(uint32_t epoch, const ByteVector& key) const;
  /**
   * The session moved to key `epoch` while a seat is live: rotations reach the ring the seat's frames use. A key
   * `minted_here` seals once each other participant is seen sealing with it (they hold it), or at the bound (V068).
   * False: no seat's keys are live (nothing to install).
   */
  bool InstallKey(uint32_t epoch, const ByteVector& key, bool minted_here);

  // --- Adaptation (V024) ----------------------------------------------------------------------------------------------
  /** The relay's quote for this device's uplink (per user), from the seat's answer: adaptation's budget. */
  void SetQuotedUpBps(int64_t up_bps) { quoted_up_bps_ = up_bps; }
  int64_t QuotedUpBps() const { return quoted_up_bps_; }
  /**
   * Judge the engine's targets now: the user's camera wish under the product's leave (`video_allowed`), the mute, the
   * quote's budget and the path's pressure (the engine's and the relay's); a pause for pressure ends only once the path
   * has been steady (CallAdaptationSteadier). Logged when the decision changes.
   */
  void RefreshAdaptation(bool camera_wanted, bool video_allowed);

  // --- The participants' liveness -----------------------------------------------------------------------------------
  /** Step the clocks from now on, every `step_ms` (a watch running stays as it is). */
  void StartLivenessWatch();
  /** The session's media stopped: no more steps, the clocks start over. */
  void StopLivenessWatch();
  /**
   * The step came due: when it is the current watch's, the clocks step (`our_media_live`: the owner's side carries the
   * session — on the seat, nothing being moved or recovered) and the next is armed, and what the step found comes
   * back, in order (none: a stale step, nothing ran). The product drops each departed participant
   * (`DropParticipant`); a `GaveUp` is the last.
   */
  std::optional<std::vector<LiveEvent>> OnLivenessDue(const live_leg_event::LivenessDue& due, bool our_media_live);
  /** Who reads "Reconnecting…" now. */
  const std::vector<std::string>& Quiet() const { return liveness_.Quiet(); }

private:
  void TakeOwnRelaySeat(LiveSeatAttach at, std::function<void(Roe<void>)> done);
  void TakeSeatThroughRelay(LiveSeatAttach at, std::function<void(Roe<void>)> done);
  void AttachThroughSeat(LiveSeatAttach at, mesh::MediaRelayAttachHooks hooks, std::function<void(Roe<void>)> done,
                         bool reattach);
  std::function<void(mesh::MediaDataFrame)> FrameSink(const LiveSeatAttach& at);
  Roe<void> CommitSeat(const LiveSeatAttach& at, int64_t up_bps);
  bool OwnsAttachFlight(const LiveSeatAttach& at) const;
  Roe<void> StartSeatMedia(const LiveSeatAttach& at);
  void MarkSeatLive(const LiveSeatAttach& at, bool fresh_start);
  void Defer(std::function<void()> step);
  // The reattach after a lost transport (a guest's: the engine stays live).
  bool MayReattach() const;
  void StartReattachAttempt();
  void Reattach(std::function<void(Roe<void>)> done);
  Roe<void> CommitReattach(const LiveSeatAttach& at, int64_t up_bps);

  void Subscribe(uint32_t stream_id);
  void AskKeyframeOnFirstSubscribe(uint32_t stream_id);
  void ScheduleLivenessStep();
  ParticipantLivenessSample LivenessSample(bool our_media_live) const;

  const LiveSessionId session_;
  LiveFrameChannel& channel_;
  LiveRelaySeat& seat_;
  LiveEngineHandle& engine_;
  const std::shared_ptr<SfuKeyRing> keys_;
  ParticipantLivenessWatch& liveness_;
  ILiveSignals& signals_;
  LivePathManager& paths_;
  const ILivePolicy& policy_;
  const pp::adp::Clock& clock_;
  LiveRelayLegPorts ports_;
  ILiveRelayLegHost* host_ = nullptr;
  OwnerSteps steps_;

  std::atomic<bool> seated_{false};
  std::shared_ptr<std::atomic<bool>> seated_flag_;
  std::optional<LiveSeatNotice> remote_seat_;
  bool remote_seat_active_ = false;
  OwnerOutbox<LiveRelayLegEvent> outbox_;

  int64_t quoted_up_bps_ = 0;
  CallAdaptationSteadier adaptation_steadier_;
  /** The last adaptation decision logged ("video=… reason=…"). */
  std::string adaptation_logged_;

  bool liveness_watching_ = false;
  /** Bumped at each stop: a step armed before it is stale. */
  uint64_t liveness_armed_ = 0;
  pp::OwnerExecutor::TimerId liveness_timer_ = 0;
};

} // namespace pbr
