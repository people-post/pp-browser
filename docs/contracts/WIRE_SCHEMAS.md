# Wire schemas — normative wire reference

**Tier:** contract

**Status:** Normative contract (promoted from chat-storage). Implemented for v2a-p2p+.  
**Authority:** This file is the **canonical wire reference** for implementers, relay API, and libp2p history (D072). Field-level product rules and rationale live in [chat-storage DESIGN.md](../../projects/chat-storage-and-memory/DESIGN.md) and ADRs. C++ codecs in `base/messaging` must match these types.

**Related:** [MESSAGE_ENCRYPTION.md](MESSAGE_ENCRYPTION.md) (AAD, ciphertext, signing), [P2P_MESSAGING.md](../architecture/P2P_MESSAGING.md), [COMPATIBILITY.md](COMPATIBILITY.md), [e2e DESIGN](../../projects/e2e-message-crypto/DESIGN.md) (planning), [chat-storage CURRENT_STATE](../../projects/chat-storage-and-memory/CURRENT_STATE.md).

**C++ reference:** [`capabilities/base/src/common/Serialize.hpp`](https://github.com/people-post/pp-cpp-core/blob/main/capabilities/base/src/common/Serialize.hpp) (`WireLenUtf8`, `WireLenBytes`, `OutputArchive` / `InputArchive`); [`capabilities/base/src/common/BinaryPack.hpp`](https://github.com/people-post/pp-cpp-core/blob/main/capabilities/base/src/common/BinaryPack.hpp) (`binaryPack` / `binaryUnpack`).

**Three tiers (D089/D090):** Direct chat uses **`e2e`** and **`e2e_public` only** — both E2E via **`body.e2e.payload_b64`**. Reject **`public_relay`** and **`body.content_b64`**.

**Identity (D079 / M009–M010, [multi-relay MR001](../../projects/multi-relay/DECISIONS.md#mr001--inboxes-are-keyed-by-account-id)):** Wire **`sender_contact_id`** is the sender **Account ID** (`peer_identity_kind = account`, value `account:…`) — not local `Contact.id`. The Account ID is also the relay's address: the inbox, the sending account, the stream parties and the history requester are all Account IDs. There are no per-relay ids (the `relay:` ids, `relay_user` kind and `sender_relay_id` are gone: a clean cutover).

---

## pp Binary Wire Profile (D088)

All in-tree **binary** wire formats (ChatPayload, AAD, E014 string fields, E2E blob tail) use this profile. **Do not** use bare JSON `DumpJson` text or ad hoc length widths on wire paths.

| Type | Encoding |
|------|----------|
| **LenUtf8** | `u64` BE byte count + UTF-8 bytes (no NUL). C++: **`WireLenUtf8`**. |
| **LenBytes** | `u64` BE byte count + opaque bytes. C++: **`WireLenBytes`**. |
| **Fixed integer** | Fixed-width **big-endian** (`u8`, `u16`, `u32`, `u64`, `i64`). |
| **Fixed raw** | `N` bytes with **no** length prefix (e.g. 32-byte hash, 24-byte nonce). |
| **Forbidden on wire** | `map`, `set`, `float`, pointers, JSON inside signed/hashed bytes |

**Decode rules:**

1. Reject unknown **`version`** bytes at format start (per-type policy below). A **higher** version met after the
   object's authenticity is known (a verified envelope signature, an opened AEAD) is not a broken one: the receiver
   reads it as "made by a newer app" — the message kept as "update to view", its seq consumed, its sender marked
   ([COMPATIBILITY § Wire / peer](COMPATIBILITY.md#wire--peer-newer-apps)).
2. Enforce **application max size** before allocation ([D029](../../projects/chat-storage-and-memory/DECISIONS.md#d029--chat-resource-bounds-size--volume) — not the archive's internal 64 MiB ceiling).
3. **Exact consume:** decoded byte length MUST match input; **reject trailing bytes**.

**Encode rules (canonical):**

- Field order matches struct `serialize()` order in spec tables.
- ChatPayload **`text`** with default plain format: **omit** `sub_version` / `format` tail (Vectors A/B).

---

## Unknown-field policy (D073)

Forward-compat policy for older clients vs newer peers/APIs: [COMPATIBILITY.md](COMPATIBILITY.md).

| Layer | Rule |
|-------|------|
| **`RelayEnvelope`** (application blob) | **Ignore** unknown top-level keys on ingest after required fields parse. Required keys must be present. Do not fail on forward-compatible extensions. |
| **`RelayWireRecord`** (HTTP relay) | **Reject** unknown top-level keys. Relay is format-blind — only routing + `blob_b64`. |
| **`ChatPayload` (binary)** | An unknown `content_type`, a higher `payload_version` or a higher `sub_version` of a known type after decrypt: **kept** as "update to view", its bytes stored as received (R018, [§ ChatPayload rules](#binary-layout-payload_version--1)); **reject** malformed tails of known types in v1 (and a lower, retired `sub_version`). |
| **`ChatHistoryRequest` / `ChatHistoryResponse`** | **Reject** unknown top-level keys (server/client negotiated API). |
| **Signature input** | Only documented canonical fields participate in signed bytes — unknown envelope keys are **not** signed; what a later version adds that an older reader may ignore goes in the signed extension area (`ext_b64`, [SIGNED_EXTENSIONS](SIGNED_EXTENSIONS.md)). **Normative byte layout:** [MESSAGE_ENCRYPTION § Canonical relay-envelope signing bytes](MESSAGE_ENCRYPTION.md#canonical-relay-envelope-signing-bytes-e014). |

---

## `RelayWireRecord` (HTTP relay — opaque store-and-forward)

The relay **never parses** application envelopes. pp-browser wraps the signed `RelayEnvelope` (below) into `blob_b64` and sends routing metadata separately.

**Send** `POST /api/relay/v1/messages`:

```json
{
  "sender_account_id": "account:alice…",
  "recipient_account_id": "account:bob…",
  "stream_id": "v2:e2e_public:account:alice…:account:bob…:from:12D3Koo…",
  "index_key": 42,
  "blob_b64": "base64-of-application-envelope-json",
  "grant": { "recipient_account_id": "account:bob…", "sender_account_id": "account:alice…", "issued_at": 1761235200000, "expires_at": 1763827200000, "signature": "…" }
}
```

**Poll / history** returns `RelayInboundRecord[]` (no `recipient_account_id`):

```json
{
  "sender_account_id": "account:alice…",
  "stream_id": "v2:e2e_public:account:alice…:account:bob…:from:12D3Koo…",
  "index_key": 42,
  "blob_b64": "…"
}
```

| Field | Type | Required | Notes |
|-------|------|----------|-------|
| `sender_account_id` | string | yes | The sending account (it signs the record, relay API sign version 4). Inbound: the envelope inside must name the same `sender_contact_id`, else the record is skipped |
| `recipient_account_id` | string | send only | The inbox owner's Account ID |
| `grant` | object | send only, optional | The recipient's grant to the sender ([ACCOUNT_CARD § Relay grants](ACCOUNT_CARD.md#relay-grants)): a contact's send. Absent: a stranger's. Never on a send to our own mailbox |
| `sender_public_key_b64` | string | send only, optional | Our account's ML-DSA key, sent once the relay asked for it (`sender_key_required`: we are not registered there). Must hash to `sender_account_id` |
| `stream_id` | string | yes | Opaque conversation scope (pp-browser: canonical `v1:…` stream key) |
| `index_key` | integer (u64) | yes | Monotonic per-sender per-stream; **v1:** equals `sender_seq` |
| `blob_b64` | string | yes | RFC 4648 base64 of application envelope JSON (unsigned routing fields omitted) |
| `urgent` | bool | send only, optional | P012: wake the recipient at once (an incoming call's push). Unsigned hint |
| `ttl_s` | integer | send only, optional | How long the relay keeps the record, in seconds (it clamps to 60 s – 90 days); absent: its full window. The control lane sends fixed tiers: 120 for call signaling, 604800 for the device list, else 3660 (`kControlLaneRelayTtlMs`: no family takes a lane message older than an hour); sent copies and relay grants send none, as they wait for a device that is off for days. Unsigned hint |

**Dedup:** relay unique key `(sender_account_id, stream_id, index_key)`. **Signature verification:** client-side only (`RelayReceivePipeline`).

**Codec:** `RelayWireSendRecordFromEnvelope` / `RelayEnvelopeFromInboundRecord` in `common/chat/MessagingJson.*`.

---

## `RelayEnvelope` (v4 — `envelope_version: 4`)

Signed application wrapper **inside `blob_b64`**. **No `thread_id`.** See [DESIGN § Relay envelope](../../projects/chat-storage-and-memory/DESIGN.md#relay--direct-envelope-d056-d063).

```json
{
  "envelope_version": 4,
  "message_id": "550e8400-e29b-41d4-a716-446655440000",
  "sender_contact_id": "account:…",
  "sender_device": "12D3Koo…",
  "route": {
    "kind": "direct",
    "channel": "e2e_public"
  },
  "body": {
    "e2e": {
      "copies": [
        { "recipient_device": "12D3Koo…", "session_epoch": 1, "sender_seq": 42, "payload_b64": "…" },
        { "recipient_device": "12D3Koo…", "session_epoch": 3, "sender_seq": 7, "key_init_b64": "…", "payload_b64": "…" }
      ],
      "sender_card": { "…": "with a key_init only" }
    }
  },
  "timestamp": 1719662400123,
  "signature": "base64 of the typed signature (ml-dsa-65)",
  "ext_b64": "only when the extension area is not empty"
}
```

**Private direct:** same shape with `"channel": "e2e"` and one account copy.

**Devices (v2, [M021](../../projects/multi-device-account/DECISIONS.md#m021--per-device-sessions-a-master-device-keeps-the-device-list-stated-limits) / [M022](../../projects/multi-device-account/DECISIONS.md#m022--one-relay-record-per-account-carries-every-devices-copy-an-account-writes-to-itself)):** every envelope names the device that sent it (`sender_device`, its PeerId) and is signed once by that device's key, as the sender's account card lists it ([ACCOUNT_CARD](ACCOUNT_CARD.md)). It is **one record per recipient account** carrying a **copy per recipient device** in `body.e2e.copies`: each a message in that device pair's `e2e_public` session, numbered there (`session_epoch`, `sender_seq`). A copy with no `recipient_device` is the **account copy**, in the account-level session, read by every device of the account (a first contact before the sender knows the recipient's devices, a private `e2e` chat, a lane notice to our own account). The control lane goes per device too ([M024](../../projects/multi-device-account/DECISIONS.md#m024--the-control-lane-goes-per-device-a-calls-media-key-rides-the-copy)): an account copy there only for a peer we hold no card for, and — for one release — between two single-device accounts. A device reads its own copy, else the account copy; a record with copies for its siblings only is not its own (a copy missing for it). A device the sender has a live link to gets its copy in an envelope of its own over that link; the others share the relay record. The account's own devices hear from each other through records to their own account (the relay allows sender = recipient): control-lane notices — `device_list` (the sender's card; a nudge to sync the account locker) and `sent_copy` (below).

### Canonical signing (E014; envelope v4, release-compatibility SIGNED_FORMATS § 2.1)

Implement via **`EnvelopeSigner`** in `lib/delivery`. **Do not** sign JSON `dump()` of the envelope. The signed bytes follow [SIGNED_EXTENSIONS § Signed bytes](SIGNED_EXTENSIONS.md#signed-bytes): a domain without `-vN`, NUL, the version, the fields in the [pp binary wire profile](#pp-binary-wire-profile-d088), the extension area last.

| Topic | Rule |
|-------|------|
| Sign bytes | `"pp-browser:relay-envelope"` NUL ‖ `u8 4` ‖ fields ‖ ext area — full layout in [MESSAGE_ENCRYPTION § Canonical relay-envelope signing bytes](MESSAGE_ENCRYPTION.md#canonical-relay-envelope-signing-bytes-e014). One version: `envelope_version` outside, the byte after the domain inside (no separate sign version) |
| Signed fields | `envelope_version`, `route` (kind / channel as enums), `timestamp`, `message_id`, `sender_contact_id`, `sender_device`, every copy (`recipient_device`, `session_epoch`, `sender_seq`, `key_init_b64`, its payload hash; a group copy's group is inside its payload), the extension area (`ext_b64`, decoded) |
| Direct channel enum | `0` = `e2e`, `1` = `e2e_public` (D090) |
| Copy hash | BLAKE2b-256 over exactly what that device decrypts: `0x02` ‖ LenBytes(payload) — no `0x01` public path |
| Not signed | `thread_id`, `recipient_account_id`, `stream_key`, `order_key`, `signature`, `body.e2e.sender_card` (signed by its account), `body.e2e.sender_card_at` (a hint), relay metadata, unknown keys |
| Typed blobs ([SIGNED_EXTENSIONS § Typed blobs](SIGNED_EXTENSIONS.md#typed-blobs)) | `signature`: the sending device key's id (`1`, ml-dsa-65; 3310 bytes); `copies[].key_init_b64`: KEM id `1` (ml-kem-768), then the ciphertext (1089 bytes); `copies[].payload_b64`: AEAD id `1` (xchacha20-poly1305), the bytes unchanged. All standard **base64** (RFC 4648, padded) |
| Extension area | `ext_b64` at the top level: standard base64 of the entries; absent when empty (every envelope at release 1). No area per copy: what is per device belongs in the copy's ciphertext |
| Vectors | pp-specs `vectors/envelope_vectors.json`: the signed bytes of a fixed envelope (empty area, one unknown non-critical entry) and fixtures with the receiver's verdict |

**Receiver** ([SIGNED_EXTENSIONS § The receiver's order](SIGNED_EXTENSIONS.md#the-receivers-order)): `envelope_version` first — missing or below 4 is an older app's and refused; above 4 is a newer app's (below). Then the fields and the area (malformed: refused), the typed blobs' algorithm ids (one this build does not know: a newer app's, as a higher version), the signature with the sending device's key from the sender's card (a forgery: refused), and last the area's critical entries: one this build does not understand, once the signature verified, is a newer app's too. Unknown non-critical entries are ignored and kept.

| Field | Type | Required | Notes |
|-------|------|----------|-------|
| `envelope_version` | integer | yes | **4** (the signed-format cutover, release-compatibility RC020; release 1's floor: 3 and below, made before it, are refused). Signed (D072). Bump independently of `ChatPayload.payload_version`. A **higher** one (up to 2³¹−1) — or an envelope naming an algorithm id this build does not know, or (after its signature verified) holding a critical extension it does not understand — is a newer app's: only `message_id`, `sender_contact_id`, `sender_device`, `route.kind` / `channel`, `timestamp`, `stream_key`, `order_key` and each copy's `recipient_device`, `session_epoch` and `sender_seq` are read, loosely — nothing is decrypted or verified. The receiver closes that seq as empty in our copy's numbering (at the epoch the pair is at; it moves no epoch), stores one "update to view" row with no seq, and marks the sender as using a newer app ([COMPATIBILITY § Wire / peer](COMPATIBILITY.md#wire--peer-newer-apps), release-compatibility INVENTORY T2) — on the relay poll, in history answers and over a link alike, so a thread never waits in Gap for it. |
| `message_id` | string, 1–96 chars of `[A-Za-z0-9_-]` (a UUID in practice) | yes | Dedup key (D034). Inbound envelopes with any other character or length are rejected: the id lands in generated RML and as a SQLite key |
| `sender_contact_id` | string | yes | Sender **communicating identity value** (D079) — the Account ID |
| `sender_device` | string | yes | The sending device's PeerId; its key signs the envelope (M021) |
| `route` | object | yes | See `Route` below |
| `body` | object | yes | **`body.e2e`** — see below (D090) |
| `body.e2e.copies[]` | array, 1–8 | yes | One per recipient device (at most one with no `recipient_device`: the account copy) — see below |
| `timestamp` | integer (i64) | yes | Unix **milliseconds**; display metadata; not sort authority (D054). Included in sign bytes (E014). |
| `signature` | string | yes | The typed signature (id `1`, ML-DSA-65) by the sending device's key over the canonical sign bytes; **base64** (RFC 4648, padded) |
| `ext_b64` | string | no | The signed extension area's entries, standard base64 ([SIGNED_EXTENSIONS](SIGNED_EXTENSIONS.md#the-extension-area)); absent when empty. No type is defined at release 1 |

### Relay routing metadata (unsigned — v1)

Set by the **sender client** in the HTTP `RelayWireRecord` (not inside `blob_b64`). The relay indexes on these fields; they are **not** included in E014 sign bytes.

| Field | Type | Required on send | Notes |
|-------|------|------------------|-------|
| `recipient_account_id` | string | yes | The inbox owner's Account ID — relay delivery target |
| `stream_id` | string | yes | Opaque conversation scope, per sending device (an account's devices share its Account ID): `v2:{channel}:{id_lo}:{id_hi}:from:{sender_device}` (direct, the pair's sorted Account IDs), `v1:g:{hash}:from:{sender_device}` (group, below), the control lane's `v1:control:{lo}:{hi}:from:{sender_device}` |
| `index_key` | integer (u64) | yes | Unique and rising per sending device (ms × 1000 + a counter): one per record — a message can be several records (a device's copy over a link that failed, then the relay) |

**Client builders:** `common/chat/RelayStreamKey.*` (delivery) maps to wire `stream_id`.

**Group stream id (group-chat G018 item 7):** `v1:g:` + lowercase hex of BLAKE2b-128 (libsodium `crypto_generichash`, 16-byte output) over LenUtf8 of, in order, the tag `pp-browser:group-stream-v1`, the group id, and the two accounts of the pair (sender and member account ids, the lower first by bytes), then `:from:{sender_device}` (`BuildGroupRelayStreamKey`). Both accounts and all their devices compute it; the relay, which never sees the group id, cannot, and one sender's streams to two members of one group look unrelated. No epoch: a record carries copies for several device pairs, each at its own epoch (M022). A device holding a record with no copy for it (a sibling's only) finds the group by computing this for the groups it shares with the sender (`copy_ask`). Stream ids of the earlier form (`v2:group:{group_id}:…`) are not read again (clean cutover).

### `Route`

| `kind` | Fields |
|--------|--------|
| `direct` | `channel`: `e2e` \| `e2e_public` |
| `group` | none — a group copy names its group only inside its ciphertext (G018 item 7); a route with `group_id` is refused |

### `body.e2e` (D090, E024, M022)

| Field | Type | Required | Notes |
|-------|------|----------|-------|
| `copies[]` | array | yes | 1–8 copies, at most one per device — the control lane too (M024; an app before it refuses a lane record that is not one account copy) |
| `copies[].recipient_device` | string | no | The recipient's device (PeerId) this copy is for; absent: the account copy |
| `copies[].session_epoch` | integer (u32) | yes | The copy's device pair's `e2e_public` session epoch (the account-level one for an account copy) |
| `copies[].sender_seq` | integer (u64) | yes | Our count in that pair (0 on the control lane) |
| `copies[].key_init_b64` | string | no | **`e2e_public` only** — a typed KEM ciphertext (id `1`, ML-KEM-768: 1089 bytes) opening the copy's session: to that device's KEM key, or the account KEM for an account copy (M021). `psk_rotate`: wrap to account KEM or conversation KEM (**E027**); authenticity via AEAD `detail.key_init_hash`. Relay may store/forward; must not learn PSK. Signed. Omit on **`e2e` (private)** and when the recipient device already has the session (except `psk_rotate`). |
| `copies[].payload_b64` | string | yes | RFC 4648 base64 of `[aead id:1][nonce:24][ciphertext+tag]` (E009; the first byte, `1`, is the AEAD id xchacha20-poly1305) |
| `sender_card` | object | no | Only when a copy carries a `key_init_b64` or is the account copy — or on the control lane, whose sender decides (`ControlLaneCarriesCard`): the sender's account card ([ACCOUNT_CARD](ACCOUNT_CARD.md)) — the device list the receiver verifies the sending device with and answers. Must name `sender_contact_id`. |
| `sender_card_at` | integer (i64) | no | The `issued_at` of the sender's newest account card, on every envelope (M021 d6). A receiver whose kept card is older asks the sending device for it (`card_ask`, below). Not signed — a false value costs at most a rate-limited ask and never stops a later one (`CardAskGate`, below); the card proves itself |

**Call media keys on the control lane ([M024](../../projects/multi-device-account/DECISIONS.md#m024--the-control-lane-goes-per-device-a-calls-media-key-rides-the-copy)):** a `call_invite`'s and a `call_media_key`'s `detail` carry the call's epoch key as `media_epoch` (u32), `media_key_id` and **`media_key_b64`** — the 32-byte key itself, base64. It needs no wrap of its own: the lane copy it rides is sealed for one device of the peer's, in that device pair's session (or the account copy, in the account pair's), and the envelope is signed by the sending device. A receiver takes `media_key_b64` only when it is 32 bytes; otherwise (absent or malformed) nothing is taken and the call stays on the epoch it has a key for. An invite may go without it (the key then follows as `call_media_key`).

**Group (D095, E022):** `route.kind=group` and the same `copies[]` — one record per member account, a copy per member device (or the member's account copy while we know none of its devices). Each copy is numbered in its pair (G010/G011): `session_epoch` is the device pair's `e2e_public` session epoch — the copy is keyed by that session — and `sender_seq` the sender's own count for the group in that pair; receivers tell senders apart per (thread, sending device, epoch). No envelope names a group (G018 item 7): a group copy's AEAD plaintext is a **group copy**, not a bare ChatPayload —

| Field | Encoding |
|-------|----------|
| `group_copy_version` | `u8` = **`2`** (G018 item 5; version 1, without the roster state, is not read: unreleased) |
| `group_id` | **LenUtf8** (1–128 bytes, no control characters) |
| `statement_epoch` | `u64` BE — the `roster_epoch` of the owner's statement the sender holds (0: none yet) |
| `changes_hash` | **LenUtf8** — lowercase hex BLAKE2b-256 of the unfolded changes the sender holds (`group_change::ChangesHash`: the tag `pp-browser:group-changes-v1` as a u32 BE length and bytes, the count u64 BE, then each distinct change id, sorted, as a u32 BE length and bytes); 64 characters |
| `chat_payload` | **LenBytes** — the message's ChatPayload v1 (below) |

with nothing after it, the whole within `kMaxE2ePlaintextBytes`. A higher `group_copy_version` (read after the AEAD opened) is "made by a newer app": the group the copy's stream id names (one the sender and we share) gets an "update to view" row, the sender's seq there consumed; with no such group, only the notice. A receiver whose own roster is behind the copy's — a statement with a lower epoch, or the same one with another `changes_hash` — asks the copy's sender for what it lacks (the catch-up below), at most once per group every 30 s; a sender behind it is not asked (it asks when our copy reaches it). The AEAD and the signed copy hash bind the copy to the group it names. The receiver refuses, before reading, a copy from a blocked sender or one it shares no group with; after decrypting, one for a group that we and the sender are not both on its roster of (same outcomes as when the route named the group). See [group chat DESIGN](../../projects/group-chat/DESIGN.md).

---

## `ChatPayload` (v1 — binary, D087/D088)

Unified body for disk and E2E AEAD plaintext (D026, E010). Stored canonically in `messages.chat_payload` BLOB (D069/D078).

**Encoder:** **`ChatPayloadCodec::Encode`** / **`Decode`** in `base/messaging` using **`WireLenUtf8`** and **`OutputArchive`**.

### Binary layout (`payload_version = 1`)

| Offset | Size | Field |
|--------|------|-------|
| 0 | 1 | `payload_version` = **`1`** |
| 1 | 1 | `content_type` enum — see table below |
| | var | `text` — **LenUtf8** |
| | var | **Type tail** — inline fields below (not a nested length blob) |

| `content_type` | Value |
|----------------|-------|
| `text` | `0` |
| `system` | `1` |
| `annotation` | `2` |
| `contact_card` | `3` |
| `crypto_tx` | `4` |
| `attachment` | `5` |
| `text_spans` | `6` |

**Rules:** after a successful decrypt, an unknown `content_type`, a `payload_version` above `1` or a `sub_version` above the type's (the contact card's `3`, every other `1`) is a newer app's message (R018 / [COMPATIBILITY.md](COMPATIBILITY.md)): decoded as `ChatContentType::Unsupported` (nothing after a newer `payload_version` byte is read), stored with its ChatPayload bytes **as received** (so the row reads as the real message once this app is updated), shown as "Update the app to view this message.", and its `sender_seq` consumed like any stored message; the sender is marked as using a newer app (`ReceiveFailure::NeedsUpdate`). Reject malformed tails for known types, and a lower `sub_version` (retired). Max serialized size: **`kMaxE2ePlaintextBytes`** (128 KiB) after decrypt (D029). Bump **`payload_version`** for breaking layout changes.

`content_type` **`0xFF`** is never sent: it is the local row of a newer app's message nothing readable was kept of (a newer blob byte or group copy, [MESSAGE_ENCRYPTION](MESSAGE_ENCRYPTION.md)) — `payload_version` 1, `0xFF`, an empty text. A peer's `0xFF` is an unknown type like any other.

### Type tails (inline, v1)

**`content_type = text`:**

| Field | Encoding | Canonical rule |
|-------|----------|----------------|
| `sub_version` | `u8` = **`1`** | **Omit** when `format = plain` (0) — default |
| `format` | `u8` | **`0`** = plain |

**`content_type = system`:**

| Field | Encoding |
|-------|----------|
| `sub_version` | `u8` = **`1`** |
| `control_type` | **LenUtf8** |
| `detail` | **LenUtf8** (empty = zero length) |

**Group membership `control_type` values (Bucket C):** `group_invite`, `group_invite_accept`, `group_invite_decline`, `group_invite_refused`, `member_joined`, `member_removed`, `group_change` (G018, below), `owner_transferred`, `group_renamed`, `group_forked`, `group_dissolved` and `group_dissolved_sibling` (G016, below), `member_role_changed` and `group_preset_changed` (G017, below), and the roster sync controls `group_roster_statement`, `group_roster_request`, `group_roster_reply` (below). Detail JSON schemas: [group chat DESIGN § Membership events](../../projects/group-chat/DESIGN.md#membership-event-wire-schema).

**Owner-signed roster (group-chat G012, G013).** `member_joined` and `member_removed` from the owner carry `roster_statement` in `detail`; `owner_transferred` carries `owner_transfer`. Both are additive (an app before them ignores the field; a receiver without them just holds no statement).

- `roster_statement` (roster statement v4, [release-compatibility SIGNED_FORMATS § 2.5](../../projects/release-compatibility/SIGNED_FORMATS.md#25-group-roster-statement-v4-dissolved-owner-transfer-v2-roster-change-v2)): `{ statement_version: 4, group_id, roster_epoch, members[{ identity, role, joined_at, added_by? }], preset, title?, title_version?, removed[{ identity, removal, by }]?, links[{ link_id, secret_hash, maker, expires_at, max_uses?, uses? }]?, folded[{ id, base_epoch }]?, change_floor_epoch?, owner, owner_public_key, owner_chain[]?, ext_b64?, owner_signature }` (the optional fields omitted when empty or 0). `members` sorted by identity, exactly one `role: owner`, who is `owner`; any number `role: admin` (G017); the rest `member`; `added_by` who brought them in (G019: the signer of the `add` folded). `preset` is `open` or `managed` (G017: who brings people in and renames). `removed`: accounts removed and not re-admitted, `removal` the id of the `remove` that took them out (what a re-admit names, G018 R2). `links`: live invite links (G021, o5, below): `uses` how many joined by it in the changes the owner folded (0 omitted). `folded`: every change the owner folded into this statement or an earlier one whose `base_epoch` is not below `change_floor_epoch` — a device drops a change it names; a change whose own `base_epoch` is below the floor is dropped as too old. `statement_version` is read first (a higher one: "update needed", nothing verified; a lower or missing one: refused). `owner_signature` is the owner's **account** key's typed signature (`owner_public_key`, a typed key in base64; `AccountIdFromMlDsaPublicKey` of the raw key must equal `owner`; [SIGNED_EXTENSIONS § Typed blobs](SIGNED_EXTENSIONS.md#typed-blobs)) over the v4 bytes: `pp-browser:group-roster-statement` 00 u8 4, then `group_id`, `roster_epoch`, `owner`, the member count then per member `identity`, `role` (as received: a role this build does not know still verifies, then reads as `member`), `joined_at`, `added_by`; `preset` (as received; unknown reads as `open`); `title`, `title_version`; the removed count then per entry `identity`, `removal`, `by`; the link count then per link `link_id`, `secret_hash`, `maker`, `expires_at`, `max_uses` (0: none), `uses`; the folded count then per entry `id`, `base_epoch`; `change_floor_epoch` — every string a u32 BE length then its bytes, every integer u64 BE, every list sorted (members and removed by identity, links by `link_id`, folded by `id`), then the extension area (`ext_b64`'s entries, [SIGNED_EXTENSIONS § The extension area](SIGNED_EXTENSIONS.md#the-extension-area); an unknown critical entry is "update needed" once the signature verifies). Verify also refuses a removed account that is a member, a repeated removed account, link id or folded id, a folded entry below the floor and a floor above the epoch. (Nothing older is read: the signed-format cutover is a clean break. Vectors: pp-specs `vectors/group_roster_vectors.json`.) A receiver takes the roles and the preset of the statement it keeps; its roster is that statement plus the changes it holds (below).
- **Changes on top of the statement (G018).** `group_change` (a stored DM, from the signer's device to each member, and for a `remove` to the removed account too — the members first, G020) `detail`: `{ group_id, change }`, `change` a signed roster change (v2, SIGNED_FORMATS § 2.5): `{ change_version: 2, group_id, base_epoch, signer, signer_device, signer_card?, at, change, body, ext_b64?, signature }` — `change` one of `add`, `leave`, `remove`, `rename`, `link_add`, `link_revoke` with its `body` ([group chat DESIGN § Change](../../projects/group-chat/DESIGN.md#change-g018): fields; sign bytes `pp-browser:group-roster-change` 00 u8 2, then its fields from `group_id` on as DESIGN lists them, then the extension area; the change id = hex BLAKE2b-256 of the sign bytes). `change_version` is read first; a `change` kind this build does not know is "update needed" (its body's layout is a newer app's, so its bytes cannot be rebuilt). `signature` is the typed signature of the **device** key of `signer_device`, which the signer's account card must list (G018 item 9); `signer_card` (not signed: it proves itself) rides the first send of a change. A receiver in the group, from the signer or a member handing it on, keeps a change that proves itself — or one no card it has lists the device of (it asks the device for its card, and the change counts once it arrives); a forged one is refused. Its roster is then recomputed: the latest statement plus every held change by R1–R6 ([DESIGN § Change](../../projects/group-chat/DESIGN.md#change-g018)); a change that counts gets its line in the group's chat, once. Built producers (o2): **`leave`** — a member's leave is its signed change (it names the adds that brought the leaver in — those it holds and the ids its statement's `folded` lists, newest first within the 256 limit, so a receiver that missed that statement still undoes the add — and its own unfolded changes; an admin's `remove` names the member's adds the same way); `member_left` is no longer sent, and one received changes nothing. **`remove` by an admin** — admins remove members (not admins, not the owner); the removed account's chat goes read-only (`sync_state` `removed`), saying who removed it. The owner's own removal stays `member_removed` with the statement re-signed at once (its own `remove`, signed and folded into that statement, is the `removal` the `removed` entry names). **`add` by a member or admin** (o4, G019, below) — the inviter's device signs it once the invitee accepts. **`rename` by a member or admin** (o4, G017) — whoever the preset lets rename (Open: any member; Managed: admins) signs `rename` with `title_version` one past the highest the roster holds, fans it out, and the group's chat reads "{signer} renamed the group to …" (the owner still sends `group_renamed`); the chat's shared title follows the rename that counts (R4). **`link_add` / `link_revoke`** (o5, G021, below) — a link's maker, per the preset, and its revoke by the maker, an admin or the owner.
- **Members invite (G019, o4).** Who may invite is `GroupAllows(Invite, role, preset)`: Open any member, Managed the owner and admins. The `group_invite` DM goes from the inviter as before, with `owner_identity` (the group's owner, omitted when the inviter is the owner) and `member_count` (how many are in the group; never who — the member list and cards reach only someone who joined), both additive; `actor_role` is the inviter's role. A member may not invite an account on the group's removed list (refused locally; such an add is void anyway, R2); the owner's or an admin's invite of one is a re-admit. The invitee's `group_invite_accept` goes back to the **inviter**, whose device checks its own pending invite (this group, this invitee, not expired, room left — else `group_invite_refused` `group_full`) and that it may still invite under the preset and its role now (else `group_invite_refused` with `reason: "not_allowed"`; the invitee's line reads "You were not added to the group"). The owner then adds them itself (`member_joined` with its re-signed statement, as before, now with `added_by`). A member or admin instead signs an **`add`** (`member`, `invite_nonce`, and `readmits` = the `removal` of the account's `removed` entry — the statement's, else the held removal that counts — when it brings back someone removed), holds it, recomputes, and — only if the add counts there (R5: else the invitee is refused `group_full` and the add goes nowhere) — sends `group_change` to every member but the newcomer with **`newcomer`** in `detail` (`{ member_identity, card? }`: the newcomer's account card as the inviter keeps it, kept by a member only once the add counts there; the relay reaches the newcomer by its Account ID, so no route rides along), then the newcomer's join bundle. The owner folds the add into its next statement (`added_by` the signer) when its device is online.
- **The join bundle (G018 item 6, G019 2):** what the inviter — the owner or a member — sends the newcomer is `member_joined` naming the newcomer, with `invite_nonce` (the invite it answers), `added_by`, `members[]` (each with the inviter's kept card, within 128 KB of cards), `roster_statement` (the owner's: freshly signed by the owner, the one it holds from a member) and `changes[]` (every change the inviter holds, the add first, each signer's card once; at most 64 and about 96 KB, `more: true` when cut — the newcomer then asks the inviter, as a catch-up, for the rest). The newcomer takes it only from the inviter of an invite of its own it accepted (an owner that names none: the owner it knows) and trusts nothing in it: the statement must verify for the owner the invite named (or one its chain hands the group to), and the roster the statement and the changes give (each change proving itself) must list the newcomer — checked before anything is kept, so a bundle that does not prove the join leaves the group as accepting left it. Only then is the statement kept, the changes held (no lines: they came before the join), the roster written, and the cards and routes kept for those it lists. The members' `member_joined` from the owner carries `added_by` too; the lines read "Alice added Carol" (G019 5).
- **Invite links (G021, o5).** A link is text, `pp://join/` + base64url (unpadded) of `link_id` (16 random bytes) ‖ `secret` (16 random bytes) ‖ `expires_at` (u64 BE, Unix ms) ‖ the maker's account id (UTF-8, the rest; at most 128 bytes, `account:…`) — nothing of the group, its name or its members. Its maker (whoever the preset lets: `GroupAllows(MakeInviteLink…)`, Open any member, Managed the owner and admins) signs a **`link_add`** (`link_id` the 16 bytes as lowercase hex, `secret_hash`, `expires_at`, `max_uses`, 0 for no limit; default lifetime 7 days) and fans it out as `group_change`; `secret_hash` = lowercase hex BLAKE2b-256 over the tag `pp-browser:group-link-secret-v1`, the link id (hex) and the secret, each a u32 BE length then its bytes — the secret itself never enters the roster. A **`link_revoke`** (`link_id`) by its maker, an admin or the owner ends it. A link is live while not revoked, not expired and its maker is in the group (a maker who left or was removed takes their links with them, whatever the expiry; a `link_add` that no longer counts because its signer is out is such a link too). Its **uses** are the adds carrying its `link_id` that took someone in — the statement's `uses` plus the held ones; the owner's fold adds them in. The engine does not void an add over `max_uses`: the answerer refuses it (below).
- **Joining by a link (G021, o5)** rides the **control lane** under its own family (`group join`: the joiner is a stranger, not a member; account copies carrying the sender's card, never stored, applied once within 10 min), `control_type` / `detail`:
  - `group_join_request` (joiner → the link's maker's account: every device of it may answer) `{ request_id, link_id, secret }` (`secret` lowercase hex).
  - `group_join_preview` (answerer → joiner) `{ request_id, group_id, owner, group_title, member_count, device }` — only once the answering device's checks pass: the group's shared name and how many are in it, never who; `group_id` and `owner` so the joiner can take the join bundle (its statement must verify for `owner`, as an invite's `owner_identity`); `device`, the answering device's PeerId (the confirm names it, so one device admits).
  - `group_join_refused` (answerer → joiner) `{ request_id, reason }`, `reason` one of `expired`, `revoked` (revoked, or its maker out), `used_up`, `removed` (the joiner is on the removed list: only an owner's or admin's invite brings them back, G020 5), `group_full`, `rate`. A word the joiner does not know reads as `revoked`.
  - **No reply for an unknown link or a wrong secret.** A request whose link no group on the answering device names (and that it did not make), or whose secret does not match, is **dropped**: nothing is sent, so a stranger can neither make our devices write to any account nor use the reply to learn whether a link exists. Dropped requests are counted together and logged at most once a minute with their number — never the requester or the link id. Every refusal above is sent only after the secret matched. The joiner, hearing nothing within 15 s, is told the maker may be offline or the link mistyped or unknown to them.
  - `group_join_confirm` (joiner → the answerer's account) `{ request_id, device }` — only the device named acts, and only for a request it previewed to that account within 10 min.
  - **The answerer's checks**, in order: the secret — against the `secret_hash` of a group's roster here that names the link (live or ended), else against the secret of a link this device made (`group_invite_links`, while the profile is unlocked), in constant time — no link or no match: dropped (above); at most **20 requests an hour per link** (in memory, counted only once the secret matched) — else `rate`; revoked or its maker out — `revoked`; expired — `expired`; a link of its own the roster no longer names (its revoke or the maker's leave folded away, the group gone) — `expired` past its expiry, else `revoked`; the answerer in the group and still allowed to add under the preset — else `revoked`; `uses` < `max_uses` — else `used_up`; not on the removed list — else `removed`; room under 50 (someone already in is let through: they get the bundle again) — else `group_full`. On the confirm it checks again (no new rate count), then signs an **`add` with `link_id`** (never a re-admit), holds it, and — if it counts (R5) — sends `group_change` with `newcomer` to the members and the join bundle (`member_joined`, below) to the joiner with `invite_nonce` = the `request_id`; else `group_join_refused` (`group_full`).
  - **The joiner** accepts a preview only from the link's maker's account, for a request of its own; on Join it keeps the join's record — an accepted invite from the answerer under the request id, naming the preview's owner (`group_link_join::JoinRecord`) — makes the group's chat ("You joined by {maker}'s link"), and sends the confirm. The join bundle is then taken from the answerer of a join it confirmed, for that request alone, and checked like any bundle (`CheckJoin`: the statement for the owner, the roster listing the joiner). The joiner's own `group_invite_policy` does not apply: they asked to join. No answer within 15 s: the joiner is told the maker may be offline. A link already past its expiry is refused on the joiner's device without asking.
  - The add's line, `member_joined` with **`by_link: true`** (additive) and `added_by` the answerer, reads "Erin joined by Bob's link" ("You joined by Bob's link", "Erin joined by your link").
  - **Stated limits:** whoever holds a link learns its maker's account; a leaked link lets strangers ask, and join, until it expires, is used up or is revoked (admins remove, G020). The request goes to the maker only — the link names nobody else — so a link works while one of its maker's devices is online to answer; the answerer's rate limit and its open previews (at most 256) are per device and in memory. A flood of made-up requests costs the answering device its search for the link and the secret's check, nothing it sends. Two of the maker's devices answering the same request each preview it; only the one the confirm names admits.
- **The owner folds** the changes it holds into its next statement — every statement it signs folds them (`roster_epoch` one past the one held when what it says changed): a few seconds after a change reaches its device, and when its messaging starts — and sends it as `group_roster_statement`. Folding at epoch e raises `change_floor_epoch` to e − 32 (never lower) and leaves out of `folded` what is below it.
- `member_removed` `detail` carries `by` (who removed them: the owner here) since G020; the line reads "Alice removed Carol".
- `owner_transfer` / each `owner_chain[]` entry (owner transfer v2): `{ transfer_version: 2, from, from_public_key, to, roster_epoch, ext_b64?, signature }`, `from_public_key` and `signature` typed, signed by `from`'s account key over `pp-browser:group-owner-transfer` 00 u8 2, `group_id`, `from`, `to`, `roster_epoch` (same encoding), then the extension area. `transfer_version` is read first. A statement's chain lists every transfer since the group began, oldest first, each starting where the last ended, epochs rising to at most the statement's, the last ending at `owner`. A device that knows owner X accepts a statement signed by its owner when that owner is X or the chain moves the group away from X; among valid statements one signed by an owner a chain shows had already handed the group on at that epoch loses, then the highest `roster_epoch` wins.
- `group_roster_statement` (owner → members) `detail`: `{ group_id, roster_statement }` — sent when no roster event carries the new roster (after a fold, and by a new owner once a transfer reaches it).
- `member_role_changed` (owner → members, a stored DM) `detail`: `{ group_id, member_identity, role, roster_epoch, roster_statement }` with `role` `admin` or `member` (never `owner`: that is a transfer); `group_preset_changed` the same with `preset` instead of `member_identity` / `role`. Each bumps the roster epoch. A receiver in the group applies the carried `roster_statement` only when its sender is that statement's owner, refuses the event when the statement does not bear it out (the member holds that role, the preset is that one), and keeps the group chat's line ("Bob is now an admin"). Who may do what under a role and preset is `GroupAllows` (`lib/conversation/GroupPermissions.h`); `@everyone` reaches from the owner and admins.
- `group_roster_request` (a member checking its roster, e.g. after a restore → the owner and the members it knows) `detail`: `{ group_id, request_id, roster_epoch, statement_epoch, changes_hash?, after? }` — `statement_epoch` and `changes_hash` what the asker holds (as its group copies carry them). A check still unanswered is asked again (a new `request_id`) after 15 s, 60 s and 5 min, as well as when a member's group message arrives or messaging starts: an answer can be lost, sealed for a device the member did not know yet, on a lane that does not resend. **Catch-up (G018 item 5):** the same request, to the one member whose group copy showed a newer roster, while the group stays active (sends go on); `after` asks for the changes after that id when a reply had more.
- `group_roster_reply` (→ the asker) `detail`: `{ group_id, request_id, roster_statement?, removed, changes[]?, more? }`. The owner answers with a statement signed now (folding first what it holds); a member with the one it holds, and `removed: true` when its roster no longer has the asker (not while it is checking its own). When the asker's `changes_hash` is not the replier's, `changes` carries the unfolded changes the replier holds (after `after`, in id order; each signer's card once), at most 64 and about 96 KB — `more: true` when there are more, and the asker asks again `after` the last one. The asker keeps those that prove themselves and recomputes its roster.

**Group dissolved (G016).** `group_dissolved` (owner → each member, a stored DM) `detail`: `{ group_id, roster_statement }` where `roster_statement` is the form above with `"dissolved": true` (omitted otherwise) and `roster_epoch` one past the owner's last. A dissolved statement (`statement_version: 4` too) is signed under its own domain `pp-browser:group-dissolved` in place of `pp-browser:group-roster-statement` (everything else as above), so a roster statement cannot be turned into one nor the reverse; it is never held as a roster (`KeepStatement` refuses it). A receiver acts only when it is in the group, the sender is the statement's owner, and the statement verifies for the owner it knows (or one the chain hands the group to): it empties the roster, drops the send target, voids pending invites to the group and marks it dissolved (`group_metadata.sync_state` `dissolved`); the chat stays, read-only, with one line. The owner must also be the one we know or one the chain hands the group to, the statement not older than our roster epoch, and its owner not handed on by then — judged against the transfers we hold and the statement's own (a former owner and a stale chain are rejected; A to B to A is accepted again). Not in the group, already dissolved, or not holding the group: ignored.

A dissolved group **answers a `group_roster_request` with the dissolve** in `group_roster_reply.roster_statement` (the owner signs it again), and a requester that gets one applies it by the same rule, so a restored member leaves "checking" and keeps the chat. The owner's **other devices** are told on the control lane (`group_dissolved_sibling`, same `detail`, from our own account only) and end the group the same way. An invitee whose invite is still out gets `group_invite_refused` with `reason: "group_dissolved"` (also for an accept that arrives later); one that had already accepted ends its group, and the invite's card closes. The DM carrying it is kept out of direct-chat transcripts, previews, unread counts and notices (the group's chat gets the one notice). An app before G016 does not know the type: it stores a plain system line in its direct chat with the owner (the `display` text, "The group owner dissolved this group") and the group goes on for it — its sends are dropped by every app that dissolved.

**Sent-message copies (`control_type` `sent_copy`, M021 d3):** what one of an account's devices sends in a public direct chat or a group also goes, as a control-lane notice to the account itself (one account copy sealed to the account KEM, signed by the sending device; its card rides only the first notice after the card changed — the siblings check the rest with the card of their account they keep), to the account's other devices. `detail` JSON: `{ to_account | to_group, message_id, timestamp, row_b64 }` — the sent message's ChatPayload row (base64) and where it went. A sibling files it as a message it sent (`local:self`, no numbering), in the chat with `to_account` (opened if needed) or the group's chat if it holds the group, once per `message_id`; not news (no unread count or notice). Its sender skips it; one from another account is never read as one. Reactions and deletes (annotations) are copied too and applied as a peer's are: a delete for everyone made on one device deletes the message on the others (also when it comes first). Not copied: private `e2e` chats (M014), controls.

**Missing-copy ask (`control_type` `copy_ask`, M021 §9):** a device that finds a chat record from another account with copies for its siblings but none for itself waits 20 s (its copy may come over a link) and, if the message still has not arrived, asks the sending device: a control-lane account copy to the sender's account (carrying the asker's card) with `detail` `{ message_id, group_id?, to_device, from_device }` (`group_id`: the group whose stream id the record had — the route names none). Only `to_device` answers, for a message it sent (not a sibling's copy), to a device the asker's card lists (and, in a group, a member): one copy sealed in their device pair, sent as any copy is. Once per message on each side.

**Newer card ask (`control_type` `card_ask`, M021 d6):** a receiver whose kept card of an account is older than an envelope's `sender_card_at` asks that envelope's sending device for the card: a control-lane account copy to the account, `detail` `{ to_device }` — through the relay, as a direct link may be refused by the sender's privacy gate. The device named answers with the `device_list` notice (an account copy: its card rides it). An unverified envelope also asks (no card kept for its sender, or its device not on the one kept — M025). Since `sender_card_at` is not signed, the receiver (`CardAskGate`) remembers an ask by **when** it went, never by the version claimed: an account is asked again no sooner than 10 min after (`kCardReaskGapMs`) — sooner only for a verified envelope naming a newer list than last asked for, and a hint more than 10 min past the receiver's clock (`kCardAtClockSkewMs`) counts as no version. Asks on an unverified envelope's word are once per account per 10 min and at most 8 a minute in all (`kUnverifiedCardAsksPerWindow`), whoever they name; at most 512 accounts are remembered, each forgotten 10 min after its ask. A card that rides an envelope in a **newer `card_version`** than the receiver reads (release-compatibility INVENTORY U2) is not kept and marks its account as using a newer app (the chat header says so, one notice a day); the account is then not asked at all for 24 h (`kCardUnreadableReaskGapMs`, `CardAskGate::NoteUnreadable`) — the answer would be the same card.

**Group made during a call (G022).** `group_invite` `detail` may carry `context: "call"` and `call_id` (additive: omitted on any other invite; an app before them shows the ordinary invite). The inviter sets them when it made the group from that call ("Make a group…"); the invitee is named by account, since people met in a call need not be contacts. The invitee's `group_invite_policy` (`everyone` by default since 2026-11-11; this describes a profile set to `contacts_only`) refuses a stranger's invite — except one with `context: "call"` whose `call_id` is a call this device is in right now with the inviter in it too (both Joined, the call not ended); a blocked inviter, and the `nobody` policy, still refuse it. Such an invite is still the ordinary one: nobody is added without accepting it. While the call goes on the invitee's call screen shows it as a banner ("{maker} made a group "{name}" with everyone here — Join / Not now"): Join is the ordinary `group_invite_accept`; Not now leaves it pending (the invite card stays in the direct chat). The live call is not tied to the group. The group's first line (local to each side: the maker's `member_joined` for itself, the joiner's on accept) carries `context: "call"` and reads "Group made during a call".

**Group size (G014):** at most 50 active members (pending invites do not count). The owner — and since G019 any inviter — refuses to create or invite past it; an accept that comes when the group is full adds no one, and the inviter sends the invitee `group_invite_refused` (a DM) `detail`: `{ group_id, invite_nonce, reason: "group_full" }` (`"group_dissolved"` after G016, below; `"not_allowed"` after G019: the inviter may no longer add them). The invitee, for an invite of its own from that sender, drops the group it made on accept (removed: read-only, with a line saying why).

`group_roster_request` and `group_roster_reply` ride the **control lane** (`route.kind` `control`: an account copy with the sender's `sender_card`, never stored, applied once while fresh): the asker may be a device restored from its backup, which keeps none of the account cards it had, and a device copy carries no card. One that arrives in the chat stream is dropped. `group_roster_statement` is a stored DM, kept out of transcripts, previews and unread counts.

**Public device-lock `control_type=psk_rotate` (E027 / D101)** — `e2e_public` only. `detail` is JSON:

| Field | Type | Notes |
|-------|------|-------|
| `rotation_id` | string | UUID; concurrent winner = lexicographically greater |
| `new_epoch` | number | u32 `session_epoch` after adopt |
| `wrap_kind` | string | `account_kem` \| `thread_kem` |
| `thread_kem_pk_b64` | string | Initiator conversation ML-KEM-768 public key |
| `key_init_hash` | string | BLAKE2b-256 of raw `key_init` bytes, lowercase hex |

AEAD uses the **current** `master_psk`. New PSK is only in `body.e2e.key_init_b64`.

**`content_type = text_spans`** (text with marked ranges — today a group message's mentions; group-chat [G015](../../projects/group-chat/DECISIONS.md)). A message with no span is still sent as `text` (`0`). Integers are big-endian; **LenUtf8** / **LenBytes** as in the encoding table above:

| Field | Encoding | Notes |
|-------|----------|-------|
| `sub_version` | `u8` = **`1`** | |
| `count` | `u8` | spans, at most **64** |
| span × `count` | `kind` `u8`, `start` `u32`, `end` `u32`, `body` **LenBytes** | `[start, end)` is a **UTF-8 byte** range of `text`; `body` is the kind's own fields |

Full layout: `payload_version(1) | 6 | LenUtf8 text | sub_version(1) | u8 count | count × { u8 kind, u32 start, u32 end, LenBytes body }`.

| `kind` | Name | `body` | Range covers |
|--------|------|--------|--------------|
| `1` | mention | `account_id` **LenUtf8**, nothing after | `@` + the member's public nickname as the sender's app inserted it |
| `2` | everyone | empty (length 0) | the inserted `@everyone` text, in the sender's UI language — display only, the kind carries the meaning |

A kind the receiver does not know is kept (its body as received) and not acted on: the text shows as normal. New kinds (a link, a reply quote, formatting) need no new content type and no "update to view" on older builds.

**Receive checks, two levels:**

1. **Structure** (reject the whole message, like any known type): a length past the end, bytes left after the last span (`ExactEnd`), a `sub_version` other than `1` (a higher one is a newer app's: "update to view", as above), `count` above 64, more than **50** mention spans (the group size limit, G014), two mention spans for one `account_id`, more than one everyone span, a known kind whose body is not exactly its fields.
2. **Ranges** (drop only the offending span; the text is shown as normal and one log line is written without account id or text): a range outside `text`, `start >= end`, overlapping another span, an end not on a UTF-8 character boundary, or a mention / everyone range whose text does not start with `@`.

**Eligibility is not checked at decode.** Spans that pass both levels are stored as they came. Mentions count only in a **group** thread (in a direct chat the text shows plain). Whether `account_id` is a member, and whether an everyone span came from the group's **owner** or an **admin** (G017: the owner the signed roster names, G012 — a former owner whose handover we hold cannot use it — and the admins that roster lists), is checked against the local roster when the message is **displayed** and when the **notification** is decided; one that fails counts as not there. Notifying, the mention marker and mute: [G015](../../projects/group-chat/DECISIONS.md).

**Local form:** a decoded `text_spans` is stored as `ChatContentType::Text`; `payload_json` is `{ "text", "spans": [{ "k", "s", "e", "id"?, "body"? }] }` — `id` for a mention, `body` (base64) for a kind this build does not know. Re-encoding a stored message for the same chat (history answer, resend) writes the spans back as received, unknown kinds included (`6` when any, else `0`). A copy into another chat (a future forward or quote) drops mention and everyone spans: those members are not that chat's.

Example (logical): `text = "Hi @Li Wei, all set"`, one mention of `acc-li` over `@Li Wei` (bytes 3–10) → `01 06 | LenUtf8 text | 01 | 01 | 01, 00000003, 0000000a, LenBytes(LenUtf8 "acc-li")`. An app before `text_spans` shows an "update to view" placeholder (R018); all devices of a group are expected on one build (unreleased, no backward compatibility).

**`content_type = contact_card`** (someone's contact, shared in a chat — [ACCOUNT_CARD.md](ACCOUNT_CARD.md)):

| Field | Encoding | Notes |
|-------|----------|-------|
| `sub_version` | `u8` = **`3`** | `2` (with a trailing `relay_user_id`) and `1` (local `contact_id`, `relay_user_id`, `avatar_url`, never sent) are retired: the relay reaches the person by the card's Account ID (multi-relay MR001) |
| `display_name` | **LenUtf8** | the sharer's name for the person — a label, not an identity |
| `card` | **LenUtf8** | the person's account card, or their key card when the sharer has none (JSON); checked before *Add* |

**`content_type = annotation`:**

| Field | Encoding |
|-------|----------|
| `sub_version` | `u8` = **`1`** |
| `annotation_type` | **LenUtf8** — `reaction` (add), `reaction_clear` (remove), `retract` ("delete for everyone": the sender withdraws their own `target_message_id`; `value` empty; D104), or `edit` (the sender replaces the text of their own `target_message_id`; D106); other types reserved |
| `target_message_id` | **LenUtf8** (UUID of target message) |
| `value` | **LenUtf8** — plain UTF-8 emoji string for reactions (not JSON object); for `edit`, the whole new text (plain text, at most 64 KiB like a typed message; empty in a blanked row, see below) |

Top-level `text` is the display glyph for `reaction` (may be empty for `reaction_clear`, empty for `retract`). A receiver applies `retract` only when its sender is the target's sender and the target is a message (not an annotation or a system line): the target becomes a local tombstone (D103) and its bytes are deleted; a target arriving after its retract is stored as a tombstone. `retract` is exempt from the per-target annotation cap. **Chat history** (`ChatHistoryResponder`) serves annotation rows as annotations on E2E channels (left out on plaintext ones), and serves a message deleted on the sender's device as a **placeholder**: same `message_id` / seq, annotation `retract` whose `target_message_id` is its own `message_id`; the requester stores it as a tombstone, which fills the seq so its gap closes. See [DESIGN § ChatPayload](../../projects/chat-storage-and-memory/DESIGN.md#chatpayload-unified-message-body--d026) and D098.

**`edit`** (D106). Top-level `text` equals `value`. No new field: the codec is the one above. A receiver applies an edit only when **all** of these hold, judged on the stored rows (sender = the verified envelope sender, time = the envelope `timestamp`, i.e. each message's own send time); otherwise it logs the reason (no content) and ignores it:
1. the edit's sender is the target's sender (as `retract`; in a group no member, admin or owner edits another's message);
2. the target is a text message (`text` / `text_spans`), not deleted;
3. `value` is not empty and at most 64 KiB;
4. 0 ≤ edit send time − target send time ≤ 15 minutes + 1 minute (an edit stamped before its message is refused). Both times are the author's own stamps; a receiver does not check them against its own clock or the time the edit arrived, so the window holds only for authors that stamp honestly;
5. it is newer than the edit the target already carries: later send time, or the same time and the larger `message_id` (never the seq, which is per device and restarts on a reinstall).

A text message stored with a rich body (`content_rml`, a locally drawn bubble; not on the wire) is not text for this rule: it is never offered for editing and an edit of it is refused as not text. A sender that voids an edit of its own before it went out (its message deleted, or edited again, on this device or by a sent copy from another of its devices) starts no further send of that edit (queued, or retried after a failed try); only a try already handed to the relay or a link, still on its way, can arrive.

The sender stamps an edit when the user taps Send (never before the edit it already applied to that message + 1 ms, so a later edit from a second device wins whatever its clock, and never before the message itself), and the stamp travels unchanged through queueing, retries and history. Applied, the target row is rewritten in place (same id, seq, order and send time; plain text — spans dropped) and marked edited; the edit row is never shown, causes no unread count, preview bump or notice, and is exempt from the per-target annotation cap — neither it nor a `retract` counts toward it: the cap (32 per message) counts reactions and annotation types the receiver does not know, so a message edited many times still takes reactions. An edit that arrives before its target is stored and judged when the target arrives (the newest passing one applies). Only the applied edit row keeps its text: superseded or refused edit rows, and every edit row of a message that is deleted, are **blanked** (same `message_id`, seq, target and time; `value` and `text` empty), so seqs stay filled and nothing of an earlier version remains; an edit arriving for a deleted message is stored blanked. **Chat history** serves an edited message as its current text plus its edit row as sent (original `message_id` and `timestamp`, never re-stamped), so the requester applies it however late it asks; blanked rows go out blanked. An edit is copied to our other devices like a sent message (public chats and groups; not private chats). A client that does not know `edit` keeps the original text and shows the new text as a badge on it (or an unlinked row), as for any unknown annotation type.

**`content_type = attachment` (relay blob upload a1):**

| Field | Encoding |
|-------|----------|
| `sub_version` | `u8` = **`1`** |
| `url` | **LenUtf8** — relay file share link of the ciphertext, `<origin>/api/relay/v1/files/<blob_id>/download?t=<token>` ([SERVICE_ENDPOINTS § HTTP relay files](SERVICE_ENDPOINTS.md#http-relay-files-chat-attachments)); the token is the download credential (7 days, 10 downloads), so the link is never logged whole. **Empty** when the file was pushed peer-direct only (no server copy; the receiver uses the pushed ciphertext or fetches from the sender) |
| `mime` | **LenUtf8** — logical type, chosen from the file extension: `image/png`, `image/jpeg`, `image/webp`, `image/gif`, `application/pdf`, `text/plain`, `video/mp4`, `video/webm`, `video/quicktime` (.mov), `audio/mpeg` (.mp3), `audio/mp4` (.m4a), `audio/wav`, `audio/ogg`; any other extension is `application/octet-stream`. Table only, nothing is transcoded; receivers must also accept mimes they do not know. |
| `filename` | **LenUtf8** — original filename |
| `byte_length` | `u64` BE — plaintext size |
| `content_hash` | **LenBytes** — BLAKE2b-256 of plaintext (32 bytes) |
| `content_key` | **LenBytes** — 32-byte AEAD key for file ciphertext |
| `blob_nonce` | **LenBytes** — 24-byte XChaCha20-Poly1305 nonce |

**Voice messages** are ordinary attachments, with no field of their own: `mime` = `audio/ogg`, `filename` = `voice-<duration in ms>.ogg`, content a mono 48 kHz Opus stream in a standard Ogg container (about 24 kbps; at most the voice limit, 120 s by default, so well under 1 MB). The name is a display convention only: a receiver draws a play bubble when `mime` is `audio/ogg`, the name is exactly `voice-<digits>.ogg` and the declared `byte_length` is at most 1 000 000; the length it shows comes from the name, clamped to its voice limit. Anything else (any other name, a larger file) is a plain file row. The receiver does not read the file before the person taps play; it then parses the Ogg as untrusted input (limits on pages, packet size and length) and shows "cannot play" when it fails. A client that does not know the convention shows the file row.

Top-level `text` is display fallback (usually `filename`). File bytes are AEAD-encrypted separately and uploaded as `application/octet-stream` (R006). See [relay blob DESIGN](../../projects/relay-blob-upload/DESIGN.md).

Rich types: further sub-layouts in [DESIGN § ChatPayload](../../projects/chat-storage-and-memory/DESIGN.md#chatpayload-unified-message-body--d026).

### Frozen vectors (BLAKE2b-256 of `0x01` ‖ bytes)

Regenerate: [`chatpayload_codec.py`](../../projects/e2e-message-crypto/tools/chatpayload_codec.py), [`gen_sign_vectors.py`](../../projects/e2e-message-crypto/tools/gen_sign_vectors.py).

#### Vector A — ASCII text, plain default (E014 / AEAD fixtures)

| Field | Value |
|-------|-------|
| Logical | `content_type=text`, `text="Hello"` |
| **`bytes` (hex)** | `0100000000000000000548656c6c6f` |
| **`body_hash` (E2E blob, hex)** | `f046c5fdbe2e312864d2dc1386e8c63eda7062f3ce2a2c1abed3860a1a566f3c` *(example — hash of `0x02` ‖ E2E blob)* |

#### Vector B — non-ASCII text, plain default

| Field | Value |
|-------|-------|
| Logical | `content_type=text`, `text="Café ☕"` |
| **`bytes` (hex)** | `01000000000000000009436166c3a920e29895` |

#### Vector C — system with LenUtf8 tail

| Field | Value |
|-------|-------|
| Logical | `content_type=system`, `text="Peer joined"`, `control_type="member_joined"`, `detail="alice"` |
| **`bytes` (hex)** | `0101000000000000000b50656572206a6f696e656401000000000000000d6d656d6265725f6a6f696e65640000000000000005616c696365` |
| **`body_hash` (hex)** | `b5bd1016b9ae31b1269638fe3fb86f44e1f74dfedc03bf3041812f885757453f` |

---

## `ChatHistoryRequest` (shared — libp2p D060; relay maps via `stream_key`)

Single request shape for **`FetchChatTargetMessages`** (D058) in pp-browser. **libp2p (D060):** UTF-8 JSON body on stream using the chat-shaped fields below. **HTTP relay (D027):** generic `GET /api/relay/v1/streams/messages` — the client maps this struct to relay query params (`requester_account_id`, `sender_account_id`, `stream_key`, `min_order_key`, `max_order_key`, `limit`, `order`). See [Stream history (HTTP relay)](#stream-history-http-relay) below.

Example libp2p / client JSON:

```json
{
  "requester_identity_kind": "account",
  "requester_identity_value": "account:local…",
  "peer_identity_kind": "account",
  "peer_identity_value": "account:peer…",
  "channel": "e2e",
  "session_epoch": 1,
  "min_sender_seq": 10,
  "max_sender_seq": 42,
  "limit": 50,
  "order": "asc"
}
```

| Field | Type | Required | Notes |
|-------|------|----------|-------|
| `requester_identity_kind` | string | yes | Authenticated caller identity kind |
| `requester_identity_value` | string | yes | Authenticated caller identity value |
| `peer_identity_kind` | string | yes | Other party identity kind |
| `peer_identity_value` | string | yes | Other party (`PeerSessionKey.peer_identity_value`) |
| `channel` | string | yes | `e2e` \| `e2e_public` |
| `session_epoch` | integer | yes | Required for both direct tiers |
| `min_sender_seq` | integer | no | Inclusive lower bound — mapped to relay `min_index_key` in v1 |
| `max_sender_seq` | integer | no | Inclusive upper bound — mapped to relay `max_index_key` in v1 |
| `limit` | integer | no | Default **50**, max **100** (D029) |
| `order` | string | no | `asc` (default) \| `desc` |
| `auth_version` | integer | peer-direct | **2** (`PeerRequestAuth` v2, release-compatibility SIGNED_FORMATS § 2.7), read first: missing or lower is refused, higher is "update needed" |
| `requester_account_id` | string | peer-direct | The requesting **account** — the responder serves this account's thread only |
| `requester_peer_id` | string | peer-direct | The requester's device PeerId — must be the Amp link's authenticated remote peer |
| `timestamp_ms` | integer | peer-direct | Signing time; refused beyond ±5 min of the responder's clock |
| `signature` | string | peer-direct | The typed signature (id `1`, ML-DSA-65) by the requester's account key over `PeerRequestAuth::SignBytes` (below), base64 |
| `ext_b64` | string | no | The signed extension area's entries (absent when empty; none defined at release 1) |

**`PeerRequestAuth` v2** signed bytes, the same for history, blob and account-card requests:

```
"pp-browser:peer-request" 00 ‖ u8 2 ‖ LenUtf8 kind ("history" | "blob" | "account-card")
‖ LenUtf8 requester_account_id ‖ LenUtf8 requester_peer_id ‖ i64 timestamp_ms ‖ (the kind's fields) ‖ ext area
```

The kind's fields: **history** — `requester_identity_kind`, `requester_identity_value`, `peer_identity_kind`, `peer_identity_value`, `channel` (its string), LenUtf8 each; `session_epoch` u32; `min_sender_seq` u64 (0 when absent), `max_sender_seq` u64 (2⁶⁴−1 when absent), `limit` u64; `order` LenUtf8. **blob** — `op` u8 (0 fetch, 1 push, 2 fetch_public); the four identity fields, `thread_id`, `content_hash_hex`, `channel`, LenUtf8 each; `thread_id` is sent empty (a thread id is local to each device, D056, and the responder finds its chat from who signed, never from it) and leaves the bytes at the next auth version (the pp-specs vectors are unchanged: only the value sent is). **account-card** — `account_id` LenUtf8 (the card asked for). History and blob requests carry `auth_version`, `ext_b64` and `signature` at the top level beside the other auth fields; an account-card request in its `auth` object (with `requester_keys`, the requester's key card). Vectors: pp-specs `vectors/peer_request_vectors.json`.

**Peer-direct requests are authenticated** (history and `/pp/blob/1.0.0` alike): the Amp link proves a device, not an account, so the body's `requester_identity_*` is never trusted on its own. The responder verifies the signature with the account's known signing key, requires `requester_peer_id` to be the link's peer and the time to be recent, then serves only that account's direct thread. A blob fetch serves only attachments this device sent in that thread. The receiver's order comes first ([SIGNED_EXTENSIONS](SIGNED_EXTENSIONS.md#the-receivers-order)): a request this app cannot read — a higher `auth_version`, an unknown algorithm id, or (once verified) an unknown critical extension — is answered **`{"ok":false,"code":"update_needed"}`** (history, blob and account card alike), never a silent close. Every other refusal answers the same (blob: `{"ok":false,"error":"Not available"}`; account card: `{"error":"not_available"}`; history: no answer). The relay's HTTP history path is authenticated by the relay and does not use these fields.

### Stream history (HTTP relay)

Relay is **chat-agnostic**. History is scoped by opaque `stream_id` + `index_key` (not `channel` / `session_epoch` on the wire).

```
GET /api/relay/v1/streams/messages?requester_account_id=account%3Abob…&sender_account_id=account%3Aalice…&stream_id=v2%3Ae2e%3Aaccount%3Aalice…%3Aaccount%3Abob…%3Afrom%3A12D3Koo…&min_index_key=10&max_index_key=42&limit=50&order=asc
```

| Query param | Type | Required | Notes |
|-------------|------|----------|-------|
| `requester_account_id` | string | yes | Inbox owner's Account ID (must differ from `sender_account_id`); signs the request (relay API sign version 4) |
| `sender_account_id` | string | yes | Stream sender whose messages are fetched |
| `stream_id` | string | yes | Opaque stream id (the `RelayEnvelope.stream_id` form above) |
| `min_index_key` | integer | no | Inclusive lower bound |
| `max_index_key` | integer | no | Inclusive upper bound |
| `limit` | integer | no | Default **50**, max **100** |
| `order` | string | no | `asc` (default) \| `desc` |

**MCP:** `relay_fetch_stream_history` with the same field names as the query params.

---

## `ChatHistoryResponse`

Client-facing response (libp2p and mapped relay). **HTTP relay** returns a stream-shaped JSON body; pp-browser merges chat fields from the request when absent.

Stream-shaped relay response:

```json
{
  "stream_id": "v2:e2e:account:alice…:account:bob…:from:12D3Koo…",
  "sender_account_id": "account:alice…",
  "messages": [],
  "has_more": false,
  "cursor": {
    "next_min_index_key": null,
    "next_max_index_key": null
  }
}
```

Chat-shaped response (libp2p / documentation):

```json
{
  "peer_identity_kind": "account",
  "peer_identity_value": "account:peer…",
  "channel": "e2e",
  "session_epoch": 1,
  "messages": [],
  "has_more": false,
  "cursor": {
    "next_min_sender_seq": null,
    "next_max_sender_seq": null
  }
}
```

| Field | Type | Required | Notes |
|-------|------|----------|-------|
| `peer_identity_kind` | string | yes | Stream owner identity kind |
| `peer_identity_value` | string | yes | Stream owner identity value |
| `channel` | string | yes | |
| `session_epoch` | integer | yes | Both direct tiers |
| `messages` | `RelayInboundRecord[]` | yes | Opaque blobs; client unwraps to `RelayEnvelope` |
| `has_more` | boolean | yes | |
| `cursor` | object | yes | Pagination hints for caller |

**Implementation:** one C++ struct pair (`ChatHistoryRequest`, `ChatHistoryResponse`) shared by `IRelayClient` and mesh host glue — do not fork field names per transport (D072).

---

## `PeerAnnounceTip` (`/pp/rpc/peer-announce/1.0.0`, `schema_version: 2`)

A program's signed tip under a PeerId-owned topic (peer-scoped broadcast, Spine B). JSON object; codec `capabilities/broadcast/src/lib/broadcast/PeerAnnounceCodec.cpp`. A signed object of [SIGNED_EXTENSIONS](SIGNED_EXTENSIONS.md) since the signed-format cutover ([SIGNED_FORMATS § 2.9](../../projects/release-compatibility/SIGNED_FORMATS.md#29-broadcast-join-ticket-v2-and-peer-announce-tip-v2)).

| Field | Type | Notes |
|-------|------|-------|
| `schema_version` | int | `2`, read first: higher is *update needed* (`AppError::NewerFormat`), lower or missing *made by an older app* |
| `peer_id`, `topic_id`, `program_id` | string | required |
| `state` | string | `scheduled` \| `live` \| `ended` |
| `seq`, `epoch` | int ≥ 0 | |
| `created_at_ms` | int | |
| `join_handle` | string | |
| `hop_peer_id` | string | the `media_relay` hop carrying the show; absent = `""` |
| `l1_hop_peer_ids` | string[] | B007; absent = `[]`; signed as listed |
| `video_levels` | int[] | the video levels the program publishes ([MEDIA_CHANNELS](MEDIA_CHANNELS.md)), each `1`–`15`: any other value is malformed (B009) |
| `kind` | string | `program` (or absent) \| `live_chat`; signed as received |
| `viewer_peer_id`, `viewer_msg_id` | string | overlay attribution; absent = `""` |
| `body`, `content_id_hex` | string | |
| `ext_b64` | string | the [extension area](SIGNED_EXTENSIONS.md#the-extension-area)'s entries; absent when empty (always, at release 1) |
| `signature_b64` | string | the publisher device's typed signature (ML-DSA-65: id `1`, then 3309 bytes) |

**Signed bytes** ([SIGNED_EXTENSIONS § Signed bytes](SIGNED_EXTENSIONS.md#signed-bytes)), every field **always**, empty when absent, so a new field never changes what an older verifier rebuilds (new fields go into the extension area):

```
"pp-browser:peer-announce-tip" 00 ‖ u8 2 ‖ LenUtf8 peer_id ‖ LenUtf8 topic_id ‖ LenUtf8 program_id
‖ LenUtf8 state ‖ u64 seq ‖ u64 epoch ‖ i64 created_at_ms ‖ LenUtf8 join_handle ‖ LenUtf8 hop_peer_id
‖ u64 n ‖ n × LenUtf8 l1_hop_peer_id ‖ u64 n ‖ n × u8 video_level ‖ LenUtf8 kind ‖ LenUtf8 viewer_peer_id
‖ LenUtf8 viewer_msg_id ‖ LenUtf8 body ‖ LenUtf8 content_id_hex ‖ ext area
```

The receiver checks in [the receiver's order](SIGNED_EXTENSIONS.md#the-receivers-order) (`ReceivePeerAnnounceTip`, `ReceivePeerAnnounceTipJson`): version, fields, the signature's algorithm id, the signature under the publisher's key (its PeerId's), then the extension area. Frozen vectors: pp-specs `vectors/peer_announce_tip_vectors.json`.

## `BroadcastJoinTicket` (`/pp/rpc/broadcast/1.0.0`, `schema_version: 2`)

The publisher's grant of a show's media key to one viewer (Spine F, B003): the `ticket` of a ticket answer, and the `ticket_json` a viewer presents to a hop. JSON object; codec `capabilities/broadcast/src/lib/broadcast/BroadcastJoinTicket.cpp`. A signed object of [SIGNED_EXTENSIONS](SIGNED_EXTENSIONS.md) since the signed-format cutover ([SIGNED_FORMATS § 2.9](../../projects/release-compatibility/SIGNED_FORMATS.md#29-broadcast-join-ticket-v2-and-peer-announce-tip-v2)).

| Field | Type | Notes |
|-------|------|-------|
| `schema_version` | int | `2`, compared before anything is read or verified: higher is *update needed*, lower or missing *made by an older app* |
| `publisher_peer_id`, `join_handle`, `viewer_peer_id` | string | required; the viewer the ticket is bound to |
| `program_id`, `media_key_id` | string | |
| `media_epoch` | int | `1` … `2^32 − 1` |
| `wrapped_key_b64` | string | the media key wrapped for the viewer (`MediaKeyWrap`, label `broadcast_media_key`): a typed AEAD blob (xchacha20-poly1305: id `1`, nonce, ciphertext, tag) |
| `key_material_b64` | string | the open path: the raw 32-byte key. One of the two is required |
| `hop_peer_id` | string | a hop hint; absent = `""` |
| `expires_at_ms` | int | `0` = none |
| `ext_b64` | string | the extension area's entries; absent when empty |
| `signature_b64` | string | the publisher device's typed signature |

**Signed bytes:**

```
"pp-browser:broadcast-join-ticket" 00 ‖ u8 2 ‖ LenUtf8 publisher_peer_id ‖ LenUtf8 program_id
‖ LenUtf8 join_handle ‖ LenUtf8 viewer_peer_id ‖ u64 media_epoch ‖ LenUtf8 media_key_id
‖ LenBytes wrapped_key (the typed AEAD blob, empty if none) ‖ LenBytes key_material (empty if none)
‖ LenUtf8 hop_peer_id ("" if none) ‖ i64 expires_at_ms ‖ ext area
```

The receiver (`ReceiveBroadcastJoinTicket`, `ReceiveBroadcastJoinTicketJson`; `VerifyBroadcastJoinTicket` adds expiry and the viewer): version, fields, the signature's and the wrapped key's algorithm ids, the signature under the publisher's key, the extension area. Frozen vectors: pp-specs `vectors/broadcast_join_ticket_vectors.json`.

## `media_relay` control (`/pp-mesh/datagram-relay/1.0.0`)

JSON frames on the relay channel, every one with `"v": 1` and `"op"`; replies carry `"ok"` (and `"error"` when false). Codecs: pp-cpp-mesh `l4/media_relay/` (client `MediaRelayClientCoordinator`, server `MediaRelayServer`).

| `op` | Direction | Fields |
|------|-----------|--------|
| `quote` | client → relay | `call_id`, `participants`, `want_up_bps`, `want_down_bps`, `video_levels` (int[]: levels the publisher can produce), `video_parallel` (int: how many at once) |
| `quote` reply | relay → client | `quote_id`, `A_up`, `A_down`, `B_up`, `B_down`, `mode`, `rate`, `ceiling_bytes`, `ceiling_amount`, `video_levels` (the levels the relay will carry for this participant, B009) |
| `accept` | client → relay / reply | `quote_id` / `session_token`, `quote_id` |
| `attach` | client → relay | `session_token`, `call_id`, `auth` |
| `subscribe`, `unsubscribe`, `detach` | client → relay | stream / channel selection |

**Data frames** (not JSON): the [media frame](#media-frames) below. They travel only on the participant's **data lane** (`/pp-mesh/media-relay-data/1.0.0`, opened by the client on the same link once attached — direct, or nested through a circuit relay; BestEffort). The attach completes once the lane is open; a hop that does not serve it fails the attach. The relay binds the lane to the participant by the link's peer and fans out on it. A loss costs one frame, never a stall, and there are no acknowledgements. Media on the control channel is dropped. `channel_id` follows [MEDIA_CHANNELS](MEDIA_CHANNELS.md); a relay that negotiated levels with a participant drops, at ingest, any of its frames on a channel other than audio and the carried video levels.

**Call-media** (`/pp/realtime/1.0.0`, a 1:1 call) sends the same media frame, one per L3 message (no length prefix).

### Media frames

One frame for every path a call's or broadcast's media takes: through a hop's fan-out, straight to the 1:1 peer, and from a broadcaster to its viewers (pp-cpp-mesh `mesh/l4/shared/MediaFrame.h`, [A029](https://github.com/people-post/pp-cpp-amp/blob/main/docs/DECISIONS.md#a029--a-smaller-packet-one-sealed-header-derived-nonces-no-second-tag) H2; frame v4 since pp-cpp-mesh v8.0.0, [V066](../../projects/p2p-av-calls/DECISIONS.md)). Big endian:

| Bytes | Field |
|-------|-------|
| 1 | version `4` (high nibble), `channel_type` << 2 (`0` Forward: audio, forwarded as it came; `1` LatestLossy: video, a hop drops it stale; other values refused — [MEDIA_CHANNELS § Channel type](MEDIA_CHANNELS.md#channel-type-relay-qos)), `mark` (bit 0: a keyframe) |
| 1 | `channel` ([MEDIA_CHANNELS](MEDIA_CHANNELS.md): audio `0x00`, video `0x10 \| level`) |
| 4 | `stream_id`: the sender's (`PublisherStreamIdForIdentity`; `0` on a 1:1 call) |
| 4 | `seq`: per sender instance and channel, from 1, only increasing — order, losses and duplicates, never a clock |
| 4 | `capture_ts`: ms since the sender session started (its `instance`), of the frame's first sample (audio: the packet's first sample; video: the camera frame), wrapping at 2^32. A capture gap (a stalled or reopened microphone, an OS hold) shows as a jump, so a receiver schedules playout by it ([CALLS.md § Audio playout](../architecture/CALLS.md)) |
| 8 | `instance`: random and nonzero, drawn where the sender's counters start |
| 1 | `ext_len`: bytes of extensions that follow, 0–64 |
| ext_len | extensions, each `type` (1) · `len` (1) · `value` (`len`) |
| n + 16 | the payload sealed with the media key (XChaCha20-Poly1305), then its tag |

The header — the 22 B core, `ext_len` and the extensions — is in the clear, so a hop routes and drops stale video without the key, and it is the seal's associated data together with a context: `call-media-sfu|<call_id>` through a hop, `call-media|<call_id>` on a 1:1 call, `broadcast-media|<program_id>|<join_handle>` for a broadcast. A frame never opens under another path, call or feature, and no one can add, drop or change an extension or the capture time unseen. The 24 B nonce is derived, never sent: `channel` (1), `stream_id` (4), `instance` (8), `seq` (4), the key epoch (4), three zero bytes. A sender refuses to seal a `seq` that did not move forward on its channel under one instance and epoch (`MediaFrameSendGuard`), so a bug drops a frame instead of repeating a nonce.

**Extensions** carry optional fields added later without a new version:
- A receiver skips an extension type it does not know. The type's high bit (`0x80`) is **must understand**: a receiver that does not know such a type drops the frame. A hop routes by the core alone and forwards every frame whole, extensions it does not know included.
- `ext_len` over 64, an extension running past the block, type `0`, or bytes left over in the block: the frame is malformed and dropped, by hops too.
- Registry: no type is defined yet (`0` is invalid). A new optional field takes the next type here, with its meaning, and needs no version.

The version changes only when the core, the seal or the nonce changes meaning; a receiver refuses any other version (v3 — an 18 B header without `capture_ts` and extensions — the relay frame v1 and the end-to-end body v2 before it).

## Versioning matrix

| Artifact | Version field | Bump when |
|----------|---------------|-----------|
| SQLite `thread.db` / `profile.db` | `PRAGMA user_version` | Column/table layout change — **migrate** (D069) |
| `RelayEnvelope` | `envelope_version` (4; also the signed byte after the domain) | Outer wire shape or signing canonical set changes; additive signed data goes in `ext_b64` |
| `PeerRequestAuth` | `auth_version` (2; also the signed byte after the domain) | The signed fields of a history, blob or account-card request change |
| `ChatPayload` | `payload_version` | Body binary layout or required tail fields change (D087) |
| `PeerAnnounceTip`, `BroadcastJoinTicket` | `schema_version` (outside and inside, [SIGNED_EXTENSIONS](SIGNED_EXTENSIONS.md)) | Signed bytes change; a new field goes into the extension area instead |
| Binary wire profile | (per-format version byte) | LenUtf8 rules unchanged; bump format version on layout break |
| E2E AAD | `aad_version` | [e2e-message-crypto DESIGN](../../projects/e2e-message-crypto/DESIGN.md) |
| libp2p history | protocol id `/pp/rpc/history/1.0.0` | Request/response breaking change → new protocol id |
| App release | `PP_BROWSER_RELEASE_VERSION` | Packaging + About + User-Agent; compared to `min_client_version` |
| Client-compat | `schema_version` on `GET /v1/client-compat` | Product floor / soft update nudge ([SERVICE_ENDPOINTS](SERVICE_ENDPOINTS.md#client-compatibility-discovery)) |
| Protocol gen | `kProtocolGen` | App constant; future in-band messaging hello — not directory profile |

**Dev-only wipe (D016):** legacy JSON threads + pre-v1 wire — not the same as production `user_version` migration. See [COMPATIBILITY.md](COMPATIBILITY.md).
