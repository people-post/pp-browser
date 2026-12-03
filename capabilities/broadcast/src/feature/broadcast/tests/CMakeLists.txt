# The broadcast feature's tests, and its golden traces on live's deterministic simulator (pp_live_testing,
# live-sessions S2) in live_traces/ (PP_UPDATE_LIVE_TRACES=1 rewrites them).
pp_browser_add_feature_folder_tests(
  pp_feature_broadcast
  pp_browser_feature_broadcast_test
  PRIVATE_DEFINITIONS PP_LIVE_TRACES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/live_traces"
  LINK_LIBS pp_foundation_crypto pp_mesh_testing pp_live_testing)
