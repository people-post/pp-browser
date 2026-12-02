include(PpBrowserDomain)

# Call media: pp-browser's realtime protocol on the mesh's links — the Amp transport, the per-call
# leg coordinator (bundles, failover, frame crypto). A client of the mesh (its io lane, L4 helpers),
# not part of it (docs/architecture/MESH.md § Extraction). Live's (CR029 move 4b): calls' session and
# pp-call-probe link it. Step 4d: a live seat's attach request on the mesh (LiveRelayAttach), which calls' hop path
# and broadcast's workflows build theirs with. On live's lib, the mesh and Amp only, so it builds headless as the
# rest of live does.
pp_browser_add_domain_library(pp_domain_call_media
  SOURCES
    CallMediaAmpTransport.cpp
    CallMediaLegCoordinator.cpp
    LiveRelayAttach.cpp
  PUBLIC_LIBS
    pp_live_common
    pp_lib_live
    pp_mesh_media_plane
    pp_mesh_shared
    pp_foundation_crypto
    pp_amp_link)

if(PP_BROWSER_BUILD_TESTS)
  # pp_live_testing (live-sessions S2, LS004): the deterministic fake-network simulator live's and calls' tests run the
  # paths on — a manual clock and queue (LiveSim), links with delay, loss, reorder and roaming (SimNet), a media relay
  # and its client (SimRelay), the pair transport with the mesh's dial and circuit reach and NAT kinds (SimPair), the
  # engine port's 40 ms sender (SimEngine). Test binaries only; headless, on what this module links.
  pp_browser_add_domain_library(pp_live_testing
    SOURCES
      testing/LiveSim.cpp
      testing/SimEngine.cpp
      testing/SimGolden.cpp
      testing/SimNet.cpp
      testing/SimPair.cpp
      testing/SimRelay.cpp
      testing/SimTrace.cpp
    PUBLIC_LIBS
      pp_domain_call_media)
  add_subdirectory(tests)
endif()
