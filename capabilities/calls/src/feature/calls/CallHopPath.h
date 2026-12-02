#pragma once

#include "feature/calls/SharedPorts.h"
#include "lib/calls/CallLifecycleTypes.h"
#include "lib/calls/CallControlCodec.h"
#include "lib/calls/CallHopPlan.h"
#include "lib/calls/ICallSessionReader.h"
#include "feature/calls/ICallSessionNotes.h"
#include "feature/calls/CallEngine.h"
#include "feature/live/LiveSession.h"
#include "lib/calls/PeerCapsLogic.h"
#include "lib/calls/SoftMigrateLogic.h"
#include "lib/people/IContactBook.h"
#include "lib/people/MeshHopPolicy.h"
#include "lib/calls/ICallMediaKeyStore.h"
#include "feature/calls/CallHopDriver.h"
#include "feature/calls/CallHopService.h"
#include "feature/calls/CallHopPathHostPorts.h"
#include "feature/calls/CallSessionEvents.h"
#include "feature/calls/CallHopRelayDeps.h"
#include "common/runtime/OwnerOutbox.h"
#include "common/runtime/OwnerSteps.h"
#include "lib/live/CallMediaAdaptation.h"
#include "lib/live/CallMediaSeat.h"
#include "lib/live/CallHopPlannerLogic.h"
#include "lib/calls/CallParticipantLiveness.h"
#include "amp/L1/Clock.h"

#include "common/Error.h"
#include "common/Module.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <chrono>
#include "mesh/media_plane/MediaRelayAttach.h"
#include "feature/calls/CallHopMediaChannel.h"
#include "common/PbrCompat.h"

namespace pbr {

/**
 * Hop arming / progress — Topology consumer contract (V048).
 * Empty ports = permissive (unit tests). Owner projects into owned Workflow migrate ports.
 */
struct CallHopArmingPorts {
  std::function<bool()> hop_ops_allowed;
  /** The call's direct attempt failed (Status Failed): a group call still takes its hop's attach (#380). */
  std::function<bool()> direct_failed;
  std::function<bool()> soft_migrate_may_arm;
  std::function<uint64_t()> media_cancel_gen;
  std::function<const char*()> arming_debug_name;

  bool IsBound() const { return static_cast<bool>(hop_ops_allowed); }
};

/**
 * What topology asks of the media seat (V046; hop-migrate gets a subset, CallHopMigrateSeatPorts). Being replaced
 * by the per-call media session (p2p-av-calls V055, PHASES § cm3).
 */
struct CallHopPathSeatPorts {
  std::function<bool(const std::string& call_id)> is_bound;
  std::function<std::string()> bound_call_id;
  std::function<CallMediaSeat::Token(const std::string& call_id)> acquire;
  std::function<bool(const CallMediaSeat::Token& token)> allows_path_op;
  std::function<CallMediaSeat::AttachBeginResult(const std::string& call_id, const std::string& hop,
                                                 CallMediaSeat::AttachTicket* ticket)>
      begin_attach;
  std::function<void(const std::string& call_id, const std::string& hop)> end_attach_if_matching;
  std::function<bool()> has_attach_in_flight;
  std::function<std::string()> attaching_hop;
  std::function<void(const std::string& call_id)> note_start;
  std::function<void(const std::string& call_id)> cancel_attach_for_call;

  bool IsBound() const { return static_cast<bool>(is_bound); }
};

/**
 * SFU soft-migrate / attach-wait / hop pick (V021 + V025) — V036 Phase 3 **Hop path** plugin
 * under CallMediaSeat. Pure who-picks / wait / fan-out live in lib/calls SoftMigrateLogic /
 * CallHopAttachLogic; this adapter runs them on the calls owner.
 * Attach StartDuplex requires a seat token when the seat is wired.
 *
 * One object for the call's group path (V057 6): the planner, the move to the hop (SoftMigrate), the
 * attach and the guest reattach, over one hop state it alone writes.
 */
class CallHopPath : public Module, public CallHopDriver {
public:
  using HostPorts = CallHopPathHostPorts;
  using MediaRelayDeps = CallHopMediaRelayDeps;

  /**
   * The group path of `call_id` (V056): built for that call by its `CallMedia`, lives with it. `session` is the call's
   * live session (live-sessions S3): the path drives the engine through its handle, seals and opens with its one key
   * ring and steps its participants' clocks; it outlives the path. `clock` (its owner's: `MonotonicNowClock` in the
   * product, a test's `VirtualClock`) times the attach wait, liveness, adaptation and the keys' windows, and its media
   * channel's on the data threads; it outlives the path and its channel.
   */
  CallHopPath(std::string call_id, const ICallSessionReader& sessions, ICallSessionNotes& notes,
              const IContactBook& contacts, LiveSession& session, CallHopService& hops, const pp::adp::Clock& clock);
  const std::string& CallId() const { return call_id_; }
  ~CallHopPath() override;
  CallHopPath(const CallHopPath&) = delete;
  CallHopPath& operator=(const CallHopPath&) = delete;

  void SetHostPorts(HostPorts ports);
  /** The call's "the hop carries its media" flag, written as the hop attaches / detaches (its 1:1 path reads it). */
  void SetCarriesMediaFlag(std::shared_ptr<std::atomic<bool>> flag) { sfu_.carries_media = std::move(flag); }
  /** The device's relay deps are about to change: stop watching the relay client (it is still alive). */
  void UnwatchRelay() override;
  /**
   * The device's relay deps changed (mesh start / stop): watch the relay client again. Under a live hop call, a client
   * with no session for it is a lost session: the guest reattach starts (OnGuestSfuTransportLost).
   */
  void OnRelayDepsChanged() override;
  /** Required for SFU E2E AEAD (V032). */
  void SetMediaKeyStore(ICallMediaKeyStore* keys);
  /** The device's network came back or moved (the hop path, as the direct path's OnLocalNetworkChanged). */
  void OnLocalNetworkMoved() override;
  /** A new media epoch for `call_id` is stored: the hop path switches to it (V003; V068: ours once the others hold it). */
  void OnMediaKeyInstalled(const std::string& call_id, CallMediaKeyOrigin origin) override {
    if (call_id == call_id_) {
      InstallMediaKey(call_id, origin);
    }
  }
  /** V046 exclusive media bind / epoch via ports. */
  void SetSeatPorts(CallHopPathSeatPorts ports);
  /** V048 hop arming / progress — empty ports = permissive (unit tests). */
  void SetHopArmingPorts(CallHopArmingPorts ports);
  /** Where the path reports its events to itself (the device binds it). */
  void SetOutbox(OwnerOutbox<HopPathEvent> outbox);
  /** Where the hop path reports to the calls it serves (events up; V055). */
  void SetReports(OwnerOutbox<HopReport> reports);
  /** An event it reported, back from the calls owner's queue. */
  void Handle(HopPathEvent& event) override;

  bool IsAwaitingSfuRecovery() const override;
  /** This guest's hop transport was lost and is not back yet (the call screen reads Reconnecting). */
  bool IsSfuAttached() const override;
  /** Hop driver: SoftMigrate / hint / N≥3 / recovery — the call's 1:1 stream closing is expected. */
  bool ExpectsGroupMedia(const std::string& call_id) const override;
  bool IsOnSfuForCall(const std::string& call_id) const override;
  /** Soft-migrate / attach-wait in flight (suppress ICE→SFU re-entry + stale LeaveCall). */
  bool IsSoftMigrateInFlight() const;
  /** Why the hop path is being recovered, for the screen (one reason; path decisions use the above). */
  CallRecovery Recovery() const override;
  bool IsSfuAttachWaitActive() const;

  void BeginSfuAttachWait(const std::string& call_id) override;
  void ClearSfuAttachWait() override;
  void PollPendingSfuAttach();

  void OnMediaStopped(const std::string& call_id) override;

  void EjectParticipantAfterMigrateFailure(const std::string& call_id, const std::string& identity,
                                           const std::string& reason);

  /** SoftMigrate with quote / attach as completions (no thread parks on them). */
  void MaybeSoftMigrateToSfuAsync(const std::string& call_id, SoftMigrateTrigger trigger,
                                  const std::string& prefer_hop_peer_id, uint64_t expected_gen,
                                  std::function<void(Roe<void>)> on_done);
  void AttachLocalToSfuAsync(const std::string& call_id, const CallSfuAttachDetail& attach,
                             std::function<void(Roe<void>)> on_done);

  /**
   * After local AcceptInvite: attach via hint, soft-migrate, or clear wait for 1:1.
   * Returns true if an SFU path was scheduled (caller should not start P2P).
   */
  bool OnLocalAcceptJoined(const std::string& call_id, size_t n_joined,
                           const std::optional<std::string>& sfu_hint) override;

  /**
   * After inbound CallAccept raised joined count: soft-migrate or clear SFU wait.
   * Returns true if SFU path was taken (caller should not start P2P offerer).
   */
  bool OnRemoteAcceptJoined(const std::string& call_id, size_t n_joined, const std::string& joiner_identity) override;

  /**
   * After CallRoster updated local joined count (mid-call invite path): initiator may SoftMigrate.
   */
  void OnJoinedCountObserved(const std::string& call_id, size_t n_joined) override;

  /**
   * Peer learned media_relay=true (caps). SoftMigrate re-pick for N≥3 / attach-wait only
   * (V038 — never nudge plain 1:1 onto PreferLocal SoftMigrate).
   */
  void OnPeerMediaRelayCapLearned(const std::string& call_id, const std::string& peer_id) override;

  /**
   * `sender` fanned the attach out. Attached to another hop, a guest follows only the hop owner's
   * attach (V050: the owner moved the group); others' attaches there are publisher announces.
   */
  Roe<void> OnInboundSfuAttach(const std::string& call_id, const CallSfuAttachDetail& attach,
                               const std::string& sender = {}) override;
  /** Guest attach failed with hop preferences (V029) — initiator only. */
  void OnInboundSfuAttachFailed(const CallSfuAttachFailedDetail& detail) override;
  /** Owner refused guest after empty hop intersection (V029). */
  void OnInboundHopRefuse(const CallHopRefuseDetail& detail) override;

  void RefreshAdaptation(const std::string& call_id);
  void RefreshAdaptation(const std::string& call_id, bool camera_user_wants) override;
  /** Re-Subscribe hop streams for all currently Joined peers (late join / roster). */
  void SyncSfuSubscriptions(const std::string& call_id);
  uint32_t PublisherStreamIdForLocal() const;
  /** Hop health when SFU attached (V032). */
  CallHopHealth HopHealth() const override;
  void OnParticipantGone(const std::string& call_id, const std::string& identity) override;
  std::vector<std::string> QuietParticipants() const override { return liveness_.Quiet(); }

  /** V039 Hop planner Apply. */
  void Apply(CallHopPlannerEvent ev, const std::string& call_id = {});
  CallHopPlannerPhase HopPlannerPhase() const;
  /** The engine runs `call_id` on the hop (attached, SFU mode). */
  bool IsLiveOnHopFor(const std::string& call_id) const;
  static constexpr int kMaxGuestSfuReattachAttempts = 3;
  /** Past the quick attempts a guest keeps trying at this pace while the call is on the hop: a phone
   *  out of coverage comes back without its network moving. */
  static constexpr std::chrono::milliseconds kGuestSfuSlowRetry{3000};

  /**
   * Tests (live-sessions S2's simulator): the call's hop data plane, so a test's engine port sends through the send
   * function the engine gets (`MakeSendFn`) and reads what the channel opened. Never used by the product.
   */
  std::shared_ptr<CallHopMediaChannel> MediaChannelForTest() const { return channel_; }

private:
  void ReportSfuAttachFailedToInitiator(const std::string& call_id, const std::string& failed_hop,
                                        const std::string& error);
  void RefuseGuestNoSharedHop(const std::string& call_id, const std::string& guest_identity);
  void RefuseGuest(const hop_path_event::RefuseGuest& refuse_event);
  void ReannouncePublisher(const hop_path_event::ReannouncePublisher& again);
  /** Run `step` as the next event (owner). */
  void Defer(std::function<void()> step);
  std::vector<std::string> DialableHopPeerIds() const;
  bool IsMigrateGenerationCurrent(uint64_t gen) const;
  /**
   * A migrate finished with its generation current: release the flight. True when the call is on the hop now (the
   * attach wait, subscriptions and the deferred attach settled, the ring refreshed) — nothing more to do.
   */
  bool SettleFinishedMigrate(const std::string& call_id);
  /** Local advertise MA + InferCallHopScope for SoftMigrate (V035). */
  CallHopScope InferScopeForCall(const std::string& call_id, const std::string& local_identity) const;
  bool LanReachabilityConfirmedForCall(const std::string& call_id, const std::string& local_identity) const;
  /** Joined remotes of the call (local excluded) — the peers SoftMigrate scope / LAN checks cover. */
  std::vector<std::string> JoinedRemoteIdentities(const std::string& call_id, const std::string& local_identity) const;
  bool IsActiveCallForTopology(const std::string& call_id) const;
  void FanOutSfuAttachForHop(const std::string& call_id, const std::string& hop_peer_id,
                             const std::string& local_identity);
  void FlushPendingHopPrefer(const std::string& call_id);
  /** Apply deferred CallSfuAttach after SoftMigrate finishes (calls owner). */
  void FlushPendingInboundSfuAttach();
  void SubscribePublisherStream(uint32_t stream_id);
  void SetHopPlannerPhase(CallHopPlannerPhase next, CallHopPlannerEvent ev, const std::string& call_id);
  void ReportHopProgress(CallHopPlannerPhase phase, const std::string& call_id);
  CallHopPlannerApplyContext BuildHopPlannerContext(const std::string& call_id, size_t joined_count,
                                                    bool has_sfu_hint) const;
  void ArmAttachWaitTimer(const std::string& call_id, int64_t deadline_ms);
  void CancelAttachWaitTimer();
  void OnAttachWaitTimerFire(const std::string& call_id);
  /** First subscribe: ask publisher for an IDR (V034). */
  void MaybeRequestPublisherKeyframe(uint32_t stream_id);
  /** Learn publisher_stream_id from CallSfuAttach even when roster lacks that peer (dogfood). */
  void NoteRemotePublisherFromAttach(const CallSfuAttachDetail& attach);
  /** Fan-out our publisher stream so peers with incomplete Joined roster still subscribe. */
  void AnnounceLocalPublisher(const std::string& call_id, const CallSfuAttachDetail& hop_attach);
  /**
   * Guest media-relay duplex died mid-call — re-AcceptAndAttach without restarting capture.
   * Calls owner (the relay-loss observer emits an event).
   */
  void OnGuestSfuTransportLost();
  /** Bump the migrate generation and own the flight for `call_id`; returns the new generation. */
  uint64_t ClaimMigrateFlight(const std::string& call_id);
  void ReleaseMigrateFlight();
  bool MigrateFlightBusyFor(const std::string& call_id) const;
  // Local accept steps (OnLocalAcceptJoined → invite hint / group without hint / stay direct).
  void AttachFromInviteHint(const std::string& call_id, const std::string& hop_peer_id);
  void FinishInviteHintAttach(const std::string& call_id, uint64_t gen, const Roe<void>& ok);
  void JoinGroupWithoutHint(const std::string& call_id, size_t n_joined);
  void FinishJoinSoftMigrate(const std::string& call_id, uint64_t gen, const Roe<void>& mig, bool attached_when_done);
  void StayDirectAfterAccept(const std::string& call_id, size_t n_joined);
  // Remote accept steps.
  /** A joiner that missed the SoftMigrate fan-out is told the hop (the hop itself, or the call's owner). */
  void RefanOutHopForJoiner(const std::string& call_id, const std::string& joiner_identity);
  void FinishRemoteAcceptMigrate(const std::string& call_id, const std::string& joiner_identity, uint64_t gen,
                                 const Roe<void>& mig);
  // Hop hint (guest could not reach our hop) steps.
  bool IsStickyInitiator(const std::string& call_id, const std::string& local_identity) const;
  /** V050: attached to another hop and the owner fanned out a new one — let go of ours. True = detached. */
  bool LeaveHopForOwnerMove(const std::string& call_id, const CallSfuAttachDetail& attach, const std::string& sender);
  bool HopHintMayLeavePreferLocal(const std::string& prefer_hop_peer_id) const;
  bool IsOnOrHintedHop(const std::string& call_id, const std::string& hop_peer_id) const;
  void StartHopHintRepick(const std::string& call_id, const std::string& prefer, const std::string& guest);
  void FinishHopHintRepick(const std::string& call_id, const std::string& guest, uint64_t gen, const Roe<void>& mig);
  // Inbound CallSfuAttach steps (OnInboundSfuAttach → expect → settle without dial → start → finish on the calls owner).
  bool ExpectsInboundSfuAttach(const std::string& call_id, const CallSfuAttachDetail& attach) const;
  void DeferInboundSfuAttach(const std::string& call_id, const CallSfuAttachDetail& attach);
  /** True when the attach is settled without dialing (already attached, coalesced, deferred, refused). */
  bool SettleInboundSfuAttachWithoutDial(const std::string& call_id, const CallSfuAttachDetail& attach);
  bool RefusePrivateHopMultiaddr(const std::string& call_id, const CallSfuAttachDetail& attach);
  void StartInboundSfuAttach(const std::string& call_id, const CallSfuAttachDetail& attach);
  void FinishInboundSfuAttach(const std::string& call_id, const CallSfuAttachDetail& attach, uint64_t gen,
                              const Roe<void>& ok);
  void FinishSupersededInboundSfuAttach(const std::string& call_id, uint64_t gen, const Roe<void>& ok);

  /** SoftMigrate in-flight / hop pick race state. */
  struct SoftMigrateFlight {
    bool in_flight = false;
    uint64_t flight_gen = 0;
    /** The flight is this path's call's. */
    bool for_call = false;
    std::atomic<uint64_t> migrate_generation{0};
    std::string attaching_hop_peer_id;
    std::string attached_hop_peer_id;
    std::string pending_hop_prefer;
  };

  struct AttachWait {
    /** This path's call waits for the hop's attach. */
    bool waiting = false;
    int64_t deadline_ms = 0;
    uint64_t timer_id = 0;
    /** Bumped at each arm: a deadline event for an earlier arm is stale. */
    uint64_t armed = 0;
  };

  /** Deferred inbound CallSfuAttach + last failure. Calls owner only (hop migrate and topology). */
  struct InboundAttachGate {
    std::optional<CallSfuAttachDetail> pending_attach;
    /** A CallSfuAttach for this path's call is deferred. */
    bool pending = false;
    /** This path's call's last attach failed (on last_fail_hop). */
    bool last_failed = false;
    std::string last_fail_hop;
  };

  struct GuestSfuSession {
    std::optional<CallSfuAttachDetail> active_attach;
    /** This path's call is a guest on the hop. */
    bool active = false;
    int reattach_attempts = 0;
    bool reattach_in_flight = false;
    /** A steady-pace retry is scheduled (the quick attempts are spent). */
    bool slow_retry_pending = false;
  };

  struct SfuSurface {
    /** Owner writes; the 1:1 receive path reads it on transport I/O (the hop carries the call). */
    std::atomic<bool> attached{false};
    /** The call's "the hop carries its media" flag (its 1:1 path reads it on I/O); null: none. */
    std::shared_ptr<std::atomic<bool>> carries_media;
    void SetAttached(const bool on) {
      attached = on;
      if (carries_media) {
        carries_media->store(on, std::memory_order_release);
      }
    }
    int64_t last_quote_a_up_bps = 0;
    CallHopPlannerPhase hop_planner_phase = CallHopPlannerPhase::Idle;
  };

  // The hop state (V057 6: one owner — this path).
  SoftMigrateFlight flight_;
  AttachWait attach_wait_;
  InboundAttachGate inbound_gate_;
  GuestSfuSession guest_;
  SfuSurface sfu_;
  /**
   * The call's media keys (V003 epochs, V068's hold): its live session's one ring, for every attach of this path, so a
   * reattach or a move to another hop changes the seat, not the keys (live-sessions LS002 rule 3).
   */
  const std::shared_ptr<SfuKeyRing> keys_;
  /** The hop's data plane (frames, keys, publisher streams): shared with the relay's I/O. */
  std::shared_ptr<CallHopMediaChannel> channel_;

  // --- The move to the hop and the attach (was CallHopMigrateWorkflow; V046 / V047, merged by V057 6) ---
  /** A follow-up of those flows, back from the calls owner's queue. */
  void HandleMigrateEvent(HopMigrateEvent& event);
  /** The call moved to a new media epoch (V003): the live hop attach seals with its key from now. */
  void InstallMediaKey(const std::string& call_id, CallMediaKeyOrigin origin);
  void ReattachGuestSfuTransportAsync(const std::string& call_id, const CallSfuAttachDetail& attach,
                                      std::function<void(Roe<void>)> on_done);
  struct HopPick;
  struct HopAttach;

  /** The call whose hop transport a guest should re-attach now, if any. */
  std::optional<std::string> GuestReattachCallId() const;
  void StartGuestReattachAttempt(const std::string& call_id);
  void OnGuestReattachRetry(const hop_migrate_event::GuestReattachRetry& retry);
  void ScheduleSlowGuestReattach(const std::string& call_id);

  // SoftMigrate steps (MaybeSoftMigrateToSfuAsync → gate → control thread → pick hops in order).
  /** False when the arming state settles the request here (`on_done` already called). */
  bool PassSoftMigrateArmingGate(const std::string& call_id, SoftMigrateTrigger trigger,
                                 const std::string& prefer_hop_peer_id, const std::function<void(Roe<void>)>& on_done);
  void RunSoftMigrate(const std::string& call_id, SoftMigrateTrigger trigger, const std::string& prefer_hop_peer_id,
                      uint64_t expected_gen, std::function<void(Roe<void>)> on_done);
  SoftMigrateAction DecideFirstSoftMigrate(const HopPick& pick, SoftMigrateTrigger trigger,
                                           const std::vector<CallParticipant>& participants);
  /** Re-pick while attached: true when settled on the current hop, false after detaching to re-pick. */
  bool SettleRepickOnCurrentHop(HopPick& pick, const std::string& prefer_hop_peer_id);
  std::vector<mesh::MeshHopCandidate> RankHopsForSoftMigrate(HopPick& pick, const std::string& prefer_hop_peer_id);
  void TryPickHop(std::shared_ptr<HopPick> pick, size_t index);
  void FailHopPick(HopPick& pick);
  void AttachPickedHop(std::shared_ptr<HopPick> pick, size_t index);
  void OnPickedHopAttached(const std::shared_ptr<HopPick>& pick, size_t index, bool self_hop,
                           const CallSfuAttachDetail& attach, Roe<void> attached);
  void RecordPickedHop(HopPick& pick, const std::string& hop_peer_id);
  void FanOutPickedHop(const std::string& call_id, const CallSfuAttachDetail& attach,
                       const std::string& local_identity);

  // Hop attach steps (AttachLocalToSfuAsync → claim → key → local hop / relay → CompleteHopAttach on the calls owner).
  /** True = this attempt owns the attach; false = coalesced into another (done, not an error). */
  Roe<bool> ClaimHopAttachFlight(const std::string& call_id, const CallSfuAttachDetail& attach);
  std::function<void(Roe<void>)> ReleaseHopAttachFlightOnError(const std::string& call_id, const std::string& hop,
                                                               std::function<void(Roe<void>)> on_done);
  Roe<void> LoadHopMediaKey(HopAttach& at) const;
  std::function<void(mesh::MediaDataFrame)> MakeHopFrameSink(const HopAttach& at);
  void AttachAsLocalHop(HopAttach at, std::function<void(Roe<void>)> on_done);
  void AttachThroughRelay(HopAttach at, std::function<void(Roe<void>)> on_done);
  /** Calls owner: commit an attached hop (StartDuplex, state, chrome) unless the call moved on. */
  Roe<void> CompleteHopAttach(const HopAttach& at, int64_t a_up_bps);
  void ApplyQuoteAdaptation(int64_t a_up_bps);
  Roe<void> CheckHopAttachStillWanted(const HopAttach& at);
  bool OwnsHopAttachFlight(const HopAttach& at) const;
  /** Detach the relay session and report the attach as aborted. */
  Roe<void> AbortHopAttach();
  Roe<void> StartHopMedia(const HopAttach& at);
  void MarkHopAttachLive(const HopAttach& at, bool fresh_start);
  void ReleaseDirectAfterHopAttach(const HopAttach& at);
  void RefanOutPickedHop(const hop_migrate_event::RefanOutPickedHop& again);
  uint64_t StoreAttach(HopAttach at, std::function<void(Roe<void>)> on_done, bool guest);
  std::function<void(mesh::MediaRelayRoe<mesh::MediaRelayAttached>)> RelayAttachReporter(uint64_t id) const;
  void OnRelayAttached(const hop_migrate_event::RelayAttached& answer);
  void ReleaseDirectWhenHopHeard(const hop_migrate_event::ReleaseDirectWhenHopHeard& wait);
  void ReleaseDirectSettled(const hop_migrate_event::ReleaseDirectAfterAttach& release);
  void ReleaseDirectFor(const std::string& call_id);
  // Guest reattach after a lost relay transport (engine stays live).
  void StartGuestReattach(const std::string& call_id, const CallSfuAttachDetail& attach_in,
                          std::function<void(Roe<void>)> on_done);
  Roe<void> CompleteGuestReattach(const HopAttach& at, int64_t a_up_bps);
  /** media_relay attach mechanism (pp-cpp-mesh MediaRelayAttach) over this workflow's relay deps. */
  mesh::MediaRelayAttachPorts RelayAttachPorts() const;
  /** Call policy for a relay attach: session id / auth = call id; quote sized by roster + video. */
  mesh::MediaRelayAttachRequest MakeRelayAttachRequest(const std::string& call_id,
                                                       const CallSfuAttachDetail& attach) const;
  static std::function<Roe<void>(const mesh::MediaRelayQuote&)> RelayQuotePricingGate();

  /** The move-to-hop / attach flows' follow-ups (their events; steps share `steps_`). */
  OwnerOutbox<HopMigrateEvent> migrate_outbox_;
  /** Relay attaches waiting for the relay's answer. */
  struct PendingAttach {
    std::shared_ptr<HopAttach> at; // HopAttach is private to the .cpp
    std::function<void(Roe<void>)> on_done;
    bool guest = false;
  };
  std::unordered_map<uint64_t, PendingAttach> attaches_;
  uint64_t next_attach_ = 0;

  /** `call_id` is this path's call; else logs `what` and says no (a mis-routed call). */
  bool ForThisCall(const std::string& call_id, const char* what) const;

  /** The one call this path serves. */
  const std::string call_id_;
  HostPorts host_;
  const ICallSessionReader& sessions_;
  /** The call's row changes go to its one writer (the session workflow). */
  ICallSessionNotes& notes_;
  const IContactBook& contacts_;
  /** This call's handle on the engine (V057). */
  std::shared_ptr<CallEngine> engine_;
  ICallMediaKeyStore* media_keys_ = nullptr;
  SharedPorts<CallHopPathSeatPorts> seat_;
  SharedPorts<CallHopArmingPorts> arming_;
  /** The device's hop side (V056): relay client / hop discovery, ranking and V050 planning. */
  CallHopService& hops_;
  const MediaRelayDeps& relay_deps_;
  CallHopRanking& ranking_;
  CallHopPlanning& planning_;
  /** The path's clock (monotonic ms; any thread may read it). */
  const pp::adp::Clock& clock_;
  // Relay session-end observer on relay_deps_.relay; the token drops notices queued before an
  // unwatch or our destruction.
  /** Names the current relay watch: a loss reported by an earlier one is stale. */
  uint64_t relay_watch_ = 0;
  OwnerOutbox<HopPathEvent> outbox_;
  OwnerOutbox<HopReport> reports_;
  /** Finish steps waiting for their Continue event. */
  OwnerSteps steps_;
  uint64_t relay_loss_observer_ = 0;

  /** Coordinator timers (attach-wait deadline, publisher re-announce) drop once we are gone. */
  /**
   * V050: at the first group migrate — keep the planned hop, make the one adjustment (replaces the
   * session's planned hop), or refuse the joiner. False = joiner refused (no migration now).
   */
  bool ResolveGroupHopForJoin(const std::string& call_id, const std::string& joiner_identity);
  /** Joined remotes of the call other than `guest` (the members a hop change must suit). */
  std::vector<std::string> JoinedMembersOtherThan(const std::string& call_id, const std::string& guest) const;
  /** V050: per call, guest → the hop the group moved to for it (one change per joiner). */
  /** Guest → the hop it was moved to after its attach failed (this call). */
  std::map<std::string, std::string> hop_hint_repicked_;
  /** V050: a joined remote this device invited whose CallAccept has not arrived yet. */
  bool AwaitsOwnInviteeAccept(const std::string& call_id, const std::string& local_identity) const;

  void WatchRelayLoss();
  void UnwatchRelayLoss();

  // --- V067: each participant's liveness (the windows: lib/calls CallParticipantLiveness; the clocks: lib/live) ---
  /** From the first live attach until the call's media stops, the watch steps every kParticipantLivenessStepMs. */
  void StartLivenessWatch();
  void StopLivenessWatch();
  void ScheduleLivenessTick();
  void OnLivenessTick();
  /** V067 8: the step's word on this device being cut off (the line, a rejoin, a leave); true: leaving. */
  bool StepCutOffReports(const ParticipantLivenessStep& step, bool our_media_live);
  /** Our side, and when each joined participant's stream last brought a fresh frame. */
  ParticipantLivenessSample LivenessSample() const;
  /** The call's live session's participant clocks (built on calls' windows, CallLivenessWindows). */
  ParticipantLivenessWatch& liveness_;
  bool liveness_watching_ = false;
  /** Bumped at each stop: a tick armed before it is stale. */
  uint64_t liveness_armed_ = 0;
  uint64_t liveness_timer_ = 0;
  /** RefreshAdaptation: a pause for path pressure ends only once the path has been steady (re-judged every tick). */
  CallAdaptationSteadier adaptation_steadier_;
  /** The last adaptation decision logged ("video=… reason=…"): logged again only when it changes. */
  std::string adaptation_logged_;
};

} // namespace pbr
