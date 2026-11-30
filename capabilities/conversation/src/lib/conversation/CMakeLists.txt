# The conversation's lib (CR029 move 3). Step 3b: the groups' membership, moved from messaging — the group's model
# (GroupTypes) and its store ports (IGroupRosterStore, IGroupInviteLinkStore; the app's SQLite implements them,
# CR024), the owner-signed roster (G006, G012: GroupRosterStatement) and the signed changes on it (G018: GroupChange,
# GroupRosterRules), the member check and catch-up (G013: GroupRosterSync, its codec and control family), roles and
# presets (G017: GroupPermissions), invites (G007, G019: GroupInviteGate, GroupInviteStanding), invite links and joins
# by link (G021: GroupInviteLink, GroupLinkJoin, its family), the membership controls (GroupMembershipCodec,
# GroupMembershipApply), their lines in the group's chat (GroupChangeLines), the groups we are in (LiveGroups); and a
# peer's direct thread (PeerThreadLogic).
pp_browser_add_lib_library(pp_lib_conversation
  SOURCES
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
    LiveGroups.cpp
    PeerThreadLogic.cpp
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
  # as the app's SQLite stores keep them, CR024) and the group stores in memory (rosters, invite links).
  pp_browser_add_lib_library(pp_lib_conversation_testing
    SOURCES
      testing/InMemoryConversationStore.cpp
      testing/InMemoryGroupStores.cpp
    PUBLIC_LIBS
      pp_conversation_common
      pp_lib_conversation
      pp_lib_delivery)
  add_subdirectory(tests)
endif()
