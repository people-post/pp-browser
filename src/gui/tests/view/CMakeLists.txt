# The view tests: they link pp_gui_view alone (no feature layer, no capabilities beyond what pp_lib_ui carries).
# A test that needs the feature layer belongs in ../ (pp_browser_gui_test); see scripts/check/check_gui_view_includes.py.
include(PpBrowserTesting)
file(GLOB _view_test_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*_test.cpp")

add_executable(pp_browser_gui_view_test ${_view_test_sources})
pp_browser_own_include_root(_pp_own_root)
target_include_directories(pp_browser_gui_view_test PRIVATE ${_pp_own_root})
target_link_libraries(pp_browser_gui_view_test PRIVATE
  GTest::gtest
  GTest::gtest_main
  pp_gui_view
  pp_core_base)
target_compile_definitions(pp_browser_gui_view_test PRIVATE
  PP_BROWSER_ASSETS_DIR="${CMAKE_SOURCE_DIR}/assets"
  PP_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
  PP_CPP_CORE_SOURCE_DIR="${PP_CPP_CORE_DIR}") # source pins of core's files (cmake/PpCore.cmake)

include(pp_lib_rmlui)
pp_browser_link_rmlui_core(pp_browser_gui_view_test)

pp_browser_apply_warnings(pp_browser_gui_view_test)
pp_browser_add_gtest(pp_browser_gui_view_test)

# Keeps the pp_gui_view sources and these tests from reaching lib/, domain/ or feature/ through an include chain.
find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
  add_test(NAME gui_view_includes
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/check/check_gui_view_includes.py)
else()
  message(WARNING "No Python 3 interpreter: the gui_view_includes check (scripts/check/check_gui_view_includes.py) is not registered with ctest.")
endif()
