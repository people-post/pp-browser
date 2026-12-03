# The account and contact workflows (CR029 move 2c): our own account (OwnAccount: our card, devices and linking, the
# locker and a restore, our profile), its locker (AccountLockerWorkflow) and profile icon (OwnProfileIconSync); the
# people we know (KnownPeople: contacts and the peers whose cards we hold, kept fresh), their cards and profiles
# (ContactRefreshWorkflow, ContactCardExchange, ContactProfileRefresh) and the directory search (PeopleSearch); the
# account's registrations with providers (ProviderRegistrations, profile-model PM014: today at our relays, which ask it
# through delivery's AccountRegistrations). The conversations hub owns them and fills their ports.
pp_browser_add_feature_library(pp_feature_account
  SOURCES
    AccountLockerWorkflow.cpp
    ContactCardExchange.cpp
    ContactProfileRefresh.cpp
    ContactRefreshWorkflow.cpp
    KnownPeople.cpp
    OwnAccount.cpp
    OwnProfileIconSync.cpp
    PeopleSearch.cpp
    ProviderRegistrations.cpp
  PUBLIC_LIBS
    pp_lib_account
    pp_feature_delivery
    pp_core_net_registration
    pp_delivery_common
    pp_core_people_peers
    pp_core_net
    pp_core_people
    pp_core_crypto
    pp_core_error
    pp_core_runtime
    pp_core_runtime_app
    CURL::libcurl)

if(PP_BROWSER_BUILD_TESTS)
  add_subdirectory(tests)
endif()
