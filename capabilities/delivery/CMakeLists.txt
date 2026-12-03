# The delivery capability (projects/capability-repos CR020, CR022): pairwise and public E2E sessions, envelopes and
# their codecs, the control lane, the outbox, the relay's message client, a received envelope's sender check and copy
# (CR029 move 3, step 3d), and the records they carry (messages, channels, a direct chat's target) with the narrow
# ports it keeps them through (the threads are the conversation's, CR029 move 3). Messaging and realtime both ride it.
# Its src/ mirrors the tree it came from ("lib/delivery/…", "common/chat/…"). It uses people, net and the base below
# them.
pp_browser_capability(delivery)
include(PpBrowserFeature)

# Its common layer: the records and their DTOs (chat payloads, relay envelopes, the message rows and chat targets ports).
add_library(pp_delivery_common STATIC
  src/common/chat/ChatPayloadTypes.cpp
  src/common/chat/MessagingJson.cpp
  src/common/chat/RelayStreamKey.cpp
  src/common/chat/SystemControl.cpp)
target_include_directories(pp_delivery_common PUBLIC ${PP_BROWSER_CAPABILITY_SRC})
target_link_libraries(pp_delivery_common PUBLIC pp_core_base pp_core_people_types pp_content_common)
pp_browser_apply_warnings(pp_delivery_common)
if(PP_BROWSER_BUILD_TESTS)
  add_subdirectory(src/common/chat/tests)
endif()

# Sessions, envelopes and the relay client keep state in the profile's SQLite, which headless configures do not build.
if(NOT PP_BROWSER_HEADLESS)
  add_subdirectory(src/lib/delivery)
  add_subdirectory(src/domain/delivery)
  # Its feature level (CR029 move 2b): the records plane's runtime that messaging's hub composed.
  add_subdirectory(src/feature/delivery)
endif()
