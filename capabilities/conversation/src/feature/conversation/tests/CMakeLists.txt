# The membership workflows' own tests (the workflows themselves run in messaging's hub tests, which fill their port);
# admission's: who gets a relay grant (over the group stores in memory), a chat's stranger hold.
pp_browser_add_feature_folder_tests(pp_feature_conversation pp_browser_feature_conversation_test
  LINK_LIBS pp_lib_conversation_testing)
