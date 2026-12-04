# The live session's lib (CR029 move 4). Step 4a: a media key wrapped for one peer under a pairwise session key
# (MediaKeyWrap, from calls; broadcast's join ticket wraps its show key so). Step 4b, from calls: the direct media
# leg's vocabulary (LivePairSessionTypes), its pure decisions (LivePairSessionLogic, LiveBundleLogic) and its
# control channel's wire messages (LiveControlCodec), which domain/transport runs. Step 4c, from calls: the pure
# session logic — the media seat (LiveMediaClaim), mobility and the path policy (LiveMobility, LivePathPolicy,
# LivePathMobility), adaptation (LiveAdaptation), the direct and hop planners' decisions (LivePairPlanner,
# LivePairPathLogic, LiveRelayPlanner, LivePlannerSelectLogic, LiveTxOnlyEscalation, SeedParkOutcome),
# and the hop's epoch key ring (LiveKeyRing; the leg's errors and their words went to calls' lib in live-sessions S5). Step
# 4d: the session's roles and the seat it asks a media relay for (LiveRole; LiveSession.h until live-sessions S3).
# Live-sessions S3, from calls: the participants' liveness clocks and a frame's freshness (ParticipantLiveness, V067;
# the windows stay the product's). On the base and media's common only, so headless configures build it too.
pp_browser_add_lib_library(pp_lib_live
  SOURCES
    LiveAdaptation.cpp
    LiveBundleLogic.cpp
    LiveControlCodec.cpp
    LiveErrorCode.cpp
    LiveKeyRing.cpp
    LiveMediaClaim.cpp
    LiveMobility.cpp
    LivePairPathLogic.cpp
    LivePairSessionLogic.cpp
    LivePathMobility.cpp
    LivePathPolicy.cpp
    LiveRole.cpp
    LiveSignal.cpp
    MediaKeyWrap.cpp
    ParticipantLiveness.cpp
  PUBLIC_LIBS
    pp_live_common
    pp_core_error
    pp_core_crypto
    sodium)

pp_add_test_subdirectory(tests)
