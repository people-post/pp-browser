# Delivery's feature level (projects/capability-repos CR029 move 2b): the records plane's runtime the products ride,
# composed here rather than in messaging's hub. First, relay access (RelayAccess): the backend's clients, the relays this
# account uses and their identity pins, its registrations there, My relays, and the push bindings on them. Then the
# sends and inboxes (DeliveryHost): the outbox, the control lane, relay grants, recipients' relays and our inbox polls.
# The warm mark on a peer's link while a call or a chat with it is recent (PeerWarmMarks).
pp_browser_add_feature_library(pp_feature_delivery
  SOURCES
    DeliveryHost.cpp
    MyRelaysWorkflow.cpp
    PeerWarmMarks.cpp
    RelayAccess.cpp
    PushDeviceCoordinator.cpp
  PUBLIC_LIBS
    pp_domain_registration
    pp_domain_delivery
    pp_lib_delivery
    pp_lib_net
    pp_lib_people
    pp_foundation_error
    pp_foundation_runtime_core)

if(PP_BROWSER_BUILD_TESTS)
  add_subdirectory(tests)
endif()
