# Capability repos — current state

**Updated:** 2026-12-01  
**Phase:** P0–P3 done; P4 (layered repos, CR027): pp-cpp-core and the pp-node repo created 2026-11-28; P5 (layers,
CR029): moves 1 to 5 done (3e on `refactor/conversation-sessions`; move 4, 4a to 4d, on `refactor/live-sessions`);
move 6 waits until posts need announcements

Ordering, checkboxes and PRs: [PHASES.md](PHASES.md). Why: [DECISIONS.md](DECISIONS.md). What landed earlier is in
PHASES and in git.

## Now

1. **CR029 move 3, the `conversation` capability** ([PHASES § P5](PHASES.md#p5--layers-cr029)): 3a (#878) and 3b
   (#881) merged. **3c in review (#885):** the thread-bound keys (`PskSessionCoordinator`, `PublicPskLockCoordinator`,
   `EpochBumpCoordinator`, on `IThreadKeyState`) and admission (`RelayGrantPeers`, `StrangerHold`).
2. **3d, done:** the receive pipeline's split — its conversation steps (messaging's `RelayReceivePipeline`, the
   ingest classifier, the membership step) to the conversation; 3d-1 moved the classifier (`E2eIngestClassifier`); 3d-2 moved the sender check and the copy helpers the
   control lane shares down to delivery (`InboundSender`, `InboundCopy`); 3d-3 moved the membership step
   (`InboundMembership`, its outcome `MembershipOutcome`) and what the hub does after it
   (`FollowUpMembershipAfterIngest`) to the conversation; 3d-4 moved the timeline step (`ThreadTimelineIngest`:
   the sync state, the replay windows, the classifier's run and the commits); 3d-5 moved the direct and group bodies
   (`ThreadReceivePipeline`; messaging fills its row steps and group copy reader, and its `RelayReceivePipeline` is
   the router: copy selection, the control lane, sibling copies, a newer app's envelopes).
3. **3e, done** (with move 5): calls' thread resolution and peer-direct blob authorization. 3e-1 moved a live
   session's conversation reads to the conversation (`LiveSessionConversation`: `ResolveSessionThread`,
   `GroupMembersNow`, `GroupStandingOf`); 3e-2 has calls take them through the conversation's port
   (`ILiveSessionConversation`, `CallStackDeps::conversation`); 3e-3 moved a peer-direct request's chat
   (`PeerDirectRequestChat`) from messaging's blob serving. Fixes found on the way: a peer-direct request's sender is
   the account that signed it; a blob request sends its `thread_id` empty (Hongwei, 2026-11-30); a group member's
   device without the roster yet can add to a group call again. Follow-ups (PHASES § P5): blob serving reads only a
   chat's latest 10000 messages, so an older attachment is never served peer-direct (needs a lookup by hash); the
   in-memory `FindGroupThread` scans rather than taking the group's target first.
4. **Move 4, the `live` capability** (as agreed with Hongwei, 2026-11-30: CR029 "Move 4, as agreed"; PHASES § P5):
   above media, below calls and broadcast, no conversation; one shared vocabulary and seat, each product's workflow on
   top. **4a** (on `refactor/live-sessions`, stacked on 3e): the media session's shared parts from calls
   (`common/media`, `MediaKeyWrap`); broadcast links live, not calls. **4b** (same branch): the media legs
   (`domain/call_media` and the direct leg's logic and codec in `lib/live`), headless as the rest of live. **4c** (same
   branch): the pure session logic to `lib/live` (the seat, mobility and the path policy, adaptation, the planners'
   decisions, the leg's errors and words, the hop's key ring `SfuKeyRing` from `feature/calls`); nothing of it needed
   calls. **4d, done** (same branch): the roles (`LiveRole`: publisher, subscriber, both) and the seat a role asks a
   media relay for, one way (`LiveSession`'s `MakeLiveRelaySeatRequest`; the mesh's request of it,
   `ToMediaRelayAttachRequest`, in `domain/call_media`): calls' group attach, the broadcaster's and the viewer's build
   their requests with it, field for field as before (pinned by their workflow tests). **Move 4 is done.**
   Follow-ups (PHASES § P5): the split of calls' hop and direct data paths (`CallHopPath`, `CallDirectPath`, about
   8000 lines, behind new ports) with its own design — [live-sessions](../live-sessions/README.md) (accepted
   2026-12-01, in progress: S0's fixes and S1 done, S2 the simulator and the pins next).
5. **Next in CR029: move 6, the `publication` capability** (the author feed, announcements scoped to the account,
   audience replies; posts and broadcast on it) — when posts need announcements, not before.
6. **pp-node's first release** (`v10.1.0-rc.1` on `release/10.1`) waits on its release settings (its repository
   variables and secrets, its access to the `pp-node` image package). `release/node-10.0` stays here for a 10.0.x fix.
7. **pp-specs** (CR025 step 2, started 2026-11-27): the vectors are there, tagged, and read at a pin. Left: the shared
   contracts and the cross-repo programs (this project included) move there.

## Defaults taken (owners may revisit)

- **The shared product base is in pp-cpp-core** (CR028, 2026-11-27), not left with pp-browser: both apps need it
  identical (one data layout, one profile model, the same backends), and the pp-node repo could not otherwise build
  without pp-browser. The desktop's `AppConfig`, i18n and GUI platform stay with pp-browser (Hongwei).
- **No implicit `../pp-cpp-ui`** (CR012): a checkout beside the repo is built only when asked
  (`-DPP_SIBLINGS_DIR=..` or `-DPP_CPP_UI_SOURCE_DIR=…`); otherwise the pinned tag, and configure says so once
  (Kenneth: the UI engine's main user of it).
- **`cmake/PpPins.cmake` is owned by @yhw1630** in CODEOWNERS (it holds Amp's and the mesh's tags, which only he
  owned); pp-cpp-common, -crypto and -ui bumps were also Kenneth's to approve.

## Notes for whoever picks this up

- The capability order lives in code: the gate's `GROUPS` and `ALLOWED` (`scripts/check/check_capability_edges.py`)
  and the standalone build's table (`cmake/PpBrowserCapabilities.cmake`), which the gate holds equal. DESIGN's tables
  follow them; when they disagree, the code wins.
- What each capability holds is its `capabilities/<name>/docs/README.md`; update it in the PR that moves the code.
