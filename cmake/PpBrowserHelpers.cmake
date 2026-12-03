# Every CMake helper a pp-dude folder calls, loaded once by each entry point (pp-specs cpp-source-layout CS007): the
# root CMakeLists.txt and capabilities/CMakeLists.txt, after include(PpCore). Definitions only: no targets, no cached
# results that depend on what was built before. A folder's own include() of one of these stays harmless.
include(PpCoreWarnings)
include(PpCoreTesting) # pp_add_test_subdirectory (CS008)
include(PpBrowserWarnings)
include(PpBrowserCapability)
include(PpBrowserBase)
include(PpBrowserDomain)
include(PpBrowserFeature)
include(PpBrowserTesting)
