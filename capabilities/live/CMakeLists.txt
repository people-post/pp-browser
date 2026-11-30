# The live capability (projects/capability-repos CR029 move 4): the live plane's media session that calls and broadcast
# share, above media and below both products (it never uses the conversation). One shared vocabulary and seat, each
# product's workflow on top (media-client-layers L001, L002: mechanism only, no base class). Step 4a brought the media
# session's shared parts from calls: the leg's health and wire names, the relay stream a publisher sends on, the media
# sessions' owner (common/media), and the media key wrapped for one peer (lib/live: MediaKeyWrap). Its src/ mirrors
# the tree it came from ("common/media/…", "lib/live/…"). Its targets link only what they name.
pp_browser_capability(live)

# Its common layer: the media leg's health and wire names, the relay stream id, the media sessions' owner — shared by
# calls, broadcast and the app. Headless too: pp-call-probe links the media legs, which use it.
add_library(pp_live_common STATIC
  src/common/media/CallMediaHealth.cpp)
target_include_directories(pp_live_common PUBLIC ${PP_BROWSER_CAPABILITY_SRC})
target_link_libraries(pp_live_common PUBLIC pp_pbr_common pp_media_common)
pp_browser_apply_warnings(pp_live_common)

add_subdirectory(src/lib/live)
