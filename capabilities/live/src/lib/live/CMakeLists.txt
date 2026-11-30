# The live session's lib (CR029 move 4). Step 4a: a media key wrapped for one peer under a pairwise session key
# (MediaKeyWrap, from calls; broadcast's join ticket wraps its show key so). On the base's crypto only, so headless
# configures build it too.
pp_browser_add_lib_library(pp_lib_live
  SOURCES
    MediaKeyWrap.cpp
  PUBLIC_LIBS
    pp_live_common
    pp_foundation_error
    pp_foundation_crypto
    sodium)

if(PP_BROWSER_BUILD_TESTS)
  add_subdirectory(tests)
endif()
