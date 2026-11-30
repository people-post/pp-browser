# Decisions — multi-device account

Format: **ID**, **date**, **decision**, **rationale**, **alternatives**.

Cross-project: [chat-storage D099](../chat-storage-and-memory/DECISIONS.md#d099--account-id-amends-d096-multi-device), [e2e E025](../e2e-message-crypto/DECISIONS.md#e025--account-envelope-signing--private-psk-not-auto-synced), [at-rest A010](../_archive/at-rest-crypto/DECISIONS.md#a010--shared-dek-per-device-vault-wrap-multi-device).

---

## M001 — Account ID as person root; Peer ID per device; relay as route

**Date:** 2026-08-11  
**Decision:** Introduce a portable **Account ID** as the account/person identity. **Peer ID** is **per device** (endpoint). **`relay_user_id`** is a **per-server route binding**, not the person root. **CAIP-10** remains find/attest only (D091).  
**Rationale:** Enables multi-relay under one person; avoids libp2p Peer ID conflicts when two installs are online; matches pre-release willingness for a hard cut.  
**Alternatives:** Account = `relay:` only (rejected — provider-bound); account = Peer ID (rejected — multi-device clash); account = CAIP-10 (rejected — optional, not wire).

---

## M002 — Account ID format: PQ hash-binding of ML-DSA-65 pubkey

**Date:** 2026-08-11  
**Updated:** 2026-08-11 — aggressive PQ: Account ID no longer Ed25519-derived.  
**Decision:**

```text
account:<base64url-unpadded(BLAKE2b-256(ML-DSA-65 account public key))>
```

Directory / identity publish the full **1952-byte ML-DSA-65** public key; Account ID **must** equal the hash binding. UTF-8 exact, case-sensitive, no trim.  
**Rationale:** PQ-rooted person id without putting ~2.6k chars on every wire field; forgery still requires ML-DSA secret key.  
**Alternatives:** Full ML-DSA pubkey in id (accepted if desired later); Ed25519-derived id (rejected for account root); random UUID (not crypto-bound).

---

## M003 — Account ML-DSA-65 signs envelopes; device ML-DSA-65 is endpoint-only

**Date:** 2026-08-11  
**Superseded:** by [M021](#m021--per-device-sessions-a-master-device-keeps-the-device-list-stated-limits) from d2 — each device signs its envelopes; the account key signs the device list (the card).  
**Updated:** 2026-08-11 — aggressive PQ: account signing is **ML-DSA-65 only** (not Ed25519 hybrid).  
**Updated:** 2026-08-13 — dogfood is **one active sender** across linked devices (**M016**); `sender_instance_id` (D074) still later.  
**Updated:** 2026-08-17 — [libp2p-pq-transport P004](../_archive/libp2p-pq-transport/DECISIONS.md#p004--hard-cut--wipe-amend-m003m008e025): device endpoint key is **ML-DSA-65** (not Ed25519).  
**Decision:** **Account** key = **ML-DSA-65** (vendored `mldsa-native`) signs all relay envelopes. **Device** ML-DSA-65 keypair derives Peer ID / libp2p Noise identity only — not envelope `signature`. Installs distinguished by `sender_instance_id` when multi-writer ships (D074).  
**Rationale:** Maximize PQ for person-level auth and mesh endpoint identity.  
**Alternatives:** Ed25519+ML-DSA hybrid (S1 classic); device signs + account attests (S2); classical Ed25519 Peer ID (rejected — P004).

---

## M004 — Shared DEK; per-device vault wrap

**Date:** 2026-08-11  
**Superseded:** by [M027](#m027--a-device-links-by-a-sealed-qr-handshake-the-seed-rides-sealed-each-device-its-own-dek) (2026-11-24) — each device makes its own DEK; nothing sealed under a DEK crosses devices.  
**Decision:** Linked devices share one **DEK**. Each install has its own **`vault.bin`** (PIN-derived wrap; PIN may differ). Link seals DEK to the new device; new device wraps into its vault.  
**Rationale:** Minimizes shared on-disk vault material while keeping one secrets realm; matches at-rest A001 layering (PIN wraps DEK).  
**Alternatives:** Different DEK per device (heavier re-seal); clone identical `vault.bin` (same PIN everywhere).

---

## M005 — Private PSKs not auto-synced; public(/group) may sync

**Date:** 2026-08-11  
**Updated:** 2026-08-13 — public auto-key uses **account KEM** (copied on link — **M015**); private PSK rule unchanged.  
**Updated:** 2026-08-15 — only `key_scope=account` public PSKs sync on link (**M020**).  
**Decision:** **Private (`e2e`) `master_psk` / retired ledger are not auto-synced** to linked devices. Public (`e2e_public`) and group pair keys **may** sync with account/DEK when `key_scope=account` ([M020](#m020--device-scoped-public-psks-stay-off-the-link-bundle)). Directory encapsulate-to is the **account** ML-KEM-768, not a per-device key (**M015**). Body encryption remains PSK AEAD on all tiers — “device-bound private” means **which devices hold the PSK**, not a different cipher.  
**Rationale:** Preserves private-tier assurance under account signing (S1); stolen/linked laptop does not silently receive every private chat key.  
**Alternatives:** Sync all PSKs with DEK; device-signed private envelopes only (S3).

---

## M006 — Brief register binding: one relay id per Account ID per server

**Date:** 2026-08-11  
**Amended by** [profile-model PM014](../profile-model/DECISIONS.md#pm014--providers-run-services-an-account-registers-once-per-provider) (2026-11-29): the binding is per **provider** (one registration shared by its services), not per server; still account-level, covering the devices through the card.  
**Decision:** Registration proves the **account** key. Each Brief-compatible server maintains **at most one** active `relay_user_id` per Account ID. Other servers may bind the same Account ID to different route ids later.  
**Rationale:** Portable account with provider-local mailboxes; devices attach under the binding rather than re-registering as new people.  
**Alternatives:** Keep register tied to device/Peer ID key only; multiple relay ids per account on one server.

---

## M007 — Pre-release hard cut: communicating identity → Account ID

**Date:** 2026-08-11  
**Decision:** Target wire and `ChatTargetKey` use **Account ID** as communicating identity (destructive OK pre-release). `relay:` remains route/binding. Implementation timing in [PHASES.md](PHASES.md) m1–m2.  
**Rationale:** Avoid shipping `relay:`-as-person then migrating again.  
**Alternatives:** Soft cut (Account ID for link/DEK only; wire stays `relay:`) — faster but weak multi-relay threads.

---

## M008 — PQ libraries and KEM: mlkem-native + mldsa-native; ML-KEM-768 only

**Date:** 2026-08-11  
**Updated:** 2026-08-17 — libp2p Noise/PeerId also use mlkem-native / mldsa-native ([libp2p-pq-transport](../_archive/libp2p-pq-transport/)).  
**Decision:** Vendor **mlkem-native v2.0.0** (ML-KEM-768, C backend) and **mldsa-native v2.0.0** (ML-DSA-65, C backend) under `third_party/`. Public auto-key uses **ML-KEM-768 only** (no X25519 hybrid). App wrappers: `HybridKem` (ML-KEM-768; name retained) and `MlDsa`. Symmetric stack remains libsodium. Libp2p product path: device PeerId/Noise auth = ML-DSA-65; Noise secrecy = ML-KEM-768 (`/noise-mlkem768/1.0.0`). BoringSSL remains for HTTPS/curl and classical crypto still present in the fork for non-product paths.  
**Rationale:** High-assurance PQCP implementations; matches aggressive PQ account + mesh model; Brief updates KEM blob size to 1184 in parallel.  
**Alternatives:** liboqs umbrella; keep X25519+Kyber-draft BoringSSL experimental path; classical Noise (rejected — P002).

---

## M009 — ContactIdKind::Account; wire `peer_identity_kind=account`

**Date:** 2026-08-13  
**Implements:** [M007](#m007--pre-release-hard-cut-communicating-identity--account-id).  
**Cross-project:** [chat-storage D099](../chat-storage-and-memory/DECISIONS.md#d099--account-id-amends-d096-multi-device), [D100](../chat-storage-and-memory/DECISIONS.md#d100--release-scope-b-pq-account-id).  
**Decision:**

1. Add **`ContactIdKind::Account`** with wire/string kind **`account`**.
2. Value is the full Account ID string (`account:<base64url-unpadded(BLAKE2b-256(ML-DSA-65 pk))>` — M002). UTF-8 exact, case-sensitive, no trim.
3. On contacts, **Account** is the **primary** person id. **`relay_user`** and **`peer_id`** remain secondary (route / endpoint).
4. Do **not** overload `Custom` or store `account:…` under `relay_user`.

**Rationale:** Matches D079 kind/value model; one communicating identity for multi-device and multi-relay without a second migration.  
**Alternatives:** Soft dual wire (`relay:` person + Account ID) — rejected (M007); Peer ID as wire person — rejected (multi-device clash).

---

## M010 — Envelope/AAD = Account ID; relay API auth stays `relay:`

**Date:** 2026-08-13  
**Decision:**

| Surface | Identity |
|---------|----------|
| Envelope `sender_contact_id`, `ChatTargetKey`, E2E AAD | **Account ID** (`peer_identity_kind=account`) |
| Peer signing-key cache / resolver key | **Account ID** |
| Relay inbox / API auth (`requester`, send parties as route handles, device register) | **`relay:`** (M006 binding) |
| Optional `sender_relay_id` (if present) | Route metadata only — not communicating identity |

Ingest verifies ML-DSA against the Account ID’s published pubkey (directory/cache); Account ID **must** equal hash(pk) (M002).

**Rationale:** Person vs route split (M001); keeps Brief delivery queue keyed by existing relay binding while threads/PSK state key on portable Account ID.  
**Alternatives:** Switch inbox auth to Account ID (heavier API churn, no multi-relay gain yet); keep `relay:` on envelopes (rejects M007).

---

## M011 — Brief directory Account-first; by-account lookup; search `q=` matches Account ID

**Date:** 2026-08-13  
**Updated:** 2026-08-13 — **M017** replaces the single-`peer_id` allowance (m3).  
**Ship order:** Brief (www) API **before or in the same window as** client m2 — not a post-m2 polish.  
**Decision:**

1. **Search** `GET /v1/search?q=`: hits include top-level **`account_id`**; `ids[]` lists **`account` as primary**, then `relay_user` / `peer_id` as secondary. Query matches **nickname**, **`relay:`** id, and **Account ID** (including prefix match on the `account:…` value).
2. **New** `GET /v1/users/by-account/:account_id` — person lookup returning signing/KEM keys, `relay_user_id`, `signature_alg`, nickname, **`endpoints[]`** ([M017](#m017--directory-endpoints-per-device-no-last-write-wins)).
3. Keep `GET /v1/users/:relay_user_id` as **route** lookup; response **must** include `account_id`.
4. Register finish may echo `account_id`. **Amended by [M017](#m017--directory-endpoints-per-device-no-last-write-wins):** upsert `endpoints[]` by this device’s `peer_id`; directory responses do not emit top-level `peer_id` / `multiaddrs`.

**Rationale:** Client m2 can resolve signing keys and add-contact by Account ID without a temporary “relay lookup then read account_id” shim.  
**Alternatives:** Defer by-account until after wire cut (rejected — forces dual-path client); drop route lookup by `relay:` (rejected — inbox still uses relay ids).

---

## M012 — Link-device ritual (deferred until m4)

**Date:** 2026-08-13  
**Superseded:** §2 by [M021](#m021--per-device-sessions-a-master-device-keeps-the-device-list-stated-limits) — no public sessions in the bundle from d2; no account signing key from d4 (the master signs the new device in).  
**Superseded:** §1 and §3's paste ritual by [M027](#m027--a-device-links-by-a-sealed-qr-handshake-the-seed-rides-sealed-each-device-its-own-dek) (2026-11-24) — a sealed QR handshake: the new device's one-time key, the main device's sealed reply; no DEK.  
**Superseded:** the m4c part of §2 (contacts + thread index in the paste, M018) by [M023](#m023--account-state-a-recovery-phrase-is-the-root-an-encrypted-account-locker-any-provider-can-hold) — a linked device reads account state from the locker.  
**Updated:** 2026-08-13 — first-run identity fork; Security is export-only.  
**Updated:** 2026-08-13 — paste snapshot of contacts + public thread index (**M018**); unlink spec (**M019**).  
**Status:** **Accepted** (m4b paste path; QR later).  
**Decision:**

1. Transport this pass: **paste payload** (QR primary still later; short code fallback later).
2. Seal to new device: Account ID + account ML-DSA secret + **account ML-KEM-768** + DEK + public(/group) PSKs only — **never** private `e2e` PSKs (M005 / M015). Keep per-device ML-DSA-65 / Peer ID. **m4c ([M018](#m018--link-paste-includes-contacts--public-thread-index)):** also contacts + public thread *index* (not transcripts).
3. Old device: unlocked + explicit confirm; **Copy link payload…** on Me → Security (registered). New device: first secrets use shows **I'm new on this device** vs **I already have an account**. Link path: PIN for *this* device, then paste into an **empty vault** (`CreateWithDek`). Do not mint a Brief person on the new install first. If the profile is already a person, **Reset this profile** then the same fork — no in-place Security join, no account switcher.
4. **Per-device inbox cursor** from day one (shared watermark would starve siblings).
5. Unlink/revoke: **[M019](#m019--unlink-local-forget-kem-rotation-is-revoke)** — spec now; local-forget after m3; KEM rotation later. Do not claim a stolen device loses public/group keys until rotation ships.

**Rationale:** Joining an existing account must not create a throwaway person or graft onto a vault that already wraps a different DEK. Export stays on the used device; import belongs with first secrets use.  
**Alternatives:** In-place Me → Security import (rejected this pass); shared inbox watermark (rejected); auto-sync all PSKs (rejected — M005).

---

## M013 — Soft inbox ack (shared mailbox; no sibling starve)

**Date:** 2026-08-13  
**Status:** Accepted (m4a). **Amended 2026-11-05** (the relay store filled: ~17k records of ~30 KB in 512 MB): a record may carry its own shorter expiry (`ttl_s`); the control lane's records leave after an hour instead of 90 days, carry the account card only when the peer may lack it, and the mailbox cap counts only records without their own expiry. Current rule: [SERVICE_ENDPOINTS](../../docs/contracts/SERVICE_ENDPOINTS.md), [P2P_MESSAGING § The control lane](../../docs/architecture/P2P_MESSAGING.md#the-control-lane).  
**Implements:** [M012](#m012--link-device-ritual-deferred-until-m4) §4 (per-device progress) without server `device_id` on poll yet.  

**Decision:**

1. One Account → one `relay_user_id` mailbox (M006). Each device keeps its own local poll cursor (`relay_inbox_cursor.json` per profile).
2. **`POST /v1/inbox/ack` is soft:** validate cursor; return `{deleted:0}`; **do not** `deleteMany` through the watermark.
3. Mailbox GC: **90-day TTL** on `relay_messages.created_at` (startup rewrites the TTL index only if `expireAfterSeconds` differs), **soft per-recipient FIFO cap** (trim toward **1000** when over **~1200**; sampled on send), plus account-wide **`/inbox/clear`** (manual recovery). Document that `clear` affects all siblings.
4. Clients may keep calling ack after ingest (no API break); `deleted` may be 0.

**Follow-up (not m4a):** optional server table of `(relay_user_id, device_id, cursor)` and GC when **min** watermark across registered push devices advances.

**Rationale:** Destructive ack was the only starve point; local cursors were already per-device. Soft-ack unblocks link-device without fan-out copies or signed `device_id` churn.  
**Alternatives:** Fan-out N rows per device (rejected — cost); require `device_id` on poll day one (deferred); stop calling ack on client only (rejected — leaves misleading “delete” semantics on older messengers).

---

## M014 — Private Secure: one session per pair; transferable lock; not device-keyed

**Date:** 2026-08-13  
**Status:** Accepted (policy for m4b+).  
**Updated:** 2026-08-13 — dogfood one active sender (**M016**); transfer UX still later.  
**Amends:** [M005](#m005--private-psks-not-auto-synced-publicgroup-may-sync) (UX/isolation, not the no-auto-sync rule).

**Decision:**

1. Private (`e2e`) stays **one `ChatTargetKey` per pair**: Account ID + channel `e2e`. Do **not** put Peer ID / device id on `ChatTargetKey` or the wire.
2. Link-device does **not** copy private PSKs (M005). “Add this device” / transfer = existing PSK bundle plus seq/epoch (same fingerprint; peer does not re-verify).
3. A linked install must **not** start a second independent Secure PSK with someone who already has a private session on another of the user’s devices (forks seq/AAD and can latch compromised).
4. Two devices **both sending** on the same Secure lock is **D074** (`sender_instance_id`), not a new thread id. Dogfood until then: **one active sender** (**M016**).
5. Optional later: `secure_session_id` on `route` only if the product wants two concurrent Secure drawers with the same person.

**Rationale:** Person stays Account ID; the lock is portable secrets + seq, not a radio identity.  
**Alternatives:** Device-keyed private threads (rejected — transfer breaks identity); auto-sync all private PSKs (rejected — M005).

---

## M015 — Account KEM for public/group auto-key; private e2e stays device-local

**Date:** 2026-08-13  
**Superseded:** §2–3 by [M021](#m021--per-device-sessions-a-master-device-keeps-the-device-list-stated-limits) from d2 — sessions are per device pair, opened to the device KEM; the account KEM only opens a first contact (account copy).  
**Superseded:** §6 (sibling chat-index refresh) by [M023](#m023--account-state-a-recovery-phrase-is-the-root-an-encrypted-account-locker-any-provider-can-hold) §7 — the change log; sessions are not synced at all (M021).  
**Updated:** 2026-08-13 — unlink vs KEM rotation (**M019**); paste contacts/index is not live sibling sync (**M018**).  
**Updated:** 2026-08-15 — device-scoped public PSKs stay off the link bundle (**M020**).  
**Amends:** [M012](#m012--link-device-ritual-deferred-until-m4) (bundle includes account KEM); [E024](../e2e-message-crypto/DECISIONS.md#e024--auto-key-trust-anchor-for-e2e_public-o007) (encapsulate-to is the person).  
**Decision:**

1. Directory `kem_public_key_b64` is the **account** ML-KEM-768 public key (same person on every linked device). Register / `GET /v1/users` publish that key. Link-device copies `account_kem_pk_b64` / `account_kem_sk_b64` with account ML-DSA.
2. Public (`e2e_public`) auto-key and later **group pairwise** encapsulate **once** to that account KEM so every linked install can open `key_init` from the shared mailbox.
3. Each public conversation still has **one `master_psk` per `ChatTargetKey`** (not one global account PSK). Linked devices **share** that conversation key when `key_scope=account` (link snapshot today; sibling refresh later). Public **does not auto-`rotate_psk`** on account scope; explicit device-lock and D2D auto-rekey are **[E027](../e2e-message-crypto/DECISIONS.md#e027--public-11-device-lock-rekey-auto-rotate_psk-only-when-both-sides-are-device-bound)** / **[M020](#m020--device-scoped-public-psks-stay-off-the-link-bundle)**.
4. **Private (`e2e`)** stays device-local: no private PSK in the link bundle (M005 / M014); no account-KEM handshake for Secure.
5. Device Ed25519 / Peer ID stay per install (dial). Unlink does not revoke account KEM; rotating account KEM is the revoke story (**M019**).
6. **Deferred:** sibling public-PSK + chat-index *refresh* when both devices are reachable; optional relay pin of inbound `key_init`. Do not promise “connect to your other device” until that sync exists. Link payload remains one-shot empty-vault import — not an incremental refresh. **m4c** may snapshot contacts + public thread index in that one-shot (**M018**); that is not live sync.

**Rationale:** Messages to the person should be readable on every linked device for public/group; private Secure keeps a stolen laptop from learning those PSKs.  
**Alternatives:** Per-device KEM + N `key_init`s (rejected — senders must know every laptop; late-linked devices still miss old handshakes); cloud message sync (rejected — D100).

---

## M016 — Dogfood: one active sender on linked devices

**Date:** 2026-08-13  
**Superseded:** by [M021](#m021--per-device-sessions-a-master-device-keeps-the-device-list-stated-limits) from d2 — numbering is per device pair, so every device may send.  
**Status:** Accepted (dogfood until D074).  
**Amends:** [D015](../chat-storage-and-memory/DECISIONS.md#d015--single-active-sender-per-identity-v1) (two *devices* are allowed; two *senders* are not); [M014](#m014--private-secure-one-session-per-pair-transferable-lock-not-device-keyed) §4.

**Decision:**

1. Linked installs of the same Account ID are **in scope** for dogfood. **Only one should send** at a time (any channel). Receive, inbox poll, and push on every linked device are fine.
2. Conflicting `sender_seq` stays a **soft integrity failure** (D011 / D038) — pause + choice sheet, not silent merge.
3. **D074** (`sender_instance_id` + `envelope_version`) remains the dual-writer protocol. Do not ship it in m3 / m4c.
4. Me → Security help next to **Copy link payload…** must say that linked devices share the account and that send should stay on one device for now.

**Rationale:** Paste-link already creates a second Peer ID; seq collision is the remaining hazard. Documenting one sender unblocks dogfood without a wire bump.  
**Alternatives:** Ship D074 before encouraging two devices (rejected — heavier than this slice); ban send on the newly linked install (rejected — odd product); treat two senders as supported (rejected — D015 still true).

---

## M017 — Directory `endpoints[]` per device; no last-write-wins

**Date:** 2026-08-13  
**Updated:** 2026-08-13 — hard cut: directory responses are `endpoints[]` only (no top-level `peer_id`).  
**Status:** Accepted (m3).  
**Amends:** [M011](#m011--brief-directory-account-first-by-account-lookup-search-q-matches-account-id) §4.  
**Ship order:** Brief (www) **before or with** the client — same rule as M011.

**Decision:**

1. Each Account ID on a Brief server has **`endpoints[]`**: `{ peer_id, multiaddrs[], updated_at }` (libp2p Peer ID per install). Push `device_id` stays a separate table (M013 / push-notifications).
2. **`POST /v1/register/finish`** (and renew) **upserts** this device’s row by `peer_id`. It must **not** delete or overwrite sibling rows. Omitting `peer_id` leaves `endpoints[]` unchanged.
3. **`GET /v1/users/by-account/:account_id`**, **`GET /v1/users/:relay_user_id`**, and search hits **return `endpoints[]`**. Do **not** emit top-level `peer_id` / `multiaddrs` (pre-release hard cut). `ids[]` still lists each endpoint Peer ID as secondary.
4. Client dial: LAN / already-open session if present; else newest `updated_at`; else first endpoint. Call multi-ring across endpoints is later.
5. Promote the shipped shape into [SERVICE_ENDPOINTS.md](../../docs/contracts/SERVICE_ENDPOINTS.md) in the same window as m3.

**Rationale:** A second linked device today last-write-wins the directory `peer_id`, so dial and calls hit the wrong install. Inbox still works because `relay:` is shared; mesh identity must list every Peer ID.  
**Alternatives:** Stop publishing Peer ID from the secondary until this ships (stopgap only); last-write-wins forever (rejected — second device is not dialable); require `device_id` on directory rows (rejected — mix push ids with libp2p).

---

## M018 — Link paste includes contacts + public thread index

**Date:** 2026-08-13  
**Superseded:** by [M023](#m023--account-state-a-recovery-phrase-is-the-root-an-encrypted-account-locker-any-provider-can-hold) — never built; a linked device reads account state from the locker and the change log. Do not implement m4c.  
**Status:** Accepted (m4c), then superseded before it shipped.  
**Amends:** [M012](#m012--link-device-ritual-deferred-until-m4) §2. Does **not** amend [M015](#m015--account-kem-for-publicgroup-auto-key-private-e2e-stays-device-local) live sibling refresh (still later).

**Decision:**

1. Extend `pp-browser-link-device-v1` with:
   - **`contacts[]`** — address-book entries (`ContactToJson` shape: local display name / trust + remote ids / multiaddrs). Merge on import by primary Account ID.
   - **`public_threads[]`** — catalog rows only: `peer_identity_kind` / `peer_identity_value` / `channel=e2e_public` / `title`. Import calls `FindOrCreateDirectThread`. **No messages.**
2. Still **never**: private `e2e` PSKs, private thread rows, transcripts, AI threads, group rows until group keys ship.
3. Payload stays one-shot empty-vault import (M012 / M015). Raise `kMaxLinkDeviceBundleBytes` if needed; if still over cap, drop `public_threads[]` before `contacts[]`.
4. New-device paste UI shows the **Account ID** (truncation OK) for a visual check before import (DESIGN ceremony).

**Rationale:** Keys-only import leaves the new device blank even though public PSKs arrived. Contacts + public index make chats openable; history still comes from the shared mailbox and later fetch — not a second paste and not cloud CRDT (D100).  
**Alternatives:** Keys only until live sibling sync (rejected — unusable dogfood); put transcripts in the paste (rejected — size, TTL, D100); include private thread shells (rejected — invites opening Secure without a PSK).

---

## M019 — Unlink: local forget; KEM rotation is revoke

**Date:** 2026-08-13  
**Superseded:** §3 by [M021](#m021--per-device-sessions-a-master-device-keeps-the-device-list-stated-limits) from d4 — revoke is the master signing a device list without the device.  
**Status:** Accepted (spec now; **ship after m3**).  
**Amends:** [M012](#m012--link-device-ritual-deferred-until-m4) §5; [M015](#m015--account-kem-for-publicgroup-auto-key-private-e2e-stays-device-local) §5.

**Decision:**

1. **Unlink does not drop account KEM** (M015). Settings copy must not say a stolen device loses public/group keys until phase 2.
2. **Phase 1 (after m3):** this install forgets the account (reset profile / drop identity) and **unregisters push** for its `device_id`. Brief `endpoints[]` should drop that `peer_id` when the client can sign a remove; remaining devices keep the Account ID + KEM + mailbox. Device list on Me → Security can appear once M017 exists.
3. **Phase 2 (recovery, later):** **rotate account KEM**, remaining devices receive the new secret (re-link or sibling refresh), stolen device cannot open new public/group `key_init`. That is revoke for public/group. Private `e2e` PSKs were never on the stolen laptop via link (M005) unless that install created them.
4. Account **ML-DSA / Account ID** rotation is a different product (new person) — still open. Remote wipe / cloud vault stay **D100** deferred.

**Rationale:** A “Unlink…” control that only deletes local files would over-promise. Naming KEM rotation as revoke keeps M015 honest and unblocks a truthful phase-1 control after directory endpoints exist.  
**Alternatives:** Local-forget only with no rotation story (rejected — stolen laptop keeps account KEM); remote wipe as unlink (rejected — D100); rotate Account ID on unlink (rejected — breaks every contact’s person key).

---

## M020 — Device-scoped public PSKs stay off the link bundle

**Date:** 2026-08-15  
**Superseded:** by [M021](#m021--per-device-sessions-a-master-device-keeps-the-device-list-stated-limits) from d2 — the link bundle carries no sessions at all.  
**Status:** Accepted.  
**Amends:** [M015](#m015--account-kem-for-publicgroup-auto-key-private-e2e-stays-device-local) §3; [M005](#m005--private-psks-not-auto-synced-publicgroup-may-sync); [M012](#m012--link-device-ritual-deferred-until-m4) `public_psks[]`.  
**Cross-project:** [E027](../e2e-message-crypto/DECISIONS.md#e027--public-11-device-lock-rekey-auto-rotate_psk-only-when-both-sides-are-device-bound), [D101](../chat-storage-and-memory/DECISIONS.md#d101--public-key_scope-psk_rotate-ingest-and-rotation-policy).

**Decision:**

1. Directory / first-message public auto-key remains the **account** ML-KEM-768 (M015). Group pairwise encapsulate-to stays account KEM. Private `e2e` unchanged.
2. After **E027** device-lock, that conversation’s `master_psk` (and conversation KEM secret) MUST **not** appear in `public_psks[]` on `pp-browser-link-device-v1`. `LinkDeviceCoordinator::CollectPublicPsks` copies only rows with `key_scope=account`.
3. A newly linked install that still holds account KEM can open **account-scope** `key_init`s from the mailbox. It cannot open `wrap_kind=thread_kem` blobs, and it must not receive device-scoped PSKs via paste.
4. Conversation KEM secrets are install-local (DEK-wrapped on `chat_targets`), never in the link bundle.

**Rationale:** Link-device is how public chats follow the person. Once the user opts a thread onto one device, copying that PSK would undo the lock.  
**Alternatives:** Copy all public PSKs then mark locked-out on the new device (rejected — new device would briefly hold the key); include conversation KEM sk in the bundle (rejected — that is the lock).

---

## M021 — Per-device sessions; a master device keeps the device list; stated limits

**Date:** 2026-10-25  
**Status:** Accepted (Hongwei, 2026-10-25). Built in phases **d1–d6** ([PHASES.md](PHASES.md#d--per-device-sessions-m021)); until a phase ships, the decisions it supersedes still describe the code. **Amended** §8 and limit 6 by [M026](#m026--the-main-device-keeps-the-list-keeping-the-card-signed-is-every-listed-devices) (2026-11-18): the main device keeps the list; keeping the card signed is every listed device's.  
**Amended 2026-10-30 (d4 as built, Hongwei):** §8 ships as a **policy** — the master is the first device on the card; only it changes the list (link by its transfer code, revoke, hand-over); a device left off is signed out; a restore starts a fresh list. Every device still holds the account key (relay auth, group-owner and payment signatures need it), so limit 4's "from d4 it cannot add itself back" holds only for devices that follow the rule: a stolen device could. Taking the key off non-master devices is open (needs relay auth by device key + card, and the recovery seed off the link bundle). *Amended by [M027](#m027--a-device-links-by-a-sealed-qr-handshake-the-seed-rides-sealed-each-device-its-own-dek) (2026-11-24):* the seed still rides, sealed to the new device's one-time key, and the account key pairs no longer do (they derive from it). Shipped rule: [ACCOUNT_CARD § Main device](../../docs/contracts/ACCOUNT_CARD.md).  
**Amended:** §8 and limit 6 by [M023](#m023--account-state-a-recovery-phrase-is-the-root-an-encrypted-account-locker-any-provider-can-hold) — the account key's backup is the **recovery phrase** (not the local account backup, which is unsupported, at-rest A011); restoring from it still makes a new master that signs a fresh list. Account state (contacts, groups, …) comes from the M023 locker.  
**Amended:** §5 and §7 by [M024](#m024--the-control-lane-goes-per-device-a-calls-media-key-rides-the-copy) (2026-11-08) — the control lane follows §5 too (a copy per device on the peer's card), not one account copy; §9's ask is, on the lane, our card shown to the sender (not a copy ask).  
**Supersedes (as its phases ship):** [M003](#m003--account-ml-dsa-65-signs-envelopes-device-ml-dsa-65-is-endpoint-only) (devices sign envelopes, d2), [M012](#m012--link-device-ritual-deferred-until-m4) §2 and [M020](#m020--device-scoped-public-psks-stay-off-the-link-bundle) (no sessions in the link bundle, d2; no account signing key, d4), [M015](#m015--account-kem-for-publicgroup-auto-key-private-e2e-stays-device-local) §2–3 (the account KEM only opens the first contact, d2), [M016](#m016--dogfood-one-active-sender-on-linked-devices) (every device may send, d2), [M019](#m019--unlink-local-forget-kem-rotation-is-revoke) §3 (revoke = a device list without it, d4), [D074](../chat-storage-and-memory/DECISIONS.md#d074--multi-device-extension-point-sender_instance_id) and [D015](../chat-storage-and-memory/DECISIONS.md#d015--single-active-sender-per-identity-v1) (no `sender_instance_id`; the device is in the pair, d2). Leaves [M014](#m014--private-secure-one-session-per-pair-transferable-lock-not-device-keyed) (private Secure stays on one device) as it is. [E027](../e2e-message-crypto/DECISIONS.md#e027--public-11-device-lock-rekey-auto-rotate_psk-only-when-both-sides-are-device-bound) device-lock: to be re-decided on top of this (d6).

**Principle:** there is no perfect multi-device design without a server that knows everything. This one keeps every rule local and simple, and **states its limits** (below) instead of trying to close every case.

**Decision:**

1. **The device is the endpoint.** A device's id is its Peer ID (its own ML-DSA key, M001). Each device also has its **own ML-KEM key**. Both stay on the device: never in a link bundle or a backup.
2. **Device list.** The account card lists the account's devices: each entry is the Peer ID, the device signing key and the device KEM key. It is signed by the **account** key and versioned by `issued_at`; **the newest card wins** (no union of lists). Only a device holding the account key issues one — today every linked device; from d4 only the **master** (below).
3. **Sessions per device pair.** An `e2e_public` session is between one of our devices and one of the peer's: the session key, its epoch and the numbering (`sender_seq`) are the pair's. A message is one copy per recipient device, each a 1:1 message in its device pair. Receivers tell senders apart per (thread, sender device, epoch). Two devices of one account never share a count, so there is nothing to collide (M016's limit goes away) and nothing to keep in sync between siblings.
4. **Groups inherit it.** A group copy is a pair message (G010/G011); the pair is now a device pair: one copy per member device, numbered in that device pair.
5. **Fan-out.** A send goes to every device on the peer's newest card we hold. With no card for the peer yet (first contact), one **account copy** goes to the account KEM, as today; it carries our card, and the replies (per device) carry theirs. From d3 a send also goes to our own siblings (what we sent shows on our other devices).
6. **Cards travel with sessions.** Every session opener (key_init) carries the sender's card, so a receiver always learns a new sender device from its first message. A newly linked device tells its siblings its card through the shared mailbox.
7. **Envelopes.** Each names its sender device and its recipient device (empty for an account copy), both signed, and is signed by the **sender device's** key, checked against the sender's card. A device skips copies for its siblings in the shared mailbox (M013).
8. **Master device (d4).** One device per account holds the account signing key — by default the first; the user can move the role while both devices are online. The master signs new devices into the list (link becomes two-step: the new device shows its keys, the master signs it in) and takes devices out (revoke). The backup holds the account key: **restoring makes a new master**, which signs a fresh list holding only itself; the other devices re-link. An old master that sees a newer list without itself stops sending. Its other job is to be the device most likely to have everything — not a hub messages go through.
9. **Missing copies (d3).** A device that finds a message in the shared mailbox with copies for its siblings but none for itself asks the sender's device, which still holds the plaintext, to send it one (its card goes with the ask).
10. **Cap:** 5 devices per account (fan-out cost grows with devices × members).

**Limits (stated, not designed away):**

1. A newly linked device has nothing from before it joined (history recovery is later).
2. A message reaches the devices on the sender's view of the recipient's list. A device the sender did not know yet (just linked, just restored) gets it only through the ask in 9 — so it is **lost for good** when the sending device is gone or reset before the ask reaches it. Until d3 it is not asked for at all.
3. A device offline longer than the relay keeps its mailbox (90 days, M013) loses its own copies; siblings do not fill gaps (later, with history recovery).
4. Revoking is eventual: a removed or stolen device keeps receiving from peers that have not fetched the newer list, and keeps what it already has. From d4 it cannot add itself back (no account key). Until d4 every linked device holds the account key, so removing one is not a revoke.
5. The account KEM still opens first contacts (account copies), and every linked device holds it: a stolen device reads first-contact messages until the account KEM rotates (M019 phase 2).
6. Master lost without a backup: the device list is frozen — the other devices keep working; none can be added or removed. With the backup: restore, which signs out every other device.
7. A master that hands its role on is trusted to delete the account key; that cannot be proven.
8. Up to 5 devices; a message costs one copy per recipient device (× members in a group).
9. Read state and deletes do not sync between siblings yet.
10. Calls ring every device and the first to answer wins; the others may ring a moment longer (d5).

**Rationale:** Shared account sessions break as soon as two devices act: they collide on numbering, and any session one device opens (first contact, a restart, a peer's restart) is unknown to its siblings, so their copies of the replies fail. Syncing sessions between siblings races the mailbox. Per-device sessions remove the shared state instead of syncing it, and turn restore and new devices into the ordinary "a new device appears" case.

**Alternatives:** note-to-self session sync between siblings (rejected — races the mailbox, conflict rules on top of a fragile base); `sender_instance_id` on shared sessions (D074 — fixes numbering only, not session divergence); a sync hub master that relays messages (rejected — single point of failure; fan-out already reaches every device); every linked device holding the account key forever (rejected at d4 — no real revoke).

---

## M022 — One relay record per account carries every device's copy; an account writes to itself

**Date:** 2026-10-25  
**Status:** Accepted (Hongwei, 2026-10-25): split delivery; the mailbox cap raised. *Amended 2026-10-30 (d3 as built):* §2's copies of a send for our other devices are one **control-lane notice** to our own account (`sent_copy`: the sent row and where it went, sealed to the account KEM, signed by the device) instead of entries numbered in sibling device pairs — no sessions or numbering between siblings, one record per send whatever the device count ([WIRE_SCHEMAS § Sent-message copies](../../docs/contracts/WIRE_SCHEMAS.md)). Amends [M021](#m021--per-device-sessions-a-master-device-keeps-the-device-list-stated-limits) §5, §7, §9 (d2/d3) and [M013](#m013--soft-inbox-ack-shared-mailbox-no-sibling-starve) §3 (the cap). *Amended 2026-11-08 by [M024](#m024--the-control-lane-goes-per-device-a-calls-media-key-rides-the-copy):* §1's record holds the control lane's copies too (a copy per device, or the account copy), and §4's missing copy on the lane shows the sender our card.

**Problem:** with per-device sessions (M021) a message to an account is one copy per device. As separate relay records each device downloads all of them anyway (one mailbox per account), the relay refuses an account's records to itself (no sibling channel: card notices, sent messages on our other devices), and a device that is not addressed cannot tell a copy is missing.

**Decision:**

1. **The relay stays account-keyed and knows no device list.** A send to an account is **one record**: one envelope holding an entry per recipient device — its device id, its `session_epoch` and `sender_seq` in that device pair, its session opener (`key_init`) if any, its payload — and one signature by the sending device over the envelope and every entry. An account copy (M021: no device known yet) is the entry with no device.
2. **An account writes to itself.** Each send also goes, as one record to our own account, with entries for our other devices: what we sent shows on them (d3), and a device's new card reaches its siblings through the mailbox. The relay allows a record whose sender and recipient are the same account (and its stream's history).
3. **Split delivery.** A device we have a live link to gets its entry over the mesh (Amp, a one-entry envelope); all the others share the relay record; an entry whose mesh send fails follows in another relay record. Messages stay relay-optional where devices are reachable, and no device is left out because a sibling was.
4. **A missing copy shows.** A device that finds a record with entries for its siblings but none for itself knows it is missing one (the ask of M021 §9).
5. **Mailbox cap doubled** (trim toward 2000 when past ~2400): our own records land in our mailbox too. TTL stays 90 days. The relay does not trim per device (it does not know devices).

**Limits:** a record's size shows roughly how many devices an account has (device PeerIds are public in the directory already, M017); every device downloads every entry of its account's records (at most 5×); the mailbox is trimmed by count and age, not by what each device has read; a device offline past either loses what was trimmed (M021 limit 3).

**Later (d4):** the relay authenticates requests with the account key; once only the master holds it, the relay accepts a device key with the account card listing it. Separate from this.

**Alternatives:** device-addressed mailbox (the relay keeps `recipient_device`, a device polls its own queue — less download, but the relay holds the device list and a device cannot see a missing copy; rejected); the relay fans one upload out per device (rejected — complicates signing for little at 5 devices); every message always through the relay, the mesh only a speed-up (rejected — relay-optional where peers reach each other); siblings only over the mesh (built, rejected — needs both online and reachable, and the privacy gate does not know siblings).

---

## M023 — Account state: a recovery phrase is the root; an encrypted account locker any provider can hold

**Date:** 2026-10-30  
**Status:** Accepted (Hongwei, 2026-10-30) — **partly built** (phases **s1–s6**, [PHASES.md](PHASES.md#s--account-state-m023)): the phrase, the relay locker, contact sync between siblings and restore from a typed phrase work; the recovery tiers (synced keychain), more providers and the master-signed list do not yet. The shipped format, sync and restore are in [docs/contracts/ACCOUNT_LOCKER.md](../../docs/contracts/ACCOUNT_LOCKER.md), which wins where this entry differs; the local account backup is gone from the code (only the retired Keychain item's cleanup remains, [at-rest A011](../_archive/at-rest-crypto/DECISIONS.md#a011--local-account-backup-and-restore-unsupported-in-the-product)).  
**Amends (as its phases ship):** [M021](#m021--per-device-sessions-a-master-device-keeps-the-device-list-stated-limits) §8 and limit 6 (the account key's backup is the recovery phrase, not the local account backup); [M015](#m015--account-kem-for-publicgroup-auto-key-private-e2e-stays-device-local) §6 (the deferred sibling chat-index refresh is the change log below).  
**Supersedes:** [M018](#m018--link-paste-includes-contacts--public-thread-index) (never built — a linked device reads account state from the locker, the link bundle carries no contacts or thread index); the local account backup ([DATA_LAYOUT § Retired: local account backup](../../docs/contracts/DATA_LAYOUT.md#retired-local-account-backup-ios-keychain-outside-the-data-dir), `LocalAccountBackup`) as the restore mechanism — its contents become locker snapshots and it is not re-enabled in the Keychain.  
**Cross-project:** [at-rest A010](../_archive/at-rest-crypto/DECISIONS.md#a010--shared-dek-per-device-vault-wrap-multi-device) §4 and [A011](../_archive/at-rest-crypto/DECISIONS.md#a011--local-account-backup-and-restore-unsupported-in-the-product); [group-chat G013](../group-chat/DECISIONS.md#g013--roster-sync-after-restore-group_roster_request--group_roster_reply) (groups ride in the locker).

**Problem:** with sessions per device pair (M021) nothing session-level needs syncing, but **account state** does — contacts, groups, card floors, preferences — and a device must find it when its siblings are offline or all gone (restore). Making a directory the agreed home for it hurts privacy and decentralization; the Keychain backup (A011) was device-local, PIN-guessable offline, and never covered a lost phone.

**Decision:**

1. **Three roles, kept apart.** *Trust* is the account key (self-certifying: Account ID = its hash, M002) — no server vouches for anything. *Availability* is an untrusted, encrypted **account locker** any provider can hold. *Live sync* is between online devices: Amp, and the account's own mailbox (M022).
2. **The root is a recovery seed**: 256 bits, shown as a 24-word recovery phrase. The account signing and KEM keys are derived from it deterministically, and so — under separate labels — are the locker encryption key and the locker signing key; the locker's **id is the hash of the locker signing public key**, so a provider can check a write is the owner's with no account knowledge. The seed and the account keys are **never stored on our servers** (relay, pp-node, any locker provider), PIN-wrapped or otherwise. Social recovery (shares held by contacts) may come later.
3. **Two recovery tiers, the user's choice** — like the vault's default PIN ("Just continue", at-rest A007), we serve those who do not care as well as those who do:
   - **Easy (default, "Just continue"):** the seed is kept in the platform's **synced** keychain — iCloud Keychain (`kSecAttrSynchronizable`) on Apple, Block Store on Android. No words to write; a new phone signed into the same platform account restores almost by itself. Whoever controls that platform account (and the device passcode) can take over the PP account — said in the UI, as plainly as the default PIN's caveat.
   - **Private:** the user writes the phrase down; nothing is kept in a synced keychain.
   - **Switching:** Me → Security shows the phrase at any time (behind the PIN), so an easy-tier user can write it down later; "Remove from iCloud / Google" deletes the synced copy and moves to private (only after the phrase was shown). Private → easy is one tap.
   - **Desktop** (Windows, Linux — no synced keychain): link from a phone (M021 d4), or write the phrase. No server-held escrow.
4. **What the locker holds:** account-level state only — contacts, groups (metadata, roster, the latest owner-signed statement, G012), card floors, the relay binding, the user's locker provider list, preferences that follow the person. **Never:** device keys or the device list's private parts (M021 §1), sessions (per device pair), private `e2e` material, messages.
5. **Snapshot format:** the state AEAD-encrypted under the locker key, padded to a size bucket, with a rising `version` (u64), signed by the locker signing key, stored under the locker id. A provider stores a snapshot only if its signing key hashes to the locker id, the signature verifies, and it is newer than the one it holds. A reader verifies, takes the **highest valid version across every provider it reaches**, and remembers the highest it has seen (never goes below it).
6. **Providers, any and several:** by default the relay the account is registered with (its blob store, under quota); the user can add their own pp-node, a friend's node, or an exported file. The provider list is part of the state; at restore the configured relay is tried first. No provider is authoritative.
   *Amended 2026-10-30 (Hongwei): **pp-node holds no lockers.*** A node is stateless by design — it keeps only caches (DHT records, media relay state) and can be wiped, moved or restarted freely. A locker is needed exactly when every device is gone and nobody is left to republish it, so cache semantics (a TTL renewed by the owner) fail at the one moment that matters, and holding it for good would give nodes durability, quota and abuse duties and make losing a node lose an account. A node run by us or an operator would also add little independence over the relay. Provider choice comes from **the relay**, an **exported locker file** the user keeps where they like (the same signed, versioned snapshot — a stale file cannot overrule a newer copy; restore takes the phrase plus the file), and **other relays** once there is more than one (same API). The account's own devices are not providers: they sync through the locker.
   *Amended 2026-11-29 (Hongwei), for pp-node-plus only:* a plus node may offer Keep services, account lockers included, as an add-on its owner offers; core pp-node still holds no lockers. The duties above (durability, quota, abuse, never losing an account with a node) become requirements of every Keep service ([pp-specs node-services NS005](https://github.com/people-post/pp-specs/blob/main/programs/node-services/DECISIONS.md#ns005--services-that-keep-data-or-act-for-accounts-are-pp-node-plus-add-ons); pp-node node-services SV006).
7. **Live changes:** an encrypted change log to our own siblings — through our own mailbox (M022) and over Amp — applied per record, last write wins on a hybrid clock, with tombstones for removals. Group rosters are not merged: the owner's signed statement decides (G012). The snapshot is rewritten from the merged state, debounced.
8. **Restore** = seed (from the synced keychain on the easy tier, or the phrase typed in) → keys → locker → state. The restored install is a **new device** (M021): its own device keys, a fresh device list it signs as master (M021 §8), card floors applied before anything is received, then its card announced to every contact so their next message reaches it (built for the lab restore in #411: `AnnounceRestoredDevice`).
9. **Link** stays a device ritual (M021 d4: the master signs the new device in); the new device reads account state from the locker and the change log.

**Stated limits:**

1. Private tier: losing the phrase **and** every device loses the account. Easy tier: losing the platform account too. No server of ours can recover it.
2. Easy tier: the platform account (Apple / Google) is a way into the PP account.
3. A provider learns the locker id, the padded size and when it is written; with traffic analysis (IP, timing) it may link the locker to the account. The relay as provider **knows** which of its registered users writes which locker: writes are authenticated for its quota (s3); reads carry no identity.
4. A device restored from nothing cannot detect rollback below the newest version among the providers it reaches.
5. Last write wins can drop one of two concurrent edits to the same contact, and it compares device wall clocks: a device whose clock is far off can win or lose an edit wrongly. A device catches up with another's edits at its next sync (within 10 minutes while running, or at start).
   *Amended 2026-10-30 (s4 as built):* a register moves past any time it has seen, so only edits made **concurrently** on two devices are ordered by wall clock; and a write nudges the siblings, which sync within seconds while online ([ACCOUNT_LOCKER § Sync](../../docs/contracts/ACCOUNT_LOCKER.md#sync-between-an-accounts-devices)).
6. No message history: a restored or new device starts with none (peers may re-serve it — G013 amendment 3).

**Rationale:** Splitting trust from availability removes the need for a trusted home: the account key already proves everything, so the place that holds state only has to be reachable, and several untrusted places are better than one trusted one (availability, rollback resistance). A phrase keeps the root with the user instead of behind a PIN a server must rate-limit; the easy tier lends that root to the platform keychain the user already trusts with their passwords, by their choice, without making any of our servers a custodian. Sessions per device pair already made "a new device appears" the ordinary case, so restore needs only account state, not sessions.

**Alternatives:** a directory the user picks as the authority for account metadata (rejected — sees and controls it, central point); the PIN-wrapped Keychain backup (rejected — A011); PIN-wrapped keys on a server that limits guesses, or custodial escrow of the seed behind an email / password login (rejected — the provider could take over any account using it, a central honeypot; users are expected to have a phone or to be fine with the phrase or linking on desktop); the phrase wrapping a random account key stored in the locker (keeps today's random keys and allows key rotation, but puts the account key on servers, encrypted — revisit if account-key rotation needs it); one provider only (rejected — availability, rollback); message history in the locker (rejected for now — size, privacy).

**Open:** ~~existing accounts' keys are random~~ — decided in s1 (2026-10-30): **new accounts only**; an account minted before has no phrase until it is recreated (pre-release, [COMPATIBILITY](../../docs/contracts/COMPATIBILITY.md) allows a wipe); the relay's locker API (relay change, merges and deploys first); tier UX copy (the easy tier's caveat; when to offer writing the phrase down).

---

## M024 — The control lane goes per device; a call's media key rides the copy

**Date:** 2026-11-08  
**Status:** Accepted (Hongwei, 2026-11-08, issue [#555](https://github.com/people-post/pp-browser/issues/555) B186: fix A of the report — lane copies per device — with both media-key forms for one release). Built. The single-device lane bridge below was added while building it (an app before M024 refuses every other lane shape, so the old media-key form alone would not have reached it): confirmed (Hongwei, 2026-11-08, shipped with PR [#558](https://github.com/people-post/pp-browser/pull/558)). The bridges' removal plan lived in COMPATIBILITY § Bridges (2026-11-09); **the bridges were removed 2026-11-12** (no bridges pre-release; [COMPATIBILITY § Clean cutovers](../../docs/contracts/COMPATIBILITY.md#clean-cutovers-pre-release)): every lane message to a peer whose card we hold goes per device, and a media key goes only as `media_key_b64` — `wrapped_key_b64` is neither sent nor read. Card carriage in §1 amended by [M025](#m025--lane-cards-told-per-device-a-lane-record-waits-for-its-senders-card) (told per device; a record waits for its sender's card). Amends [M021](#m021--per-device-sessions-a-master-device-keeps-the-device-list-stated-limits) §5, §7, §9 and [M022](#m022--one-relay-record-per-account-carries-every-devices-copy-an-account-writes-to-itself) §1, §4; supersedes [calls V015](../p2p-av-calls/DECISIONS.md#v015--pairwise-wrap-aad-for-call_media_key) for calls. Shipped behaviour: [MESSAGE_ENCRYPTION § Master PSK](../../docs/contracts/MESSAGE_ENCRYPTION.md#master-psk), [P2P_MESSAGING § The control lane](../../docs/architecture/P2P_MESSAGING.md#the-control-lane), [WIRE_SCHEMAS § Call media keys](../../docs/contracts/WIRE_SCHEMAS.md), [DIAGNOSTICS](../../docs/contracts/DIAGNOSTICS.md) (`control.unreadable`).

**Problem:** M021/M022 moved chat to device pairs, but the control lane (all call signaling, card and copy asks, device-list notices to peers) stayed one account copy under the account pair's one session. Each device of an account opens that session on its own first lane send; the peer keeps the last opener it read and stops attaching its own. Its next account copy opens on that device only: a multi-device account rings on the device that last called out, and two devices writing to one peer flip its row back and forth (B186). The call's media key was wrapped under the same account session.

**Decision:**

1. **A copy per device.** A lane message to an account is one record with a copy per device on its newest card we hold, each sealed under **that device pair's** `e2e_public` session — the chat stream's own (`PeerSessionKey.peer_device`), opened to the device's KEM when missing, its `key_init` riding the copy while the pair is unconfirmed. The plaintext is the same in every copy; `sender_seq` 0, freshness, first sight, card carriage (`ControlLaneCarriesCard`, now allowed on any lane record), the per-sending-device stream key and `ttl_s` stay. The receiver reads its own copy in its pair with the sending device and reconciles that pair (`ReconcileE2ePublicSession`) exactly as for chat. Code: `ControlLane::CopiesFor`, `E2ePublicSessionKeys::ResolveDevice`, `ResolveE2ePublicSendSession` (shared with `SealPairCopy`).
2. **The account copy** only for a peer we hold no card for (a first contact). Notices to our own account (`NotifySiblings`, M022) stay one account copy sealed to the account KEM.
3. **The key rides the copy.** A `call_invite` / `call_media_key` carries the 32-byte key itself (`media_key_b64`): the copy it rides is already sealed for one device and signed by the sending device, so a second wrap under the same session adds nothing, and the plaintext stays the same for every copy (no per-device body; calls learn nothing of delivery's sessions). A receiver takes it when present, else the old form.
4. **A copy this device cannot read** — a verified record with copies for our other devices only, or an account copy that does not open — shows the sender our card (`device_list`, at most once per account per 10 min, `ShowCardTo`), so its next message has a copy for this device. The message itself is not asked for (M021 §9's copy ask): signaling is stale by the time an answer comes. Copies that do not open are a `control.unreadable` diag line with the session ids and epochs held and offered; the relay cursor moves on, since such a copy will not open later and the lane must not wait behind it.

**Bridge (one release, then drop):** an app before M024 refuses any lane record that is not exactly one account copy, and reads only the wrapped key. So for one release:

- `kControlLaneAccountCopyBetweenSingleDevices` (`lib/delivery/ControlLaneEnvelope.h`): between two accounts that each have one device (as the sender knows them) the lane keeps the account copy — a single-device peer on the old app still rings and answers. Where either side has two or more devices the lane goes per device, which the old app cannot read: it must update.
- `kMediaKeyAccountWrapBridge` (`lib/calls/CallMediaKeyExchange.h`): the old form goes beside the key, wrapped under the account pair's session (`wrapped_key_b64`, best effort); its opener rides an account copy only, never a device's, and reading it uses only the account pair's session held, never opening one (amended 2026-11-09: the read went through the wrap's port and could open and write a session no old-form key could be unwrapped under).

In the release after: stop sending the old forms; a release later, stop reading `wrapped_key_b64` (`kMediaKeyAccountWrapRead`). The steps and the code each deletes: [COMPATIBILITY § No bridges](../../docs/contracts/COMPATIBILITY.md#no-bridges-pre-release) (amended 2026-11-09: this paragraph listed `CallControlClient::pending_key_init_`, since removed as redundant, and `ensure_peer_session_key` for the first step while the old form's read still went through it).

**Limits:** a device the sender's card does not list yet misses the message that found it out (it rings from the next one, once its card reached the sender). During the bridge, two single-device accounts keep the account session's weaknesses (a side whose session was lost cannot read the other's until it writes). An old app sending to a multi-device account still sends account copies, which keep B186 for that pair until it updates.

**Alternatives:** always attaching `key_init` to lane messages (fix B of the report — every device could read the account copy, but two devices writing to one peer still flip it; rejected); the receiver asking for a session reset on a decrypt failure (fix C — a round trip a call invite cannot afford; rejected); a second, legacy record beside each per-device record for old apps (doubles every lane record and every push, and an iOS callee would get a "new message" alert beside the call; rejected); the media key wrapped per device under each pair's session key (a per-device body and the pair's session key handed to calls; rejected for 3).

## M025 — Lane cards told per device; a lane record waits for its sender's card

**Date:** 2026-11-08  
**Status:** Accepted (Hongwei, 2026-11-08, issue [#555](https://github.com/people-post/pp-browser/issues/555) follow-up: a freshly linked / restored iPhone dropped every lane record from a peer, `No account card for the sender`; a call accept was lost). Built. Amends [M024](#m024--the-control-lane-goes-per-device-a-calls-media-key-rides-the-copy) §1 (card carriage). §2's card ask amended 2026-11-09: it once remembered the list version an envelope claimed, so a forged unverified envelope with a huge `sender_card_at` stopped every later ask for that account (and its held records then expired); asks are now remembered by when they went and rate-limited (`CardAskGate`, [WIRE_SCHEMAS § card_ask](../../docs/contracts/WIRE_SCHEMAS.md)). Shipped behaviour: [P2P_MESSAGING § The control lane](../../docs/architecture/P2P_MESSAGING.md#the-control-lane), [ACCOUNT_CARD § Where cards travel](../../docs/contracts/ACCOUNT_CARD.md#where-cards-travel), [DIAGNOSTICS](../../docs/contracts/DIAGNOSTICS.md) (`control.unverified`), [COMPATIBILITY § Changing what is signed](../../docs/contracts/COMPATIBILITY.md).

**Problem:** the sender noted "card told" per peer **account** (`ControlLane::cards_sent_`), so a device linked to, or restored on, that account later never got our card on a confirmed session; it kept no card of ours, failed the check and dropped the record (`HardReject`, the cursor moved on). Asking the sending device for its card (`card_ask`) fixed the next record, never the dropped one — a call accept is not resent. The lab shows a second way in, on a first call between two single-device accounts: the callee's card rides its first lane record, through the relay, and its answer — sent a few ms later over the live link the call opened — arrives first, without it.

**Decision:**

1. **Told per device.** The card rides a lane record when any device it addresses has not been sent the current card by this device (`ControlLaneCarriesCard` over `ControlLaneAddressedDevices`: a device copy's device; for an account copy every device on the peer's card we hold, or the account itself when we hold none). One record carries it once. Kept in memory, as before: a restart tells each device once more.
2. **A record waits for its sender's card.** A lane record whose sender cannot be checked yet — no card kept, or the sending device not on it — is held in memory (`ControlLaneHold`, owned by `RelayReceivePipeline`: ≤ 16 per sender, ≤ 128 in all, ≤ 2 min each, the oldest dropped first) while its device is asked for the card, and checked again in order once a card of the sender's is kept (any of its envelopes that verifies, a roster's card: `replay_held_from` → `MeshDeliveryOrchestrator::ReplayHeldControl`). Every check applies again, the wait counted in its age (`AgedByHold`). A signature that does not verify with the device's key is never held. The hold is not durable: the relay acked the record already; a restart loses it.
3. **Every failed check says why**: a warning with the reason, the card's `issued_at` (kept or carried), the sending device's prefix and the route, and a `control.unverified` diag line. A mismatch says plainly that the signature did not verify — the field's other 193 of 195 failures (#555) were senders on builds before sign v4, whose signed bytes differ; that change kept `envelope_version`, hence the compatibility rule that a change to the signed bytes changes what a receiver checks first.

**Limits:** a hold lost to a restart, or past its two minutes (the card ask unanswered), is a lost record, as before. The chat stream is per pair already (its card rides an opener or an account copy), but a device that opened its pair with us itself gets no card of ours in chat; it asks, and the sequenced stream repairs the gap — left as is.

**Alternatives:** keeping `cards_sent_` on disk (a restart re-sends once per device, which the relay bears; rejected); asking the sender to resend the dropped record (signaling is stale by then, and the sender keeps no lane records; rejected); holding on disk (an unverified record from anyone written to the profile; rejected); a v3 fallback for pre-v4 senders (crypto stays strict; rejected).

---

## M026 — The main device keeps the list; keeping the card signed is every listed device's

**Date:** 2026-11-18
**Status:** Accepted (Hongwei, 2026-11-18, issue [#632](https://github.com/people-post/pp-browser/issues/632)). §1 built for the case #632 hit (a card stepped by `profile.db` 7 → 8); §1 in general, §2 and §3 proposed for the next release; §4 later. Amends [M021](#m021--per-device-sessions-a-master-device-keeps-the-device-list-stated-limits) §8 and limit 6. Shipped behaviour: [ACCOUNT_CARD § Main device](../../docs/contracts/ACCOUNT_CARD.md), [DATA_LAYOUT § Schema versions](../../docs/contracts/DATA_LAYOUT.md#schema-versions) (7 → 8).

**Problem:** the card v4 cutover (multi-relay MR007, `profile.db` 7 → 8) left every kept card of ours unverifiable, to be re-issued. The main device re-issued its own; a linked device waited for the main device's (its relays were the main device's to give). With the main device gone — reset, lost, or wiped after the person moved phones by linking — the wait never ended: every envelope went without our card, a receiver that did not hold it refused them ("Signature check failed"), renewals went without the card while saying they succeeded, and no rescue was reachable (the fresh-list offer needs *no* card kept). M021 limit 6 promised less loss than that: with the main device lost the list freezes, the other devices keep working.

**Decision:** keep one main device — a single writer of the list, so newest card wins stays enough and no merge rules are needed — but give it only the decisions that are the account's:

1. **Membership is the main device's; keeping the card signed is every listed device's.** Only the main device adds, takes off or hands over devices. Any listed device re-issues the *unchanged* list: after a format step, at renewal, or to bring its own entry or the nickname up to date (the latter was already so). Built now for the stepped card: a linked device first asks our relays for a newer card of ours (the main device may have issued one it did not hear of) and takes it; once every relay answered without one, it re-issues the same list with its own pinned relays (`OwnCards::Card`); a relay not reached means asking again later. Losing the main device then freezes device management and nothing else.
2. **A way back that keeps the list (next release).** On a listed device, *Become the main device*, gated by the recovery phrase (or the platform keychain's confirmation on the easy tier, M023): it re-issues the same list with itself first, signing nobody out. Two devices claiming at once: the newer card wins and the other stays listed. A fresh install restoring from the phrase does the same with the list our relays keep, instead of starting a fresh list that signs everyone out.
3. **Say it (next release).** Linked devices show which device is the main one and when it was last heard from; retiring the main device without handing over warns first; a device that cannot have a card says so, and a renewal without the card does not report success.
4. **Later — a key that makes the main device real.** While every device holds the account key and the seed, the main device is a rule honest devices follow (M021's amendment: a stolen device could ignore it), and §2's phrase gate is the same kind of rule. A split — a root key from the phrase that certifies a device-management key held by the main device, device keys certified by the card, relay auth and the other signers moved to device key + card, the seed off the link bundle — makes "only the main device changes the list" enforced, and §2 a real recovery (the root certifies a new management key, the Account ID unchanged).

**Rationale:** the main device is a single writer, which is what keeps the list simple; what #632 showed is that it held more than the list — the card's upkeep — so its loss stopped everything. Splitting upkeep from membership keeps the single writer and gives back M021's stated limit.

**Alternatives:** every device equal, the list a merged add / remove set in the account locker (removes the single point but needs merge rules for concurrent edits; not needed while one device writes); a takeover by the oldest live device after a timeout (no server to tell dead from offline: two main devices after a partition); keeping the wait and only telling the user (the account stays unusable on that device).


---

## M027 — A device links by a sealed QR handshake; the seed rides sealed; each device its own DEK

**Date:** 2026-11-24
**Status:** Accepted (Hongwei, 2026-11-24) and built (release-compatibility [INVENTORY § 4](../release-compatibility/INVENTORY.md#c-a-clean-start) C9). Shipped format and flow: [docs/contracts/LINK_DEVICE.md](../../docs/contracts/LINK_DEVICE.md).
**Supersedes:** [M012](#m012--link-device-ritual-deferred-until-m4) §1 and §3's paste ritual (the transfer code copied on Me → Security and pasted on the new device), [M004](#m004--shared-dek-per-device-vault-wrap) (one DEK shared by the account's devices) and with it [at-rest A010](../_archive/at-rest-crypto/DECISIONS.md#a010--shared-dek-per-device-vault-wrap-multi-device) §1 and §3. **Amends** [M021](#m021--per-device-sessions-a-master-device-keeps-the-device-list-stated-limits)'s d4 amendment: "the recovery seed off the link bundle" — the seed still rides, now sealed to the new device, and the account key pairs no longer do.

**Problem:** the transfer code (`pp-browser-link-device-v1`) was plaintext JSON of several kilobytes — the account ML-DSA and ML-KEM secret keys, the DEK, the recovery seed, the account card, the nickname — copied to the clipboard and pasted. Its 15 minutes only gated the import page; the secrets in it are for good, and clipboards sync, get pasted into chats and land in screenshots.

**Decision:**

1. **What a link carries:** the 32-byte recovery seed, the intent *join*, an expiry, and the account's preferred relay only when it is not the deployment's — sealed. The key pairs derive from the seed (M023 §2), as a restore does; the card (and with it the nickname and floor) comes from our relays by Account ID, the path a device without its card already had; sessions and account state were already off the bundle (M021, M023).
2. **No shared DEK.** Nothing sealed under a DEK crosses devices: every DEK-sealed file names its profile id in the AAD and stays on its install (`vault.bin`, `identity.enc`, `own_card.enc`, `secrets.enc`, the chat and session stores, private CAS, outgoing attachment records); what syncs is sealed under other keys (the locker under the seed's locker key, sessions under their PSKs, attachments under their own keys). The new device makes its own DEK, as a restore always did.
3. **The handshake:** the new device shows a one-time ML-KEM-768 public key (the *offer*, one QR code, or the same as text); the main device encapsulates to it and seals the bundle with XChaCha20-Poly1305 under a key HKDF'd from the shared secret, the offer in the AAD (the *reply*, one QR code or text). Both are small typed objects with a version byte and an extension area (SIGNED_EXTENSIONS); both safe to paste anywhere. The one-time secret key never leaves the new device, lives in memory only, and is wiped once the account came over, when the link page closes, or after 15 minutes.
4. **4 digits, checked before sealing.** Both devices show a 4-digit code hashed from the offer; the main device seals only after the person confirmed the new device shows the same digits. Before sealing, because sealing is what sends the seed: a swapped offer is caught while nothing has left. A code that also covered the reply's ciphertext could only be compared once the reply exists — after the seed is out.
5. **Clean break:** v1 is gone from the code, not kept beside v2 (pre-release, [RC017](../release-compatibility/DECISIONS.md#rc017--p0s-decisions-a-clean-local-start-the-currency-id-fixed-two-features-after-release-1)). A restore from the phrase brings the account through the same import (`LinkDeviceExchange::ImportAccount`, intent fresh) instead of a bundle the phrase rebuilt.

**Stated limits:**

1. 4 digits: a planted offer matches by chance 1 time in 10,000; an attacker who watches the real new device's screen live could search for a key with its digits (some 5,000 key pairs) and put that QR code before the main device's camera. The check stops mistakes and planted codes, not that.
2. The new device does not authenticate the main device: anyone who saw its offer can seal a reply of their own account to it, and the new device joins whichever reply it is shown. The person is holding both devices.
3. A new device whose relays are all unreachable when it opens the reply gets its card later (the usual asking); until then it shows "Getting your device list…".
4. Every device still holds the account key and the seed (M021 limit 4, M026 §4): the seed off non-main devices is still the later split.

**Rationale:** sealing to a one-time key turns the code into something that can travel by any channel, and a QR code needs no clipboard at all; carrying only the seed keeps both codes under 1.4 KB so each is one QR code a phone reads from another phone (versions 29–30 at error correction M). Dropping the shared DEK removes the one key a link carried that nothing needed.

**Alternatives:** keep the plaintext code with a shorter lifetime (the secrets inside last for good); a PIN- or passphrase-wrapped code (guessable offline, more to type); a relay-mediated rendezvous (a server in the ceremony, and a channel to authenticate anyway); the code over the offer and the reply's ciphertext, checked on the new device (protects the new device from a swapped reply, not the seed from a swapped offer); carrying the card and nickname (several KB: no single QR code); a shared DEK kept for later sync (nothing needs it; a new one costs nothing).
