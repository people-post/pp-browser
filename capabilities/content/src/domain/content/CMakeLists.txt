include(PpBrowserDomain)

# Content in transit on the records plane (capability-repos CR029): relay files (their share links, whether one is
# known to be gone), the lanes large transfers run on, and the transfer metric. The relay-file upload and download
# come here next; chat's attachment policy and the peer-direct blobs stay messaging's (domain/attachments).
pp_browser_add_domain_library(pp_domain_content
  SOURCES
    LargeTransferLane.cpp
    RelayFile.cpp
    RelayFileUrl.cpp
  PUBLIC_LIBS
    pp_lib_content
    pp_lib_net
    pp_foundation_diagnostics
    pp_foundation_runtime_core)

if(PP_BROWSER_BUILD_TESTS)
  add_subdirectory(tests)
endif()
