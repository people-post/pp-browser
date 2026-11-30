# account — capability docs

The identity and account workflows: what pp-browser does with people's data (keys, cards, contacts, devices, the locker
format stay people's, capability-repos [CR008](../../../projects/capability-repos/DECISIONS.md#cr008--identity-is-people-the-backend-client-is-net-pricing-is-part-of-messaging))
when it needs net and delivery. Our own account (`OwnAccount`): our card — its relay list (multi-relay MR002), re-issuing
and announcing it, getting it back from our relays' directories, the card our registrations carry (its data and rules
stay people's `OwnCards`) — our devices (multi-device [M021](../../../projects/multi-device-account/DECISIONS.md#m021--per-device-sessions-a-master-device-keeps-the-device-list-stated-limits):
the list, names, taking one off, the main role, a new list), linking a device ([M027](../../../projects/multi-device-account/DECISIONS.md#m027--a-device-links-by-a-sealed-qr-handshake-the-seed-rides-sealed-each-device-its-own-dek)),
the account locker's lifecycle and publish and a restore from the recovery phrase ([M023](../../../projects/multi-device-account/DECISIONS.md#m023--account-state-a-recovery-phrase-is-the-root-an-encrypted-account-locker-any-provider-can-hold)),
and our profile (the Me page's view, the nickname, our photo, our locator), over Ports its holder fills (the stores, the
orchestrator's own card and sends, what the locker keeps of groups, cards and grants, the lifecycle). It holds the
account locker — seal, publish, fetch, restore, the exported copy (`AccountLockerWorkflow`) — and our profile icon's
sync (`OwnProfileIconSync`). Other people (`KnownPeople`, the second feature object; neither reaches the other, what
one needs of the other goes through their holder's ports): our contacts and the peers whose cards we hold, kept fresh —
a contact's nickname and photo from the directory when stale, one at a time or in a sweep spaced out, the contact
page's Refresh and its relay line, their photos (one fetch at a time per photo, a failed one waits before the next
try), the directory's lookup cards kept once they verify, the nickname a kept card carries, and where an account's
stored card is asked (our relays, then the other http directories) — over Ports its holder fills (the address book, the
identity and the kept cards, the settings' directories, the orchestrator's card fetch and contact routes, the pages'
redraw, the lifecycle). Its workflows: contact refresh (`ContactRefreshWorkflow`), card exchange
(`ContactCardExchange`), contacts' profiles from the directory (`ContactProfileRefresh`); the directory search
(`PeopleSearch`, over the `PeopleSearchSources` port `KnownPeople` fills), and the account-card locator — the QR code
and invite link (`ContactLocator`, [ACCOUNT_CARD § Locator](../../../docs/contracts/ACCOUNT_CARD.md#locator-qr-code-invite-link)).
The account's registrations with providers (`ProviderRegistrations`, [profile-model PM014](../../../projects/profile-model/DECISIONS.md#pm014--providers-run-services-an-account-registers-once-per-provider):
one per provider, shared by its services; the provider's signed receipt is not built yet, so the relay is the
registrar): the preferred relay's registration (register, renew on a preferred change, the self-heal of one lost with
its backoff) and our account on our other relays (`RelayRegistrationsWorkflow`). Delivery's `RelayAccess`, relays only,
asks it through `AccountRegistrations` (our registered Account ID, whether a relay of ours holds our registration, a
relay saying it does not, a relay leaving or staying).
A capability of its own by [CR029](../../../projects/capability-repos/DECISIONS.md#cr029--two-axes-audience-layers-and-planes-below-thin-products)
move 2c, below messaging.

**Paths** (under this folder; includes read as before, e.g. `"feature/account/…"`): [`src/lib/account/`](../src/lib/account/),
[`src/feature/account/`](../src/feature/account/). Its targets are in [`CMakeLists.txt`](../CMakeLists.txt) and its
folders' (`pp_lib_account`, `pp_feature_account`); its tests carry the CTest label `capability:account`.

**Not here (yet):** the app's profile session (feature/product's `ProductStack`, CR029 move 2a) owns
`ProviderRegistrations`, `OwnAccount` and `KnownPeople` (in messaging's `SessionRuntimes`) and the people's data objects
they read (the address book, the kept cards and their rows, the key resolver, the directory's cached hits); the
conversations hub borrows them, fills their ports and opens and closes them with each profile. A stranger's price read from its kept card stays pricing's (the
hub's card readers), as does what the directory's hits say of it. What the locker keeps of groups and relay grants, and a restore's groups and
grants once messaging is up, stay messaging's (through `OwnAccount`'s ports). The Brief LLM token's renewal is the
app's (the session's `BriefLlmTokenRenewal`, CR029 move 2d: the app's AI credential, CR007), on our relays'
registrations until the provider's receipt replaces them (PM014's transition).
The account card service stays delivery's (multi-device [M025](../../../projects/multi-device-account/DECISIONS.md#m025--lane-cards-told-per-device-a-lane-record-waits-for-its-senders-card));
contact actions, sharing a contact into a chat and peer labels stay messaging's.

**Below it:** delivery, content, net, people and the base ([capability-repos DESIGN § Target](../../../projects/capability-repos/DESIGN.md#target),
[SRC_LAYOUT § Capabilities (across layers)](../../../docs/architecture/SRC_LAYOUT.md#capabilities-across-layers)); card
exchange uses delivery's contact-card payloads (`common/chat`). Messaging builds on it; calls and broadcast do not use
it.

## Docs about it

- Contracts: [ACCOUNT_CARD](../../../docs/contracts/ACCOUNT_CARD.md), [ACCOUNT_LOCKER](../../../docs/contracts/ACCOUNT_LOCKER.md)
- Projects: [multi-device-account](../../../projects/multi-device-account/), [profile-model](../../../projects/profile-model/)
- Decisions: [CR029](../../../projects/capability-repos/DECISIONS.md#cr029--two-axes-audience-layers-and-planes-below-thin-products) (move 2c: its own capability), [CR008](../../../projects/capability-repos/DECISIONS.md#cr008--identity-is-people-the-backend-client-is-net-pricing-is-part-of-messaging) (identity is people's), [PM014](../../../projects/profile-model/DECISIONS.md#pm014--providers-run-services-an-account-registers-once-per-provider) (an account registers once per provider); multi-device [M021](../../../projects/multi-device-account/DECISIONS.md#m021--per-device-sessions-a-master-device-keeps-the-device-list-stated-limits) (the device list), [M023](../../../projects/multi-device-account/DECISIONS.md#m023--account-state-a-recovery-phrase-is-the-root-an-encrypted-account-locker-any-provider-can-hold) (the account locker), [M025](../../../projects/multi-device-account/DECISIONS.md#m025--lane-cards-told-per-device-a-lane-record-waits-for-its-senders-card) (lane cards), [M026](../../../projects/multi-device-account/DECISIONS.md#m026--the-main-device-keeps-the-list-keeping-the-card-signed-is-every-listed-devices) (keeping the card signed), [M027](../../../projects/multi-device-account/DECISIONS.md#m027--a-device-links-by-a-sealed-qr-handshake-the-seed-rides-sealed-each-device-its-own-dek) (linking a device)

This folder holds the capability's own docs and leaves with its code when the capability leaves pp-browser ([CR025](../../../projects/capability-repos/DECISIONS.md#cr025--documentation-lives-with-what-it-describes-pp-specs-public-holds-shared-contracts-vectors-and-cross-repo-programs), [CR005](../../../projects/capability-repos/DECISIONS.md#cr005--move-a-capability-only-when-a-second-app-needs-it)).
