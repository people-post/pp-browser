# Privacy — decisions

## P001 — The unit is address disclosure

**Date:** 2026-09-30
**Decision:** The T1 control gates *every way our IP reaches a peer* — our dials and punches, answering a punch as target, listen addresses in call signalling and ch0, published records — not only "direct connections" chosen by path logic.
**Rationale:** Gating only direct calls leaves the IP one punch request or directory lookup away: the punch target answers any initiator, ch0 hands every linked peer our full address list including LAN IPs, and client registration publishes addresses.

## P002 — Default audience: contacts

**Date:** 2026-09-30
**Decision:** `mesh.direct_connections` defaults to `contacts`; `friendly` and `nobody` are the stricter choices, `everyone` the looser. Blocked peers are never allowed.
**Rationale:** Strangers are the main threat, and a saved contact is a deliberate act. `friendly` as the default would relay nearly every call and chat (few contacts are marked), costing call quality and relay capacity on pp-node operators. Precedent: Signal relays calls from non-contacts; Telegram offers everyone / contacts / nobody for peer-to-peer calls.

## P003 — Existing links are used

**Date:** 2026-09-30
**Decision:** The audience gates new disclosure (dial, punch, address sharing). A link that already exists — including one a stranger opened to us — may carry traffic.
**Rationale:** The peer on an existing link already knows the address; refusing to use the link hides nothing. Refusing strangers' links at all is T3 (inbound control), not T1.

## P004 — Nodes are public by role

**Date:** 2026-09-30
**Status:** Amended by [P011](#p011--a-nodes-uptime-is-not-public-by-role): "public" covers a node's addresses and services, not when it is up.
**Decision:** In the Node role (pp-node, desktop Node) the audience is `everyone`.
**Rationale:** A Node serves relaying, DHT and directory to anyone; its address is published on purpose. Operators who need privacy do not run a Node.

## P005 — Watching a stranger's broadcast is the viewer's choice

**Date:** 2026-09-30
**Decision:** Peer-announce fetches and broadcast viewing reach the publisher (and its hops) the viewer chose to watch without the direct-audience gate; they use the plain links.
**Rationale:** Opening a stranger's program is a deliberate act toward that publisher, like visiting a website: the viewer accepts that the publisher's side sees its address. Gating it would make every stranger's broadcast unwatchable. The audience still governs everything the viewer did not choose (inbound punches, calls, chat, signalling).

## P006 — Blocked means no contact at all

**Date:** 2026-09-30
**Decision:** A Blocked contact's direct messages and call control are discarded on receipt (on the claimed sender, before decryption), and its Amp link is dropped as soon as it connects. Group messages from a Blocked member are not filtered yet.
**Rationale:** Blocked used to shape only our own routing, payments and group invites — a blocked person could still message and ring. Dropping on the claimed sender is safe: spoofing a Blocked id only discards the spoofer's own message. Group traffic carries roster / epoch control from every member; filtering it needs its own design.

## P007 — Who can call me; strangers' messages stay open for now

**Date:** 2026-09-30
**Decision:** `call_invite_policy` (preferences: `contacts_only` default for new profiles | `everyone` | `nobody`; Me → Security) drops invites from outside the audience silently — no decline, the caller learns nothing. Messages from strangers are not restricted yet.
**Amended 2026-11-08:** the default is `contacts_only` for new profiles. Preferences saved before schema 15 that lack the key keep `everyone`; a saved value is never changed.  
**Amended 2026-11-11:** the default is `everyone` for both `call_invite_policy` and `group_invite_policy`, for new and existing profiles. Preferences files saved before schema 16 are reset to `everyone` once (schema 16 is saved back, so a later choice is kept); an unrecognised stored group value still reads as `contacts_only`. A product decision by Kenneth.
**Rationale:** Calls from strangers already run relay-only (T1); the setting is for users who want a different audience. Restricting stranger messages without a "message requests" inbox would silently lose first contacts (directory discovery depends on them) — that needs UI, and is left open.

## P008 — Trusted relays: org seeds and Friendly contacts' nodes

**Date:** 2026-09-30
**Decision:** `mesh.trusted_relays_only` (off by default; Me → Network) limits every relay role — rendezvous parking, circuit dialing, punch introducers, call media hops — to the configured org seeds and Friendly contacts' nodes. Directory volunteers and DHT-discovered nodes are left out, and the bootstrap set drops the directory nodes merged into it.
**Rationale:** A relay operator sees both ends' addresses and who talks to whom. The org already sees routing metadata (T2), and a Friendly contact is someone the user chose to trust; a volunteer node is neither. Off by default because the narrower set can make connections slower or fail when the org seeds are loaded or unreachable.

## P009 — Diagnostics leave the device as shareable lines only

**Date:** 2026-10-30
**Decision:** What a user sends to support (Me → Security → Send diagnostics, PR #393) is made only of lines that cannot carry free text: the `Diag` and `Metrics` channels write `ShareableLine`s (`event=… k=v`, values limited to literals, numbers, a fixed-list `Pick`, keyed-hash `Ref`s and error codes) to `diag.log` / `metrics.log`, and the send reads those two files and the crash record — never the developer log. A self-check over the bundle stays as the last gate. Contract: [DIAGNOSTICS.md](../../docs/contracts/DIAGNOSTICS.md).
**Rationale:** #393 first sent the developer log through a channel allow-list and a pattern scrubber. The scrubber recognises the shape of an id, not its meaning: a contact's name, message text, a search query or recovery-phrase words pass it, and the allow-list is per channel, so any later `<< name` in an allowed module would be sent — with nothing at the log statement telling its author or reviewer. Making the safe line the only one the code can write moves that check to the compiler, and what leaves the device becomes one header and one event table to review. The cost is that a send starts with fewer details; events are added deliberately, one at a time. `Metrics` already went to a future collector under the same "no ids, no content" rule, so it moved onto the same builder (a `reason` text and a free `tool` name it carried were dropped or limited to a list).

## P010 — Secrets cannot be logged

**Date:** 2026-10-30
**Decision:** The PIN, the recovery phrase, private keys and the recovery seed (base64, in `LocalIdentity` and the link-device bundle) and API keys are held as `SecretText` (`common/Secret.h`): no `operator<<` and no conversion to a string, so logging one does not compile; `Reveal()` is the only way to the text, at the code that uses it (KDF, cipher, codec, HTTP header). Text converts into a `SecretText` implicitly, so the type is cheap to take where a secret enters. The held text is wiped when the value goes. Binary keys (`ByteVector`: the DEK, ML-DSA / KEM secret keys) stay as they are: nothing streams a byte vector by accident. `DataKeyVault` / `PinKeyDeriver` keep their `std::string_view` PIN: they are the KDF the PIN is revealed to.
**Rationale:** The same reasoning as P009 for the other direction: the developer log never leaves the device, but it sits in a file, and a phone's logs get copied, shared in a support chat or read by other tools. A secret that cannot be streamed needs no reviewer to notice `<< pin`. Converting found no existing log of a secret.

## P011 — A node's uptime is not public by role

**Date:** 2026-10-31
**Amends:** P004.
**Decision:** The pp-node liveness heartbeat to the directory (PR #428) is the operator's choice: `mesh.mesh_heartbeat` / `PP_NODE_MESH_HEARTBEAT`, off by default, meant for org-run seeds. Whatever a heartbeat tells the directory stays out of anything public or durable:
- `GET /v1/mesh/nodes` lists a node's `state` (`active` / `draining` / `retiring`) but no exact `last_seen_at`, and a heartbeat no longer rewrites `endpoints[].updated_at` (that field says when the addresses changed);
- the stale cut-off (`MESH_STALE_FILTER_ENABLED`) applies only to nodes that send heartbeats — a node that does not is listed until its registration expires, so no healthy node drops out for not reporting to one server;
- www logs the heartbeat path without IP, user agent or request id; the server keeps only the latest heartbeat, no history.

**Rationale:** P004 publishes what a node offers (addresses, services) so anyone can use it. A 5-minute heartbeat adds more: a timeline of when each node is up — readable by anyone polling the listing — and the node's real egress address in the directory's logs, which differs from its advertised addresses when it advertises through a relay. It also makes one server the authority on which nodes are alive, against the mesh's direction (N029: the HTTP directory is an interim phone book). The heartbeat stays for the org's own seeds, where a dead node lingering in the list (registrations last 90 days) costs clients dials. The longer-term answer — liveness that travels with signed records and is observed by the mesh, not reported to the directory — is [N031](../p2p-mesh/DECISIONS.md#n031--node-liveness-short-lived-signed-records-observed-by-the-mesh).

## P012 — Secrets stay out of the OS's copies of the screen

**Date:** 2026-11-05
**Decision:** While a screen with a secret on it is up — the PIN gate (unlock, a new PIN, a typed recovery phrase or transfer code), Me → Account & security (change PIN, the recovery phrase shown) — the OS's copies of the screen leave it out (`SecureScreen`, driven by `ShellHost` from the same "secret page" that keeps the AI dot off it):
- Android: `FLAG_SECURE` on the window — no screenshot, screen recording, cast or Recents preview of it (the SurfaceView's content is covered from Android 10) — and the app's own Recents thumbnail (a `PixelCopy` into the task's icon, which Android keeps on its disk) is never taken then; the task's icon goes back to the app's.
- iOS: a plain cover over the window while the app is not active, so the app switcher's picture shows none of it. iOS cannot stop a screenshot.
- The recovery phrase hides when the app goes to the background (as it does by itself after two minutes).
Other screens (chats) are copied as before.
**Amended 2026-11-05:** desktop windows are left out of screen sharing and screenshots while a secret is up (Windows `SetWindowDisplayAffinity(WDA_EXCLUDEFROMCAPTURE)`, black on Windows before 10 2004; macOS `NSWindowSharingNone`, where the capturing app honours it; Linux has no such switch). iOS cannot stop a recording or a mirror, so while the recovery phrase can be read and the screen is captured (`UIScreen.isCaptured`), a cover hides the app: "Hidden while your screen is recorded or shared" (`SecureScreen::SetSecretLegible`). The PIN gate is not covered then: a cover would keep the app locked while mirrored to a TV, and its digits show as dots.
**Rationale:** The phrase and the PIN are the account: a screenshot, a screen recording left running, a cast to a TV or the app switcher's picture copies them somewhere the owner does not control (the photo library, a cloud backup, the system's task snapshots). The PIN gate is covered too: what is typed there is a secret even when it shows as dots. Chats stay as they were — a whole-app screen block is a setting other messengers offer, not a default.
**Amended 2026-11-29 — the user can turn it off:** Me → Account & security has a **Screen protection** switch (`preferences.json` `screen_protection`, per profile, saved at once; protection is raised at once and lowered only after a frame without the secret has been presented, with the app in front). On, behaviour is as above. Off, the PIN gate and the Account & security page are no longer left out of screenshots, recordings and screen sharing; the recovery phrase is **not** governed by the switch: while it is on screen every platform protects it as above, off or on (`ShellHost::SyncSecureScreen`, `DecideSecureScreen` in `src/gui/shell/SecureScreenPolicy.h`). Reason: setting up a new account or linking a device could not be screenshotted for a bug report, and the switch is the setting other messengers offer. Default: on in every build that people install (TestFlight, candidates, releases); **off only in a local developer build** made with `-DPP_BROWSER_DEV_SCREEN_PROTECTION_OFF=ON` (a separate option, not `PP_TESTER_BUILD`, which TestFlight tester uploads also set, and not `PP_BROWSER_DEV_TOOLS`, which also relaxes the relay-identity check), which no CI workflow or release script may pass (`scripts/check/check_dev_only_options.sh` checks that; it exists but is **not wired into CI yet**, so for now it is a manual check). The first launch of a profile writes the defaults into `preferences.json`, so a profile first opened by that build stores off from then on and changing the default later does not change existing profiles; a stored choice always wins over the default. Pending: when a local developer build goes back to starting with the protection on (not decided; today only that build starts off).
**Follow-ups:** an opt-in "screen security" for every screen. (Desktop screen sharing and an iOS recording or mirror: done, amendment above.)

