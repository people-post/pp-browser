# The conversation's lib (CR029 move 3). Step 3a moved the thread model and its ports (common/thread) only; what
# is here so far is its store in memory for tests: threads and peer sessions over shared rows, as the app's SQLite
# stores keep them (CR024).
if(PP_BROWSER_BUILD_TESTS)
  # Test binaries only, never linked into the app.
  pp_browser_add_lib_library(pp_lib_conversation_testing
    SOURCES
      testing/InMemoryConversationStore.cpp
    PUBLIC_LIBS
      pp_conversation_common
      pp_lib_delivery)
  add_subdirectory(tests)
endif()
