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
 * stream they publish (computed once from their id), and their V067 clock. Owned by its session's table
 * (`LiveParticipants`); the owner thread only (`kMediaSessionsOwner`). The product says who is in the session
 * (`LiveSession::Admit` / `Remove`, calls: its workflow on each roster change); live never asks the product's roster.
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
  void SetSenderState(const LiveSenderState& sender) { sender_ = sender; }
  const LiveSenderState& SenderState() const { return sender_; }
  /** Their V067 clock (stepped by the session's liveness watch on the relay path). */
  LiveParticipantClock& Clock() { return clock_; }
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
 * liveness step reports it left or its stream is dropped (`Forget`), so V067's "left" keeps its timing. Owner only.
 */
class LiveParticipants {
public:
  /** `who` is in the session (again: a departed one comes back with its clock as it was). */
  LiveParticipant& Admit(const LiveParticipantId& who, LiveRole role);
  /** `who` is out of the session: departed while its clock runs, else gone at once. */
  void Remove(const LiveParticipantId& who);
  /** `who`'s stream went: its clock starts over, and a departed one is gone. */
  void Forget(const LiveParticipantId& who);
  /** Every clock starts over (the session's media stopped); the departed are gone. */
  void ResetClocks();

  LiveParticipant* Find(const LiveParticipantId& who);
  const LiveParticipant* Find(const LiveParticipantId& who) const;
  /** The one in the session publishing on `stream_id` (null: none). */
  const LiveParticipant* FindByStream(uint32_t stream_id) const;
  /** Those in the session, by id. */
  std::vector<LiveParticipant*> InSession();
  std::vector<const LiveParticipant*> InSession() const;
  /** Those removed whose clock still runs, by id. */
  std::vector<LiveParticipant*> Departed();
  size_t CountInSession() const;

private:
  std::map<LiveParticipantId, LiveParticipant> table_;
};

} // namespace pbr
