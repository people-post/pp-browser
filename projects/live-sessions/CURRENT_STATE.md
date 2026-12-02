# Live sessions — current state

**Updated:** 2026-12-01  
**Phase:** S0 and S1 done; S2 (the simulator and the pins, LS004) next. No path code has moved yet.

Ordering and checkboxes: [PHASES.md](PHASES.md). Why: [DECISIONS.md](DECISIONS.md) (LS001–LS006, accepted
2026-12-01).

## Now

1. **S0, the bug fixes — done** (PR #890): a guest reattach seals with the session's current ring, the hop sender no
   longer races the relay's teardown, and the hop channel's cleartext branches fail closed
   ([DESIGN § The bug class](DESIGN.md#the-bug-class-this-design-must-remove)).
2. **S1, this design — done:** Hongwei accepted LS001–LS006 as written on 2026-12-01; the five open questions took
   their defaults ([DESIGN § Open questions](DESIGN.md#open-questions-hongwei-with-the-default-taken-if-none)), and
   the decisions LS001–LS003 amend or supersede say so
   ([DESIGN § Status lines](DESIGN.md#status-lines-that-change-on-acceptance)).
3. **Next: S2, the simulator and the pins** (LS004), before any path code moves: the clocks injected into the path
   code first, then `pp_live_testing` (manual clock and owner, `SimNet`, `SimRelay`), the golden traces against
   today's `CallHopPath` / `CallDirectPath`, and the byte pins for every path signal and sealed frame.

## Waiting on

- Leo: the pp-lab runner, before S6 (broadcast on the engine) — not needed for S2–S5.
