#pragma once

#include "lib/live/LiveIds.h"
#include "lib/live/LiveRole.h"
#include "lib/live/ParticipantLiveness.h"
#include "feature/live/LiveSessionView.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * One remote participant of a live session (live-sessions LS007, DESIGN § Components: Participant): who they are, the
 * stream they publish (computed once from their id), the sender state the product's wire reports, and their V067 clock.
 * Held in its session's table (`LiveParticipants`), which only the session writes; everyone else reads it const. The
 * owner thread only (`kMediaSessionsOwner`).
 */
class LiveParticipant {
public:
  LiveParticipant(LiveParticipantId id, LiveRole role);
  LiveParticipant(const LiveParticipant&) = delete;
  LiveParticipant& operator=(const LiveParticipant&) = delete;

  const LiveParticipantId& Id() const { return id_; }
  LiveRole Role() const { return role_; }
  /** The stream they publish on (`PublisherStreamIdForIdentity(id)`, computed once). */
  uint32_t StreamId() const { return stream_id_; }
  /** In the session (admitted and not removed); else departed, kept while its clock still has a leave to report. */
  bool InSession() const { return in_session_; }
  /** Their sender state, as the product's wire says it (calls: the roster's row for them). */
  const LiveSenderState& SenderState() const { return sender_; }
  /** Their V067 clock (stepped by the session's liveness watch). */
  const LiveParticipantClock& Clock() const { return clock_; }

private:
  friend class LiveParticipants;

  const LiveParticipantId id_;
  LiveRole role_;
  const uint32_t stream_id_;
  bool in_session_ = true;
  LiveSenderState sender_;
  LiveParticipantClock clock_;
};

/**
 * A session's participants (LS007): one `LiveParticipant` per remote participant the product admitted, by id (the order
 * every walk takes, the rows' order). A participant the product removed while its clock runs stays, departed, until the
 * liveness step reports it left or its stream is dropped (`Forget`), so V067's "left" keeps its timing. A value held by
 * its session, the one writer (its mutators are the session's; its paths read it const and send it commands through
 * `ILiveParticipantsOwner`). Owner only.
 */
class LiveParticipants {
public:
  // --- Writes (the session's) ---------------------------------------------------------------------------------------
  /** `who` is in the session (again: a departed one comes back with its clock as it was). */
  const LiveParticipant& Admit(const LiveParticipantId& who, LiveRole role);
  /** `who` is out of the session: departed while its clock runs, else gone at once. */
  void Remove(const LiveParticipantId& who);
  void SetSenderState(const LiveParticipantId& who, const LiveSenderState& sender);
  /** `who`'s stream went: its clock starts over, and a departed one is gone. */
  void Forget(const LiveParticipantId& who);
  /** Every clock starts over (the session's media stopped); the departed are gone. */
  void ResetClocks();
  /** A liveness step's result: each clock it changed is written, each participant it reports left is forgotten. */
  void ApplyLivenessStep(const ParticipantLivenessStep& step);

  // --- Reads -------------------------------------------------------------------------------------------------------
  const LiveParticipant* Find(const LiveParticipantId& who) const;
  /** The one in the session publishing on `stream_id` (null: none). */
  const LiveParticipant* FindByStream(uint32_t stream_id) const;
  /** Those in the session, by id. */
  std::vector<const LiveParticipant*> InSession() const;
  /** Those removed whose clock still runs, by id. */
  std::vector<const LiveParticipant*> Departed() const;
  size_t CountInSession() const;

private:
  std::map<LiveParticipantId, LiveParticipant> table_;
};

/**
 * What a session's path may do with its participants (LS002 rule 1: the session is their one writer): read them, and
 * tell the session what it found — the liveness step, a stream dropped, the clocks reset. The session implements it.
 */
class ILiveParticipantsOwner {
public:
  virtual ~ILiveParticipantsOwner() = default;
  virtual const LiveParticipants& Participants() const = 0;
  /** The liveness watch stepped: the session writes the clocks back and forgets who left. */
  virtual void OnLivenessStepped(const ParticipantLivenessStep& step) = 0;
  /** `who`'s stream was dropped (they are out, or going): their clock starts over. */
  virtual void OnStreamDropped(const LiveParticipantId& who) = 0;
  /** The session's media stopped: every clock starts over. */
  virtual void OnClocksReset() = 0;
};

} // namespace pbr
