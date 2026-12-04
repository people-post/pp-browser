# The capabilities on their own, without the app (projects/capability-repos CR023 step 4): a configure of chosen
# capability folders and what is below them (pp-cpp-core's five from its pin, CR027), with the pin list's libraries
# (cmake/PpPins.cmake) and third_party/. pp-browser's own configure does not read this file: the app adds each folder
# from src/CMakeLists.txt.
#
#   cmake -S capabilities -B build-calls -DPP_CAPABILITIES=calls
#   cmake --build build-calls --target pp_capability_calls_tests   # calls' tests (and what they link); or everything
#   ctest --test-dir build-calls -L '^capability:calls$'
#   cmake -S capabilities -B build-live -DPP_CAPABILITIES=live -DPP_BROWSER_HEADLESS=ON   # live alone, headless (LS005)
#
# Linux (CI's capabilities job) and macOS desktop. Windows and the phones build capabilities through the app.
cmake_minimum_required(VERSION 3.24)

get_filename_component(_pp_root "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
list(APPEND CMAKE_MODULE_PATH "${_pp_root}/cmake")
include(CompilerCache)
pp_browser_configure_compiler_cache()

if(CMAKE_HOST_APPLE AND NOT CMAKE_SYSTEM_NAME MATCHES "iOS|Android")
  set(PP_BROWSER_MACOS_DEPLOYMENT_TARGET "14.0" CACHE STRING "Minimum macOS version (CMAKE_OSX_DEPLOYMENT_TARGET)")
  if(NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "${PP_BROWSER_MACOS_DEPLOYMENT_TARGET}" CACHE STRING
      "Minimum macOS version for linked binaries" FORCE)
  endif()
  project(pp-capabilities LANGUAGES CXX C OBJCXX)
else()
  project(pp-capabilities LANGUAGES CXX C)
endif()
if(WIN32 OR CMAKE_SYSTEM_NAME MATCHES "iOS|Android")
  message(FATAL_ERROR "A standalone capabilities build is for Linux and macOS: build ${CMAKE_SYSTEM_NAME} "
                      "through the app")
endif()

set(PP_APP_ROOT "${_pp_root}") # the assets, relay certificates and commit the product capability reads
set(PP_CAPABILITIES_DEFAULT "calls")
include(PpPins)
include(PpCore) # pp-cpp-core: base, product, people, net, node and cmake/PpCapabilitiesRoot.cmake
include(PpBrowserCapabilities)
include(PpCapabilitiesRoot)
# The namespace pbr bridge (compat/common/PbrCompat.h), as src/CMakeLists.txt gives it to the full build.
target_include_directories(pp_core_base PUBLIC "${PP_APP_ROOT}/compat")
include(PpBrowserHelpers)
foreach(_pp_cap IN LISTS PP_CAPABILITY_ORDER_EXTRA)
  if(_pp_cap IN_LIST PP_CAPABILITIES_BUILT)
    add_subdirectory(${PP_CAPABILITIES_DIR}/${_pp_cap} ${CMAKE_BINARY_DIR}/capabilities/${_pp_cap})
  endif()
endforeach()
# pp-cpp-core made pp_capability_<name>_tests for every capability before these folders were added, so dude's tests
# join their capability's target here (the capabilities CI job builds and runs two: calls, and live headless).
if(PP_BROWSER_BUILD_TESTS)
  foreach(_pp_cap IN LISTS PP_CAPABILITY_ORDER_EXTRA)
    get_property(_pp_tests GLOBAL PROPERTY PP_BROWSER_CAPABILITY_TESTS_${_pp_cap})
    if(_pp_tests AND TARGET pp_capability_${_pp_cap}_tests)
      add_dependencies(pp_capability_${_pp_cap}_tests ${_pp_tests})
    endif()
  endforeach()
endif()
