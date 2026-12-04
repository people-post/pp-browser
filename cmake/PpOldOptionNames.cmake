# The old names of the shared build options and variables (pp-specs cpp-source-layout CS011), set from the new ones for
# one release: a branch from before the rename that reads, say, PP_BROWSER_IS_ANDROID still gets the value instead of
# an empty one. New code uses PP_<name>: scripts/check/check_option_names.py refuses the old names everywhere but here.
# Included where the roots have declared every option (twice in the root: before the mascot date check and before
# src/), so later reads see them. The old names given on the command line go to the new ones in CompilerCache.cmake.
# Goes with the old names, in the release after this one.
foreach(_pp_name IN ITEMS
    BUILD_TESTS HEADLESS VERSION RELEASE_VERSION COMPILER_CACHE WARNINGS_AS_ERRORS DESKTOP_OS IS_MOBILE IS_IOS IS_ANDROID
    MOBILE DEV_PIN CAPABILITY_SRC PACKAGED_BUILD APP_TARGET MACOS_DEPLOYMENT_TARGET UI_DEMO WITH_LEDGER)
  if(DEFINED PP_${_pp_name})
    set(PP_BROWSER_${_pp_name} "${PP_${_pp_name}}")
  endif()
endforeach()
