# `src/lib`

**Product peer** libraries (North Star). A peer may `#include` and `PUBLIC_LIBS`-link a peer of a
**lower capability** (`lib/messaging` → `lib/people`; [capability-repos CR013](../../projects/capability-repos/DECISIONS.md#cr013--lib-peers-follow-the-capability-order));
two peers of one capability, or an edge against the order, may not — that cross-need goes through
`capabilities/base/src/common/` contracts and `src/feature/` wiring.

| Peer (today) | Path | CMake |
|--------------|------|-------|
| people | [`capabilities/people/src/lib/people/`](https://github.com/people-post/pp-cpp-core/tree/main/capabilities/people/src/lib/people/) (CR022) | `pp_lib_people` |
| media | [`capabilities/media/src/lib/media/`](../../capabilities/media/src/lib/media/) (CR022, CR023 step 2) | `pp_lib_media` |
| live | [`capabilities/live/src/lib/live/`](../../capabilities/live/src/lib/live/) (CR029 move 4) | `pp_lib_live`: a media key wrapped for one peer (`MediaKeyWrap`), the direct leg's logic and control codec, the pure session logic (the seat, the path policy, the planners' decisions, the leg's errors, the hop's key ring); the media session's common layer is `common/media`, `pp_live_common` |
| net | [`capabilities/net/src/lib/net/`](https://github.com/people-post/pp-cpp-core/tree/main/capabilities/net/src/lib/net/) (CR022) | `pp_lib_net` |
| ui | `lib/ui/` | `pp_lib_ui` (product shell: theme/catalogs/input) |
| delivery | [`capabilities/delivery/src/lib/delivery/`](../../capabilities/delivery/src/lib/delivery/) (CR020, CR022) | `pp_lib_delivery` |
| conversation | [`capabilities/conversation/src/lib/conversation/`](../../capabilities/conversation/src/lib/conversation/) (CR029 move 3) | `pp_lib_conversation`: the groups' membership (rosters, statements, changes, the member check, permissions, invites, links; step 3b) and a peer's direct thread; its stores in memory for tests, `pp_lib_conversation_testing` (the thread model and ports are `common/thread`, `pp_conversation_common`) |
| account | [`capabilities/account/src/lib/account/`](../../capabilities/account/src/lib/account/) (CR022, CR029) | `pp_lib_account` |
| messaging | [`capabilities/messaging/src/lib/messaging/`](../../capabilities/messaging/src/lib/messaging/) (CR022) | `pp_lib_messaging` |
| calls | [`capabilities/calls/src/lib/calls/`](../../capabilities/calls/src/lib/calls/) (CR022) | `pp_lib_calls` |
| broadcast | [`capabilities/broadcast/src/lib/broadcast/`](../../capabilities/broadcast/src/lib/broadcast/) (CR022) | `pp_lib_broadcast` |
| pricing | [`capabilities/pricing/src/lib/pricing/`](../../capabilities/pricing/src/lib/pricing/) (CR022) | `pp_lib_pricing` |
| content | [`capabilities/content/src/lib/content/`](../../capabilities/content/src/lib/content/) (CR022, CR029) | `pp_lib_content` |
| posts | [`capabilities/social/src/lib/posts/`](../../capabilities/social/src/lib/posts/) (CR022) | `pp_lib_posts` |
| ai | `lib/ai/` | `pp_lib_ai` (+ conversation/mcp sublibs) |
| storage | `lib/storage/` | `pp_lib_storage` — the app's storage: profile database and SQLite stores behind the capabilities' ports (CR024) |

The mesh is not a peer here: it is [pp-cpp-mesh](https://github.com/people-post/pp-cpp-mesh)
(`#include "mesh/…"`, `pp_mesh`), which `feature/` and `app/` compose. Domain code may embed only its
vocabulary (`mesh/types/…`, `pp_mesh_types`, through `pp_pbr_common`) — `check_base_includes.sh`.

Window host / RmlUi Backend / overlays live in `foundation/platform/ui/` (not a lib peer).

Includes: `#include "lib/people/…"`, `#include "lib/media/…"`, `#include "lib/net/…"`, `#include "lib/ui/…"`, `#include "lib/account/…"`, `#include "lib/messaging/…"`, `#include "lib/live/…"`, `#include "lib/calls/…"`, `#include "lib/broadcast/…"`, `#include "lib/pricing/…"`, `#include "lib/content/…"`, `#include "lib/posts/…"`, `#include "lib/ai/…"`.
Aggregate `pp_lib` is defined in this folder’s [`CMakeLists.txt`](CMakeLists.txt). Product-stack convenience `pp_base` (foundation + Amp + `pp_lib`) is in [`src/CMakeLists.txt`](../CMakeLists.txt).

**Testing:** lib peers should be almost fully coverable by **unit** tests (and loopback compose where the peer owns the stack). Prefer extracting a seam over sprawling integration when a path is too hard. Doctrine: [TESTING.md](../../docs/architecture/TESTING.md). Add `tests/README.md` under a peer only when coverage/skips are non-obvious.

North Star: [`docs/architecture/SRC_LAYOUT.md`](../../docs/architecture/SRC_LAYOUT.md).
