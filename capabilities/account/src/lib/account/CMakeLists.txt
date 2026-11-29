# The account-card locator (docs/contracts/ACCOUNT_CARD.md § Locator): the QR code and invite link that carry an
# Account ID, a nickname and the devices.
pp_browser_add_lib_library(pp_lib_account
  SOURCES
    ContactLocator.cpp
  PUBLIC_LIBS
    pp_lib_people
    pp_foundation_error
    pp_foundation_crypto)

if(PP_BROWSER_BUILD_TESTS)
  add_subdirectory(tests)
endif()
