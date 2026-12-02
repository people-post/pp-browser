# The calls feature's tests: units, the call stack composed over loopback Amp stacks (two or more sides,
# delivery's and calls' in-memory stores in place of the app's SQLite ones — CR023, CR024), and the paths on live's
# deterministic simulator (pp_live_testing, live-sessions S2) with their golden traces in live_traces/
# (PP_UPDATE_LIVE_TRACES=1 rewrites them).
pp_browser_add_feature_folder_tests(pp_feature_calls pp_browser_feature_calls_test
  PRIVATE_DEFINITIONS PP_LIVE_TRACES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/live_traces"
  LINK_LIBS pp_foundation_diagnostics pp_foundation_identity pp_mesh_testing pp_lib_delivery_testing pp_lib_conversation_testing pp_lib_calls_testing pp_live_testing)
