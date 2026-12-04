#pragma once

#include "lib/pricing/PricingTypes.h"
#include "common/live/LiveHealth.h"
#include "lib/calls/CallGuests.h"
#include "lib/calls/CallTypes.h"
#include "common/Error.h"
#include "lib/calls/CallLifecycleTypes.h"
#include "lib/live/LiveMediaClaim.h"
#include "feature/calls/CallUiState.h"
#include "lib/media/IMediaView.h"
#include "lib/calls/LiveCall.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

class CallSessionManager;
class CallStack;

/**
 * Sealed UI-facing façade over the call stack (thread-ownership t2b). Call state is owned
 * by the calls owner (`CallStack`'s executor), never read or written from UI directly:
 * - **intents** post to the owner; ones with a result deliver it on UI through `on_done`;
 * - **owner state** (phase, status, flags, seat, hop health, …) reads the snapshot the owner
 *   publishes after each step (`CallStack::UiState`);
 * - **durable state** (invites, sessions, participants) reads the stores through the stack's CallReads
 *   (read-only) — never the session manager;
 * - `Media()` is the engine as the screen sees it (`IMediaView`: levels, video, health, device-local
 *   knobs), which synchronizes itself — never session control.
 * Reads go through stack.Reads() per call so stack rebuilds stay transparent. Application owns
 * the instance (bound to ConversationsHub::CallStackRef()); CallController binds via
 * CallFunctionalPorts. UI thread.
 */
class CallUiBackend {
public:
  explicit CallUiBackend(CallStack& stack);

  bool Available() const;
  /** Stable pointer identity of the current CallSessionManager (stack rebuild detection). */
  const void* SessionsIdentity() const;

  /** GUI callbacks — always invoked on UI. */
  void SetOnRingChanged(std::function<void()> callback);
  void SetOnChromeRefresh(std::function<void()> callback);
  /** An invite "who can call me" dropped (CallSessionManager::SetOnInviteBlocked), heard on UI. */
  void SetOnInviteBlocked(std::function<void(const BlockedCallInvite&)> callback);

  // --- Intents (posted to the calls owner) -----------------------------------------------------
  void SweepExpiredInvites();
  void ClearMediaActivity();
  void Apply(CallLifecycleEvent ev, const std::string& call_id = {});
  void ClearLastError();
  void LeaveCall(const std::string& call_id, LiveCallEndReason reason = LiveCallEndReason::LocalLeave);
  void StopCallMedia(const std::string& call_id);
  void RequestVideoRefresh(const std::string& call_id, const std::string& publisher_identity);
  /** Set before AcceptClicked — consumed by AcceptInvite. */
  void SetPendingAcceptChargeDecision(InitiationChargeDecision decision);
  /** Set before AcceptClicked — consumed (and reset to false) by AcceptInvite. */
  void SetPendingAcceptVoiceOnly(bool voice_only);
  /** The pending media error, once per error (the owner clears it). */
  std::optional<CallMediaError> TakeLastMediaError();
  /** A call the peer ended or declined while this side had it — once per call. */
  struct RemoteEnd {
    std::string call_id;
    bool declined = false;
  };
  std::optional<RemoteEnd> TakeRemoteEnd();

  /** What the call surface shows. */
  struct Surface {
    enum class Kind {
      None,      // nothing: no ring, no call panel
      Ringing,   // `invite` rings; `active` is the call it would replace, if any
      Answering, // `invite` was accepted and is being joined
      InCall,    // `active` is this device's live call
    };
    Kind kind = Kind::None;
    std::optional<PendingCallInvite> invite;
    std::optional<CallSession> active;
  };
  /**
   * Read the pending invite and the live call, taking the steps the owner is owed on the way: an
   * invite first seen (InviteSeen) or gone (InviteCleared), a call orphaned by a restart (left), a
   * failed direct connect the health poll has not marked yet. The GUI renders the result; headless
   * drivers act on it. Every refresh of the call surface goes through here.
   */
  Surface Settle();

  // --- Intents with a result (`on_done` on UI) ---------------------------------------------------
  void StartCall(const std::string& origin_thread_id, bool video_allowed,
                 const std::vector<std::string>& invitee_identities, std::function<void(Roe<CallSession>)> on_done);
  void InviteParticipant(const std::string& call_id, const std::string& invitee_identity,
                         std::function<void(Roe<void>)> on_done);
  /** V062 3: take the guest `identity` out of the group's call `call_id` (the owner and admins; the stack checks). */
  void RemoveFromCall(const std::string& call_id, const std::string& identity, std::function<void(Roe<void>)> on_done);
  void SetLocalAudioMuted(bool muted, std::function<void(Roe<void>)> on_done = {});
  /** Reads the display rotation here, on UI (L012), and hands it to the owner. */
  void SetLocalVideoEnabled(bool enabled, std::function<void(Roe<void>)> on_done = {});
  /** CallSessionManager::SetLocalOnHold / SetLocalVideoPaused (the rotation read here, as for the camera). */
  void SetLocalOnHold(bool on_hold, std::optional<bool> muted, std::function<void(Roe<void>)> on_done = {});
  void SetLocalVideoPaused(bool paused, std::function<void(Roe<void>)> on_done = {});

  // --- Durable state (stores, read-only) ---------------------------------------------------------
  Roe<std::optional<PendingCallInvite>> TopPendingInvite();
  Roe<std::optional<CallSession>> ActiveLocalCall();
  /** V053: a group call this device may join from `thread_id`: StartCall on it joins (the button reads Join). */
  std::optional<std::string> JoinableCallInThread(const std::string& thread_id) const;
  /** The joinable group call of `thread_id` as a chat's call bar shows it (DEV/PLAN-ui-batch8-group-pages.md 4). */
  struct JoinableCallInfo {
    std::string call_id;
    CallMediaMode media_mode = CallMediaMode::Voice;
    /** Joined right now, from the call's participant table; none when it cannot be read. */
    std::optional<int> joined_count;
  };
  /** JoinableCallInThread with its voice / video mode and how many have joined (none: nothing to join). */
  std::optional<JoinableCallInfo> JoinableCallInfoInThread(const std::string& thread_id) const;
  Roe<std::optional<std::string>> PeerIdentityForCall(const std::string& call_id) const;
  /** The 1:1 peer's media row from the roster (camera, hold, paused); none before the peer is known. */
  Roe<std::optional<CallParticipantMedia>> PeerMediaForCall(const std::string& call_id) const;
  Roe<std::optional<bool>> VideoAllowedForCall(const std::string& call_id) const;
  Roe<bool> AwaitingExplicitAnswerForCall(const std::string& call_id) const;
  Roe<std::vector<CallParticipant>> ListJoinedParticipants(const std::string& call_id) const;
  /** Every participant row of `call_id` (any state, this device's own too). */
  Roe<std::vector<CallParticipant>> ListParticipants(const std::string& call_id) const;
  /** V062: `account`'s standing in `group_id` (none: no roster for it on this device — a guest's, or a member's without
   * it yet). */
  std::optional<CallGroupStanding> GroupStanding(const std::string& group_id, const std::string& account) const;
  /** V062: this device checks guests in a group's call (else every group call shows as before: no guests). */
  bool ChecksGuests() const;
  /** P001 initiation offer stored for inbound inviter (0 if none). */
  int64_t InitiationOfferMinorForPeer(const std::string& peer_identity) const;

  // --- Owner state (published snapshot) ----------------------------------------------------------
  /** The whole snapshot, for readers that want one consistent view. */
  std::shared_ptr<const CallUiState> State() const;
  CallRecovery Recovery() const { return State()->recovery; }
  /** A hop-path recovery is in progress (not None / HopLost). */
  bool IsAwaitingSfuRecovery() const { return RecoveryInFlight(Recovery()); }
  bool IsDirectConnectFailed() const { return State()->direct_connect_failed; }
  bool DirectConnectMissingMic() const { return State()->direct_connect_missing_mic; }
  bool DirectConnectSeedUnreachable() const { return State()->direct_connect_seed_unreachable; }
  std::string PeekMediaActivity() const { return State()->media_activity; }
  LiveRelayHealth HopHealth() const { return State()->hop_health; }
  int64_t AloneUntilMs() const { return State()->alone_until_ms; }
  /** The shown call's live session (its participants, their stream ids, sender state and quiet). */
  LiveSessionView SessionView() const { return State()->session; }
  std::string MediaPathKind() const { return State()->media_path_kind; }
  /** The call's link: the relay's when a hop is attached, else the 1:1 call-media link. */
  LiveLinkCounters MediaLinkCounters() const {
    const auto state = State();
    return state->hop_health.attached ? state->hop_health.link : state->media_link;
  }
  bool MediaChromeLive() const { return State()->MediaChromeLive(); }
  /** When `call_id` (the shown call) first went live; 0: never, or not the shown call. */
  int64_t LiveSinceMs(const std::string& call_id) const {
    const auto state = State();
    return !call_id.empty() && state->active_call_id == call_id ? state->live_since_ms : 0;
  }
  CallMediaStatus MediaStatus() const { return State()->media_status; }
  CallMediaPath MediaPath() const { return State()->media_path; }
  std::string LastError() const { return State()->last_error; }
  std::string LastErrorKey() const { return State()->last_error_key; }
  bool ShouldSuppressRing(const std::string& call_id) const { return State()->ShouldSuppressRing(call_id); }
  CallPhase Phase() const { return State()->phase; }
  std::string LastRingCallId() const { return State()->last_ring_call_id; }
  std::string ActiveCallId() const { return State()->active_call_id; }

  IMediaView& Media();

private:
  /** Run `op` on the calls owner with the current session manager (skipped when there is none). */
  void OnOwner(std::function<void(CallSessionManager&)> op);
  template <typename R>
  static std::function<void(R)> ReplyOnUi(std::function<void(R)> on_done);

  CallStack& stack_;
  /** Last media error handed to the GUI (shown once until the owner clears it). */
  std::optional<CallMediaError> taken_media_error_;
  std::string taken_remote_ended_;
};

} // namespace pbr
