#include "feature/calls/CallSessionWorkflow.h"

#include "feature/live/LiveConnectDiag.h"
#include "lib/calls/CallSessionQueries.h"
#include "lib/calls/CallSummaryLogic.h"
#include "lib/calls/CallListenAddrsLogic.h"
#include "lib/live/LivePlannerSelectLogic.h"
#include "lib/calls/CallSessionLogic.h"
#include "lib/calls/PeerCapsLogic.h"
#include "core/crypto/CryptoUtil.h"
#include "common/runtime/AppRuntime.h"
#include "core/types/Localized.h"
#include "common/Utilities.h"
#include "common/PbrCompat.h"

#include <algorithm>
#include <iterator>
#include <type_traits>
#include <variant>

namespace pbr {
namespace {

/**
 * A decision about a group call whose people could not be read (a leave, a decline, the alone check) is tried again
 * unread_roster_retry_ms_ later (1 s), at most kUnreadRosterMaxReads reads in all; then it is made from the live call's own peers
 * (DEV/PLAN-call-ui-never-detached.md, B199).
 */
constexpr int kUnreadRosterMaxReads = 5;

/**
 * Whether a call is a group's without reading its people: a group's call, or a live call with more than one peer
 * (read before anyone is removed from it). A 1:1 call needs no count to end: its one peer gone is the end.
 */
bool GroupCallWithoutRoster(const CallSession& session, const size_t live_peers) {
  return (session.origin_group_id && !session.origin_group_id->empty()) || live_peers > 1;
}

size_t LivePeerCount(const LiveCalls& live, const std::string& call_id) {
  const LiveCall* call = live.Find(call_id);
  return call ? call->Peers().size() : 0;
}

/** A pending peer bye's key (K014): the call and the peer who said it. */
std::string PeerByeKey(const std::string& call_id, const std::string& peer) {
  return call_id + '\n' + peer;
}

} // namespace

CallSessionWorkflow::CallSessionWorkflow(const IThreadCatalog& threads, ICallSessionStore& sessions,
                                         const CallReads& reads, CallHopService& hops,
                                         CallMediaKeyExchange& key_exchange, CallInitiationBilling& billing,
                                         LiveCalls& live_calls, LiveCallMedia& call_media)
    : threads_(threads),
      sessions_(sessions),
      reads_(reads),
      hops_(hops),
      key_exchange_(key_exchange),
      billing_(billing),
      live_calls_(live_calls),
      call_media_(call_media) {
  redirectLogger("CallSessionWorkflow");
  call_media_.SetParticipantsSource([this](const std::string& call_id) { return PeopleJoined(call_id); });
}

CallSessionWorkflow::~CallSessionWorkflow() {
  call_media_.SetParticipantsSource({});
}

Roe<void> CallSessionWorkflow::WriteParticipant(const CallParticipant& row) {
  auto written = sessions_.UpsertParticipant(row);
  TellMediaWhoIsIn(row.call_id);
  return written;
}

std::optional<CallMediaPeople> CallSessionWorkflow::PeopleJoined(const std::string& call_id) const {
  auto local = reads_.LocalIdentity();
  auto rows = call_queries::JoinedParticipants(sessions_, call_id);
  if (!local || !rows) {
    return std::nullopt;
  }
  CallMediaPeople people;
  people.self = *local;
  for (const CallParticipant& row : *rows) {
    if (row.identity != *local) {
      people.others.push_back({row.identity, LiveSenderState{row.media.audio_muted, row.media.video_enabled,
                                                             row.media.on_hold, row.media.video_paused}});
    }
  }
  return people;
}

void CallSessionWorkflow::TellMediaWhoIsIn(const std::string& call_id) {
  CallMedia* call = call_media_.Find(call_id);
  if (!call) {
    return; // told when its media is made (LiveCallMedia's participants source)
  }
  if (auto people = PeopleJoined(call_id)) {
    call->SetParticipants(*people); // LS007: the call's live session admits, removes and hears their sender state
  }
}

void CallSessionWorkflow::DropFollowUps() {
  ++followup_epoch_;
  pending_peer_byes_.clear();
}

void CallSessionWorkflow::SetHostPorts(HostPorts ports) {
  host_ = std::move(ports);
}

void CallSessionWorkflow::ClearPendingAnswererKick() {
  pending_answerer_kick_call_id_.clear();
  pending_answerer_kick_peer_.clear();
}

bool CallSessionWorkflow::PeekPendingAnswererKick(const std::string& call_id, std::string* peer_out) const {
  if (pending_answerer_kick_call_id_ != call_id || pending_answerer_kick_peer_.empty()) {
    return false;
  }
  if (peer_out) {
    *peer_out = pending_answerer_kick_peer_;
  }
  return true;
}

Roe<std::optional<PendingCallInvite>> CallSessionWorkflow::TopPendingInvite() {
  if (!host_.IsBound()) {
    return Error("Call session workflow host ports not bound");
  }
  // As the StartCall gate does: expire before reading "top".
  SweepExpiredInvites();
  return reads_.TopPendingInvite();
}

Roe<void> CallSessionWorkflow::LeaveCallIfActiveExcept(const std::string& keep_call_id) {
  // One active call: leave every session this device is joined in but `keep_call_id` (normally at
  // most one) — whichever order the store lists them in.
  auto local = host_.wire.local_account_identity();
  if (!local) {
    return local.error();
  }
  auto active = sessions_.ListActiveSessions();
  if (!active) {
    return active.error();
  }
  for (const CallSession& session : *active) {
    if (session.call_id == keep_call_id) {
      continue;
    }
    auto self = sessions_.FindParticipant(session.call_id, *local);
    if (!self || !self->has_value() || (*self)->state != CallParticipantState::Joined) {
      continue;
    }
    if (auto left = LeaveCall(session.call_id, LiveCallEndReason::Superseded); !left) {
      log().warning << "LeaveCallIfActiveExcept failed for " << session.call_id << ": " << left.error().message;
      return left.error();
    }
  }
  return {};
}

Roe<CallSession> CallSessionWorkflow::StartCall(const std::string& origin_thread_id, const bool video_allowed,
                                                const std::vector<std::string>& invitee_identities) {
  auto local = host_.wire.local_account_identity();
  if (!local) {
    return local.error();
  }
  // V053: the call button on a group whose call goes on joins it — not a second call.
  if (auto joinable = reads_.JoinableCallInThread(origin_thread_id)) {
    return JoinCall(joinable->call_id);
  }
  auto thread = CheckCanStartCall(origin_thread_id, invitee_identities, *local);
  if (!thread) {
    return thread.error();
  }
  auto session = CreatePlacedSession(*thread, video_allowed, *local);
  if (!session) {
    return session.error();
  }
  // From here the new call exists on disk: a step that fails ends it, so nothing is left ringing.
  if (auto placed = PlaceCall(*session, invitee_identities, *local); !placed) {
    log().warning << "StartCall failed call_id=" << session->call_id << " err=" << placed.error().message;
    (void)LeaveCall(session->call_id, LiveCallEndReason::StartFailed);
    return placed.error();
  }
  reports_.Emit(workflow_report::Changed{});
  return session;
}

Roe<void> CallSessionWorkflow::PlaceCall(CallSession& session, const std::vector<std::string>& invitee_identities,
                                         const std::string& local_identity) {
  // V050: plan the group hop from everyone invited (not attached until the third join).
  if (CallSessionLogic::CountDistinctInvitees(invitee_identities, local_identity) >= 2) {
    if (auto planned = hops_.Planning().Plan(invitee_identities, local_identity)) {
      session.planned_hop = std::move(planned);
      if (auto saved = sessions_.UpsertSession(session); !saved) {
        return saved.error();
      }
    }
  }
  // Offerer: kick circuit readiness early so StartBridge near-leg is warm by Accept.
  if (host_.reach.ensure_circuit_ready) {
    host_.reach.ensure_circuit_ready();
  }
  // The invites go out first: a start that cannot reach its invitees leaves the current call alone.
  // (An accept is handled on this owner thread, after this returns — never before the admission.)
  if (auto invited = InviteAll(session.call_id, invitee_identities, local_identity); !invited) {
    return invited.error();
  }
  // One active call: placing a call ends the one this device is in (as accepting another does).
  if (auto cleared = LeaveCallIfActiveExcept(session.call_id); !cleared) {
    return cleared.error();
  }
  std::vector<std::string> peers;
  for (const std::string& invitee : invitee_identities) {
    if (invitee != local_identity) {
      peers.push_back(invitee);
    }
  }
  live_calls_.AdmitPlaced(session.call_id, peers);
  live_calls_.NoteOutboundStarted(session.call_id); // Deciding: no path planner armed yet
  return {};
}

Roe<Thread> CallSessionWorkflow::CheckCanStartCall(const std::string& origin_thread_id,
                                                   const std::vector<std::string>& invitee_identities,
                                                   const std::string& local_identity) {
  if (invitee_identities.empty()) {
    return Error("At least one invitee required");
  }
  auto pending = TopPendingInvite();
  if (!pending) {
    return pending.error();
  }
  if (pending->has_value()) {
    return Error("Decline the incoming call first");
  }
  auto thread = threads_.GetThread(origin_thread_id);
  if (!thread || !*thread) {
    return Error("Origin thread not found");
  }
  if ((*thread)->kind != ThreadKind::Direct && (*thread)->kind != ThreadKind::Group) {
    return Error("Calls require a direct or group thread");
  }
  // A group call needs us in the group: one that was dissolved (G016) or that we left has no members to call. A
  // roster this device does not hold yet says nothing and does not refuse.
  if ((*thread)->kind == ThreadKind::Group && (*thread)->group_id &&
      KnownOutOfGroup(*(*thread)->group_id, local_identity)) {
    return Error("You are no longer in this group");
  }
  // P001: block outbound dial when initiation offer > 0 and payment rails unavailable.
  if (auto payable = billing_.CheckCanPlace(invitee_identities, local_identity); !payable) {
    return payable.error();
  }
  return **thread;
}

Roe<CallSession> CallSessionWorkflow::CreatePlacedSession(const Thread& thread, const bool video_allowed,
                                                          const std::string& local_identity) {
  const std::string call_id = GenerateCallId();
  auto media_key = key_exchange_.Mint(call_id, 1);
  if (!media_key) {
    return media_key.error();
  }
  const int64_t now = util::NowUnixMs();
  CallSession session;
  session.call_id = call_id;
  session.origin_thread_id = thread.id;
  session.initiator_identity = local_identity;
  if (thread.kind == ThreadKind::Group && thread.group_id) {
    session.origin_group_id = *thread.group_id;
  }
  session.media_mode = video_allowed ? CallMediaMode::Video : CallMediaMode::Voice;
  session.video_allowed = video_allowed;
  session.state = CallSessionState::Ringing;
  session.created_at = now;
  session.media_epoch = media_key->epoch;
  session.media_key_id = media_key->key_id;
  if (auto saved = sessions_.UpsertSession(session); !saved) {
    return saved.error();
  }
  CallParticipant self;
  self.call_id = call_id;
  self.identity = local_identity;
  self.state = CallParticipantState::Joined;
  self.media.video_enabled = false;
  self.joined_at = now;
  if (auto saved = WriteParticipant(self); !saved) {
    return saved.error();
  }
  return session;
}

Roe<void> CallSessionWorkflow::InviteAll(const std::string& call_id, const std::vector<std::string>& invitee_identities,
                                         const std::string& local_identity) {
  // Best-effort (V058 2): whoever can be invited rings; the start fails only when nobody could be.
  std::optional<Error> first_failure;
  size_t invited_count = 0;
  for (const std::string& invitee : invitee_identities) {
    if (invitee.empty() || invitee == local_identity) {
      continue;
    }
    if (auto invited = InviteParticipant(call_id, invitee, invitee_identities); !invited) {
      log().warning << "invite not sent call_id=" << call_id << " peer=" << invitee
                    << " err=" << invited.error().message;
      if (!first_failure) {
        first_failure = invited.error();
      }
      continue;
    }
    ++invited_count;
  }
  if (invited_count == 0 && first_failure) {
    return *first_failure;
  }
  if (host_.reach.prefetch_reach) {
    for (const std::string& invitee : invitee_identities) {
      if (!invitee.empty()) {
        host_.reach.prefetch_reach(invitee);
      }
    }
  }
  return {};
}

Roe<void> CallSessionWorkflow::InviteParticipant(const std::string& call_id, const std::string& invitee_identity) {
  return InviteParticipant(call_id, invitee_identity, {});
}

Roe<void> CallSessionWorkflow::InviteParticipant(const std::string& call_id, const std::string& invitee_identity,
                                                 const std::vector<std::string>& co_invitees,
                                                 const bool reply_to_join) {
  auto local = host_.wire.local_account_identity();
  if (!local) {
    return local.error();
  }
  auto session = sessions_.LoadSession(call_id);
  if (!session || !session->has_value()) {
    return Error("Call session not found");
  }
  if (auto invitable = CheckCanInvite(**session); !invitable) {
    return invitable.error();
  }
  // V062 2: in a group's call, someone outside its roster comes as a guest — brought by a member allowed to.
  const CallAddVerdict add = DecideAdd(**session, *local, invitee_identity);
  if (add == CallAddVerdict::Refused) {
    const auto self = StandingIn(**session, *local);
    log().info << "CallInvite refused (guest rule) call_id=" << call_id << " peer=" << invitee_identity;
    return Error(self && self->member ? "In this group only the owner and admins can bring guests into its call"
                                      : "Guests can't add people to this call");
  }
  const int64_t expires_at = util::NowUnixMs() + kDefaultCallInviteTtlMs;
  auto invite = BuildInvite(**session, *local, invitee_identity, co_invitees, expires_at);
  if (!invite) {
    return invite.error();
  }
  if (add == CallAddVerdict::Guest) {
    invite->guest = true;
    invite->brought_by = *local;
  }
  auto detail = CallControlCodec::EncodeInvite(*invite);
  if (!detail) {
    return detail.error();
  }
  const std::string display =
      (*session)->media_mode == CallMediaMode::Video ? "Incoming video call" : "Incoming voice call";
  // Wire first — do not leave Ringing/pending debris if send fails.
  // A reply to a join request is answered silently by the joiner: no push, or iOS shows an orphan call.
  if (auto sent =
          host_.wire.send_direct(invitee_identity, CallControlType::CallInvite, *detail, display, !reply_to_join);
      !sent) {
    return sent;
  }
  if (auto recorded = RecordInviteSent(**session, *invite); !recorded) {
    return recorded.error();
  }
  log().info << "CallInvite sent call_id=" << call_id << " peer=" << invitee_identity
             << " media_key_embedded=" << (invite->media_key_b64.empty() ? 0 : 1)
             << " listen_addrs=" << invite->listen_multiaddrs.size();
  return {};
}

Roe<void> CallSessionWorkflow::CheckCanInvite(const CallSession& session) {
  if (session.state == CallSessionState::Ended) {
    return Error("Call has ended");
  }
  auto joined = sessions_.CountJoined(session.call_id);
  if (!joined) {
    return joined.error();
  }
  if (!CallSessionLogic::CanAcceptJoin(*joined)) {
    return Error("Call is full");
  }
  // N≥3 requires media_relay soft-migrate (V021). Refuse mid-call guest invites when no hop
  // exists — otherwise Mac/Linux stay on 1:1 P2P while the invitee hangs on Connecting….
  const CallMedia* call_media = call_media_.Find(session.call_id);
  const bool already_on_sfu = (call_media && call_media->IsOnHop()) || (session.sfu_hint && !session.sfu_hint->empty());
  if (*joined >= 2 && !already_on_sfu && !hops_.Ranking().HasCandidates()) {
    return Error(
        "Adding a guest needs call hosting help (enable Help host calls on a computer that's helping the network)");
  }
  return {};
}

Roe<CallInviteDetail> CallSessionWorkflow::BuildInvite(const CallSession& session, const std::string& local_identity,
                                                       const std::string& invitee_identity,
                                                       const std::vector<std::string>& co_invitees,
                                                       const int64_t expires_at) {
  const std::string& call_id = session.call_id;
  CallInviteDetail invite;
  invite.call_id = call_id;
  invite.inviter_identity = local_identity;
  invite.invitee_identity = invitee_identity;
  invite.media_mode = session.media_mode;
  invite.video_allowed = session.video_allowed;
  invite.origin_group_id = session.origin_group_id;
  invite.sfu_hint = session.sfu_hint;
  invite.planned_hop = session.planned_hop;
  invite.expires_at = expires_at;
  if (host_.wire.build_roster_detail) {
    if (auto roster = host_.wire.build_roster_detail(call_id); roster) {
      invite.participants = std::move(roster->participants);
    }
  }
  CallSessionLogic::AppendInvitedCoInvitees(invite.participants, co_invitees, local_identity);
  if (host_.reach.prefetch_reach) {
    host_.reach.prefetch_reach(invitee_identity);
  }
  // Embed epoch key in invite — separate CallMediaKey inbox rows are often ingested without
  // call-control side effects (BenignDuplicate / classifier), so Accept never sees the key.
  invite.media_epoch = session.media_epoch;
  invite.media_key_id = session.media_key_id;
  if (auto key = key_exchange_.Current(call_id); key) {
    // The key itself: the invite's lane copy is sealed for one device of the invitee's (M024).
    invite.media_key_b64 = Base64Encode(key->key);
  }
  if (host_.reach.local_listen_multiaddrs && MayLearnOurAddress(invitee_identity)) {
    FillCallListenFields(host_.reach.local_listen_multiaddrs(), invite.libp2p_peer_id, invite.listen_multiaddrs);
  }
  // Explicit mesh PeerId wins over /p2p/ suffix derived from listen MAs.
  if (host_.reach.local_mesh_peer_id) {
    if (const std::string pid = host_.reach.local_mesh_peer_id(); !pid.empty()) {
      invite.libp2p_peer_id = pid;
    }
  }
  if (host_.reach.local_peer_caps) {
    invite.caps = host_.reach.local_peer_caps();
    invite.caps.present = true;
  }
  if (auto offered = billing_.FillInviteOffer(invitee_identity, invite); !offered) {
    return offered.error();
  }
  return invite;
}

Roe<void> CallSessionWorkflow::RecordInviteSent(const CallSession& session, const CallInviteDetail& invite) {
  CallParticipant participant;
  participant.call_id = session.call_id;
  participant.identity = invite.invitee_identity;
  participant.state = CallParticipantState::Ringing;
  participant.brought_by = invite.guest ? invite.brought_by : std::string();
  if (auto saved = WriteParticipant(participant); !saved) {
    return saved.error();
  }
  PendingCallInvite pending;
  pending.call_id = session.call_id;
  pending.inviter_identity = invite.inviter_identity;
  pending.invitee_identity = invite.invitee_identity;
  pending.media_mode = session.media_mode;
  pending.video_allowed = session.video_allowed;
  pending.origin_thread_id = session.origin_thread_id;
  pending.origin_group_id = session.origin_group_id;
  pending.sfu_hint = session.sfu_hint;
  pending.expires_at = invite.expires_at;
  pending.created_at = util::NowUnixMs();
  pending.status = "pending";
  if (auto saved = sessions_.UpsertPendingInvite(pending); !saved) {
    return saved.error();
  }
  billing_.NoteInviteSent(invite.invitee_identity, invite);
  live_calls_.AddPeer(session.call_id, invite.invitee_identity);
  return {};
}

void CallSessionWorkflow::SetPendingAcceptChargeDecision(const InitiationChargeDecision decision) {
  pending_accept_charge_ = decision;
  pending_accept_charge_set_ = true;
}

void CallSessionWorkflow::SetPendingAcceptVoiceOnly(const bool voice_only) {
  pending_accept_voice_only_ = voice_only;
}

Roe<void> CallSessionWorkflow::AcceptInvite(const std::string& call_id, InitiationChargeDecision charge_decision) {
  if (pending_accept_charge_set_) {
    charge_decision = pending_accept_charge_;
    pending_accept_charge_set_ = false;
    pending_accept_charge_ = InitiationChargeDecision::Waive;
  }
  const bool voice_only_accept = pending_accept_voice_only_;
  pending_accept_voice_only_ = false;
  log().info << "AcceptInvite start call_id=" << call_id
             << " charge=" << InitiationChargeDecisionToWire(charge_decision);
  auto local = host_.wire.local_account_identity();
  if (!local) {
    log().warning << "AcceptInvite end call_id=" << call_id << " err=" << local.error().message;
    return local.error();
  }
  SweepExpiredInvites();
  if (auto cleared = LeaveCallIfActiveExcept(call_id); !cleared) {
    log().warning << "AcceptInvite end call_id=" << call_id << " err=" << cleared.error().message;
    return cleared.error();
  }
  live_calls_.MarkAccepting(call_id);
  // Park on the seeds so the caller's circuit can reach us — but CallAccept does not wait for it.
  // It used to (≤ 12 s): a seed silently gone held every answer for the whole park. The caller only
  // tries a circuit after our accept reaches it, and its StartBridge waits at the relay for us to
  // register (within its 14 s envelope), so a park that lands a moment later still serves it.
  if (host_.reach.park_circuit) {
    host_.reach.park_circuit(12000, [call_id](bool ready) { // may answer after this workflow is gone
      logging::getLogger("CallSessionWorkflow").info << "AcceptInvite circuit park call_id=" << call_id
                                                     << " ready=" << (ready ? 1 : 0);
    });
  }
  Roe<void> accepted = CommitAccept(call_id, charge_decision, voice_only_accept, *local);
  if (!accepted) {
    live_calls_.MarkAcceptFailed(call_id); // an accept that does not go through leaves the call ringing
  }
  return accepted;
}

Roe<void> CallSessionWorkflow::CommitAccept(const std::string& call_id, InitiationChargeDecision charge_decision,
                                            bool voice_only_accept, const std::string& local_identity) {
  // LeaveCallIfActiveExcept only sees Joined sessions; an Ended prior call can leave the engine
  // running. Stop it before this call's media — never the call we are accepting.
  call_media_.StopMediaExcept(call_id);
  auto pending = LoadAcceptableInvite(call_id, local_identity);
  if (!pending) {
    log().warning << "AcceptInvite end call_id=" << call_id << " err=" << pending.error().message;
    return pending.error();
  }
  const std::string inviter = pending->inviter_identity;
  const int64_t offer_minor = billing_.OfferFrom(inviter);
  if (auto payable = CallInitiationBilling::CheckCanAccept(charge_decision, offer_minor); !payable) {
    log().warning << "AcceptInvite end call_id=" << call_id << " err=payment_unavailable take_all";
    return payable.error();
  }
  CallSession row = SessionRowForAccept(*pending);
  // video-voice-choice: callee answered a video invite as voice-only — narrow this session and
  // echo it on the wire so the caller (1:1) narrows too. Never widens (video_allowed already
  // false is a no-op).
  const bool narrow_to_voice = voice_only_accept && row.video_allowed;
  if (narrow_to_voice) {
    row.video_allowed = false;
  }
  if (auto joinable = CheckAcceptJoinable(call_id); !joinable) {
    log().warning << "AcceptInvite end call_id=" << call_id << " err=" << joinable.error().message;
    return joinable.error();
  }
  // CallAccept on the wire before Joined / chrome / planner arm — a failed send must not leave
  // local Joined or SoftMigrate half-started.
  auto accept = SendCallAccept(call_id, local_identity, inviter, narrow_to_voice, offer_minor, charge_decision);
  if (!accept) {
    log().warning << "AcceptInvite end call_id=" << call_id << " err=" << accept.error().message;
    return accept.error();
  }
  if (LiveDiagBudget::Shared().Allow(call_id, LiveDiagEvent::Signal)) {
    LiveSignalLine("accept_out", call_id, accept->listen_multiaddrs, util::NowUnixMs() - row.created_at, false).Emit();
  }
  if (auto joined = CommitLocalJoin(row, local_identity); !joined) {
    log().warning << "AcceptInvite end call_id=" << call_id << " err=" << joined.error().message;
    return joined.error();
  }
  if (AcceptSuperseded(call_id)) {
    return Error("Accept superseded");
  }
  GrantJoinedPeers(call_id, local_identity); // the caller and anyone in it already: their signaling is a contact's
  ArmMediaAfterAccept(row, inviter, *accept);
  PostRosterAfterAccept(call_id, inviter, local_identity);
  log().info << "AcceptInvite end call_id=" << call_id << " ok";
  return {};
}

Roe<PendingCallInvite> CallSessionWorkflow::LoadAcceptableInvite(const std::string& call_id,
                                                                 const std::string& local_identity) {
  auto pending = sessions_.LoadPendingInvite(call_id, local_identity);
  if (!pending || !pending->has_value() || (*pending)->status != "pending") {
    return Error("Pending call invite not found");
  }
  if (CallSessionLogic::IsInviteExpired(**pending, util::NowUnixMs())) {
    (void)sessions_.UpdateInviteStatus(call_id, local_identity, "expired");
    reports_.Emit(workflow_report::Changed{});
    return Error("Call invite expired");
  }
  return **pending;
}

CallSession CallSessionWorkflow::SessionRowForAccept(const PendingCallInvite& pending) {
  if (auto session = sessions_.LoadSession(pending.call_id); session && session->has_value()) {
    return **session;
  }
  CallSession row;
  row.call_id = pending.call_id;
  row.origin_thread_id = pending.origin_thread_id;
  row.origin_group_id = pending.origin_group_id;
  row.initiator_identity = pending.inviter_identity;
  row.media_mode = pending.media_mode;
  row.video_allowed = pending.video_allowed;
  row.state = CallSessionState::Ringing;
  row.created_at = pending.created_at;
  row.media_epoch = 1;
  row.sfu_hint = pending.sfu_hint;
  return row;
}

Roe<void> CallSessionWorkflow::CheckAcceptJoinable(const std::string& call_id) {
  auto joined = sessions_.CountJoined(call_id);
  if (!CallSessionLogic::CanAcceptJoin(joined ? *joined : 0)) {
    return Error("Call is full");
  }
  // Concurrent Accept B → LeaveCallIfActiveExcept may End this call while we are still on the
  // AcceptInvite(A) worker. Do not resurrect an Ended row as Joined.
  if (auto latest = sessions_.LoadSession(call_id);
      latest && latest->has_value() && (*latest)->state == CallSessionState::Ended) {
    return Error("Call already ended");
  }
  return {};
}

Roe<CallAcceptDetail> CallSessionWorkflow::SendCallAccept(const std::string& call_id, const std::string& local_identity,
                                                          const std::string& inviter, const bool narrow_to_voice,
                                                          const int64_t offer_minor,
                                                          const InitiationChargeDecision charge_decision) {
  CallAcceptDetail accept;
  accept.call_id = call_id;
  accept.identity = local_identity;
  accept.video_enabled = false;
  if (narrow_to_voice) {
    accept.video_allowed = false;
  }
  billing_.FillAccept(offer_minor, charge_decision, accept);
  if (host_.reach.local_listen_multiaddrs && MayLearnOurAddress(inviter)) {
    FillCallListenFields(host_.reach.local_listen_multiaddrs(), accept.libp2p_peer_id, accept.listen_multiaddrs);
  }
  if (host_.reach.local_mesh_peer_id) {
    if (const std::string pid = host_.reach.local_mesh_peer_id(); !pid.empty()) {
      accept.libp2p_peer_id = pid;
    }
  }
  if (host_.reach.local_peer_caps) {
    accept.caps = host_.reach.local_peer_caps();
    accept.caps.present = true;
  }
  accept.hop_report = hops_.Planning().ReportForAccept(call_id);
  // H013: where we are parked, so the caller's circuit tries those relays first.
  if (host_.reach.parked_relays) {
    accept.circuit_parked = host_.reach.parked_relays();
  }
  auto detail = CallControlCodec::EncodeAccept(accept);
  if (!detail) {
    return detail.error();
  }
  if (auto sent = host_.wire.send_direct(inviter, CallControlType::CallAccept, *detail, "Call accepted", true); !sent) {
    log().warning << "CallAccept send failed call_id=" << call_id << " err=" << sent.error().message;
    return sent.error();
  }
  billing_.NoteAccepted(inviter);
  return accept;
}

Roe<void> CallSessionWorkflow::CommitLocalJoin(CallSession& row, const std::string& local_identity) {
  row.state = CallSessionLogic::TransitionOnRemoteJoined(row.state);
  if (auto saved = sessions_.UpsertSession(row); !saved) {
    return saved.error();
  }
  CallParticipant self;
  self.call_id = row.call_id;
  self.identity = local_identity;
  self.state = CallParticipantState::Joined;
  self.media.video_enabled = false;
  // V050 gt2b: no stamp from this device's clock — the inviter stamps our join when it processes the
  // CallAccept and its CallRoster brings the stamp back (the store keeps the earliest).
  if (auto saved = WriteParticipant(self); !saved) {
    return saved.error();
  }
  (void)sessions_.UpdateInviteStatus(row.call_id, local_identity, "accepted");
  live_calls_.MarkJoined(row.call_id);
  return {};
}

bool CallSessionWorkflow::AcceptSuperseded(const std::string& call_id) {
  // B-CONFLICT: Accept B may have moved on / LeaveCall'd us while CallAccept was on the wire.
  // Do not ScheduleStart or report success for a superseded accept.
  const LiveCall* ours = live_calls_.Find(call_id);
  if (ours && ours->IsOpen() && !live_calls_.HasOtherActive(call_id)) {
    return false;
  }
  log().info << "AcceptInvite superseded after CallAccept call_id=" << call_id
             << " accepting=" << live_calls_.AcceptingCallId();
  if (auto latest = sessions_.LoadSession(call_id);
      latest && latest->has_value() && (*latest)->state != CallSessionState::Ended) {
    (void)LeaveCall(call_id, LiveCallEndReason::Superseded);
  }
  return true;
}

void CallSessionWorkflow::ArmMediaAfterAccept(CallSession& row, const std::string& inviter,
                                              const CallAcceptDetail& accept) {
  // Runs on the calls owner (thread-ownership t2a). Do not wait on ListenOn / PollInbox here.
  // N→planner: Topology for N≥3 / hint; else Bridge Direct (LivePlannerSelectLogic / V038).
  const std::string& call_id = row.call_id;
  auto joined_after = sessions_.CountJoined(call_id);
  const size_t planner_n = joined_after ? *joined_after : 0; // V050: joined only — ringing invitees never arm the hop
  // The call's `CallMedia` decides the path (the hop takes a group call; else 1:1 Direct).
  CallMedia* call_media = call_media_.Media(call_id);
  const CallMediaPath path =
      call_media ? call_media->DecideOnLocalAccept(planner_n, row.sfu_hint) : CallMediaPath::Undecided;
  live_calls_.NotePath(call_id, path);
  const bool topology_took_media = path == CallMediaPath::Hop;
  if (topology_took_media) {
    pending_answerer_kick_call_id_.clear();
    pending_answerer_kick_peer_.clear();
    log().info << "AcceptInvite topology owns media (no ScheduleStart) call_id=" << call_id
               << " planner_n=" << planner_n << " sfu_hint=" << (row.sfu_hint && !row.sfu_hint->empty() ? 1 : 0);
    reports_.Emit(workflow_report::Changed{});
  } else {
    if (row.sfu_hint && !row.sfu_hint->empty()) {
      row.sfu_hint.reset();
      (void)sessions_.UpsertSession(row);
    }
    live_calls_.SetMediaStatus(call_id, CallMediaStatus::DirectConnecting, "ScheduleStartDirect");
    // Drop stale SoftMigrate chrome ("Connecting group media…") from a prior hop attempt.
    live_calls_.NoteActivity(call_id, {});
    // Remember peer for the answerer kick — PeerIdentityForCall can lag roster.
    pending_answerer_kick_call_id_ = call_id;
    pending_answerer_kick_peer_ = inviter;
    reports_.Emit(workflow_report::Changed{});
    // ScheduleStart after CallAccept is on the wire so offerer can arm inbound while we dial.
    log().info << "AcceptInvite → ScheduleStartDirectMedia (answerer) call_id=" << call_id << " inviter=" << inviter
               << " planner_n=" << planner_n << " listen_mas=" << accept.listen_multiaddrs.size()
               << " peer_id=" << (accept.libp2p_peer_id.empty() ? 0 : 1);
    if (host_.duplex.schedule_start_direct) {
      host_.duplex.schedule_start_direct(call_id, inviter, false);
    }
  }
  // Pull CallMediaKey ASAP — do not wait for the next UI-tick poll.
  reports_.Emit(workflow_report::InboxSyncFromWake{});
}

void CallSessionWorkflow::GrantCallPeers(std::vector<std::string> accounts) {
  if (host_.wire.grant_call_peers && !accounts.empty()) {
    host_.wire.grant_call_peers(std::move(accounts));
  }
}

void CallSessionWorkflow::GrantJoinedPeers(const std::string& call_id, const std::string& local_identity) {
  auto participants = sessions_.ListParticipants(call_id);
  if (!participants) {
    return;
  }
  std::vector<std::string> joined;
  for (const CallParticipant& participant : *participants) {
    if (participant.state == CallParticipantState::Joined && participant.identity != local_identity) {
      joined.push_back(participant.identity);
    }
  }
  GrantCallPeers(std::move(joined));
}

void CallSessionWorkflow::PostRosterAfterAccept(const std::string& call_id, const std::string& inviter,
                                                const std::string& local_identity) {
  // Roster / prefetch as the owner's next event, after Accept has reported (no Accept hang UX).
  outbox_.Emit(workflow_event::RosterAfterAccept{call_id, inviter, local_identity, followup_epoch_});
}

void CallSessionWorkflow::SendRosterAfterAccept(const workflow_event::RosterAfterAccept& after) {
  // Sends only prepare + enqueue (Amp on Mesh I/O, relay fallback on a worker).
  if (!host_.IsBound()) {
    return;
  }
  if (host_.wire.build_roster_detail) {
    if (auto roster = host_.wire.build_roster_detail(after.call_id); roster) {
      if (auto roster_json = CallControlCodec::EncodeRoster(*roster); roster_json) {
        if (host_.wire.send_direct) {
          (void)host_.wire.send_direct(after.inviter, CallControlType::CallRoster, *roster_json, "Call roster", true);
        }
        if (host_.wire.fan_out_joined_and_ringing) {
          (void)host_.wire.fan_out_joined_and_ringing(after.call_id, CallControlType::CallRoster, *roster_json,
                                                      "Call roster", after.local_identity);
        }
      }
    }
  }
  if (host_.reach.prefetch_reach) {
    host_.reach.prefetch_reach(after.inviter);
  }
}

void CallSessionWorkflow::SendRosterAfterRemoteAccept(const workflow_event::RosterAfterRemoteAccept& after) {
  if (!host_.IsBound()) {
    return;
  }
  if (host_.reach.prefetch_reach) {
    host_.reach.prefetch_reach(after.peer);
  }
  if (auto roster = host_.wire.build_roster_detail(after.call_id); roster) {
    if (auto roster_json = CallControlCodec::EncodeRoster(*roster); roster_json) {
      (void)host_.wire.fan_out_joined_and_ringing(after.call_id, CallControlType::CallRoster, *roster_json,
                                                  "Call roster", after.local_identity);
    }
  }
}

void CallSessionWorkflow::Handle(WorkflowEvent& event) {
  std::visit(
      [this](auto& e) {
        using E = std::decay_t<decltype(e)>;
        if constexpr (std::is_same_v<E, workflow_event::RosterAfterAccept>) {
          if (e.epoch == followup_epoch_) {
            SendRosterAfterAccept(e);
          }
        } else if constexpr (std::is_same_v<E, workflow_event::RosterAfterRemoteAccept>) {
          if (e.epoch == followup_epoch_) {
            SendRosterAfterRemoteAccept(e);
          }
        } else if constexpr (std::is_same_v<E, workflow_event::PeerByeGraceOver>) {
          if (e.epoch == followup_epoch_) {
            EndForPeerBye(e);
          }
        } else {
          static_assert(!sizeof(E), "handle every WorkflowEvent");
        }
      },
      event);
}

Roe<void> CallSessionWorkflow::DeclineInvite(const std::string& call_id) {
  auto local = host_.wire.local_account_identity();
  if (!local) {
    return local.error();
  }
  auto pending = sessions_.LoadPendingInvite(call_id, *local);
  if (!pending || !pending->has_value() || (*pending)->status != "pending") {
    return Error("Pending call invite not found");
  }

  CallDeclineDetail decline;
  decline.call_id = call_id;
  decline.identity = *local;
  auto detail = CallControlCodec::EncodeDecline(decline);
  if (!detail) {
    return detail.error();
  }
  // Send before clearing pending so UI DrainUntil(pending empty) cannot race mid-send.
  if (!host_.wire.send_direct) {
    return Error("Call session workflow host ports not bound");
  }
  // As LeaveCall: the local side is done whether or not the peer could be told (a signed-out or offline device
  // refuses the send, #777) — a refused send must not leave the invite ringing or block the next call.
  if (auto sent = host_.wire.send_direct((*pending)->inviter_identity, CallControlType::CallDecline, *detail,
                                         "Call declined", true);
      !sent) {
    log().warning << "decline not sent call_id=" << call_id << " err=" << sent.error().message;
  }

  CallParticipant participant;
  participant.call_id = call_id;
  participant.identity = *local;
  participant.state = CallParticipantState::Declined;
  (void)WriteParticipant(participant);
  (void)sessions_.UpdateInviteStatus(call_id, *local, "declined");

  // Drop sticky Accept charge/voice-only if Decline wins the race with a pre-set decision.
  pending_accept_charge_set_ = false;
  pending_accept_charge_ = InitiationChargeDecision::Waive;
  pending_accept_voice_only_ = false;
  if (pending_answerer_kick_call_id_ == call_id) {
    ClearPendingAnswererKick();
  }

  // CALLS: expire/Decline → Idle chrome + durable Ended (same as Sweep expire path).
  auto session = sessions_.LoadSession(call_id);
  if (session && session->has_value() && (*session)->state != CallSessionState::Ended) {
    (void)EndCallLocal(**session, std::nullopt, LiveCallEndReason::Declined);
  } else {
    live_calls_.Close(call_id, LiveCallEndReason::Declined);
    reports_.Emit(workflow_report::Changed{});
  }
  return {};
}

Roe<void> CallSessionWorkflow::MaybeRotateMediaKey(const std::string& call_id, const std::string& leaver_identity) {
  auto local = host_.wire.local_account_identity();
  if (!local) {
    return local.error();
  }
  auto participants = sessions_.ListParticipants(call_id);
  if (!participants) {
    return participants.error();
  }
  std::vector<std::string> remaining;
  for (const CallParticipant& row : *participants) {
    if (row.state == CallParticipantState::Joined && row.identity != leaver_identity) {
      remaining.push_back(row.identity);
    }
  }
  return RotateMediaKeyAmong(call_id, remaining);
}

Roe<void> CallSessionWorkflow::RotateMediaKeyAmong(const std::string& call_id,
                                                   const std::vector<std::string>& remaining) {
  auto local = host_.wire.local_account_identity();
  if (!local) {
    return local.error();
  }
  if (remaining.empty()) {
    return {};
  }
  auto coordinator = CallSessionLogic::SelectEpochCoordinator(remaining);
  if (!coordinator || *coordinator != *local) {
    return {};
  }

  auto key = key_exchange_.Rotate(call_id);
  if (!key) {
    return key.error();
  }
  AdoptMediaEpoch(call_id, key->epoch, key->key_id, CallMediaKeyOrigin::Minted);

  // The roster goes with the key when it can be read; the key goes either way (a member who left must not keep one).
  std::optional<std::string> roster_json;
  if (auto roster = host_.wire.build_roster_detail(call_id); roster) {
    roster->media_epoch = key->epoch;
    if (auto encoded = CallControlCodec::EncodeRoster(*roster); encoded) {
      roster_json = *encoded;
    }
  } else {
    log().warning << "media key rotated without a roster (unreadable) call_id=" << call_id
                  << " err=" << roster.error().message;
  }
  for (const std::string& peer : remaining) {
    if (peer == *local) {
      continue;
    }
    (void)key_exchange_.Send(call_id, peer, *key);
    if (roster_json) {
      (void)host_.wire.send_direct(peer, CallControlType::CallRoster, *roster_json, "Call roster", true);
    }
  }
  media_key_resends_[call_id] = MediaKeyResend{key->epoch, util::MonotonicNowMs(), 0};
  return {};
}

namespace {
// After a rotation the key goes again at these times: CallMediaKey has no ack, and a member that missed
// it would seal with the old epoch for the rest of the call (#381). Receiving it again is harmless.
constexpr int64_t kMediaKeyResendAfterMs[] = {2'000, 6'000, 15'000};
} // namespace

void CallSessionWorkflow::ResendRotatedMediaKeys(const std::string& local_identity, const int64_t mono_ms) {
  for (auto it = media_key_resends_.begin(); it != media_key_resends_.end();) {
    MediaKeyResend& resend = it->second;
    if (resend.sent >= std::size(kMediaKeyResendAfterMs)) {
      it = media_key_resends_.erase(it);
      continue;
    }
    if (mono_ms - resend.rotated_at_ms < kMediaKeyResendAfterMs[resend.sent]) {
      ++it;
      continue;
    }
    ++resend.sent;
    auto key = key_exchange_.Current(it->first);
    if (!key || key->epoch != resend.epoch) {
      it = media_key_resends_.erase(it); // the call is gone, or a newer rotation resends its own key
      continue;
    }
    for (const std::string& peer : call_queries::JoinedRemoteIdentities(sessions_, it->first, local_identity)) {
      (void)key_exchange_.Send(it->first, peer, *key);
    }
    ++it;
  }
}

void CallSessionWorkflow::SendSummary(const CallSession& session, const LiveCallEndReason reason,
                                      const SummaryWrite write) {
  if (!session.origin_thread_id || !host_.wire.send_summary) {
    return;
  }
  auto local = host_.wire.local_account_identity();
  if (!local) {
    return;
  }
  auto participants = sessions_.ListParticipants(session.call_id);
  const auto plan = PlanCallSummary(session, participants ? *participants : std::vector<CallParticipant>{}, *local,
                                    reason, util::NowUnixMs());
  if (!plan) {
    return;
  }
  if (auto sent = host_.wire.send_summary(*session.origin_thread_id, plan->detail, plan->local_only, write); !sent) {
    log().warning << "call summary not written call_id=" << session.call_id << " err=" << sent.error().message;
  }
}

Roe<void> CallSessionWorkflow::EndCallLocal(CallSession& session, const std::optional<int64_t>& duration_ms,
                                            const LiveCallEndReason reason) {
  const LiveCall* live = live_calls_.Find(session.call_id);
  const bool was_ringing = live && live->State() == LiveCallState::Ringing;
  if (auto local = host_.wire.local_account_identity();
      local && IsMissedGroupRing(session, *local, reason, was_ringing)) {
    ReportMissedGroupRing(session);
  }
  if (reason != LiveCallEndReason::Rejoining) {
    DropRejoin(session.call_id);
  }
  live_calls_.Close(session.call_id, reason);
  // The decision is recorded before the media stops (#452): nothing about a slow stop may leave the
  // call looking live. The stop itself never waits on the devices (L016).
  session.state = CallSessionState::Ended;
  session.ended_at = util::NowUnixMs();
  const auto saved = sessions_.UpsertSession(session);
  call_media_.StopMedia(session.call_id);
  if (!saved) {
    return saved.error();
  }
  SendSummary(session, reason, StillInCall(session.call_id) ? SummaryWrite::EndWhileIn : SummaryWrite::Final);
  reports_.Emit(workflow_report::Changed{});
  return {};
}

void CallSessionWorkflow::AdoptMediaEpoch(const std::string& call_id, const uint32_t epoch, const std::string& key_id,
                                          const CallMediaKeyOrigin origin) {
  auto session = sessions_.LoadSession(call_id);
  if (!session || !session->has_value()) {
    return;
  }
  const auto step = CallMediaKeyExchange::StepFor((*session)->media_epoch, epoch);
  if (step == CallMediaKeyExchange::EpochStep::Ignore) {
    return;
  }
  if (step == CallMediaKeyExchange::EpochStep::Advance) {
    (*session)->media_epoch = epoch;
    (*session)->media_key_id = key_id;
    (void)sessions_.UpsertSession(**session);
  }
  if (CallMedia* call = call_media_.Find(call_id)) {
    call->OnMediaKeyInstalled(origin);
  }
}

Roe<void> CallSessionWorkflow::PublishLocalMedia(const std::string& call_id, const std::string& local_identity,
                                                 const LocalMedia media) {
  auto participant = sessions_.FindParticipant(call_id, local_identity);
  if (participant && participant->has_value()) {
    if (media.audio_muted) {
      (*participant)->media.audio_muted = *media.audio_muted;
    }
    if (media.video_enabled) {
      (*participant)->media.video_enabled = *media.video_enabled;
    }
    if (media.on_hold) {
      (*participant)->media.on_hold = *media.on_hold;
    }
    if (media.video_paused) {
      (*participant)->media.video_paused = *media.video_paused;
    }
    (void)WriteParticipant(**participant);
  }
  auto roster = host_.wire.build_roster_detail(call_id);
  if (!roster) {
    return roster.error();
  }
  auto roster_json = CallControlCodec::EncodeRoster(*roster);
  if (!roster_json) {
    return roster_json.error();
  }
  (void)host_.wire.fan_out_joined(call_id, CallControlType::CallRoster, *roster_json, "Call roster", local_identity);
  reports_.Emit(workflow_report::Changed{});
  return {};
}

void CallSessionWorkflow::NoteCallHop(const std::string& call_id, const std::string& hop_peer_id) {
  auto session = sessions_.LoadSession(call_id);
  if (!session || !session->has_value() || (*session)->sfu_hint.value_or("") == hop_peer_id) {
    return;
  }
  if (hop_peer_id.empty()) {
    (*session)->sfu_hint.reset();
  } else {
    (*session)->sfu_hint = hop_peer_id;
  }
  (void)sessions_.UpsertSession(**session);
}

void CallSessionWorkflow::NotePlannedHop(const std::string& call_id, const CallPlannedHop& hop) {
  auto session = sessions_.LoadSession(call_id);
  if (!session || !session->has_value()) {
    return;
  }
  (*session)->planned_hop = hop;
  (void)sessions_.UpsertSession(**session);
}

void CallSessionWorkflow::NoteParticipantLeft(const std::string& call_id, const std::string& identity) {
  CallParticipant participant;
  if (auto found = sessions_.FindParticipant(call_id, identity); found && found->has_value()) {
    participant = **found;
  }
  participant.call_id = call_id;
  participant.identity = identity;
  participant.state = CallParticipantState::Left;
  participant.left_at = util::NowUnixMs();
  (void)WriteParticipant(participant);
}

void CallSessionWorkflow::ReportMissedGroupRing(const CallSession& session) {
  if (!session.origin_thread_id || session.origin_thread_id->empty() ||
      !missed_group_rings_reported_.insert(session.call_id).second) {
    return;
  }
  missed_group_rings_order_.push_back(session.call_id);
  if (missed_group_rings_order_.size() > kMissedGroupRingsRemembered) {
    missed_group_rings_reported_.erase(missed_group_rings_order_.front());
    missed_group_rings_order_.pop_front();
  }
  log().info << "group call rang unanswered call_id=" << session.call_id;
  reports_.Emit(
      workflow_report::MissedGroupCall{*session.origin_thread_id, session.media_mode == CallMediaMode::Video});
}

bool CallSessionWorkflow::StillInCall(const std::string& call_id) const {
  auto local = host_.wire.local_account_identity();
  auto participants = sessions_.ListParticipants(call_id);
  if (!local || !participants) {
    return false;
  }
  return std::any_of(participants->begin(), participants->end(), [&](const CallParticipant& p) {
    return p.identity == *local && p.state == CallParticipantState::Joined;
  });
}

Roe<void> CallSessionWorkflow::LeaveCall(const std::string& call_id, const LiveCallEndReason reason) {
  DropRejoin(call_id);
  const size_t live_peers = LivePeerCount(live_calls_, call_id); // before the close: a 1:1 or a group's, unread
  // This device leaves the call whether or not it ends for the others (group).
  live_calls_.Close(call_id, reason);
  if (pending_answerer_kick_call_id_ == call_id) {
    ClearPendingAnswererKick();
  }
  auto local = host_.wire.local_account_identity();
  if (!local) {
    return local.error();
  }
  auto session = sessions_.LoadSession(call_id);
  if (!session || !session->has_value()) {
    // Still detach leftover SFU if the disk row is gone but capture is live.
    call_media_.StopMedia(call_id);
    return Error("Call session not found");
  }
  if ((*session)->state == CallSessionState::Ended) {
    // Session already Ended (remote CallEnded / prior EndCallLocal) must still tear down
    // media_relay — otherwise the next Accept inherits zombie RX and red "reconnecting".
    call_media_.StopMedia(call_id);
    return {};
  }
  call_media_.StopMedia(call_id);
  // Leaving is once: a second way into here (the stop running twice, #380) must not send another
  // call_leave the others then drop as from someone no longer in the call.
  if (auto me = sessions_.FindParticipant(call_id, *local);
      me && me->has_value() && (*me)->state == CallParticipantState::Left) {
    return {};
  }

  const int64_t now = util::NowUnixMs();
  CallParticipant self;
  self.call_id = call_id;
  self.identity = *local;
  self.state = CallParticipantState::Left;
  self.left_at = now;
  if (auto saved = WriteParticipant(self); !saved) {
    return saved.error();
  }

  if ((*session)->origin_group_id) {
    // A group's call goes on for the others: this device's history line is written now, not when (if ever)
    // it ends. A restart cleanup (Orphaned) never rewrites a line that exists.
    SendSummary(**session, reason, reason == LiveCallEndReason::Orphaned ? SummaryWrite::Final : SummaryWrite::Leave);
  }

  CallLeaveDetail leave;
  leave.call_id = call_id;
  leave.identity = *local;
  auto detail = CallControlCodec::EncodeLeave(leave);
  if (!detail) {
    return detail.error();
  }
  if (host_.wire.fan_out_joined) {
    (void)host_.wire.fan_out_joined(call_id, CallControlType::CallLeave, *detail, "Left the call", *local);
  }

  alone_since_ms_.erase(call_id);
  media_key_resends_.erase(call_id);
  unread_roster_.erase(call_id);
  alone_unread_reads_.erase(call_id);
  auto rows = sessions_.ListParticipants(call_id);
  size_t remaining = 0;
  bool group = false;
  if (rows) {
    remaining = static_cast<size_t>(std::count_if(
        rows->begin(), rows->end(), [](const CallParticipant& p) { return p.state == CallParticipantState::Joined; }));
    group = CallSessionLogic::IsGroupCall(**session, rows->size());
  } else {
    group = GroupCallWithoutRoster(**session, live_peers);
    log().warning << "LeaveCall: the call's people could not be read call_id=" << call_id
                  << (group ? " (a group's: left, the call not ended for the others)" : " (1:1: ended)")
                  << " err=" << rows.error().message;
    if (group) {
      // This device is out (the call closed, its media stopped, its leave and history line sent); whether the call
      // ends for the others is not known (DEV/PLAN-call-ui-never-detached.md).
      reports_.Emit(workflow_report::Changed{});
      return {};
    }
    // 1:1: this device leaving is the end, whatever the count (remaining 0).
  }
  const CallSessionState next = CallSessionLogic::TransitionOnLeave((*session)->state, remaining, group);
  if (next == CallSessionState::Ended) {
    std::optional<int64_t> duration;
    if ((*session)->created_at > 0) {
      duration = now - (*session)->created_at;
    }
    CallEndedDetail ended;
    ended.call_id = call_id;
    ended.duration_ms = duration;
    auto ended_json = CallControlCodec::EncodeEnded(ended);
    if (ended_json && group) {
      // V053: everyone it was offered to — who declined, missed or left can no longer join it.
      SendToEveryoneOffered(call_id, CallControlType::CallEnded, *ended_json, "Call ended", *local);
    } else if (ended_json && host_.wire.fan_out_joined_and_ringing) {
      // Notify Ringing/Invited invitees as well so offline inbox delivery can clear stale rings.
      (void)host_.wire.fan_out_joined_and_ringing(call_id, CallControlType::CallEnded, *ended_json, "Call ended",
                                                  *local);
    }
    return EndCallLocal(**session, duration, reason);
  }

  (*session)->state = next;
  if (auto saved = sessions_.UpsertSession(**session); !saved) {
    return saved.error();
  }
  (void)MaybeRotateMediaKey(call_id, *local);
  reports_.Emit(workflow_report::Changed{});
  return {};
}

void CallSessionWorkflow::SweepExpiredInvites() {
  auto local = host_.wire.local_account_identity();
  if (!local) {
    return;
  }
  const int64_t now = util::NowUnixMs();          // the invites' stored expiry and the calls' created_at
  const int64_t mono_ms = util::MonotonicNowMs(); // this process's waits: joins, alone calls, retries
  bool changed = false;
  if (auto pending = sessions_.ListPendingInvitesForInvitee(*local); pending) {
    for (PendingCallInvite& invite : *pending) {
      if (invite.status != "pending") {
        continue;
      }
      if (!CallSessionLogic::IsInviteExpired(invite, now)) {
        continue;
      }
      (void)sessions_.UpdateInviteStatus(invite.call_id, invite.invitee_identity, "expired");
      CallParticipant participant;
      participant.call_id = invite.call_id;
      participant.identity = invite.invitee_identity;
      participant.state = CallParticipantState::Missed;
      (void)WriteParticipant(participant);
      // CALLS: expire → Idle (same chrome clear as Decline). EndCallLocal → RemoteEnded when
      // lifecycle is still bound to this ringing invite.
      auto session = sessions_.LoadSession(invite.call_id);
      if (session && session->has_value() && (*session)->state != CallSessionState::Ended) {
        (void)EndCallLocal(**session, std::nullopt, LiveCallEndReason::Expired);
      } else {
        live_calls_.Close(invite.call_id, LiveCallEndReason::Expired);
      }
      changed = true;
    }
  }

  SweepJoinsAndAloneCalls(*local, mono_ms);
  // CALLS outbound unanswered: clear sticky Calling bar without waiting on GUI LeaveClicked.
  const LiveCall* calling = live_calls_.Active();
  if (calling && calling->State() == LiveCallState::Calling && !call_media_.MediaRunning()) {
    auto active = reads_.ActiveLocalCall();
    if (active && active->has_value() &&
        CallSessionLogic::ShouldAutoLeaveOutboundUnanswered(true, false, (*active)->created_at, now)) {
      const std::string call_id = (*active)->call_id;
      if (calling->Id() == call_id) {
        log().warning << "outbound unanswered timeout call_id=" << call_id;
        if (auto left = LeaveCall(call_id, LiveCallEndReason::Unanswered); !left) {
          log().warning << "outbound unanswered LeaveCall failed call_id=" << call_id
                        << " err=" << left.error().message;
          auto session = sessions_.LoadSession(call_id);
          if (session && session->has_value() && (*session)->state != CallSessionState::Ended) {
            (void)EndCallLocal(**session, std::nullopt, LiveCallEndReason::Unanswered);
          }
        }
        return;
      }
    }
  }

  if (changed) {
    reports_.Emit(workflow_report::Changed{});
  }
}

void CallSessionWorkflow::AbandonOrphanedCallsAfterRestart() {
  auto local = host_.wire.local_account_identity();
  if (!local) {
    return;
  }

  // Copy ids first — LeaveCall / EndCallLocal mutate the store.
  std::vector<std::string> joined_calls;
  std::vector<CallSession> other_live;
  if (auto active = sessions_.ListActiveSessions(); active) {
    for (const CallSession& session : *active) {
      auto participant = sessions_.FindParticipant(session.call_id, *local);
      if (participant && participant->has_value() && (*participant)->state == CallParticipantState::Joined) {
        joined_calls.push_back(session.call_id);
      } else {
        other_live.push_back(session);
      }
    }
  }

  for (const std::string& call_id : joined_calls) {
    if (auto left = LeaveCall(call_id, LiveCallEndReason::Orphaned); !left) {
      auto session = sessions_.LoadSession(call_id);
      if (session && session->has_value() && (*session)->state != CallSessionState::Ended) {
        (void)EndCallLocal(**session, std::nullopt, LiveCallEndReason::Orphaned);
      }
    }
  }
  for (CallSession& session : other_live) {
    if (session.state == CallSessionState::Ended) {
      continue;
    }
    (void)EndCallLocal(session, std::nullopt, LiveCallEndReason::Orphaned);
  }

  if (auto pending = sessions_.ListPendingInvitesForInvitee(*local); pending) {
    for (const PendingCallInvite& invite : *pending) {
      if (invite.status != "pending") {
        continue;
      }
      (void)sessions_.UpdateInviteStatus(invite.call_id, invite.invitee_identity, "expired");
      CallParticipant participant;
      participant.call_id = invite.call_id;
      participant.identity = invite.invitee_identity;
      participant.state = CallParticipantState::Missed;
      (void)WriteParticipant(participant);
      auto session = sessions_.LoadSession(invite.call_id);
      if (session && session->has_value() && (*session)->state != CallSessionState::Ended) {
        (void)EndCallLocal(**session, std::nullopt, LiveCallEndReason::Orphaned);
      }
    }
  }

  reports_.Emit(workflow_report::Changed{});
}

Roe<std::optional<std::string>> CallSessionWorkflow::HandleInboundInvite(
    const std::string& detail_json, const std::string& sender_identity, const ThreadMessage& message,
    const std::optional<int64_t> relay_created_at_ms, const std::optional<int64_t> relay_server_time_ms,
    const std::string& local_identity) {
  using Answer = std::optional<std::string>;
  auto invite = CallControlCodec::DecodeInvite(detail_json);
  if (!invite) {
    return invite.error();
  }
  if (AnswersRejoin(*invite, sender_identity)) {
    EndOurPartToRejoin(invite->call_id, local_identity); // V067 8: then this invite is a join's answer, as below
  }
  if (ShouldIgnoreInvite(*invite, sender_identity, local_identity, relay_created_at_ms, relay_server_time_ms)) {
    return Answer{};
  }
  const std::string& inviter = sender_identity; // ShouldIgnoreInvite: the inviter is the sender
  const std::optional<CallSession> crossed = CrossedCall(*invite, inviter, local_identity);
  if (crossed && crossed->call_id < invite->call_id) {
    log().info << "Calling each other: our call_id=" << crossed->call_id << " wins over call_id=" << invite->call_id
               << " from " << inviter;
    SwallowCrossedInvite(*invite, inviter);
    return Answer{};
  }
  if (!crossed) {
    if (auto merged = CrossedAnsweredCall(*invite, inviter, local_identity)) {
      // Ringing it over the call both are in, answered, ended that call and joined one the inviter had left.
      log().info << "Calling each other: call_id=" << invite->call_id << " from " << inviter
                 << " crossed our call_id=" << merged->call_id << ", which they answered — dropped";
      SwallowCrossedInvite(*invite, inviter);
      return Answer{};
    }
  }
  auto session = StoreRingingInvite(*invite, inviter, message, local_identity);
  if (!session) {
    return session.error();
  }
  // Media key embedded in invite (preferred); CallMediaKey message remains a backup.
  (void)key_exchange_.TakeKey(invite->call_id, session->media_epoch, invite->media_key_id, invite->media_key_b64,
                              sender_identity, "CallInvite");
  SeedInviteRoster(*invite, inviter, *session, local_identity);
  NoteInviterReach(*invite, inviter);
  if (LiveDiagBudget::Shared().Allow(invite->call_id, LiveDiagEvent::Signal)) {
    LiveSignalLine("invite_in", invite->call_id, invite->listen_multiaddrs, 0, false).Emit();
  }
  std::vector<std::string> peers{inviter};
  for (const CallRosterEntry& entry : invite->participants) {
    if (entry.identity != local_identity) {
      peers.push_back(entry.identity);
    }
  }
  live_calls_.AdmitInvited(invite->call_id, peers);
  // Answerer: kick circuit readiness on ring (park owned by the shared MeshConnectivity).
  if (host_.reach.ensure_circuit_ready) {
    host_.reach.ensure_circuit_ready();
  }
  if (join_requested_until_ms_.erase(invite->call_id) > 0) {
    // V053: the answer to our join request — accept it as asked (no ring).
    log().info << "Joining call_id=" << invite->call_id << " (invite from " << inviter << ")";
    pending_accept_voice_only_ = !session->video_allowed;
    reports_.Emit(workflow_report::Changed{});
    return Answer{invite->call_id};
  }
  if (crossed) {
    // Their call wins: ours gives way (no history entry) and theirs is answered as ours was placed.
    log().info << "Calling each other: call_id=" << invite->call_id << " from " << inviter
               << " wins over our call_id=" << crossed->call_id << " — answering it";
    if (auto left = LeaveCall(crossed->call_id, LiveCallEndReason::Merged); !left) {
      log().warning << "Calling each other: leaving call_id=" << crossed->call_id
                    << " failed: " << left.error().message;
    }
    pending_accept_voice_only_ = !crossed->video_allowed;
    reports_.Emit(workflow_report::Changed{});
    return Answer{invite->call_id};
  }
  reports_.Emit(workflow_report::Changed{});
  return Answer{};
}

std::optional<CallSession> CallSessionWorkflow::CrossedAnsweredCall(const CallInviteDetail& invite,
                                                                    const std::string& peer,
                                                                    const std::string& local_identity) const {
  std::optional<CallSession> ours;
  if (invite.origin_group_id && !invite.origin_group_id->empty()) {
    // V053: one call per group — the same rule as two people calling each other.
    ours = call_queries::OurAnsweredGroupCall(sessions_, *invite.origin_group_id, local_identity, invite.call_id);
  } else {
    for (const CallRosterEntry& entry : invite.participants) {
      if (entry.identity != peer && entry.identity != local_identity) {
        return std::nullopt; // more than the two of us
      }
    }
    ours = call_queries::OurAnsweredCallTo(sessions_, peer, local_identity, invite.call_id);
  }
  if (!ours || !(ours->call_id < invite.call_id)) {
    return std::nullopt; // theirs would have won: not a merge into ours
  }
  if (util::NowUnixMs() - ours->created_at > kCrossedInviteAfterMs) {
    return std::nullopt;
  }
  return ours;
}

std::optional<CallSession> CallSessionWorkflow::CrossedCall(const CallInviteDetail& invite, const std::string& peer,
                                                            const std::string& local_identity) const {
  if (invite.origin_group_id && !invite.origin_group_id->empty()) {
    // V053: one call per group — the same rule as two people calling each other.
    return call_queries::OurUnansweredGroupCall(sessions_, *invite.origin_group_id, local_identity, invite.call_id);
  }
  for (const CallRosterEntry& entry : invite.participants) {
    if (entry.identity != peer && entry.identity != local_identity) {
      return std::nullopt; // more than the two of us
    }
  }
  return call_queries::OurUnansweredCallTo(sessions_, peer, local_identity, invite.call_id);
}

void CallSessionWorkflow::SwallowCrossedInvite(const CallInviteDetail& invite, const std::string& inviter) {
  CallSession session;
  session.call_id = invite.call_id;
  session.initiator_identity = inviter;
  session.media_mode = invite.media_mode;
  session.video_allowed = invite.video_allowed;
  session.state = CallSessionState::Ended;
  session.created_at = util::NowUnixMs();
  session.ended_at = session.created_at;
  session.media_epoch = invite.media_epoch > 0 ? invite.media_epoch : 1;
  (void)sessions_.UpsertSession(session);
}

bool CallSessionWorkflow::ShouldIgnoreInvite(const CallInviteDetail& invite, const std::string& sender_identity,
                                             const std::string& local_identity,
                                             const std::optional<int64_t> relay_created_at_ms,
                                             const std::optional<int64_t> relay_server_time_ms) {
  // PB-054: an invite names its sender as the inviter (every client writes its own identity). One
  // naming someone else would ring as that caller, send our accept to them, and make them the
  // call's initiator — whom SenderIsInCall then trusts.
  if (!invite.inviter_identity.empty() && invite.inviter_identity != sender_identity) {
    log().warning << "CallInvite ignored: inviter " << invite.inviter_identity << " is not the sender "
                  << sender_identity << " call_id=" << invite.call_id;
    return true;
  }
  // Already joined this call — ignore redelivered / duplicate invites (would demote to Ringing
  // and flicker ring chrome over the in-call banner).
  if (auto existing = sessions_.FindParticipant(invite.call_id, local_identity);
      existing && existing->has_value() && (*existing)->state == CallParticipantState::Joined) {
    log().info << "CallInvite ignored; already joined call_id=" << invite.call_id;
    return true;
  }
  // A group call from someone the roster this device holds does not list (removed, or the group was dissolved and
  // nobody is in it, G016) does not ring. A roster not held yet says nothing and is no reason to stay silent.
  if (invite.origin_group_id && !invite.origin_group_id->empty() &&
      KnownOutOfGroup(*invite.origin_group_id, sender_identity)) {
    log().info << "CallInvite ignored; sender not in the group call_id=" << invite.call_id;
    return true;
  }
  // B24: a replayed invite for a call this device already ended must not re-arm the ring
  // (it hijacked the accept button mid-call and joined a dead call id).
  if (auto ended = sessions_.LoadSession(invite.call_id); ended && ended->has_value() &&
                                                          (*ended)->state == CallSessionState::Ended &&
                                                          !join_requested_until_ms_.contains(invite.call_id)) {
    log().info << "CallInvite ignored (ended session) call_id=" << invite.call_id;
    return true;
  }
  // P001: when we charge (local floor > 0), auto-reject offers below floor.
  if (!billing_.TakeInboundOffer(sender_identity, invite)) {
    CallDeclineDetail decline;
    decline.call_id = invite.call_id;
    decline.identity = local_identity;
    if (auto encoded = CallControlCodec::EncodeDecline(decline)) {
      (void)host_.wire.send_direct(sender_identity, CallControlType::CallDecline, *encoded,
                                   "Call declined (offer too low)", true);
    }
    return true;
  }
  const int64_t now = util::NowUnixMs();
  if (CallSessionLogic::ShouldDropStaleInvite(invite, now, relay_created_at_ms, relay_server_time_ms)) {
    if (invite.origin_group_id && !invite.origin_group_id->empty()) {
      // V053: too late to ring, not too late to join — the group's call may still be going on.
      RecordMissedGroupCall(invite, sender_identity, local_identity, relay_created_at_ms.value_or(now));
    }
    log().warning << "CallInvite dropped as stale call_id=" << invite.call_id
                  << " expires_at=" << (invite.expires_at ? std::to_string(*invite.expires_at) : "none")
                  << " now=" << now
                  << " relay_created=" << (relay_created_at_ms ? std::to_string(*relay_created_at_ms) : "none")
                  << " relay_now=" << (relay_server_time_ms ? std::to_string(*relay_server_time_ms) : "none");
    return true;
  }
  // Near-live invite: re-arm ring TTL from local receipt (skew-safe). Relay-age gate already
  // dropped long-backlogged inbox rows when create/now samples were present.
  if (CallSessionLogic::IsInviteExpired(invite, now)) {
    log().info << "CallInvite past wire expires_at; re-arming locally call_id=" << invite.call_id
               << " expires_at=" << (invite.expires_at ? std::to_string(*invite.expires_at) : "none") << " now=" << now;
  }
  return false;
}

Roe<CallSession> CallSessionWorkflow::StoreRingingInvite(const CallInviteDetail& invite, const std::string& inviter,
                                                         const ThreadMessage& message,
                                                         const std::string& local_identity) {
  const int64_t now = util::NowUnixMs();
  PendingCallInvite pending;
  pending.call_id = invite.call_id;
  pending.inviter_identity = inviter;
  // Always key pending rows to local identity so ListPendingInvitesForInvitee matches.
  pending.invitee_identity = local_identity;
  pending.media_mode = invite.media_mode;
  pending.video_allowed = invite.video_allowed;
  if (host_.wire.resolve_call_thread) {
    pending.origin_thread_id = host_.wire.resolve_call_thread(inviter, invite.origin_group_id);
  }
  pending.origin_group_id = invite.origin_group_id;
  pending.sfu_hint = invite.sfu_hint;
  pending.expires_at = now + kDefaultCallInviteTtlMs;
  pending.created_at = message.timestamp > 0 ? message.timestamp : now;
  pending.status = "pending";
  if (auto saved = sessions_.UpsertPendingInvite(pending); !saved) {
    return saved.error();
  }
  CallSession session;
  session.call_id = invite.call_id;
  session.origin_thread_id = pending.origin_thread_id;
  session.initiator_identity = inviter;
  session.origin_group_id = invite.origin_group_id;
  session.media_mode = invite.media_mode;
  session.video_allowed = invite.video_allowed;
  session.state = CallSessionState::Ringing;
  session.created_at = pending.created_at;
  session.media_epoch = invite.media_epoch > 0 ? invite.media_epoch : 1;
  session.media_key_id = invite.media_key_id;
  session.sfu_hint = invite.sfu_hint;
  session.planned_hop = invite.planned_hop;
  (void)sessions_.UpsertSession(session);
  if (session.planned_hop) {
    hops_.Planning().ProbeInvite(session.call_id); // V050 gt4: check the planned hop while ringing
  }
  return session;
}

void CallSessionWorkflow::SeedInviteRoster(const CallInviteDetail& invite, const std::string& inviter,
                                           const CallSession& session, const std::string& local_identity) {
  // Seed the full roster from the invite when present; the inviter and self in any case. V062: a guest only from a
  // bringer allowed to bring one.
  std::vector<CallRosterEntry> entries = invite.participants;
  DropRefusedGuests(session, entries, local_identity);
  for (const CallRosterEntry& entry : entries) {
    if (entry.identity.empty()) {
      continue;
    }
    CallParticipant row;
    row.call_id = invite.call_id;
    row.identity = entry.identity;
    row.state = entry.state;
    row.media.audio_muted = entry.audio_muted;
    row.media.video_enabled = entry.video_enabled;
    row.media.on_hold = entry.on_hold;
    row.media.video_paused = entry.video_paused;
    row.brought_by = entry.brought_by;
    if (entry.identity == local_identity) {
      row.state = CallParticipantState::Ringing;
    } else if (entry.identity == inviter && row.state != CallParticipantState::Joined) {
      row.state = CallParticipantState::Joined;
    }
    if (row.state == CallParticipantState::Joined) {
      // V050 gt2b: the inviter's stamp (one clock for everyone) — this device's receipt time only
      // for a joined entry with none; it still precedes later acceptors (initiator detection).
      row.joined_at =
          entry.joined_at ? entry.joined_at : std::optional<int64_t>(CallSessionLogic::LocalJoinStampFallback(session));
    }
    (void)WriteParticipant(row);
  }
  CallParticipant inviter_row;
  inviter_row.call_id = invite.call_id;
  inviter_row.identity = inviter;
  inviter_row.state = CallParticipantState::Joined;
  inviter_row.joined_at = CallSessionLogic::RosterJoinStamp(invite.participants, inviter)
                              .value_or(CallSessionLogic::LocalJoinStampFallback(session));
  (void)WriteParticipant(inviter_row);
  CallParticipant self;
  self.call_id = invite.call_id;
  self.identity = local_identity;
  self.state = CallParticipantState::Ringing;
  // V062: brought in as a guest (a member's device knows better: a stale view of the group sent it).
  if (const auto standing = StandingIn(session, local_identity); invite.guest && !(standing && standing->member)) {
    self.brought_by = invite.brought_by;
  }
  (void)WriteParticipant(self);
}

void CallSessionWorkflow::NoteInviterReach(const CallInviteDetail& invite, const std::string& inviter) {
  if (host_.reach.register_peer_listen && !invite.listen_multiaddrs.empty()) {
    host_.reach.register_peer_listen(inviter, invite.listen_multiaddrs);
  }
  if (!invite.libp2p_peer_id.empty()) {
    host_.reach.note_mesh_peer_id_for_relay(inviter, invite.libp2p_peer_id);
  }
  if (host_.reach.note_caps_for_identity) {
    host_.reach.note_caps_for_identity(inviter, invite.caps, invite.listen_multiaddrs);
  }
  if (host_.reach.note_call_peer_caps && invite.caps.present) {
    host_.reach.note_call_peer_caps(invite.call_id, inviter, invite.caps);
  }
  if (host_.reach.prefetch_reach) {
    host_.reach.prefetch_reach(inviter);
  }
}

Roe<void> CallSessionWorkflow::HandleInboundAccept(const std::string& detail_json, const std::string& sender_identity,
                                                   const std::string& local_identity) {
  auto accept = CallControlCodec::DecodeAccept(detail_json);
  if (!accept) {
    return accept.error();
  }
  if (!accept->identity.empty() && accept->identity != sender_identity) {
    log().warning << "Inbound CallAccept dropped: names " << accept->identity << " but comes from " << sender_identity;
    return {};
  }
  const std::string identity = sender_identity;
  log().info << "Inbound CallAccept call_id=" << accept->call_id << " from=" << identity;
  return ApplyRemoteAccept(*accept, identity, local_identity, /*implicit=*/false);
}

Roe<void> CallSessionWorkflow::ApplyImplicitAccept(const std::string& call_id, const std::string& identity,
                                                   const std::string& peer_id, const std::string& local_identity) {
  // B30: the relay can deliver CallAccept tens of seconds late (CN cellular) while the answerer's
  // call-media hello — keyed from the invite — already reached us. Only for a 1:1 call we started
  // whose one remote is still invited: then the hello is the answerer accepting.
  if (!call_queries::PeerStillToAnswerOurCall(sessions_, call_id, identity, local_identity)) {
    return {};
  }
  log().info << "Implicit CallAccept (inbound call-media hello before the relay's Accept) call_id=" << call_id
             << " from=" << identity;
  CallAcceptDetail accept;
  accept.call_id = call_id;
  accept.identity = identity;
  accept.libp2p_peer_id = peer_id;
  return ApplyRemoteAccept(accept, identity, local_identity, /*implicit=*/true);
}

Roe<void> CallSessionWorkflow::ApplyRemoteAccept(const CallAcceptDetail& accept, const std::string& identity,
                                                 const std::string& local_identity, const bool implicit) {
  NoteAccepterReach(accept, identity, implicit);
  auto session = CommitRemoteJoin(accept, identity, implicit);
  if (!session) {
    return session.error();
  }
  if (session->has_value() && (*session)->state == CallSessionState::Ended) {
    log().info << "Inbound CallAccept ignored (ended session) call_id=" << accept.call_id << " from=" << identity;
    reports_.Emit(workflow_report::Changed{});
    return {};
  }
  if (session->has_value() && LiveDiagBudget::Shared().Allow(accept.call_id, LiveDiagEvent::Signal)) {
    LiveSignalLine("accept_in", accept.call_id, accept.listen_multiaddrs, util::NowUnixMs() - (*session)->created_at,
                   implicit)
        .Emit();
  }
  live_calls_.AddPeer(accept.call_id, identity);
  alone_since_ms_.erase(accept.call_id);
  // Someone answered the call we placed. (Another invitee accepting while we still ring is not us joining.)
  if (const LiveCall* ours = live_calls_.Find(accept.call_id); ours && ours->State() == LiveCallState::Calling) {
    live_calls_.MarkJoined(accept.call_id);
  }
  // B40: register the accept's listen addrs only for a live session. The relay replays old
  // Accepts on every poll; registering those overwrote the DialBook with stale endpoints.
  if (host_.reach.register_peer_listen && !accept.listen_multiaddrs.empty()) {
    host_.reach.register_peer_listen(identity, accept.listen_multiaddrs);
  }
  // H013: before media starts — the reach reads them (an implicit accept carries none).
  if (host_.reach.note_call_peer_parked_relays && !implicit) {
    host_.reach.note_call_peer_parked_relays(accept.call_id, accept.circuit_parked);
  }
  if (session->has_value()) {
    StartMediaAfterRemoteAccept(accept, identity, local_identity, implicit);
  }
  reports_.Emit(workflow_report::Changed{});
  return {};
}

void CallSessionWorkflow::NoteAccepterReach(const CallAcceptDetail& accept, const std::string& identity,
                                            const bool implicit) {
  if (!accept.libp2p_peer_id.empty()) {
    host_.reach.note_mesh_peer_id_for_relay(identity, accept.libp2p_peer_id);
  }
  // An implicit accept carries no caps / listen addrs: keep what the invite path learned.
  if (implicit) {
    return;
  }
  if (host_.reach.note_caps_for_identity) {
    host_.reach.note_caps_for_identity(identity, accept.caps, accept.listen_multiaddrs);
  }
  if (host_.reach.note_call_peer_caps && accept.caps.present) {
    host_.reach.note_call_peer_caps(accept.call_id, identity, accept.caps);
  }
}

Roe<std::optional<CallSession>> CallSessionWorkflow::CommitRemoteJoin(const CallAcceptDetail& accept,
                                                                      const std::string& identity,
                                                                      const bool implicit) {
  SettlePeerBye(accept.call_id, identity); // a join of its own: an earlier bye does not end it
  CallParticipant participant;
  participant.call_id = accept.call_id;
  participant.identity = identity;
  participant.state = CallParticipantState::Joined;
  participant.media.audio_muted = accept.audio_muted;
  participant.media.video_enabled = accept.video_enabled;
  // After every join this device holds for the call, its own included: the join order is never a tie (V021).
  std::vector<std::optional<int64_t>> stamps_held;
  if (auto joined = call_queries::JoinedParticipants(sessions_, accept.call_id)) {
    for (const CallParticipant& p : *joined) {
      stamps_held.push_back(p.joined_at);
    }
  }
  participant.joined_at = CallSessionLogic::NextJoinStamp(util::NowUnixMs(), stamps_held);
  if (auto saved = WriteParticipant(participant); !saved) {
    return saved.error();
  }
  auto loaded = sessions_.LoadSession(accept.call_id);
  std::optional<CallSession> session = loaded ? *loaded : std::nullopt;
  if (session && session->state != CallSessionState::Ended) {
    session->state = CallSessionLogic::TransitionOnRemoteJoined(session->state);
    // video-voice-choice: a 1:1 remote answered voice-only — narrow the caller's session too.
    // Never widens (missing/true field leaves video_allowed untouched); group-thread calls are out
    // of scope for call-wide narrowing (a per-invitee answer only). Keyed on the call's origin, not
    // the live row count, so a mid-call guest cannot leave the two sides disagreeing.
    if (accept.video_allowed && !*accept.video_allowed && session->video_allowed &&
        CallSessionLogic::VoiceAnswerNarrowsCall(*session)) {
      session->video_allowed = false;
      log().info << "call accept voice-only → video disallowed call_id=" << accept.call_id;
    }
    (void)sessions_.UpsertSession(*session);
  }
  // B30: an implicit accept is not the answer yet — its CallAccept (answer mode) is still on the way.
  (void)sessions_.UpdateInviteStatus(accept.call_id, identity, implicit ? "accepted_implicit" : "accepted");
  return session;
}

void CallSessionWorkflow::StartMediaAfterRemoteAccept(const CallAcceptDetail& accept, const std::string& identity,
                                                      const std::string& local_identity, const bool implicit) {
  GrantCallPeers({identity}); // someone joined a call we are in (the lane's verified sender)
  (void)key_exchange_.SendCurrent(accept.call_id, identity);
  auto joined_after = sessions_.CountJoined(accept.call_id);
  const size_t n_joined = joined_after ? *joined_after : 0;
  if (!implicit) {
    hops_.Planning().NoteAcceptReport(accept.call_id, identity, accept.hop_report);
  }
  CallMedia* call_media = call_media_.Media(accept.call_id);
  const CallMediaPath path =
      call_media ? call_media->DecideOnRemoteAccept(n_joined, identity, live_calls_.Path(accept.call_id))
                 : CallMediaPath::Direct;
  live_calls_.NotePath(accept.call_id, path);
  const bool stays_direct = path == CallMediaPath::Direct;
  if (stays_direct) {
    live_calls_.SetMediaStatus(accept.call_id, CallMediaStatus::DirectConnecting, "ScheduleStartDirect");
    host_.duplex.schedule_start_direct(accept.call_id, identity, true);
  }
  // Prefetch + roster fan-out as the next event, after media kickoff — avoid starving MediaKey/Connect.
  outbox_.Emit(workflow_event::RosterAfterRemoteAccept{accept.call_id, identity, local_identity, followup_epoch_});
}

Roe<void> CallSessionWorkflow::HandleInboundDecline(const std::string& detail_json,
                                                    const std::string& sender_identity) {
  auto decline = CallControlCodec::DecodeDecline(detail_json);
  if (!decline) {
    return decline.error();
  }
  const std::string identity = decline->identity.empty() ? sender_identity : decline->identity;
  CallParticipant participant;
  participant.call_id = decline->call_id;
  participant.identity = identity;
  participant.state = CallParticipantState::Declined;
  (void)WriteParticipant(participant);
  (void)sessions_.UpdateInviteStatus(decline->call_id, identity, "declined");

  // CALLS: Decline clears offerer OutboundCalling / sticky Calling bar. End when no remote
  // remains Joined/Ringing/Invited (typical 1:1). Group multi-invitee keeps the call if others
  // still ring. EndCallLocal → RemoteEnded when lifecycle is bound to this call_id.
  auto local = host_.wire.local_account_identity();
  auto session = sessions_.LoadSession(decline->call_id);
  if (local && session && session->has_value() && (*session)->state != CallSessionState::Ended) {
    bool remote_interest = false;
    auto parts = sessions_.ListParticipants(decline->call_id);
    if (!parts) {
      const bool group = GroupCallWithoutRoster(**session, LivePeerCount(live_calls_, decline->call_id));
      log().warning << "CallDecline: the call's people could not be read call_id=" << decline->call_id
                    << " from=" << identity << (group ? " (a group's: decided later)" : " (1:1: ended)")
                    << " err=" << parts.error().message;
      if (!group) {
        // The only one asked said no: the end, no count needed.
        std::optional<int64_t> duration;
        if ((*session)->created_at > 0) {
          duration = util::NowUnixMs() - (*session)->created_at;
        }
        return EndCallLocal(**session, duration, LiveCallEndReason::DeclinedByPeer);
      }
      // A group's: they are out of the live call now; whether anyone is left to call is decided once readable.
      live_calls_.RemovePeer(decline->call_id, identity);
      DecideLaterUnread(decline->call_id, identity, /*decline=*/true);
      reports_.Emit(workflow_report::Changed{});
      return {};
    }
    for (const CallParticipant& row : *parts) {
      if (row.identity == *local) {
        continue;
      }
      if (row.state == CallParticipantState::Joined || row.state == CallParticipantState::Ringing ||
          row.state == CallParticipantState::Invited) {
        remote_interest = true;
        break;
      }
    }
    if (!remote_interest) {
      std::optional<int64_t> duration;
      if ((*session)->created_at > 0) {
        duration = util::NowUnixMs() - (*session)->created_at;
      }
      return EndCallLocal(**session, duration, LiveCallEndReason::DeclinedByPeer);
    }
    live_calls_.RemovePeer(decline->call_id, identity); // others still in / ringing: the call goes on
  }

  reports_.Emit(workflow_report::Changed{});
  return {};
}

Roe<void> CallSessionWorkflow::HandleInboundLeave(const std::string& detail_json, const std::string& sender_identity,
                                                  const std::string& local_identity) {
  auto leave = CallControlCodec::DecodeLeave(detail_json);
  if (!leave) {
    return leave.error();
  }
  return ParticipantGone(leave->call_id, leave->identity.empty() ? sender_identity : leave->identity, local_identity);
}

void CallSessionWorkflow::NoteParticipantLost(const std::string& call_id, const std::string& identity) {
  auto session = sessions_.LoadSession(call_id);
  auto peer = sessions_.FindParticipant(call_id, identity);
  auto local = host_.wire.local_account_identity();
  if (!session || !session->has_value() || (*session)->state == CallSessionState::Ended || !peer ||
      !peer->has_value() || (*peer)->state != CallParticipantState::Joined || !local || identity == *local) {
    return; // they left meanwhile (or the call is over)
  }
  log().warning << "participant lost connection call_id=" << call_id << " who=" << identity;
  (void)ParticipantGone(call_id, identity, *local);
}

Roe<void> CallSessionWorkflow::ParticipantGone(const std::string& call_id, const std::string& identity,
                                               const std::string& local_identity) {
  SettlePeerBye(call_id, identity);
  if (identity != local_identity) {
    if (CallMedia* call = call_media_.Find(call_id)) {
      call->OnParticipantGone(identity); // their stream goes from the hop and the engine (V067), however they left
    }
  }
  CallParticipant participant;
  participant.call_id = call_id;
  participant.identity = identity;
  participant.state = CallParticipantState::Left;
  participant.left_at = util::NowUnixMs();
  (void)WriteParticipant(participant);
  auto session = sessions_.LoadSession(call_id);
  // B24: relay inbox replays old call-control; an ended call's Leave must not re-run EndCallLocal
  // (which stops whatever media a newer call is using).
  if (session && session->has_value() && (*session)->state == CallSessionState::Ended) {
    log().info << "Inbound CallLeave ignored (ended session) call_id=" << call_id << " from=" << identity;
    return {};
  }
  if (identity == local_identity) {
    // Ejected after failed soft-migrate (or remote Leave for us): clear local chrome/media.
    if (CallMedia* call = call_media_.Find(call_id)) {
      call->ClearSfuAttachWait();
    }
    if (session && session->has_value() && (*session)->state != CallSessionState::Ended) {
      std::optional<int64_t> duration;
      if ((*session)->created_at > 0) {
        duration = util::NowUnixMs() - (*session)->created_at;
      }
      return EndCallLocal(**session, duration, LiveCallEndReason::RemoteEnded);
    }
    call_media_.StopMedia(call_id);
    reports_.Emit(workflow_report::Changed{});
    return {};
  }
  if (session && session->has_value()) {
    auto rows = sessions_.ListParticipants(call_id);
    if (!rows) {
      const bool group = GroupCallWithoutRoster(**session, LivePeerCount(live_calls_, call_id));
      log().warning << "a participant left but the call's people could not be read call_id=" << call_id
                    << " who=" << identity << (group ? " (a group's: decided later)" : " (1:1: ended)")
                    << " err=" << rows.error().message;
      if (!group) {
        // 1:1: its one peer is gone — the end, as ever; no count needed.
        std::optional<int64_t> duration;
        if ((*session)->created_at > 0) {
          duration = util::NowUnixMs() - (*session)->created_at;
        }
        return EndCallLocal(**session, duration, LiveCallEndReason::RemoteEnded);
      }
      // A group's call goes on without them now (a group call never ends on a peer's leave while this device is in
      // it); who is left — the alone wait, the media key's rotation — is decided once readable, or from the live call.
      live_calls_.RemovePeer(call_id, identity);
      DecideLaterUnread(call_id, identity, /*decline=*/false);
      reports_.Emit(workflow_report::Changed{});
      return {};
    }
    const size_t remaining = static_cast<size_t>(std::count_if(
        rows->begin(), rows->end(), [](const CallParticipant& p) { return p.state == CallParticipantState::Joined; }));
    const bool group = CallSessionLogic::IsGroupCall(**session, rows->size());
    const CallSessionState next = CallSessionLogic::TransitionOnLeave((*session)->state, remaining, group);
    if (group && next != CallSessionState::Ended && remaining == 1 &&
        call_queries::JoinedRemoteIdentities(sessions_, call_id, local_identity).empty()) {
      alone_since_ms_[call_id] = util::MonotonicNowMs(); // V053: waiting for others, for a while
      log().info << "Alone in group call call_id=" << call_id;
    }
    if (next == CallSessionState::Ended) {
      std::optional<int64_t> duration;
      if ((*session)->created_at > 0) {
        duration = util::NowUnixMs() - (*session)->created_at;
      }
      return EndCallLocal(**session, duration, LiveCallEndReason::RemoteEnded);
    }
    live_calls_.RemovePeer(call_id, identity); // a group call goes on without them
    (*session)->state = next;
    (void)sessions_.UpsertSession(**session);
    (void)MaybeRotateMediaKey(call_id, identity);
  }
  reports_.Emit(workflow_report::Changed{});
  return {};
}

void CallSessionWorkflow::NotePeerEndedCall(const std::string& call_id, const std::string& peer) {
  std::string who = peer;
  if (who.rfind("account:", 0) != 0) {
    // The 1:1 path may only know the peer's mesh PeerId: the call's sole peer is who said bye.
    if (const LiveCall* call = live_calls_.Find(call_id); call && call->SolePeer()) {
      who = *call->SolePeer();
    }
  }
  if (who.empty()) {
    return;
  }
  log().info << "the peer ended the call on its device; waiting for its leave call_id=" << call_id << " peer=" << who;
  const uint64_t bye = ++last_peer_bye_;
  pending_peer_byes_[PeerByeKey(call_id, who)] = bye;
  (void)outbox_.After(peer_bye_leave_grace_, workflow_event::PeerByeGraceOver{call_id, who, followup_epoch_, bye});
}

void CallSessionWorkflow::EndPeerByeGraceForTest(const std::string& call_id, const std::string& peer,
                                                 const uint64_t bye) {
  (void)outbox_.After(std::chrono::milliseconds(0),
                      workflow_event::PeerByeGraceOver{call_id, peer, followup_epoch_, bye});
}

void CallSessionWorkflow::SettlePeerBye(const std::string& call_id, const std::string& peer) {
  pending_peer_byes_.erase(PeerByeKey(call_id, peer));
}

void CallSessionWorkflow::EndForPeerBye(const workflow_event::PeerByeGraceOver& over) {
  const auto pending = pending_peer_byes_.find(PeerByeKey(over.call_id, over.peer));
  if (pending == pending_peer_byes_.end() || pending->second != over.bye) {
    return; // the peer left (or left and joined again) since its bye: that join is not this bye's
  }
  pending_peer_byes_.erase(pending);
  auto session = sessions_.LoadSession(over.call_id);
  auto peer = sessions_.FindParticipant(over.call_id, over.peer);
  auto local =
      host_.wire.local_account_identity ? host_.wire.local_account_identity() : Roe<std::string>(std::string());
  if (!session || !session->has_value() || (*session)->state == CallSessionState::Ended || !peer ||
      !peer->has_value() || (*peer)->state != CallParticipantState::Joined || !local) {
    return; // its call_leave came (or the call ended some other way)
  }
  log().info << "no leave followed the peer's bye: taking it as the leave call_id=" << over.call_id
             << " peer=" << over.peer;
  (void)ParticipantGone(over.call_id, over.peer, *local);
}

Roe<void> CallSessionWorkflow::HandleInboundRoster(const std::string& detail_json, const std::string& sender_identity) {
  auto roster = CallControlCodec::DecodeRoster(detail_json);
  if (!roster) {
    return roster.error();
  }
  auto local =
      host_.wire.local_account_identity ? host_.wire.local_account_identity() : Roe<std::string>(std::string());
  if (auto session = sessions_.LoadSession(roster->call_id); session && session->has_value()) {
    DropRefusedGuests(**session, roster->participants, local ? *local : std::string());
  }
  if (auto applied = ApplyCallRosterToStore(sessions_, *roster, local ? *local : std::string()); !applied) {
    TellMediaWhoIsIn(roster->call_id); // rows it wrote before the error count too
    return applied.error();
  }
  TellMediaWhoIsIn(roster->call_id);
  // Someone who joined a call we are in says so itself: it gets our grant. Only the sender — a roster's other names
  // are its word about third parties, which grants nobody.
  if (local && !sender_identity.empty() && sender_identity != *local) {
    const auto joined_in = [&roster](const std::string& who) {
      return std::any_of(roster->participants.begin(), roster->participants.end(), [&who](const CallRosterEntry& e) {
        return e.identity == who && e.state == CallParticipantState::Joined;
      });
    };
    if (joined_in(sender_identity) && joined_in(*local)) {
      GrantCallPeers({sender_identity});
    }
  }
  // Mid-call invite: CallAccept only reaches the inviter; initiator SoftMigrates when roster
  // shows N≥3 (V021 sticky initiator / V022 payer).
  if (auto joined = sessions_.CountJoined(roster->call_id); joined) {
    if (CallMedia* call = call_media_.Media(roster->call_id)) {
      call->OnJoinedCountObserved(*joined);
    }
  }
  reports_.Emit(workflow_report::Changed{});
  return {};
}

Roe<void> CallSessionWorkflow::HandleInboundSfuAttach(const std::string& detail_json,
                                                      const std::string& sender_identity) {
  auto attach = CallControlCodec::DecodeSfuAttach(detail_json);
  if (!attach) {
    return attach.error();
  }
  if (CallMedia* call = call_media_.Media(attach->call_id)) {
    (void)call->OnInboundSfuAttach(*attach, sender_identity);
  }
  reports_.Emit(workflow_report::Changed{});
  return {};
}

Roe<void> CallSessionWorkflow::HandleInboundSfuAttachFailed(const std::string& detail_json,
                                                            const std::string& sender_identity) {
  auto failed = CallControlCodec::DecodeSfuAttachFailed(detail_json);
  if (!failed) {
    return failed.error();
  }
  if (failed->identity.empty()) {
    failed->identity = sender_identity;
  }
  if (CallMedia* call = call_media_.Find(failed->call_id)) {
    call->OnInboundSfuAttachFailed(*failed);
  }
  reports_.Emit(workflow_report::Changed{});
  return {};
}

Roe<void> CallSessionWorkflow::HandleInboundHopRefuse(const std::string& detail_json) {
  auto refused = CallControlCodec::DecodeHopRefuse(detail_json);
  if (!refused) {
    return refused.error();
  }
  if (CallMedia* call = call_media_.Find(refused->call_id)) {
    call->OnInboundHopRefuse(*refused);
  }
  reports_.Emit(workflow_report::Changed{});
  return {};
}

Roe<void> CallSessionWorkflow::HandleInboundVideoRefresh(const std::string& detail_json,
                                                         const std::string& sender_identity) {
  auto refresh = CallControlCodec::DecodeVideoRefresh(detail_json);
  if (!refresh) {
    return refresh.error();
  }
  auto local = host_.wire.local_account_identity();
  if (!local) {
    return local.error();
  }
  bool sender_joined = false;
  if (auto participants = sessions_.ListParticipants(refresh->call_id); participants) {
    for (const CallParticipant& p : *participants) {
      if (p.identity == sender_identity && p.state == CallParticipantState::Joined) {
        sender_joined = true;
        break;
      }
    }
  }
  if (!CallSessionLogic::ShouldHonorInboundVideoRefresh(refresh->call_id, refresh->identity, sender_identity, *local,
                                                        call_media_.MediaRunningCallId(), sender_joined)) {
    return {};
  }
  if (CallMedia* call_media = call_media_.Media(refresh->call_id)) {
    call_media->RequestKeyframe();
  }
  return {};
}

Roe<void> CallSessionWorkflow::StopRingingAnsweredElsewhere(const std::string& call_id,
                                                            const std::string& local_identity) {
  auto session = sessions_.LoadSession(call_id);
  if (!session || !session->has_value()) {
    return {};
  }
  const LiveCall* live = live_calls_.Find(call_id);
  if (!live || live->State() != LiveCallState::Ringing) {
    return {}; // not ringing here (taken here too, or already over): nothing to stop
  }
  (void)sessions_.UpdateInviteStatus(call_id, local_identity, "expired");
  log().info << "call answered on another of our devices: ringing stopped call_id=" << call_id;
  return EndCallLocal(**session, std::nullopt, LiveCallEndReason::AnsweredElsewhere);
}

Roe<void> CallSessionWorkflow::HandleInboundEnded(const std::string& detail_json, const std::string& sender_identity,
                                                  const std::string& local_identity) {
  auto ended = CallControlCodec::DecodeEnded(detail_json);
  if (!ended) {
    return ended.error();
  }
  if (auto rows = sessions_.ListParticipants(ended->call_id);
      rows && !CallSessionLogic::CallEndedStands(*rows, sender_identity, local_identity)) {
    log().info << "call_ended from " << sender_identity << ", no longer in call_id=" << ended->call_id
               << ", while others are: the call goes on";
    return {};
  }
  (void)sessions_.UpdateInviteStatus(ended->call_id, local_identity, "expired");
  MarkEveryoneLeft(ended->call_id, local_identity); // V053: over — no longer joinable
  join_requested_until_ms_.erase(ended->call_id);
  auto session = sessions_.LoadSession(ended->call_id);
  if (session && session->has_value() && (*session)->state != CallSessionState::Ended) {
    return EndCallLocal(**session, ended->duration_ms, LiveCallEndReason::RemoteEnded);
  }
  reports_.Emit(workflow_report::Changed{});
  return {};
}

bool CallSessionWorkflow::IsGroupCall(const CallSession& session) const {
  auto participants = sessions_.ListParticipants(session.call_id);
  return CallSessionLogic::IsGroupCall(session, participants ? participants->size() : 0);
}

void CallSessionWorkflow::SendToEveryoneOffered(const std::string& call_id, const CallControlType type,
                                                const std::string& detail_json, const std::string& display,
                                                const std::string& local_identity) {
  auto participants = sessions_.ListParticipants(call_id);
  if (!participants || !host_.wire.send_to_each) {
    return;
  }
  std::vector<std::string> peers;
  for (const CallParticipant& row : *participants) {
    if (!row.identity.empty() && row.identity != local_identity) {
      peers.push_back(row.identity);
    }
  }
  host_.wire.send_to_each(peers, type, detail_json, display);
}

void CallSessionWorkflow::MarkEveryoneLeft(const std::string& call_id, const std::string& local_identity) {
  auto participants = sessions_.ListParticipants(call_id);
  if (!participants) {
    return;
  }
  for (CallParticipant row : *participants) {
    if (row.identity == local_identity || row.state != CallParticipantState::Joined) {
      continue;
    }
    row.state = CallParticipantState::Left;
    row.left_at = util::NowUnixMs();
    (void)WriteParticipant(row);
  }
}

Roe<CallSession> CallSessionWorkflow::JoinCall(const std::string& call_id) {
  auto local = host_.wire.local_account_identity();
  if (!local) {
    return local.error();
  }
  auto session = sessions_.LoadSession(call_id);
  if (!session || !session->has_value() || !(*session)->origin_group_id) {
    return Error("Not a group call this device knows");
  }
  // V062 4: a guest's device holds no roster for the group, so a guest who left does not ask to rejoin either.
  if (!reads_.InGroup(*(*session)->origin_group_id, *local)) {
    return Error("You are no longer in this group");
  }
  if (!call_queries::JoinableGroupCall(sessions_, *(*session)->origin_group_id, *local, util::NowUnixMs())) {
    return Error("That call has ended");
  }
  if (auto cleared = LeaveCallIfActiveExcept(call_id); !cleared) {
    return cleared.error();
  }
  if (auto sent = SendJoinRequest(call_id, *local); !sent) {
    return sent.error();
  }
  return **session;
}

Roe<void> CallSessionWorkflow::SendJoinRequest(const std::string& call_id, const std::string& local_identity) {
  CallJoinRequestDetail request;
  request.call_id = call_id;
  request.identity = local_identity;
  auto detail = CallControlCodec::EncodeJoinRequest(request);
  if (!detail) {
    return detail.error();
  }
  // The earliest joiner still in it answers with a fresh invite (the roster, hop and key it has now).
  join_requested_until_ms_[call_id] = util::MonotonicNowMs() + CallSessionLogic::kJoinRequestTimeoutMs;
  join_any_retry_sent_.erase(call_id);
  SendToEveryoneOffered(call_id, CallControlType::CallJoinRequest, *detail, "Joining the call", local_identity);
  log().info << "Join requested call_id=" << call_id;
  return {};
}

Roe<void> CallSessionWorkflow::RejoinCall(const std::string& call_id) {
  auto local = host_.wire.local_account_identity();
  if (!local) {
    return local.error();
  }
  auto session = sessions_.LoadSession(call_id);
  if (!session || !session->has_value() || (*session)->state == CallSessionState::Ended ||
      !(*session)->origin_group_id || !StillInCall(call_id)) {
    return Error("Not a group call this device is in");
  }
  // V062 4: a guest's device holds no roster for the group and asks nobody back in (the others take it as gone).
  if (!reads_.InGroup(*(*session)->origin_group_id, *local)) {
    return Error("You are no longer in this group");
  }
  rejoining_in_place_.insert(call_id);
  log().info << "Asking back into call_id=" << call_id << " (cut off: the others took this device as gone)";
  return SendJoinRequest(call_id, *local);
}

bool CallSessionWorkflow::AnswersRejoin(const CallInviteDetail& invite, const std::string& sender_identity) const {
  if (!rejoining_in_place_.contains(invite.call_id) || !join_requested_until_ms_.contains(invite.call_id)) {
    return false;
  }
  if (!invite.inviter_identity.empty() && invite.inviter_identity != sender_identity) {
    return false; // PB-054: never ends our part (ShouldIgnoreInvite drops it)
  }
  auto session = sessions_.LoadSession(invite.call_id);
  if (!session || !session->has_value() || !(*session)->origin_group_id ||
      invite.origin_group_id != (*session)->origin_group_id) {
    return false;
  }
  return !KnownOutOfGroup(*(*session)->origin_group_id, sender_identity);
}

void CallSessionWorkflow::EndOurPartToRejoin(const std::string& call_id, const std::string& local_identity) {
  rejoining_in_place_.erase(call_id); // the ask stays (join_requested_until_ms_): the invite is its answer
  auto session = sessions_.LoadSession(call_id);
  if (!session || !session->has_value() || (*session)->state == CallSessionState::Ended) {
    return;
  }
  log().info << "Rejoining call_id=" << call_id << ": this device's part ends here, the invite takes it back in";
  CallParticipant self;
  self.call_id = call_id;
  self.identity = local_identity;
  self.state = CallParticipantState::Left;
  self.left_at = util::NowUnixMs();
  (void)WriteParticipant(self);
  alone_since_ms_.erase(call_id);
  media_key_resends_.erase(call_id);
  unread_roster_.erase(call_id);
  alone_unread_reads_.erase(call_id);
  // No call_leave, no call_ended: the others took us as gone already, and the call goes on for them.
  (void)EndCallLocal(**session, std::nullopt, LiveCallEndReason::Rejoining);
}

void CallSessionWorkflow::DropRejoin(const std::string& call_id) {
  if (rejoining_in_place_.erase(call_id) > 0) {
    join_requested_until_ms_.erase(call_id); // an answer that comes now must not take us back in
    join_any_retry_sent_.erase(call_id);
  }
}

Roe<void> CallSessionWorkflow::HandleInboundJoinRequest(const std::string& detail_json,
                                                        const std::string& sender_identity,
                                                        const std::string& local_identity) {
  auto request = CallControlCodec::DecodeJoinRequest(detail_json);
  if (!request) {
    return request.error();
  }
  if (!request->identity.empty() && request->identity != sender_identity) {
    return {};
  }
  if (auto call = sessions_.LoadSession(request->call_id);
      call && call->has_value() && (*call)->origin_group_id &&
      !reads_.InGroup(*(*call)->origin_group_id, sender_identity)) {
    // V062 4: a guest who left asks in vain too (not in the group); a guest's own device holds no roster and lets
    // nobody in this way.
    log().info << "Join request dropped (not in the group) call_id=" << request->call_id << " from=" << sender_identity;
    return {};
  }
  // Only someone in the call can let them in (it has the key, the roster and the hop).
  auto self = sessions_.FindParticipant(request->call_id, local_identity);
  auto session = sessions_.LoadSession(request->call_id);
  if (!self || !self->has_value() || (*self)->state != CallParticipantState::Joined || !session ||
      !session->has_value() || (*session)->state == CallSessionState::Ended) {
    return {};
  }
  if (auto existing = sessions_.FindParticipant(request->call_id, sender_identity);
      existing && existing->has_value() && (*existing)->state == CallParticipantState::Joined) {
    return {}; // already in
  }
  // One answer: two invites would leave the joiner's accept with one inviter while the other
  // (maybe the hop picker) waits for it. The earliest joiner answers — it picks the hop.
  if (!request->any && !call_queries::IsStickyInitiator(sessions_, request->call_id, local_identity)) {
    return {};
  }
  log().info << "Join request call_id=" << request->call_id << " from=" << sender_identity << " — inviting";
  return InviteParticipant(request->call_id, sender_identity, {}, /*reply_to_join=*/true);
}

bool CallSessionWorkflow::ChecksGuests(const CallSession& session) const {
  return session.origin_group_id && !session.origin_group_id->empty() && static_cast<bool>(host_.wire.group_standing);
}

std::optional<CallGroupStanding> CallSessionWorkflow::StandingIn(const CallSession& session,
                                                                 const std::string& account) const {
  if (!ChecksGuests(session)) {
    return std::nullopt;
  }
  return host_.wire.group_standing(*session.origin_group_id, account);
}

CallAddVerdict CallSessionWorkflow::DecideAdd(const CallSession& session, const std::string& local_identity,
                                              const std::string& invitee) const {
  if (!ChecksGuests(session)) {
    return CallAddVerdict::Plain; // no group, or nothing to check by (tools, tests)
  }
  // This device came as a guest when its own row names who brought it (the guest invite left it so, V062 1).
  auto self_row = sessions_.FindParticipant(session.call_id, local_identity);
  const bool came_as_guest = self_row && self_row->has_value() && !(*self_row)->brought_by.empty();
  return DecideCallAdd(true, StandingIn(session, local_identity), came_as_guest, StandingIn(session, invitee));
}

void CallSessionWorkflow::DropRefusedGuests(const CallSession& session, std::vector<CallRosterEntry>& entries,
                                            const std::string& local_identity) const {
  if (!ChecksGuests(session)) {
    return;
  }
  std::erase_if(entries, [&](const CallRosterEntry& entry) {
    if (entry.identity.empty() || entry.identity == local_identity) {
      return false;
    }
    const std::optional<CallGroupStanding> bringer =
        entry.brought_by.empty() ? std::nullopt : StandingIn(session, entry.brought_by);
    if (TakesCallRosterEntry(StandingIn(session, entry.identity), entry.brought_by, bringer)) {
      return false;
    }
    log().info << "Roster entry dropped (guest not brought by a member allowed to) call_id=" << session.call_id
               << " who=" << entry.identity << " brought_by=" << entry.brought_by;
    return true;
  });
}

Roe<void> CallSessionWorkflow::RemoveFromCall(const std::string& call_id, const std::string& identity) {
  auto local = host_.wire.local_account_identity();
  if (!local) {
    return local.error();
  }
  auto session = sessions_.LoadSession(call_id);
  if (!session || !session->has_value() || (*session)->state == CallSessionState::Ended) {
    return Error("Call has ended");
  }
  if (!ChecksGuests(**session) || identity == *local) {
    return Error("Nobody can be removed from this call"); // V062 6: calls with no group
  }
  const auto target = StandingIn(**session, identity);
  if (!MayRemoveFromCall(true, StandingIn(**session, *local), target)) {
    return Error(target && target->member ? "Members aren't removed from a call: remove them from the group"
                                          : "Only the group's owner and admins can remove a guest");
  }
  auto row = sessions_.FindParticipant(call_id, identity);
  if (!row || !row->has_value() || (*row)->state == CallParticipantState::Left ||
      (*row)->state == CallParticipantState::Declined || (*row)->state == CallParticipantState::Missed) {
    return Error("They are not in this call");
  }
  auto detail = CallControlCodec::EncodeRemove({call_id, identity});
  if (!detail) {
    return detail.error();
  }
  // Everyone still in it or ringing, the guest too: each checks it, and takes it as the guest's leave.
  std::vector<std::string> peers;
  if (auto participants = sessions_.ListParticipants(call_id); participants) {
    for (const CallParticipant& p : *participants) {
      if (p.identity != *local &&
          (p.state == CallParticipantState::Joined || p.state == CallParticipantState::Ringing ||
           p.state == CallParticipantState::Invited)) {
        peers.push_back(p.identity);
      }
    }
  }
  if (host_.wire.send_to_each) {
    host_.wire.send_to_each(peers, CallControlType::CallRemove, *detail, "Removed from the call");
  }
  log().info << "Guest removed from the call call_id=" << call_id << " who=" << identity;
  return ParticipantGone(call_id, identity, *local);
}

Roe<void> CallSessionWorkflow::HandleInboundRemove(const std::string& detail_json, const std::string& sender_identity,
                                                   const std::string& local_identity) {
  auto remove = CallControlCodec::DecodeRemove(detail_json);
  if (!remove) {
    return remove.error();
  }
  auto session = sessions_.LoadSession(remove->call_id);
  if (!session || !session->has_value() || (*session)->state == CallSessionState::Ended) {
    return {};
  }
  auto row = sessions_.FindParticipant(remove->call_id, remove->identity);
  CallRemoveCheck check;
  check.group_call = (*session)->origin_group_id && !(*session)->origin_group_id->empty();
  check.names_local = remove->identity == local_identity;
  check.sender = StandingIn(**session, sender_identity);
  check.target = StandingIn(**session, remove->identity);
  check.target_labelled_guest = row && row->has_value() && !(*row)->brought_by.empty();
  switch (DecideCallRemove(check)) {
    case CallRemoveVerdict::Refused:
      log().info << "call_remove refused call_id=" << remove->call_id << " who=" << remove->identity
                 << " from=" << sender_identity;
      return {};
    case CallRemoveVerdict::Leave: {
      log().info << "Removed from the call by " << sender_identity << " — leaving call_id=" << remove->call_id;
      const LiveCall* call = live_calls_.Find(remove->call_id);
      if (call && call->State() == LiveCallState::Ringing) {
        (void)DeclineInvite(remove->call_id);
      } else {
        (void)LeaveCall(remove->call_id, LiveCallEndReason::LocalLeave);
      }
      reports_.Emit(workflow_report::Notice{Localized("call.notice.removed"), "call.notice.removed"});
      return {};
    }
    case CallRemoveVerdict::Remove:
      break;
  }
  if (!row || !row->has_value() || (*row)->state == CallParticipantState::Left ||
      (*row)->state == CallParticipantState::Declined || (*row)->state == CallParticipantState::Missed) {
    return {};
  }
  log().info << "Guest removed from the call call_id=" << remove->call_id << " who=" << remove->identity
             << " by=" << sender_identity;
  return ParticipantGone(remove->call_id, remove->identity, local_identity);
}

bool CallSessionWorkflow::KnownOutOfGroup(const std::string& group_id, const std::string& identity) const {
  if (!host_.wire.group_members) {
    return false;
  }
  auto members = host_.wire.group_members(group_id);
  return members.has_value() && members->count(identity) == 0; // an unknown roster (nullopt) refuses nobody
}

void CallSessionWorkflow::OnGroupMembersGone(const std::string& group_id, const std::optional<std::string>& identity) {
  auto local = host_.wire.local_account_identity();
  if (!local) {
    return;
  }
  std::vector<std::string> calls;
  if (const LiveCall* active = live_calls_.Active()) {
    calls.push_back(active->Id());
  }
  for (const LiveCall* ring : live_calls_.Ringing()) {
    calls.push_back(ring->Id());
  }
  for (const std::string& call_id : calls) {
    auto session = sessions_.LoadSession(call_id);
    if (!session || !session->has_value() || (*session)->origin_group_id != group_id) {
      continue;
    }
    if (!identity || *identity == *local) {
      log().info << "No longer in the group — leaving its call call_id=" << call_id;
      const LiveCall* call = live_calls_.Find(call_id);
      if (call && call->State() == LiveCallState::Ringing) {
        (void)DeclineInvite(call_id);
      } else {
        (void)LeaveCall(call_id, LiveCallEndReason::LocalLeave);
      }
      reports_.Emit(workflow_report::Notice{Localized("call.notice.left_group"), "call.notice.left_group"});
      continue;
    }
    auto row = sessions_.FindParticipant(call_id, *identity);
    if (!row || !row->has_value() || (*row)->state == CallParticipantState::Left ||
        (*row)->state == CallParticipantState::Declined || (*row)->state == CallParticipantState::Missed) {
      continue;
    }
    log().info << "Out of the group — out of its call call_id=" << call_id << " who=" << *identity;
    (void)ParticipantGone(call_id, *identity, *local);
  }
}

int64_t CallSessionWorkflow::AloneUntilMs(const std::string& call_id) const {
  auto it = alone_since_ms_.find(call_id);
  return it == alone_since_ms_.end() ? 0 : it->second + CallSessionLogic::kAloneInGroupCallMs;
}

void CallSessionWorkflow::DecideLaterUnread(const std::string& call_id, const std::string& identity,
                                            const bool decline) {
  UnreadRosterDecision& pending = unread_roster_[call_id];
  pending.leavers.push_back(identity);
  pending.decline = pending.decline || decline;
  pending.left = pending.left || !decline;
  pending.next_try_ms = util::MonotonicNowMs() + unread_roster_retry_ms_;
}

void CallSessionWorkflow::ResolveUnreadRosters(const std::string& local_identity, const int64_t mono_ms) {
  const int64_t now = util::NowUnixMs(); // the calls' durations, from their stored created_at
  std::vector<std::pair<std::string, UnreadRosterDecision>> due;
  for (auto it = unread_roster_.begin(); it != unread_roster_.end();) {
    if (mono_ms < it->second.next_try_ms) {
      ++it;
      continue;
    }
    due.emplace_back(it->first, it->second);
    it = unread_roster_.erase(it);
  }
  for (auto& [call_id, pending] : due) {
    auto session = sessions_.LoadSession(call_id);
    const LiveCall* live = live_calls_.Find(call_id);
    if (!session || !session->has_value() || (*session)->state == CallSessionState::Ended || !live || !live->IsOpen()) {
      continue; // over some other way
    }
    auto rows = sessions_.ListParticipants(call_id);
    std::vector<std::string> remaining; // joined, this device included
    bool remote_interest = false;       // a remote joined, ringing or invited (what a decline asks)
    if (rows) {
      for (const CallParticipant& row : *rows) {
        if (row.state == CallParticipantState::Joined) {
          remaining.push_back(row.identity);
        }
        if (row.identity != local_identity &&
            (row.state == CallParticipantState::Joined || row.state == CallParticipantState::Ringing ||
             row.state == CallParticipantState::Invited)) {
          remote_interest = true;
        }
      }
    } else if (++pending.failed_reads < kUnreadRosterMaxReads) {
      log().warning << "group call's people still unreadable; asking again call_id=" << call_id
                    << " reads=" << pending.failed_reads << " err=" << rows.error().message;
      pending.next_try_ms = mono_ms + unread_roster_retry_ms_;
      unread_roster_[call_id] = std::move(pending);
      continue;
    } else {
      // Unreadable for good: the live call's peers (each leave and decline took its peer out) and this device.
      remaining = live->Peers();
      remaining.push_back(local_identity);
      remote_interest = !live->Peers().empty();
      log().warning << "group call's people unreadable after " << pending.failed_reads
                    << " reads; deciding from the live call's " << live->Peers().size()
                    << " peer(s) call_id=" << call_id << " err=" << rows.error().message;
    }
    const bool remote_joined = std::any_of(remaining.begin(), remaining.end(), [&](const std::string& who) {
      return !who.empty() && who != local_identity;
    });
    if (pending.decline && !pending.left && !remote_interest) {
      std::optional<int64_t> duration;
      if ((*session)->created_at > 0) {
        duration = now - (*session)->created_at;
      }
      (void)EndCallLocal(**session, duration, LiveCallEndReason::DeclinedByPeer); // nobody left to call
      continue;
    }
    if (pending.left) {
      const CallSessionState next = CallSessionLogic::TransitionOnLeave((*session)->state, remaining.size(), true);
      if (next == CallSessionState::Ended) {
        std::optional<int64_t> duration;
        if ((*session)->created_at > 0) {
          duration = now - (*session)->created_at;
        }
        (void)EndCallLocal(**session, duration, LiveCallEndReason::RemoteEnded);
        continue;
      }
      if (!remote_joined && !alone_since_ms_.contains(call_id)) {
        alone_since_ms_[call_id] = mono_ms; // V053: waiting for others, for a while
        log().info << "Alone in group call call_id=" << call_id;
      }
      (*session)->state = next;
      (void)sessions_.UpsertSession(**session);
      // A member who left must not keep a working key: the coordinator among those left rotates it.
      (void)RotateMediaKeyAmong(call_id, remaining);
    }
    reports_.Emit(workflow_report::Changed{});
  }
}

void CallSessionWorkflow::SweepJoinsAndAloneCalls(const std::string& local_identity, const int64_t mono_ms) {
  ResendRotatedMediaKeys(local_identity, mono_ms);
  ResolveUnreadRosters(local_identity, mono_ms);
  for (auto it = join_requested_until_ms_.begin(); it != join_requested_until_ms_.end();) {
    if (mono_ms < it->second) {
      // Halfway with no answer (our view of who joined first may be stale): anyone in it may answer.
      if (mono_ms >= it->second - CallSessionLogic::kJoinRequestTimeoutMs / 2 &&
          join_any_retry_sent_.insert(it->first).second) {
        CallJoinRequestDetail again;
        again.call_id = it->first;
        again.identity = local_identity;
        again.any = true;
        if (auto detail = CallControlCodec::EncodeJoinRequest(again)) {
          SendToEveryoneOffered(it->first, CallControlType::CallJoinRequest, *detail, "Joining the call",
                                local_identity);
        }
      }
      ++it;
      continue;
    }
    if (rejoining_in_place_.erase(it->first) > 0) {
      // V067 8: still in the call; its group path decides what no answer means (ask again, wait alone, or leave).
      log().info << "Ask back into call_id=" << it->first << " unanswered";
      join_any_retry_sent_.erase(it->first);
      it = join_requested_until_ms_.erase(it);
      continue;
    }
    // Nobody in the call answered: it is over (or no one left in it can reach us).
    log().info << "Join request unanswered call_id=" << it->first << " — the call has ended";
    MarkEveryoneLeft(it->first, local_identity);
    reports_.Emit(workflow_report::Notice{Localized("call.notice.call_ended"), "call.notice.call_ended"});
    it = join_requested_until_ms_.erase(it);
    reports_.Emit(workflow_report::Changed{});
  }
  const bool slept = last_alone_sweep_ms_ > 0 && mono_ms - last_alone_sweep_ms_ > CallSessionLogic::kAppSleptGapMs;
  last_alone_sweep_ms_ = mono_ms;
  for (auto it = alone_since_ms_.begin(); it != alone_since_ms_.end();) {
    // Asleep (backgrounded): the wait starts over. (Someone ringing is not waited on: an offer nobody
    // answers stays Invited with no end, and the wait is longer than a ring anyway.)
    if (slept) {
      it->second = mono_ms;
    }
    if (mono_ms - it->second < CallSessionLogic::kAloneInGroupCallMs) {
      ++it;
      continue;
    }
    const std::string call_id = it->first;
    auto joined = call_queries::JoinedParticipants(sessions_, call_id);
    bool others = false;
    if (joined) {
      alone_unread_reads_.erase(call_id);
      others = std::any_of(joined->begin(), joined->end(), [&](const CallParticipant& p) {
        return !p.identity.empty() && p.identity != local_identity;
      });
    } else if (++alone_unread_reads_[call_id] < kUnreadRosterMaxReads) {
      // A failed read is not "nobody else": looked at again in a second (DEV/PLAN-call-ui-never-detached.md, B199).
      log().warning << "Alone in group call: the call's people could not be read; asking again call_id=" << call_id
                    << " err=" << joined.error().message;
      it->second = mono_ms - CallSessionLogic::kAloneInGroupCallMs + unread_roster_retry_ms_;
      ++it;
      continue;
    } else {
      // Still unreadable: the live call's own peers decide (each leave and decline took its peer out of it).
      alone_unread_reads_.erase(call_id);
      others = LivePeerCount(live_calls_, call_id) > 0;
      log().warning << "Alone in group call: the call's people still unreadable; the live call has "
                    << LivePeerCount(live_calls_, call_id) << " peer(s) call_id=" << call_id
                    << " err=" << joined.error().message;
    }
    it = alone_since_ms_.erase(it);
    if (!others) {
      log().info << "Alone in group call for " << CallSessionLogic::kAloneInGroupCallMs / 1000
                 << " s — leaving call_id=" << call_id;
      (void)LeaveCall(call_id, LiveCallEndReason::LocalLeave);
    }
  }
}

void CallSessionWorkflow::RecordMissedGroupCall(const CallInviteDetail& invite, const std::string& sender_identity,
                                                const std::string& local_identity, const int64_t created_at) {
  if (auto known = sessions_.LoadSession(invite.call_id); known && known->has_value()) {
    return; // already recorded (a replay)
  }
  const std::string inviter = invite.inviter_identity.empty() ? sender_identity : invite.inviter_identity;
  CallSession session;
  session.call_id = invite.call_id;
  session.initiator_identity = inviter;
  session.origin_group_id = invite.origin_group_id;
  if (host_.wire.resolve_call_thread) {
    session.origin_thread_id = host_.wire.resolve_call_thread(inviter, invite.origin_group_id);
  }
  session.media_mode = invite.media_mode;
  session.video_allowed = invite.video_allowed;
  session.state = CallSessionState::Ended; // nothing rings; the group's thread offers Join
  session.created_at = created_at;
  session.ended_at = created_at;
  session.media_epoch = invite.media_epoch > 0 ? invite.media_epoch : 1;
  if (!sessions_.UpsertSession(session)) {
    return;
  }
  SeedInviteRoster(invite, inviter, session, local_identity);
  CallParticipant self;
  self.call_id = invite.call_id;
  self.identity = local_identity;
  self.state = CallParticipantState::Missed;
  (void)WriteParticipant(self);
  log().info << "Missed group call recorded (joinable while it lasts) call_id=" << invite.call_id;
  ReportMissedGroupRing(session); // too late to ring is still unanswered and undeclined
  reports_.Emit(workflow_report::Changed{});
}

} // namespace pbr
