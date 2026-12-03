# Call session orchestration (F004 / F007). Delivery via CallDeliveryPorts;
# conversations binds CallControlInboundPorts — no MeshDeliveryOrchestrator include.
pp_browser_add_feature_library(pp_feature_calls
  SOURCES
    CallDirectPath.cpp
    CallHopService.cpp
    CallMediaPlane.cpp
    CallSessionWorkflow.cpp
    CallDevice.cpp
    CallSessionManager.cpp
    CallReads.cpp
    CallStack.cpp
    LocalNetworkReaction.cpp
    CallsLoop.cpp
    CallHopPath.cpp
    CallUiBackend.cpp
    LiveCallMedia.cpp
    CallMedia.cpp
    CallControlClient.cpp
    CallInitiationBilling.cpp
    CallReachSignals.cpp
    CallHopRanking.cpp
    CallHopPlanning.cpp
    CallLivePolicy.cpp
    CallLiveSignals.cpp
  PUBLIC_LIBS
    pp_core_crypto
    pp_lib_media
    pp_lib_delivery
    pp_lib_pricing
    pp_lib_calls
    pp_amp_link
    pp_mesh
    pp_domain_call_media
    pp_feature_live
    pp_core_people
    pp_core_runtime
    pp_core_runtime_app)

# Harness-based call tests live under feature/conversations/tests and feature/product/tests.
pp_add_test_subdirectory(tests)
