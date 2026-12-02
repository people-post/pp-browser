include(PpBrowserTesting)

# The feature level's tests (LiveSession and its engine handle on a fake engine port) and the simulator's own
# (live_sim_test, its fakes on the manual clock). Headless.
pp_browser_add_feature_folder_tests(
  pp_feature_live
  pp_browser_feature_live_test
  LINK_LIBS pp_live_testing)
