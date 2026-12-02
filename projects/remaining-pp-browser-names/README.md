# Remaining `pp-browser` names — a question before release 1

Status: **proposal, nothing changed.** This note only asks whether the names
that still say `pp-browser` after the repo rename (#897) should be changed
before release 1, and which of them. No code is touched by this PR.

## Why ask now

#897 renamed the repository and the app target and kept the runtime
identifiers on purpose (`docs/ui/PRODUCT_BRANDING.md`: data dirs, log names,
protocol and crypto domains, bundle ids, entitlements, AUMID). That is a sound
default. The one thing that changes with time is cost: some of these can still
be changed cheaply while the installed base is test builds only, and cannot
realistically be changed once release 1 is out. So it seemed worth one explicit
decision rather than leaving it by default.

## What is left

Counted on `main` with `git grep -i -E 'pp[-_ ]?browser'`: about 2,080 lines in
about 620 tracked files, plus 20 paths with the name in the file name.

| # | What | Roughly | If renamed |
|---|---|---|---|
| 1 | Data identity: `kProductSlug` / `PP_BROWSER_PRODUCT_SLUG`, data and log dirs, iOS Keychain service, Android prefs and files dir | ~40 lines | An existing install opens an empty profile unless there is migration code. We found none in this repo. |
| 2 | OS / store identity: `dev.pp-browser.ios`, `dev.pp-browser.app`, Android `dev.pp_browser.app` (+ Java package dir), AUMID, entitlements, signing scripts, TestFlight workflow | ~60 lines | A different app to iOS / Android: no update path, new container, new push topic, App ID and profiles re-registered. |
| 3 | Wire / crypto / format strings: signing domains (`pp-browser:relay-envelope`, `:group-roster-*`, `:relay-id`, …), hash tags (`:group-stream-v1`), HKDF salts (`pp-browser-msg-v1`, `pp-browser-link-v1`), link and QR prefixes (`pp-browser-contact-v1:`), file magics | ~34 strings | Old and new builds stop verifying / decrypting / opening each other's data. Shared with pp-relay-apis and the pinned libraries. |
| 4 | Build system: `PP_BROWSER_*` options (~950 uses), `pp_browser_add_*` functions, `PpBrowser*.cmake`, Gradle `ppBrowser*`, workflow flags | large | No user effect. One atomic change across CMake, CI and scripts; every open branch conflicts. |
| 5 | Runtime env vars: `PP_BROWSER_CONFIG`, `_ORIGIN`, `_PIN`, `_LLM_MODEL`, … | ~10 names | No user effect if the old names stay as fallbacks; lab scripts and runbooks follow. |
| 6 | Source-only: include guards, comments, `pp_browser_*_test` program names, log tags | many | None. |
| 7 | Docs and prompts | ~660 lines | None, except that contract docs must keep matching (3). |

Not checked: whether the pinned libraries or pp-relay-apis read any of these
names (the desktop data-dir code lives in a pinned repo), the Windows installer
identity, and the Firebase package registration.

## Our reading, for what it is worth

- **(3) wire / crypto strings: leave as they are.** They are identifiers, not
  branding, and nobody sees them. Changing them buys nothing and breaks
  interop.
- **(1) and (2) are the real question,** and it is yours to decide. If the
  bundle ids and data dirs are ever going to say `pp-dude`, before release 1 is
  the cheapest moment — today's installs are dev and TestFlight builds. If they
  are meant to stay `pp-browser` for good, that is fine too; it would just be
  good to have it written down as the decision.
- **(4)–(7) are cosmetic.** We would not do them for their own sake. If you
  would like them done, we can take that on as one mechanical PR at a moment
  you pick, since it conflicts with every open branch.

## What we are asking

1. Should (1) data identity and (2) bundle ids change before release 1, stay
   for good, or is it too early to say?
2. If they should change: who owns it? It touches signing, TestFlight and the
   compatibility freeze (`docs/contracts/COMPATIBILITY.md`), so we assume you
   would rather drive it; we can help with the client-side migration and the
   compatibility probe.
3. Do you want (4)–(7) done at all?

If the answer is "leave everything as it is", this PR can simply be closed, or
merged as the record of that decision — whichever you prefer.
