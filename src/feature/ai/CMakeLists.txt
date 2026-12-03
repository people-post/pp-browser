pp_browser_add_feature_library(pp_feature_ai
  SOURCES
    AgentSession.cpp
    AgentSessions.cpp
    AgentUiPorts.cpp
    AiTurnPool.cpp
    ArticleFeedFetch.cpp
    SharedMcpTools.cpp
    TurnExecutor.cpp
  PUBLIC_LIBS
    pp_lib_ai_tools
    CURL::libcurl)

pp_add_test_subdirectory(tests)
