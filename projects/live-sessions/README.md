# Live sessions

**Status:** Design accepted (Hongwei, 2026-12-01); LS007 (session and participants) proposed 2026-12-03, awaiting
Hongwei. Today: [CURRENT_STATE.md](CURRENT_STATE.md)  
**Owner:** Hongwei + agents  
**Stable refs:** [CALLS.md](../../docs/architecture/CALLS.md), [THREADING.md](../../docs/architecture/THREADING.md),
[RUNTIME_COMPOSITION.md](../../docs/architecture/RUNTIME_COMPOSITION.md), [TEST_STRATEGY.md](../../docs/ops/TEST_STRATEGY.md),
the `live` capability's [docs](../../capabilities/live/docs/README.md)

## One-line goal

One live-session engine in the `live` capability: a `LiveSession` per session (participants by role, epoch keys,
liveness, one writer of its state), its legs (a direct pair leg, a relay seat), a path manager (choice, standby,
re-anchor, migrate, reattach) and three topologies (pair, hop, tree). Calls and broadcast compose it and fill three
ports (`ILiveAdmission`, `ILiveSignals`, `ILivePolicy`). This replaces the hop and direct data paths calls holds today
(`CallHopPath`, `CallDirectPath`, about 8000 lines with their parts), and lets `live` leave pp-browser when a second
app needs it ([CR027](../capability-repos/DECISIONS.md#cr027--layered-repos-each-born-on-demand-instead-of-one-capabilities-repo),
[CR028](../capability-repos/DECISIONS.md#cr028--pp-node-becomes-repo-ready-in-place)).

## Why

- **Code quality.** The group path is one 3400-line object (`CallHopPath`, with `CallHopMediaChannel`) whose data
  plane runs on three kinds of thread. Two bugs found on 2026-11-30 are of one class — a data thread holding
  something the owner replaces (a guest reattach seals with a stale key ring; the hop sender races the relay's
  teardown) — and the same file has two cleartext branches. The engine's rules (DESIGN § Threads) remove the class.
- **A second app.** Broadcast already shares live's vocabulary and seat (CR029 move 4), but each product runs its
  own attach, reattach, frames and keys. A second app needing calls-like or broadcast-like media would copy a third.
- **Earlier limits were caution, not principle** (Hongwei, 2026-11-30): "share mechanism only" (L001), "recovery stays
  with each feature" (L009), "only the data plane may split" (V057 6) and "the `Call*` names stay" (CR029 move 4).
  DECISIONS revisits each; the principles under them stay (single writer, no cleartext media, broadcast is not a big
  group call, no higher-layer vocabulary in ports).

## Scope

| In | Out |
|----|-----|
| The engine in `capabilities/live/src/feature/live`, its ports, events and threading rules | Invites, ringing, lifecycle, roster and guests, summaries, billing (calls) |
| Moving the mechanism of `CallHopPath`, `CallDirectPath` and their parts into it, behaviour unchanged | Tickets, programs, the ladder, tips, video levels, the viewer UI (broadcast) |
| Broadcast's attach / frames / re-attach on the engine (after the lab confirms) | Any wire change (a neutral `live_*` family is optional and later, S7) |
| A deterministic fake-network simulator and byte pins, first | The relay's serving side (pp-cpp-mesh, pp-node) |

## Documents

| File | Purpose |
|------|---------|
| [DESIGN.md](DESIGN.md) | The target (a `LiveSession` per session and a `LiveParticipant` per remote participant, LS007 proposed), threads, ports, what each of today's classes becomes, the simulator, wire, repo-readiness, risks |
| [DECISIONS.md](DECISIONS.md) | LS001–LS006 (accepted 2026-12-01), LS007 (proposed 2026-12-03), with what each supersedes or amends |
| [PHASES.md](PHASES.md) | S0–S7, one PR each, with pins, risk and size |
| [CURRENT_STATE.md](CURRENT_STATE.md) | Where it is now |

## Related

| Where | What |
|-------|------|
| [capability-repos](../capability-repos/) | CR029 move 4 made `live`; its follow-up (the hop / direct split) is this project |
| [p2p-av-calls](../p2p-av-calls/) | V039, V050, V054–V057, V062, V067, V068: what the call paths do today |
| [media-client-layers](../media-client-layers/) | L001, L002, L009, L013, L015, L016: the earlier split of shared layers |
| [peer-scoped-broadcast](../peer-scoped-broadcast/) | B001, B003, B004, B007, B009: what broadcast must keep |
| [call-path-resilience](../call-path-resilience/) | K001–K015: the pair leg's paths, standby and re-anchor |
| [release-compatibility](../release-compatibility/) | The rule a later `live_*` wire must follow |
