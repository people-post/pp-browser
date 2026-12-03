include(PpBrowserTesting)

# The transports over real Amp stacks, through the mesh's test harness.
file(GLOB _delivery_tests CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*_test.cpp")
add_executable(pp_browser_domain_delivery_test ${_delivery_tests})
target_link_libraries(pp_browser_domain_delivery_test PRIVATE
  pp_domain_delivery
  pp_mesh_testing
  pp_crypto pp_core_base
  pp_core_net_testing
  pp_lib_delivery_testing
  pp_core_people_testing
  GTest::gtest
  GTest::gtest_main)
pp_browser_apply_warnings(pp_browser_domain_delivery_test)
pp_browser_add_gtest(pp_browser_domain_delivery_test)
