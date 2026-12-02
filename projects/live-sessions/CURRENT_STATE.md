# Live sessions — current state

**Updated:** 2026-12-02  
**Phase:** S3 — legs and the data plane in live (`refactor/live-s3`, one PR for all of S3). S0 (#890), S1 (#903,
LS001–LS006 accepted 2026-12-01) and S2's pins (#904, #906, #908) are done. S3 so far: `feature/live` is in the gates
(no runner) with the simulator in `feature/live/testing/`; the engine through a neutral port (`IMediaSessionEngine`,
`MediaPacket` in media's common layer, `MediaEngineAdapter`) and `LiveEngineHandle` from `CallEngine` (calls keep the
old name as an alias until S5); `lib/live/LiveRole.h` (was `LiveSession.h`); `feature/live/LiveSession` — the engine,
one key ring per session (one behaviour change, `fix(calls)`: a reattach keeps the ring, so the previous epoch's grace
and a minted key's hold survive it; no golden trace changed), the participants' clocks; `LiveFrameChannel` (calls'
`CallHopMediaChannel`) on a published `LiveLegView` and closable `LiveSendPort`s.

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
5. **Next:** S3 on `refactor/live-s3` ([PHASES § S3](PHASES.md#s3--legs-and-the-data-plane-in-live)): `feature/live` in the gates, the neutral engine port with `LiveEngineHandle`, `LiveSession`, `LiveFrameChannel` (done), then `LiveRelaySeat` and `LivePairLeg`, `LiveDevice` — every refactor with S2's traces and pins unchanged (a behaviour change only in its own `fix` / `feat` commit, its trace diffs explained).

## Waiting on

- Leo: the pp-lab runner, before S6 (broadcast on the engine) — not needed for S2–S5.
