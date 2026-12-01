# The conversation capability (projects/capability-repos CR029 move 3): the audience layer messaging and calls share
# — the thread model and its store ports first (step 3a: Thread, the catalog, transcript, memory and sync ports, the
# full store seam), then the groups' membership (step 3b: lib/conversation, feature/conversation), the thread-bound
# keys and admission (step 3c: the key coordinators and IThreadKeyState; relay grant peers, the stranger hold), the
# receive pipeline's conversation steps (step 3d: the ingest classifier, the membership step, the timeline step, the
# direct and group bodies), then calls' thread resolution (step 3e: a live session's conversation reads). Its src/ mirrors the tree it came from ("common/thread/…", "lib/conversation/…",
# "feature/conversation/…"). It uses delivery (the records it carries: messages, channels, the session targets; the
# pairwise sessions its keys ride) and what is below it; messaging and calls build on it.
pp_browser_capability(conversation)
include(PpBrowserFeature)

# Its common layer: the thread model and the store ports (CR024: the app's storage fills them), Thread's JSON.
add_library(pp_conversation_common STATIC
  src/common/thread/ThreadJson.cpp)
target_include_directories(pp_conversation_common PUBLIC ${PP_BROWSER_CAPABILITY_SRC})
target_link_libraries(pp_conversation_common PUBLIC pp_pbr_common pp_delivery_common)
pp_browser_apply_warnings(pp_conversation_common)

# Membership and its store in memory sit on delivery's sessions, which headless configures do not build.
if(NOT PP_BROWSER_HEADLESS)
  add_subdirectory(src/lib/conversation)
  # Its feature level: the groups' membership workflows (step 3b); the conversations hub owns them.
  add_subdirectory(src/feature/conversation)
endif()
