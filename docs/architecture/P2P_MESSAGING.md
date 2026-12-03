# P2P messaging

**Tier:** architecture

Person-to-person chat in pp-browser uses a **foundation-first** architecture: one `ThreadMessage` model for AI sessions, direct, and group threads; local persistence as source of truth; HTTP relay/directory/registration transport against the configured backend origin (`https://backend.example.test/api/relay`).

**Normative wire shapes:** [WIRE_SCHEMAS.md](../contracts/WIRE_SCHEMAS.md). **E2E crypto:** [MESSAGE_ENCRYPTION.md](../contracts/MESSAGE_ENCRYPTION.md). **Compatibility:** [COMPATIBILITY.md](../contracts/COMPATIBILITY.md).

## Service resolution

The conversations hub (`ConversationsHub`) holds the backend's clients (`lib/delivery/BackendClientSet`, built from the configured `base_url`s, the app's platform defaults filling empty ones): the relay's message client is delivery's ([`lib/delivery/HttpRelayClient`](../../capabilities/delivery/src/lib/delivery/HttpRelayClient.h), behind the [`IRelayClient`](../../capabilities/delivery/src/lib/delivery/RelayClients.h) port, signing with `RelayMessageSignPayload` on the relay API header); directory, registration, push and blobs are net's (`lib/net`). An empty `base_url` leaves the client unset (production defaults always fill it).

Native messaging code (`MeshDeliveryOrchestrator`, `MessagingTools`) always calls `IRelayClient` / `IDirectoryClient` / `IRegistrationClient`, never an implementation. See [SERVICE_ENDPOINTS.md](../contracts/SERVICE_ENDPOINTS.md).

**Relay inbox (delivery queue):** Offline ingest uses signed `POST …/v1/inbox/poll`. Non-empty pages always return `next_cursor`; the client persists that watermark under the profile (`relay_inbox_cursor.json`, one per relay of ours) and must not clear it on empty polls. After ingest, the client still calls `POST …/v1/inbox/ack` on the relay the batch came from (soft-ack **M013**: validates cursor, **does not delete** shared mailbox rows so sibling devices of the account are not starved). An account on several relays polls each — the preferred one at the app's pace, the others more slowly — and sends into a recipient's relays in its card's order ([SERVICE_ENDPOINTS § Several relays](../contracts/SERVICE_ENDPOINTS.md#several-relays)). Messenger TTL-expires rows after **90 days** and also applies a **soft per-recipient FIFO cap** (trim toward **1000** when a mailbox exceeds **~1200**; sampled on send). Me → Security offers **Clear undelivered older than 7 days** (`POST …/v1/inbox/clear`) for recovery — account-wide, unrelated to thread **Clear history** (`history_floor_seq`). Chat truth remains local SQLite + stream/P2P history sync.

**Relay history (D027):** `IRelayClient::FetchChatHistory` — `RelayMailboxClient` sends the signed `stream_history` call; over HTTPS (`HttpRelayTransport`) it is `POST …/v1/streams/messages/query`. Unit tests may construct `MockRelayClient` directly. See [WIRE_SCHEMAS § Stream history](../contracts/WIRE_SCHEMAS.md#stream-history-http-relay). Live integration tests ([D093](../../projects/chat-storage-and-memory/DECISIONS.md#d093--relay-backend-for-v6-sync-d027)) run when these env vars are set:

| Variable | Purpose |
|----------|---------|
| `PP_BROWSER_RELAY_INTEGRATION_URL` | Relay base URL |
| `PP_BROWSER_RELAY_INTEGRATION_REQUESTER` | Requester Account ID |
| `PP_BROWSER_RELAY_INTEGRATION_PEER` | Peer Account ID for history query |
| `PP_BROWSER_RELAY_INTEGRATION_SIGN_KEY_HEX` | The requester's ML-DSA-65 account secret key (hex) for relay API signing |

CI constructs `MockRelayClient` (`lib/delivery/testing`) in unit tests; `pp_browser_relay_live_integration_test` skips when env is unset.

## Data model

### Thread

| Field | Description |
|-------|-------------|
| `id` | UUID; **local only** — not on wire (D056) |
| `kind` | `ai`, `direct`, `group` |
| `participant_contact_ids` | One peer for direct; N for group (future) |
| `unread_count` | Sidebar badge |
| `preview` | Last message snippet |

**Target (v2b+):** `channel` (`e2e` \| `e2e_public`) on direct threads — see [DESIGN § Three chat tiers](../../projects/chat-storage-and-memory/DESIGN.md#three-chat-tiers-d089).

### ThreadMessage

| Field | Description |
|-------|-------------|
| `sender_contact_id` | **Local rows:** `local:self`, `ai:assistant`. **Wire / peer rows:** the sender's Account ID (D079, D082), `account:…` |
| `content_rml` | Rendered assistant blocks (optional; **local AI only** — never from wire, D030) |
| `relay_visible` | `false` for `@ai` assist (never relayed) |
| `delivery` | `local`, `pending`, `relayed`, `failed` |

Special IDs: `local:self`, `ai:assistant`.

## Persistence

Profile-scoped layout: [DATA_LAYOUT.md](../contracts/DATA_LAYOUT.md) — `identity.enc`, `contacts.json`, `profile.db` (`threads` + `outbox` + `chat_targets`) and a `thread.db` per chat ([chat-storage-and-memory DESIGN.md](../../projects/chat-storage-and-memory/DESIGN.md)).

Configure endpoints via user config (`~/.config/pp-browser/config.json` on Linux) or in-app **Me → Network**:

```json
{
  "data_dir": "~/.local/share/pp-browser",
  "relay": { "base_url": "https://backend.example.test/api/relay" },
  "directory": { "base_url": "https://backend.example.test/api/relay" },
  "registration": { "base_url": "https://backend.example.test/api/relay" },
  "mesh": {
    "node_enabled": true,
    "mesh_enabled": true,
    "amp_udp_port": 0,
    "bootstrap_peers": [
      "/ip4/34.233.23.235/udp/443/adp/2/p2p/QmZyhSEd95N31Az5Fvr9ZJ9Ugarzy5B1pbFfuUXtxEC9Cv",
      "/ip4/50.18.237.202/udp/443/adp/2/p2p/QmdyKbzCcjUe89Go4oB8nb2gRFCjDCP3bZCRTLkMUdkFkw"
    ]
  }
}
```

**Libp2p roles (n1):** Desktop defaults to **Node** (`node_enabled`); Me → Network can opt out. Mobile is always **Client** (no Node hosting). Amp UDP accept remains on for Clients. Clients still dial the Brief seeds from `bootstrap_peers` (the example shows two of the built-in seven, `kDefaultMeshBootstrapPeers` in `src/foundation/data/MeshRole.h`; the directory's `GET /v1/mesh/nodes` is preferred at run time). See [p2p-mesh](../../projects/p2p-mesh/).
Platform defaults use the Brief URLs above. Empty `base_url` values coalesce to those defaults; production never falls back to in-process mocks (`Mock*Client` is test-only).

## Relay envelope (target — D056, D090)

**No `thread_id` on the wire.** All direct tiers use **`body.e2e.payload_b64`** (AEAD ciphertext). Reject `public_relay`, `body.content_b64`, flat `body.text`, and legacy `thread_id`.

Full spec: [WIRE_SCHEMAS § RelayEnvelope](../contracts/WIRE_SCHEMAS.md#relayenvelope-v3--envelope_version-3).

```json
{
  "envelope_version": 3,
  "message_id": "550e8400-e29b-41d4-a716-446655440000",
  "sender_contact_id": "account:alice…",
  "route": {
    "kind": "direct",
    "channel": "e2e"
  },
  "sender_seq": 42,
  "session_epoch": 1,
  "body": {
    "e2e": { "payload_b64": "…" }
  },
  "timestamp": 1719662400123,
  "signature": "base64-ed25519"
}
```

**Private direct:** `"channel": "e2e"`. **Public direct:** `"channel": "e2e_public"` (same body shape).

**AEAD plaintext** is binary **ChatPayload** (D087/D090) — not JSON `body.content`. See [MESSAGE_ENCRYPTION.md](../contracts/MESSAGE_ENCRYPTION.md).

Inbound routing: `PeerSessionKey { peer_identity_kind, peer_identity_value: sender_contact_id, channel }` → local thread lookup (**private `e2e`:** find-only, D062; **`e2e_public`:** auto-create after decrypt, D080).

**Signature verify (E014, E016):** Inbound messages are verified with **`EnvelopeSigner::Verify`** using the sender's Ed25519 public key from **`PeerSigningKeyStore`** (the sender's account card; lazy `GET /v1/users/by-account/{account_id}` on cache miss). See [e2e DECISIONS E016](../../projects/e2e-message-crypto/DECISIONS.md#e016--peer-signing-keys-relay-directory-source-local-cache-oob-fingerprint-at-add).

**Wire cutover (D063):** v2a-p2p ships this final envelope shape. v4 adds ChatPayload **validation** only — no second wire break. See [DESIGN § Wire cutover phasing](../../projects/chat-storage-and-memory/DESIGN.md#wire-cutover-phasing-d063).

**Private `e2e` encrypt:** outbound send and inbound poll decrypt via `E2eRelayPayloadCodec` (c2). **`e2e_public`** remains plaintext on wire until c3 auto-key.

Local store is written **before** send. Server rejections do not delete history. **Unsent/failed** rows stay local — user **retries send**; **peer sync** (`FetchChatTargetMessages`, D058) fetches **missing messages from the peer**, not your pending outbox.

## E2E history sync (v6 — D058–D060)

| Mode | Trigger |
|------|---------|
| Tail sync | Open E2E thread, reconnect (`TailSync` — fetches seq > `loaded_max_seq`) |
| Gap repair | Automatic on seq hole; **Retry sync** banner (D059) |
| User sync | Thread menu **Sync with peer** — tail + gap repair + one older-history page (D059) |
| Scroll backfill | **Load older messages** banner at transcript top (D052/post-v6c) |

**Transport:** libp2p peer-direct `/pp/rpc/history/1.0.0` first; relay `POST …/v1/streams/messages/query` fallback (client maps `ChatHistoryRequest` → `stream_key` / `order_key`). Full spec: [WIRE_SCHEMAS § Stream history](../contracts/WIRE_SCHEMAS.md#stream-history-http-relay).

### Direct live send (`/pp/rpc/chat/1.0.0`)

Outbound `SendUserMessage` tries libp2p direct first when the peer has a registered dialable multiaddr (`Contact.multiaddrs` / `RegisterPeerDirectEndpoint`); on failure falls back to `IRelayClient::Send`. Inbound direct envelopes use the same `RelayEnvelope` shape and `RelayReceivePipeline` with `MessageTransport::Direct`.

**Session policy** (Amp `PeerLinkManager`, through delivery's `PeerAccess`): on-demand dial, reuse existing links, global link caps. No separate app connection pool.

**Warm peers** (delivery's `PeerWarmMarks` in `PeerAccess`, timing in `lib/delivery/RecentPeerWarmth.h`): a call (invite / accept prefetch), opening a chat, the app coming to the foreground on an open chat, or a retried dial marks the peer's link **warm** (Amp `MarkWarm`: a 25 s keepalive); a direct message to or from a warm peer keeps it warm. After `kRecentPeerWarmMs` (10 min) with neither, the hub's 1 s tick takes the mark off (Amp `ClearWarm`) and the link is cold again (5 s of silence ends it). Through a relay the mark keeps the relay link under the carrier up too (Amp's carried tier, [MESH.md](MESH.md)), so a call minutes after the last one reuses the carrier; held forever it would cost every peer ever called a keepalive and a relay splice (#577). A message alone never warms a cold peer.

Per-message **Direct / Relay / Local** badges read the persisted `transport` column (post-v6d).

**On-wire framing & failure handling** (length-prefixed JSON on Noise+Yamux, shorter/longer/hang budgets): [LIBP2P_STREAMS.md](LIBP2P_STREAMS.md).

## Identity model

Account ID = person and its relay address; Peer ID = one of its devices (there are no per-relay ids —
[multi-relay MR001](../../projects/multi-relay/DECISIONS.md#mr001--inboxes-are-keyed-by-account-id))
([D099](../../projects/chat-storage-and-memory/DECISIONS.md#d099--account-id-amends-d096-multi-device), [multi-device-account](../../projects/multi-device-account/)).

| Role | Example | Use |
|------|---------|-----|
| **Who** (person) | `account:…` (hash of the account ML-DSA key) | thread target, envelope sender, keys |
| **Device** (endpoint) | Peer ID `Qm…` (hash of the device key) | dial, Amp links, mesh records |
| **Find** (lookup) | nickname, Account ID, CAIP-10 `[later]` | search → Account ID |
| **Relay inbox** | the Account ID, on the relays its card lists (in order; ours when it has none) | when the peer is offline; a send carries the peer's grant to count as a contact's ([ACCOUNT_CARD § Relay grants](../contracts/ACCOUNT_CARD.md#relay-grants), [SERVICE_ENDPOINTS § Sending by the list](../contracts/SERVICE_ENDPOINTS.md#sending-by-the-list)) |

**Local contact book:** `Contact.id` is a stable UUID (local only). `Contact.ids[]` holds external handles (`account`, `peer_id`, …); a contact keeps its account's card ([ACCOUNT_CARD.md](../contracts/ACCOUNT_CARD.md)). Threads link via `participant_contact_ids` → `Contact.id`.

**Thread target from contact** (`DirectChatTargetFromContact`): the Account ID. A contact without one cannot be messaged.

## Finding and reaching people

Two different jobs, with different answers ([E028](../../projects/e2e-message-crypto/DECISIONS.md#e028--account-cards-keys-that-prove-themselves-relay-optional)):

**Finding someone new** (name → Account ID) is the phone book's job: the relay directory now (search by
nickname or Account ID), the chain name registry later
([N029](../../projects/p2p-mesh/NAME_DIRECTORY_NORTH_STAR.md)). The mesh does not do it: the DHT never
holds names (N029), client devices do not walk it (lookups tell strangers whom you are looking for —
[DHT D2](https://github.com/people-post/pp-cpp-mesh/blob/main/docs/DHT.md)), and phones cannot hold
records for others. Without a phone book, people are added from what they hand over: a QR code or
invite link (a **locator**: Account ID, nickname, device Peer IDs), or a **contact card** a friend
forwards in a chat.

**Encrypting to and reaching someone you know** (Account ID → keys and devices) needs no relay:

- *Keys* come from **account cards** — the account's keys and device list, signed by the account, so
  any carrier will do: the card store, the first message of a session (`sender_keys`), a contact card,
  the account's own devices over Amp (`/pp/account-card/1.0.0`), and the relay directory when one is
  configured ([ACCOUNT_CARD.md](../contracts/ACCOUNT_CARD.md#resolving-keys)).
- *Devices* are the Peer IDs in the card — learned from the devices themselves when a call or a verified
  message names one (`/pp/account-card/1.0.0`); a send to the account goes over a live link to any of
  them. They are reached the mesh's ways — a link already up, LAN mDNS among contacts, circuit rendezvous
  and hole punching through seeds (an idle desktop stays parked there with *Reachable without the relay*;
  a phone is woken by push)
  ([PEER_REACH](https://github.com/people-post/pp-cpp-mesh/blob/main/docs/PEER_REACH.md)), addresses
  from call invites, and the DHT where the device is a Node. Mesh seeds stay the bootstrap (N029 L0).

A group message goes member by member the same way, each copy a pairwise message that names its group
only inside its ciphertext; its relay stream id is a hash of the group and the pair, so the relay cannot
tell which group a record is for or who shares one (group-chat G018 item 7; [WIRE_SCHEMAS § Group](../contracts/WIRE_SCHEMAS.md)).
Still on the relay: the offline inbox (a message to a peer with no device online). A profile with no relay configured messages contacts whose devices it can
reach.

## Messaging UX

- **Me tab** — nickname, **Peer ID** (primary), Account ID (secondary / after register), Copy ID / Share (Peer ID), Register / Rotate Brief API key; preference rows (Assistant, Network, …) stay one tap away.
- Sessions header **`+`** opens a menu:
  - **Chat with AI** — new AI thread
  - **Message a contact** — switch to Contacts to pick a peer (then Secure / Public on contact detail)
  - **Find someone** — new AI thread with draft prefilled for directory discovery
- Home is a prompt-first landing (no sticky AI thread). First send/suggestion creates a new AI session and switches to Sessions. Home chips are AI intents (find someone, headlines, articles, get started, capabilities); messaging entry points live on Sessions / Contacts.
- **Contacts tab** header **`+`** opens a menu:
  - **Add contact** — create an empty contact (`ContactsStore::AddEmpty`), open detail (**You**: display name + trust; **Directory**: nickname / Account ID / peer / multiaddrs as meta text; **Refresh account info** on every contact: off the UI thread, asks its devices for its account card, then its relays in list order, then ours, by Account ID; keys only when they verify against the Account ID; the page shows its preferred relay and whether it answered — [ACCOUNT_CARD § Refresh](../contracts/ACCOUNT_CARD.md#card-exchange-over-amp))
  - Directory add merges by Account ID (`AddFromDirectoryHit` updates remote, preserves local annotations)
  - `contacts.json` shape: `{ schema_version: 3, contacts: [{ local, remote, overrides{} }] }` — [DATA_LAYOUT](../contracts/DATA_LAYOUT.md#schema-versions)
  - **Find someone** — same as Sessions find flow
- Secure / Public on contact detail are enabled when the contact is **routable** (an Account ID with the relay configured or its keys known, or peer ID + multiaddr). Otherwise a short hint is shown.
- **Peer link status** (direct threads) — chat header shows live link state (`Connecting…` / `Direct` / `Via relay` / backoff countdown). Soft banner + **Retry connection** on dial backoff; toast when a send falls back to relay after a direct attempt.
- Directory discovery still uses agent tools: `search_people`, `list_contacts`, `list_conversations`, `open_conversation`, `start_conversation`.
- Results render as `long_list` blocks with identity-first rows (title / ~nick · @shortId / optional “In contacts”) and primary **Add contact** or **Message** chips (`send_chat_action` + JSON `payload`).
- **Registration** also via `register_user` / `update_profile_nickname` tools (alternate to Me tab).

## @ai in direct threads

Composer: `Message… or @ai ask assistant` (max length `kMaxComposeTextBytes`).

| Mode | Prefix | Relay |
|------|--------|-------|
| Local assist | `@ai …` | No — `relay_visible=false`, local `ai:assistant` row |
| Shared reply | `@ai+ …` | Yes — user prompt relayed; AI reply sent with `generation=ai_on_behalf` |
| Shared full | `@ai++ …` | Yes — user prompt + full AI reply relayed to peer |

Shared modes show a one-time confirm dialog before first send. Parser: `AtAiParser` (`@ai share`, `@ai share all` aliases).

Local `@ai` uses `AgentSession::SubmitScopedAssist` with thread transcript context.

## Modules

| Path | Role |
|------|------|
| `capabilities/messaging/src/feature/conversations/ConversationsHub.*` | App messaging assembler (`ConversationsCore`): stores/inbox/P2P; owns `MeshHost`; it reports its lifecycle to the profile session (`HubLifecycleListener`: `feature/product/ProductStack`), which runs calls and broadcast as its participants |
| pp-cpp-mesh `MeshHost.*` | Shared mesh host (NodeRuntime + dial-back + circuit/media relay + reachability); also used by `pp-node` |
| `capabilities/calls/src/feature/calls/CallStack.*` | Call media / CSM / lifecycle / bridge (app-only) |
| `capabilities/messaging/src/feature/conversations/ConversationsFacade.*` | UI/tools façade over Hub (no direct accessor peeks) |
| `capabilities/messaging/src/feature/conversations/InboxController.*` | Active thread, unread, the transcript window (paging) and the facts drawing it needs (names, control lines, attachment state) |
| `capabilities/messaging/src/lib/messaging/TranscriptAssembly.*` | Which rows a transcript shows (never lane signaling, never what hung off a deleted message), reactions / badges folded onto their targets, unlinked annotations, the asked question on an AI answer |
| `src/gui/chat/TranscriptRml.*` | The transcript drawn as bound rows (bubbles, cards, system lines, chips); every click argument escaped for its attribute |
| `capabilities/messaging/src/feature/conversations/MeshDeliveryOrchestrator.*` | Send (direct→relay), poll, dedup, sync UX |
| `capabilities/messaging/src/lib/messaging/ChatSyncLogic.*` | Chat-history sync rules over the peer watermarks: what a tail sync / gap repair / older backfill asks for, the floor and batch bounds, closing an empty gap, extending the contiguous run |
| `capabilities/delivery/src/lib/delivery/DeliveryNotice.*` | What a failed send, a relay fallback, a partial group send or an unreadable message tells the user — as kinds (`SendFailure`, `ReceiveFailure`); the only place transport error text is read. The GUI words them (`gui/chat/DeliveryNoticeText`); a local receive-failure line stores its reason, not words |
| `capabilities/delivery/src/lib/delivery/OutboundMessage.*` | What a send of ours writes and puts on the wire: the outbound row (sender seq, epoch, reaction cap), the direct send gate, the sealed payload (master PSK, or a public session opened to the peer's account key with its key_init), the direct / group-member envelope, Amp-first vs relay-first |
| `capabilities/messaging/src/feature/conversations/Libp2pChatHistoryService.*` | D060 history over shared host |
| `capabilities/messaging/src/feature/conversations/Libp2pDirectChatService.*` | `/pp/rpc/chat/1.0.0` push |
| `capabilities/messaging/src/feature/conversations/ChatSyncWorkflow.*` | `FetchChatTargetMessages`, tail/gap/user sync (D058–D059) |
| `capabilities/messaging/src/lib/messaging/RelayReceivePipeline.*` | Inbound verify + classifier + backfill ingest (the local keys from people through `LocalKeys`) |
| `capabilities/messaging/src/feature/conversations/MessageRouter.*` | Composer routing |
| `capabilities/messaging/src/feature/conversations/ContactActionDispatcher.*` | Chip payloads |
| `src/feature/product/MessagingTools.*` | Agent tool definitions (messaging meets AI in the product composition) |
| `src/base/people/ContactsStore.*` | Local contacts.json; `AddEmpty` / `AddFromDirectoryHit` (merge) / `ApplyRemoteSnapshot` / `Upsert` |
| `src/gui/contacts/ContactsController.*` | Contacts list/detail UI; local edit + Sync; message gating |
| `src/base/messaging/DirectChatTarget.*` | Contact → `PeerSessionKey` identity (relay preferred, peer fallback) |

## System-control families

A feature's control messages — call control, initiation billing, payment promises — are **system
messages** whose payload names a `control_type`. Messaging does not know what they mean: a feature
binds a `SystemControlFamily` (`common/chat/SystemControl.h`) in the `SystemControlRegistry` the hub
owns, and messaging routes by what the family claims. A family's messages travel one of two ways:

- **The chat stream** (default): end to end, sequenced, stored — history the user reads (a call
  summary, a payment receipt).
- **The control lane** (`on_lane`): signaling with no place in a transcript — see below.

| Field | Messaging uses it for |
|-------|-----------------------|
| `owns` | Which system messages are the family's |
| `apply` | Side effects of an inbound one; an error refuses the message (`couldn't apply <family> update`) |
| `on_lane` | Which of its messages ride the control lane (one arriving in a chat stream is dropped) |
| `lane_max_age_ms` | How long a lane message may have waited in the relay (relay clock) and still apply |
| `quiet` | A stream message shown, but with no unread count, preview or notice |
| `line` | A stream message's transcript line, names included (`SystemControlLabels`); none: its text |
| `live` | A live exchange (a call): messaging holds key rotation and defers background history sync |

Bound today:

| Family | Bound by | Notes |
|--------|----------|-------|
| `call` | the call stack (`lib/calls/CallControlFamily`) | All signaling on the lane; one `call_summary` per call in the chat stream, worded from the reader's side (quiet unless it is a call we missed) |
| `billing` | the hub (`PricingControlFamilies`) | Chat stream. Keyed on the authenticated sender; a message naming another peer is refused |
| `payment promise` | the hub (`PricingControlFamilies`) | Chat stream. Staged only from our counterparty on the promise, signed by it, and a legal change of our copy (`MergeInboundPaymentPromise`: new offer; accept of our offer; outcome by it as actor; terms never change). The user's accept re-checks and commits |

The receive pipeline, delivery and the inbox read the registry; membership updates and PSK rotation
are messaging's own and stay in it. Families bind and unbind from any thread (the call stack rebuilds
itself); readers take an immutable snapshot.

### The control lane

Signaling between a pair (call invite, accept, media keys, hop moves, roster …) travels outside the
ordered chat stream:

- **Wire:** route kind `control` (`kRelayRouteControl`, signed like any route kind), unsequenced
  (`sender_seq` 0, bound into the AEAD's AAD), no thread. **One record with a copy per device** on the
  peer's newest card we hold, each E2E under **that device pair's e2e_public session** — the chat stream's own
  (`PeerSessionKey.peer_device`), its `key_init` riding the copy while that pair is unconfirmed
  ([M024](../../projects/multi-device-account/DECISIONS.md#m024--the-control-lane-goes-per-device-a-calls-media-key-rides-the-copy)).
  The **account copy** (no device, the account pair's session, opened to the account KEM) only when we hold no
  card for the peer (a first contact).
  The plaintext is the same in every copy. Its own relay stream (`v1:control:…`), so it never shows up as a gap
  in the chat stream or in history sync. Our account's own siblings get lane notices differently: one account
  copy to our own mailbox, sealed to the account KEM (`ControlLane::NotifySiblings`, M022).
  Built by `BuildControlLaneEnvelope`; sent by `DeliveryHost::SendControl` (delivery) on the
  critical worker lane — relay when a route is known, plus a copy over a live link at once
  (`ControlAlsoGoesDirect`), else Amp. Signaling is live: a failed relay send goes again on a short
  backoff (1 s, doubling to 16 s — `ControlRetryAfter`) while it is fresh (two minutes), not on the
  next inbox wake. No acks: a family that must know its peer has a message resends it itself (a
  call's media keys).
- **What it costs the relay:** a lane record asks the relay to keep it an hour (`ttl_s` 3660,
  `kControlLaneRelayTtlMs`; no family takes one older, and `SystemControlRegistry::Bind` clamps a family's
  `lane_max_age_ms` to it), not the 90 days chat keeps. Our account card (~13 KB + 4 KB per device) rides a lane
  message only when a device it addresses may not hold it (`ControlLaneCarriesCard`, told **per device** of the
  peer's — `ControlLane::cards_sent_`, in memory, so a restart tells each device once more: a device copy's
  device, or every device on the peer's card for an account copy; the first record to a device after our card
  changed, or since this device started — a device just linked to the peer's account too —, an opener, a device
  list, an ask, a member check, a ringing invite). One record carries it once, whichever copy needed it. The rest
  are checked with the card the peer keeps, and a peer that keeps none asks for it ([ACCOUNT_CARD § Where cards travel](../contracts/ACCOUNT_CARD.md#where-cards-travel)).
  Before both, every lane message carried the card for 90 days: ~30 KB a record filled the relay's store.
- **To many** (`ControlLane::SendToMany`): each recipient resolved (route, maybe a directory lookup;
  the pair's session, maybe opened) and sealed for its pair on the workers, in parallel, never on the
  caller's thread; one result per recipient. Live signaling (a call's) resolves on the critical lane;
  what can wait (a group's roster check, the device list to every contact) on a lower one. There is no group copy: a group's signaling is
  pairwise like its chat (no group key; the relay does not know groups).
- **Receive** (`RelayReceivePipeline::ProcessControlEnvelope`): the copy for this device (`SelectRelayCopy`: its
  own, else the account copy), signature, decrypt — a device's copy in our pair with the sending device, the
  account copy in the account pair's — a bound family that sends this message on the lane, **fresh** (sender's
  signed time within an hour of ours; through the relay, waited no longer than the family's `lane_max_age_ms` on
  the relay's clock — no skew between devices), **first seen** (`SqliteControlLaneSeenStore`, `control_lane_seen`
  in profile.db, per sender and id, kept three hours), then the pair's session is reconciled
  (`ReconcileE2ePublicSession`, as for a chat message) and the family's `apply`. Never stored, never a transcript
  row, no inbox chrome.
- **When the sender cannot be checked yet** — no card kept for it, or the sending device not on the card kept (a
  device just linked or restored here keeps no cards; a device the sender linked since; a later record over a live
  link that overtook the relay copy of the one carrying the card — a first call's answer, in the lab): the record is **held**
  in memory for the sender's card (`ControlLaneHold`, owned by the pipeline: at most 16 per sender and 128 in all,
  each at most two minutes, the oldest dropped first), and the sending device is asked for the card (`card_ask`,
  as above; the unverified envelope's `sender_card_at` counts for nothing, and such asks are once per account per
  10 min and 8 a minute in all — `CardAskGate`, [WIRE_SCHEMAS](../contracts/WIRE_SCHEMAS.md)). A forged envelope
  naming an account can spend that account's ask for 10 min, so a genuine record held then may wait out its two
  minutes unanswered; it can no longer stop the asks for good. Once a card of the sender's is kept — any envelope of its that verifies (its answer to the ask, one
  carrying its card), a group roster's card — its held records are checked again in order
  (`ReplayHeldControl`): every step above, the wait counted in their age (`AgedByHold`), so a call invite too old
  by then is dropped as stale. The relay has the record acked already (the cursor moved on); a restart loses what
  is held, and the family recovers as for a lost message. A signature that does not verify with the device's key
  is never held: it will not verify later. Either is a developer-log warning saying why (the reason, the card
  checked with and its `issued_at`, carried or kept, the sending device's prefix, the route) and a
  `control.unverified` diag line ([DIAGNOSTICS.md](../contracts/DIAGNOSTICS.md)).
- **When a copy cannot be read:** a verified record with copies for our other devices only (the sender's list of
  ours is older than this device), or an account copy that does not open: this device shows the sender its card
  (a `device_list` notice, at most once per account per 10 minutes — `MeshDeliveryOrchestrator::ShowCardTo`), so
  its next message has a copy for this device. A copy that does not open is a `control.unreadable` diag line
  ([DIAGNOSTICS.md](../contracts/DIAGNOSTICS.md)) and a developer-log warning with both sessions' ids. The
  message is not asked for again and the relay cursor moves on: a copy that did not open will not open later,
  and signaling is stale by the time an ask could be answered; the next message must not wait behind it.

There is no control thread: no hidden e2e_public twin beside a private DM, no pruning, no
out-of-order carve-outs in the chat stream.

## A/V calls (signaling over messaging)

Call signaling rides the control lane; each call leaves one `call_summary` (outcome, media,
duration) in its thread's chat stream, written by its starter. Media is a separate plane
(PeerConnection or `media_relay`). Code ownership and target split: [CALLS.md](CALLS.md). Product
ADRs: [projects/p2p-av-calls/](../../projects/p2p-av-calls/).

## Group chat (future)

`ThreadKind::Group` and `participant_contact_ids[]` are reserved. Wire shape open (O008). Adding groups does not require a new local message schema.
