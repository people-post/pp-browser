# Broadcast (media-client-layers L001 / B008): sibling of calls — viewer today, broadcaster in l5.
# Shares only neutral layers (pp-cpp-mesh reach + media_relay attach, lib/media pipelines and
# device leases, live's seat request: domain/call_media's LiveRelayAttach); never links pp_feature_calls.
pp_browser_add_feature_library(pp_feature_broadcast
  SOURCES
    AmpBroadcastRpcClient.cpp
    AmpBroadcastTransport.cpp
    AmpPeerAnnounceTransport.cpp
    BroadcastServices.cpp
    BroadcastHub.cpp
    BroadcasterWorkflow.cpp
    BroadcastViewerWorkflow.cpp
  PUBLIC_LIBS
    pp_amp_link
    pp_lib_media
    pp_lib_delivery
    pp_lib_broadcast
    pp_domain_call_media
    pp_mesh
    pp_foundation_runtime_core
    pp_foundation_runtime)

if(PP_BROWSER_BUILD_TESTS)
  add_subdirectory(tests)
endif()
