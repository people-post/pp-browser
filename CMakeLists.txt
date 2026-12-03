cmake_minimum_required(VERSION 3.24)

list(APPEND CMAKE_MODULE_PATH
  "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
# This app's root: its assets, its relays' certificates, its commit (capabilities/product reads them; CR027).
set(PP_APP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
include(CompilerCache)
pp_browser_configure_compiler_cache()

# App release 1 is 1.1.0 (release-compatibility RC024). A release build passes both from its tag (release.yml).
set(PP_BROWSER_VERSION "1.1.0" CACHE STRING "Numeric application version for CMake project()")
set(PP_BROWSER_RELEASE_VERSION "" CACHE STRING "Full release version (e.g. 1.1.0); empty: PP_BROWSER_VERSION")
if(PP_BROWSER_RELEASE_VERSION STREQUAL "")
  set(PP_BROWSER_RELEASE_VERSION "${PP_BROWSER_VERSION}")
endif()

# iOS deployment target must be set before project(): Ninja/clang use
# CMAKE_OSX_DEPLOYMENT_TARGET for -mios-version-min / LC_BUILD_VERSION.minos.
# XCODE_ATTRIBUTE_IPHONEOS_DEPLOYMENT_TARGET alone only affects -G Xcode.
if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
  set(PP_BROWSER_IOS_DEPLOYMENT_TARGET "15.0" CACHE STRING
    "Minimum iOS version (IPHONEOS_DEPLOYMENT_TARGET / CMAKE_OSX_DEPLOYMENT_TARGET)")
  if(NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "${PP_BROWSER_IOS_DEPLOYMENT_TARGET}" CACHE STRING
      "Minimum iOS version for linked binaries" FORCE)
  endif()
endif()

# macOS desktop: pin the minimum macOS before project() too. Unpinned, clang targets the build machine's own
# version, so a newer CI runner (macos-15) would quietly raise what PP.app needs. 14.0 is what the macos-14
# runners built for.
if(CMAKE_HOST_APPLE AND NOT CMAKE_SYSTEM_NAME STREQUAL "iOS" AND NOT CMAKE_SYSTEM_NAME STREQUAL "Android")
  set(PP_BROWSER_MACOS_DEPLOYMENT_TARGET "14.0" CACHE STRING "Minimum macOS version (CMAKE_OSX_DEPLOYMENT_TARGET)")
  if(NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "${PP_BROWSER_MACOS_DEPLOYMENT_TARGET}" CACHE STRING
      "Minimum macOS version for linked binaries" FORCE)
  endif()
endif()

if(WIN32)
  # libp2p deps (Boost MASM, BoringSSL NASM) require these for Ninja + MSVC.
  # Generic ASM must also be declared here: vendored libpng does
  # project(... LANGUAGES C ASM) from a subdirectory, which leaves
  # CMAKE_ASM_COMPILE_OBJECT unset at generate time (same class of bug as OBJCXX).
  #
  # Do not let generic ASM claim `.asm`: CMake's extension→language map is
  # last-wins, and ASM defaults include `asm`. That steals BoringSSL NASM
  # sources so fipsmodule objects are never built and linking crypto.lib
  # fails with LNK1181 (missing *.asm.obj). libpng only needs `.S` on ARM.
  set(CMAKE_ASM_SOURCE_FILE_EXTENSIONS "s;S")
  # ASM_NASM last so `.asm` maps to NASM until Boost re-enables ASM_MASM.
  project(pp-dude VERSION ${PP_BROWSER_VERSION} LANGUAGES CXX C ASM_MASM ASM ASM_NASM)
  if(NOT CMAKE_ASM_COMPILE_OBJECT)
    # There is no Compiler/MSVC-ASM.cmake; install a cl-compatible stub.
    # libpng's amd64 path uses C SSE2 intrinsics only (no .S sources).
    set(CMAKE_ASM_COMPILE_OBJECT
        "<CMAKE_C_COMPILER> <DEFINES> <INCLUDES> <FLAGS> /c /Fo<OBJECT> <SOURCE>")
  endif()
  # CMP0091 applies CMAKE_MSVC_RUNTIME_LIBRARY to every language. Generic ASM
  # has no Compiler/MSVC-ASM.cmake mapping, so generate fails with
  # "MSVC_RUNTIME_LIBRARY value 'MultiThreadedDLL' not known for this ASM
  # compiler" (e.g. BoringSSL). Empty options match Boost's ARMASM stub.
  foreach(_rt MultiThreaded MultiThreadedDLL MultiThreadedDebug MultiThreadedDebugDLL)
    set(CMAKE_ASM_COMPILE_OPTIONS_MSVC_RUNTIME_LIBRARY_${_rt} "")
  endforeach()
  unset(_rt)
elseif(APPLE AND NOT CMAKE_SYSTEM_NAME STREQUAL "iOS" AND NOT CMAKE_SYSTEM_NAME STREQUAL "Android")
  # Desktop macOS needs OBJCXX for .mm sources (e.g. LocalNotifier_Darwin.mm).
  # enable_language(OBJCXX) from a subdirectory leaves CMAKE_OBJCXX_COMPILE_OBJECT
  # unset at generate time under CMake 4.x.
  # APPLE is pre-set from the host before project(), so an Android cross build
  # on a Mac host must be excluded explicitly (the NDK clang has no OBJCXX).
  project(pp-dude VERSION ${PP_BROWSER_VERSION} LANGUAGES CXX C OBJCXX)
else()
  project(pp-dude VERSION ${PP_BROWSER_VERSION} LANGUAGES CXX C)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(MSVC)
  # Keep vendored static libs and pp-dude on the MSVC default (/MD) CRT.
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL"
    CACHE STRING "MSVC runtime library" FORCE)

  # Prevent windows.h min/max macros from breaking std::min/std::max (soralog, etc.).
  add_compile_definitions(NOMINMAX)
  # Target Windows 7+; avoids Boost/winapi defaulting _WIN32_WINNT at compile time.
  add_compile_definitions(_WIN32_WINNT=0x0601)
  # Sources are UTF-8. Without this, MSVC on a non-English Windows (e.g. code page 936)
  # reads them in the local code page: C4819, an error under warnings-as-errors.
  add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:/utf-8>")
endif()

pp_browser_finalize_compiler_cache()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# The pin list (every library's tag, CR012), then pp-cpp-core (its cmake/ helpers are used from here on), then each
# library with its options, in dependency order.
include(PpPins)
include(PpCore)
include(PpNode)
include(ProductBranding)
include(Platform)
# Platform.cmake names the desktop target after the repo; the distribution name replaces it (Android stays `main`).
if(NOT PP_BROWSER_IS_ANDROID)
  set(PP_BROWSER_APP_TARGET "${PP_BROWSER_DIST_NAME}")
endif()
include(PpBrowserWarnings)
include(PpBrowserCapability)
include(PpCppCommon)
include(PpCppCrypto)
include(PpCppAmp)
include(PpCppMesh)
include(PpLedger)

if(PP_BROWSER_IS_MOBILE)
  set(PP_BROWSER_BUILD_TESTS_DEFAULT OFF)
else()
  set(PP_BROWSER_BUILD_TESTS_DEFAULT ON)
endif()
option(PP_BROWSER_BUILD_TESTS "Build host unit and integration tests" ${PP_BROWSER_BUILD_TESTS_DEFAULT})

include(dependencies)
# pp-cpp-ui after libp2p third_party so FreeType reuses parent zlib; provides SDL3.
if(NOT PP_BROWSER_HEADLESS)
  include(PpCppUi)
endif()
include(Progress)
find_package(Threads REQUIRED)

if(PP_BROWSER_BUILD_TESTS)
  pp_configure_status("Configuring tests...")
  include(PpBrowserTesting)
  include(PpSpecs)
  enable_testing()
  pp_browser_enable_googletest()
endif()

# iPhone: ring incoming calls on CallKit's screen, reached by VoIP push (P016). Off for builds
# sold in China, where App Store review rejects CallKit: those ring by the alert push (P012, P015).
option(PP_BROWSER_IOS_CALLKIT "iOS: CallKit + PushKit for incoming calls" ON)

# Runtime asset paths: read by foundation/platform/DesktopPathProvider.cpp and the app
# target, so it must be declared before add_subdirectory(src).
option(PP_BROWSER_PACKAGED_BUILD "Build for installable/packaged release (runtime asset paths)" OFF)

# Developer builds: shows Settings -> About -> Engine test (src/foundation/product/DevTools.h).
# Never set for packaged / release-channel builds.
option(PP_BROWSER_DEV_TOOLS "Developer-only pages (engine test); off for release builds" OFF)
if(PP_BROWSER_DEV_TOOLS OR NOT "${PP_BROWSER_DEV_PIN}" STREQUAL "")
  add_compile_definitions(PP_BROWSER_DEV_TOOLS=1)
endif()

# Test builds only: the mascot's look taken from this date (YYYY-MM-DD), baked in, as config.json's dev_mascot_date
# does (the key still wins); it enables that override by itself, for test installs without PP_BROWSER_DEV_TOOLS. Never
# set for release, TestFlight or store builds. Only the app target sees it (src/app/CMakeLists.txt).
set(PP_DEV_MASCOT_DATE "" CACHE STRING "Test builds only: the date (YYYY-MM-DD) the mascot's look is taken from")
if(NOT "${PP_DEV_MASCOT_DATE}" STREQUAL "")
  if(NOT PP_DEV_MASCOT_DATE MATCHES "^[0-9][0-9][0-9][0-9]-(0[1-9]|1[0-2])-(0[1-9]|[12][0-9]|3[01])$")
    message(FATAL_ERROR "PP_DEV_MASCOT_DATE must be YYYY-MM-DD (got '${PP_DEV_MASCOT_DATE}')")
  endif()
  # Only a tester, developer or test build may bake the override in. (PP_TESTER_BUILD is passed with -D by the
  # tester-build scripts; no CMake file defines it, so it is a plain variable here.)
  if(NOT (PP_TESTER_BUILD OR PP_BROWSER_DEV_TOOLS OR NOT "${PP_BROWSER_DEV_PIN}" STREQUAL ""
          OR PP_BROWSER_UI_DEMO OR PP_BROWSER_BUILD_TESTS))
    message(FATAL_ERROR "PP_DEV_MASCOT_DATE is for tester / developer / test builds only; set PP_TESTER_BUILD, "
                        "PP_BROWSER_DEV_TOOLS, PP_BROWSER_DEV_PIN or PP_BROWSER_BUILD_TESTS, or leave it empty")
  endif()
endif()

# Test builds only: a local mascot look pack previewed instead of the downloaded ones (docs/contracts/MASCOT_PACKS.md §
# Preview), baked in as config.json's dev_mascot_pack does (the key still wins). The same builds as PP_DEV_MASCOT_DATE.
set(PP_DEV_MASCOT_PACK "" CACHE STRING "Test builds only: a local mascot look pack file to preview")
if(NOT "${PP_DEV_MASCOT_PACK}" STREQUAL "")
  if(NOT (PP_TESTER_BUILD OR PP_BROWSER_DEV_TOOLS OR NOT "${PP_BROWSER_DEV_PIN}" STREQUAL ""
          OR PP_BROWSER_UI_DEMO OR PP_BROWSER_BUILD_TESTS))
    message(FATAL_ERROR "PP_DEV_MASCOT_PACK is for tester / developer / test builds only; set PP_TESTER_BUILD, "
                        "PP_BROWSER_DEV_TOOLS, PP_BROWSER_DEV_PIN or PP_BROWSER_BUILD_TESTS, or leave it empty")
  endif()
endif()

include(UiDemo) # after PP_BROWSER_DEV_TOOLS and the PP_API_URL_* settings it checks

add_subdirectory(src)
