include(PpBrowserDomain)

# Chat attachments for any feature: the peer-direct blob request and its mesh transport
# (`/pp/blob/1.0.0`, AmpChatBlobTransport), sending one (a direct push raced with the server upload,
# staging and resume: AttachmentClient), fetching one (pending → peer → server: AttachmentFetch),
# background fetch + decrypt (AttachmentFetchWorkflow), and the content store binding (AttachmentContent
# → lib/content). Sealing, relay files (upload, download, delete), the large-transfer lanes and the
# transfer metric are content's (lib/content, domain/content; capability-repos CR029).
pp_browser_add_domain_library(pp_domain_attachments
  SOURCES
    AmpChatBlobTransport.cpp
    AttachmentClient.cpp
    AttachmentContent.cpp
    AttachmentFetch.cpp
    AttachmentFetchWorkflow.cpp
    ChatBlobRequest.cpp
    OutgoingAttachmentStore.cpp
    SentRelayFile.cpp
  PUBLIC_LIBS
    pp_lib_messaging
    pp_lib_voice
    pp_lib_people
    pp_lib_net
    pp_lib_content
    pp_domain_content
    pp_foundation_crypto
    pp_foundation_diagnostics
    pp_foundation_runtime_core
    pp_mesh
    pp_amp_link)

if(PP_BROWSER_BUILD_TESTS)
  add_subdirectory(tests)
endif()
