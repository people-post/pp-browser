# Live's feature level (live-sessions S3, LS001): the live-session engine calls and broadcast compose. Every part of it
# is passive (LS006): no posts, timers or waits; the products' runners host the sessions they create
# (scripts/check/check_owner_runners.sh holds it so). On live's lib and legs, media's common layer, the mesh and Amp
# only, so it builds headless as the rest of live does (LS005).
#
# The session (LiveSession: the engine's start and stop, its one key ring, its participants — LiveParticipant, each
# with its stream id and V067 clock — and their liveness watch, its events' outbox) and its handle on the media engine (LiveEngineHandle), over media's session port (IMediaSessionEngine), never
# the GUI-only engine; a relay seat's data plane (LiveFrameChannel) on published views (LivePathView) and closable send
# ports (LiveSendPort); its seat on a media relay (LiveRelaySeat); its two paths (LS003 3): the pair path (LivePairPath:
# the connect sequence, its Diag lines in LiveConnectDiag, the receive side, the key wait, the recovery) and the relay
# path (LiveRelayPath: the seat taken and kept, its streams, the liveness step, the recovery); the policy and signals
# ports (ILivePolicy, ILiveSignals); this device's side (LiveDevice, LiveDoorway).
pp_browser_add_feature_library(pp_feature_live
  SOURCES
    LiveConnectDiag.cpp
    LiveDevice.cpp
    LiveDoorway.cpp
    LiveEngineHandle.cpp
    LiveFrameChannel.cpp
    LivePairPath.cpp
    LivePairPathKeyWait.cpp
    LivePairPathRecovery.cpp
    LiveParticipant.cpp
    LiveRelayPath.cpp
    LiveRelayPathRecovery.cpp
    LiveRelayPathSeat.cpp
    LiveRelaySeat.cpp
    LiveSendPort.cpp
    LiveSession.cpp
  PUBLIC_LIBS
    pp_live_common
    pp_lib_live
    pp_domain_transport
    pp_media_common)

if(PP_BROWSER_BUILD_TESTS)
  # pp_live_testing (live-sessions S2, LS004): the deterministic fake-network simulator live's, calls' and broadcast's
  # tests run the paths on — a manual clock and queue (LiveSim), links with delay, loss, reorder and roaming (SimNet), a
  # media relay and its client (SimRelay), the pair transport with the mesh's dial and circuit reach and NAT kinds
  # (SimPair), the engine port's 40 ms sender (SimEngine), the golden traces (SimGolden). From domain/transport (the
  # layer whose ports it fakes) once this layer joined the gates (S3). Test binaries only; headless.
  pp_browser_add_feature_library(pp_live_testing
    SOURCES
      testing/LiveSim.cpp
      testing/SimEngine.cpp
      testing/SimGolden.cpp
      testing/SimNet.cpp
      testing/SimPair.cpp
      testing/SimRelay.cpp
      testing/SimTrace.cpp
    PUBLIC_LIBS
      pp_domain_transport)
  pp_add_test_subdirectory(tests)
endif()
