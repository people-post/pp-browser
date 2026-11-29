# Delivery's feature level (projects/capability-repos CR029 move 2b): the records plane's runtime the products ride,
# composed here rather than in messaging's hub. First, our relays: changing My relays (MyRelaysWorkflow), the push
# binding gate and what the relay's polls say of our registration.
pp_browser_add_feature_library(pp_feature_delivery
  SOURCES
    MyRelaysWorkflow.cpp
  PUBLIC_LIBS
    pp_lib_net
    pp_lib_people)

if(PP_BROWSER_BUILD_TESTS)
  add_subdirectory(tests)
endif()
