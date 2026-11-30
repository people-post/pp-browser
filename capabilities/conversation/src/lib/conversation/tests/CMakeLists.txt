# The conversation's own tests: its store in memory keeps a direct thread and its session on one row; the groups'
# membership (rosters, changes, invites, links, the member check) over its stores in memory; the thread-bound keys (a
# private chat's PSK, a public chat's device lock) over its store in memory and the sessions sharing its rows; the
# ingest classifier over a replay window; the membership step (InboundMembership), the timeline step
# (ThreadTimelineIngest) and the direct and group bodies (ThreadReceivePipeline, with the app's ports faked) over the
# stores in memory; a live session's thread, a group's members and standings (LiveSessionConversation); a peer-direct
# request's chat and the attachments we sent in it (PeerDirectRequestChat).
# data/group_roster_vectors.json: the group objects' frozen vectors (release-compatibility SIGNED_FORMATS § 2.5).
pp_browser_add_lib_folder_tests(
  pp_lib_conversation_testing
  pp_browser_conversation_test
  PRIVATE_DEFINITIONS
    PP_GROUP_ROSTER_VECTORS_PATH="${PP_SPECS_VECTORS_DIR}/group_roster_vectors.json")
