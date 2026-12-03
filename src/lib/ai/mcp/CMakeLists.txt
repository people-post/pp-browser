pp_browser_add_lib_library(pp_lib_ai_mcp
  SOURCES
    McpClient.cpp
    McpRuntime.cpp
    SchemaAdapter.cpp
  PUBLIC_LIBS
    pp_lib_ai
    pp_foundation_data
    pp_foundation_platform
    CURL::libcurl)

pp_add_test_subdirectory(tests)
