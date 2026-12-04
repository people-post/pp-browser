# Live sessions — current state

**Updated:** 2026-12-04  
**Phase:** S5c merged (#948). **LS008 accepted (Hongwei, 2026-12-04); S5d next** (the paths run their own sequence:
[LS008](DECISIONS.md#ls008--a-path-runs-its-own-sequence-products-command-and-answer),
[PHASES § S5d](PHASES.md#s5d--the-paths-run-their-own-sequence-ls008)). Then S6 (broadcast on the engine),
which waits on the lab (Leo's pp-lab runner) and would take S5d's relay path. S5b (#943), S5a (#940), S4 (#939), S3 (#923), S0 (#890), S1 (#903) and S2's pins (#904, #906, #908) are
merged. LS007 accepted by Hongwei 2026-12-03.

Ordering and checkboxes: [PHASES.md](PHASES.md). Why: [DECISIONS.md](DECISIONS.md) (LS001–LS006, accepted
2026-12-01; LS007 accepted 2026-12-03; LS008 accepted 2026-12-04).

## Now

1. **S0, the bug fixes — done** (#890) and **S1, this design — done** (#903): Hongwei accepted LS001–LS006 on
   2026-12-01, the five open questions took their defaults, and the decisions LS001–LS003 amend say so.
2. **S2, the pins.** Done: clocks (#904), `pp_live_testing`, 25 golden traces — 9 of the 1:1 path
   (`call_live_traces_pair_test`), 14 of the group path (`call_live_traces_hop_test`), 2 of broadcast
   (`broadcast_live_traces_test`); where they live and how to regenerate them: [DESIGN § The fake-network
   simulator](DESIGN.md#the-fake-network-simulator-s2). The byte pins (#906: path signals' JSON, sealed frames, the
   control codec, the timing constants). Left: the scenarios PHASES S2 lists as not traced yet.
3. **What the traces show of today's paths** (pinned as they are; each a question before S4 moves the logic). Three
   fixed on 2026-12-02 (Hongwei agreed), each with its golden diff explained in its commit:
   - ~~After a mesh stop and start under a hop call the hop path never reattached~~ — fixed (`5f504d6bb`):
     `OnRelayDepsChanged` takes a relay client with no session for a live hop call as a lost session and starts the
     guest reattach (same attempts, backoff, give-up); a rewire that keeps the client and its session does nothing.
     `hop_mesh_rewire` now reattaches at the rewire and the call never goes quiet.
   - ~~With no relay client at all, `LiveFrameChannel`'s send function dropped frames uncounted~~ — fixed
     (`0447deebd`): a counted drop, as S0 pinned (`hop_mesh_rewire`: 15 counted, the 12 of the stopped half second
     included).
   - ~~After a failover onto the relayed standby, or a K011 rebind onto a relayed link, nothing re-armed the direct
     upgrade~~ — fixed (`ba93cf42b`): a live call's move onto a relayed link starts the upgrade punches over, as a
     network change does (`pair_relayed_standby_failover`, `pair_link_drop_quiet_rebind`: back on direct 3 s after,
     a relayed standby behind it). The simulator's pair transport now models the auto-migration onto a direct link
     that lands (`840ba4028`).
   - Open: a re-anchor from Reconnecting onto a relayed link, and the TX-only escalation onto a circuit, still do not
     arm the upgrade (left as they were: the escalation's direct link is the one that failed).
   - Smaller: the first connect reports `connected` twice and `media-attempted` twice; an owner's attach fans out
     `call_sfu_attach` twice at once and again 2 s later; a voice-only call asks each publisher for a keyframe
     (`call_video_refresh`) on first subscribe.
4. **Broadcast's recovery — fixed** (`fix/broadcast-recovery`,
   [B010](../peer-scoped-broadcast/DECISIONS.md#b010--relay-loss-recovery-only-end-ends-a-show-a-viewer-stops-after-30-s-without-media), accepted
   2026-12-02): the broadcaster never ends a show on relay loss (Recovering, retries after 0.5, 1, 2, 4 s, then every
   5 s; only End ends it); the steps start over only after 30 s Live, so a flapping relay is retried ever more slowly
   (it used to be every 500 ms forever, and an outage of every hop ended the show at once); the viewer recovers the
   same way and stops after 30 s without media ("stream interrupted"). Both broadcast traces changed with it;
   `BroadcastRecoveryTest` pins the rule on the simulator.
5. **S3, legs and the data plane in live — done** (#923, [PHASES § S3](PHASES.md#s3--legs-and-the-data-plane-in-live)):
   `feature/live` joined the gates; the neutral engine port; the engine handle, the session (its key ring, the
   participants' clocks), the relay seat's data plane, the seat, the pair link and this device's side moved to live.
   One behaviour change: one key ring per call's hop path, a reattach keeps it (LS002 rule 3).
6. **S4, the path manager behind `ILivePolicy` — done** (#939, [PHASES § S4](PHASES.md#s4--the-path-manager-behind-ilivepolicy)):
   the policy port and calls' answers (`CallLivePolicy`), the relay side's moves, attach wait and seat recovery (S4b)
   and the pair side's upgrade, standby, re-anchor and TX-only escalation (S4c). One behaviour change: the guest
   reattach's steady pace is the named 3 s.
7. **S5a, calls' paths toward policy — done** (#940, [PHASES § S5](PHASES.md#s5--calls-paths-shrink-to-policy)): the
   signals port and calls' `call_*` mapping (byte-pinned), the announce and its repeat, the seat's streams, the
   liveness tick, the key install, adaptation and taking and keeping the seat in live; the pair's `KeyNeeded` and key
   wait; error codes in live, words in calls. `CallHopPath` 3346 → 2806 lines, `CallDirectPath` 2422 → 2407.
8. **S5b, the vocabulary — done** (#943, merged 2026-12-04; one PR; every commit keeps S2's 25 traces and the byte pins
   equal): the participant id is `LiveParticipantId`; LS003's vocabulary (Pair / Relay, `LiveMediaClaim`,
   `LiveKeyRing`, `LivePairPlanner` / `LiveRelayPlanner`, `common/live/`, `domain/transport/`, every other type `Live*`;
   the old → new table is in the PR); calls' aliases into live gone; the hop's seal context and `DecideCallPathPolicy`
   to calls; the paths folded — `LivePairPath` (link, recovery, key wait) and `LiveRelayPath` (seat, streams,
   liveness, recovery); the session's events through its outbox; the quality label keys to the app
   (`CallQualityText`); the `capabilities` CI job builds and tests live alone, headless. Left in live's names and
   strings, on purpose: wire strings, log tokens and logger names, the Diag lines' names, the mesh's and Amp's own
   API (`AttachAsLocalHop`, `ICircuitHopReach`, `MediaRelayErr::HopBusy`, …), the pair's seal context
   (`LivePairFrameContext` spells `call-media|` until the product passes it in), lowercase `call_id` fields and
   parameters (S5c's session API replaces them), and the English defaults of the details copy (`LiveDetailsCopy`) —
   these last three went in S5c.

9. **LS007, session and participants: accepted by Hongwei** (2026-12-03). Hongwei asked whether a call could be
   framed per peer. On main a call touches 81 classes, and state about a remote participant sits in 29 of them under
   three keys ([CALLS § Every class a call touches](../../docs/architecture/CALLS.md#every-class-a-call-touches-as-built)).
   The proposal: a product and its UI see only `LiveSession` ("me": path, capture, keys, recovery) and `LiveParticipant`
   ("them": stream, liveness, sender state, stats; in a pair, the link), and everything else sits behind the session
   ([DESIGN § Target](DESIGN.md#target), [LS007](DECISIONS.md#ls007--session-and-participants-the-only-things-a-product-and-its-ui-see)).
   Its five open questions are settled (DESIGN, 6–10; 9 took the alternative: the session's `LivePairPath` owns the
   pair link). It added the `LiveParticipantId` rename to S5b and
   S5c's five steps, pins first ([PHASES § S5](PHASES.md#s5--calls-paths-shrink-to-policy)).

10. **S5c, session and participants — on `refactor/live-s5c`** (one PR, pins first; every refactor commit keeps
   S2's 25 traces, the byte pins and the new screen pin equal). The traces carry a per-participant line and the call
   screen's people are pinned (`call_screen_members_test`); `LiveParticipant` is the session's, admitted by calls'
   workflow, its stream id computed once and its V067 clock its own; the session holds its relay and pair paths, the
   engine's start under the claim and the hand-off's check, and its outbox is `CallMedia`'s; the screen reads people
   from the session's view in `CallUiState` and hashes no stream id; mobility and the reach signals are addressed by
   participant; the pair's seal context is calls'; live says `session_id`. Left, on purpose (DESIGN § Components, "As
   built in S5c"): calls' two path classes still sequence the session's paths' own steps (the drivers are gone; the
   seat's leave, move and stop are session commands), the view has no level or stats, a participant's mobility class
   stays in `LivePathMobility` (caps arrive before the session admits anyone), the engine's per-stream decode is the
   S5 "Later" step. One fix rides along: the pair's policy and signals follow the participant the pair is with (it
   read whoever's caps came last). Classes a call touches: 82 (81 before), per-peer state in 24 places (29 before),
   one object per person
   ([CALLS § Every class a call touches](../../docs/architecture/CALLS.md#every-class-a-call-touches-as-built)).

11. **LS008 accepted (Hongwei, 2026-12-04), with one amendment; S5d next** (`docs/live-path-sequencing`, #950, docs
   only). S5c's honest measure: calls still sequence the paths. Counted on `main` after #948, `CallHopPath` uses the
   relay path 164 times and `CallDirectPath` the pair path 67 times. About 108 and 53 of those are steps, fences,
   claims and timers that belong in the paths; the rest are calls' commands, its answers and reads for its own V050 /
   V054 tables ([DESIGN § Paths run their own sequence](DESIGN.md#paths-run-their-own-sequence-ls008)). LS008: each
   path is a state machine that runs its own steps and timers; calls command what, answer the paths' questions and
   react to their events. `MoveSeat` becomes usable: calls' decisions come before the command or as answers the path
   asks, and the flight and the device's attach ticket run inside it. B010 becomes broadcast's answers to the same
   relay path. **The amendment:** `LiveRelayPath` is the sequencer only (one state machine and the flight, about
   800–1000 lines, not split); its seated work goes to three parts it owns — `LiveRelayStreams`, `LiveKeyInstall`,
   `LiveSendAdaptation` — and the liveness step to the session. The pair path has no seated work to take out. Both open
   questions took their defaults (a held take re-asks `MayStart`; the attach wait's expiry is an event). S5d: pins
   first (13 traces of sequences no trace holds yet), the seated parts out and the liveness step to the session, then
   7 relay steps, 4 pair steps, and docs.

## Waiting on

- Leo: the pp-lab runner, before S6 (broadcast on the engine) — not needed for S2–S5.
