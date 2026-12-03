include(PpBrowserCapability)
include(PpBrowserWarnings)
include(PpBrowserTesting)

# Dude's own static libraries. The include root is this tree's, and the public base is pp-cpp-core's
# pp_core_base (its headers are "core/…"). Core's pp_core_add_* helpers must not be used here: they
# publish core's src/ as the include root.
function(pp_browser_add_base_library target)
  cmake_parse_arguments(ARG "" "" "SOURCES;PUBLIC_LIBS;PRIVATE_LIBS" ${ARGN})
  add_library(${target} STATIC ${ARG_SOURCES})
  pp_browser_own_include_root(_pp_own_root)
  target_include_directories(${target} PUBLIC ${_pp_own_root})
  target_link_libraries(${target} PUBLIC pp_core_base ${ARG_PUBLIC_LIBS})
  if(ARG_PRIVATE_LIBS)
    target_link_libraries(${target} PRIVATE ${ARG_PRIVATE_LIBS})
  endif()
  pp_browser_apply_warnings(${target})
endfunction()

function(pp_browser_add_foundation_library target)
  pp_browser_add_base_library(${target} ${ARGN})
endfunction()

function(pp_browser_add_lib_library target)
  pp_browser_add_base_library(${target} ${ARGN})
endfunction()

function(pp_browser_add_base_folder_tests lib_target test_target)
  cmake_parse_arguments(ARG "" "" "EXTRA_SOURCES;PRIVATE_DEFINITIONS;LINK_LIBS" ${ARGN})
  if(NOT PP_BROWSER_BUILD_TESTS)
    return()
  endif()

  file(GLOB _test_sources CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/*_test.cpp")
  if(NOT _test_sources)
    return()
  endif()

  add_executable(${test_target} ${_test_sources} ${ARG_EXTRA_SOURCES})
  pp_browser_own_include_root(_pp_own_root)
  target_include_directories(${test_target} PRIVATE ${_pp_own_root})
  target_link_libraries(${test_target} PRIVATE
    GTest::gtest
    GTest::gtest_main
    ${lib_target}
    pp_core_base
    ${ARG_LINK_LIBS})
  if(ARG_PRIVATE_DEFINITIONS)
    target_compile_definitions(${test_target} PRIVATE ${ARG_PRIVATE_DEFINITIONS})
  endif()
  pp_browser_apply_warnings(${test_target})
  pp_browser_add_gtest(${test_target})
endfunction()

function(pp_browser_add_foundation_folder_tests lib_target test_target)
  pp_browser_add_base_folder_tests(${lib_target} ${test_target} ${ARGN})
endfunction()

function(pp_browser_add_lib_folder_tests lib_target test_target)
  pp_browser_add_base_folder_tests(${lib_target} ${test_target} ${ARGN})
endfunction()
