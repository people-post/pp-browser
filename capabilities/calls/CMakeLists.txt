# The calls capability (projects/capability-repos CR003, CR020, CR022): 1:1 audio / video calls — the call vocabulary
# and stores, the call sounds (call_audio) and the session orchestration (feature/calls), on the media capability's
# engine and devices and the live session it shares with broadcast (capabilities/live, CR029 move 4: the media legs on
# the mesh, domain/call_media, are live's). Delivery carries its signaling; it never uses messaging. Its src/ mirrors
# the tree it came from ("lib/calls/…", "feature/calls/…"). Its targets link only what they name. Nothing of it builds
# headless (pp-node needs none of it; pp-call-probe is never headless).
pp_browser_capability(calls)
include(PpBrowserFeature)

if(NOT PP_BROWSER_HEADLESS)
  add_subdirectory(src/lib/calls)
  add_subdirectory(src/lib/call_audio)
  add_subdirectory(src/feature/calls)
endif()
