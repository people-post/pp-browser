# Dude's own capability folders (capabilities/<name>/). Core's modules use pp_core_capability and never this
# include root: a helper below reads PP_BROWSER_CAPABILITY_SRC at the moment it creates a target.
include(PpCoreCapability) # PP_CORE_ROOT, for the test helper's private_tmp.sh

macro(pp_browser_capability name)
  set(PP_BROWSER_CAPABILITY ${name})
  set(PP_BROWSER_CAPABILITY_SRC ${CMAKE_CURRENT_SOURCE_DIR}/src)
endmacro()

# A capability's src/, or the app's src/ for a target under src/.
macro(pp_browser_own_include_root out)
  if(PP_BROWSER_CAPABILITY_SRC)
    set(${out} ${PP_BROWSER_CAPABILITY_SRC})
  elseif(DEFINED PP_APP_ROOT)
    set(${out} ${PP_APP_ROOT}/src)
  else()
    set(${out} ${CMAKE_SOURCE_DIR}/src)
  endif()
endmacro()
