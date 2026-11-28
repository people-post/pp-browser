# Content CAS — current state

**As of:** 2026-09-06

| Phase | Status |
|-------|--------|
| **P0** — contracts | **Done** |
| **P1** — private CasStore + ObjectIndex | **Done** (public clear put/get included for realm isolation; no publish UX) |
| **P2** — big-bang attachment cutover | **Done** (AttachmentCache → private CAS only; legacy removed) |
| **P3** — public publish UX + library | **Done** — local library list + Share publicly… / Unpublish… (C013) |
| **P4** — provide/fetch + link/tip | **Thin landed** — Copy tip… / Fetch tip…; blob `fetch_public` serves Kept public only; peer fetch → Cache |
| **P4b** — Node-gated open library catalog | Not started |
| **P5** — pieces | Not started |

## P1 landed

| Piece | Path |
|-------|------|
| Types / realms | `capabilities/content/src/lib/content/CasTypes.h` |
| Index | `IObjectIndex.h` (port); `src/lib/storage/SqliteObjectIndex.*` → `{profile}/object_index.db` (CR024) |
| Store | `CasStore.*` → `cas/{private\|public}/blocks/{aa}/{bb}/{content_id_hex}` (C010) |
| Tests | `tests/cas_store_test.cpp` (5 cases) |

Private blocks: PPBA + `FileCipher` under profile DEK (AAD `cas-private\|{profile_id}\|{content_id_hex}\|1`). Public blocks: clear bytes. Content id = BLAKE2b-256(plaintext) (R016). Attachment durable path is private CAS only (C007); legacy `blobs/` support removed.


## P2 landed

| Piece | Change |
|-------|--------|
| Durable save/load | `SaveAttachmentPlaintext` / `LoadAttachmentPlaintext` require DEK + `profile_id`; private CAS only |
| Legacy | **Removed** — no thread `blobs/` read/write path, no migrate helper |
| Views | `blobs_view/` session plaintext only (materialized from CAS) |
| Wipes | Per-thread wipe clears views/pending cipher (+ orphan `blobs/` dir if present); clear-all wipes `cas/private` |
| Layout | Blocks `cas/private/blocks/{aa}/{bb}/{id}` (C010) |

## Private presentation (post-P2, C011)

| Piece | Change |
|-------|--------|
| RAM LRU | `AttachmentPlaintextMemoryCache` — private plaintext (≤8 MiB/entry, 64 entries / 64 MiB); filled on save/load; **cleared on ClearDek** with `WipeAllAttachmentViewCaches` |
| Inline video gate | `AttachmentAllowsInlinePrivateView(mime, size, AttachmentLimits::max_receive_bytes)`: a video above the receive limit is not downloaded (shown as "too large"); the former `kMaxInlinePrivateVideoBytes` (4 MiB) is gone |
| Images / posters | Prefer RAM then CAS; `blobs_view` still used for RmlUi file `src` (future: in-memory texture / stream decrypt) |

## Module home (C012)

| Now | Later |
|-----|-------|
| Store in `capabilities/content/src/lib/content/` (its own capability since capability-repos CR029) (`CasStore`, `IObjectIndex`, `CasLibrary`, `PrivateContent`; one `CasStore` per profile, owned by the conversations hub); chat attachment policy in `capabilities/messaging/src/lib/messaging/` (`AttachmentCache`, `AttachmentPlaintextMemoryCache`) | Peeled 2026-10-20 (C012 update); features wire the two |
| Chat-specific download/suppression/responders stay messaging/feature | Feature wires `common` contracts across peers |

## Pin / share / discovery (C013)

| Piece | Status |
|-------|--------|
| Use cases U1–U11 | [USE_CASES.md](USE_CASES.md) |
| Pin defaults + share modes A–D | Locked in [DECISIONS](DECISIONS.md#c013--pin-defaults-share-modes-directory-vs-catalog) |
| `IObjectIndex::List` | **Done** |
| `CasStore::PublishFromPrivate` / `Unpublish` | **Done** |
| `CasLibrary` helper | **Done** — domain tip/store/index; see `CasLibrary.h` (not signatures here) |
| Settings orchestration | **Done** — `src/feature/settings/CasLibraryCommands.*`; app wires readiness only |
| Me → Storage library UI | **Done** (filter All/Private/Public/Cache; Share publicly… / Unpublish…) |
| Tip encode/copy (`pp-cas:v1:`) | **Done** |
| Blob `fetch_public` provide (Kept public only) | **Done** |
| Fetch tip → public Cache | **Done** (peer relay id prompt) |
| Directory vs catalog wire/caps | Docs only; P4b |

**Agent note:** symbol names move during reorg — verify against headers before editing; fix doc↔code drift you touch ([AGENTS.md § Naming drift](../../AGENTS.md#naming-drift-reorg--renames)).
