# Live sessions — phases

Ordering only; status lives in [CURRENT_STATE.md](CURRENT_STATE.md). Design: [DESIGN.md](DESIGN.md). Each step is its
own PR, behaviour, wire and stored data unchanged unless the step says otherwise; each runs the simulator's traces
(from S2), the compose tests and the `capability:live` / `capability:calls` / `capability:broadcast` labels. Sizes are
rough (lines moved or written), estimated 2026-11-30.

## S0 — The two bug fixes (separate PR, `fix/hop-media-channel`)

Fixes in today's code, before and independent of this design.

- [x] A guest reattach seals with the session's current ring: the engine's send function reads the channel's live
      ring, not the one its first attach captured (`LiveFrameChannel::MakeSendFn`, `CallHopPath::StartGuestReattach`).
- [x] The hop sender no longer races the relay's teardown: the send path reaches the relay client through a handle
      the owner closes before `SetMediaRelayDeps` replaces it, not through a reference to `CallHopService::relay_deps_`.
- [x] Cleartext branches fail closed: no key → the frame is dropped and counted, both directions (B003, V004).

**Pinned:** `call_hop_media_channel_test`: a reattach then a rotation seals under the new epoch; a send after the
relay deps change is a counted drop; no key, no frame in or out. **Risk:** low; a dropped frame where cleartext went
before shows as silence, which is the right failure. **Size:** S (≈150 lines with tests).

## S1 — This design accepted

- [x] Hongwei reviews DESIGN and DECISIONS; open questions answered or defaults taken.
- [x] LS001–LS006 accepted (or amended); the Status lines in [DESIGN § Status lines](DESIGN.md#status-lines-that-change-on-acceptance)
      change in the same PR; capability-repos' P5 follow-up points here.

**Pinned:** nothing in code. **Risk:** the design misses a path behaviour — S2's traces are where it shows.
**Size:** docs only.

## S2 — The simulator and the pins (LS004)

- [x] Clocks injected into path code (#904): `CallHopPath` (8 `util::MonotonicNowMs` reads), `LiveFrameChannel`
      (4), `CallDirectPath` (3, and 2 `steady_clock`), `LiveDoorway` (2) take their owner's `pp::adp::Clock`; no
      behaviour change.
- [x] `pp_live_testing`: the manual clock and owner, `SimNet` (links with delay / loss / reorder / down, addresses),
      `SimRelay` (quote, refuse, full, forward, session drop, gone), the pair transport with NAT matrices, the engine
      port's 40 ms sender (DESIGN § The fake-network simulator).
- [x] Scenarios, as golden traces against today's classes: pair connect (direct / punched / circuit), link drop and
      quiet rebind (K011), re-anchor after an address change (K012–K014), relayed standby and its failover (K003,
      K013), TX-only escalation, Pair → Hop at the third join (V050), relay full and the one re-pick, guest reattach
      with a rotation in between (bug 1), mesh rewire while sending (bug 2), V067 quiet / gone / shut out / asleep,
      V068 hold; broadcaster relay loss and re-attach, viewer re-admission; broadcast never migrates or rotates.
      Not traced yet: what the simulator does not model (the pair leg's sealing, glare, the auto-migrate's backoff
      and its memory of the direct link a call left, active-silence failover, heartbeats and link counters, this
      device as the hop, relay-side subscription limits), the broadcaster's own frames (sent on the engine's capture
      thread until S3's engine port), and a mobility class flip mid-call (modelled, not written).
- [x] Byte pins (#906) for every path signal's JSON (`call_sfu_attach`, `call_sfu_attach_failed`, `call_hop_refuse`,
      `call_media_key`, `call_caps_update`, `call_punch_offer` / `_answer`, `call_connect_give_up`, `call_video_refresh`),
      a sealed hop frame and a sealed pair frame for fixed inputs, the call-media control codec's messages; the
      timing constants (V067, V068, guest reattach, K008, broadcast's loss budget).

**Pinned:** this step is the pinning. **Risk:** traces too tight (they fail on harmless reorderings) or too loose (they
miss what matters); keep them at the level of events up and frames delivered, not logs. **Size:** L (≈2000 test lines).

## S3 — Legs and the data plane in live

- [x] `feature/live` in the gate, the standalone table and the owner-runner lint (no runner). The gate's `live` group,
      the feature-include gate (live names no product), the owner-runner lint's `feature/live` tree with no runner (its
      `testing/` exempt, as `tests/` is); the standalone table needed nothing (it is per capability). The simulator
      (`pp_live_testing`) moved to `feature/live/testing/`.
- [x] A neutral engine port (the packet type in media's headless common layer; the app adapts `MediaEngine`), and
      `LiveEngineHandle` from calls' engine handle. `MediaPacket` / `MediaPacketSendFn` and the port `IMediaSessionEngine` in
      `common/media_engine`; media's lib adapts the engine (`MediaEngineAdapter`, `MediaEngine.cpp` untouched), which
      `CallStack` builds beside it; `feature/live/LiveEngineHandle` (`pp_feature_live`) with `lib/live/LivePathKind`
      (pair leg, relay seat) in place of calls' `CallMediaPath`; calls kept their old name as an alias until
      S5b's rename. The calls' media, device and paths use the port; only `CallStack` and the UI edge name the engine.
- [x] `LiveSession` with the key ring per session, participants by role, liveness (`ParticipantLivenessWatch`,
      `PublisherFrameFreshness` to `lib/live`); `lib/live/LiveSession.h` becomes `LiveRole.h` (open question 2).
      `feature/live/LiveSession`: the engine's start / stop and its handle, one `LiveKeyRing` per session (a `fix(calls)`
      first: one ring per call's hop path instead of one per attach, so a reattach keeps the previous epoch's grace
      and a minted key's hold; no golden trace changed), the participants' clocks on the product's windows
      (`LiveLivenessWindows`; the mechanism in `lib/live/ParticipantLiveness`). `CallMedia` holds it; the hop path
      takes its ring and clocks. Participants by role as a table, and the topology / leg slots, come with their first
      reader (S4–S5: calls' roster still says who is in the call).
- [x] `LiveFrameChannel` (from calls' hop data plane) on published views and closable send ports (DESIGN § Threads).
      The owner publishes a `LivePathView` whole (the ring once live, the wanted streams, the local stream, the
      product's frame context, the send port); the frame sink and the send function load it once per frame. A
      `LiveSendPort` per relay client (`CallHopService` opens it; closes it before the deps change, waiting out a send
      in flight — #890's `CallHopRelaySend`, gone); the hop path takes the new port in `OnRelayDepsChanged`. Calls kept
      their old name as an alias until S5b; `call_hop_media_channel_test` is live's
      `live_frame_channel_test` (headless, a fake engine port), the sealed-frame pin unchanged.
- [x] `LiveRelaySeat` (attach, reattach, subscriptions, publisher announce mechanism, loss watch from `CallHopPath`) and
      the pair leg (calls' connect sequence, `LiveConnectDiag`, the pair parts of `CallDirectPath`; part of
      `LivePairPath` since S5b).
      `LiveRelaySeat` done: the seat request, the attach through `AttachToMediaRelayAsync` (its answer an event back
      to the seat, the completion a callback on the owner), the frame reader, the subscriptions, the transport-loss
      watch. A reattach is the same attach; its loop and backoff stay `CallHopPath`'s until S4's path manager, the
      announce (`call_sfu_attach` and its 2 s repeat) until the products' signals (`ILiveSignals`). The pair leg
      done: the connect sequence (calls kept an alias until S5b), `LiveConnectDiag`, the receive side and its
      gate from `CallDirectPath`, `LiveInboundReply`; the bundle and glare were live's already
      (`domain/transport`, `lib/live`). The key wait (on calls' key store) and the path's resilience (S4) stay
      `CallDirectPath`'s.
- [x] `LiveDevice`: the doorway (`LiveDoorway`), the seat, the relay deps view; built by `ProductStack`, lent to
      calls (LS006). Calls' paths call these; their decisions stay where they are. The doorway moved to live; the seat
      and the relay view (`LiveRelayView`, its `LiveSendPort` closed before a rewire's new one opens) are the device's;
      `CallStack` builds its own when none is lent (tests, probes) and resets the lent one when its device goes. The
      media engine and its adapter stay with calls' stack until broadcast shares one (S6).

**Pinned:** S2's traces equal; the moved tests (`call_hop_media_channel_test`, `call_media_test`,
`live_call_media_test`, `call_media_connect_coordinator_test`) green under `capability:live`. Done (`refactor/live-s3`):
the traces and pins stayed equal through every step; `call_hop_media_channel_test`, `call_media_connect_coordinator_test`
(but its doorway cases, which went with the doorway), `live_connect_diag_test` moved to live; `call_media_test` and
`live_call_media_test` stay calls' (they test `CallMedia` / `LiveCallMedia`, which hold the session and stay calls' until
S5). **Risk:** the hop state
splits along the wrong line (V047's mistake): only what DESIGN's table moves, moves. **Size:** L (≈3000 lines moved).

## S4 — The path manager behind `ILivePolicy`

- [x] S4a — the port and calls' policy: `ILivePolicy` (`feature/live/ILivePolicy.h`: `PathPolicy`, `MayMigrate`,
      `RelayCandidates`, `QuoteGate`, `Recovery`, `Liveness`; DESIGN § Ports as built) with `FakeLivePolicy` in
      `pp_live_testing`, and calls' answers, `CallLivePolicy` (one per device, in `CallDevice`): the quote gate
      (`InitiationPricing`), relay candidates (`CallHopRanking`), the pair policy (the stack's `DecideCallPathPolicy` /
      T1), V050's moves, the guest reattach's pace (its constants named there) and V067's windows. A `LiveSession` takes
      the policy; calls' paths read these through it, the mechanics unmoved. The reattach's schedule was pinned first
      (it was a literal).
- [x] S4b — the path manager, relay side (in `LiveRelayPath` since S5b): the migrate flight and its generation, the relays attached / attaching and a
      move waiting for the flight, the attach wait (`ILivePolicy::AttachWait`), the reattach loop (`Recovery`) and their
      timers — from `CallHopPath` into `feature/live`; relay moves and Pair → Hop asked of `MayMigrate`. `CallHopPath`
      keeps who picks (V054), the planned hop (V050), guests and refusals (V029, V062), the attach's commit checks, the
      give-up's word (the attach-wait poll, with calls' N ≥ 3) and `call_*`; it drives the manager. No `Rates`: the seat
      request stays per attach, the product's.
- [x] S4c — the path manager, pair side (in `LivePairPath` since S5b): the upgrade's and the relayed standby's schedules
      (whether: `PathPolicy`; how often: `Recovery(PairDirect / PairStandby)`), the re-anchor's (`Recovery(PairPath)`:
      at once, after a network move, after a miss) and their timers, the TX-only escalation's once — from
      `CallDirectPath`, whose timings were pinned first. `CallDirectPath` keeps the acts (the reach, the migration, the
      standby's add, the escalation's circuit), the planner, the failure decision and its reports; the leg's failover,
      quiet rebind and io-lane lock stay the leg coordinator's; the inbound stream's rebind stays calls' (it resolves an
      account).

**Pinned:** S2's traces equal; the pure planners' tests unchanged. Done (`refactor/live-s4`): every refactor kept the
25 traces and the byte pins equal; the pins S4 added first (the guest reattach's schedule, the 1:1 path's timings)
held through the moves; one behaviour fix, the guest reattach's 3 s pace. **Risk:** a choice that was implicit in a path (a
backoff, an "only for N ≥ 3") becomes a policy default that differs; every such constant is pinned in S2.
**Size:** L (≈2500 lines moved).

## S5 — Calls' paths shrink to policy

- [ ] `CallHopPath` → calls' hop policy: who picks (V054), the planned hop (V050), guest hints and refusal (V029),
      ejection, and the `call_*` mapping as calls' `ILiveSignals`; `CallDirectPath` → failed-open Retry and the
      offerer's key resend answering `KeyNeeded`. `CallMedia` keeps the call → session map and V050's decide-on-accept.
      S5a (`refactor/live-s5`) did: `ILiveSignals` and calls' mapping onto `call_*` (`CallLiveSignals`, byte-pinned),
      every signal the group path sends through it; the announce and its 2 s repeat in the path manager; the seat's
      streams (subscriptions, keyframe asks, a leaver's stream) and V067's liveness tick in live's `LiveRelayPath`,
      reporting `LiveEvent`s; the offerer's key resend answering the pair leg's `KeyNeeded`; then the key install and
      adaptation, and taking and keeping the seat (the attach, its commit's generation fence and engine start, the
      reattach attempt) in `LiveRelayPath`, behind a neutral host port (`ILiveRelayPathHost`) calls answer; the
      answerer's key wait in `LivePairPath`. Left in `CallHopPath` (2806 lines) is calls' policy and words: who picks
      and the pick walk (V054), the planned hop (V050), guest hints and refusal (V029 / V062), ejection, N ≥ 3, the
      inbound attach's coalescing gate (it defers an owner's `call_sfu_attach` and re-enters calls' inbound decision) and
      the hop planner's phase bookkeeping (its table is `lib/live`'s; its inputs are calls' arming, N ≥ 3 and the
      invite's hint). Left in `CallDirectPath` (2407 lines): the planner's bookkeeping on calls' arming (the table is
      `lib/live`'s), the connect start's request (the roster's account → the peer's key, H013's advertised relays, the
      seed park; the sequence is `LivePairPath`'s), the failure's acts and reports around `lib/live`'s
      `DecideConnectFailure`, S4c's acts, Retry and the key resend.
- [x] Live reports `LiveErrorCode`s; the `call.*` words move to calls / the app (`CallMediaErrorText`'s copy check goes).
      S5a: `LiveErrorCode` in `live_event::GaveUp` (the liveness give-ups), worded by calls; `CallMediaError` and
      `CallMediaErrorText` are calls'; the copy check is gone (calls' own notices carry their key). Left for the app:
      the quality label keys in live's health (S5b: the app's `CallQualityText`).
- [x] S5b (`refactor/live-s5b`, one PR; every commit keeps S2's traces and the byte pins equal): LS003's renames and
      their companions.
      1. The participant id alias is `LiveParticipantId` (35 uses in 14 files), so LS007's class can take the name.
      2. [LS003](DECISIONS.md#ls003--neutral-names-in-live-wire-names-unchanged)'s vocabulary: Pair / Relay for the
         paths and planners (`LivePairPlanner`, `LiveRelayPlanner`), `LiveKeyRing`, `LiveMediaClaim`, every other
         live type, function and file `Live*` (dropping *Media*; the pair bundle's legs are links:
         `LiveLinkCoordinator`), `common/live/` and `domain/transport/` (`pp_domain_transport`, the gates follow);
         Hop and SFU leave live's own fields and parameters too. Calls' aliases into live go; the hop's seal context
         (`CallMediaSfuContext`) and `DecideCallPathPolicy` (K013 / K015, beside `CallLivePolicy`) are calls'.
      3. The path managers fold in — a structural fold, two commits: `LiveRelayPath` (the relay leg and its path
         manager: the seat taken and kept, its streams, the liveness step, the migrate flight, the attach wait, the
         recovery and the announce; one `LiveRelayPathEvent`) and `LivePairPath` (the pair leg, its path manager and
         the key wait: the connect sequence and receive side, the upgrade, standby, re-anchor, TX-only escalation, the
         key wait; one `LivePairPathEvent` beside the connect sequence's `ConnectEvent`). Leg leaves live's names
         (`LivePathKind`, `LivePathView`). Calls hold one path each.
      4. The session's events go up through its outbox (`LiveSession::Outbox`, lent to the relay path), not as a
         return value.
      5. The quality label keys are the app's (`CallQualityText`); live grades.
      6. The `capabilities` CI job builds and tests `-DPP_CAPABILITIES=live -DPP_BROWSER_HEADLESS=ON`
         (`live_standalone`; configure-modes too).
      Left as they are, on purpose: wire strings, the `call.*` keys, metric names, log tokens and logger names, the
      Diag lines' names, the mesh's and Amp's API, the pair's seal context (`LivePairFrameContext` spells `call-media|`
      until the product passes it in), lowercase `call_id` fields and parameters (S5c's API replaces them),
      `LiveDetailsCopy`'s English defaults.
- [x] S5c — session and participants ([LS007](DECISIONS.md#ls007--session-and-participants-the-only-things-a-product-and-its-ui-see),
      accepted; [DESIGN § Target](DESIGN.md#target)). Built on `refactor/live-s5c` (one PR; every refactor commit keeps
      S2's 25 traces, the byte pins and the screen pin equal; step 1's commits add the pins only). As built, by step
      (the differences from the plan below are in DESIGN § Components, "As built in S5c"):
      1. The traces gained a `person` line per remote participant per window (82 lines, additions only); the screen
         pin is `call_screen_members_test` (1:1, group, guest, quiet).
      2. `LiveParticipant` / `LiveParticipants` in the session, admitted by calls' workflow after each row it writes;
         the V067 clocks (and who is quiet) are the participants' (the watch keeps the session-wide checks); the
         session is the participants' one writer (the relay path and the watch report); `LiveRelayPath` reads them.
      3. The session holds its relay path (seat, frame channel) and pair path, opened by calls' paths on what calls
         lend; `TakeSeat` / `ConnectPair` through it; the engine's start under the claim and the Pair → Relay
         hand-off's check are the session's; its outbox is `CallMedia`'s; the seat's `LeaveSeat`, `MoveSeat` and
         `StopRelayPath` are session commands; the path drivers are gone (tests fake the transport and ports). Not
         done: calls still sequence the paths' own steps (the flight, waits, recovery; the pair's upgrade, standby,
         re-anchor, key wait) — the next design step, [S5d](#s5d--the-paths-run-their-own-sequence-ls008).
      4. `LiveSenderState` from calls' rows; `LiveSessionView` in `CallUiState` (`quiet_participants` gone); the
         screen reads people's stream ids, sender state and quiet from it and hashes nothing.
      5. `LivePathMobility` by participant; `CallReachSignals` address the call's pair participant, and the pair's
         policy reads that participant's class (a `fix`: it read whoever's caps came last).
      Also S5b's leftovers: the pair's seal context is calls' (`CallMediaPairContext`, passed in), `LiveDetailsCopy`'s
      English defaults went, live's `call_id` fields and parameters are `session_id`; calls ask the session for
      stream ids (`StreamIdOf`). The plan, as written before:
      1. **Pins first.** First, a per-participant line in the traces: each participant's id, stream id, sender state
         and liveness, as the screen's sources give them today (the rows through `CallReads`, the snapshot's quiet
         list). Second, an app test of `CallPresenter`'s `CallScreen::Member` per person over fixed rows, both on 1:1,
         group, guest and quiet scenarios.
      2. **`LiveParticipant` as a table inside `LiveSession`.** Calls' workflow calls `Admit` and `Remove` on its
         roster changes. The stream id is computed once. Each participant's V067 clocks move in (the watch keeps the
         group checks). `LiveRelayPath` reads the session's participants instead of its roster port.
      3. **The session holds its paths.** `LiveRelaySeat`, `LiveRelayPath` and `LiveFrameChannel` move from
         `CallHopPath`; `LivePairPath` from `CallDirectPath`. The paths command the session (`ConnectPair`, `TakeSeat`, `MoveSeat`). `CallMedia`'s
         Direct → Hop hand-off and the engine become the session's, and `CallDirectDriver` / `CallHopDriver` go.
      4. **The view.** The workflow hands each participant its sender state (`SetSenderState`), and the session
         publishes `LiveSessionView`. `CallUiState` carries it (`quiet_participants` goes); the presenter, the tiles
         and the active speaker read people and stream ids from it, so the UI no longer hashes.
      5. **The 1:1 assumptions go.** `CallReachSignals` and `LivePathMobility` are addressed by participant.
- [x] CALLS.md, THREADING.md and live's docs README updated to the new homes (S5a).
- [ ] Later (after S5c): the engine's per-stream decode becomes the Receiver card's own (today `MediaEngine` holds it, so the
      Receiver cannot own its state end to end — COMPONENTS.md rule 1); an audio/video engine change, its own design step.

**Pinned:** S2's traces and byte pins; the compose tests; for S5c also its step 1's per-participant pins. **Risk:**
low per change, wide in files; renames alone in their PR; in S5c the screen reading people from a new source. **Size:** M (≈1500 lines changed, plus the rename).

## S5d — The paths run their own sequence (LS008)

**Shelved** (2026-12-04; branch `refactor/live-s5d`, not merged). Steps 0–6, 8 and 9 were built for the relay side,
and the pair side was not. Calls plus live grew by 666 lines: `CallHopPath` lost 297 lines, while `LiveRelayPath`
gained 175, its three parts added 420 and the session's liveness step added 157. The flight's generation and ends,
the relay planner's phase and the pair side stayed in calls, because they serve machines that stayed:
[LS009](DECISIONS.md#ls009--one-state-machine-per-real-fact-planners-are-pure-functions-completions-carry-the-owners-epoch)
(proposed) and [S5e](#s5e--one-machine-per-fact-ls009) take over. Step 0's 13 traces are tests only, and S5e 1 brings
them to `main`. The plan as it was:

[LS008](DECISIONS.md#ls008--a-path-runs-its-own-sequence-products-command-and-answer), accepted by Hongwei 2026-12-04
with its amendment (the relay path is the sequencer only; its seated work in three components) and both open questions
on their defaults. Design:
[DESIGN § Paths run their own sequence](DESIGN.md#paths-run-their-own-sequence-ls008). Two PRs, the relay
path first (steps 0–9), then the pair path (steps 10–14). Each step is its own commit and keeps S2's 25 traces, the byte
pins and the screen pin equal. Step 0's commits only add pins. Where a step would move a trace line, it keeps today's
order instead (a synchronous host call stays one until its own commit, with the reason).

- [ ] **0. Pins first** — sequence behaviour that no trace holds yet, each as a golden trace on the simulator (a test
      that only exists as a unit test today is named):
      - relay: the attach wait expiring (N ≥ 3 leaves with `no_media_relay_hop`; it clears while the pair still
        carries) — `hop_attach_wait_expires`;
      - an inbound notice during a flight: the same relay coalesces, another waits and runs at the flight's end
        (unit only: `InboundSfuAttachDeferredWhileSoftMigrateInFlight`) — `hop_notice_during_flight`;
      - the owner moves the group while a guest is seated (the guest's leave, then take) — `hop_owner_moves_group`;
      - a guest's reattach past its quick attempts: the steady pace, the "slow" notice, a network move that starts the
        attempts over — `hop_reattach_steady_then_network_move`;
      - this device as the relay (its own seat, the self hop's announce 3.5 s late) — `hop_own_relay` (S2 left it
        out);
      - a stop during a pick: no engine start after the leave, a late attach answer dropped — `hop_stop_mid_pick`;
      - pair: the answerer's key wait, with the key on round n and with the rounds spent (unit only:
        `MissingKeyWaitExhaustionConnectFailed`) — `pair_key_wait_arrives`, `pair_key_wait_gives_up`;
      - a mobility class flip mid-call (the upgrade disarmed and re-armed, the standby armed; modelled in S2, not
        written) — `pair_mobility_flip`;
      - the upgrade's and the standby's attempts running out — `pair_upgrade_gives_up`, `pair_standby_gives_up`;
      - a re-anchor onto a relayed link, which does not arm the upgrade (CURRENT_STATE's open item, pinned as it is)
        — `pair_reanchor_onto_relayed`;
      - the TX-only escalation whose circuit fails, so the call restarts break before make, and B44's commit when the
        direct path recovers — `pair_tx_only_restart`.
      **Risk:** low (tests only); the simulator may need a knob or two (the relay's quote delay, a key store that
      answers late).
- [ ] **1. The seated work out of the relay path** (LS008 5), one commit per part, each a structural move with its
      own unit test on fakes and no trace line changed: `LiveRelayStreams` (the announce and its repeat, the
      publishers, the subscriptions, the keyframe ask, a leaver's stream), `LiveKeyInstall` (`TakeKey`, `InstallKey`,
      V068's hold), `LiveSendAdaptation` (the quote, the pressures, the steadier). The path owns them and calls them
      where it does today; calls' few direct uses go through the session. **Risk:** low: the code moves as it is,
      first, so the later steps move sequencing into a path that holds only its sequence.
- [ ] **2. The liveness step to the session.** The participants' V067 step (its timer, the sample, the events it
      reports) moves from the path to the session, which owns the participants and their watch; the path says whether
      the seat carries the media. **Risk:** low-medium: the session takes its first timer through an outbox of its
      own (LS006: still passive, handed back by the runner); the `hop_v067_*` traces hold the step's timing.
- [ ] **3. The flight inside the relay path.** `TakeSeat(LiveSeatChoice)` runs the claim, the device's attach ticket
      (from the session's claim), the key, the take, the commit and the release as one flight with one generation.
      Calls' `ClaimHopAttachFlight`, `ReleaseHopAttachFlightOnError`, the body of `AttachLocalToSfuAsync` and the
      attach part of `CallHopPathSeatPorts` go. **Risk:** medium: the coalescing rules are race fixes from dogfood
      (a parallel attach detached a live one); the claim's result cases map one to one.
- [ ] **4. The held choice.** One held take in the path (the same relay coalesces, another waits, the latest wins), run
      at the flight's end after the host's `MayStart`; the hint's coalesced move (`PendingMove`) is the same holding.
      Calls' inbound gate, `DeferInboundSfuAttach`, `FlushPendingInboundSfuAttach` and `FlushPendingHopPrefer` go.
      **Risk:** medium-high: the "keep the flight, do not bump the generation" cases (V035's hint re-pick, the
      accept racing the owner's notice). Step 0's two traces hold them.
- [ ] **5. The pick's walk.** A ranked `LiveSeatChoice` is walked by the path: one relay's preparation (register the
      address, the circuit reach, dialable or skip) is the seat's (`LiveRelaySeat`), then take, next on a failure, `PickFailed{failures}` when none is left. Calls keeps the rank
      (`RankHopsForSoftMigrate`) and the failure's words. `TryPickHop`, `AttachPickedHop`, `OnPickedHopAttached` and
      `FailHopPick` go. **Risk:** low-medium (traced: a full relay passed over, every relay full).
- [ ] **6. Moves through `MoveSeat`.** `MayMigrate(RelayMove)` is asked inside, `SeatLeft` / `SeatTaken` reach calls'
      row, and calls' two moves (the re-pick's detach, the owner's move) are one command each. **Risk:** low-medium
      (traced: the one re-pick; the owner's move from step 0).
- [ ] **7. The attach wait and the relay planner's phase in the path.** `ExpectSeat`; the wait clears itself on a
      seat; its expiry is `SeatWaitExpired`; the phase is the path's state and `RelayStateChanged` feeds calls'
      progress, activity line and recovery reason. `BuildHopPlannerContext`, `SetHopPlannerPhase`,
      `OnAttachWaitTimerFire`'s dispatch and `Recovery()`'s reads go. **Risk:** low-medium: the traces carry each
      `report progress` line.
- [ ] **8. The settle and the hand-off.** The 3.5 s settle and a self hop's late announce are the path's; the picked
      relay's 2 s re-announce joins `LiveRelayStreams`' own repeat (the duplicate fan-out the traces show stays, pinned, until
      it is fixed in a named commit); #431's "keep the pair until the relay is heard" is the session's, beside
      `MayHandOffPair`. **Risk:** low.
- [ ] **9. Tell-the-host calls become events.** `OnSeatAnswered`, `OnSeatLive`, `OnReattaching`, `OnReattached`,
      `OnReattachSlow`; the engine's start and stop go to the session (it owns the engine, V057 1); calls' routing is
      `session.Handle(event)`. **Risk:** medium for ordering: an event runs after the step that raised it, where a
      callback ran inside it. Any callback whose move shifts a trace line stays a host call and is listed.
- [ ] **10. The upgrade and the standby inside the pair path.** The punch (`UpgradeToDirect`) and the standby's
      reach and `AddStandby` run on the path's own reach and transport; arm and disarm follow its phase and link kind;
      `PairPolicyChanged` re-asks `PathPolicy`. Calls' `Arm*`, `Schedule*`, `Cancel*` and `On*Fire` go. **Risk:**
      low-medium (traced: the standby's failover; step 0's flip and give-ups).
- [ ] **11. The re-anchor inside.** Reconnecting's reach, with the connect request's reach policy kept by the path, and
      its migrate; `OnNetworkMoved` decided by `DecideOnNetworkChange` inside. **Risk:** low-medium (traced: the
      re-anchor after a move, a link drop that reconnects).
- [ ] **12. The key wait whole.** `AwaitPairKey(who)` and `PairKeyArrived()`; each round is `KeyNeeded{who}` (calls
      asks its inbox); the give-up is `GaveUp{KeyTimeout}`, which calls words and reports as a failed connect.
      **Risk:** low.
- [ ] **13. The TX-only escalation and the pair planner's phase.** The circuit under the call, the break-before-make
      restart from the kept request, B44's commit when the direct path recovers, the health tick's TX-only check
      (`ExpectsRelay` from the host); `PairStateChanged` up. **Risk:** medium (B44's race).
- [ ] **14. Docs as built.** DESIGN § Components (the three parts' cards with their measured sizes), CALLS § Against
      the component rule and § Every class a call touches, THREADING § Owner runners.

**Pinned:** step 0's traces, then S2's, the byte pins and the screen pin, equal at every commit; the paths' own tests
on fakes (`live_relay_path_test`, `live_pair_path_test`) grow by each machine's transitions. **Expected, measured
after:** calls holds no `LiveRelayPath&` or `LivePairPath&`. Its 164 relay uses become about 40 calls on the session
(commands; reads of `RelayState` for V050's tables and the screen; the host's answers), and its 67 pair uses about 12
(commands and the two answers). `CallHopPath` goes from about 2790 lines (`.h` + `.cpp`) to about 2050, and
`CallDirectPath` from about 2400 to about 1900. `LiveRelayPath` goes from 1269 to about 800–1000 as the sequencer, with
the flight, the walk, the held choice and the attach wait in and its seated work out: `LiveRelayStreams` about 200,
`LiveKeyInstall` about 50, `LiveSendAdaptation` about 60, the liveness step about 120 more in the session, one relay's
attach preparation about 80 more in `LiveRelaySeat`. Its public surface shrinks from about 40 primitives (`ClaimFlight`,
`SetAttachingRelay`, `BeginAttempt`, …) to the commands, `RelayState` and `Handle`. If the sequencer lands above 1000
it stays one class (one state, rule 1); the number is a check, not a cut line. `LivePairPath` goes from 935 to about
1400, one sequencer with no seated work to take out. **Risk:** as each step says; the widest is that a race
fix kept in calls' flight code has no trace (step 0 lists the ones found). **Size:** L (about 1700 lines moved,
plus step 0's traces).

## S5e — One machine per fact (LS009)

[LS009](DECISIONS.md#ls009--one-state-machine-per-real-fact-planners-are-pure-functions-completions-carry-the-owners-epoch),
proposed 2026-12-04 and waiting for Hongwei; nothing starts before he accepts it. Design:
[DESIGN § One machine per fact](DESIGN.md#one-machine-per-fact-target). The inventory it works from:
[CALLS § State machines a call runs](../../docs/architecture/CALLS.md#state-machines-a-call-runs-as-built).

Rules for every step:
- Each step is one PR that removes one overlap.
- **It must take lines out of calls plus live on its own** (non-test `.h` + `.cpp`; baseline 37,253 on `main`
  2026-12-04). The expected reduction below is checked against the measure in the PR. A step that does not reduce
  does not land: it is redesigned or dropped.
- From step 1, every commit keeps the 38 traces (S2's 25 and S5d's 13), the byte pins and the screen pin equal.
  Where a merge changes the order in which reports go up, a pin of the observable comes first, and the trace line
  changes in a named commit that gives the reason.
- The riskiest merges come last.

The steps:

- [ ] **1. Pins first** (tests only; no product line). Bring S5d's step 0 to `main`: its simulator knob for this
      device's own relay and its 13 traces (`hop_attach_wait_expires`, `hop_notice_during_flight`,
      `hop_owner_moves_group`, `hop_reattach_steady_then_network_move`, `hop_own_relay`, `hop_stop_mid_pick`,
      `pair_key_wait_arrives`, `pair_key_wait_gives_up`, `pair_mobility_flip`, `pair_upgrade_gives_up`,
      `pair_standby_gives_up`, `pair_reanchor_onto_relayed`, `pair_tx_only_restart`), as they pin `main`
      (`3435a906a`, `3c5d03ee0`). S5d's two fixes (one announce per pick, and a stop fencing off a take begun before
      it) are separate `fix` PRs, outside S5e's line count. Then add the observables later steps must hold, as
      additions only:
      - a `status` line, which is the device's `CallMediaStatus`, `CallPhase` and `CallRecovery` whenever one changes,
        in every trace;
      - a trace where a superseded take reports nothing (`hop_superseded_take_silent`);
      - a trace where an inbound notice's failed take asks the owner (`hop_guest_attach_fails_asks_owner`, V029);
      - a trace where an accept's failed move ejects the joiner (`hop_accept_move_fails_ejects`, V062).

      Where one of these already shows in a trace, the trace is named instead of a new one being written.
      **Expected:** 0 product lines. **Risk:** low; the simulator may need a knob.
- [ ] **2. The claim's attach ticket goes** (CALLS C2; DESIGN row 11). `LiveMediaClaim` keeps the bound session and
      its token. The relay path's own coalescing on its attaching relay, which runs today when no seat is bound, is
      the only one. `CallHopPathSeatPorts`' five ticket fields and `CallDevice`'s lambdas go.
      **Expected:** −110. **Risk:** low-medium: this coalescing is a dogfood race fix. `hop_notice_during_flight`,
      `hop_owner_moves_group` and `hop_stop_mid_pick` hold it.
- [ ] **3. The participant's one enum; the bye's grace by admission** (CALLS #12, G8). `LiveParticipant`'s state is
      Admitted, Heard, Quiet, Gone or Left, in place of `in_session_` and the clock's three bools. The participant's
      admission number replaces K014's bye number: a rejoin is a new admission.
      **Expected:** −15. **Risk:** low: the V067 traces, `pair_link_gone_drops`.
- [ ] **4. The relay state is the path's** (CALLS #6 into #7). `LiveRelayPath` holds `LiveRelayState` (Idle, Waiting,
      Taking, Seated, Recovering, Stopped) in place of its flags. Calls' stored planner phase goes. `Apply` becomes the
      pure `DecideRelayIntent` at its 10 sites. The progress report is raised from the path's state change at the same
      points. **Expected:** −40. **Risk:** low-medium: each `report progress` line must stay where it is.
- [ ] **5. The pair state is the pair path's** (CALLS #5 into #8, part of #9). `LivePairPath` holds the pair's state
      (Idle, KeyWait, Connecting, Live, TxOnly, Reconnecting, Stopped). `direct_planner_phase_`, Arming and Stopping go,
      along with the `inflight_` and `key_waiting_` flags. The table is `DecidePairStep`'s.
      **Expected:** −40. **Risk:** low-medium: the 9 pair traces and S5d's 7.
- [ ] **6. The epoch at the entries** (DESIGN § The epoch rule: G3, G4, G10, G12, G13, G17–G19, C5, C6, A3). The
      session's envelope carries the path's epoch, and `LiveSession::Handle` checks it once. The path serials in
      `CallMedia` and their routing go. So do the connect sequence's `seq`, the key wait's and the timers' currency
      checks, and `stopping_` with its companion checks at 13 step entries. **Expected:** −70. **Risk:** medium: a
      stale check that also guarded a state (not just a number) must become an "expected state" in its event, and the
      traces hold each one.
- [ ] **7. The Status becomes a projection** (CALLS #4; G1). `CallMediaStatusOf(LiveCall, LivePathState)` replaces
      `SetStatus`, the `Note*` and `Report*` writes, `RequestDirectArming`, the arming ports and `media_cancel_gen_`.
      `LiveCall` keeps its call state and data. Pin first (step 1): the `status` lines stay equal. The internal
      `report progress` lines go in a named commit. **Expected:** −150. **Risk:** medium-high: the Status has memory
      today ("Hop for good"; Deciding bumps the cancel generation; an arming request moves it). The projection must
      reproduce each rule from the path's state, and the cycle's edge cases show only in the traces.
- [ ] **8. The pair's recovery acts in the pair path** (S5d's steps 10–13, redone on step 5's state). The upgrade, the
      standby, the re-anchor, the TX-only escalation and the key wait run in the pair path on its own state and link
      kind, and `CallDirectPath`'s `Arm*`, `Schedule*`, `On*Fire` and `Facts` glue go. **Expected:** −40, and it may
      be 0, because the acts (about 300 lines) move as they are. Land it only if the measure shows the reduction
      (DESIGN, LS009's open question 5). **Risk:** medium (B44's race).
- [ ] **9. The flight is the Taking state** (CALLS C1, C3, C4, G11). `TakeSeat(choice, why)` and one held choice in the
      path. `MayStart` is asked when a held choice runs (LS008's settled default). `TakeEnded{why, outcome}`
      replaces the seven `Finish*` / `Settle*` steps with one reaction, `DecideTakeEnded`: V029 asks the owner, V062 ejects, and a
      superseded take reports nothing. The claims, the inbound gate, `FlushPending*` and the path's flight API go.
      **Expected:** −120. **Risk:** high: these are dogfood race fixes (a parallel attach detached a live one; the
      accept raced the owner's notice; V035's never-bump). Step 1's traces and the unit test
      `InboundSfuAttachDeferredWhileSoftMigrateInFlight` hold them.
- [ ] **10. Docs as built.** CALLS § State machines a call runs (the counts measured again), DESIGN § Components (the
      path card: machine and executors), THREADING § Owner runners (the epoch rule), and live's docs README.

**Pinned:** the 38 traces, the byte pins and the screen pin, equal at every commit, except the named trace commits of
steps 4 and 7. The step functions' tables are tested on their own (`DecidePairStep`, `DecideRelayStep`,
`CallMediaStatusOf`, `DecideRelayIntent`, `DecideTakeEnded`). **Expected, measured after:** calls plus live about 600
lines fewer (range 400–850), machines 18 → 8, fences 36 → 19, and no writer of a media Status. **Risk:** as each step
says. The widest risk is a race fix that no trace holds; step 1 adds the ones found. **Size:** M (about 1,500 lines
changed, net about −600).

## S6 — Broadcast adopts the engine (after the lab confirms)

- [ ] The lab on real networks (Leo's pp-lab runner, pending): B-HARD-GROUP-CALL-NAT, the COLD phases and
      B-HARD-BCAST-NAT green on S5's build.
- [ ] `BroadcasterWorkflow`'s `Sender` and attach loop → a Tree `LiveSession`, `LiveRelaySeat` as Publisher; program,
      key, tips stay. Under LS007 its session has no participants (nothing knows its viewers).
- [ ] `BroadcastViewerWorkflow`'s attach, `FrameSink` and re-admit loop → `LiveRelaySeat` as Subscriber; the ticket
      and ladder (B007) stay and answer `ILivePolicy::Recovery`'s "ask" with the next relay. Under LS007 its session
      has one participant, the publisher; B010's stop stays broadcast's (DESIGN open question 10).
- [ ] Broadcast's two engines (its own playback and capture `MediaEngine`s, beside calls') become one shared engine,
      the open item S5 left.

**Pinned:** broadcast's three-node compose test, S2's broadcast traces (no migration, no rotation: B001, B004),
broadcast's frame context and stream id bytes. **Risk:** broadcast picks up call defaults; its policy is written
out in full, none inherited. **Size:** M (≈800 lines removed from broadcast).

## S7 — A neutral `live_*` wire (later, optional)

- [ ] Only with an item on the release-compatibility work list ([INVENTORY § 4](../release-compatibility/INVENTORY.md#4-release-1-work-list))
      and the range rule (RC001): new signals beside `call_*`, gated by caps, read and sent both ways while any
      supported release lacks them.

**Pinned:** the S2 byte pins stay for `call_*`; new pins for `live_*`. **Risk:** two wires to keep for the range's
length. **Size:** M, plus the compatibility item.
