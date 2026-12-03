pp_browser_add_feature_folder_tests(
  pp_gui
  pp_browser_gui_test
  LINK_LIBS pp_core_net_testing
  PRIVATE_DEFINITIONS
    PP_BROWSER_ASSETS_DIR="${CMAKE_SOURCE_DIR}/assets"
    PP_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    PP_CPP_CORE_SOURCE_DIR="${PP_CPP_CORE_DIR}") # source pins of core's files (cmake/PpCore.cmake)

include(pp_lib_rmlui)
pp_browser_link_rmlui_core(pp_browser_gui_test)

# mascot_pack_test.cpp runs scripts/mascot/pack_mascot.py, which checks with the app's own rules through this command.
if(TARGET pp_mascot_pack_check)
  add_dependencies(pp_browser_gui_test pp_mascot_pack_check)
  target_compile_definitions(pp_browser_gui_test PRIVATE PP_MASCOT_PACK_CHECK="$<TARGET_FILE:pp_mascot_pack_check>")
endif()

# font_weights_test.cpp uses the HarfBuzz font engine the app uses (and looks at its glyphs).
target_include_directories(pp_browser_gui_test PRIVATE ${PP_LIB_UI_ROOT}/src ${PP_LIB_UI_ROOT}/src/font/harfbuzz)

# settings_run_logs_test.cpp gunzips the "Send run logs" archive with zlib directly: the vendored one, not a system header.
target_link_libraries(pp_browser_gui_test PRIVATE ZLIB::ZLIB)

add_subdirectory(view)
