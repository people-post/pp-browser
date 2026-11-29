include(PpBrowserDomain)

# Content in transit on the records plane (capability-repos CR029): relay files (their share links, the upload of
# sealed content, the download, deleting our copy, whether one is known to be gone), the lanes large transfers run on,
# and the transfer metric. Chat's attachment policy and the peer-direct blobs stay messaging's (domain/attachments).
pp_browser_add_domain_library(pp_domain_content
  SOURCES
    LargeTransferLane.cpp
    RelayFile.cpp
    RelayFileTransfer.cpp
    RelayFileUrl.cpp
  PUBLIC_LIBS
    pp_lib_content
    pp_lib_net
    pp_foundation_error
    pp_foundation_diagnostics
    pp_foundation_runtime_core)

if(PP_BROWSER_BUILD_TESTS)
  add_subdirectory(tests)
endif()
