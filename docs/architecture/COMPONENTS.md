# Components — a component is what it owns

**Tier:** architecture  
**Related:** [OWNERSHIP.md](OWNERSHIP.md) (parent-only destroy), [COMPOSITION_VOCABULARY.md](COMPOSITION_VOCABULARY.md) (no upward concepts through ports; mechanism vs decision), [THREADING.md](THREADING.md) (owner threads, published views, owner runners), [TESTING.md](TESTING.md) (design as oracle, tiers), [SRC_LAYOUT.md](SRC_LAYOUT.md) (layer edges); applied first by live-sessions [LS007](../../projects/live-sessions/DECISIONS.md#ls007--session-and-participants-the-only-things-a-product-and-its-ui-see) and its cards ([live-sessions DESIGN § Components](../../projects/live-sessions/DESIGN.md#components))

## Rule

**A component is defined by what it owns.** A class, or a few classes, is one component when all five hold:

1. **One state, owned end to end.** The component creates that state, changes it, tears it down and handles its
   failures, and nobody else writes it. Never split one state across components: that was the V047 lesson, where the
   hop topology and its migrate workflow shared one hop state by reference and needed three port structs to join
   ([V057](../../projects/p2p-av-calls/DECISIONS.md#v057--the-calls-media-is-the-paths-only-way-to-the-engine-parts-report-events) 6
   put it back in one object).
2. **One thread for that state.** The owner thread runs control. Data threads read a published view (a
   `shared_ptr<const>` swapped whole) and write only atomics and counters the owner reads
   ([THREADING § Owner threads](THREADING.md#owner-threads)).
3. **One reason to change.** A file that changes for two unrelated reasons (a wire format and a retry schedule, say)
   is two components.
4. **A narrow surface.** Commands come in and events go up. A component never reaches into a neighbour. Decisions come
   from a policy port, so the component holds the mechanism and the product the decision
   ([COMPOSITION_VOCABULARY § Ports](COMPOSITION_VOCABULARY.md#ports)).
5. **Testable alone,** with fakes of its neighbours and ports ([TESTING § Design as oracle](TESTING.md#design-as-oracle)).

This is a **repo-wide** convention (features, capabilities, mesh, UI presenters). Who destroys whom stays in
[OWNERSHIP.md](OWNERSHIP.md), and what a port may say stays in [COMPOSITION_VOCABULARY.md](COMPOSITION_VOCABULARY.md).

## Litmus

| Ask | One component | Two, or one state split |
|-----|---------------|-------------------------|
| Who writes this field? | Only its methods, on its owner | A sibling holds a reference and writes it too |
| Which thread touches it? | The owner; data threads see a published view | A data thread reads owner members or a captured reference the owner replaces |
| Why did this file change in the last ten commits? | One story (e.g. "the relay seat") | Two stories (e.g. "the seat" and "who picks the hop") |
| How does it learn what to do? | A command, or an answer from a policy port | It reads a neighbour's state, or the product's enum |
| Can its test run without the stack? | Fakes of its ports | Only in the compose test |

## Granularity has a cost

Small components talk in messages, and a chain of five hops to make one decision is worse than one larger class.
The boundary test is **state ownership, independent testability and independent rate of change**, not line count.
A 2000-line component with one state, one thread and one reason to change is fine. A 200-line class that writes
another's state is not. Split along a state, never through one. Merge two components that always change together and
pass every message to each other.

## Component card

Every component in an architecture doc gets a card. An empty or "several" row is a finding.

| Row | What it says |
|-----|--------------|
| **Owns** | The one state, by name (e.g. "the relay seat: attach, subscriptions, the loss watch") |
| **Thread** | Its owner, and which data threads read which published view |
| **Commands in** | The methods its parent calls |
| **Events out** | What it reports up (its own vocabulary, through its owner's outbox) |
| **Policy asked** | The decisions it takes from a port instead of making them |
| **Fails how** | Its failures and what it reports for each (fail closed, counted, an event) |
| **Tested by** | Its unit tests with fakes, plus the pins or traces that hold its behaviour |
| **Size** | Lines today (`.h` + `.cpp`), and the target if it moves |

## Where this shows up

| Area | Good | Breaks the rule |
|------|------|-----------------|
| Calls / live | `LiveFrameChannel` (one data plane; the owner publishes `LivePathView`), `LiveKeyRing` (one ring per session, own lock), `LivePairPath` / `LiveRelayPath` (a path owns its link or seat, its streams and its recovery; choices from `ILivePolicy`) | `CallHopPath` and `CallDirectPath`: path mechanics, recovery, signalling and calls' decisions in one class; per-peer state in five layers ([CALLS § Every class a call touches](CALLS.md#every-class-a-call-touches-as-built)) |
| Ownership | `CallSessionWorkflow`, the one writer of the session rows (V055 1) | — |
| History | — | V047's split of one hop state across two objects joined by port bags (undone by V057 6) |

## Review checklist

- [ ] Can you fill in the component's card, each row with one answer?
- [ ] Is each field written by exactly one component, on one thread?
- [ ] Does any data thread hold a reference or closure to owner state that the owner may replace?
- [ ] Is a decision made inside the mechanism that should be asked of a policy port?
- [ ] Is there a unit test of the component with fakes, not only a compose test?
- [ ] Did the split add a message chain longer than the decision it carries?

## Stop short of

- Splitting by line count, or into one class per verb.
- A component per field: a state is what changes together under one rule.
- Policy ports for choices nobody makes differently (one product, one answer, no test needing another).
