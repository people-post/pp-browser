# Warning flags for first-party pp-dude targets. Core's targets use pp_core_apply_warnings.

option(PP_BROWSER_WARNINGS_AS_ERRORS
  "Treat compiler warnings as errors for first-party pp-dude targets" ON)

function(pp_browser_apply_warnings target)
  if(NOT TARGET ${target})
    message(FATAL_ERROR "pp_browser_apply_warnings: target '${target}' does not exist")
  endif()

  get_target_property(_pp_warn_type ${target} TYPE)
  if(_pp_warn_type STREQUAL "INTERFACE_LIBRARY")
    return()
  endif()

  # pp-cpp-core v1 moved its types to namespace pp::core. This header's using-directive keeps them
  # visible inside namespace pbr until a module moves (cpp-source-layout CS006).
  if(DEFINED PP_APP_ROOT)
    set(_pp_pbr_compat "${PP_APP_ROOT}/compat/common/PbrCompat.h")
    if(MSVC)
      target_compile_options(${target} PRIVATE "/FI${_pp_pbr_compat}")
    else()
      target_compile_options(${target} PRIVATE "-include" "${_pp_pbr_compat}")
    endif()
  endif()

  if(MSVC)
    target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(${target} PRIVATE /W4 /wd4100 /wd4458)
    if(PP_BROWSER_WARNINGS_AS_ERRORS)
      target_compile_options(${target} PRIVATE /WX)
    endif()
  elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU|AppleClang")
    target_compile_options(${target} PRIVATE
      -Wall
      -Wextra
      -Wno-missing-field-initializers
      -Wno-unused-parameter)
    if(PP_BROWSER_WARNINGS_AS_ERRORS)
      target_compile_options(${target} PRIVATE -Werror)
    endif()
  endif()
endfunction()
