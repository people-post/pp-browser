# The conversation's own tests: its store in memory keeps a direct thread and its session on one row; the groups'
# membership (rosters, changes, invites, links, the member check) over its stores in memory.
# data/group_roster_vectors.json: the group objects' frozen vectors (release-compatibility SIGNED_FORMATS § 2.5).
pp_browser_add_lib_folder_tests(
  pp_lib_conversation_testing
  pp_browser_conversation_test
  PRIVATE_DEFINITIONS
    PP_GROUP_ROSTER_VECTORS_PATH="${PP_SPECS_VECTORS_DIR}/group_roster_vectors.json")
