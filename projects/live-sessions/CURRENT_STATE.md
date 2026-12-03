# Live sessions — current state

**Updated:** 2026-12-03  
**Phase:** S5's first PR (S5a) on `refactor/live-s5`, verified locally: the signals port, the announce, the relay leg,
`KeyNeeded`, the error codes and words; next S5b — the mechanical renames and the `capabilities` CI job. S4 merged
(#939), S3 (#923).
S0 (#890), S1 (#903, LS001–LS006 accepted 2026-12-01) and S2's pins (#904, #906, #908) are done.
LS007 (session and participants, [DESIGN § Target](DESIGN.md#target)): accepted by Hongwei 2026-12-03, with the vocabulary S5b's renames apply (LS003).

Ordering and checkboxes: [PHASES.md](PHASES.md). Why: [DECISIONS.md](DECISIONS.md) (LS001–LS006, accepted
2026-12-01).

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
   - ~~With no relay client at all, `CallHopMediaChannel`'s send function dropped frames uncounted~~ — fixed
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
5. **S3, legs and the data plane in live — done** (`refactor/live-s3`, [PHASES § S3](PHASES.md#s3--legs-and-the-data-plane-in-live)),
   one commit per step; every refactor kept S2's 25 traces and the byte pins equal:
   - `refactor(live): feature/live joins the capability gates (S3)` (the simulator to `feature/live/testing/`);
   - `refactor(live): a neutral engine port; media adapts MediaEngine to it (S3)` (`MediaPacket`,
     `IMediaSessionEngine`, `MediaEngineAdapter`; `MediaEngine.cpp` untouched);
   - `refactor(live): CallEngine becomes LiveEngineHandle, over the engine port (S3)`;
   - `refactor(live): LiveSession.h becomes LiveRole.h`;
   - `fix(calls): one key ring per call's hop path; a reattach keeps it (LS002 rule 3)` — the one behaviour change
     (a reattach keeps the previous epoch's grace and a minted key's hold; two failing-first tests; no trace changed);
   - `refactor(live): participant liveness's clocks move to lib/live; the windows stay calls' (S3)`;
   - `refactor(live): LiveSession — one per session, its key ring, participants' clocks and engine (S3)`;
   - `test(calls): the roster-left hop test attaches on the owner, as the session manager does`;
   - `refactor(live): LiveFrameChannel on published views and closable send ports (S3)`;
   - `refactor(live): LiveRelaySeat — a session's seat on a media relay; calls' hop path takes its seat through it (S3)`;
   - `refactor(live): LivePairLeg — a session's pair leg; calls' 1:1 path connects and receives through it (S3)`;
   - `refactor(live): LiveDevice — this device's side of every session, built by ProductStack and lent to calls (S3)`.
   Calls keep `CallEngine`, `CallHopMediaChannel` and `CallMediaConnectCoordinator` as aliases until S5's rename.
6. **S4, the path manager behind `ILivePolicy` — done** ([PHASES § S4](PHASES.md#s4--the-path-manager-behind-ilivepolicy)),
   on `refactor/live-s4`, one commit per step; every refactor keeps S2's 25 traces and the byte pins equal:
   - `test(calls): pin the guest reattach's schedule` — it was a literal (400 ms × n) pinned nowhere; on the
     simulator it runs at once, 400 / 800 / 1200 ms after the quick failures, then every 4.2 s (the last backoff and
     the 3 s slow retry: not every 3 s, as the constant alone reads);
   - `refactor(live): ILivePolicy — what a live session may do, asked of the product (S4)` (the port and
     `FakeLivePolicy`; it differs from the sketch: `QuoteGate`, no `Rates` yet, one loss kind);
   - `refactor(calls): calls answer ILivePolicy with today's decisions (S4)` (`CallLivePolicy`; `LiveSession` takes
     the policy; calls' hop path, 1:1 path and media read through it);
   - `refactor(live): LivePathManager — a session's moves onto relays, its attach wait and seat recovery (S4b)` (from
     `CallHopPath`; `ILivePolicy::AttachWait`);
   - `fix(calls): the guest reattach retries every 3 s once its quick attempts are spent` — the one behaviour change
     so far: the steady pace is the named 3 s (`kGuestReattachSlowRetry`, CALLS.md), not 4.2 s; the pin moved with it
     (failing first), no golden trace changed.
   - `test(calls): pin the 1:1 path's timings — re-anchor, settle, reserve, grace, connect, key wait, answerer hold
     (S4c)` — named where tests reach them; a finding kept: the settle's 2.5 s is overtaken by the re-anchor's 2 s
     retry when a reach is in flight;
   - `refactor(live): LivePairPathManager — a pair's upgrade, standby, re-anchor and TX-only escalation (S4c)` (from
     `CallDirectPath`; `LiveLoss` gains the pair's path, direct link and standby).
   Merged (#939).
7. **S5a, calls' paths toward policy** ([PHASES § S5](PHASES.md#s5--calls-paths-shrink-to-policy)), on
   `refactor/live-s5`, one commit per step; every commit keeps S2's 25 traces and the byte pins equal:
   - `refactor(live): ILiveSignals — how a session's control reaches its participants (S5)`;
   - `refactor(calls): calls answer ILiveSignals with today's call_* wire (S5)` (`EncodeCallLiveSignal` pinned against
     call_path_signal_pins_test's bytes; the group path's seat notices, trouble, refusal and keyframe asks go through
     it; the device's punches and give-up encode through it);
   - `refactor(live): a seat's announce and its 2 s repeat move to live, through ILiveSignals (S5)`;
   - `refactor(live): LiveRelayLeg — a seat's streams and the participants' liveness tick, reported as LiveEvents (S5)`
     (the first `live_event` types and `LiveErrorCode`);
   - `refactor(calls): calls' error words leave live; calls' notices carry their keys, the copy check goes (S5)` (only
     the app probe's `last_error` reads differently: the key for those four notices);
   - `refactor(live): a pair's offerer reports KeyNeeded; calls' 1:1 path answers with its key resend (S5)`.
   Then: `fix(calls): calls' worded media errors reach the user as worded, not as "Something went wrong"` (a
   user-visible fix: a refused guest, "no media path", "away too long", the 1:1 key timeout all read the generic error
   on main); `refactor(live): the relay leg installs the session's keys and runs adaptation (S5)`; `refactor(live): the
   relay leg takes and keeps the seat — the attach, its commit and the reattach attempt (S5)`; `refactor(live):
   LiveKeyWait — a pair leg's wait for the session's key (S5)`.
   `CallHopPath` 3346 → 2806 lines, `CallDirectPath` 2422 → 2407: what is left in each, and why, is in PHASES § S5.
   For S5b: the session owning its legs' give-ups as events through its outbox (they come back as return values or
   host calls today). Next: S5b
   (the renames, LS003; the `capabilities` CI job for `-DPP_CAPABILITIES=live` headless).
   Open: one shared media engine (calls' stack still builds it) for S6; the quality label keys in live's
   `common/media/CallMediaHealth` are the app's words (with S5b's moves or after).

8. **LS007, session and participants: accepted by Hongwei** (2026-12-03). Hongwei asked whether a call could be
   framed per peer. On main a call touches 81 classes, and state about a remote participant sits in 29 of them under
   three keys ([CALLS § Every class a call touches](../../docs/architecture/CALLS.md#every-class-a-call-touches-as-built)).
   The proposal: a product and its UI see only `LiveSession` ("me": path, capture, keys, recovery) and `LiveParticipant`
   ("them": stream, liveness, sender state, stats; in a pair, the link), and everything else sits behind the session
   ([DESIGN § Target](DESIGN.md#target), [LS007](DECISIONS.md#ls007--session-and-participants-the-only-things-a-product-and-its-ui-see)).
   Its five open questions are settled (DESIGN, 6–10; 9 took the alternative: the session's `LivePairPath` owns the
   pair link). It adds the `LiveParticipantId` rename to S5b and
   S5c's five steps, pins first ([PHASES § S5](PHASES.md#s5--calls-paths-shrink-to-policy)).

## Waiting on

- Leo: the pp-lab runner, before S6 (broadcast on the engine) — not needed for S2–S5.
