# Call vocabulary, control codec, session and media-key stores, and the call's pure hop / migration logic (the seat,
# path policy and planners' decisions are live's lib/live). Messaging carries call control without knowing it
# (docs/architecture/CALLS.md).
pp_browser_add_lib_library(pp_lib_calls
  SOURCES
    CallControlCodec.cpp
    CallControlGate.cpp
    CallControlFamily.cpp
    CallGuests.cpp
    CallHopAttachLogic.cpp
    CallHopJoinLogic.cpp
    CallHopPlan.cpp
    CallLifecycleTypes.cpp
    CallLiveSignalWire.cpp
    CallMediaErrorText.cpp
    CallMediaKeyExchange.cpp
    ICallMediaKeyStore.cpp
    CallScreen.cpp
    CallSessionLogic.cpp
    CallSessionQueries.cpp
    CallSummaryLogic.cpp
    CallTypes.cpp
    LiveCall.cpp
    PeerCapsLogic.cpp
    SoftMigrateLogic.cpp
  PUBLIC_LIBS
    pp_live_common
    pp_lib_live
    pp_media_common
    pp_delivery_common
    pp_conversation_common
    pp_lib_pricing
    pp_core_error
    pp_core_crypto
    sodium)

if(PP_BROWSER_BUILD_TESTS)
  # Calls' stores in memory (sessions, media keys): test binaries only, never linked into the app.
  pp_browser_add_lib_library(pp_lib_calls_testing
    SOURCES
      testing/InMemoryCallStores.cpp
    PUBLIC_LIBS
      pp_lib_calls)
  pp_add_test_subdirectory(tests)
endif()
