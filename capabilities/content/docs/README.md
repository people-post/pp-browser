# content — capability docs

The profile's content store — content-addressed private and public realms (`CasStore` over the `IObjectIndex` port),
the library, private content by hash — and the attachment content cipher (`AttachmentContentCipher`). The records
plane's (capability-repos [CR029](../../../projects/capability-repos/DECISIONS.md#cr029--two-axes-audience-layers-and-planes-below-thin-products)):
below messaging (attachments) and posts (their media) alike. Chat's attachment policy (views, suppression, the RAM
cache) stays messaging's.

**Paths** (under this folder; includes read as before, e.g. `"lib/content/…"`): [`src/lib/content/`](../src/lib/content/).
Its targets are in [`CMakeLists.txt`](../CMakeLists.txt) (`pp_lib_content`, and `pp_lib_content_testing` with the
index in memory for tests); its tests carry the CTest label `capability:content`.

**Below it:** the base only ([capability-repos DESIGN § Target](../../../projects/capability-repos/DESIGN.md#target),
[SRC_LAYOUT § Capabilities (across layers)](../../../docs/architecture/SRC_LAYOUT.md#capabilities-across-layers)). Its
SQLite index is the app's (`src/lib/storage`, CR024).

## Docs about it

- Projects: [content-cas](../../../projects/content-cas/)
- Decisions: [CR029](../../../projects/capability-repos/DECISIONS.md#cr029--two-axes-audience-layers-and-planes-below-thin-products) (its own capability, the first of CR029's moves), [CR009](../../../projects/capability-repos/DECISIONS.md#cr009--posts-and-content-are-one-capability-below-messaging) (it was social's), [CR024](../../../projects/capability-repos/DECISIONS.md#cr024--capabilities-own-ideas-the-app-owns-the-database)

This folder holds the capability's own docs and leaves with its code when the capability leaves pp-browser ([CR025](../../../projects/capability-repos/DECISIONS.md#cr025--documentation-lives-with-what-it-describes-pp-specs-public-holds-shared-contracts-vectors-and-cross-repo-programs), [CR005](../../../projects/capability-repos/DECISIONS.md#cr005--move-a-capability-only-when-a-second-app-needs-it)).
