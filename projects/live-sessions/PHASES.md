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
         re-anchor, key wait) — the next design step.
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
