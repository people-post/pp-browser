# Live broadcast: join tickets, viewer ladders, relay media, the broadcast RPC codec, and the
# signed peer-announce feed that advertises programs (projects/peer-scoped-broadcast/).
pp_browser_add_lib_library(pp_lib_broadcast
  SOURCES
    AnnounceNotificationInbox.cpp
    AnnounceOverlayReply.cpp
    BroadcastJoinTicket.cpp
    BroadcastSignedJson.cpp
    BroadcastLadderLogic.cpp
    BroadcastMedia.cpp
    BroadcastRpcCodec.cpp
    BroadcastViewerLadder.cpp
    PeerAnnounceCodec.cpp
    PeerAnnounceFeed.cpp
    PeerAnnounceKeyResolve.cpp
    PeerAnnouncePublisher.cpp
    PeerAnnounceRpcCodec.cpp
  PUBLIC_LIBS
    pp_core_people_types
    pp_delivery_common
    pp_live_common
    pp_lib_live
    pp_core_error
    pp_core_crypto
    sodium)

if(PP_BROWSER_BUILD_TESTS)
  add_subdirectory(tests)
endif()
