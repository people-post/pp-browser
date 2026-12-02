# Live sessions — current state

**Updated:** 2026-12-01  
**Phase:** S2 — the simulator and the pins (LS004). S0 (#890) and S1 (#903, LS001–LS006 accepted 2026-12-01) are
done; the clocks are injected (#904). No path code has moved yet.

Ordering and checkboxes: [PHASES.md](PHASES.md). Why: [DECISIONS.md](DECISIONS.md) (LS001–LS006, accepted
2026-12-01).

## Now

1. **S0, the bug fixes — done** (#890) and **S1, this design — done** (#903): Hongwei accepted LS001–LS006 on
   2026-12-01, the five open questions took their defaults, and the decisions LS001–LS003 amend say so.
2. **S2, the pins.** Done: clocks (#904), `pp_live_testing`, 25 golden traces — 9 of the 1:1 path
   (`call_live_traces_pair_test`), 14 of the group path (`call_live_traces_hop_test`), 2 of broadcast
   (`broadcast_live_traces_test`); where they live and how to regenerate them: [DESIGN § The fake-network
   simulator](DESIGN.md#the-fake-network-simulator-s2). Left: the byte pins (path signals' JSON, sealed frames, the
   control codec, the timing constants), and the scenarios PHASES S2 lists as not traced yet.
3. **What the traces show of today's paths** (pinned as they are; each a question before S4 moves the logic):
   - After a mesh stop and start under a hop call (the device's deps change: unwatch, rewire, watch), the hop path
     never reattaches through the new relay client: the old session's loss came while it was unwatched, and
     `OnRelayDepsChanged` only watches again. It keeps sealing into a client with no session (counted drops) until
     V067's cut-off asks to rejoin 30 s later (`hop_mesh_rewire`).
   - With no relay client at all (deps cleared), `CallHopMediaChannel`'s send function returns before
     `NoteOutboundDrop`: those frames are dropped uncounted, though S0 pinned "a send after the relay deps change is a
     counted drop" (`hop_mesh_rewire`: 13 counted of 25 in the first second).
   - After a failover onto the relayed standby, or a K011 rebind onto a relayed link, nothing re-arms the direct
     upgrade (only a connect, a network change or a policy change do): the call stays relayed unless the
     transport's own auto-migrate finds a direct link someone else built (`pair_relayed_standby_failover`,
     `pair_link_drop_quiet_rebind`).
   - Smaller: the first connect reports `connected` twice and `media-attempted` twice; an owner's attach fans out
     `call_sfu_attach` twice at once and again 2 s later; a voice-only call asks each publisher for a keyframe
     (`call_video_refresh`) on first subscribe.
4. **Next:** the byte pins (#906); the fixes for what the traces show (Hongwei agreed 2026-12-02: the hop reattach after a mesh rewire, the uncounted drops, re-arming the direct upgrade; broadcast's recovery rule); then S3.

## Waiting on

- Leo: the pp-lab runner, before S6 (broadcast on the engine) — not needed for S2–S5.
