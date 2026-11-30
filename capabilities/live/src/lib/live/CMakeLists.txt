# The live session's lib (CR029 move 4). Step 4a: a media key wrapped for one peer under a pairwise session key
# (MediaKeyWrap, from calls; broadcast's join ticket wraps its show key so). Step 4b, from calls: the direct media
# leg's vocabulary (CallMediaSessionTypes), its pure decisions (CallMediaSessionLogic, CallMediaBundleLogic) and its
# control channel's wire messages (CallMediaControlCodec), which domain/call_media runs. On the base only, so headless
# configures build it too.
pp_browser_add_lib_library(pp_lib_live
  SOURCES
    CallMediaBundleLogic.cpp
    CallMediaControlCodec.cpp
    CallMediaSessionLogic.cpp
    MediaKeyWrap.cpp
  PUBLIC_LIBS
    pp_live_common
    pp_foundation_error
    pp_foundation_crypto
    sodium)

if(PP_BROWSER_BUILD_TESTS)
  add_subdirectory(tests)
endif()
