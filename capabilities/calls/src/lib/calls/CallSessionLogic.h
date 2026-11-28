#pragma once

#include "lib/calls/CallTypes.h"
#include "common/thread/ThreadTypes.h"

#include <optional>
#include <string>
#include <vector>

namespace pbr {

/**
 * Pure call-session helpers (V002 coordinator, invite expiry, state transitions).
 * No I/O — unit-tested in isolation.
 */
class CallSessionLogic {
public:
  /** Min UTF-8 lexicographic communicating identity among joined peers (V002). */
  static std::optional<std::string> SelectEpochCoordinator(const std::vector<std::string>& joined_identities);

  static bool IsInviteExpired(const PendingCallInvite& invite, int64_t now_ms);
  static bool IsInviteExpired(const CallInviteDetail& invite, int64_t now_ms);

  /** Relay age of an inbox-delivered invite (T_relay_now - T_relay_create). */
  static int64_t RelayInviteAgeMs(int64_t relay_created_at_ms, int64_t relay_server_time_ms);
  /** Receiver local clock minus relay now (Δ_relay_receiver). */
  static int64_t DeltaRelayReceiverMs(int64_t recv_local_ms, int64_t relay_server_time_ms);
  /**
   * True when an inbound invite should be ignored as stale.
   * Prefer relay age when both samples present; else wire expires_at + skew slack.
   */
  static bool ShouldDropStaleInvite(const CallInviteDetail& invite, int64_t now_ms,
                                    std::optional<int64_t> relay_created_at_ms,
                                    std::optional<int64_t> relay_server_time_ms);

  /** Mark pending invites past expires_at as expired/missed. Returns updated rows. */
  static std::vector<PendingCallInvite> ExpirePendingInvites(std::vector<PendingCallInvite> invites, int64_t now_ms);

  /**
   * After a remote accept while session is ringing → active.
   * Hostless end: Active ends when fewer than 2 joined remain (empty or sole survivor after peer leave).
   * Ringing stays ringing while at least one joined remains (caller waiting).
   */
  static CallSessionState TransitionOnRemoteJoined(CallSessionState current);
  /**
   * After a leave, `remaining_joined` still joined (the leaver not counted). 1:1: a sole survivor is
   * not left in a call with a dead peer. Group (V053): the call goes on while anyone is in it — the
   * last one waits for others alone; it ends when the last participant leaves.
   */
  static CallSessionState TransitionOnLeave(CallSessionState current, size_t remaining_joined, bool group = false);
  /** V053: group rules apply — a group's call, or one that has had more than two people offered it. */
  static bool IsGroupCall(const CallSession& session, size_t offered_participants);
  /**
   * V053: a group call's last participant leaves by itself after this long alone (2 min: long enough for
   * a dropped phone to come back, Kenneth 2026-10-30). The app asleep starts it over.
   */
  static constexpr int64_t kAloneInGroupCallMs = 2LL * 60 * 1000;
  /** Checks run with every UI refresh: a gap this long between two means the app was asleep. */
  static constexpr int64_t kAppSleptGapMs = 5'000;
  /** V053: a join request nobody in the call answered (with an invite) within this long: it is over. */
  static constexpr int64_t kJoinRequestTimeoutMs = 15000;

  static bool CanAcceptJoin(size_t current_joined_count, size_t max_joined = kCallEngineeringMaxJoined);

  /**
   * V053 / V067 8: whether a `call_ended` from `sender_identity` ends this device's part. Not when this device is in the
   * call with others and the sender is no longer in it (its device took us all as gone — cut off itself — waited
   * alone and left): the call goes on.
   */
  static bool CallEndedStands(const std::vector<CallParticipant>& participants, const std::string& sender_identity,
                              const std::string& local_identity);

  /**
   * video-voice-choice: a voice-only answer narrows the whole call only for a call started from a
   * direct thread (no origin group). Fixed at invite time on both sides — unlike the live participant
   * count, a group-thread call with one invitee or a mid-call guest cannot flip it.
   */
  static bool VoiceAnswerNarrowsCall(const CallSession& session);

  /**
   * Honor inbound `call_video_refresh` only for the active call, from a Joined
   * sender, when this device is the named publisher (empty identity = local).
   */
  static bool ShouldHonorInboundVideoRefresh(const std::string& refresh_call_id,
                                             const std::string& refresh_publisher_identity,
                                             const std::string& sender_identity, const std::string& local_identity,
                                             const std::string& active_call_id, bool sender_joined);

  /**
   * CALLS: offerer OutboundCalling with no media past invite TTL → auto-Leave.
   * Pure predicate — CSM SweepExpiredInvites owns the side effect.
   */
  static bool ShouldAutoLeaveOutboundUnanswered(bool outbound_calling, bool media_active, int64_t session_created_at_ms,
                                                int64_t now_ms, int64_t ttl_ms = kDefaultCallInviteTtlMs);

  /** Join stamp the roster carries for `identity` (the sender's clock), if any. */
  static std::optional<int64_t> RosterJoinStamp(const std::vector<CallRosterEntry>& participants,
                                                const std::string& identity);
  /** A joined entry the roster carries no stamp for: this device's receipt time (still earlier than later acceptors). */
  static int64_t LocalJoinStampFallback(const CallSession& session);
  /**
   * The stamp a join this device records gets (V050: the inviter stamps each join): `now_ms`, or one past the latest
   * join stamp it holds for the call when that is not earlier. A join is never stamped at or before one this device
   * already has, its own included, so "joined first", and so the sticky initiator (V021, SelectCallInitiator), is the
   * order the joins came in, never the tie-break between equal stamps (the lower identity).
   */
  static int64_t NextJoinStamp(int64_t now_ms, const std::vector<std::optional<int64_t>>& stamps_held);
  /** Distinct invitees other than `local_identity` (empty ids skipped). */
  static size_t CountDistinctInvitees(const std::vector<std::string>& invitees, const std::string& local_identity);
  /** Roster entries (Invited) for co-invitees the roster does not list yet (V050 full invite roster). */
  static void AppendInvitedCoInvitees(std::vector<CallRosterEntry>& participants,
                                      const std::vector<std::string>& co_invitees, const std::string& local_identity);
};

/**
 * Call-roster selectors for FanOutToJoined / FanOutToJoinedAndRinging.
 * `include_ringing_or_invited` adds Ringing + Invited (cancel/end clear path).
 */
std::vector<std::string> SelectCallFanoutIdentities(const std::vector<CallParticipant>& participants,
                                                    const std::string& skip_identity, bool include_joined,
                                                    bool include_ringing_or_invited);

/**
 * Active call touches this thread: origin_thread_id match, or Direct peer is Joined
 * (joined_participants is typically ListJoinedParticipants), or Group origin_group_id match.
 */
bool ThreadMatchesActiveCall(const Thread& thread, const CallSession& session,
                             const std::vector<CallParticipant>& joined_participants);

} // namespace pbr
