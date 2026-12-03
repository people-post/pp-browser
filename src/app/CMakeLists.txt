if(PP_BROWSER_HEADLESS)
  pp_configure_status("Headless configure complete (pp-node only)")
  if(NOT PP_BROWSER_IS_MOBILE)
    # pp-node's own folder (CR028), built where it always was (build/src/app/node).
    add_subdirectory(${PP_NODE_DIR}/apps/node ${CMAKE_BINARY_DIR}/src/app/node)
  endif()
  return()
endif()

set(PP_BROWSER_APP_SOURCES
  main.cpp
  Application.cpp
  Bootstrap.cpp
  CrashReportUpload.cpp
  ConfigApplyBridge.cpp
  ContactsShellBridge.cpp
  ChatShellBridge.cpp
  PeoplePickerShellBridge.cpp
  StorageManagerBridge.cpp
)
# Media's host ports (lib/media/MediaHost.h): the activity's audio and device work on Android, nothing elsewhere.
if(PP_BROWSER_IS_ANDROID)
  list(APPEND PP_BROWSER_APP_SOURCES MediaHost_Android.cpp)
else()
  list(APPEND PP_BROWSER_APP_SOURCES MediaHost_Default.cpp)
endif()

include(PpBrowserWarnings)

if(ANDROID)
  add_library(${PP_BROWSER_APP_TARGET} SHARED ${PP_BROWSER_APP_SOURCES})
  set_target_properties(${PP_BROWSER_APP_TARGET} PROPERTIES OUTPUT_NAME main)
else()
  add_executable(${PP_BROWSER_APP_TARGET} ${PP_BROWSER_APP_SOURCES})
endif()
pp_browser_apply_warnings(${PP_BROWSER_APP_TARGET})

set(_pp_browser_compile_defs UI_STATIC_LIB)
if(PP_BROWSER_PACKAGED_BUILD OR PP_BROWSER_IS_MOBILE)
  list(APPEND _pp_browser_compile_defs PP_BROWSER_PACKAGED_BUILD=1)
elseif(NOT PP_BROWSER_IS_MOBILE)
  list(APPEND _pp_browser_compile_defs PP_BROWSER_ASSETS_DIR="${CMAKE_SOURCE_DIR}/assets")
endif()

if(NOT "${PP_DEV_MASCOT_DATE}" STREQUAL "")
  list(APPEND _pp_browser_compile_defs PP_DEV_MASCOT_DATE="${PP_DEV_MASCOT_DATE}") # test builds only (CMakeLists.txt)
endif()
if(NOT "${PP_DEV_MASCOT_PACK}" STREQUAL "")
  list(APPEND _pp_browser_compile_defs PP_DEV_MASCOT_PACK="${PP_DEV_MASCOT_PACK}") # test builds only (CMakeLists.txt)
endif()

target_compile_definitions(${PP_BROWSER_APP_TARGET} PRIVATE ${_pp_browser_compile_defs})

if(WIN32)
  set_target_properties(${PP_BROWSER_APP_TARGET} PROPERTIES WIN32_EXECUTABLE TRUE)
  target_sources(${PP_BROWSER_APP_TARGET} PRIVATE
    ${CMAKE_SOURCE_DIR}/assets/branding/app-icon.rc)
endif()

if(PP_BROWSER_IS_IOS)
  include(IosBundle)
  pp_browser_configure_ios_app(${PP_BROWSER_APP_TARGET})
elseif(APPLE AND PP_BROWSER_PACKAGED_BUILD)
  set(_macos_info_plist "${CMAKE_SOURCE_DIR}/packaging/macos/Info.plist")
  if(NOT EXISTS "${_macos_info_plist}")
    message(FATAL_ERROR "Missing macOS Info.plist: ${_macos_info_plist}")
  endif()
  # OUTPUT_NAME must match CFBundleExecutable / on-disk PP.app (not target name pp-dude).
  # Without it, install creates pp-dude.app plus an assets-only PP.app that codesign rejects.
  set_target_properties(${PP_BROWSER_APP_TARGET} PROPERTIES
    MACOSX_BUNDLE TRUE
    OUTPUT_NAME "${PP_BROWSER_PRODUCT_NAME}"
    MACOSX_BUNDLE_INFO_PLIST "${_macos_info_plist}"
    MACOSX_BUNDLE_GUI_IDENTIFIER "dev.pp-browser.app"
    MACOSX_BUNDLE_BUNDLE_NAME "${PP_BROWSER_PRODUCT_NAME}"
    MACOSX_BUNDLE_ICON_FILE app-icon.png
    MACOSX_BUNDLE_BUNDLE_VERSION "${PP_BROWSER_RELEASE_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PP_BROWSER_RELEASE_VERSION}"
  )
  set_source_files_properties(${CMAKE_SOURCE_DIR}/assets/branding/app-icon.png PROPERTIES
    MACOSX_PACKAGE_LOCATION Resources)
  target_sources(${PP_BROWSER_APP_TARGET} PRIVATE
    ${CMAKE_SOURCE_DIR}/assets/branding/app-icon.png)
  # The local-network permission text in the system language (InfoPlist.strings per .lproj).
  foreach(_lproj en zh-Hans zh-Hant)
    set(_strings "${CMAKE_SOURCE_DIR}/packaging/macos/${_lproj}.lproj/InfoPlist.strings")
    set_source_files_properties(${_strings} PROPERTIES MACOSX_PACKAGE_LOCATION Resources/${_lproj}.lproj)
    target_sources(${PP_BROWSER_APP_TARGET} PRIVATE ${_strings})
  endforeach()
endif()

target_include_directories(${PP_BROWSER_APP_TARGET} PRIVATE
  ${CMAKE_SOURCE_DIR}/src
  ${PP_LIB_UI_ROOT}/src/font/harfbuzz
)

target_link_libraries(${PP_BROWSER_APP_TARGET} PRIVATE
  pp_gui
  pp_feature
  pp_base
  pp_pbr_common
  pp_lib_ui
  pp_mesh
  ui::core
  CURL::libcurl
  Threads::Threads
)

option(PPBROWSER_ENABLE_DEBUGGER "Link RmlUi debugger" ${PPBROWSER_ENABLE_DEBUGGER_DEFAULT})
option(PPBROWSER_LOCAL_LLM "Enable local LLM backend (not implemented)" OFF)
if(PPBROWSER_LOCAL_LLM)
  message(STATUS "PPBROWSER_LOCAL_LLM requested; implementation deferred")
endif()
if(PPBROWSER_ENABLE_DEBUGGER)
  target_link_libraries(${PP_BROWSER_APP_TARGET} PRIVATE ui::debugger)
  target_compile_definitions(${PP_BROWSER_APP_TARGET} PRIVATE PPBROWSER_ENABLE_DEBUGGER=1)
endif()

if(NOT PP_BROWSER_IS_MOBILE)
  pp_configure_status("Configure step complete")

  if(APPLE AND PP_BROWSER_PACKAGED_BUILD)
    install(TARGETS ${PP_BROWSER_APP_TARGET} BUNDLE DESTINATION .)
    install(DIRECTORY ${CMAKE_SOURCE_DIR}/assets/ DESTINATION ${PP_BROWSER_PRODUCT_NAME}.app/Contents/Resources/assets
            PATTERN "demo" EXCLUDE)
  elseif(WIN32 AND PP_BROWSER_PACKAGED_BUILD)
    install(TARGETS ${PP_BROWSER_APP_TARGET} RUNTIME DESTINATION .)
    install(DIRECTORY ${CMAKE_SOURCE_DIR}/assets/ DESTINATION assets
            PATTERN "demo" EXCLUDE)
  else()
    install(TARGETS ${PP_BROWSER_APP_TARGET} RUNTIME DESTINATION bin)
    install(DIRECTORY ${CMAKE_SOURCE_DIR}/assets/ DESTINATION share/pp-browser/assets
            PATTERN "demo" EXCLUDE)
  endif()

  if(PP_BROWSER_PACKAGED_BUILD AND (APPLE OR WIN32))
    include(CPackOptions)
  endif()
elseif(PP_BROWSER_IS_IOS)
  pp_configure_status("iOS target: install with cmake --install (see docs/ops/IOS_BUILD.md)")
else()
  pp_configure_status("Mobile target: skipping host tests and desktop install rules")
endif()

# Alias for scripts/docs that refer to pp-dude on all platforms.
if(ANDROID AND NOT TARGET ${PP_BROWSER_DIST_NAME})
  add_library(${PP_BROWSER_DIST_NAME} ALIAS main)
endif()

if(NOT PP_BROWSER_IS_MOBILE)
  # pp-node's own folder (CR028), built where it always was (build/src/app/node); the app's probes beside it.
  add_subdirectory(${PP_NODE_DIR}/apps/node ${CMAKE_BINARY_DIR}/src/app/node)
  add_subdirectory(probes)
endif()
