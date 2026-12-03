# The live capability (projects/capability-repos CR029 move 4): the live plane's media session that calls and broadcast
# share, above media and below both products (it never uses the conversation). One shared vocabulary and seat, each
# product's workflow on top (media-client-layers L001, L002: mechanism only, no base class). Step 4a brought the media
# session's shared parts from calls: the leg's health and wire names, the relay stream a publisher sends on, the media
# sessions' owner (common/media), and the media key wrapped for one peer (lib/live: MediaKeyWrap). Step 4b, the media
# legs: the direct leg's vocabulary, decisions and control codec (lib/live: CallMediaSession*, CallMediaBundleLogic,
# CallMediaControlCodec) and the legs on the mesh (domain/call_media). Step 4c, the pure session logic (lib/live: the
# seat, mobility and the path policy, adaptation, the planners' decisions, the leg's errors, the hop's key ring). Step
# 4d, the roles and the seat they ask a media relay for (lib/live: LiveSession; on the mesh, domain/call_media:
# LiveRelayAttach). Live-sessions S3: its feature level (feature/live), the live-session engine the products compose.
# Its src/ mirrors the tree it came from ("common/media/…", "lib/live/…", "domain/call_media/…", "feature/live/…"). Its
# targets link only what they name. All of it builds headless too: it needs only the base, media's common layer, the
# mesh and Amp.
pp_browser_capability(live)
include(PpBrowserFeature)

# Its common layer: the media leg's health and wire names, the relay stream id, the media sessions' owner — shared by
# calls, broadcast and the app.
add_library(pp_live_common STATIC
  src/common/media/CallMediaHealth.cpp)
target_include_directories(pp_live_common PUBLIC ${PP_BROWSER_CAPABILITY_SRC})
target_link_libraries(pp_live_common PUBLIC pp_pbr_common pp_media_common)
pp_browser_apply_warnings(pp_live_common)

add_subdirectory(src/lib/live)
add_subdirectory(src/domain/call_media)
add_subdirectory(src/feature/live)
