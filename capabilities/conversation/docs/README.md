# conversation — capability docs

The audience layer messaging and calls share ([CR029](../../../projects/capability-repos/DECISIONS.md#cr029--two-axes-audience-layers-and-planes-below-thin-products)
move 3): the conversation a message or a call belongs to, its timeline, its members, its keys and who may enter it. Step 3a brought the thread model and its store ports: the thread (`Thread`, `ThreadKind`), the
catalog (`IThreadCatalog`: a direct thread per communicating identity and channel, a group's thread), the transcript
(`IThreadTranscript`: the rows, their pages and context, removed ids), the thread's memory (`IThreadMemory`,
`ConversationSummary`), its sync (`IThreadSync`: the peer's numbering and receive state, the epoch moves, the durable
outbox) and the full seam (`IThreadStore`); Thread's JSON (`ThreadJson`) and the integrity check on the sync state
(`E2eIntegrityUtil`). The app's storage implements the ports in SQLite
([CR024](../../../projects/capability-repos/DECISIONS.md#cr024--capabilities-own-ideas-the-app-owns-the-database));
the conversation keeps a store in memory for tests (`InMemoryConversationStore`: the threads and the peer sessions over
shared rows, as SQLite's `chat_targets` keeps a direct thread and its account-level session on one row).

Step 3b brought the groups' membership, from messaging. Its lib (`lib/conversation`, `pp_lib_conversation`): the
group's model and its store ports (`GroupTypes`; `IGroupRosterStore`, `IGroupInviteLinkStore`, which the app's SQLite
stores implement), the owner-signed roster ([G006](../../../projects/group-chat/DECISIONS.md#g006--membership-authority-vs-message-sync), G012:
`GroupRosterStatement`) and the changes members sign on it (G018: `GroupChange`, the roster they make,
`GroupRosterRules`), the member check and catch-up (G013: `GroupRosterSync`, `GroupRosterSyncCodec`,
`GroupRosterSyncFamily` on the control lane; `GroupCopyState`, what a group copy says of its sender's roster), roles
and presets (G017: `GroupPermissions`), invites (G007, G019: `GroupInviteGate`, the inviter's standing from people's
contacts by `GroupInviteStanding`), invite links and joins by link (G021: `GroupInviteLink`, `GroupLinkJoin`,
`GroupLinkJoinFamily`), the membership controls (`GroupMembershipCodec`, `GroupMembershipApply`) and the lines a
group's chat stores for them (`GroupChangeLines`; how a transcript words them is the app's), the groups we are in
(`LiveGroups`), the roster's version the composer's `@` list follows (`GroupRosterVersion`); and a peer's direct thread
(`PeerThreadLogic`). Its workflows (`feature/conversation`, `pp_feature_conversation`): a group's membership
(`GroupMembershipWorkflow`: making a group, during a call too (G022), invites and their answers, removals (G020) and
leaves, the statement, roles and the preset, dissolving, the member check, the locker's groups), invite links
(`GroupInviteLinkWorkflow`) and a batch of invites (`GroupInviteBatch`). What they send goes to messaging through
`IGroupMembershipMessaging` — a direct message, the control lane, our own devices, our cards, the inbox's notice of a
group ended elsewhere — which the conversations hub fills over its delivery orchestrator; the hub owns them. Its group
stores in memory (`InMemoryGroupStores`: rosters and invite links) are for tests. Messaging keeps a group's chat: the
pairwise copies (`GroupE2ePayloadCodec`, G008, G011) and mentions; the receive pipeline's membership step came in 3d.

Step 3c brought the thread-bound key state and admission. The keys (`lib/conversation`), on delivery's pairwise
sessions: a private chat's PSK generated, imported, verified, rotated and its bundle exported
([E011](../../../projects/e2e-message-crypto/DECISIONS.md#e011--psk-establishment-ux-private-manual-public-automated-e021), E020:
`PskSessionCoordinator`, from delivery), a public 1:1 chat's device lock and auto-rekey
([E027](../../../projects/e2e-message-crypto/DECISIONS.md#e027--public-11-device-lock-rekey-auto-rotate_psk-only-when-both-sides-are-device-bound):
`PublicPskLockCoordinator`, from delivery), the epoch-only bump of Start new secure chat and the compromised chat's
pause (D014, D038: `EpochBumpCoordinator`, from messaging). They work on the thread's key state through
`IThreadKeyState` (`common/thread`): the session the thread is under (`GetThreadChatTarget`, `ThreadChatTarget`) and
its epoch moved with the key (`CancelOldEpochPending`, `AdoptChatTargetEpoch`, `BumpLocalChatTargetEpoch`), over
delivery's `IChatTargets`; `IThreadSync` extends it and the app's thread store fills it, the keys themselves staying in
`chat_targets` (E008, D084) through delivery's `IPeerSessionStore`. Admission (`feature/conversation`): who gets a
relay grant (`RelayGrantPeers`, multi-relay MR005: contacts not blocked and the members of our groups; the grants
themselves are delivery's `RelayGrantCoordinator`, which the hub feeds from it) and a 1:1 chat held while its
recipient has not added us (`StrangerHold`, B236). The invite policy's gate came in 3b (`GroupInviteGate`); the
preferences the hub projects (`HubPolicyPrefs`: attachment downloads, live-session invites, the group invite policy)
stay messaging's with their users. Messaging's delivery orchestrator keeps the key actions as forwards onto these
(sending is messaging's), and the receive's thread steps apply an inbound rotate through `PublicPskLockCoordinator`
(3d).
Initiation pricing and payment promises are pricing's, below the conversation.

Step 3d splits the receive pipeline. Its first part brought the ingest classifier (`E2eIngestClassifier`, from
delivery; D013, D020, D046): a received message's place in its thread's numbering — duplicate, bootstrap, contiguous,
gap, late fill, backfill, a new epoch, or a compromise in a private chat — and the thread's sync state after it, over
pp-cpp-crypto's `ReplayWindow`. Messaging's `RelayReceivePipeline` calls it, and the app's storage tests run it over
SQLite. Then, once the sender check had gone down to delivery (`InboundSender`), the membership step
(`InboundMembership`, from messaging's receive pipeline): a received membership control — an invite and its answers,
a join bundle (G019), a signed change (G018), the owner's statement (G012), a transfer, a removal (G020), a rename, a
role or preset (G017), a dissolve (G016) — applied to the group's roster and its chat's lines, over the thread store,
the rosters, the sender check's kept cards and card hooks (a change's signer) and the invite gate; what it leaves the
caller to show and send (`MembershipOutcome`, which the pipeline's outcome extends); a group copy's roster state (the
catch-up, G018 item 5) and the groups a copy's sender shares with us (G018 item 7). The pipeline owns one and calls it
on the direct and group paths, out of order too. What the hub then has the membership workflow send
(`FollowUpMembershipAfterIngest`, `feature/conversation`) moved with it. Then the timeline step
(`ThreadTimelineIngest`, from messaging's receive pipeline): a chat copy's place in its thread's numbering — the sync
state of its sender's numbering loaded (a direct copy's by the pair's epoch, M021's device pairs apart; a group
copy's from scratch when none is held), the classifier run over the replay window it keeps per thread, pair epoch and
sending device, and one commit: the message stored with the state it leaves (the thread adopting a new epoch), a
refused message's seq consumed (INVENTORY T5), a private chat latched compromised (D038), a newer app's seq closed
(T2); with the tail's rule (`thread_timeline::AdvanceContiguous`, from messaging's chat sync, which calls it). Last,
the direct and group bodies (`ThreadReceivePipeline`, from messaging's receive pipeline, which now routes copies to it
and keeps the control lane, a sibling's sent copies and a newer app's envelopes): a chat copy taken into its thread —
the thread found (a public 1:1 chat opened for it), a blocked sender dropped, its signature checked (delivery's
`InboundSender`), the copy read under the pair's session, an inbound rotate checked and applied
(`PublicPskLockCoordinator`), the timeline step in the copy's turn, the membership step and a bound family's apply, a
membership control applied out of order when the stream drops it — and the row stored with what the app does on each
side of its append (`IInboundRowSteps`, `common/thread`: messaging's withdrawals, edits and reaction cap, run inside
the turn); a group copy is opened through `IGroupCopyReader` (messaging's group codec). What it sets is
`ThreadReceiveOutcome` (over `MembershipOutcome`; the pipeline's outcome extends it). It owns the membership and
timeline steps; messaging's pipeline owns one, with the ports' implementations.

Step 3e, the last of move 3, brought calls' thread resolution (with CR029 move 5: a live session resolves its
conversation here, no wire change) and peer-direct blob authorization. Its first part, a live session's conversation reads (`LiveSessionConversation`, `lib/conversation`): the
thread it lands in on this device (`ResolveSessionThread`: a group's thread, where its messages are filed — the
catalog's `FindGroupThread`, the group's target first — none when this device has none, never the pair's DM; else the pair's DM, the private one when there is one, else the public one, made when missing and titled
by people's contact), who is in a group now (`GroupMembersNow`) and an account's standing in the group's session
(`GroupStandingOf`, `SessionGroupStanding`: member, may bring a guest, may remove one, may invite to the group, by
`GroupAllows`), with the dissolved group's rule (G016: nobody is in it) written once. Then the port calls take them
through (`ILiveSessionConversation`, `common/thread`: `ThreadFor`, `GroupMembers`, `StandingIn`, with the neutral
`SessionGroupStanding`), its implementation (`LiveSessionConversation`, over the catalog, people's contacts and the
roster store read where it is at each question, so a live session may outlive the membership workflow) and a fake for
tests (`FakeLiveSessionConversation`: the pair's thread is "dm:" + the peer). The app builds the implementation over
the profile's stores and hands it to calls, which map the standing into their own words. Last, a peer-direct (Amp)
request's chat (`PeerDirectRequestChat`, from messaging's blob serving): a chat-blob request for us, verified as signed
by its requester for the link it came on (delivery's `PeerRequestAuth`), asks in our direct thread with the signer on
its channel, end-to-end only — never the thread id it names, which is the requester's own (D056) —
(`AuthorizeBlobRequest`, `RequesterDirectThread`, which messaging's history responder uses too), and only an
attachment this device sent there is ever served (`SentAttachmentInThread`). Serving stays messaging's: the pending
cache, the cipher, the receiver's push gate, and history sync itself.

The chat-storage decisions it carries: a direct thread per communicating identity and channel
([D004](../../../projects/chat-storage-and-memory/DECISIONS.md#d004--separate-threads-per-communicating-identity-and-channel),
[D079](../../../projects/chat-storage-and-memory/DECISIONS.md#d079--local-contact-vs-communicating-identity-identity-keyed-chattargetkey)),
thread ids local to each device, the wire routing by the peer's session
([D056](../../../projects/chat-storage-and-memory/DECISIONS.md#d056--local-thread_id-wire-routes-via-chattargetkey)),
the chat tiers ([D089](../../../projects/chat-storage-and-memory/DECISIONS.md#d089--three-chat-tiers-both-direct-tiers-e2e-e021):
the tier itself, `ThreadChannel`, is a wire value and delivery's), and the durable outbox kept from the thread store
([D017](../../../projects/chat-storage-and-memory/DECISIONS.md#d017--durable-outbox-from-thread-store)).

**Paths** (under this folder; includes read as before, e.g. `"common/thread/…"`): [`src/common/thread/`](../src/common/thread/)
(`pp_conversation_common`), [`src/lib/conversation/`](../src/lib/conversation/) (membership, the thread-bound
keys, the receive's thread steps (the ingest classifier, the membership step, the timeline step, the direct and group bodies), a live session's conversation reads, a peer-direct request's chat, `pp_lib_conversation`; its stores in memory, `pp_lib_conversation_testing`, tests only),
[`src/feature/conversation/`](../src/feature/conversation/) (the membership workflows, their follow-up after a received control, and admission, `pp_feature_conversation`). Its targets are in [`CMakeLists.txt`](../CMakeLists.txt) and its folders';
its tests carry the CTest label `capability:conversation`.

**Below it:** delivery, pricing, content, net, people and the base ([capability-repos DESIGN § Target](../../../projects/capability-repos/DESIGN.md#target),
[SRC_LAYOUT § Capabilities (across layers)](../../../docs/architecture/SRC_LAYOUT.md#capabilities-across-layers)). Delivery
keeps what it carries and puts on the wire — the message row (`ThreadMessage`, its delivery state and transport), a
direct chat's target (`DirectChatTarget`), the tiers, the peer-direct history and blob requests, the receive
watermarks (`common/chat/`) — and keeps the pairwise sessions, device pairs included (multi-device
[M024](../../../projects/multi-device-account/DECISIONS.md#m024--the-control-lane-goes-per-device-a-calls-media-key-rides-the-copy): the control lane uses them). It reaches the threads
through two narrow ports of its own that the conversation's ports extend: `IMessageRows` (a send's row, its outcome's
mark, the reaction cap; `IThreadTranscript` extends it) and `IChatTargets` (a send's numbering: the sender seq and
the session epoch; `IThreadKeyState` extends it). Messaging and calls build on it (broadcast through calls); it uses no messaging, calls or
account.

**Not here:** history sync (D058, D060) and peer-direct blob serving stay messaging's, and so do the receive's
routing, its control lane and a newer app's envelopes (messaging's `RelayReceivePipeline`).

## Docs about it

- Contracts: [WIRE_SCHEMAS](../../../docs/contracts/WIRE_SCHEMAS.md) (the membership controls, the owner-signed roster, the member check, invites and links)
- Vectors: pp-specs `vectors/group_roster_vectors.json` (at the tag `cmake/PpPins.cmake` pins; [pp-specs](https://github.com/people-post/pp-specs/blob/main/vectors/README.md))
- Projects: [chat-storage-and-memory](../../../projects/chat-storage-and-memory/), [group-chat](../../../projects/group-chat/) (its decisions G004–G023), [e2e-message-crypto](../../../projects/e2e-message-crypto/) (the thread-bound keys), [multi-relay](../../../projects/multi-relay/) (relay grants), [capability-repos](../../../projects/capability-repos/)
- Decisions: [CR029](../../../projects/capability-repos/DECISIONS.md#cr029--two-axes-audience-layers-and-planes-below-thin-products) (move 3: its own capability),
  [CR020](../../../projects/capability-repos/DECISIONS.md#cr020--secure-delivery-below-messaging-and-realtime) (delivery below it, amended by move 3),
  [CR024](../../../projects/capability-repos/DECISIONS.md#cr024--capabilities-own-ideas-the-app-owns-the-database) (ports here, SQL in the app; peer sessions and threads share rows);
  chat storage [D004](../../../projects/chat-storage-and-memory/DECISIONS.md#d004--separate-threads-per-communicating-identity-and-channel),
  [D017](../../../projects/chat-storage-and-memory/DECISIONS.md#d017--durable-outbox-from-thread-store),
  [D056](../../../projects/chat-storage-and-memory/DECISIONS.md#d056--local-thread_id-wire-routes-via-chattargetkey),
  [D079](../../../projects/chat-storage-and-memory/DECISIONS.md#d079--local-contact-vs-communicating-identity-identity-keyed-chattargetkey),
  [D089](../../../projects/chat-storage-and-memory/DECISIONS.md#d089--three-chat-tiers-both-direct-tiers-e2e-e021)

This folder holds the capability's own docs and leaves with its code when the capability leaves pp-browser ([CR025](../../../projects/capability-repos/DECISIONS.md#cr025--documentation-lives-with-what-it-describes-pp-specs-public-holds-shared-contracts-vectors-and-cross-repo-programs), [CR005](../../../projects/capability-repos/DECISIONS.md#cr005--move-a-capability-only-when-a-second-app-needs-it)).
