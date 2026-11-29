# The account capability (projects/capability-repos CR029 move 2c): the identity and account workflows over people's
# data (CR008: keys, cards, contacts, devices and the locker format stay people's) that need net and delivery — the
# account locker, contact refresh, card exchange, profile icons, people search, the account-card locator (QR / invite
# link). Its src/ mirrors the tree it came from ("lib/account/…", "feature/account/…"). It uses delivery, content and
# what is below them; messaging builds on it.
pp_browser_capability(account)
include(PpBrowserFeature)

# Its workflows run in the app's profile (the conversations hub composes them), which headless configures do not build.
if(NOT PP_BROWSER_HEADLESS)
  add_subdirectory(src/lib/account)
  add_subdirectory(src/feature/account)
endif()
