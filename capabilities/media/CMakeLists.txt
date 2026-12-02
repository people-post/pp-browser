# The media capability (projects/capability-repos CR023 step 2): the devices, hardware codecs and media engine every
# realtime feature runs on — calls, broadcast, voice messages, the QR scanner ([L016]: no control thread waits on
# them). Below all of those; on the base only. Its src/ mirrors the tree it came from ("lib/media/…").
pp_browser_capability(media)

# Its common layer (headers only): what the engine reports and what it is told to send at, for the features that
# turn them into their own terms (calls: call quality, adaptation); the packet it sends and receives and the engine as
# a live session drives it (IMediaSessionEngine, live-sessions S3), which its lib adapts the engine to — so live's
# engine needs none of the GUI-only engine.
add_library(pp_media_common INTERFACE)
target_include_directories(pp_media_common INTERFACE ${PP_BROWSER_CAPABILITY_SRC})
target_link_libraries(pp_media_common INTERFACE pp_pbr_common)

# SDL3 devices and the platform codecs: GUI configures only.
if(NOT PP_BROWSER_HEADLESS)
  add_subdirectory(src/lib/media)
endif()
