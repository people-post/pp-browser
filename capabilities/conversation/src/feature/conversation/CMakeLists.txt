# The conversation's feature level (CR029 move 3, step 3b): the groups' membership workflows, moved from messaging's
# feature/conversations — a group's membership (GroupMembershipWorkflow: making a group, invites and their answers,
# removals and leaves, the owner's statement and the signed changes, roles and the preset, dissolving, the member
# check, the locker's groups), invite links (GroupInviteLinkWorkflow, G021) and a batch of invites (GroupInviteBatch).
# What they send goes to messaging through IGroupMembershipMessaging; the conversations hub owns them and fills it.
# Step 3c, admission, from messaging's feature/conversations: who gets a relay grant (RelayGrantPeers, multi-relay
# MR005: contacts not blocked and the members of our groups; the grants themselves are delivery's
# RelayGrantCoordinator) and a 1:1 chat held while its recipient has not added us (StrangerHold, B236). Step 3d, from
# messaging's delivery orchestrator: what the workflow sends after a received membership control
# (FollowUpMembershipAfterIngest, over the membership step's MembershipOutcome).
pp_browser_add_feature_library(pp_feature_conversation
  SOURCES
    GroupInviteBatch.cpp
    GroupInviteLinkWorkflow.cpp
    GroupMembershipWorkflow.cpp
    MembershipFollowUp.cpp
    RelayGrantPeers.cpp
    StrangerHold.cpp
  PUBLIC_LIBS
    pp_lib_conversation
    pp_lib_delivery
    pp_domain_peers
    pp_lib_people
    pp_foundation_crypto
    pp_foundation_error
    pp_foundation_runtime_core
    pp_foundation_runtime)

if(PP_BROWSER_BUILD_TESTS)
  add_subdirectory(tests)
endif()
