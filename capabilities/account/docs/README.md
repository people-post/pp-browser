# account — capability docs

The identity and account workflows: what pp-browser does with people's data (keys, cards, contacts, devices, the locker
format stay people's, capability-repos [CR008](../../../projects/capability-repos/DECISIONS.md#cr008--identity-is-people-the-backend-client-is-net-pricing-is-part-of-messaging))
when it needs net and delivery. Our own account: the account locker — seal, publish, fetch, restore, the exported copy
(`AccountLockerWorkflow`) — and our profile icon (`OwnProfileIconSync`). Other people: contact refresh
(`ContactRefreshWorkflow`), card exchange (`ContactCardExchange`), contacts' profiles from the directory
(`ContactProfileRefresh`), the directory search (`PeopleSearch`, over the `PeopleSearchSources` port its holder fills),
and the account-card locator — the QR code and invite link (`ContactLocator`, [ACCOUNT_CARD § Locator](../../../docs/contracts/ACCOUNT_CARD.md#locator-qr-code-invite-link)).
A capability of its own by [CR029](../../../projects/capability-repos/DECISIONS.md#cr029--two-axes-audience-layers-and-planes-below-thin-products)
move 2c, below messaging.

**Paths** (under this folder; includes read as before, e.g. `"feature/account/…"`): [`src/lib/account/`](../src/lib/account/),
[`src/feature/account/`](../src/feature/account/). Its targets are in [`CMakeLists.txt`](../CMakeLists.txt) and its
folders' (`pp_lib_account`, `pp_feature_account`); its tests carry the CTest label `capability:account`.

**Not here (yet):** the conversations hub still builds these workflows and holds our account, devices and linking, the
locker's lifecycle, the registrations and the contacts' freshness; they come here in the next steps of move 2c, with
the account's registrations with providers ([profile-model PM014](../../../projects/profile-model/DECISIONS.md#pm014--providers-run-services-an-account-registers-once-per-provider)).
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
