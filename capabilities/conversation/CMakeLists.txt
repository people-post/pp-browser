# The conversation capability (projects/capability-repos CR029 move 3): the audience layer messaging and calls share
# — the thread model and its store ports first (step 3a: Thread, the catalog, transcript, memory and sync ports, the
# full store seam), then membership, thread-bound keys and admission, the receive pipeline's conversation steps and
# calls' thread resolution. Its src/ mirrors the tree it came from ("common/thread/…"). It uses delivery (the records
# it carries: messages, channels, the session targets) and what is below it; messaging and calls build on it.
pp_browser_capability(conversation)

# Its common layer: the thread model and the store ports (CR024: the app's storage fills them), Thread's JSON.
add_library(pp_conversation_common STATIC
  src/common/thread/ThreadJson.cpp)
target_include_directories(pp_conversation_common PUBLIC ${PP_BROWSER_CAPABILITY_SRC})
target_link_libraries(pp_conversation_common PUBLIC pp_pbr_common pp_delivery_common)
pp_browser_apply_warnings(pp_conversation_common)

# Its store in memory sits on delivery's sessions, which headless configures do not build.
if(NOT PP_BROWSER_HEADLESS)
  add_subdirectory(src/lib/conversation)
endif()
