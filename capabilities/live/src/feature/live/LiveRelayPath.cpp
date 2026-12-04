#include "feature/live/LiveRelayPath.h"

#include "common/live/MediaRelayStream.h"

#include <algorithm>
#include <chrono>
#include <string>
#include <type_traits>
#include <utility>
#include "common/PbrCompat.h"

namespace pbr {

LiveRelayPath::LiveRelayPath(LiveSessionId session, LiveFrameChannel& channel, LiveRelaySeat& seat,
                             LiveEngineHandle& engine, std::shared_ptr<LiveKeyRing> keys,
                             ILiveParticipantsOwner& participants, ParticipantLivenessWatch& liveness,
                             ILiveSignals& signals, const ILivePolicy& policy, const pp::adp::Clock& clock)
    : session_(std::move(session)),
      channel_(channel),
      seat_(seat),
      engine_(engine),
      keys_(std::move(keys)),
      people_(participants),
      participants_(participants.Participants()),
      liveness_(liveness),
      signals_(signals),
      policy_(policy),
      clock_(clock) {
  redirectLogger("LiveRelayPath");
}

// --- The streams it carries -------------------------------------------------------------------------------------------

void LiveRelayPath::SyncSubscriptions(const bool seated) {
  if (!seat_.HasRelay() || !seated || !engine_.Runs()) {
    return;
  }
  // The streams announced (they cover a roster still filling in), then each participant's; subscribed after (the
  // relay's I/O takes the relay's own lock).
  std::vector<uint32_t> to_subscribe = channel_.RemoteStreams();
  int subscribed = 0;
  const auto self = ports_.self ? ports_.self() : std::nullopt;
  for (const LiveParticipant* participant : participants_.InSession()) {
    if (self && participant->Id() == *self) {
      continue; // never this device, should the product count it in
    }
    const uint32_t stream = participant->StreamId();
    channel_.AddRemoteStream(stream);
    to_subscribe.push_back(stream);
    ++subscribed;
    log().info << "subscribe participant=" << participant->Id() << " stream=" << stream << " session=" << session_;
  }
  const size_t announced = channel_.RemoteStreamCount();
  for (const uint32_t stream : to_subscribe) {
    Subscribe(stream);
  }
  log().info << "subscriptions synced session=" << session_ << " participants=" << subscribed
             << " announced=" << announced;
}

void LiveRelayPath::OnSignal(const LiveSignal& signal, const bool seated) {
  const auto* notice = std::get_if<LiveSeatNotice>(&signal);
  if (!notice || notice->stream_id == 0) {
    return;
  }
  const uint32_t local_stream = channel_.LocalStreamId();
  if (local_stream != 0 && notice->stream_id == local_stream) {
    return; // our own announce
  }
  channel_.AddRemoteStream(notice->stream_id);
  if (seated && engine_.Runs()) {
    log().info << "subscribe announced stream=" << notice->stream_id << " session=" << session_;
    Subscribe(notice->stream_id);
  }
}

void LiveRelayPath::Subscribe(const uint32_t stream_id) {
  if (!seat_.HasRelay() || stream_id == 0) {
    return;
  }
  const uint32_t local_stream = channel_.LocalStreamId();
  if (local_stream != 0 && stream_id == local_stream) {
    return;
  }
  seat_.Subscribe(stream_id, ports_.video_channel);
  AskKeyframeOnFirstSubscribe(stream_id);
}

void LiveRelayPath::AskKeyframeOnFirstSubscribe(const uint32_t stream_id) {
  if (stream_id == 0 || !channel_.FirstVideoRefresh(stream_id) || !engine_.Runs()) {
    return;
  }
  if (const LiveParticipant* publisher = participants_.FindByStream(stream_id)) {
    signals_.Send(session_, {publisher->Id()}, LiveKeyframeWanted{stream_id}); // V034: its publisher sends a keyframe
  }
}

bool LiveRelayPath::DropParticipant(const LiveParticipantId& who) {
  const LiveParticipant* participant = participants_.Find(who);
  // A participant the session never admitted (a product's word about someone it never counted in) has a stream too.
  const uint32_t stream = participant ? participant->StreamId() : PublisherStreamIdForIdentity(who);
  if (stream == channel_.LocalStreamId()) {
    return false; // never our own publisher
  }
  // The relay keeps forwarding what it has for the stream (a leaver sends nothing more): what comes is dropped here.
  channel_.DropRemoteStream(stream);
  engine_.ReleaseRemoteStream(stream);
  people_.OnStreamDropped(who);
  log().info << "stream dropped participant=" << who << " stream=" << stream << " session=" << session_;
  return true;
}

// --- The keys ---------------------------------------------------------------------------------------------------------

void LiveRelayPath::TakeKey(const uint32_t epoch, const ByteVector& key) const {
  keys_->Install(epoch, key, clock_.NowMs());
}

bool LiveRelayPath::InstallKey(const uint32_t epoch, const ByteVector& key, const bool minted_here) {
  if (!channel_.HasLiveKeys()) {
    return false;
  }
  std::vector<uint32_t> hold_for;
  const auto self = ports_.self ? ports_.self() : std::nullopt;
  if (minted_here && self) {
    for (const LiveParticipant* participant : participants_.InSession()) {
      if (participant->Id() != *self) {
        hold_for.push_back(participant->StreamId());
      }
    }
  }
  channel_.InstallKey(epoch, key, hold_for);
  log().info << "media key now epoch=" << epoch << " waiting_for=" << hold_for.size() << " session=" << session_;
  return true;
}

// --- Adaptation -------------------------------------------------------------------------------------------------------

void LiveRelayPath::RefreshAdaptation(const bool camera_wanted, const bool video_allowed) {
  LiveAdaptationInput in;
  in.camera_user_wants = camera_wanted && video_allowed;
  in.muted = engine_.IsMuted();
  in.per_user_up_bps = quoted_up_bps_;
  in.allow_video_hi = false;
  double pressure = engine_.PathPressure();
  if (mesh::IMediaRelayClient* relay = seat_.Relay()) {
    pressure = std::max(pressure, relay->PathPressure());
  }
  in.path_pressure = pressure;
  engine_.NoteUplinkBudget(quoted_up_bps_);
  const LiveAdaptationDecision decision = adaptation_steadier_.Step(LiveAdaptation::Evaluate(in), clock_.NowMs());
  // Logged when it changes, with what it was judged on: a session whose video stopped says why (#888).
  const std::string logged =
      std::string("video=") + (decision.video_fits ? "on" : "off") + " reason=" + decision.reason;
  if (logged != adaptation_logged_) {
    adaptation_logged_ = logged;
    log().info << "adaptation " << logged << " camera=" << camera_wanted << " video_allowed=" << video_allowed
               << " muted=" << in.muted << " pressure=" << pressure << " up_bps=" << in.per_user_up_bps
               << " session=" << session_;
  }
  engine_.ApplyTargets(LiveAdaptation::ToMediaTargets(decision));
}

// --- The participants' liveness ---------------------------------------------------------------------------------------

void LiveRelayPath::StartLivenessWatch() {
  if (liveness_watching_) {
    return;
  }
  liveness_watching_ = true;
  ScheduleLivenessStep();
}

void LiveRelayPath::StopLivenessWatch() {
  liveness_watching_ = false;
  ++liveness_armed_;
  outbox_.Cancel(liveness_timer_);
  liveness_timer_ = 0;
  liveness_.Reset();
  people_.OnClocksReset();
}

void LiveRelayPath::ScheduleLivenessStep() {
  liveness_timer_ = outbox_.After(std::chrono::milliseconds(liveness_.Windows().step_ms),
                                  live_relay_path_event::LivenessDue{liveness_armed_});
}

ParticipantLivenessSample LiveRelayPath::LivenessSample(const bool our_media_live) const {
  ParticipantLivenessSample sample;
  sample.now_ms = clock_.NowMs();
  // This device unknown, or the product cannot vouch for its people now: the clocks pause, nobody is taken as left
  // and nobody stays quiet (the participants are still in the sample: their quiet ends).
  const auto self = ports_.self ? ports_.self() : std::nullopt;
  sample.peers_known = self.has_value() && (!ports_.people_known || ports_.people_known());
  for (const LiveParticipant* participant : participants_.InSession()) {
    if (!self || participant->Id() != *self) {
      sample.peers.push_back(
          {participant->Id(), channel_.LastFreshFrameMs(participant->StreamId()), participant->Clock()});
    }
  }
  for (const LiveParticipant* participant : participants_.Departed()) {
    sample.departed.push_back({participant->Id(), 0, participant->Clock()});
  }
  if (!sample.peers_known) {
    return sample;
  }
  sample.our_media_live = our_media_live;
  sample.last_unopened_ms = channel_.LastUnopenedFrameMs();
  return sample;
}

bool LiveRelayPath::OnLivenessDue(const live_relay_path_event::LivenessDue& due, const bool our_media_live) {
  if (!liveness_watching_ || due.armed != liveness_armed_) {
    return false;
  }
  liveness_timer_ = 0;
  const ParticipantLivenessSample sample = LivenessSample(our_media_live);
  const ParticipantLivenessStep step = liveness_.Step(sample);
  people_.OnLivenessStepped(step); // the session writes the clocks back and forgets who left
  ScheduleLivenessStep();
  const int64_t gone_s = liveness_.Windows().gone_ms / 1000;
  for (const std::string& who : step.left) {
    events_.Emit(live_event::Left{who, LiveLeftWhy::Departed}); // out some other way: their stream goes
  }
  if (step.away_too_long) {
    // Asleep (or frozen) longer than the others wait: they took us as gone and moved the key on without us.
    log().warning << "this device sent nothing for " << gone_s
                  << " s (asleep): the others took it as gone — giving up session=" << session_;
    events_.Emit(live_event::GaveUp{LiveErrorCode::AwayTooLong});
    return true;
  }
  if (step.cut_off_changed) {
    if (step.cut_off) {
      log().warning << "the session went quiet for this device (everyone at once, or frames no key opens) session="
                    << session_;
    } else {
      log().info << "the session is heard again session=" << session_;
    }
    events_.Emit(live_event::CutOff{step.cut_off, sample.our_media_live});
  }
  if (step.rejoin) {
    log().warning << "cut off long enough that the others took this device as gone session=" << session_;
    events_.Emit(live_event::TakenAsGone{});
  }
  if (step.disconnected) {
    log().warning << "shut out of the session and not let back in — giving up session=" << session_;
    events_.Emit(live_event::GaveUp{LiveErrorCode::ShutOut});
    return true;
  }
  if (step.quiet_changed) {
    std::string who;
    for (const std::string& identity : step.quiet) {
      who += (who.empty() ? "" : ",") + identity;
    }
    log().info << "participants reconnecting=[" << who << "] session=" << session_;
    events_.Emit(live_event::Quiet{step.quiet});
  }
  for (const std::string& who : step.gone) {
    log().warning << "nothing from " << who << " for " << gone_s << " s: taking them as gone session=" << session_;
    events_.Emit(live_event::Left{who, LiveLeftWhy::Gone});
  }
  return true;
}

} // namespace pbr
