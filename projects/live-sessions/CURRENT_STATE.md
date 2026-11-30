# Live sessions — current state

**Updated:** 2026-11-30  
**Phase:** S1 — the design is written and waits for Hongwei's review; no code yet. Branch `docs/live-sessions-design`,
stacked on #889 (CR029 move 4).

Ordering and checkboxes: [PHASES.md](PHASES.md). Why: [DECISIONS.md](DECISIONS.md) (LS001–LS006, all proposed).

## Now

1. **S0, the bug fixes** (`fix/hop-media-channel`, its own PR): a guest reattach sealing with a stale key ring, the
   hop sender racing the relay's teardown, and the hop channel's two cleartext branches
   ([DESIGN § The bug class](DESIGN.md#the-bug-class-this-design-must-remove)). Not started on that branch yet.
2. **S1, this design:** awaiting review. Five open questions carry defaults
   ([DESIGN § Open questions](DESIGN.md#open-questions-hongwei-with-the-default-taken-if-none)).
3. **Next after acceptance:** S2, the simulator and the pins, before any path code moves (LS004).

## Waiting on

- Hongwei: the review (S1).
- Leo: the pp-lab runner, before S6 (broadcast on the engine) — not needed for S2–S5.
