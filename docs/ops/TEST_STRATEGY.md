# Test strategy (purposes, inventory, CI)

**Tier:** ops

How we stress and qualify **pp-node** (hop services) and **pp-browser** (product actions). Purpose IDs (`N-*`, `B-*`) are the vocabulary for multi-process work. Deploy smoke layers L0–L2 live in [IMAGE_SMOKE.md](https://github.com/people-post/pp-node/blob/main/packaging/pp-node/IMAGE_SMOKE.md).

**Doctrine** (design as oracle, tiers vs layers, push-down seams, promote failures downward, skip taxonomy, doc homes): [TESTING.md](../architecture/TESTING.md).  
**Hard lab** (forced A↛B / impairment ladder): [HARD_LAB.md](https://github.com/people-post/pp-node/blob/main/packaging/pp-node/HARD_LAB.md), [projects/hard-lab/](../../projects/hard-lab/).

Related: [BUILD.md](BUILD.md), [CALLS.md](../architecture/CALLS.md), [NETWORKING.md](../architecture/NETWORKING.md).

---

## Principles (ops)

Repo-wide decision rules live in [TESTING.md](../architecture/TESTING.md). This file applies them to hop/browser qualification:

1. **Design as oracle** — cases guard documented intent / purpose IDs, not the current call graph; see [TESTING.md § Design as oracle](../architecture/TESTING.md#design-as-oracle). Prefer narrowing or redesigning an over-wide case before heroic product fixes under harness constraints. Pre-existing cases may still mirror implementation — tighten them when spotted in the work at hand ([Legacy suites](../architecture/TESTING.md#legacy-suites)).
2. **Purpose-first** — pick the question (cite a purpose ID or doc sentence), then the cheapest layer that can answer it.
3. **Cost order** — unit → local integration (in-process / loopback) → deploy smoke → multi-node / hard lab.
4. **Hard filter** — if a failure mode reproduces with in-process loopback ([`loopback_partition_fixture.h`](https://github.com/people-post/pp-cpp-mesh/blob/main/tests/loopback_partition_fixture.h)), it does **not** belong in multi-node.
5. **Promote failures downward** — if smoke/hard-lab finds a policy bug that gtest can reproduce, lock it below; see [TESTING.md § When a higher tier finds a bug](../architecture/TESTING.md#when-a-higher-tier-finds-a-bug).
6. **Three kinds of testing** (orthogonal to tiers) — correctness / reliability / capacity; see doctrine.
7. **Do not merge** pp-node and pp-browser into one suite with shared pass criteria. Share fixtures where useful; qualify separately.

---

## Unit test conventions

**Agents:** follow this when adding GoogleTest suites that touch SQLite or on-disk profile data.

Same **parent-only destroy** idea as [OWNERSHIP.md](../architecture/OWNERSHIP.md): the fixture owns stores; destroy them before wiping the temp dir (child filesystem cleanup must not outrank the store owner).

### Temp data dirs + Windows file locks

On **Windows**, SQLite keeps `profile.db` (and WAL sidecars) locked until every open connection is closed. Calling `std::filesystem::remove_all(temp_dir)` while a store is still in scope throws:

```text
remove_all: The process cannot access the file because it is being used by another process.
```

Linux often masks the bug; **CI on Windows will fail**.

**Do:**

1. Create a unique temp dir: `temp_directory_path() / ("pp_<feature>_" + util::GenerateUuid())`.
2. Use a **`::testing::Test` fixture** with `SetUp()` / `TearDown()`.
3. Hold `SqliteThreadStore` and dependents in **`std::unique_ptr`**.
4. In **`TearDown()`**, destroy dependents first, then the store, **then** `remove_all`.

**Don't:** stack-allocate `SqliteThreadStore` and call `remove_all` at the end of a plain `TEST(...)` body.

**Canonical examples:**

| Pattern | File |
|---------|------|
| Store + schema helper | [`src/lib/storage/tests/sqlite_call_session_store_test.cpp`](../../src/lib/storage/tests/sqlite_call_session_store_test.cpp) |
| Two stores on the same `profile.db` | [`src/lib/storage/tests/call_store_contract_test.cpp`](../../src/lib/storage/tests/call_store_contract_test.cpp) (`CallStoreContractTest`) |

Minimal fixture skeleton:

```cpp
class MyStoreTest : public ::testing::Test {
protected:
  void SetUp() override {
    data_dir_ = std::filesystem::temp_directory_path() / ("pp_my_feature_" + util::GenerateUuid());
    std::filesystem::remove_all(data_dir_);
    store_ = std::make_unique<SqliteThreadStore>(data_dir_.string());
    ASSERT_TRUE(store_->ListThreads());
    // subject_ = std::make_unique<...>(store_->ProfileDbPath());
  }

  void TearDown() override {
    // subject_.reset();
    store_.reset();
    std::filesystem::remove_all(data_dir_);
  }

  std::filesystem::path data_dir_;
  std::unique_ptr<SqliteThreadStore> store_;
  // std::unique_ptr<...> subject_;
};

TEST_F(MyStoreTest, Example) { /* ... */ }
```

Per-operation SQLite helpers (e.g. `ICallMediaKeyStore::OpenDb()`) close after each call; the usual failure is **`SqliteThreadStore` left alive** through cleanup.

---

## Tiers (ops labels)

Same pyramid as [TESTING.md](../architecture/TESTING.md); labels used in this inventory:

```text
Tier A  Unit              logic, codecs, SMs, QoS rules
Tier B  Local integration real stacks, one machine (loopback / in-process multi-host)
        Deploy smoke      L0/L1 packaged node (IMAGE_SMOKE) — not stress
Tier C  Multi-node        isolation, deploy reachability, multi-process fan-out, capacity, soak, chaos
```

| Layer | Answers | Cost | Flake risk |
|-------|---------|------|------------|
| Tier A | Logic, codecs, SMs, admission, QoS | Lowest | Low |
| Tier B | Real stacks on one machine | Medium | Medium |
| Deploy smoke | Image/env/caps/reach from outside hop | Medium | Low–medium |
| Tier C | Topology, process isolation, capacity, long soak | Highest | Highest |

**AMP test suites (Tier A + B):**

| Target | Tier | Role |
|--------|------|------|
| `pp_amp_l1_test` … `pp_amp_integration_test` | A/B | AMP L1–link + integration — **pp-cpp-amp** CI (not built in pp-browser) |

**AMP integration matrix (`A-INT-*`, `A-ADV-*`):** owned by **pp-cpp-amp** (`pp_amp_integration_test`). Matrix: [pp-cpp-amp docs/testing/TEST_MATRIX.md](https://github.com/people-post/pp-cpp-amp/blob/main/docs/testing/TEST_MATRIX.md). Per-layer Tier A matrices: [docs/testing/L1_TEST_MATRIX.md](https://github.com/people-post/pp-cpp-amp/blob/main/docs/testing/L1_TEST_MATRIX.md) and siblings in pp-cpp-amp's `docs/testing/`.

---

## Product split

| Product | Stress surface |
|---------|----------------|
| **pp-node** | Concurrent clients against hop caps: circuit relay, media relay, dial-back, status HTTP, admission, fan-out QoS |
| **pp-browser** | End-to-end actions: invite → accept → media → leave; messaging; teardown; conflict |

Full GUI is the wrong default stress vehicle. Prefer thin clients / in-process compose; reserve GUI for sparse chrome checks (`B-UI`).

---

## CI ladder

| Gate | Contents |
|------|----------|
| **Every PR** | Tier A + stable Tier B compose set (below) + pp-node L0 if image/packaging touched; a capability folder's unit tests (`capability:<name>`) only when the PR touches it or what is below it ([SRC_LAYOUT § Capability folders](../architecture/SRC_LAYOUT.md#capability-folders)) |
| **Every merge to main** | Build CI's lint, the Ubuntu build with every test and the Linux package (`build.yml`; the other platforms wait for the nightly); lab smoke — the app lab's `smoke` scenarios on a CodeBuild runner, after the merge; blocks nothing ([§ Lab smoke](#lab-smoke)) |
| **Nightly** | Build CI on main, every platform: Windows, macOS, iOS, Android, calls alone (`build.yml`'s schedule; pp-node's editions are [pp-node](https://github.com/people-post/pp-node)'s CI, 09:41 UTC, skipped when main has not moved since the last nightly that passed; a failure opens or updates the issue "Nightly build fails on main", the next pass closes it). The app lab — `--suite app` and `--suite app-nat` on main ([§ Lab nightly](#lab-nightly)); later: heavier soak, L1, L2 `N-FANOUT` when stable, modest capacity (small N), `--suite mix` |
| **Weekly / pre-release** | `N-SOAK`, `N-CHAOS`, larger `N-CAP-*`, `B-CALL-HOP` on compose |
| **Manual dogfood** | Real phones, NAT, UPnP — never the only gate |

### Lab nightly

[`lab-nightly.yml`](../../.github/workflows/lab-nightly.yml) runs the app lab every night (07:17 UTC) on main, and on demand (Actions → lab-nightly → Run workflow: suites, scenarios, tags). Never on pull requests. It and [lab smoke](#lab-smoke) call one reusable workflow, [`lab-run.yml`](../../.github/workflows/lab-run.yml): build `pp-app-probe` and `pp-node`, run the suites (`--retry-failed --summary`), report.

- **Runner:** an ephemeral CodeBuild-hosted runner (project `pp-browser` in pp-runners-infra: privileged for Docker, `BUILD_GENERAL1_LARGE`, 240 min job timeout), started by the `codebuild-pp-browser-<run id>-<attempt>` label. Nothing is kept on the runner between runs: ccache lives in the Actions cache (saved by the nightly only) and the relay checkout and build are fresh each time.
- **Relay:** pp-relay-apis's local stack (below), from a checkout of [`people-post/pp-relay-apis`](https://github.com/people-post/pp-relay-apis) at `PP_LAB_RELAY_APIS_REF` (repository variable, default `main`: what prod runs) beside the workspace; the run records its commit.
- **Flakes:** `pp_app_lab.py --retry-failed` runs each failed scenario once more; passing then is a flake (listed in the run's summary), failing again a failure. `--summary <file>` writes every outcome as JSON.
- **Reporting:** [`lab_nightly_report.py`](../../scripts/test/lab_nightly_report.py) keeps one issue per failing scenario (label `lab-nightly`: opened, commented while it fails, closed the night it passes) and one per suite that did not finish. Issues carry the scenario, the first line of its error, the commit and the run link; profiles and logs of what failed are the run's artifact (14 days).
- **Idle until configured:** the secret `PP_LAB_RELAY_APIS_DEPLOY_KEY` (a read-only deploy key of the private pp-relay-apis) switches it on. Until then each run's first job says so in a notice and starts nothing.

### Lab smoke

[`lab-smoke.yml`](../../.github/workflows/lab-smoke.yml) runs the app lab's `smoke` scenarios ([§ Scenario tags](#scenario-tags-and-selection)) on a CodeBuild runner after every merge to main — `pp_local_test.sh run --suite app --tags smoke`, as the nightly runs its suites — with the same `--retry-failed` and artifact (`lab-smoke`, 14 days). The tier's budget is 15 min of scenarios ([release-compatibility § Regression suites](../../projects/release-compatibility/DESIGN.md#regression-suites)).

- **Blocks nothing:** it runs on the push to main, never on a pull request, and is not a required check. A failure shows on the commit and in the run's summary (`lab_nightly_report.py --no-issues`); the nightly keeps the issues.
- **One at a time:** a newer push replaces one still waiting for the run before it (`concurrency`, not cancelled once running). Merges that touch only docs (`docs/`, `projects/`, `*.md`) do not run it.
- **On demand** (Actions → lab-smoke → Run workflow): any tags, and `changed` — `origin/main` from your branch, a range, or paths — for the scenarios a branch touches; the two add up (clear tags to run only the change's).
- **Idle until configured,** as the nightly.

Capacity tests emit a **curve** (success rate / latency vs N). First qualify “does not crash and recovers”; then tighten SLOs.

---

## Test temp directories

Each ctest test process runs with a private `TMPDIR` (`scripts/test/private_tmp.sh`, applied to gtest targets on non-Windows native builds), so `ctest -j` is safe for fixtures using `temp_directory_path()`. Tests should still avoid shared fixed directory names.

## Core compose PR set (Tier B)

Keep these **PR-blocking** when `PP_BROWSER_BUILD_TESTS=ON` (desktop). They are the local stand-ins for call/hop correctness:

| Concern | ctest / sources |
|---------|-----------------|
| Direct call-media | `call_media_leg_coordinator_test` — [`capabilities/calls/src/domain/call_media/tests/call_media_leg_coordinator_test.cpp`](../../capabilities/calls/src/domain/call_media/tests/call_media_leg_coordinator_test.cpp) |
| Media relay fan-out | `media_relay_server_client_test` — pp-cpp-mesh [`tests/media_relay_server_client_test.cpp`](https://github.com/people-post/pp-cpp-mesh/blob/main/tests/media_relay_server_client_test.cpp) |
| Circuit + call-media | `amp_circuit_call_media_compose_test` — peer-id-only nest + private-MA hop-book poison contrast (hard-w5) — [`amp_circuit_call_media_compose_test.cpp`](../../capabilities/calls/src/domain/call_media/tests/amp_circuit_call_media_compose_test.cpp) |
| Circuit + media_relay | `AmpCircuitMediaRelayComposeTest` — a hop behind a circuit gets a nested link, a data lane and media both ways — pp-cpp-mesh [`src/reach/tests/circuit_hop_media_relay_test.cpp`](https://github.com/people-post/pp-cpp-mesh/blob/main/src/reach/tests/circuit_hop_media_relay_test.cpp) |
| AmpCircuitHopReach NAT policy | `amp_circuit_hop_reach_test` — skip EnsureAssociation / PreferredMultiaddr on nested; PeerId hop key; **dialable+DialInBackoff still Connected via circuit** — [`amp_circuit_hop_reach_test.cpp`](../../capabilities/messaging/src/feature/conversations/tests/amp_circuit_hop_reach_test.cpp) |
| Amp IPv6 dial preference | `reachability_test` / `amp_observed_addrs_test` / `mesh_hop_policy_test` — global `/ip6` > private `/ip4`; Reachable-via-v6; directory PreferredDial |
| Amp IPv6 dial smoke | `amp_ipv6_dial_test` — MemoryIo `/ip6` EnsureAssociation + PreferredMultiaddr prefers global `/ip6` |
| Circuit bridges | `circuit_relay_service_test` |
| Call phase SM | `call_lifecycle_test` — [`capabilities/calls/src/lib/calls/tests/call_lifecycle_test.cpp`](../../capabilities/calls/src/lib/calls/tests/call_lifecycle_test.cpp) |
| V037/V038 planner + TX-only | `call_lifecycle_test`, `call_topology_controller_test` (`InboundSfuAttachIgnoredWhenStatusDirectConnecting`), `call_tx_only_escalate_test` |
| Invite listen MAs (no mDNS) | `call_listen_addrs_logic_test` — V038 D3 |
| Answerer Kick / ScheduleStart → BeginSession | `call_answerer_kick_logic_test`, `call_media_bridge_answerer_start_test` — V038 D3 product glue; **MediaKey wait exhaustion → ConnectFailed**; **dialable DialInBackoff + circuit → no Ensure hammer / no ConnectFailed** |
| CSM Invite→Leave compose + inbound arms | `call_session_inbound_compose_test` — Invite→Leave, K-cycle, conflict, Decline, **outbound unanswered TTL**, **incoming expire → Idle**, MediaKey, HopRefuse, Broadcast, StartCall, Retry; **remote Leave/Ended/Decline → Idle**; Bridge offerer/KeyReady/ReleaseDirect |
| CallStack + CallUiBackend façade | `call_ui_backend_stack_test` — InitializeStores→BuildSessions + `BindTestMediaPath` → Available/InviteSeen→Accept→Leave, **Invite→InCall media path**, Decline, StartCall, Broadcast arm/accept, ResetSessions unavailable |
| Group CallStack product wire (N=3) | `call_group_stack_compose_test` — three CallStacks, A invites B+C: direct 1:1 at N=2 → SoftMigrate at N=3 onto one media_relay hop (in-process blind forwarder: subscribed streams only, never back to the sender); every side InCall/HopLive and decodes **each other publisher**; guest Leave keeps the remaining pair's audio; initiator Leave Idles all (**B-GROUP-CALL**) |
| Dual CallStack product wire | `call_dual_stack_compose_test` — Offer↔Answer Invite/Accept/InCall/Leave (**either side Leave Idles peer**); **Answer Decline → offerer Idle**; **K-cycle**; **Accept second invite ends prior** (B-CONFLICT) |
| N→planner select (Direct vs Hop) | `call_media_planner_select_logic_test` — joined N arms Hop (V050: ringing never counts); relay-cap SoftMigrate nudge gates |
| Direct / Hop planner tables (V039); connect-failure decision (B44) | `call_direct_planner_logic_test`, `call_hop_planner_logic_test` |

Run (from a configured desktop build tree):

```bash
ctest --test-dir build -R 'CallMediaDirect|CallMediaLeg|MediaRelayService|CircuitCallMedia|CircuitMediaRelay|CircuitRelayService|CallLifecycle|CallTxOnly|CallListenAddrs|CallAnswererKick|CallDirectPathTest|CallMediaPlannerSelect|CallDirectPlanner|CallHopPlanner|CallSessionInbound|CallUiBackendStack|CallDualStack|CallGroupStack|InboundSfuAttachIgnoredWhenStatus|AmpDirectChat' --output-on-failure --no-tests=error
```

Exact ctest names follow CMake target naming under `pp_browser_*`; adjust `-R` if a local tree renames targets.

### Local driver (lifecycle + suites)

[`scripts/test/pp_local_test.sh`](../../scripts/test/pp_local_test.sh) owns Docker hop **up / stop / clear** and calls the existing smoke scripts. Default hop file: [`docker-compose.relay-smoke.yml`](https://github.com/people-post/pp-node/blob/main/packaging/pp-node/docker-compose.relay-smoke.yml). `run --suite node` restages a **newer desktop `pp-node`** into the hop image when `dist/pp-node/docker/pp-node` is older than `build/src/app/node/pp-node` (avoids muxer failures against a stale packaged hop).

```bash
./scripts/test/pp_local_test.sh run --suite unit    # core compose ctest (no Docker)
./scripts/test/pp_local_test.sh run --suite call    # B-CALL-DIRECT thin client
./scripts/test/pp_local_test.sh run --suite conflict  # B-CONFLICT 3-peer thin client
./scripts/test/pp_local_test.sh run --suite msg-call  # B-MSG+CALL chat during/after call
./scripts/test/pp_local_test.sh run --suite node    # L0/L1/N-FANOUT/N-CAP N=4 (starts hop)
./scripts/test/pp_local_test.sh run --suite cap     # N-CAP-MEDIA sweep + N-CAP-CIRCUIT
./scripts/test/pp_local_test.sh run --suite soak    # N-SOAK (default 120s; PP_NODE_SOAK_SEC=3600 weekly)
./scripts/test/pp_local_test.sh run --suite chaos   # N-CHAOS kill-client + restart + pause
./scripts/test/pp_local_test.sh run --suite call-hop  # B-CALL-HOP thin client via packaged hop
./scripts/test/pp_local_test.sh run --suite msg-call-hop  # same-session chat during hop call
./scripts/test/pp_local_test.sh run --suite mix     # B-MIX + N-MIX + same-session hop chat (not in all)
./scripts/test/pp_local_test.sh run --suite ledger  # N-LEDGER, local processes (needs PP_LEDGER_ROOT built; not in all)
./scripts/test/pp_local_test.sh run --suite app     # app lab: scripted users on pp-app-probe over the real relay (not in all)
./scripts/test/pp_local_test.sh run --suite app-nat # the app lab with each user behind its own NAT (not in all)
./scripts/test/pp_local_test.sh run --suite app --tags smoke          # the lab-smoke set
./scripts/test/pp_local_test.sh run --suite app --changed origin/main # what this branch touches (nothing: no lab)
./scripts/test/pp_local_test.sh list --tags calls,groups              # scenarios, tags, what runs (no lab needed)
./scripts/test/pp_local_test.sh run                 # unit + call + conflict + msg-call + node (not cap/soak/chaos/call-hop/mix)
./scripts/test/pp_local_test.sh stop                # compose stop, volume kept
./scripts/test/pp_local_test.sh clear               # down -v + ready-file
```

`run` leaves the hop up unless `--down`. The hop image is built from `dist/pp-node/docker`; when that is missing (fresh checkout) `up` / `run` stage it from the desktop `build/src/app/node/pp-node`, and they restage whenever the desktop binary is newer. `scripts/platform/pp_node_package_linux.sh all` (stripped Ubuntu 24.04 build) still works and is what release CI uses.

### App lab (`--suite app`)

The other probes drive the call stack around the product's messaging; the app lab drives the app. [`pp-app-probe`](../../src/app/probes/app_probe/main.cpp) is the app with no GUI — the same `Bootstrap`, `ProductStack`, facade, `CallUiBackend` and `CallPresenter` (what the call surface shows and what its buttons do: the probe's `call` / `accept` / `leave` … are the GUI's buttons, and its `surface` / `state` report the GUI's `CallScreen`, incl. the status line) — one scripted user per process, its own profile dir, line-JSON commands on stdin (`register`, `open_chat`, `call`, `accept`, `leave`, `crash`, …). [`pp_app_lab.py`](../../scripts/test/pp_app_lab.py) runs the scenarios people hit when a call will not get through — first contact, both calling at once (and both answering), calling back while it rings, a redial storm, a restart while ringing, the caller's app dying mid-call and coming back, a peer vanishing mid-call, decline then call back — and checks the outcome: nobody stuck, one history entry per call, audio both ways, and times (ring, answer → audio, Reconnecting, failed).

**Chats list.** The probe also drives `ChatPresenter` (feature/presenters: the chats list's decisions — order, unread count and hand-set dot, pin, mute, archive — and its buttons; `ChatController` renders it): `threads` reports the list as the user sees it (`listed`, `position`, `unread`, `unread_dot`, `pinned`, `muted`, `active`, `archived_count`), and `show_chat` / `home` / `pin` / `mute` / `archive` / `mark_unread` / `mark_read` / `show_archived` are its buttons; a message's buttons are `react` / `delete_for_me` / `delete_for_everyone` / `quote`, the composer's Send is `compose_send` (validated, the quote added, routed by the message router like the GUI's), and `transcript` reports the open chat as drawn (reactions folded onto their messages). `close_plan` / `close_chat` are closing a chat (delete; a group's leave, local dismiss, or an owner's hand-over to a reachable member), and `group_sheet` is a group's side of the chat header's sheet (whether this device owns the group; the unreachable members its owner may remove). Scenarios: `chat_list_settings`, `chat_message_actions`, `chat_quote_reply`, `group_owner_hands_over`.

**Without a directory.** `lab.user(name, directory=False)` gives a user whose directory never answers (a closed local port; an empty one would mean the built-in default), for the paths that must not need it ([ACCOUNT_CARD.md](../contracts/ACCOUNT_CARD.md)). Scenarios: `first_message_brings_keys` — Alice finds Bob through her directory and writes; Bob checks her with the key card her first message carries, answers, adds her from the chat (`add_to_contacts`: what he holds for her) and takes her call with no lookup. `friend_shares_a_contact` — Carol shares Bob's contact card in her chat with Alice (no directory); Alice adds him from it (`share_contact`, `add_from_card`, `chat_with`: the contacts screen's chat, no lookup) and they talk. `devices_hand_over_their_cards` — a call names each side's device; each asks that device for its account card over Amp (`fetch_card`, `kept_card`; `whoami` reports the device's `peer_id`), and a message to the account then goes over the live link (`transcript` rows carry their `transport`) — sent once the call's media flows both ways: behind NATs the call screen reads In call before the call's circuit carrier is up, and a message sent then rightly takes the relay. `restored_device_is_heard` — Bob loses his phone and restores his account from his recovery phrase (`restore_from_phrase()`: a fresh install, its state from his account locker — no chats, no sessions) while Alice keeps their chat and session; all his new messages reach her, none taken for one she already has, and her answer reaches him (#378). `strangers_meet_by_invite` — neither user has a directory; Bob is *Reachable without the relay* (`lab.user(name, reachable=True)` sets `mesh.reachable_without_relay`), Alice pastes his invite (`locator`, `add_from_locator`), fetches his card from his device through a seed circuit, and they chat both ways. `group_members_key_each_other` — Bob and Carol have no directory and have never met; each adds Alice from her invite, she makes a group of the three, and her roster notice gives each the other's card (`kept_card` reports its `source`) and relay route, so both write to the group (`compose_send` in the group chat) and every member reads it.

**Two relays (multi-relay R2).** The lab runs a second, independent relay stack (`relay2` + `relay2-dynamodb` + `relay2-s3`) and puts TLS in front of both (`tls-a` / `tls-b`, a small Node proxy, [`app-lab-tls/proxy.js`](../../packaging/app-lab/app-lab-tls/proxy.js)): account cards list `https://` relays only (MR004). `pp_local_test.sh` makes a lab CA and a certificate for `127.0.0.1` (`PP_APP_LAB_TLS_DIR`, default `/tmp/pp-app-lab-tls`, kept 20 days); a user on them trusts it through `PP_BROWSER_CA_BUNDLE` (the system bundle plus that CA; read by Debug builds only, which the lab runs). `lab.user(name, relays=["a", "b"], directories=[...])` puts a user on the TLS relays, preferred first (the others `relay.extra_base_urls`), registered on each. Host users only (not with `--nat`). Scenarios: `users_on_two_relays_meet` — Alice on A searches B's directory and writes to Bob on B: no card of his yet, so the send goes to A, which does not know him; his newest card comes from B's directory and the message goes into B as a stranger's (first-contact quota); Bob answers into A by the card her message carried; they add each other (grants both ways), write as contacts and call. `preferred_relay_down_mail_still_arrives` — Bob is on both relays, A preferred, and his card lists both in order; Alice on B writes into A once she holds his card; A's relay and TLS front stop, and her next messages go into B, where Bob polls them, while his answers still reach her (started again when the scenario ends, whatever its outcome). `preferred_relay_switched_mail_still_arrives` (multi-relay R3, MR006) — Bob on A alone is the contact of Alice, on B (she holds his card listing A); he adds B in My relays (the probe's `add_relay`, which checks B's `client-compat`) and makes it preferred (`make_relay_preferred`): his identity registers on B, A stays his as another relay, his card becomes [B, A] and reaches Alice; her message sent at once still arrives (by whichever card she held), once she keeps the new card her messages go into B, and with A stopped they still arrive while his answers reach her. `invite_names_their_relay` (R3/R4, MR008) — Bob on B sends Alice on A his invite line, which names B's address (its origin and PeerId); she adds him (his card from his device, or else the one B keeps), her first message goes into B, her contact page's Refresh asks B first as his relay, and the page then shows B as reachable (probe `refresh_contact`, `contact_relay`). `relay_not_matching_its_link_unused` (MR008, B-RELAY-LINK) — Alice on A adds B by a link naming a PeerId B does not answer to (refused `relay_identity_mismatch`) and by one naming A's PeerId at B's origin (refused `relay_identity_taken` before B is asked): neither is listed or on her card; B's real link is added, kept with its PeerId and registered on. **Relay addresses (MR008, SIGNED_FORMATS § 3):** each stack is a relay of its own, a 1-of-1 operator set whose certificate lists every origin the lab reaches it at (`LOCAL_RELAY_ORIGINS` in the compose file: the address on the lab network, the host's port mapping and the TLS front; a client refuses a relay at an origin its certificate does not list). The harness reads each stack's relay id (its `/_local/status` `relayId`, else `GET /v1/relay-identity`) and gives lab users `relay.relay_id` / `registration.relay_id` (the lab's relay is a custom backend) and relay links (`<origin>#relay:…`: `relay.extra_base_urls`, the probe's `add_relay`), and `pp_local_test.sh` gives the seeds their relay's (`PP_NODE_REGISTRATION_RELAY_ID`), so nothing in the lab is pinned on first use. The audience of signed calls is the PeerId the certificate names (`relayPeerId`).

**Group calls and contacts.** Who has added whom is a dimension of its own: a group's owner and each member have added each other (an invite comes from a contact), but members need not have — and a one-way link (A added B, B never added A) is the usual state between people who met in a group. `open_group(lab, n, contacts=("bob>dave", "bob=carol"))` sets the links (`>` one way, `=` both, by a directory search before the group exists), and `assert_everyone_in_call(users, call_id)` is the group-call check: each user is in the call, sees all of them in it (`participants`) and hears every other one (that user's stream, `stream_id(account)`, keeps receiving). It watches everyone at once and stops early — when all hear and see each other, or as soon as someone is out of the call — so a miss costs one window, not one per user, and the error says who misses whom. The scenarios pick cells across the axes — links between members, size (3 is the hop migration, 4 the dogfood size), who calls, how they join, the network — rather than the whole product; a new group-call scenario names its links and adds a row. *Who can call me* gates the ring on top of the links: a new profile takes Everyone ([privacy P007](../../projects/privacy/DECISIONS.md#p007--who-can-call-me-strangers-messages-stay-open-for-now), amended 2026-11-11), but a member set to contacts only drops a call from anyone it has not added, so where such a member is called by a stranger the scenario sets the policy explicitly (`set_call_invite_policy`, the probe's `call_invite_policy`) — as `first_contact` does for Bob, whose first word from Alice is her call:

| Scenario | Links between members | Size | Calls | Joins | Network |
|----------|----------------------|------|-------|-------|---------|
| `group_call_three` and the other `group_*` call scenarios | none | 3 | owner (or a member) | the ring; decline → join, late start, rejoin, … | steady (`group_member_network_drops`: a link drop, `--nat`; `group_member_cut_off_rejoins` / `group_member_silently_cut_off_rejoins`: a link down 35 s, or every packet lost with the link up (`net_blackhole`), past the others' gone window — the member asks back in, V067 8; `group_leave_keeps_audio`: no frame fails to open across a leave's key rotation, `rx_unopened_frames`, V068) |
| `group_call_one_way_contact` | `bob>dave` | 4 | owner | the ring | steady |
| `group_fourth_answers_late` | none | 4 | owner | Bob and Dave at once (the hop), Carol 10 s later | steady |
| `group_call_placed_by_stranger` | `bob=carol` (nobody added Dave) | 4 | Dave | the ring | steady |
| `group_one_way_joins_late` | `dave>bob` | 4 | Bob (Dave's one-way contact) | Dave declines, then joins | steady |
| `group_one_way_network_drops` (`--nat`) | `bob>carol` | 3 | owner | the ring | Carol's link drops 6 s and comes back |
| `group_two_join_through_drops` (`--nat`) | `bob>carol` | 3 | owner | Bob and Carol answer, then connect through retries | both their links drop twice (6 s) while they connect |
| `group_call_on_the_road` (`--nat`) | `bob>carol` | 4 | owner | everyone answers while the phones hand over | Bob and Carol on the road: lossy, jittery links, a handover every 10–25 s for the call's first 90 s+ |
| `group_call_weak_upload` (`--nat`) | `bob>carol` | 4 | owner | the ring | Carol's upload 200 kbit/s, 6 % loss, the whole call |

**Phone networks (`--nat`).** `phone_link(u, profile)` makes a user's link behave like a phone's — `tc netem` delay, jitter and loss with a rate, on the user's upload (its `eth0`) and its download (its gateway's side of the NAT, which carries only that user): `PHONE_ROAD` (60 ± 40 ms, 3 %, 600 / 2000 kbit/s) or `PHONE_WEAK` (a phone at the edge of coverage: 150 ± 20 ms, 2 % loss in bursts, 256 / 1000 kbit/s, ~1 s of queue — a profile carries netem's `limit` and `loss_corr`). Wide jitter reorders packets, which cells rarely do, and 6 % independent loss each way is past what any call app survives; an earlier `PHONE_WEAK` had both, and its failures hid the real one (a late answer, below). `handover(u)` is a phone changing cell: 1.5 s without a link, then a new address, so its NAT maps it anew. `with Road(users, profile, handover_s=(lo, hi)) as road:` keeps both up through a scenario — each phone hands over on its own random schedule — `road.park()` stops the handovers (the links stay as they are), and leaving clears the links. A road prints its seed (`road seed=…`); `PP_APP_LAB_ROAD_SEED` replays the schedule.

**The call-path matrix (`call_path_<path>_<timing>[_two_hops]`, `--nat`).** A 1:1 voice call between Alice and Bob on a long path, one row per path × timing (`CALL_PATH_MATRIX` in `pp_app_lab.py`). Paths: `far` (`PHONE_FAR` on both: 125 ms each way, no loss — a US ↔ China call through a relay), `far_lossy` (`PHONE_FAR_LOSSY`: the same with 3 % loss) and `one_far` (Alice's link clean, Bob's `PHONE_FAR_LOSSY` — #502's call). Timings: `mid` (set up on clean links, then the path turns long), `start` (long from the start, the call 20 s later) and `idle` (the call after 3 min idle on the long path: a phone holds no circuit reservation while idle — it parks for a call — so this sets a call up on links and NAT mappings that have aged). `_two_hops` (with `one_far`): the lab has a second seed, `hop2` (198.51.100.30, `/status` on 127.0.0.1:18728, not in the lab directory); both users bootstrap from both seeds, Bob from his own first, and Bob's gateway drops everything to the lab hop (`OnlyOwnRelay`), so he parks only on `hop2` and Alice has to find him there. Every row checks the same things (`check_call_links`): the call connects, both hear each other, and over 30 s each call link (the probe's `state.link`: Amp `ConnectionStats`) has learned at least 80 % of the round trip its profile adds and resent at most a quarter of its Reliable packets (two fifths on a lossy profile). The rows run only when named, except `call_path_far_mid` and `call_path_far_start`, which run on every `--nat` run: they guard #502's fixes. `far_mid` failed before pp-cpp-amp v5.0.1 (a new packet's first resend came after the old or 50 ms initial timeout, so on the longer path every packet was resent before its ack and Karn's rule never let the link learn the new round trip: `link_rtt_ms=-1`, `link_resend_pct=100`). `far_start` failed before v5.0.2 (the nested handshake through the hop got the 800 ms per-address budget and timed out about 1.6 s into every relayed call). Two more rows each caught a product bug, fixed in pp-cpp-amp v5.0.3 / pp-cpp-mesh v6.0.3: `call_path_far_lossy_start` (on two lossy long legs the nested handshake through the hop timed out — it rides a BestEffort carrier and nothing resent it; the initiator now resends, in pieces the responder keeps) and `call_path_one_far_start_two_hops` (Bob, who cannot reach the lab hop, parked on `hop2` 9 s after answering because the park dialed the unreachable hop first and waited out its 8 s dial timeout; Alice had walked her relays, refused `not registered`, and given up — prod's `target_not_reserved`, #502. The park's cold dials are staggered now).


[`docker-compose.app-lab.yml`](../../packaging/app-lab/docker-compose.app-lab.yml) (project `pp-app-lab`) is the real relay and the lab's own mesh seed. The relay is pp-relay-apis's local stack (that repository's `docs/local-stack.md`, its services reused with `extends`): the deployed registry, messenger, storage and push functions and the LLM gateway, each built from its own code, behind a stand-in for the CDN — the deployed paths, only the headers the CDN forwards, the viewer address, the body hash the origin access control requires (a POST without `x-amz-content-sha256` is refused 403, as in prod) — on DynamoDB Local and an S3 server, with async events between the functions, a push recorder for APNs / FCM and a stub LLM. Its image builds from `PP_RELAY_APIS_ROOT` (default: `pp-relay-apis` beside the main checkout, also from a worktree). Each relay is one server container (`relay`, `relay2`) in front of its own DynamoDB and S3 containers; stopping it stops everything that relay serves, presigned object URLs included. The seed sits on a TEST-NET-2 network (198.51.100.0/24): the product dials seeds only on public addresses. No fixed container names or database host ports, so it never meets a developer's own relay stack. The relay limits new registrations per client address (one per 10 s, ten starts an hour) and every lab user registers from the host's address, which no two real users share: the driver clears those counters before each registration (the local stack's `POST /_local/limits/clear?scope=register:`). Like prod's seeds, the lab seed lists itself in the lab directory as a `circuit_relay` / `media_relay` mesh node (its advertised address carries its PeerId, which `pp_local_test.sh` reads from its status once it has one): a client then sees it both as a configured seed and as a directory relay, which is how group calls stalled unnoticed until the lab matched (#385). The lab seed never dials the production seeds (`PP_NODE_BOOTSTRAP_PEERS` is an unroutable TEST-NET-3 address): when it did, their dial-backs held its pending-handshake slots and real hellos were dropped, which looked like 12–14 s answers. A call slower than 8 s from answer to audio fails the scenario. `seed_down` stops the lab seed after both users are online: the call must still connect within the 8 s bound (Accept does not wait for the seed park; the caller dials a same-LAN peer before parking). `seed_dies_in_use` stops it after a call went through it: a call at once (its link still reads up) and one after the link timed out (the reach record holds the seed down) must both connect within the bound. `call_during_seed_churn` (#382) reproduces an idle app's seed link coming and going — after a first call, every reconnect to the seeds reserves once and the link dies 20 s later; the probe's `warm_seeds` stands in for whatever reconnects an idle app in the field — and places calls 3, 12, 18.5, 19.5 and 26 s after a reconnect: each must connect within the bound and still receive audio past the moment the idle link would have died (it runs in `--suite app`; `--suite app-nat` skips it unless named: there a call rides a circuit over the seed, and the seed link that carries the warm peer's nested link keeps its keepalive tier for 10 min after the call (#577, pp-cpp-amp v5.5.0), so it never goes idle).

**Across NATs (`--suite app-nat`).** In `--suite app` every user is a process on the host, so any two of them can always reach each other directly. [`docker-compose.app-lab-nat.yml`](../../packaging/app-lab/docker-compose.app-lab-nat.yml) (an overlay on the app lab) puts each user in its own container on an internal network behind its own SNAT gateway (the hard lab's `hard-gw`): users reach the relay (198.51.100.20) and the hop (198.51.100.10; `hop2`, 198.51.100.30, for the two-hop rows) only through their gateway, and never each other, so everything between two users — chat, the call's E2E session, group media — goes through the hop (circuit, media relay) or a punched path. `pp_app_lab.py --nat` starts each user's `pp-app-probe` with `docker exec -i` in the next container (four; a scenario's first four users are each behind a different NAT), its profile in a directory mounted at the same path (`PP_APP_LAB_NAT_SHARE`, default `/tmp/pp-app-lab-nat`). The gateways are symmetric NATs by default (no punch: every path is relayed); `PP_APP_LAB_NAT=cone` makes them port-preserving, so punches can succeed. `seed_down`, `seed_dies_in_use` and `group_hop_down_mid_call` take the hop away — behind NATs there is then no path at all — and run only when named. `lab.user(name, beside=other)` puts a user in the other's container: the same Wi-Fi. `bystander_is_no_relay` (app-nat only) — Carol's phone is on Bob's network, a contact of his with a live link; Alice, behind her own NAT, calls Bob through a circuit within the usual bound, and neither side asks Carol's phone to relay it (no `relay=<carol>` or "service not ready" in their logs; a circuit must have carried the call, or the scenario checks nothing) (#379). `call_again_after_quiet` (#577, runs only when named) — Alice calls Bob through the hop, they hang up, stay quiet `PP_APP_LAB_IDLE_S` (default 180 s) behind gateways that forget a quiet UDP flow after `PP_APP_LAB_NAT_UDP_TIMEOUT` s (default 60, a VPN's; the gateways' conntrack timeouts, set from a privileged container in each gateway's network namespace and restored after), and Alice calls again; it reports the links each lost while quiet and the second call's reach (`reused=1`: the carrier survived). `PP_APP_LAB_REACHABLE=0` makes them desktops that park only for a call, `PP_APP_LAB_SEEDS=both|split|one` which seeds each knows. Before pp-cpp-amp's carried keepalive tier, a pair that parks only for a call lost the carrier 35 s after hanging up (the park lapsed, the relay link went cold and the hop evicted it 5 s later, `connection-dead last_rx_age_ms=5009`) whatever the NAT timeout, and the second call built a new circuit. The carrier now lasts while the peer is warm — `kRecentPeerWarmMs` (10 min) after the last call or message ([P2P_MESSAGING.md § Warm peers](../architecture/P2P_MESSAGING.md)) — so an idle below that reuses it (`reused=1`) and one above it starts cold by design.

**Lab seeds keep their identity** (`PP_NODE_IDENTITY_SEED` in `docker-compose.app-lab.yml`): they have no volume, and a new PeerId on every recreate left the old one in the lab directory at the same address, so clients dialed it and calls through the seed failed. A lab whose relay predates this still lists old identities: `docker compose -p pp-app-lab … down -v` once.

**A full seed ([p2p-mesh N033](../../projects/p2p-mesh/DECISIONS.md#n033--nodes-say-how-busy-they-are-per-service-clients-act-on-the-level)).** The lab's first hop is sized small (`PP_APP_LAB_HOP_RESERVATIONS` 24, `PP_APP_LAB_HOP_GROUP_CALLS` 8: `mesh.capacity`), so `pp-node-load` fills it with strangers' parks or calls until the node itself says full; the users know both seeds, as phones know every org seed, and the nodes' `/metrics` are the oracle. `full_seed_parks_elsewhere`: Alice and Bob (staying reachable) are refused by the first seed and park on the second at once; Bob's call to Alice rings through it; once the filler leaves, both park on the first again (~2.3 min: its parks' links time out, and clients remember full for 2 min). `full_hop_hosts_the_call_elsewhere`: the invitees' quote probes find the planned hop full, and the group call forms on the second (V050's one adjustment). `full_hop_known_before_the_call`: phones stay reachable, so they are parked on both seeds first; the park replies' `loads` say the first seed's group calls are full, the call is planned on the second from the start, and the full seed is asked nothing. All three run in either suite.

**Video.** A container has no camera and no GPU, so `pp-app-probe --synthetic-video` (set by a scenario with `lab.synthetic_video = True`) takes `SyntheticVideo`'s camera and an H.264 stand-in. Its access units are sized like the hardware encoders' at the same settings (a keyframe of 0.4 s of the target every `kKeyframeIntervalSeconds`, the rest at the target bitrate), so the network carries what a phone sends; they decode to a small grey frame. The `state` command reports `tx_video_frames`, and per remote video stream how its frames arrived before decoding (`video_arrivals`: frames, lost, gap p50 / p95 / max, stalls of 200 ms or more, frames bunched within 10 ms — `VideoArrivalStats`). `video_call(users, thread, road=PROFILE)` places a video call on clean links. Once everyone sees everyone it puts `road` on all their links and reports that window: each sender's fps, the audio received, each receiver / sender pair's fps, stalls, bunched share, lost and longest gap, what each receiver heard (`heard_<name>`, from the probe's `audio_heard`: audio concealed — PLC and FEC, in ms and as a share of the audio it played — speech cut to catch up, packets that came after their slot, underruns, silences skipped, the jitter target), and each link's kbit/s, packets/s, mean packet size and shaper drops (`tc -s`). Scenarios:
- `group_video_three` is the clean baseline.
- `group_video_on_the_road` and `video_on_the_road` (`--nat`) run under `PHONE_ROAD`.
- `video_{group,pair}_{lossy,bursty,jittery,narrow,wide}` are opt-in measurements (`--only`, `--nat`), one trouble at a time: 3 % loss on a wide link, about as much lost in bursts of ~10 packets (netem's Gilbert-Elliott model, `PHONE_BURSTY`), reordering jitter, a 600 kbit/s uplink, nothing.

They check that video flows; the numbers are the result.

**App lifecycle and the network.** The probe runs the app's own frame pacing (`FramePacing.h`: a frame at once on posted UI work, else every `kLiveChromeFrameIntervalSec` while a ring / call panel shows, `kIdleFrameMaxWaitSec` idle; each frame ticks `CallPresenter`). `background` / `foreground` are a phone's OS events (`AppLifecycle::OnWillEnterBackground` / `OnDidEnterForeground`: background work paused; the hub's `OnAppBackground` / `OnAppForeground` react), `minimize` / `restore` a desktop window (`AppLifecycle::OnDesktopMinimized`: not attentive, still working), `push_wake` a call push (`BackgroundSyncScheduler::RequestUrgentWakeSync`, as `PushWakeJni`). Scenarios: `minimized_still_rings`, `push_wakes_background_callee`, `background_mid_call`, `peer_hangs_up_while_backgrounded`, `answered_in_background`; with `--nat` also `network_drops_mid_call` / `group_member_network_drops` (the user's link down 6 s: the same call recovers, and does not read Connected while down) and `address_changes_mid_call` (a new LAN address, so a new NAT mapping).

Probes dial the hop at a **private / loopback** address from `/status` `listen_addrs` (its Docker network address) when the status URL is local: the hop ranks a public address learned from an internet seed first, which probes on the same host usually cannot reach (no NAT hairpin). Set `PP_NODE_HOP_MULTIADDR` to dial a specific hop address.

### Scenario tags and selection

Every app-lab scenario is declared with its tags in `SCENARIOS` ([`pp_app_lab.py`](../../scripts/test/pp_app_lab.py)); what the tags mean and how a run picks scenarios are in [`app_lab_select.py`](../../scripts/test/app_lab_select.py) ([release-compatibility RC013](../../projects/release-compatibility/DECISIONS.md#rc013--regression-suites-in-tiers-picked-by-capability-run-remotely)). A scenario carries the tags of what it checks, not of everything it passes through (every scenario registers and holds keys); every run first checks each scenario has known tags and at least one capability tag, so a scenario added without them fails at once.

| Tag | What the scenarios check |
|-----|--------------------------|
| `product` `people` `net` `social` `delivery` `pricing` `media` `messaging` `calls` `broadcast` `node` `relay` `ledger` | one per capability folder (`capabilities/<name>/`, CTest label `capability:<name>`; [SRC_LAYOUT § Capabilities](../architecture/SRC_LAYOUT.md#capabilities-across-layers)). No scenario has `social`, `pricing` or `broadcast` yet |
| `relay` | also a capability tag: relays, the org's (pp-relay-apis) and, from node-relay NR5, the message relay on pp-node-plus (`capabilities/relay/`): mailboxes, the directory, lockers, two relays |
| `mesh` | reach between users: seeds, parking, circuits, NATs, a network that drops or changes |
| `groups` | group chats and group calls |
| `devices` | one account on several devices: linking, signing out, restoring, the recovery phrase |
| `push` | the app in the background: push wakes, staying connected |
| `smoke` | the lab-smoke set ([§ Lab smoke](#lab-smoke)) |

**The smoke set** (`--suite app`, nine scenarios): `first_contact` (register; a stranger's 1:1 call), `first_message_brings_keys` (find someone in the directory; a first message), `chat_quote_reply` (send and receive), `group_members_key_each_other` (a group), `group_call_three` (a group call on the hop), `push_wakes_background_callee` (a push wake), `linked_device_introduces_itself` (link a device), `restore_from_phrase` (restore from the recovery phrase), `relay_not_matching_its_link_unused` (the relay's identity). Account deletion has no scenario yet. A scenario that flakes leaves the set (release-compatibility § Regression suites).

**Selection** (`pp_app_lab.py`, and `pp_local_test.sh run|list` for `--suite app` / `app-nat`); the three add up, and with none a run takes the suite's whole set as before:

- `--only NAME` — that scenario, opt-in ones included.
- `--tags a,b` — every scenario with any of the tags that the suite runs (an opt-in measurement or a NAT-only scenario in `--suite app` is listed as picked but left out).
- `--changed SPEC` — the tags of the paths a change touches, then as `--tags`. SPEC is a git range (`origin/main...HEAD`), one revision (`origin/main`: the files changed since the branch forked, its working tree and new files included), paths (`a,b`) or `-` (paths on stdin). A change that maps to no tag runs nothing, and `pp_local_test.sh` does not start the lab.
- `--list` (`pp_local_test.sh list`) — every scenario, its tags and whether this selection runs it and why; needs no lab, exits 3 when nothing is selected. A run prints the same for what it runs before it starts, and `--summary` records each scenario's tags.

**Paths → tags** (`PATH_RULES`, first match wins; a path in no rule picks everything):

| Paths | Tags |
|-------|------|
| the lab: `pp_app_lab.py`, `app_lab_select.py`, `pp_local_test.sh`, `docker-compose.app-lab*`, `app-lab-*`, `src/app/probes/app_probe/` | all |
| `lab-run.yml`, `lab-smoke.yml`, `lab-nightly.yml` | `smoke` |
| docs: `docs/`, `projects/`, `design/`, `reports/`, `*.md` | none |
| unit tests and other suites: `*/tests/*`, `*/testing/*`, other `scripts/test/` | none |
| GUI and AI: `src/gui/`, `src/lib/ui/`, `src/common/ui/`, `src/lib/ai/`, `src/feature/ai/`, `src/lib/scan/`, `assets/` | none |
| other platforms, tooling, CI: `android/`, `ios/`, `packaging/ios/`, `packaging/macos/`, other `scripts/`, other `.github/` | none |
| `capabilities/base/`, `cmake/`, `CMakeLists.txt`, `src/CMakeLists.txt`, `third_party/` (the base, the build, the pinned pp-cpp-*) | all |
| `capabilities/<x>/` | x and the capabilities above it, as CI's capability filters (`build.yml` `changes`): `calls` → calls, broadcast; `media` → media, messaging, calls, broadcast; `people` → all but media |
| the app stack the probe runs: `src/feature/`, `src/foundation/`, `src/lib/storage/`, `src/domain/`, `src/app/Bootstrap.*` | all |
| `apps/node/`, `packaging/pp-node/Dockerfile`, its `config.json.example` (the seeds) | `node` |
| `packaging/pp-node/Dockerfile.hard-*`, `hard-gw-*` (the NAT gateways) | `mesh` |
| the rest of `src/app/` (the desktop shell), the rest of `packaging/pp-node/` | none |

[`app_lab_select_test.py`](../../scripts/test/app_lab_select_test.py) tests the table, the selection and the registry (`python3 -m unittest discover -s scripts/test -p '*_test.py'`; standard library, plus PyYAML when present to check the capability order against `build.yml`'s filters).

---

## Purpose catalog — pp-node (`N-*`)

| ID | Purpose | Topology | Pass / fail (qualify) | Cadence |
|----|---------|----------|------------------------|---------|
| **N-SMOKE** | Packaged node boots with expected caps | 1 container/binary | `/healthz` + `/status`; caps match env | Release + PR optional |
| **N-REACH** | External peer can use hop | Probe host ≠ hop netns | Media `RequestQuote` + circuit bridge payload | Local dogfood; release optional |
| **N-FANOUT** | Real multi-process fan-out | hop + client-a + client-b | Attach×2, subscribe, ≥1 frame each receiver; no peer mix | Nightly / release-optional |
| **N-ADMIT** | Admission under deploy profile | hop + stranger probe | Expected reject/accept; status counters move | Nightly |
| **N-CAP-MEDIA** | Media hop capacity | 1 hop + N attachers | Success ≥ X% to N₀; graceful degrade; no crash; RSS/FD bounded | Nightly / manual |
| **N-CAP-CIRCUIT** | Circuit bridge capacity | 1 hop + M bridges | Setup ≥ Y%; teardown reclaims capacity | Nightly / manual |
| **N-SOAK** | Long-run stability | hop + churning clients | T hours: 0 fatal; FD/RSS bounded; dials still accepted | Weekly / pre-release |
| **N-CHAOS** | Process/network faults | kill/pause/restart | Survivors recover or fail cleanly; hop accepts new work | Manual / weekly |
| **N-MIX** | Hop interference (existing smokes in parallel) | 1 hop + allowlisted children | Each child keeps its own criteria; hop `/healthz` after | Nightly |
| **N-LEDGER** | pp-node runs a pp-ledger role on its mesh (pp-ledger platform-integration pi4) | Standalone beacon → pp-node relay → miner; beacon → relay → pp-node miner (local processes; pp-ledger's smoke library) | The tip advances after a transaction inject; the pp-node role serves `pp-client` on the node's address; it runs on the node's runtime | Before a ledger pin bump; manual |
| **N-HARD-FORCE** | Forced hop: no A↔B route | A \| hop \| B isolated nets | Circuit + media via hop; direct fails | Nightly (when scaffolded) |
| **N-HARD-LOSSY** | Forced hop + link impairment | Wave 1 + netem | Wave 1 still completes; no hop fatal | Nightly / weekly |
| **N-HARD-ASYM** | Asymmetric / outbound-only path | Wave 1 + asym profile | Completes via circuit/dial-back story | Nightly / weekly |
| **N-HARD-STALE-ADDR** | Unusable advertised listen | Forced topo + bad advertise | Hop/book path succeeds; stale direct fails | Nightly |
| **N-HARD-SEED-ONLY** | PeerId + seed/hop only | No peer multiaddr | Dial-by-PeerId via hop/circuit | Nightly |
| **N-HARD-DIR** | Directory resolve under partition | Forced topo + directory | Resolve → dial → Wave 1 success | Nightly (when ready) |
| **N-HARD-DHT** | DHT partition escape | Islands + DHT | Lookup → circuit/media | Weekly (when ready) |
| **N-ADMIT-HARD** | Admission on forced topo | hop + stranger/allowlist | Expected reject/accept + counters | Nightly |
| **N-HARD-MHOP-*** | Multi-hop circuit lab | A–R1–R2–B (R1↛B) | See [HARD_LAB.md](https://github.com/people-post/pp-node/blob/main/packaging/pp-node/HARD_LAB.md) Wave 4 | After L3.5; weekly |

Full hard-lab ladder (waves 1–7, BW/NAT/mix/soak IDs): [HARD_LAB.md](https://github.com/people-post/pp-node/blob/main/packaging/pp-node/HARD_LAB.md). Delivery: [projects/hard-lab/](../../projects/hard-lab/).

### Inventory (thin)

| ID | Status | Primary evidence |
|----|--------|------------------|
| N-SMOKE | **Covered** | [`scripts/test/pp_node_image_smoke.sh`](https://github.com/people-post/pp-node/blob/main/scripts/test/pp_node_image_smoke.sh); release CI L0 |
| N-REACH | **Covered** | [`pp-node-probe`](https://github.com/people-post/pp-node/blob/main/apps/node/src/app/node/tools/probe/main.cpp); [`scripts/test/pp_node_relay_smoke.sh`](https://github.com/people-post/pp-node/blob/main/scripts/test/pp_node_relay_smoke.sh) |
| N-FANOUT | **Covered** (scaffold) | L2: `pp-node-probe --mode media-fanout` + [`scripts/test/pp_node_fanout_smoke.sh`](https://github.com/people-post/pp-node/blob/main/scripts/test/pp_node_fanout_smoke.sh); in-process: `media_relay_service_test` |
| N-ADMIT | **Partial** | gtests (contacts-only / call-scoped); no deploy-profile stranger probe |
| N-CAP-MEDIA | **Covered** (soft scaffold) | `pp-node-probe --mode media-cap` sweep (`--attachers 4,8,12,16` or `--sweep 4:16:4`) + p50/p95; [`scripts/test/pp_node_cap_smoke.sh`](https://github.com/people-post/pp-node/blob/main/scripts/test/pp_node_cap_smoke.sh); driver `--suite cap`. Soft SLO: 100% attach for N≤**N₀=8** (first curve: hop participant limit 8; N=12/16 degrade). Hop RSS/FD via `docker stats`. |
| N-CAP-CIRCUIT | **Covered** (soft scaffold) | `pp-node-probe --mode circuit-cap` + [`scripts/test/pp_node_circuit_cap_smoke.sh`](https://github.com/people-post/pp-node/blob/main/scripts/test/pp_node_circuit_cap_smoke.sh). Soft SLO: 100% for M≤**M₀=4**; larger M informational. In-process: `ConcurrentBridges`. |
| N-SOAK | **Covered** (scaffold) | `pp-node-probe --mode media-soak` + [`scripts/test/pp_node_soak_smoke.sh`](https://github.com/people-post/pp-node/blob/main/scripts/test/pp_node_soak_smoke.sh); driver `--suite soak`. Default **120s**; weekly `PP_NODE_SOAK_SEC=3600`. Fail on hop death or 3 consecutive attach failures. |
| N-CHAOS | **Covered** (scaffold) | [`scripts/test/pp_node_chaos_smoke.sh`](https://github.com/people-post/pp-node/blob/main/scripts/test/pp_node_chaos_smoke.sh); driver `--suite chaos`. Kill client mid-attach; `docker restart`; pause/unpause. In-flight streams need not survive restart. |
| N-MIX | **Covered** (scaffold) | [`scripts/test/pp_mix_hop_smoke.sh`](../../scripts/test/pp_mix_hop_smoke.sh): call-hop×2 ∥ N-FANOUT ∥ circuit-cap **M=2**. Combined load stays under N₀=8. Not chaos / cap sweep / soak. Driver `--suite mix`. |
| N-HARD-FORCE | **Scaffold** | [`docker-compose.hard-lab.yml`](https://github.com/people-post/pp-node/blob/main/packaging/pp-node/docker-compose.hard-lab.yml) + [`scripts/test/pp_hard_force_smoke.sh`](../../scripts/test/pp_hard_force_smoke.sh); driver `--suite hard`. Isolation + circuit + media via hop. |
| N-HARD-LOSSY | **Scaffold** | [`pp_hard_link_smoke.sh`](../../scripts/test/pp_hard_link_smoke.sh) `--profile lossy`; driver `--suite hard-w2`. Netem both peer legs; N-HARD-FORCE under impairment; one retry. |
| N-HARD-ASYM | **Scaffold** | `pp_hard_link_smoke.sh --profile asym`; `--suite hard-w2`. Netem peer-a only. |
| N-HARD-BW | **Scaffold** | `pp_hard_link_smoke.sh --profile bw`; `--suite hard-w2`. `tbf` both legs; B-HARD-CALL under cap. |
| N-HARD-STALE-ADDR | **Scaffold** | [`pp_hard_disco_smoke.sh`](../../scripts/test/pp_hard_disco_smoke.sh) `--profile stale-addr`; `--suite hard-w3`. Stale direct fails; hop path with real MA. |
| N-HARD-SEED-ONLY | **Scaffold** | `pp_hard_disco_smoke.sh --profile seed-only`; `--suite hard-w3`. Warm-hop + PeerId-only StartBridge. |
| N-HARD-CGNAT-ISH | **Scaffold** | [`docker-compose.hard-lab-cgnat.yml`](https://github.com/people-post/pp-node/blob/main/packaging/pp-node/docker-compose.hard-lab-cgnat.yml) + [`pp_hard_nat_smoke.sh`](../../scripts/test/pp_hard_nat_smoke.sh); driver `--suite hard-w5`. Dual SNAT; hop public-only; A↛B + hop↛peer-private asserts. |
| B-HARD-CALL-NAT | **Scaffold** | Phase-1: answerer `--warm-hop --min-rx-frames`; offerer `--via-hop --peer-id-only`. Status port **18628**. |
| B-HARD-CALL-NAT-PRODUCT / -DIRTY | **Retired** | Probe-local reach copies (`--reach product|bridge`, removed) — replaced by the COLD phases on the product `PeerReachCoordinator`. |
| B-HARD-CALL-NAT-STACK | **Green target** | Phase-4: `--product-stack` CallUiBackend StartCall/Accept/Leave + real Amp CallStack Wire (no BindTestMediaPath mocks). |
| B-HARD-GROUP-ADJUST-NAT / -MOVE-NAT | **Green** | Phases 14–15 (V050 gt4/gt5): second hop `hop2` + per-probe gateway blocks. ADJUST: C cannot reach the planned hop → group forms on hop2 (one adjustment). MOVE: D invited mid-call cannot reach hop1 → owner moves A, B, C, D to hop2 once; 4-way per-publisher RX. |
| B-HARD-GROUP-CALL-NAT | **Green** | Phase-13: 3 product stacks behind 3 symmetric NATs (`peer-c` / `gw-c`); A invites B+C, 2→3 SoftMigrate onto the hop's `media_relay`; probe-enforced per-publisher RX (`--min-rx-streams 2`), guest C leaves, A↔B keep audio. Needs the non-RFC1918 public net (HL006). |
| B-HARD-CALL-NAT-COLD / -COLD-DIRTY / -COLD-AWAIT | **Green** | Phases 5–7: product stack with `--signal-dir` (call control via `/share`, no pre-built peer link) — cold `PeerReachCoordinator` reach; dirty book + forced dial miss; offerer uplink delay for a cold answerer Await. ≥ 100 rx frames both sides. [HARD_LAB.md](https://github.com/people-post/pp-node/blob/main/packaging/pp-node/HARD_LAB.md) |
| hard-w5 default phase | **all** | `circuit+stack+cold+cold-dirty+cold-await+upgrade+punch+flip+mobile+group+group-adjust+group-move+broadcast` |
| N-HARD-* (other) / N-ADMIT-HARD | **Design** | [HARD_LAB.md](https://github.com/people-post/pp-node/blob/main/packaging/pp-node/HARD_LAB.md); [projects/hard-lab/](../../projects/hard-lab/) |

**Routing mode map** (direct / punch / circuit hop / SFU `media_relay` / ConnectFailed teardown → tier): [HARD_LAB.md § Routing mode coverage](https://github.com/people-post/pp-node/blob/main/packaging/pp-node/HARD_LAB.md#routing-mode-coverage-success-oracles).

---

## Purpose catalog — pp-browser (`B-*`)

| ID | Purpose | Topology | Pass / fail | Cadence |
|----|---------|----------|-------------|---------|
| **B-CALL-DIRECT** | Product call path without hop | 2 thin clients / in-process | Invite→InCall→Leave; media ok for D seconds | Nightly (multi-process); PR (in-process) |
| **B-CALL-HOP** | Call via pp-node hop | 2 clients + 1 pp-node | Same; path marked hop/relay | Nightly |
| **B-GROUP-CALL** | Group call (N≥3) on one media_relay hop | 3 peers + 1 hop | Invite→2→3 SoftMigrate→all InCall on the hop; each side hears every other publisher; guest Leave keeps the rest; Leave → all Idle | PR (in-process); hard lab later |
| **B-TEARDOWN** | No stuck listen/media after leave | Repeat K cycles | After K: no orphan listen; call K+1 works | Nightly |
| **B-CONFLICT** | Second invite / end-and-accept | 3 peers | Lifecycle rules hold across processes | Nightly |
| **B-MSG+CALL** | Messaging + call coexistence | 2 peers | Chat during/after call; no stream starvation | Nightly |
| **B-UI** | Chrome/actions only | 1–2 GUI instances | Accept visible; leave clears chrome — not media SLOs | Manual / sparse |
| **B-MIX** | Browser interference (existing smokes in parallel) | independent pairs | Each child keeps its own criteria | Nightly |
| **B-HARD-CALL** | Product call on forced-hop topo | A \| hop \| B isolated nets | Invite→InCall→Leave; path marked hop | Nightly (when scaffolded) |
| **B-HARD-MSG+CALL** | Chat + call on forced-hop topo | Same | Chat during/after call; no starvation | Nightly (when scaffolded) |
| **B-HARD-*** | Teardown / conflict / mobile-listen on hard topo | See HARD_LAB Wave 6 | Same criteria as B-* on forced nets | Weekly / after Wave 1 |

### Inventory (thin)

| ID | Status | Primary evidence |
|----|--------|------------------|
| B-CALL-DIRECT | **Partial** (improved) | In-process: `call_media_leg_coordinator_test` (ex-`CallMediaDirectService`), `ICallMediaKeyStore` Put/Load, `call_listen_addrs_logic_test`, `call_answerer_kick_logic_test`, `call_media_planner_select_logic_test`, `call_media_bridge_answerer_start_test` (answerer + offerer ScheduleStart / KeyReady / ReleaseDirect / dial-backoff→circuit / **ConnectFailed stops media**), `call_session_inbound_compose_test` (CSM Invite→AcceptClicked→Leave Idle), `call_ui_backend_stack_test` (CallStack+CallUiBackend Invite→InCall), `call_dual_stack_compose_test` (Offer↔Answer Invite/Accept/InCall/Leave wire); multi-process: `pp-call-probe` + [`pp_call_direct_smoke.sh`](../../scripts/test/pp_call_direct_smoke.sh); thin smoke still Amp duplex (not product CSM wire) |
| B-CALL-HOP | **Covered** (scaffold) | In-process: `AmpCircuitCallMediaComposeTest` / `circuit_call_media_compose_test`, pp-cpp-mesh `circuit_hop_media_relay_test` (a hop behind a circuit: nested link, both lanes); multi-process: `pp-call-probe --via-hop` + [`pp_call_hop_smoke.sh`](../../scripts/test/pp_call_hop_smoke.sh); driver `--suite call-hop`. **V038 D4 loopback gate.** |
| B-GROUP-CALL | **Covered** (in-process + hard lab) | In-process: `call_group_stack_compose_test` (CallStack×3 + CallUiBackend, `BindTestMediaPath(…, relay)` fake hop). Triple-NAT: **B-HARD-GROUP-CALL-NAT** (`--suite hard-w5 --phase group`) — [HARD_LAB.md](https://github.com/people-post/pp-node/blob/main/packaging/pp-node/HARD_LAB.md) Phase-13 |
| B-TEARDOWN | **Partial** (improved) | `ConnectDetachKCycleNoHang` (direct); `--cycles` on `pp-call-probe` (direct and hop); Detach/timeout/Stop no-hang in services; in-process `InviteAcceptLeaveKCycleTeardown` (CSM); `OfferAnswerKCycleTeardown` (dual CallStack Leave→Idle→re-Invite) |
| B-CONFLICT | **Covered** (scaffold) | In-process: `CallMediaLegCoordinator` second-inbound reject; `AcceptSecondInviteEndsPriorActiveCall` (CSM + dual CallStack); multi-process: `pp-call-probe --expect busy` + [`scripts/test/pp_call_conflict_smoke.sh`](../../scripts/test/pp_call_conflict_smoke.sh); driver `--suite conflict`. Chrome copy still unit-only. |
| B-MSG+CALL | **Covered** (scaffold) | Direct: `ChatDuringAndAfterCallMedia` + `pp_call_msg_smoke.sh` (`--suite msg-call`). Hop same-session: `CircuitCallMediaChatComposeTest.ChatDuringAndAfterCallViaCircuit` + `pp-call-probe --via-hop --with-chat` + [`scripts/test/pp_call_hop_msg_smoke.sh`](../../scripts/test/pp_call_hop_msg_smoke.sh); driver `--suite msg-call-hop`. Chat uses a **separate** circuit hop from call-media. |
| B-UI | **Covered at unit** | `call_chrome_sync_test`, `call_conflict_copy_test`, `call_ui_backend_stack_test` (façade Available/phase/pending/active); GUI E2E manual only |
| B-MIX | **Covered** (scaffold) | [`scripts/test/pp_mix_browser_smoke.sh`](../../scripts/test/pp_mix_browser_smoke.sh): call ∥ conflict ∥ msg-call (ports 47100/47120/47130). Driver `--suite mix` also runs N-MIX then same-session `pp_call_hop_msg_smoke.sh`. |
| B-HARD-CALL | **Scaffold** (nightly gate) | [`scripts/test/pp_hard_call_smoke.sh`](../../scripts/test/pp_hard_call_smoke.sh); driver `--suite hard`. **V038 D4 NAT stand-in** (A↛B netns → circuit). Prefer green hard-lab over human NAT-pair dogfood for regression; promote hard-lab failures into compose/gtest. |
| B-HARD-MSG+CALL | **Scaffold** | `pp_hard_call_smoke.sh --with-chat`; driver `--suite hard` |
| B-HARD-* (Wave 6) | **Design** | [HARD_LAB.md](https://github.com/people-post/pp-node/blob/main/packaging/pp-node/HARD_LAB.md) Wave 6 |

**Product-glue:** Answerer Kick + Bridge + CSM + CallStack/CallUiBackend + dual-stack Invite/Accept/InCall/Leave + Decline + K-cycle + **conflict Accept-B-ends-A** covered in-process (`CallDualStack*`). Remote Leave/Ended/Decline drive `RemoteEnded` → Idle when no remote interest remains (no offerer LeaveClicked heal). Amp smokes green locally: `pp_call_direct_smoke`, `pp_call_conflict_smoke`. Hard-lab / `pp-call-probe` product invite wire across OS processes still deferred (probe remains Amp duplex + busy reject). **V038 rewrite debt** exits via unit + compose + `B-CALL-HOP` / `B-HARD-CALL` — not a required human NAT-pair dogfood ([p2p-av-calls CURRENT_STATE](../../projects/p2p-av-calls/CURRENT_STATE.md#rd-automated-exit-v038--prefer-over-device-dogfood)).

---

## Soft designs — N-SOAK / N-CHAOS

Automated harnesses (not PR-blocking):

### N-SOAK

- Topology: packaged hop + churning attach/detach (`--mode media-soak --churn 4`)
- Local default: **T = 120s**. Weekly / pre-release: `PP_NODE_SOAK_SEC=3600`
- Pass: 0 process fatals; hop still accepts attach; fail on hop death or 3 consecutive attach failures
- Tighten later: attach success rate, p95 quote latency, RSS/FD sawtooth bound

### N-CHAOS

| Fault | Expected |
|-------|----------|
| Kill client mid-attach | Hop accepts a new client afterward |
| `docker restart` hop | L0 recovers; L1 re-run green |
| Pause hop (~10s) then unpause | Clients fail cleanly or recover; hop accepts new work |

In-flight streams need not survive restart. In-process Partial coverage remains in Stop/Abort/Detach/corrupt-frame gtests. **N-ADMIT** stays later (gtest policy; no deploy-profile stranger probe).

---

## Soft designs — interference mix (`--suite mix`)

Nightly, not PR-blocking, **not** in `all`. Parallel **allowlisted** existing smokes; each child keeps its own pass/fail. Mix pass = all children pass (hop phase also requires `/healthz`). Logs name the failing child.

| Recipe | Children | Notes |
|--------|----------|--------|
| **B-MIX** | `pp_call_direct_smoke.sh` ∥ `pp_call_conflict_smoke.sh` ∥ `pp_call_msg_smoke.sh` | No Docker. Listen ports already distinct. |
| **N-MIX** | `pp_call_hop_smoke.sh` (2 cycles) ∥ `pp_node_fanout_smoke.sh` ∥ `pp_node_circuit_cap_smoke.sh` (M=2) | One hop. Combined load under N₀=8. |
| **Same-session** (sequential after N-MIX) | `pp_call_hop_msg_smoke.sh` | Chat + call-media on **one pair** via hop; not parallel with N-MIX. |

**Do not mix** with N-CHAOS, N-CAP sweep, or N-SOAK (shared hop restart / participant limit). Parallel recipes are contention; same-session hop chat is `--via-hop --with-chat` (own circuit hop per protocol).

---

## Soft designs — hard lab (Gate F)

**Status:** Wave 1–3 (STALE/SEED) scaffold green — [HARD_LAB.md](https://github.com/people-post/pp-node/blob/main/packaging/pp-node/HARD_LAB.md), [projects/hard-lab/](../../projects/hard-lab/).

**Problem:** Relay-smoke + host probes do not force **A↛B**. Deployment risk needs isolated nets + optional impairments.

**Harness rules (HL001–HL003):** thin clients; one compose family × `topo`/`link`/`disco` profiles; Wave 1 clean forced-hop before netem / multi-hop / NAT shapes.

```text
Wave 0  loopback + L0–L2 + B-CALL-HOP     (keep green)
Wave 1  forced hop clean                  N-HARD-FORCE + B-HARD-CALL + B-HARD-MSG+CALL (**scaffold**)
Wave 2  lossy / asym / bw                 N-HARD-LOSSY + ASYM + BW (**scaffold**; `--suite hard-w2`)
Wave 3  stale / seed / dir / DHT / admit  STALE-ADDR + SEED-ONLY (**scaffold**; `--suite hard-w3`); DIR/DHT/ADMIT gated
Wave 4  multi-hop circuit                 (after media-hop L3.5)
Wave 5  NAT shapes / UPnP / v6            N-HARD-CGNAT-ISH + B-HARD-CALL-NAT (**scaffold**; `--suite hard-w5`); hairpin/UPnP/v6 gated
Wave 6  product stress on hard topo
Wave 7  horizons                          (placeholders)
```

**Sparse release set** (once Wave 1–3 exist): `N-HARD-FORCE` + `B-HARD-CALL` + `B-HARD-MSG+CALL` + `N-HARD-LOSSY` + `N-HARD-STALE-ADDR` (+ `N-HARD-MHOP-PATH` when L3.5 lands). Not PR-blocking until Wave 1 is stable in CI.

**Driver:** `pp_local_test.sh run --suite hard` / `hard-w2` / `hard-w3` / `hard-w5`; Wave 1–3 ports **18618**; Wave 5 CGNAT **18628**. Do not conflate with `--suite node` / relay-smoke (**18518**).


---

## Multi-process call probes

Multi-process call tests drive a thin client (`pp-call-probe`), not the full GUI; the app lab drives `pp-app-probe` (the app with no GUI).

| Purpose | Coverage |
|------|--------|
| B-CALL-DIRECT multi-process | **Scaffold** — `pp-call-probe` + `pp_call_direct_smoke.sh` |
| B-CALL-HOP | **Scaffold** — `pp-call-probe --via-hop` + `pp_call_hop_smoke.sh`; `--cycles` teardown on hop path |
| B-TEARDOWN K-cycle multi-process | Partial via `--cycles` on offerer (direct and hop) |
| B-CONFLICT | **Scaffold** — 3-peer thin client `pp_call_conflict_smoke.sh`; in-process `SecondInboundRejectedThenEndAndAccept` |
| B-MSG+CALL | **Scaffold** — chat during/after call (`pp_call_msg_smoke.sh` + `ChatDuringAndAfterCallMedia`); hop same-session `pp_call_hop_msg_smoke.sh` |
| B-UI | Manual / unit chrome only |

---

## Capacity gates

From the first capacity sweeps (`--suite cap`): a hop serves **N₀ = 8** participants with 100% required (12 / 16 are informational; the hop's session participant limit is 8); circuits **M₀ = 4** with 100% required (8 informational). How the gates were set: [projects/hard-lab/CURRENT_STATE.md](../../projects/hard-lab/CURRENT_STATE.md).

---

## Non-goals

- Replacing in-process gtests with Docker
- PR-blocking large-N capacity
- Full GUI as primary stress vehicle
- One merged suite with shared pass criteria for node and browser
