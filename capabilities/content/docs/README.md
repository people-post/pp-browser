# content — capability docs

The file reference messages and posts carry (`ContentRef`, `common/content`), the profile's content store —
content-addressed private and public realms (`CasStore` over the `IObjectIndex` port), the library, private content by
hash — the attachment content cipher (`AttachmentContentCipher`), sealing and opening a file by reference
(`SealedContent`), and relay files: uploading sealed content, downloading it, deleting our copy, whether one is gone
(`RelayFileTransfer`, `RelayFile`, `RelayFileUrl`), with the large-transfer lanes and the transfer metric. The records plane's (capability-repos [CR029](../../../projects/capability-repos/DECISIONS.md#cr029--two-axes-audience-layers-and-planes-below-thin-products)):
below delivery (whose message codec carries the reference), messaging (attachments) and posts (their media) alike. Chat's attachment policy (views, suppression, the RAM
cache) stays messaging's.

**Paths** (under this folder; includes read as before, e.g. `"lib/content/…"`): [`src/lib/content/`](../src/lib/content/), [`src/common/content/`](../src/common/content/), [`src/domain/content/`](../src/domain/content/) (relay files, the large-transfer lanes, the transfer metric).

**Not here (yet):** chat's attachment policy — what to fetch and when, the views, the RAM cache, suppression, staging
and resume, the race of a direct push with the server upload — stays messaging's (`domain/attachments`). So do the
peer-direct blobs (`/pp/blob/1.0.0`): a peer may fetch a blob when it is the thread's peer, a conversation question; they
come here with the conversation layer (CR029, move 3).
Its targets are in [`CMakeLists.txt`](../CMakeLists.txt) (`pp_content_common`, headers only; `pp_lib_content`; `pp_domain_content`; and `pp_lib_content_testing` with the
index in memory for tests); its tests carry the CTest label `capability:content`.

**Below it:** people, net and the base ([capability-repos DESIGN § Target](../../../projects/capability-repos/DESIGN.md#target),
[SRC_LAYOUT § Capabilities (across layers)](../../../docs/architecture/SRC_LAYOUT.md#capabilities-across-layers)). Its
SQLite index is the app's (`src/lib/storage`, CR024).

## Docs about it

- Projects: [content-cas](../../../projects/content-cas/)
- Decisions: [CR029](../../../projects/capability-repos/DECISIONS.md#cr029--two-axes-audience-layers-and-planes-below-thin-products) (its own capability, the first of CR029's moves), [CR009](../../../projects/capability-repos/DECISIONS.md#cr009--posts-and-content-are-one-capability-below-messaging) (it was social's), [CR024](../../../projects/capability-repos/DECISIONS.md#cr024--capabilities-own-ideas-the-app-owns-the-database)

This folder holds the capability's own docs and leaves with its code when the capability leaves pp-browser ([CR025](../../../projects/capability-repos/DECISIONS.md#cr025--documentation-lives-with-what-it-describes-pp-specs-public-holds-shared-contracts-vectors-and-cross-repo-programs), [CR005](../../../projects/capability-repos/DECISIONS.md#cr005--move-a-capability-only-when-a-second-app-needs-it)).
