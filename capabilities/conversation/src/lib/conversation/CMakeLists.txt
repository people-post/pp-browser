# The conversation's lib (CR029 move 3). Step 3b: the groups' membership, moved from messaging — the group's model
# (GroupTypes) and its store ports (IGroupRosterStore, IGroupInviteLinkStore; the app's SQLite implements them,
# CR024), the owner-signed roster (G006, G012: GroupRosterStatement) and the signed changes on it (G018: GroupChange,
# GroupRosterRules), the member check and catch-up (G013: GroupRosterSync, its codec and control family), roles and
# presets (G017: GroupPermissions), invites (G007, G019: GroupInviteGate, GroupInviteStanding), invite links and joins
# by link (G021: GroupInviteLink, GroupLinkJoin, its family), the membership controls (GroupMembershipCodec,
# GroupMembershipApply), their lines in the group's chat (GroupChangeLines), the groups we are in (LiveGroups); and a
# peer's direct thread (PeerThreadLogic). Step 3c: the thread-bound key state, on delivery's pairwise sessions — a
# private chat's PSK generated, imported, verified and rotated (E011, E020: PskSessionCoordinator, from delivery), a
# public 1:1 chat's device lock and auto-rekey (E027: PublicPskLockCoordinator, from delivery), the local epoch bump and
# the compromised chat's pause (D014, D038: EpochBumpCoordinator, from messaging). Step 3d: the ingest classifier, a
# received message's place in its thread's numbering (D013, D020, D046: E2eIngestClassifier, from delivery); the
# membership step, a received membership control applied (InboundMembership, from messaging's receive pipeline); the
# timeline step, a chat copy's place in its thread's numbering committed (ThreadTimelineIngest, from messaging's
# receive pipeline, with the tail's rule from its chat sync); the direct and group bodies, a chat copy taken into its
# thread (ThreadReceivePipeline, from messaging's receive pipeline; the app's row steps and group copy reader through
# IInboundRowSteps and IGroupCopyReader). Step 3e: a live session's conversation reads — the thread it lands in, a
# group's members now and an account's standing in the group's session, and the implementation of the port calls take
# them through, ILiveSessionConversation (LiveSessionConversation); a peer-direct request's chat — the signer's direct
# thread with us and the attachments we sent in it, from messaging's blob serving (PeerDirectRequestChat).
pp_browser_add_lib_library(pp_lib_conversation
  SOURCES
    E2eIngestClassifier.cpp
    EpochBumpCoordinator.cpp
    GroupChange.cpp
    GroupChangeLines.cpp
    GroupInviteGate.cpp
    GroupInviteLink.cpp
    GroupLinkJoin.cpp
    GroupLinkJoinFamily.cpp
    GroupMembershipApply.cpp
    GroupMembershipCodec.cpp
    GroupPermissions.cpp
    GroupRosterRules.cpp
    GroupRosterStatement.cpp
    GroupRosterSync.cpp
    GroupRosterSyncCodec.cpp
    GroupRosterSyncFamily.cpp
    GroupTypes.cpp
    IGroupRosterStore.cpp
    InboundMembership.cpp
    LiveGroups.cpp
    LiveSessionConversation.cpp
    PeerDirectRequestChat.cpp
    PeerThreadLogic.cpp
    PskSessionCoordinator.cpp
    PublicPskLockCoordinator.cpp
    ThreadReceivePipeline.cpp
    ThreadTimelineIngest.cpp
  PUBLIC_LIBS
    pp_conversation_common
    pp_lib_delivery
    pp_lib_people
    pp_foundation_error
    pp_foundation_crypto
    pp_foundation_identity
    sodium)

if(PP_BROWSER_BUILD_TESTS)
  # Test binaries only, never linked into the app: its store in memory (threads and peer sessions over shared rows,
  # as the app's SQLite stores keep them, CR024), the group stores in memory (rosters, invite links) and a live
  # session's conversation (FakeLiveSessionConversation).
  pp_browser_add_lib_library(pp_lib_conversation_testing
    SOURCES
      testing/FakeLiveSessionConversation.cpp
      testing/InMemoryConversationStore.cpp
      testing/InMemoryGroupStores.cpp
    PUBLIC_LIBS
      pp_conversation_common
      pp_lib_conversation
      pp_lib_delivery)
  add_subdirectory(tests)
endif()
