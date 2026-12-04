# Threading and async execution

**Tier:** architecture  
**Related:** [LOGGING.md](LOGGING.md) (Module / façade / free-fn logger rules), [RUNTIME_COMPOSITION.md](RUNTIME_COMPOSITION.md) (runtime wiring), [UI_FUNCTIONAL_BOUNDARY.md](UI_FUNCTIONAL_BOUNDARY.md) (cross-thread UI rules), [CALLS.md](CALLS.md) (call media thread policy), [PLATFORMS.md](PLATFORMS.md) (wake / background sync), [OWNERSHIP.md](OWNERSHIP.md) (parent-only destroy / abort-before-join).

How pp-browser schedules work across threads: fixed roles, coordinator mailbox, Amp mesh pump, mesh-control waiters, and bounded worker pool.

**Code map:** `AppRuntime`, `CoordinatorThread`, owner threads, `WorkerPool` — pp-cpp-common (`common/runtime/`, `common/`), the product's owners in `src/feature/product/ProductOwners.h` (calls and broadcast name theirs: live's `common/live/MediaSessionsOwner.h`); Amp pump + mesh control — `MeshHost` (pp-cpp-mesh `host/`).

---

## Goals

1. **Predictable thread budget** — fixed roles instead of unbounded detached workers.
2. **Non-blocking product policy** — coordinator never waits on curl, UPnP, Argon2, or Amp dial waits.
3. **Explicit priorities** — call control and signaling must not sit behind 30s PollInbox.
4. **Single orchestration front door** — coordinator owns policy; handlers post events, not ad hoc cross-calls.
5. **Clean shutdown** — joinable workers; minimal `.detach()` (documented exceptions only).
6. **Hybrid ownership** — own threads for long-lived fixed-cardinality roles; share `WorkerPool` for heterogeneous / fan-out blocking work.

---

## Architecture

Fixed **roles** with a **coordinator mailbox**, **MeshHost-owned Amp pump**, **owner threads**, and a **bounded general worker pool**. Nothing parks a thread waiting on the mesh: every mesh wait is a completion (the mesh-control waiter pool was retired in thread-ownership t3-1).

```mermaid
flowchart TB
  UI["1 · UI thread<br/>SDL · RmlUi · controllers"]
  Pump["2 · Amp MeshPump<br/>MeshHost-owned · Drive on readiness or deadline"]
  Coord["3 · Coordinator<br/>mailbox · timer wheel · policy"]
  Pool["5 · Worker pool 2–4<br/>Critical · Normal · Background"]
  Plat["6 · Platform I/O optional<br/>Linux D-Bus notifier"]
  Media["Call media / ringtone<br/>per active call"]

  UI -->|"user intents"| Coord
  Coord -->|"blocking HTTP / LLM"| Pool
  Pool -->|"UI deltas"| UI
  Media -.->|"encode / capture"| UI
  Plat -->|"notification actions"| UI
```

### Hybrid ownership rules

| Own a thread when… | Share `WorkerPool` when… |
|--------------------|--------------------------|
| Role is long-lived, fixed cardinality, abort/join lifecycle of its own | Work is event-fan-out, sync I/O, or must compete under Critical/Normal/Background |
| Examples: Amp MeshPump, owner threads, MediaEngine, CallRingtone, MediaDeviceArbiter device thread, LAN mDNS, Linux notifier | Examples: libcurl PollInbox, LLM/tools, Argon2 unlock, SQLite writes, attachment drain queue, icon HTTP |

Contain unbounded item fan-out with **internal queues** on the shared pool (e.g. `AttachmentFetchWorkflow::DrainQueue`), not one thread per item.

### Role inventory

| # | Role | Owner | Blocking? | Responsibility |
|---|------|-------|-----------|----------------|
| **1** | **UI thread** | `Application` main loop | No | SDL events, RmlUi, controllers; drain UI mailbox via `RunUITasks()` |
| **2** | **Amp MeshPump** | `MeshHost` (`MeshPumpThread`) | No — short `Drive` | `MeshRuntime::Drive()` as datagrams arrive, when the runtime's next deadline comes (each drive says it: timers, resends, the link walk's keepalives and timeouts, io ticks; at most 1 s idle), or when another thread's change on the lane is due sooner (a post, a sooner timer, a reliable send, anything while it waits longer than the 50 ms housekeeping interval: `MeshRuntime::SetWakeHandler`); a full drain drives again at once. Before, an idle pump woke every 5 ms — 200 wakeups a second on an idle phone (#596). A wait that keeps ending for nothing (a socket "ready" with nothing to read) is never a spin: the pump waits plainly for a while, and a socket the poll sees hung up or closed is reported (a receive error checks and reopens it), the runtime's only driver (`ClaimDriver`: a drive from another thread is refused); the mesh's io lane — L4 engines and mesh control; Amp has no async reactor / no libp2p `io_context` |
| **3** | **Coordinator** | `CoordinatorThread` | No — dispatcher only | Priority mailbox; timer wheel; relay poll + hub policy (~1s); posts blocking work to pool |
| **4** | **Worker pool** | `WorkerPool` (2–4 threads) | Yes — only here for product HTTP/LLM/disk | libcurl HTTP, UPnP, Argon2, SQLite writes, LLM HTTP, attachment drain, L4 inbound handlers (chat / history / blob / announce / broadcast / DHT / directory) under MeshPump |
| **5** | **Platform I/O** | `ILocalNotifier` impls | Platform-specific | Linux: D-Bus watch thread. Android: JNI → coordinator wake |
| **6** | **Media sessions** (owner) | `AppRuntime` (`OwnerThread`, `pp-media-sess`) | No | Calls + broadcast control state — see [§ Owner threads](#owner-threads) |

**Call media** stays outside the general pool: dedicated capture / video / playout / ringtone threads per active call.

**AI turns** stay outside it too: a streamed answer holds its thread to the end, so `AgentSessions` runs turns on its own `AiTurnPool` (`kTurnPoolThreads`: the most thread turns at once, one for Home, two for next steps and stopped turns leaving). That pool is not behind the teardown gate; `AgentSessions` stops and joins its turns itself ([AGENT_CONVERSATION.md](../ui/AGENT_CONVERSATION.md#sessions-one-per-conversation)). Configure stays on the worker pool.

**Headless node** (`app/node/`): no UI thread; coordinator + MeshHost pump + pool.

### Steady-state thread budget (typical desktop, messaging on, no call)

~**main + coordinator + MeshPump + owner thread (1) + WorkerPool (2–4) + optional LAN mDNS + optional Linux D-Bus notifier** (+ SDL audio internals).

During an active call, add SDL capture/video/ringtone threads.

See [RUNTIME_COMPOSITION.md § Threading](RUNTIME_COMPOSITION.md#threading) for the wiring diagram.

---

## Scheduling API

Composition root: `AppRuntime::Initialize()` / `Shutdown()` (from `Application` or `pp-node`). The mesh pump is started/stopped with `MeshHost::Start` / `Stop`.

| API | Runs on |
|-----|---------|
| `AppRuntime::PostUI` | UI (sequenced, drained each frame) |
| `AppRuntime::PostWorker(Critical/Normal/Background, …)` | Worker pool |
| `AppRuntime::PostCoordinator(Critical/Normal/Background, …)` | Coordinator mailbox |
| `AppRuntime::ScheduleCoordinatorRepeating` / `OneShot` | Coordinator timer wheel |
| `AppRuntime::PostWorkerNormal` / `Critical` / `Background` | Worker pool lanes |
| `AppRuntime::PostWorkerAndReplyOnUI` | Pool → UI |
| `AppRuntime::PauseBackgroundWork` / `ResumeBackgroundWork` | Coordinator + **general** pool only (not MeshPump / owners / media) |
| `MeshHost::MakeL4WorkerPost(executor)` | L4 work off the IO strand: the mesh's `work` / `blocking` executor (`MeshExecutors`, given per `MeshHost`; pp-browser: `AppRuntimeMeshExecutors` → pool Normal / Background) under MeshPump, inline on the driver for manual-drive harnesses |
| `AppRuntime::PostTo(OwnerThreadId, …)` / `ScheduleOn` | Owner thread (Media sessions); `CurrentlyOn` / `PP_ASSERT_ON_OWNER` for affinity |
| `MeshHost::IoLane()` (`MeshRuntime::IoExecutor`) | The mesh's io lane, a `pp::SerialExecutor`: mesh control posts, waits (lifecycle edges) and Amp-clock timers |
| `AppRuntime::MakeLaneForTesting()` | Tests with fake dial registries: a lane standing in for the mesh's, drained with Manual owners |

### Worker pool priorities

| Lane | Examples |
|------|----------|
| **Critical** | `AcceptInvite`, call control signaling that must not wait behind PollInbox |
| **Normal** | relay send/sync, chat history HTTP, directory fetch, agent tool HTTP |
| **Background** | UPnP probe, reachability HTTP, compaction, prefetch, PollInbox |

### Coordinator timer wheel

Drives periodic **policy** (not Amp UDP drain):

- Relay poll: foreground ~2s; background none — push only, a wake resumes the paused work for 20 s (`BackgroundSyncScheduler.h`, P010); ~2s during a call in the background, 30 s when staying connected — `BackgroundSyncScheduler`, armed from `ConversationsHub::StartCoordinatorTimers`. Several relays (multi-relay R2): the preferred relay at that pace, the others at every 4th sync and on every forced one, each inbox one poll at a time on the Background lane, its batch taken in on Critical and acked on Normal (`RelayInboxCoordinator`); registration on the others is checked every minute on Normal (`RelayRegistrationsWorkflow`); a send tries the recipient's relays in turn on the worker that sends it (`RelaySendCoordinator`), and a stale list's card fetch waits there for at most 8 s
- Hub policy: peer sweep (`ConversationsHub`), then the session's mesh tick — the directory, a phone's listen, mDNS, reachability UX (`SessionMesh::OnMeshTick`, reported by the hub) (~1s). The reachability UX may run the app's reachability callback there while the UI clears it: `ProductMesh` sets, clears and runs it under one lock, so a cleared callback never runs again (the app's only posts to UI)
- The Brief LLM token (the session's, `BriefLlmTokenRenewal`, CR029 move 2d): checked every 10 min while messaging runs, started and stopped where the hub's timers are (`HubLifecycleListener::StartSessionTimers` / `StopSessionTimers`); a renewal due runs on a Normal worker, one at a time, not again for 30 min after a failure
- Peer idle sweep: ~15s internal where applicable

Amp UDP drain is **MeshHost MeshPump**, not a coordinator timer.

Push wake (`PushWakeJni` → `RequestWakeSync`) posts an immediate **Critical** coordinator message.

### Cross-thread rules

- **UI** owns RmlUi and controller mutations. Post via `AppRuntime::PostUI`.
- **UI delivery (hard):** a non-empty UI mailbox must be drained and Presentable soon — power-save must not starve it. `PostTask(UI)` → `SetUIWakeCallback` → `Backend::RequestForceFrame` (force next poll + `WakeEventLoop`). Idle wait is **Poll + ≤50ms Delay slices** (never `SDL_WaitEventTimeout`). See [PLATFORMS.md](PLATFORMS.md). How long a frame may wait is `FramePacing.h`: 2 s idle, 0.55 s while a ring or call panel shows; a call's new video frame wakes the loop itself (`SetOnVideoFrame` → `CallVideoFrameWake` → `RequestForceFrame`: at most once per 66 ms, one frame at 15 fps; a frame held back in a window is woken for by a coordinator one-shot when the window ends). The wait is a condition variable `RequestForceFrame` ends at once; SDL input is still polled every ≤50 ms slice. One wake is one loop turn: the flag and its wake event are taken together, and a wake event whose flag a turn already took is dropped without ending the next wait (`EventLoopWake`, `src/foundation/platform/ui/host/`).
- **Worker pool** runs sync libcurl (30s timeout), LLM/tools, relay orchestration.
- **Coordinator** runs fast policy only; must not block — enqueue to pool.
- **Amp MeshPump** runs short `Drive` only; must not run curl / Argon2 / long DB.
- **No mesh waits on threads:** a dial / association / probe / key arrival is a completion (callback, `PostAfter` deadline). `AmpParkUntil` survives only in manual-drive test harnesses, where the waiter is the sole Amp driver.
- **Pause/resume:** `AppLifecycle` uses `AppRuntime::PauseBackgroundWork` / `ResumeBackgroundWork` on background/foreground. In the background the work keeps running while something holds it — stay connected (P011), a call (`SetLiveSessionOn`, from `CallStack`; 5 s grace after it ends), a push's wake window (`OpenWakeWindow`) — and pauses when the last one lets go (one locked reconcile; pause/resume only set flags, so any thread may call). The mesh pump follows mesh lifetime (stop with `MeshHost::Stop`), same idea as media.

### UI delivery pipeline

Coordinator / workers push deltas; they must not assume paint. Four stages:

```text
Produce (coordinator / worker)
  → PostTask(UI) + RequestForceFrame
  → Frame drain (ProcessEvents returns → RunUITasks → Update → Present)
  → Chrome observation (mounted DOM + hit targets — not “bool dirty” alone)
```

| Stage | Contract |
|-------|----------|
| Produce | May run off UI; do not mutate RmlUi / shell chrome here |
| Mailbox | `AppRuntime` sequenced UI queue; `HasPendingUITasks()` is observable |
| Drain | Idle wait must return within ≤50ms when forced / woken; cap idle ≤2s always |
| Observe | Call ring visibility = `RemountCallChrome` into mounts; SyncLayout / toasts are also mailbox citizens — same SLA. Logs that prove state (`call_ring.active`) do **not** prove paint |

Do **not** couple relay poll cadence back to `ChatController::Update` for liveness. Poll stays on the coordinator (`ConversationsHub::StartCoordinatorTimers`); UI liveness is the frame loop’s job. Call-wake UI refresh is `ConversationsHub::SetOnParticipantWake` → `CallController::OnCallWake` (hopped to UI).

### Thread affinity

| Work kind | Run on |
|-----------|--------|
| RmlUi / shell / input | UI |
| Amp `Drive` / L3 mux affinity | **Sole Amp driver** — MeshPump, or the test harness Tick loop acting as Amp |
| Amp `PeerLinkManager` / `IChatPeerLinks` **mutations** | Amp IO strand (`MeshRuntime::PostToIo`) |
| Amp teardown (Abort / Close / DropLink / L4 `on_done`) | `MeshRuntime::PostDeferred` |
| Amp deadlines / sync windows | `MeshRuntime::PostAfter` (Amp clock) |
| Call-media leg deadlines / path timers | The runtime's io tick, on the timer clock the coordinator is given — monotonic in the product (`MonotonicClock`; amp's `WallClock` is system_clock, and a wall-clock step must not move a reconnect window), the harness's `VirtualClock` in tests; a deadline handed to amp is converted to its clock (`LiveLinkCoordinator`; constants in `LiveBundleLogic.h`) |
| Periodic sync / hub policy | Coordinator timers |
| libcurl, UPnP, Argon2, long DB | Worker pool |
| Waiting on the mesh | Nowhere — completions (`EnsureAssociation` callback, `PostAfter` deadline) |
| Mic/camera encode | Call media threads |
| Linux D-Bus | Notifier watch thread → UI activation handler |

**Hard rule:** only worker-pool threads may block on network or disk for longer than a few milliseconds, and never on the mesh. Amp data-plane progress is **exclusive** `MeshRuntime::Drive` on MeshPump (or the harness). Nested `Pump`/`Tick`/`Drive` is refused.

**Exclusive Amp Drive (hard):** Exactly one driver calls `Drive`/`Tick`/`Pump` per `MeshRuntime`. Product: `MeshPumpThread`. Tests: harness loop (`AttachAmpStack` default `AttachDrive::Manual`, VirtualClock); wall-clock harnesses such as pp-call-probe pass `AttachDrive::MeshPump` and run the product threading — a main-thread driver deadlocked whenever main waited on work that needed mesh progress. L4 services (punch, hop, broadcast, messaging, dial-back, DHT) are state machines on that thread via `PostToIo` / `PostDeferred` / `PostAfter` — they never call Tick to “unstick” a wait. Product `MakeL4IoPump()` is empty (MeshPump owns Drive). AttachAmpStack harnesses may use `MakeL4IoPump`→`Tick` only from sync `AmpParkUntil` on the harness thread (sole driver) — never from mux/`PostToIo`. Frame handlers may only parse + Post; Abort/Close/complete go on `PostDeferred` after mux stack unwinds. **Lock order: Amp strand → L4 owner mutex.** IO callbacks already hold the strand when they take an L4 coordinator's `mu`; an off-IO entry point that mutates under `mu` and calls back into Amp (`Links()`, session close) must enter via `MeshRuntime::WithIoLock` first (the circuit / media_relay servers and client coordinators `AbortInflight`, `LiveLinkCoordinator::Stop`) — `mu` → strand deadlocked against MeshPump (quit / Leave hang, 2026-09-25). Read-only accessors may take `mu` alone (leaf). **Inbound request answered from a worker:** bind with `InboundReplyPolicy(policy)` (no `read_once`), return `true`, and reply through `InboundReply` ([pp-cpp-mesh `l4/shared/InboundReply.h`](https://github.com/people-post/pp-cpp-mesh/blob/main/include/mesh/l4/shared/InboundReply.h)) — `ChannelSession` is IO-affine, and returning `false` / `read_once` closes the channel before the worker replies (every Amp direct-chat ack was lost under MeshPump until 2026-09-25; sends fell back to the relay after 4 s). See [ADR_LINK_PLANE](https://github.com/people-post/pp-cpp-amp/blob/main/docs/ADR_LINK_PLANE.md).

**Amp PeerLink strand:** `MeshRuntime` is the product entry (`WhenChannelOpen` / `BindChannel` / `SnapshotByPeerId` / `IsReachable`). Never stash `PeerLink*`. Prefer `IsReachable(PeerId)` over exact-key `IsConnected`.

**Punch / ACP:** Mux frame handlers only `PostToIo`. Sync-window burst via `MeshRuntime::BurstDial` (Amp-clock `PostAfter`, poll on `PostToIo`, Abort/`on_done` on `PostDeferred`). Sync `TryColdPunch` may `AmpParkUntil` only when the waiter **is** the sole Amp driver (test harness PumpAll); punch SM never invokes `IoPump`.

**Dial-back:** Constructed on `MeshRuntime&`; probe deadlines via `PostAfter`. The seed's side walks the requested targets as IO-strand completions (association or `PostAfter` deadline per target). Sync client `Probe` (`AmpParkUntil`) is for manual-drive harnesses.

**DHT / directory:** Constructed on `MeshRuntime&`. DHT has no IoPump (async-only). Directory sync `ListMeshNodes` uses `AmpParkUntil`. Chat/media settle timers prefer `MeshRuntime::PostAfter` via `AmpScheduleUntilSettled` (+ `MeshIoContext.post_after`).

**Windows SEH (punch):** Nested `Drive`/`Pump` under mux or `DrainPostedIo` (legacy sync `BurstDialCandidates` + `IoPump`) caused `0xc0000005` on MSVC. Product path uses `MeshRuntime::BurstDial` (Amp-clock `PostAfter`, Abort/`on_done` on `PostDeferred`); mux handlers only `PostToIo`. `AmpScheduleUntilSettled` must not `AmpParkUntil`+`IoPump` from channel callbacks.

**Peer honesty (Amp / peer streams):** do not park the **general** `WorkerPool` on peer-facing waits. Prefer async IO + local deadline + hard cancel. Call-media hello/ack is async+deadline; an inbound hello waiting for its media key is parked on the media sessions' owner (the device's doorway, `LiveDoorway`, answered when the key lands / the deadline passes / shutdown — `LiveInboundHandler`), not a blocked thread. Details: [SESSION_MACHINES.md — Peer honesty rule](../../projects/p2p-av-calls/SESSION_MACHINES.md#peer-honesty-rule-stream-waits).

### Amp / mesh executors

| Class | Dispatch | Examples |
|-------|----------|----------|
| **Pump (sole driver)** | `MeshPumpThread` | `MeshRuntime::Drive` |
| **IO work lane** | `MeshRuntime::PostToIo` | PeerLink mutations, SM steps, dial start |
| **Deferred teardown** | `MeshRuntime::PostDeferred` | Abort, Close, DropLink, L4 `on_done` |
| **Timers** | `MeshRuntime::PostAfter` | punch window, channel-open deadlines |
| **Off the IO strand** | The mesh's `work` / `blocking` executors (`MeshExecutors`; the app's `WorkerPool` lanes) | L4 inbound handlers, relay quote / attach, directory refresh, UPnP |
| **Compute / HTTP** | App `WorkerPool` | Brief HTTP, LLM, Argon2, SQLite |

Shared Amp helpers live in `pp-cpp-amp` + `pp-cpp-mesh`. Frame size caps: `pp::amp::AmpChannelLimits`.

### Mesh threads: control runs on the I/O lane

The mesh is a library ([projects/_archive/thread-ownership](../../projects/_archive/thread-ownership/DECISIONS.md)
T001 / T004 for the owner model it fits into), and its side of the contract — the I/O lane that
runs Amp **and** mesh control, the per-instance `work` / `blocking` executors, and the four rules (the
mesh never calls app code synchronously; it tells the app through events on the I/O lane; waits go
one way, app → mesh; control lives with its runtime) — is
[pp-cpp-mesh `docs/THREADING.md`](https://github.com/people-post/pp-cpp-mesh/blob/main/docs/THREADING.md).

pp-browser's side:

| Contract | pp-browser |
|----------|------------|
| Executors per mesh instance | `AppRuntimeMeshExecutors()` maps `work` / `blocking` onto the `WorkerPool` lanes |
| Inputs pushed, not pulled (rule 1) | `MeshHopPolicyFeed` computes hop candidates (contacts, directory, DHT, seeds) off the mesh's lanes → `MeshConnectivity::SetHopPolicy` |
| Events handed off (rule 2) | Handlers on the I/O lane post to the app's owners (`calls`, the coordinator) |
| Metrics registry per instance | `MeshHost(executors, MetricsRegistry::Global())` — the registry `/metrics` renders |

**Why the I/O lane.** Policy inputs are pushed, so evaluating them never calls into the app (the
contacts store — a mutex the UI holds, the first read loads from disk — the directory, the DHT), which
would stall packet handling. With no callouts there is no reason for a separate control thread, which
would also outlive the runtime its timers run against.

**Lifecycle edges stay synchronous.** The waits left are lifecycle edges only —
mesh start, stop and teardown, a rewire on a network-settings change (`SessionMesh::RefreshMeshCapabilities`),
messaging bring-up, and the calls stack binding its connectivity hooks — rare and user- or
bring-up-driven, never steady-state traffic. Each is bounded: a wait on the io lane holds it for at
most a drive turn (~5 ms) plus the edge's own work, and a wait on the calls owner is its current task
(owners never block); waits go one way (hub → calls owner → io lane), so none can close a cycle.
Turning them into events (an async hub mesh lifecycle, an async quit) would cost far more than it
saves; revisit if a rewire ever shows as a UI stall.

### Owner threads

Model ([projects/_archive/thread-ownership](../../projects/_archive/thread-ownership/DESIGN.md), T001): every piece of mutable product state has **one owner** — Mesh I/O (Amp drive, L4 protocol engines and mesh control — [§ Mesh threads](#mesh-threads-control-runs-on-the-io-lane)), Media sessions, or UI. Rules:

1. **One owner per object.** Public methods assert they run on it (`PP_ASSERT_ON_OWNER`, debug builds abort with the call site) or post to it.
2. **Messages between owners.** Posted closures carry values; shared views are immutable snapshots (`shared_ptr<const T>`). Ports are bound once, on the owner, and invoked there — never rebound from another thread.
3. **Owners never block.** Blocking work goes to the worker pool; the result is posted back.
4. **Data plane bypasses owners.** Capture → Amp send and Amp receive → playout stay direct (IO lock); only control goes through owners.
5. **Destroy on the owner.** `pp::Lifetime` covers queued callbacks.

`AppRuntime` hosts the owners next to the UI mailbox, behind the teardown gate (T002). The runtime names no owner: pp-browser registers its own at startup (`ProductOwners.h`: Media sessions, `kMediaSessionsOwner`, thread `pp-media-sess`; `ProductRuntimeConfig()` / `ManualOwnerRuntimeConfig()`). `AppRuntimeConfig::owner_threads`: **Dedicated** (product; own OS thread, named through `AppRuntimeConfig::name_thread`) or **Manual** (tests / harnesses: no thread — `RunOwnerTasks` / `RunAllOwnerTasks` drain on the calling thread, which is then `CurrentlyOn` the owner; `DrainWorkersThenUI` and `QuiesceForTeardown` pump manual owners). What runs where: **call state runs on Media sessions** (`CallStack`'s `RuntimeOwnerExecutor`, the one place that names the calls owner). Entry points (inbound call control, lifecycle Accept / Decline / Leave, roster fan-out, hop-migrate steps; T003), bridge / seat / topology / connect-coordinator steps and their timer hops all post there. The GUI posts intents and reads `CallUiState`, published after every owner task. The hub's lifecycle edges (build / reset / mesh start and stop / shutdown) use the executor's `RunAndWait`: the hub waits on the owner, which never waits on UI; a post the teardown gate drops runs inline, the caller standing in for the owner. A call-control send prepares on the sender and enqueues (Amp on Mesh I/O, relay fallback on a worker), never waiting for delivery. **Broadcast shares the thread with a runner of its own** (`BroadcastHub`, [§ Owner runners](#owner-runners)): its intents (watch / go live / stop / end) are the hub's tasks with results on UI, the GUI reads `BroadcastUiState` (published after every step; the frame counter is read live), the hub is torn down on the owner, and the broadcaster's announce is posted to UI, where the broadcast services' publisher signs it into the announce feed (`BroadcastServices`, owned by `BroadcastParticipant` while the mesh runs). `AppRuntime::RunAndWait(owner, task)` is the generic form `RuntimeOwnerExecutor::RunAndWait` builds on. Calls and broadcast each hold their own `RuntimeOwnerExecutor` (pp-cpp-common `common/runtime`) on the same owner: one fallback rule (UI without the owner) and per-executor after-task hooks, so neither runner publishes on the other's tasks. **Mesh control** — `PeerReachCoordinator` (steps and timers), `MeshConnectivity` with the `MeshMediaRelay` built on it (lifecycle edges wait there, listen registrations post there, the listen book is a snapshot, the relay-chosen notice runs there and consumers hop to their own owner), the rendezvous parks and `ReachabilityEngine` — runs on the mesh's io lane ([§ Mesh threads](#mesh-threads-control-runs-on-the-io-lane)). Candidate policy (rendezvous surface, seeds, punch introducers) is the app's: `MeshHopPolicyFeed` computes it on a worker and pushes it (`SetHopPolicy`); the mesh reads only the `MeshHopPolicy` snapshot (rule 1). Media consumers on other owners read this node's mesh from `MeshLocalView` (published while wired), never the `MeshHost` itself, and the mesh config from the hub's published `MeshConfig` snapshot, never its live `AppConfig`. Owner-internal steps carry `PP_ASSERT_ON_OWNER` (debug); mesh control asserts it runs on its lane. **Waits go downward only** (T004): UI → Media sessions → Mesh I/O; a component edge may `RunAndWait` on an owner below its caller, never above — upward is always a post.

### Owner runners

Each component tree on an owner thread is run by **one runner**, its root — the only type in the tree that posts, schedules or waits. The media-sessions thread hosts two: **`CallStack`** (the calls tree, `feature/calls`) and **`BroadcastHub`** (the broadcast tree, `feature/broadcast`); they share the thread (T001: one media thread) but not each other's objects. Live's engine (`feature/live`, live-sessions [LS006](../../projects/live-sessions/DECISIONS.md#ls006--lives-parts-are-passive-the-products-runners-run-them)) has no runner of its own: its parts are passive and each product's runner hosts the sessions it creates; this device's side (`LiveDevice`: the seat, the pair doorway, the relay view) is built by the app's session and lent to the runners, which drive it on the owner. The generic pieces live in pp-cpp-common (`common/runtime/`): `OwnerExecutor` (where a runner runs; tests pass a queue, `QueueOwnerExecutor`), `OwnerTasks` (one object's posts and timers, dropped with it), `OwnerOutbox<Event>` (a child's typed report to its parent; `MakeOwnerOutbox` binds one to a runner's tasks) and `OwnerSteps` (continuations waiting for their event). Whatever may outlive a runner — an I/O completion, a hook installed on another owner, an outbox copy — holds its tasks' shared handle (`OwnerTasks::Share`, `CallsLoop::Ref`), never the runner: once the runner closes its tasks (last, on its owner), late calls are no-ops. `scripts/check/check_owner_runners.sh` (CI lint) keeps posting, timers and waits in the runners. The rules, as the calls tree applies them:

1. **One queue.** `CallsLoop` holds the owner's events (`CallStackEvent`: plain data, one variant). Edge adapters enqueue from any thread; `CallStack::Dispatch` handles each event on the owner, in order. An event enqueued while one is handled runs after it (no re-entrancy). A priority lane (`EnqueueFront`) exists only for an ordering the enqueuer documents.
2. **Timers are delayed events.** A passive component reports its next deadline (`NextWakeAt`); its parent's `CallsWakeSlot` delivers the wake event then. Components never schedule.
3. **Passive components.** Commands and queries come down from the parent as method calls; a component answers (return values) or reports what happened in its own vocabulary as an event to its parent (`OwnerOutbox`, wrapped by each parent up to the queue). Components never post, never schedule, never call siblings, and never hand out callbacks that cross a thread. One allowance: a parent may hand an **owned** child a completion callback for a command — the child calls it only on the owner, from its own handler (it cannot outlive the parent, and the callback never leaves the subtree).
4. **Parents route.** A parent turns a child's event into commands to its other children; the stack routes only among its direct children, who delegate down.
5. **Async work carries its identity.** A command starts it; the result comes back as an event carrying the call id / attempt, and the receiver drops a stale one. Liveness is that comparison, not an object's alive flag; what is still queued or scheduled drops with the loop.
6. **Only edge adapters enqueue from other threads** (UI intents, relay / Amp receive, mesh hooks); they translate the external callback into an event and do nothing else.

**Multi-step flows** (reach → add → retry) are explicit steps: each step is an event carrying its identity (call id + attempt / generation), its handler re-checks that identity first, and the owning component keeps a small state (phase + attempt). A deferred step or a result's continuation waits in the component's `OwnerSteps` under an id; `Continue{id}` (or a result event carrying the id) runs it. No coroutines: between two steps anything else may run on the owner, and a separate handler per step keeps that gap visible (a `co_await` hides it).

**The calls tree:** the stack's inputs from other threads (network / mobility / inbound call control / relay chosen / signaling punch) are events; `LivePathMobility` and `LiveMediaClaim` are passive (mobility's re-evaluation is a delayed event); the device's parts (`CallDevice`) report through typed outboxes (`OwnerOutbox`, `SessionEvent` → workflow / topology / hop migrate): its follow-ups, timers and the relay-loss notice are events. Topology, hop migrate and planning cross threads only as events (their attach / migrate chains included); the group path's live part — its relay path (`LiveRelayPath`: the attach wait, the seat's recovery, the announce's repeat, the participants' liveness step) — is passive too: its timers are delayed events through the path's outbox (`LiveRelayPathEvent`), handed back to it by the path, and what its liveness step finds goes up as `LiveEvent`s through the session's outbox (`LiveSession::Outbox`; the call's `CallMedia` gives it the outbox, a `SessionEvent` back on the owner's queue, and hands each event to the group path). The session holds both paths and its participants (live-sessions S5c) and is written on the owner only: the workflow tells it who is in during the same owner step that writes the rows, and the screen reads its view (`LiveSessionView`, built whole on the owner) inside `CallUiState`, never the session. In the 1:1 bridge (`CallDirectPath`) its timers, its pair path's (`LivePairPath`: the upgrade, the standby, the re-anchor, the deferred-key poll — a delayed event per round, no worker), its start deferrals and its reach / migrate / bundle results are `DirectPathEvent`s; its entries (`StopMeshMedia`, answerer start, Retry / Resume) are owner-only. Received 1:1 media stays on the transport's I/O like the hop's frames (rule 4): the owner publishes the bound stream into an atomic receive gate, the hop's attached flag is atomic, and an unbound stream asks the owner for a rebind as an event. The pair path's connect sequence reports `ConnectEvent`s the same way; an inbound hello travels as an event holding its answer (`LiveInboundReply`), NACKed if dropped unanswered, so the transport's handler holds no component pointer. The UI edge (`CallUiBackend`) queues its commands on the stack's loop (`SessionsCommand`), behind the owner's events; `CallPresenter` (the call screen's decisions and buttons) sits above it on the UI thread and posts only to UI (the stack's ring callbacks arrive from other threads). **Tree:** the session manager owns the seat and both media paths (the 1:1 bridge and the group topology), so the synchronous hand-offs between them (stop before start, Direct → Hop) stay parent / child calls.

**Broadcast:** `BroadcastHub` runs the viewer and the broadcaster (both passive). Their reach / ticket / admission / attach / announce results and relay-session losses come back as `ViewerEvent` / `BroadcasterEvent`s through their outboxes, carrying the watch / show they belong to (a newer watch or show makes them stale; the attach's I/O-side "still wanted" check reads an atomic copy); re-admission and re-attach back-offs are delayed events, and so are the back-off's start-over (30 s Live / Listening after a recovery) and the viewer's give-up (30 s without media) ([B010](../../projects/peer-scoped-broadcast/DECISIONS.md#b010--relay-loss-recovery-only-end-ends-a-show-a-viewer-stops-after-30-s-without-media)). Frames stay on I/O (viewer) and the capture thread (broadcaster).

## Design principles

1. **Coordinator is a dispatcher, not a worker** — if it might block, enqueue to the pool; Amp UDP is MeshPump, not the coordinator.
2. **One policy front door** — timer wheel + wake paths; avoid UI-tick polling for sync.
3. **Priority is explicit** — three general-pool lanes, not ad hoc hop-off threads.
4. **Bounded concurrency** — fixed general pool; fixed mesh-control size.
5. **UI is pull** — workers/coordinator push UI deltas; UI never waits on network.
6. **UI mailbox liveness** — power-save is an optimization; it must not defer `RunUITasks` / Present until user input.
7. **Media is special** — do not run Opus/H264 in the general pool.
8. **Hardware never blocks control** ([L016](../../projects/media-client-layers/DECISIONS.md#l016--no-control-thread-waits-on-hardware-per-session-media-a-background-cleanup-devices-with-budgets)) — the calls owner, UI and mesh I/O never join a media thread or wait on an OS device or codec. `MediaEngine::Stop` retires the session and returns; the session joins its threads and releases its devices on a cleanup thread of its own. `MediaDeviceArbiter` runs each device family (audio, camera) on its own device thread; an operation past its budget makes that family "not responding" (refused at once, recovers by itself when the operation returns). Hardware video codecs run behind `GuardedVideoCodec`: a thread of their own, every call at most its budget, a hung one dropped and replaced.
9. **Join on shutdown** — abort inflight → stop L4 (MeshPump still drives their posted completions) → join MeshPump → free L4 → join general pool / coordinator. `AppRuntime::Shutdown` clears `ThreadRuntime::running_` then joins **before** uninstalling `WorkerDispatch`. In-flight `PostWorker` no-ops once `!IsRunning()` (and the pool no-ops once `stopped_`), so nested posts during join neither assert nor race onto another live worker. `ConversationsHub::RequestShutdown` (asked through the session, `ProductStack::RequestShutdown`) must run **before** that join so unlock → `EnsureMessagingReady` discards mesh bring-up instead of finishing Amp during join (StopMesh after a dead pool segfaulted).


### Clocks

| What | Clock |
|------|-------|
| A duration, a timeout, a backoff, a rate window, "how long ago" within this process | `util::MonotonicNowMs()` (pp-cpp-common v1.7.0) |
| A moment that is stored, sent, or compared with another device's (a message's time, a card's `issued_at`, an expiry from a server or a peer) | `util::NowUnixMs()` — Unix epoch ms, UTC |
| Days, dates, "Today", the time of day | local time, in the display only (`MessageTimeLabel`, the date strips) |

- **Why not the wall clock for durations:** `NowUnixMs` moves when the clock is set (network time, a manual change, a phone waking), and every duration measured with it moves too: a call taken as gone, a timeout at once, a backoff that never ends ([#896](https://github.com/people-post/pp-dude/issues/896)).
- **Why not `steady_clock` either:** it never jumps, but it is `CLOCK_MONOTONIC`, which stops while Linux and Android are suspended. `MonotonicNowMs` counts the time asleep (`CLOCK_BOOTTIME`; `CLOCK_MONOTONIC` on Apple; `GetTickCount64` on Windows), so code that tells "the app slept" by a gap between two steps (call liveness, the group-call sweeps, the no-media watch) still sees it. A short wait that never spans a suspend (a budget, a join, a poll) may use `steady_clock`.
- **One `now` never serves both kinds.** A function that checks a stored expiry and runs an in-memory timeout reads both clocks. A value of one is never compared with a value of the other, and a monotonic value is never stored or sent.
- **Times that cross modules move together:** the engine's receive / send / start times, the call's live-since, alone and join times and the route-change time are read by the call screen; all of them are monotonic.
- **Tests:** a class that takes a clock for its tests (`SetClockForTest`, a `now_ms` port) keeps taking it.
---

## Shutdown order (product)

```text
RequestExit → HideWindow (<100ms close feel)
→ AppRuntime::BeginShutdown (gen + 3s deadline + watchdog)
→ ProductStack::RequestShutdown → the hub's RequestShutdown → the session's participants' OnShutdownRequested, in reverse (calls: AbortCallMediaForShutdown; PrepareForTeardown non-blocking) → the mesh's SetStopping (circuit waits abort)
→ AppRuntime::QuiesceForTeardown(≤2s) — see Teardown quiesce
→ MeshHost::Stop (abort + stop L4 → join MeshPump → free L4 / Amp)
→ AppRuntime::Shutdown (coordinator ≤500ms + WorkerPool ≤500ms; detach+leak on timeout)
→ destroy hub / secrets / RmlUi / Backend::Shutdown
```

`ShutdownMessaging` above is `ProductStack::CloseProfile`: the hub's `Shutdown` (it lets go of the profile's stores
where it once freed them, and closes the session's runtimes at the steps it always did: My relays and the
registrations first, the status line's timer, the locker before the identity, the people we know and our own account
before the card readers unwire, the relay clients near the end), then the profile session closes the runtimes' profile
part (`SessionRuntimes::CloseProfile`: the key resolver, the directory nicknames, the key stores' keys) and the
profile (`ProfileData`, in that order), then the secrets. The runtimes themselves stay for the next profile; they go
with the session, after the hub, the mesh and the participants.

**The participants' hooks** (CR029 move 2a step 2a-3): the hub reports each point of its lifecycle to its one listener,
the session (`HubLifecycleListener`), on the thread it reaches that point on, and the session runs its participants
(`SessionParticipant`: calls, then broadcast) there, in registration order — in reverse on the way down
(`OnMeshMediaDetach`, `OnMeshStopping` / `OnMeshStopped`, `OnShutdownRequested`, `OnTeardownStarting`, the DEK
consumers' unregistering, `OnMessagingDropped`, `OnShutdown`). The mesh's points are the session's own (step 2a-4): the
hub says where messaging is (`BringUpMesh`, `StopMesh`, `OnMeshAttached`, `OnMeshTick`, `RefreshMeshCapabilities`, the
network change, …) and the session's mesh part (`SessionMesh`) runs the mesh's sequence there, the participants' mesh
hooks at its points. The threads: UI for the profile's points (`OnStoresOpened`, the DEK consumers, the teardown's),
`OnObservedAddressChanged` and `OnMeshMediaRebound`; the unlock's thread for `OnMessagingBuilt` / `OnPolicyPrefs` after a
discarded bring-up (UI, or the PIN unlock's worker); the session's mesh bring-up worker for `OnMeshServicesStarted` and a
restart's stop; the roster writer's thread for `OnGroupRosterChanged`; any thread for `OnLocalNetworkChanged` and
`OnShutdownRequested`. The session reads its list under a lock (a copy per point), as the hub read its participants.

**Budgets:**
- Window hide: immediate on `Backend::RequestExit` / start of `Application::Shutdown`
- `CallDirectPath::PrepareForTeardown(0)`: abort + generation bump only (no sleep-spin)
- `CallRingtone::StopAndJoin(≤500ms)`; `MediaEngine::Stop` returns at once (drains an in-flight send only); the engine's destructor waits ≤5s for retired sessions to clean up, then leaves a stuck one to the process exit
- `MediaDeviceArbiter::ShutdownDefault(≤1s)`: runs queued device closes, then joins the device threads (before `SDL_Quit`)
- `CoordinatorThread::Shutdown` / `WorkerPool::Shutdown`: join ≤500ms; on timeout detach and leak until process exit
- Full graceful exit target: ~3s wall clock; `AppRuntime` watchdog calls `std::_Exit(0)` at deadline as **last resort** if joins hang

### Teardown quiesce

Owners post raw `this` onto the worker pool, coordinator and UI mailbox, but teardown frees them (hub, call stack, caches, …) **before** `AppRuntime::Shutdown` joins those threads — and profile reset never joins at all. One gate in `AppRuntime` covers every mailbox (dogfood 2026-09-24 SIGSEGV; audit of ~15 owners):

| State | Posts (`PostWorker*` / `PostCoordinator*` / `PostUI*` / `PostTo`) | Timers | Entered by |
|-------|------------------------------------------------------|--------|------------|
| **Open** | run | fire | start, `ReopenAfterTeardown` |
| **Draining** | queued ones still run; posts from **inside** a running task (continuations, e.g. `call_leave` send) accepted; posts from outside (mesh threads, fresh work) dropped | dropped | `QuiesceForTeardown(budget)` |
| **Closed** | every queued / new post no-ops | dropped | end of the drain (success or budget) |

- `QuiesceForTeardown` resumes paused pools, pumps the UI mailbox when called on the UI thread, and waits until no gated work is pending or running (its own enclosing task excepted). Returns **false** at the budget: work is still running — do not free what it may touch.
- Quit (`Application::Shutdown`): the app asks the session (`ProductStack::RequestShutdown`; before the app initialized, `AbortParticipantsForShutdown` after it), then the 2 s budget (inside the 3 s watchdog). On false: `ProductStack::FlushForExit` (the hub's `FlushForExit`) and leak messaging until exit (the whole `ProductStack`, the profile's stores and the session's runtimes with it).
- Profile reset: 10 s budget, then `ShutdownMessaging` (the hub, then the runtimes' profile part and the profile's stores close: before the files are wiped) and `ReopenAfterTeardown` before re-initializing (`ProductStack::OpenProfile`: the stores, the runtimes' profile part, then the hub). The stop is asked of the session (`ProductStack::RequestShutdown`). On false: reopen, `ProductStack::CancelShutdownRequest`, report "try again" — nothing freed.
- `ReopenAfterTeardown` bumps an epoch: posts and one-shot timers from before the quiesce stay dead; repeating timers resume (GUI timers must survive a reset — owners cancel their own).
- **Knowing a post was dropped** (pp-cpp-common v1.6.0): every `Post*` returns `false` when the gate refuses it (it never runs). One accepted, or a one-shot timer set, in epoch E that has not run when `AppRuntime::TeardownEpoch()` moves never runs. Code that waits for its own post (a drain step, a change notification, a wake) keeps the epoch it read **before** posting and takes a later, different epoch as "dropped", for certain: no timeout guesses. No callback on drop, on purpose: the drops that matter happen after teardown freed what the task points to. Example: `AttachmentFetchWorkflow` (its drain step, change post and budget wake; a transfer of the run before a reset stores nothing and holds nothing).
- `DrainWorkersThenUI` is a no-op once quiesced (the quiesce already drained). Otherwise it waits until every Critical / Normal worker task posted before it has **finished** — and what those tasks posted onto those lanes while they ran — then sits behind each owner thread → UI (pp-cpp-common v1.5.1; before, a marker task could run on a free pool thread beside an earlier task still running). Work posted after it began is not waited for, nor is the Background lane. From a worker task it does not wait for the calling task itself.
- A post a mailbox drops unrun (stopped pool / owner) settles its gate count on destruction, so it cannot stall a later quiesce.
- Per-owner guards remain only for owners that die **mid-life** on their own strand (`pp::Lifetime`, [OWNERSHIP.md](OWNERSHIP.md#lifetime-ticket--invalidate)); do not add per-owner gates for teardown.

Tests free owners the way the app does: `common/tests/TeardownLikeTheApp.h` (`pbr::test`). A test holds a hub, an outbox or a controller that posts raw `this` in a `test::TestOwner<T>` (built in place, used through `->`, freed when the holder goes or on `Free()`; declared after the fakes and ports its posts reach), or frees its `unique_ptr`s with `test::FreeLikeTheApp(a, b, …)`. Both run `QuiesceForTeardown` (the quit budget, 2 s) on the test's thread, free the owners in the order given, then `ReopenAfterTeardown`: what an owner queued runs while it is alive, a post made after the quiesce is dropped, and the next test starts open with a new epoch. A quiesce that runs out fails the test that left the work and leaks the owners instead of freeing them under it, as quit does. A test that starts the runtime frees them before `AppRuntime::Shutdown`, as the app does. A test that stops the runtime and the UI mailbox (`AppRuntime::ShutdownUI`) before it frees anything, as the call-stack compositions do, leaves nothing to run and needs neither.

Timeline marks (grep `[startup]`): `shutdown_begin`, `shutdown_window_hidden`,
`shutdown_context` (call_active / connect_inflight / worker_queued),
`shutdown_abort_call_media_done`, `shutdown_stop_mesh_done`, `shutdown_runtime_join_done`,
`shutdown_backend_quit_done`, `shutdown_complete`.

### IStoppable lifecycle (shutdown contract)

Owners stop children with a fixed sequence — do not destroy while a joinable thread may still run:

```text
RequestStop(gen) → Drain(deadline) → Join(deadline) → destroy
```

**`Stop()` is idempotent.** Amp L4 protocols / transports (`*Protocol`, `*Coordinator`, `Amp*Transport`, `LiveLinkCoordinator`) return early unless started: the owner's explicit `Stop` before `MeshHost::Stop` does the work, and the destructor's `Stop` runs when the Amp runtime may already be freed (a second `RemoveProtocolHandler` locked a freed runtime mutex — pp-call-probe teardown hang, 2026-09-25 — and dropped a replacement owner's handler).

**Calls + mesh stop order** lives in one place, the session's `SessionMesh::StopMesh` (CR029 move 2a step 2a-4; pp-call-probe keeps its own copy of the same order): the participants' `OnMeshStopping` (calls: `PrepareForMeshStop`, bracketed by circuit aborts) → the relay client closes → LAN and messaging's Amp transports detach (= destroy; `ConversationsHub::DetachFromMesh`) → `MeshHost::Stop` → the participants' `OnMeshStopped` (calls: `FinishMeshStop`) → the host freed.

| Owner | Notes |
|-------|--------|
| `CallStack` / `CallDirectPath` | bump connect generation; `AbortConnectSequence` / `PrepareForTeardown(0)`; media engine budgeted joins |
| `ConversationsHub` / `MeshHost` | `RequestShutdown` / `shutdown_requested_`; the hub asks the session to stop the mesh (`StopMesh`, reported where it once stopped it), which stops L4, joins MeshPump and frees it through the mesh's owner, `ProductMesh` |
| `AppRuntime` / `ThreadRuntime` | `BeginShutdown` then budgeted coordinator + WorkerPool |
| LAN mDNS | stop advertise / join watcher before mesh destroy |
| `ILocalNotifier` | `Shutdown` before UI mailbox teardown |
| `CallRingtone` | `StopAndJoin(budget)` before `SDL_Quit` |
| `MediaDeviceArbiter` (default) | `ShutdownDefault(budget)` after the runtime joins, before `SDL_Quit` — released leases close on its device thread |

Sync façades reject new work when `AppRuntime::IsShuttingDown()` (debug log + `Error("shutdown in progress")`):
`CallStack::TryEnsureCircuitHopReachable`, `CallStack::TryEnsurePeerReachable`,
`CallHopPath::MaybeSoftMigrateToSfu` (+ Async),
`AmpCircuitHopReach::TryEnsureHopReachable` / `TryEnsurePeerReachable`,
`CallDirectPath::StartConnectSequence`, the session's `SessionMesh::StartMesh`, hub `EnsureMessagingReady`.

Parent-only destroy: children request stop; only the owner joins and drops (`OWNERSHIP.md`).

### Cancel / Abort contract (async waiters)

Shutdown and Leave already use **generation invalidate** (`connect_generation_`, `media_cancel_gen`, Amp `AbortPending`). The missing rule is how that interacts with **local waiters** (`connect_worker_inflight_`, promise/cv, one-shot timers):

```text
Invalidate (bump gen / cancel flag)
→ Interrupt (cancel timers, AbortPending, stream reset, cv.notify)
→ Complete waiters for this epoch (failure path or abort clears the token)
→ optional Drain(budget) → Join → destroy
```

**Invariant — arm ⇒ complete on cancel:** whoever arms a waiter owns finishing it when that work is aborted. If abort **cancels** the only callback that would have cleared `inflight` / completed a promise, the abort path must clear/complete it itself. Anti-pattern: `CancelCoordinatorTimer` then spin-wait on a flag that only that timer cleared.

| Path | Contract |
|------|----------|
| Product quit / UI | `PrepareForTeardown(0)` = Abort only (no sleep-spin) — [Shutdown order](#shutdown-order-product) |
| `CallDirectPath` stop / retry | Calls-owner state. `StopMeshMedia`, Retry and Resume are owner-only (asserted); every stop reaches them through the owner's events. What the bridge still has queued drops with its direct-path generation |
| `CallDirectPath` Connect | `AbortConnectSequence()` bumps the send gen and calls `LivePairPath::Abort()`: cancels watchdog / retry timers and the pending `PeerReachCoordinator` reach (completes inline), **clears** `InFlight`; completes no hook |
| Cross-planner SoftMigrate | Lifecycle `media_cancel_gen`; late Direct/Hop work no-ops — [CALLS.md](CALLS.md) / V037 |
| Amp circuit / punch | `AbortPending` + Alive checks — [OWNERSHIP.md](OWNERSHIP.md) |

Session machines: timeout / cancel / Detach must complete through the machine ([SESSION_MACHINES.md](../../projects/p2p-av-calls/SESSION_MACHINES.md)).

### Shutdown latency checks (manual)

Scenarios and their pass bars:

| Scenario | What to stress | Pass |
|----------|----------------|------|
| Idle mesh | messaging up, no call | p95 close→window-gone &lt;100ms; p95 process-exit &lt;3s |
| Mid-ring | ringtone playing | same; ringtone join ≤500ms or detach |
| Mid-connect | call-media Connect inflight | `shutdown_context connect_inflight=1`; no hang |
| Mid-SoftMigrate | SoftMigrate / SFU attach in flight | SoftMigrate rejects after BeginShutdown |
| Mid-attachment sync | attachment fetch / peer blob on WorkerPool | WorkerPool join ≤500ms or detach+leak |

Checklist: titlebar/OS close, Accept-dialog quit while ringing, quit during group SoftMigrate, quit during unlock→EnsureMessagingReady. Grep logs for `[startup] shutdown_*` and watchdog / detach warnings.

**Watchdog (last resort):** `AppRuntime::BeginShutdown` arms a detached thread that `std::_Exit(0)`s at the 3s deadline if the process is still alive. Prefer budgeted joins; the watchdog only covers stuck cases that ignore budgets.
---

## Known debt

| Item | Location | Notes |
|------|----------|-------|
| Sync L4 test wrappers | AmpCircuitHopReach / AmpMediaRelayClient / SoftMigrate sync façades | Product paths Async; sync wrappers for tests (empty-pump park); gated when `IsShuttingDown` |
| Detached WorkerPool / coordinator on join timeout | ThreadRuntime::Shutdown | Loud log + `unique_ptr::release`; process must exit soon (watchdog ≤3s) |
| Call ringtone playback | `capabilities/calls/src/lib/call_audio/CallRingtone.cpp` | Async `Stop` uses joinable `joiner_`; budgeted `StopAndJoin` before `SDL_Quit`; speaker via a shared `MediaDeviceArbiter` lease |
| Media device open / close / reopen | `capabilities/media/src/lib/media/MediaDeviceArbiter.*` | One device thread per family — audio (mic + speaker) and camera — for every SDL open, close and reopen (no open races another holder's close); holders do I/O through `AudioDeviceLease` / `CameraDeviceLease`; `Acquire*` / `Reopen` block the caller at most the open budget (`MediaDeviceBudgets`) — never the UI thread; a family past its budget is refused at once until it recovers (L016). Camera: `SetCameraEnabled` (UI) only records the request + display rotation; the engine's video thread takes the lease, owns the local encoder, and reports a failed open through `TakeCameraFailure` (polled by `CallController`) |
| Linux notifier → coordinator | `LocalNotifier_Linux.cpp` | Activations post to UI today; coordinator mailbox optional |
| SQLite + mutex | thread stores | No dedicated DB thread — safe if conventions hold |

---

## Related third-party threading

| Library | Model | Policy |
|---------|-------|--------|
| `pp-node` status HTTP | its own thread, a poll loop (`foundation/sockets`) | Status server only (not mesh) |
| libcurl | Sync on caller | General WorkerPool only |
| SQLite | Caller + mutex | Pool for long writes |
| SDL3 | Internal audio/camera | Unchanged |

---

History (dated changes, phases): [projects/_archive/thread-ownership/CURRENT_STATE.md](../../projects/_archive/thread-ownership/CURRENT_STATE.md).
