#pragma once

#include "feature/live/ILiveSignals.h"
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

#include "common/Module.h"

#include <cstdint>
#include <functional>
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
} // namespace live_leg_event
using LiveRelayLegEvent = std::variant<live_leg_event::LivenessDue>;

/** What a relay leg asks of the product that holds its session. */
struct LiveRelayLegPorts {
  /** Everyone the product counts in the session now, this device included (calls: the joined roster); none: unreadable. */
  std::function<std::optional<std::vector<LiveParticipant>>()> participants;
  /** This device as the product names it (none: unknown). */
  std::function<std::optional<LiveParticipant>()> self;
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
               const pp::adp::Clock& clock);
  LiveRelayLeg(const LiveRelayLeg&) = delete;
  LiveRelayLeg& operator=(const LiveRelayLeg&) = delete;

  void SetPorts(LiveRelayLegPorts ports) { ports_ = std::move(ports); }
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
  bool DropParticipant(const LiveParticipant& who);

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
  const pp::adp::Clock& clock_;
  LiveRelayLegPorts ports_;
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
