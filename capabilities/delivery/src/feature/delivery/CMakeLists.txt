# Delivery's feature level (projects/capability-repos CR029 move 2b): the records plane's runtime the products ride,
# composed here rather than in messaging's hub. First, relay access (RelayAccess): the backend's clients, the relays this
# account uses and their identity pins, My relays, and the push bindings on them (the account's registrations there are
# account's, asked through AccountRegistrations, CR029 2c). Then the
# sends and inboxes (DeliveryHost): the outbox, the control lane, relay grants, recipients' relays and our inbox polls.
# Then reaching peers directly (PeerAccess): the peer links, direct chat and account cards over them, the dial book and
# the warm marks (PeerWarmMarks); and the status line's state from the network and our relay's polls (LinkStatus).
pp_browser_add_feature_library(pp_feature_delivery
  SOURCES
    DeliveryHost.cpp
    LinkStatus.cpp
    MyRelaysWorkflow.cpp
    NodeRelaysWorkflow.cpp
    NodeRelayAccess.cpp
    RelayInvites.cpp
    PeerAccess.cpp
    PeerWarmMarks.cpp
    RelayAccess.cpp
    PushDeviceCoordinator.cpp
  PUBLIC_LIBS
    pp_domain_delivery
    pp_lib_delivery
    pp_core_net
    pp_core_people
    pp_core_error
    pp_core_runtime)

pp_add_test_subdirectory(tests)
