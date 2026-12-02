include(PpBrowserTesting)

# The feature level's tests (LiveSession and its engine handle on a fake engine port; LiveFrameChannel and its send port,
# with the hop's sealed-frame pin, from calls' call_hop_media_channel_test; LiveRelaySeat on the simulator's relay;
# LivePairLeg's connect sequence and its Diag lines, from calls' call_media_connect_coordinator_test and
# call_connect_diag_test) and the simulator's own (live_sim_test, its fakes on the manual clock). Headless.
pp_browser_add_feature_folder_tests(
  pp_feature_live
  pp_browser_feature_live_test
  LINK_LIBS pp_live_testing pp_foundation_diagnostics)
