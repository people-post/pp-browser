# pp-node (people-post/pp-node; projects/capability-repos CR027, CR028): the headless node — apps/node, its add-on
# and ledger capabilities (capabilities/relay, capabilities/mailbox, capabilities/ledger) and the cmake helpers they
# build with (PpNodeServices, PpLedger, the UI-free and link checks). Fetched at its pin (cmake/PpPins.cmake) or from a
# checkout (-DPP_NODE_SOURCE_DIR=…, -DPP_SIBLINGS_DIR=..), never added as a project: this tree adds its folders itself
# (src/CMakeLists.txt, src/app/CMakeLists.txt), so pp-node and its tools build here for the labs and the app's probes,
# under build/src/app/node as before. Its cmake/ joins the module path after this tree's and pp-cpp-core's.
include_guard(GLOBAL)
include(PpPins)
pp_pin_make_available(pp-node FILES_ONLY)
pp_pin_source_dir(pp-node PP_NODE_DIR)
list(APPEND CMAKE_MODULE_PATH "${PP_NODE_DIR}/cmake")
