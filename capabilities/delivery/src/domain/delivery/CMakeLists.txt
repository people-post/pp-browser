include(PpBrowserDomain)

# Delivery (CR020): getting an envelope to a peer, for messaging and realtime alike — the mesh transport for
# direct chat (`/pp/chat/…`, AmpDirectChatTransport), account cards over the mesh, and the send path (routes,
# outbox, retries, the control lane). Chat history and the transport bundle are messaging's.
pp_browser_add_domain_library(pp_domain_delivery
  SOURCES
    AmpDirectChatTransport.cpp
    AmpRelayTransport.cpp
    AmpRelayWatch.cpp
    AmpAccountCardTransport.cpp
    AccountCardService.cpp
    DeliveryOutbox.cpp
    DeliveryRowMark.cpp
    E2ePublicSessionKeys.cpp
    ControlLane.cpp
    RelayGrantCoordinator.cpp
    RelayInboxCoordinator.cpp
    RecipientRelays.cpp
  PUBLIC_LIBS
    pp_core_people_peers
    pp_lib_delivery
    pp_core_people
    pp_core_net
    pp_core_crypto
    pp_core_runtime
    pp_mesh
    pp_amp_link)

if(PP_BROWSER_BUILD_TESTS)
  add_subdirectory(tests)
endif()
