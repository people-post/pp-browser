include(PpBrowserTesting)

file(GLOB _content_domain_tests CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*_test.cpp")
add_executable(pp_browser_domain_content_test ${_content_domain_tests})
target_link_libraries(pp_browser_domain_content_test PRIVATE
  pp_domain_content
  pp_core_net_testing
  GTest::gtest
  GTest::gtest_main)
pp_browser_apply_warnings(pp_browser_domain_content_test)
pp_browser_add_gtest(pp_browser_domain_content_test)
