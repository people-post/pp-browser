# The live session's lib (CR029 move 4). Step 4a: a media key wrapped for one peer under a pairwise session key
# (MediaKeyWrap, from calls; broadcast's join ticket wraps its show key so). Step 4b, from calls: the direct media
# leg's vocabulary (CallMediaSessionTypes), its pure decisions (CallMediaSessionLogic, CallMediaBundleLogic) and its
# control channel's wire messages (CallMediaControlCodec), which domain/call_media runs. Step 4c, from calls: the pure
# session logic — the media seat (CallMediaSeat), mobility and the path policy (CallMobility, CallPathPolicy,
# CallPathMobility), adaptation (CallMediaAdaptation), the direct and hop planners' decisions (CallDirectPlannerLogic,
# CallDirectPathLogic, CallHopPlannerLogic, CallMediaPlannerSelectLogic, CallTxOnlyEscalateLogic, SeedParkOutcome),
# the leg's errors and their words (CallMediaError, CallMediaErrorText) and the hop's epoch key ring (SfuKeyRing). Step
# 4d: the session's roles and the seat it asks a media relay for (LiveRole; LiveSession.h until live-sessions S3).
# Live-sessions S3, from calls: the participants' liveness clocks and a frame's freshness (ParticipantLiveness, V067;
# the windows stay the product's). On the base and media's common only, so headless configures build it too.
pp_browser_add_lib_library(pp_lib_live
  SOURCES
    CallDirectPathLogic.cpp
    CallMediaAdaptation.cpp
    CallMediaBundleLogic.cpp
    CallMediaControlCodec.cpp
    CallMediaErrorText.cpp
    CallMediaSeat.cpp
    CallMediaSessionLogic.cpp
    CallMobility.cpp
    CallPathMobility.cpp
    CallPathPolicy.cpp
    LiveErrorCode.cpp
    LiveRole.cpp
    LiveSignal.cpp
    MediaKeyWrap.cpp
    ParticipantLiveness.cpp
    SfuKeyRing.cpp
  PUBLIC_LIBS
    pp_live_common
    pp_core_error
    pp_core_crypto
    sodium)

pp_add_test_subdirectory(tests)
