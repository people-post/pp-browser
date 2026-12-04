#pragma once

#include "lib/calls/CallControlCodec.h"
#include "lib/calls/CallGuests.h"
#include "lib/calls/CallSummaryLogic.h"
#include "lib/calls/CallTypes.h"
#include "common/Error.h"
#include "common/Module.h"
#include "common/thread/IThreadCatalog.h"
#include "common/thread/ThreadRecordTypes.h"
#include "lib/calls/ICallSessionStore.h"
#include "feature/calls/CallInitiationBilling.h"
#include "lib/calls/CallMediaKeyExchange.h"
#include "feature/calls/CallSessionEvents.h"
#include "common/runtime/OwnerOutbox.h"
#include "feature/calls/LiveCallMedia.h"
#include "feature/calls/CallReads.h"
#include "feature/calls/CallHopService.h"
#include "feature/calls/ICallSessionNotes.h"

#include <chrono>
#include <deque>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * K014: after a peer's call-media `bye`, how long its call_leave (control lane: the mesh, else the
 * relay inbox) may take before the bye stands in for it.
 */
inline constexpr std::chrono::milliseconds kPeerByeLeaveGrace{5000};

/**
 * Durable session / roster / invite-leave workflow (V044).
 * The session rows' one writer (V055) + CallSessionLogic transitions: the rest of calls reads the rows,
 * and a call's group path records its hop through ICallSessionNotes. Side effects via HostPorts from
 * CallDevice — not a second chrome SM. Nested clusters speak session needs (V048).
 */
class CallSessionWorkflow : public Module, public ICallSessionNotes {
public:
  /** Delivery / roster wire + chrome activity banners. */
  struct WirePorts {
    std::function<Roe<std::string>()> local_account_identity;
    std::function<Roe<void>(const std::string& peer, CallControlType type, const std::string& detail,
                            const std::string& display, bool urgent)>
        send_direct;
    /** The same signaling to each of `peers`, best-effort, off this loop (V058 2). */
    std::function<void(const std::vector<std::string>& peers, CallControlType type, const std::string& detail,
                       const std::string& display)>
        send_to_each;
    std::function<Roe<void>(const std::string& call_id, CallControlType type, const std::string& detail,
                            const std::string& display, const std::string& skip)>
        fan_out_joined;
    std::function<Roe<void>(const std::string& call_id, CallControlType type, const std::string& detail,
                            const std::string& display, const std::string& skip)>
        fan_out_joined_and_ringing;
    /**
     * The call's history line: a summary into its thread (the starter's side writes it); `local_only`
     * keeps it on this device (the app is going down: no sends).
     */
    std::function<Roe<void>(const std::string& thread_id, const CallSummaryDetail& summary, bool local_only,
                            SummaryWrite write)>
        send_summary;
    /**
     * This device's thread for an inbound call: the group's (`group_id`), else the DM with `inviter`.
     * Invites carry no thread id — the caller's is meaningless here.
     */
    std::function<std::optional<std::string>(const std::string& inviter, const std::optional<std::string>& group_id)>
        resolve_call_thread;
    std::function<Roe<CallRosterDetail>(const std::string& call_id)> build_roster_detail;
    /** Who is in a group now; none when unknown. Unset: group membership is not checked (tools). */
    std::function<std::optional<std::set<std::string>>(const std::string& group_id)> group_members;
    /**
     * V062: where an account stands in a group (member, may bring / remove guests); none when this device holds no
     * roster for it (a guest's). Unset: guests are not checked (tools).
     */
    CallGroupStandingFn group_standing;
    /** The people of a call we answered or are in get our relay grant (CallDeliveryPorts). Unset: none. */
    std::function<void(std::vector<std::string> accounts)> grant_call_peers;

    bool IsBound() const { return static_cast<bool>(local_account_identity); }
  };

  /** The 1:1 start the session workflow schedules. */
  struct DuplexPorts {
    std::function<void(const std::string& call_id, const std::string& peer, bool offerer)> schedule_start_direct;
  };

  /** Hop-path / SFU attach outcomes observed by durable session. */

  /** Peer reach, caps, listen addrs. */
  struct ReachPorts {
    std::function<void(const std::string& identity, const std::vector<std::string>&)> register_peer_listen;
    std::function<void(const std::string& identity, const CallPeerCaps& caps, const std::vector<std::string>& listen)>
        note_caps_for_identity;
    /** The peer's caps for this call (invite / accept) — mobility feeds the call's path policy. */
    std::function<void(const std::string& call_id, const std::string& identity, const CallPeerCaps& caps)>
        note_call_peer_caps;
    /** H013: the relays we are parked on now — our CallAccept advertises them. */
    std::function<std::vector<std::string>()> parked_relays;
    /** H013: the relays the call's answerer advertised in its CallAccept (the caller tries them first). */
    std::function<void(const std::string& call_id, const std::vector<std::string>& relays)>
        note_call_peer_parked_relays;
    std::function<void(const std::string& identity)> prefetch_reach;
    /** Kick mesh circuit park (composition projects MeshConnectivity rendezvous ReserveOnBootstrapSeeds). */
    std::function<void()> ensure_circuit_ready;
    /**
     * Await circuit-ready (Accept gate): `done(ready)` once parked or at the timeout, from any thread
     * (the workflow reports it as an event). Never blocks the caller.
     */
    std::function<void(int timeout_ms, std::function<void(bool ready)> done)> park_circuit;
    std::function<void(const std::string& relay, const std::string& peer_id)> note_mesh_peer_id_for_relay;
    std::function<std::vector<std::string>()> local_listen_multiaddrs;
    /** projects/privacy T1: our listen addresses go only to peers this allows (unset = all). */
    std::function<bool(const std::string& peer)> may_learn_our_address;
    std::function<CallPeerCaps()> local_peer_caps;
    std::function<std::string()> local_mesh_peer_id;
  };

  struct HostPorts {
    WirePorts wire;
    DuplexPorts duplex;
    ReachPorts reach;

    bool IsBound() const { return wire.IsBound(); }
  };

  CallSessionWorkflow(const IThreadCatalog& threads, ICallSessionStore& sessions, const CallReads& reads,
                      CallHopService& hops, CallMediaKeyExchange& key_exchange, CallInitiationBilling& billing,
                      LiveCalls& live_calls, LiveCallMedia& call_media);
  ~CallSessionWorkflow() override;

  void SetHostPorts(HostPorts ports);
  /** Where the workflow reports its follow-ups (its parent binds it). */
  void SetOutbox(OwnerOutbox<WorkflowEvent> outbox) { outbox_ = std::move(outbox); }
  /** Where it tells the device what changed (V057 2; its parent binds it). */
  void SetReports(OwnerOutbox<WorkflowReport> reports) { reports_ = std::move(reports); }
  /** A follow-up it reported, back from the calls owner's queue. */
  void Handle(WorkflowEvent& event);
  /**
   * Drop the follow-ups still to come (device teardown): roster fan-outs already reported — they must not
   * run against a store / delivery being torn down.
   */
  void DropFollowUps();
  /**
   * K014: `peer` ended the call on its device (its call-media `bye`). Its call_leave on the control
   * lane ends the call here as usual; if none came within the grace, the bye stands in for it
   * (ParticipantGone — a remote end, never a failure).
   */
  void NotePeerEndedCall(const std::string& call_id, const std::string& peer);
  /**
   * V067: nothing came from `identity` for the gone window (the group path's participant watch): taken as gone, as
   * their call_leave would (ParticipantGone: the key rotates without them, the roster says so, alone waits). A
   * participant already out, or a call already over, changes nothing.
   */
  void NoteParticipantLost(const std::string& call_id, const std::string& identity);
  /** Test seam: the wait for call_leave after a peer's bye (production kPeerByeLeaveGrace). */
  void SetPeerByeLeaveGraceForTest(std::chrono::milliseconds grace) { peer_bye_leave_grace_ = grace; }
  /**
   * Calls owner: start `call_id`'s alone-in-a-group-call wait at `since_ms` (util::MonotonicNowMs), as a peer leaving
   * would.
   */
  void SetAloneSinceForTest(const std::string& call_id, int64_t since_ms) { alone_since_ms_[call_id] = since_ms; }
  /** Calls owner: how soon a decision put off by an unreadable roster is tried again (1 s). */
  void SetUnreadRosterRetryForTest(int64_t ms) { unread_roster_retry_ms_ = ms; }
  static constexpr size_t kMissedGroupRingsRemembered = 64;
  /** Test seam: how many missed group rings are remembered (never above kMissedGroupRingsRemembered). */
  size_t MissedGroupRingsRememberedForTest() const { return missed_group_rings_reported_.size(); }
  /** Test seam: the number of the last peer bye noted (NotePeerEndedCall). */
  uint64_t LastPeerByeForTest() const { return last_peer_bye_; }
  /**
   * Test seam: `bye`'s grace for `peer` ends now, through the workflow's own event queue (epoch check included),
   * so a test need not wait out a real-time grace.
   */
  void EndPeerByeGraceForTest(const std::string& call_id, const std::string& peer, uint64_t bye);

  Roe<CallSession> StartCall(const std::string& origin_thread_id, bool video_allowed,
                             const std::vector<std::string>& invitee_identities);
  Roe<void> InviteParticipant(const std::string& call_id, const std::string& invitee_identity);
  /**
   * V062 3: take the guest `identity` out of the group's call `call_id` (this device's account is the group's owner or
   * an admin): `call_remove` to everyone else in it, then their leave here (the key rotates without them).
   */
  Roe<void> RemoveFromCall(const std::string& call_id, const std::string& identity);
  /**
   * V053: join group call `call_id` this device dropped out of (declined, missed, left): ask everyone
   * it was offered to; one in the call answers with an invite, accepted without ringing. Unanswered
   * within kJoinRequestTimeoutMs: the call is over.
   */
  Roe<CallSession> JoinCall(const std::string& call_id);
  /**
   * V067 8: this device was cut off from group call `call_id` long enough that the others took it as gone (and moved
   * the key on): ask to join again as JoinCall does, staying in the call meanwhile ("Reconnecting…"). The invite that
   * answers ends this device's part here (nothing sent: the others already took it as gone) and is accepted without
   * ringing. Unanswered: nothing changes here — the call's group path decides (CallParticipantLiveness).
   */
  Roe<void> RejoinCall(const std::string& call_id);
  /**
   * Accept a pending invite: checks → CallAccept + Joined + media arm. The circuit park is asked for,
   * not waited on. A failed accept leaves the call ringing.
   */
  Roe<void> AcceptInvite(const std::string& call_id, InitiationChargeDecision charge_decision);
  Roe<void> DeclineInvite(const std::string& call_id);
  Roe<void> LeaveCall(const std::string& call_id, LiveCallEndReason reason = LiveCallEndReason::LocalLeave);
  Roe<void> LeaveCallIfActiveExcept(const std::string& keep_call_id);
  /** Every end of a call on this device funnels here; `reason` is what ended it (LiveCall). */
  Roe<void> EndCallLocal(CallSession& session, const std::optional<int64_t>& duration_ms, LiveCallEndReason reason);
  Roe<void> MaybeRotateMediaKey(const std::string& call_id, const std::string& leaver_identity);
  /** The key rotation among `remaining` (joined, this device included): only their coordinator rotates and sends it. */
  Roe<void> RotateMediaKeyAmong(const std::string& call_id, const std::vector<std::string>& remaining);
  /** A group call `identity` left (or declined) while its people could not be read: decided on a later sweep. */
  void DecideLaterUnread(const std::string& call_id, const std::string& identity, bool decline);
  /** The decisions DecideLaterUnread put off: made once readable, or from the live call after a few failed reads. */
  void ResolveUnreadRosters(const std::string& local_identity, int64_t mono_ms);
  /**
   * The call's media key moved (ours rotated — `origin` Minted —, or a peer's taken in): epochs only move forward — a
   * newer one is recorded on the session — and the call's media installs it (the current one again too).
   */
  void AdoptMediaEpoch(const std::string& call_id, uint32_t epoch, const std::string& key_id,
                       CallMediaKeyOrigin origin = CallMediaKeyOrigin::Taken);
  /** This device's mic / camera in `call_id` changed: its participant row, then the roster to the others. */
  struct LocalMedia {
    std::optional<bool> audio_muted;
    std::optional<bool> video_enabled;
    std::optional<bool> on_hold;
    std::optional<bool> video_paused;
  };
  Roe<void> PublishLocalMedia(const std::string& call_id, const std::string& local_identity, LocalMedia media);

  // ICallSessionNotes (the call's group path)
  void NoteCallHop(const std::string& call_id, const std::string& hop_peer_id) override;
  void NotePlannedHop(const std::string& call_id, const CallPlannedHop& hop) override;
  void NoteParticipantLeft(const std::string& call_id, const std::string& identity) override;

  void SweepExpiredInvites();
  void AbandonOrphanedCallsAfterRestart();

  void SetPendingAcceptChargeDecision(InitiationChargeDecision decision);
  /** Set before AcceptClicked — consumed (and reset to false) by AcceptInvite. */
  void SetPendingAcceptVoiceOnly(bool voice_only);

  /** Peer remembered for Lifecycle KickAnswerer after Accept (peek; cleared on Leave). */
  void ClearPendingAnswererKick();
  bool PeekPendingAnswererKick(const std::string& call_id, std::string* peer_out) const;

  /** The newest invite still to answer, after sweeping the expired ones. */
  Roe<std::optional<PendingCallInvite>> TopPendingInvite();
  /** V053: when this device leaves the group call it waits alone in, util::MonotonicNowMs (0: not waiting). */
  int64_t AloneUntilMs(const std::string& call_id) const;
  /** This device is Joined in the call (not left it). */
  bool StillInCall(const std::string& call_id) const;
  /** Tells the device once per call that a group call rang here unanswered and undeclined (it counts as unread). */
  void ReportMissedGroupRing(const CallSession& session);

  /**
   * A call invite. Returns the call to answer at once: the inviter and this device called each
   * other at the same moment and the inviter's call won (CrossedCall), so ours gave way.
   */
  Roe<std::optional<std::string>> HandleInboundInvite(const std::string& detail_json,
                                                      const std::string& sender_identity, const ThreadMessage& message,
                                                      std::optional<int64_t> relay_created_at_ms,
                                                      std::optional<int64_t> relay_server_time_ms,
                                                      const std::string& local_identity);
  Roe<void> HandleInboundAccept(const std::string& detail_json, const std::string& sender_identity,
                                const std::string& local_identity);
  /**
   * B30: the answerer's call-media hello reached us before its CallAccept (late relay). For a 1:1
   * call we started whose remote is still invited, treat it as the accept (idempotent with the
   * real one, which may still arrive). No-op otherwise.
   */
  Roe<void> ApplyImplicitAccept(const std::string& call_id, const std::string& identity, const std::string& peer_id,
                                const std::string& local_identity);
  Roe<void> HandleInboundDecline(const std::string& detail_json, const std::string& sender_identity);
  Roe<void> HandleInboundLeave(const std::string& detail_json, const std::string& sender_identity,
                               const std::string& local_identity);
  /** `sender_identity`: the lane's verified sender — joined, and in a call we are in, it gets our relay grant. */
  Roe<void> HandleInboundRoster(const std::string& detail_json, const std::string& sender_identity);
  Roe<void> HandleInboundSfuAttach(const std::string& detail_json, const std::string& sender_identity);
  Roe<void> HandleInboundSfuAttachFailed(const std::string& detail_json, const std::string& sender_identity);
  Roe<void> HandleInboundHopRefuse(const std::string& detail_json);
  Roe<void> HandleInboundVideoRefresh(const std::string& detail_json, const std::string& sender_identity);
  /** `sender_identity`: who ended it — a sender no longer in the call does not end it for those still in (V067 8). */
  Roe<void> HandleInboundEnded(const std::string& detail_json, const std::string& sender_identity,
                               const std::string& local_identity);
  /** M021 d5: another of our devices took (or declined) this call — stop it ringing here, no history. */
  Roe<void> StopRingingAnsweredElsewhere(const std::string& call_id, const std::string& local_identity);
  /** V053: someone the call was offered to asks to join — invite them if this device is in it. */
  Roe<void> HandleInboundJoinRequest(const std::string& detail_json, const std::string& sender_identity,
                                     const std::string& local_identity);
  /** V062 3: someone in the call takes a guest out of it — checked against the group's roster (CallGuests.h). */
  Roe<void> HandleInboundRemove(const std::string& detail_json, const std::string& sender_identity,
                                const std::string& local_identity);
  /**
   * V053 / V058 3: `identity` is no longer in the group (`nullopt`: the group ended — nobody is), so no longer in
   * its call: taken as gone (the key rotates without them); this device, if it is the one, leaves.
   */
  void OnGroupMembersGone(const std::string& group_id, const std::optional<std::string>& identity);

private:
  /** A participant row written (the workflow is the rows' one writer, V055), and the call's media told who is in. */
  Roe<void> WriteParticipant(const CallParticipant& row);
  /** Who is joined in `call_id`, by the rows, with each other's sender state (none: unreadable, or this device
   * unknown). */
  std::optional<CallMediaPeople> PeopleJoined(const std::string& call_id) const;
  /**
   * LS007: the call's live session admits and removes its participants and hears their sender state (V060) as the rows
   * say (no media yet: nothing).
   */
  void TellMediaWhoIsIn(const std::string& call_id);
  bool IsGroupCall(const CallSession& session) const;
  /** Every participant the call was offered to but this device (any state), one by one. */
  void SendToEveryoneOffered(const std::string& call_id, CallControlType type, const std::string& detail_json,
                             const std::string& display, const std::string& local_identity);
  /** The call is over: those last known in it are marked left (it is no longer joinable). */
  void MarkEveryoneLeft(const std::string& call_id, const std::string& local_identity);
  /** Join requests nobody answered (the call ended); a group call left alone for 5 min. `mono_ms`: MonotonicNowMs. */
  void SweepJoinsAndAloneCalls(const std::string& local_identity, int64_t mono_ms);
  /** Ask everyone `call_id` was offered to for a way in (V053); the earliest joiner still in answers. */
  Roe<void> SendJoinRequest(const std::string& call_id, const std::string& local_identity);
  /** V067 8: whether `invite` answers this device's ask back into a call it is still in. */
  bool AnswersRejoin(const CallInviteDetail& invite, const std::string& sender_identity) const;
  /** V067 8: this device's part of `call_id` ends here so the answering invite takes it back in (nothing is sent). */
  void EndOurPartToRejoin(const std::string& call_id, const std::string& local_identity);
  /** The ask back into `call_id` is off (this device left it, or its part ended another way). */
  void DropRejoin(const std::string& call_id);
  /** V062: this device checks guests in `session`: a group's call, with a standing port bound. */
  bool ChecksGuests(const CallSession& session) const;
  /** V062: `account`'s standing in the call's group; none: no roster here (or guests not checked). */
  std::optional<CallGroupStanding> StandingIn(const CallSession& session, const std::string& account) const;
  /** V062 2: whether this device may add `invitee` to `session`, and as a guest or not. */
  CallAddVerdict DecideAdd(const CallSession& session, const std::string& local_identity,
                           const std::string& invitee) const;
  /** V062 2: drop the entries of a received roster for `session` that this device does not take (refused guests). */
  void DropRefusedGuests(const CallSession& session, std::vector<CallRosterEntry>& entries,
                         const std::string& local_identity) const;
  /** G016: a roster this device holds that lacks `identity`; a roster it does not hold (nullopt) is not "out". */
  bool KnownOutOfGroup(const std::string& group_id, const std::string& identity) const;
  /** `identity` is no longer in the call (left, or out of its group). */
  Roe<void> ParticipantGone(const std::string& call_id, const std::string& identity, const std::string& local_identity);
  /** V053: a group call's invite that arrived too late to ring: recorded as missed, still joinable. */
  void RecordMissedGroupCall(const CallInviteDetail& invite, const std::string& sender_identity,
                             const std::string& local_identity, int64_t created_at);

  /**
   * `co_invitees`: everyone StartCall is inviting now. Their rows are written only after each
   * invite is on the wire (V045), so the roster snapshot lists them as Invited explicitly — every
   * invitee sees the whole invite list (V050), not the part sent before it.
   */
  Roe<void> InviteParticipant(const std::string& call_id, const std::string& invitee_identity,
                              const std::vector<std::string>& co_invitees, bool reply_to_join = false);
  /** Remote accepted (CallAccept, or implicitly by its media hello): join, key, media kickoff. */
  Roe<void> ApplyRemoteAccept(const CallAcceptDetail& accept, const std::string& identity,
                              const std::string& local_identity, bool implicit);
  /** The accept once the call is marked Accepting: the invite, the charge, the row, CallAccept, media. */
  Roe<void> CommitAccept(const std::string& call_id, InitiationChargeDecision charge_decision, bool voice_only_accept,
                         const std::string& local_identity);
  // --- StartCall steps ---
  /** Invitees given, no ring pending, a direct / group thread, payable: the origin thread. */
  Roe<Thread> CheckCanStartCall(const std::string& origin_thread_id, const std::vector<std::string>& invitee_identities,
                                const std::string& local_identity);
  /** A new call id + first media key, the session and our Joined row (on disk only). */
  Roe<CallSession> CreatePlacedSession(const Thread& thread, bool video_allowed, const std::string& local_identity);
  /** History, planned hop, invite everyone; then end the current call and admit the new one (Deciding). */
  Roe<void> PlaceCall(CallSession& session, const std::vector<std::string>& invitee_identities,
                      const std::string& local_identity);
  /** "Call started" in the origin thread's history. */
  /** The starter's summary of a call that just ended (no-op on an invitee's side). */
  void SendSummary(const CallSession& session, LiveCallEndReason reason, SummaryWrite write = SummaryWrite::Final);
  /** Invite every invitee (control thread warmed first), then prefetch their reach. */
  Roe<void> InviteAll(const std::string& call_id, const std::vector<std::string>& invitee_identities,
                      const std::string& local_identity);
  // --- InviteParticipant steps ---
  /** Not ended, room to join, and a hop for a third participant (V021). */
  Roe<void> CheckCanInvite(const CallSession& session);
  /** projects/privacy T1: whether `peer` may get our listen addresses in call signalling. */
  bool MayLearnOurAddress(const std::string& peer) const {
    return !host_.reach.may_learn_our_address || host_.reach.may_learn_our_address(peer);
  }
  /** The CallInvite for `invitee_identity`: roster + co-invitees, wrapped media key, listen addrs, caps, offer. */
  Roe<CallInviteDetail> BuildInvite(const CallSession& session, const std::string& local_identity,
                                    const std::string& invitee_identity, const std::vector<std::string>& co_invitees,
                                    int64_t expires_at);
  /** The invite is on the wire: the invitee Ringing, its pending row, the offer booked, the LiveCall's peer. */
  Roe<void> RecordInviteSent(const CallSession& session, const CallInviteDetail& invite);
  // --- HandleInboundInvite steps ---
  /**
   * This device's own unanswered 1:1 call to `peer`, when `peer` just invited us to another one:
   * both called each other at once. For a group's invite: our call of that group nobody has joined
   * yet (V053: one call per group). Both sides keep the call with the lower id (the same choice on
   * each side, no message needed): the loser's side answers the winner and drops its own.
   */
  std::optional<CallSession> CrossedCall(const CallInviteDetail& invite, const std::string& peer,
                                         const std::string& local_identity) const;
  /**
   * The invite crossed a call of ours that `peer` already answered (for a group's invite: our call of that group
   * someone joined, V053): both called at once, `peer`'s call lost (ours has the lower id) and gave way to ours, and
   * its invite reached us late (a relay). Within kCrossedInviteAfterMs of our call's start: past it, an invite from
   * the same peer is a call of its own.
   */
  std::optional<CallSession> CrossedAnsweredCall(const CallInviteDetail& invite, const std::string& peer,
                                                 const std::string& local_identity) const;
  static constexpr int64_t kCrossedInviteAfterMs = 10'000;
  /** Our call won: their invite never rings, and a redelivery of it is ignored (Ended here). */
  void SwallowCrossedInvite(const CallInviteDetail& invite, const std::string& inviter);
  /** Already joined / ended here, an offer below our floor (declined), or a stale replay. */
  bool ShouldIgnoreInvite(const CallInviteDetail& invite, const std::string& sender_identity,
                          const std::string& local_identity, std::optional<int64_t> relay_created_at_ms,
                          std::optional<int64_t> relay_server_time_ms);
  /** The pending invite and the Ringing session (re-armed TTL); probes the planned hop. */
  Roe<CallSession> StoreRingingInvite(const CallInviteDetail& invite, const std::string& inviter,
                                      const ThreadMessage& message, const std::string& local_identity);
  /** The invite's roster, the inviter Joined, self Ringing. */
  void SeedInviteRoster(const CallInviteDetail& invite, const std::string& inviter, const CallSession& session,
                        const std::string& local_identity);
  /** The inviter's listen addrs, mesh PeerId, caps; prefetch its reach. */
  void NoteInviterReach(const CallInviteDetail& invite, const std::string& inviter);
  // --- ApplyRemoteAccept steps ---
  /** The accepter's mesh PeerId, and (a real accept) its caps. */
  void NoteAccepterReach(const CallAcceptDetail& accept, const std::string& identity, bool implicit);
  /** The accepter Joined, the session moved on (and narrowed for a voice answer); the stored session. */
  Roe<std::optional<CallSession>> CommitRemoteJoin(const CallAcceptDetail& accept, const std::string& identity,
                                                   bool implicit);
  /** Send the key, note the hop report, pick the path (1:1 schedules the offerer's start); roster after. */
  void StartMediaAfterRemoteAccept(const CallAcceptDetail& accept, const std::string& identity,
                                   const std::string& local_identity, bool implicit);
  // --- CommitAccept steps ---
  /** The pending invite this device may accept (not expired). */
  Roe<PendingCallInvite> LoadAcceptableInvite(const std::string& call_id, const std::string& local_identity);
  /** The stored session, or one built from the invite. */
  CallSession SessionRowForAccept(const PendingCallInvite& pending);
  /** Room to join, and the call not ended meanwhile. */
  Roe<void> CheckAcceptJoinable(const std::string& call_id);
  /** Build and send our CallAccept to `inviter` (listen addrs, caps, hop report, pricing). */
  Roe<CallAcceptDetail> SendCallAccept(const std::string& call_id, const std::string& local_identity,
                                       const std::string& inviter, bool narrow_to_voice, int64_t offer_minor,
                                       InitiationChargeDecision charge_decision);
  /** Joined in the store and on the LiveCall. */
  Roe<void> CommitLocalJoin(CallSession& row, const std::string& local_identity);
  /** Our relay grant to everyone joined in `call_id` but us (we answered or joined it; MR005). */
  void GrantJoinedPeers(const std::string& call_id, const std::string& local_identity);
  /** Our relay grant to `accounts` (MR005), when a host is bound to give it. */
  void GrantCallPeers(std::vector<std::string> accounts);
  /** Another accept / a leave moved on while our CallAccept was on the wire: leave this one. */
  bool AcceptSuperseded(const std::string& call_id);
  /** The call's `CallMedia` picks the path; a 1:1 call schedules the answerer's start. */
  void ArmMediaAfterAccept(CallSession& row, const std::string& inviter, const CallAcceptDetail& accept);
  void PostRosterAfterAccept(const std::string& call_id, const std::string& inviter, const std::string& local_identity);
  void SendRosterAfterAccept(const workflow_event::RosterAfterAccept& after);
  void SendRosterAfterRemoteAccept(const workflow_event::RosterAfterRemoteAccept& after);
  const IThreadCatalog& threads_;
  ICallSessionStore& sessions_;
  /** The calls' durable reads (the stack's): what this device is in, what it may join. */
  const CallReads& reads_;
  /** The device's hop side (planning, ranking): the group hop at a placed call, an accept's report. */
  CallHopService& hops_;
  /** The call's media keys between the peers (owned by CallDevice). */
  CallMediaKeyExchange& key_exchange_;
  /** P001 initiation pricing on invite / accept (owned by CallDevice). */
  CallInitiationBilling& billing_;
  /** The calls live on this device (owned by CallDevice); driven where the store rows change. */
  LiveCalls& live_calls_;
  LiveCallMedia& call_media_;
  HostPorts host_;
  OwnerOutbox<WorkflowEvent> outbox_;
  OwnerOutbox<WorkflowReport> reports_;
  /** Names the follow-ups reported so far; `DropFollowUps` bumps it and the older ones are dropped. */
  uint64_t followup_epoch_ = 0;
  /** K014: how long a peer's call-media bye waits for its call_leave before standing in for it. */
  std::chrono::milliseconds peer_bye_leave_grace_ = kPeerByeLeaveGrace;
  /**
   * K014: byes still waiting for their peer's call_leave, by call and peer → the bye's number. The
   * peer's leave or rejoin settles one: the grace then never ends the peer's next join.
   */
  std::unordered_map<std::string, uint64_t> pending_peer_byes_;
  uint64_t last_peer_bye_ = 0;
  void EndForPeerBye(const workflow_event::PeerByeGraceOver& over);
  /** The peer's join that a pending bye was about is over (it left, or joined again). */
  void SettlePeerBye(const std::string& call_id, const std::string& peer);
  InitiationChargeDecision pending_accept_charge_ = InitiationChargeDecision::Waive;
  bool pending_accept_charge_set_ = false;
  bool pending_accept_voice_only_ = false;
  std::string pending_answerer_kick_call_id_;
  std::string pending_answerer_kick_peer_;
  /** V053: calls this device asked to join → until when it waits for the invite (util::MonotonicNowMs). */
  std::unordered_map<std::string, int64_t> join_requested_until_ms_;
  /** V053: join requests re-sent to anyone in the call (no answer from the earliest joiner). */
  std::unordered_set<std::string> join_any_retry_sent_;
  /** V067 8: of those, the calls this device is still in and asks back into (RejoinCall). */
  std::unordered_set<std::string> rejoining_in_place_;
  /**
   * Group calls already reported as missed rings: a repeated end or a replayed invite counts once. Only the most
   * recent kMissedGroupRingsRemembered are kept (oldest forgotten first): a duplicate comes within moments.
   */
  std::unordered_set<std::string> missed_group_rings_reported_;
  std::deque<std::string> missed_group_rings_order_;
  /** V053: group calls this device is alone in → since when. */
  std::unordered_map<std::string, int64_t> alone_since_ms_;
  /**
   * A group call someone left or declined while its people could not be read: the decision still to make (who is
   * left: the alone wait, the media key; for a decline, whether anyone is left to call). Tried again on the sweep.
   */
  struct UnreadRosterDecision {
    std::vector<std::string> leavers;
    bool left = false;
    bool decline = false;
    int failed_reads = 1;
    int64_t next_try_ms = 0;
  };
  std::unordered_map<std::string, UnreadRosterDecision> unread_roster_;
  /** The alone check's failed reads of a call's people, in a row. */
  std::unordered_map<std::string, int> alone_unread_reads_;
  int64_t unread_roster_retry_ms_ = 1'000;
  /** The last sweep: a long gap means the app slept, and the alone waits start over. */
  int64_t last_alone_sweep_ms_ = 0;
  /** #381: an epoch this device rotated to, resent to the members a few times (no ack on the wire). */
  struct MediaKeyResend {
    uint32_t epoch = 0;
    int64_t rotated_at_ms = 0;
    size_t sent = 0;
  };
  std::unordered_map<std::string, MediaKeyResend> media_key_resends_;
  void ResendRotatedMediaKeys(const std::string& local_identity, int64_t mono_ms);
  /** V053: the group's members at the last check, per group call this device is in or rung for. */
};

} // namespace pbr
