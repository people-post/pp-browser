# Secure delivery (projects/capability-repos CR020): pairwise and public E2E sessions (their key derivation, AAD,
# PSK bundles and fingerprints, auto key establishment), envelopes and their signing, the record payload codecs, the
# control lane's envelopes, the relay's message client, a received envelope's sender check and copy (InboundSender,
# InboundCopy) — what messaging and realtime both ride. Below messaging and calls in the capability order.
pp_browser_add_lib_library(pp_lib_delivery
  SOURCES
    AutoKeyEstablishment.cpp
    CanonicalAad.cpp
    PskBundleCodec.cpp
    PskFingerprint.cpp
    SessionKeyDeriver.cpp
    BackendClientSet.cpp
    ChatPayloadCodec.cpp
    ChatPayloadValidator.cpp
    ControlLaneEnvelope.cpp
    DeliveryNotice.cpp
    DirectChatTargetFromContact.cpp
    E2ePublicSessionLogic.cpp
    E2eRelayPayloadCodec.cpp
    EnvelopeSigner.cpp
    AmpRelayIdentity.cpp
    OurNodeRelays.cpp
    RelayMailboxClient.cpp
    InboundCopy.cpp
    InboundSender.cpp
    OurRelaysDirectory.cpp
    OutboundMessage.cpp
    PairwiseFanoutLogic.cpp
    PeerRequestAuth.cpp
    PskRotateCodec.cpp
    RecentPeerWarmth.cpp
    RelayGrantNotice.cpp
    RelayInviteNotice.cpp
    RelayHealth.cpp
    RelaySendCoordinator.cpp
    RelayMessageSignPayload.cpp
    RelayWirePayload.cpp
    IPeerSessionStore.cpp
    TextSpans.cpp
    TypedSigning.cpp
  PUBLIC_LIBS
    pp_delivery_common
    pp_core_people
    pp_core_net
    pp_core_error
    pp_core_crypto
    pp_crypto pp_core_base
    sodium)

if(PP_BUILD_TESTS)
  # Mock relay and peer-history clients and delivery's stores in memory: test binaries only, never linked into the app.
  pp_browser_add_lib_library(pp_lib_delivery_testing
    SOURCES
      testing/InMemoryDeliveryStores.cpp
      testing/MockRelayClients.cpp
    PUBLIC_LIBS
      pp_lib_delivery)
  pp_add_test_subdirectory(tests)
endif()
