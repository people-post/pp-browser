pp_browser_add_foundation_library(pp_foundation_data
  SOURCES
    BackendProfile.cpp
    Config.cpp
    ConfigJson.cpp
    ConfigSecretsStore.cpp
    LlmPreset.cpp
    PlatformDefaults.cpp
    ProfileServices.cpp
    SessionStore.cpp
    UiDemoConfig.cpp
    UserPreferences.cpp
  PUBLIC_LIBS
    pp_core_product_data
    pp_foundation_platform_core
    pp_core_crypto)

pp_add_test_subdirectory(tests)
