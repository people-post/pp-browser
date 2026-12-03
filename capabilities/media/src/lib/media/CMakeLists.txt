# Devices (MediaDeviceArbiter and the SDL3 backend, the OS audio session), hardware codecs (GuardedVideoCodec over
# the platform's) and the media engine (MediaEngine: capture, encode, send / receive, decode, play), with its adapter to
# the session port in media's common layer (MediaEngineAdapter, live-sessions S3).
pp_browser_add_lib_library(pp_lib_media
  SOURCES
    AudioFocusInterruption.cpp
    AudioResetHandoff.cpp
    AudioSessionHolds.cpp
    AudioSessionInterruptions.cpp
    DecodeStallPolicy.h
    GuardedVideoCodec.cpp
    MediaDeviceArbiter.cpp
    MediaEngine.cpp
    MediaEngineAdapter.cpp
    MediaHost.cpp
    MicEndpoints.cpp
    NoiseSuppressor.cpp
    ResumeRetryChain.cpp
    SdlMediaDeviceBackend.cpp
    SyntheticVideo.cpp
    ThreadCpu.cpp
    VideoArrivalStats.cpp
    VideoCodecFactory.cpp
    VideoCodecUnavailable.cpp
    VideoYuv.cpp
  PUBLIC_LIBS
    pp_media_common
    pp_pbr_common
    pp_foundation_error
    ${PP_BROWSER_SDL3_TARGET}
    Opus::opus)

# Domain OS backends — source-select; do not compile MediaCodec TUs on Linux, etc.
if(WIN32)
  target_sources(pp_lib_media PRIVATE
    VideoCodec_Win32.cpp
    CameraCandidates_Default.cpp
    DeviceVitals_Default.cpp
    ThreadCpu_Default.cpp
    MediaThreadName_Default.cpp
    AutoreleasePool_Default.cpp
    AudioSession_Default.cpp
    CameraCaptureOrientation_Default.cpp
    SdlAudioBootstrap_Default.cpp
    SdlAudioReset_Default.cpp
    MicPermission_Default.cpp
    CameraPermission_Default.cpp
    VoiceProcessingIo_Stub.cpp)
  target_link_libraries(pp_lib_media PRIVATE mfplat mf mfuuid)
elseif(APPLE)
  target_sources(pp_lib_media PRIVATE VideoCodec_Darwin.cpp DeviceVitals_Darwin.mm MicPermission_Darwin.mm
    ThreadCpu_Darwin.mm MediaThreadName_Darwin.mm
    AutoreleasePool_Darwin.mm)
  target_link_libraries(pp_lib_media PRIVATE
    "-framework Foundation"
    "-framework VideoToolbox"
    "-framework CoreMedia"
    "-framework CoreVideo"
    "-framework CoreFoundation")
  if(PP_BROWSER_IS_IOS)
    target_sources(pp_lib_media PRIVATE
      AudioSession_Ios.mm
      CameraCandidates_Default.cpp
      CameraPermission_Ios.mm
      CameraCaptureOrientation_Ios.mm
      SdlAudioBootstrap_Default.cpp
      SdlAudioReset_Default.cpp
      VoiceProcessingIo_Apple.cpp)
    target_link_libraries(pp_lib_media PRIVATE "-framework AVFoundation" "-framework UIKit" "-framework AudioToolbox" "-framework CoreMotion")
  else()
    target_sources(pp_lib_media PRIVATE
      AudioSession_Default.cpp
      CameraCandidates_Darwin.mm
      CameraCaptureOrientation_Default.cpp
      CameraPermission_Default.cpp
      SdlAudioBootstrap_Default.cpp
      SdlAudioReset_Default.cpp
        VoiceProcessingIo_Apple.cpp)
    target_link_libraries(pp_lib_media PRIVATE "-framework AudioToolbox" "-framework CoreAudio" "-framework AVFoundation")
  endif()
elseif(ANDROID)
  target_sources(pp_lib_media PRIVATE
    VideoCodec_Android.cpp
    CameraCandidates_Default.cpp
    DeviceVitals_Android.cpp
    ThreadCpu_Default.cpp
    MediaThreadName_Default.cpp
    AutoreleasePool_Default.cpp
    AudioSession_Android.cpp
    CameraCaptureOrientation_Android.cpp
    SdlAudioBootstrap_Default.cpp
    SdlAudioReset_Android.cpp
    MicPermission_Android.cpp
    CameraPermission_Android.cpp
    VoiceProcessingIo_Stub.cpp)
  target_link_libraries(pp_lib_media PRIVATE mediandk camera2ndk)
else()
  target_sources(pp_lib_media PRIVATE
    VideoCodec_Linux.cpp
    CameraCandidates_Default.cpp
    DeviceVitals_Default.cpp
    ThreadCpu_Default.cpp
    MediaThreadName_Default.cpp
    AutoreleasePool_Default.cpp
    AudioSession_Default.cpp
    CameraCaptureOrientation_Default.cpp
    SdlAudioBootstrap_Linux.cpp
    SdlAudioReset_Default.cpp
    MicPermission_Default.cpp
    CameraPermission_Default.cpp
    VoiceProcessingIo_Stub.cpp)
  # Linux VA-API (libva + DRM render node) — soft dep; stub builds without it.
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(PP_LIBVA QUIET libva libva-drm)
  endif()
  if(PP_LIBVA_FOUND)
    target_compile_definitions(pp_lib_media PRIVATE PP_BROWSER_HAS_LIBVA=1)
    target_include_directories(pp_lib_media PRIVATE ${PP_LIBVA_INCLUDE_DIRS})
    target_link_libraries(pp_lib_media PRIVATE ${PP_LIBVA_LIBRARIES})
    message(STATUS "pp-browser: Linux H264 — libva + libva-drm (VA-API)")
  else()
    message(WARNING
      "Linux H264 encode/decode needs libva development packages (best-effort VA-API).\n"
      "  Without them VideoCodec_Linux falls back to the unavailable stub (voice still works).\n"
      "  Debian/Ubuntu: sudo apt install libva-dev\n"
      "  Runtime also needs a VA driver (e.g. intel-media-va-driver / mesa-va-drivers).")
  endif()
endif()

option(PP_BROWSER_CALL_DENOISE "Run the capture-side noise suppressor in the media engine" ON)
if(PP_BROWSER_CALL_DENOISE)
  target_compile_definitions(pp_lib_media PRIVATE PP_BROWSER_CALL_DENOISE=1)
endif()

if(PP_BROWSER_BUILD_TESTS)
  add_subdirectory(tests)
endif()
