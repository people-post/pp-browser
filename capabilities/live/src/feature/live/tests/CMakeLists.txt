include(PpBrowserTesting)

# The simulator's own tests (live_sim_test) drive its fakes on the manual clock.
file(GLOB _feature_live_tests CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*_test.cpp")
add_executable(pp_browser_feature_live_test
  ${_feature_live_tests})
target_link_libraries(pp_browser_feature_live_test PRIVATE
  pp_live_testing
  GTest::gtest
  GTest::gtest_main)
pp_browser_apply_warnings(pp_browser_feature_live_test)
pp_browser_add_gtest(pp_browser_feature_live_test)
