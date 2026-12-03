#include "foundation/data/Config.h"
#include "foundation/data/LlmPreset.h"
#include "core/product/DeploymentProfile.h"

#include <cstdlib>
#include <iterator>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <string>

namespace {

class ScopedOrigin {
public:
  explicit ScopedOrigin(const char* value) {
    if (const char* old = std::getenv("PP_BROWSER_ORIGIN")) {
      had_ = true;
      old_ = old;
    }
    set(value);
  }
  ~ScopedOrigin() { set(had_ ? old_.c_str() : nullptr); }

private:
  static void set(const char* value) {
#ifdef _WIN32
    _putenv_s("PP_BROWSER_ORIGIN", value ? value : "");
#else
    if (value) {
      setenv("PP_BROWSER_ORIGIN", value, 1);
    } else {
      unsetenv("PP_BROWSER_ORIGIN");
    }
#endif
  }
  bool had_ = false;
  std::string old_;
};

std::string WriteConfig(const char* name, const std::string& body) {
  const std::string path = (std::filesystem::temp_directory_path() / name).string();
  std::ofstream out(path);
  out << body;
  return path;
}

constexpr const char* kSavedConfig = R"({
  "config_version": 1,
  "backend": { "env": "custom" },
  "llm": { "preset": "brief", "base_url": "https://saved.example.test/api/llm/v1", "model": "xai" },
  "relay": { "base_url": "https://saved.example.test/api/relay" },
  "directory": { "base_url": "https://saved.example.test/api/relay" },
  "registration": { "base_url": "https://saved.example.test/api/relay" },
  "promoted_mcp": { "url": "https://saved.example.test/mcp", "set_by_user": true }
})";

} // namespace

TEST(ConfigOriginTest, EnvOverridesSavedBackendUrls) {
  pp::core::ResetActiveBackendForTest();
  ScopedOrigin origin("https://backend.example.test");
  const std::string path = WriteConfig("pp_browser_config_origin_env.json", kSavedConfig);
  auto loaded = pbr::Config::LoadFromFile(path);
  ASSERT_TRUE(static_cast<bool>(loaded));
  EXPECT_EQ(loaded->llm.base_url, "https://backend.example.test/api/llm/v1");
  EXPECT_EQ(loaded->relay.base_url, "https://backend.example.test/api/relay");
  EXPECT_EQ(loaded->registration.base_url, "https://backend.example.test/api/relay");
  // Changed by profile-model P2 (#744): the promoted MCP is the user's. The origin only seeds it, so an address the
  // file holds stays (it used to be replaced by the origin's /mcp on every start and written back).
  EXPECT_EQ(loaded->promoted_mcp.url, "https://saved.example.test/mcp");
  std::filesystem::remove(path);
}

TEST(ConfigOriginTest, SavedUrlsWinOverCompiledDefaultWhenEnvUnset) {
  pp::core::ResetActiveBackendForTest();
  ScopedOrigin origin(nullptr);
  const std::string path = WriteConfig("pp_browser_config_origin_saved.json", kSavedConfig);
  auto loaded = pbr::Config::LoadFromFile(path);
  ASSERT_TRUE(static_cast<bool>(loaded));
  // The brief preset always derives its LLM URL from the origin; the other endpoints keep saved values.
  EXPECT_EQ(loaded->llm.base_url, pp::core::BriefLlmBaseUrl());
  EXPECT_EQ(loaded->relay.base_url, "https://saved.example.test/api/relay");
  EXPECT_EQ(loaded->promoted_mcp.url, "https://saved.example.test/mcp");
  std::filesystem::remove(path);
}

TEST(ConfigOriginTest, EnvLeavesCustomLlmEndpointAlone) {
  ScopedOrigin origin("https://backend.example.test");
  const std::string path = WriteConfig(
      "pp_browser_config_origin_custom.json",
      R"({ "config_version": 1, "llm": { "preset": "custom", "base_url": "https://proxy.example.test/v1" } })");
  auto loaded = pbr::Config::LoadFromFile(path);
  ASSERT_TRUE(static_cast<bool>(loaded));
  EXPECT_EQ(loaded->llm.base_url, "https://proxy.example.test/v1");
  EXPECT_EQ(loaded->relay.base_url, "https://backend.example.test/api/relay");
  std::filesystem::remove(path);
}

TEST(ConfigOriginTest, NoOriginLeavesBackendUrlsEmpty) {
  const pbr::AppConfig defaults = pbr::Config::DefaultAppConfigFor("");
  EXPECT_TRUE(defaults.llm.base_url.empty());
  EXPECT_TRUE(defaults.relay.base_url.empty());
  EXPECT_TRUE(defaults.directory.base_url.empty());
  EXPECT_TRUE(defaults.registration.base_url.empty());
  EXPECT_FALSE(defaults.promoted_mcp.IsConfigured());
}

namespace {

constexpr const char* kBackendProdConfig = R"({
  "config_version": 1,
  "backend": { "env": "prod" },
  "relay": { "base_url": "https://custom.example.test/api/relay" },
  "directory": { "base_url": "https://custom.example.test/api/relay" },
  "registration": { "base_url": "https://custom.example.test/api/relay" }
})";

} // namespace

// Prod in a store build; a tester build's fallback (staging, else dev, else custom) — never prod (release-compatibility
// RC022).
TEST(ConfigBackendTest, BackendEnvParsesAndDefaultsToProd) {
  pp::core::ResetActiveBackendForTest();
  ScopedOrigin origin(nullptr);
  const std::string path = WriteConfig("pp_browser_config_backend_default.json", R"({"config_version": 1})");
  auto loaded = pbr::Config::LoadFromFile(path);
  ASSERT_TRUE(static_cast<bool>(loaded));
  EXPECT_EQ(loaded->backend.env,
            pp::core::BackendEnvName(pp::core::FallbackBackendIn(pp::core::BuildCompiledOrigins())));
  EXPECT_EQ(loaded->backend.env == "prod", !pp::core::IsTesterBuild());
  std::filesystem::remove(path);
  pp::core::ResetActiveBackendForTest();
}

TEST(ConfigBackendTest, ProdIgnoresSavedUrlsButKeepsThemForSave) {
  pp::core::ResetActiveBackendForTest();
  ScopedOrigin origin(nullptr);
  const std::string path = WriteConfig("pp_browser_config_backend_prod.json", kBackendProdConfig);
  auto loaded = pbr::Config::LoadFromFile(path);
  ASSERT_TRUE(static_cast<bool>(loaded));
  EXPECT_EQ(loaded->relay.base_url, pp::core::BriefRelayBaseUrl());
  EXPECT_EQ(loaded->registration.base_url, pp::core::BriefRelayBaseUrl());
  EXPECT_TRUE(loaded->backend.has_saved_urls);
  EXPECT_EQ(loaded->backend.saved_relay.base_url, "https://custom.example.test/api/relay");

  const std::string out = (std::filesystem::temp_directory_path() / "pp_browser_config_backend_out.json").string();
  ASSERT_TRUE(static_cast<bool>(pbr::Config::SaveToFile(out, *loaded)));
  std::string text;
  {
    std::ifstream in(out);
    text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  }
  EXPECT_NE(text.find("custom.example.test"), std::string::npos) << "saved custom URLs survive a save";
  std::filesystem::remove(path);
  std::filesystem::remove(out);
  pp::core::ResetActiveBackendForTest();
}

TEST(ConfigRelayContentSha256Test, DefaultsToTheBuildDefaultAndTheFileOverridesIt) {
  pp::core::ResetActiveBackendForTest();
  ScopedOrigin origin(nullptr);
  EXPECT_EQ(pbr::Config::DefaultAppConfig().relay_content_sha256, pp::core::CompiledRelayContentSha256());

  const std::string path =
      WriteConfig("pp_browser_config_sha_on.json", R"({"config_version": 1, "relay": {"content_sha256": true}})");
  auto on = pbr::Config::LoadFromFile(path);
  ASSERT_TRUE(static_cast<bool>(on));
  EXPECT_TRUE(on->relay_content_sha256);

  const std::string off_path =
      WriteConfig("pp_browser_config_sha_off.json", R"({"config_version": 1, "relay": {"content_sha256": false}})");
  auto off = pbr::Config::LoadFromFile(off_path);
  ASSERT_TRUE(static_cast<bool>(off));
  EXPECT_FALSE(off->relay_content_sha256);
  std::filesystem::remove(path);
  std::filesystem::remove(off_path);
  pp::core::ResetActiveBackendForTest();
}

TEST(ConfigRelayContentSha256Test, IsWrittenOnlyWhenOn) {
  pp::core::ResetActiveBackendForTest();
  ScopedOrigin origin(nullptr);
  const std::string out = (std::filesystem::temp_directory_path() / "pp_browser_config_sha_out.json").string();
  pbr::AppConfig config = pbr::Config::DefaultAppConfig();
  const auto saved_text = [&] {
    EXPECT_TRUE(static_cast<bool>(pbr::Config::SaveToFile(out, config)));
    std::ifstream in(out);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  };
  config.relay_content_sha256 = false;
  EXPECT_EQ(saved_text().find("content_sha256"), std::string::npos);
  config.relay_content_sha256 = true;
  EXPECT_NE(saved_text().find("content_sha256"), std::string::npos);
  auto reloaded = pbr::Config::LoadFromFile(out);
  ASSERT_TRUE(static_cast<bool>(reloaded));
  EXPECT_TRUE(reloaded->relay_content_sha256);
  std::filesystem::remove(out);
  pp::core::ResetActiveBackendForTest();
}

// Our other relays (multi-relay R2; CONFIGURATION.md `relay.extra_base_urls`): read whatever the backend, written
// back only when set.
TEST(ConfigRelayExtraBaseUrlsTest, AreReadOnAnyBackendAndWrittenBackOnlyWhenSet) {
  pp::core::ResetActiveBackendForTest();
  ScopedOrigin origin(nullptr);
  const std::string path =
      WriteConfig("pp_browser_config_extra_relays.json",
                  R"({"config_version": 1, "relay": {"extra_base_urls": ["https://b.example/api/relay", "", 7]}})");
  auto loaded = pbr::Config::LoadFromFile(path);
  ASSERT_TRUE(static_cast<bool>(loaded));
  EXPECT_EQ(loaded->relay_extra_base_urls, std::vector<std::string>({"https://b.example/api/relay"}));

  const std::string out = (std::filesystem::temp_directory_path() / "pp_browser_config_extra_out.json").string();
  ASSERT_TRUE(static_cast<bool>(pbr::Config::SaveToFile(out, *loaded)));
  auto reloaded = pbr::Config::LoadFromFile(out);
  ASSERT_TRUE(static_cast<bool>(reloaded));
  EXPECT_EQ(reloaded->relay_extra_base_urls, loaded->relay_extra_base_urls);

  pbr::AppConfig none = pbr::Config::DefaultAppConfig();
  ASSERT_TRUE(static_cast<bool>(pbr::Config::SaveToFile(out, none)));
  std::string text;
  {
    std::ifstream in(out); // closed before the remove: Windows refuses to delete an open file
    text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  }
  EXPECT_EQ(text.find("extra_base_urls"), std::string::npos);
  std::filesystem::remove(path);
  std::filesystem::remove(out);
  pp::core::ResetActiveBackendForTest();
}

TEST(ConfigBackendTest, CustomUsesSavedUrls) {
  pp::core::ResetActiveBackendForTest();
  ScopedOrigin origin(nullptr);
  const std::string path = WriteConfig("pp_browser_config_backend_custom.json",
                                       R"({"config_version": 1, "backend": {"env": "custom"},
          "relay": {"base_url": "https://custom.example.test/api/relay"}})");
  auto loaded = pbr::Config::LoadFromFile(path);
  ASSERT_TRUE(static_cast<bool>(loaded));
  EXPECT_EQ(loaded->relay.base_url, "https://custom.example.test/api/relay");
  EXPECT_FALSE(loaded->backend.has_saved_urls);
  std::filesystem::remove(path);
  pp::core::ResetActiveBackendForTest();
}

TEST(ConfigBackendTest, EnvOriginBeatsCustomBackend) {
  pp::core::ResetActiveBackendForTest();
  ScopedOrigin origin("https://backend.example.test");
  const std::string path = WriteConfig("pp_browser_config_backend_env_wins.json",
                                       R"({"config_version": 1, "backend": {"env": "custom"},
          "relay": {"base_url": "https://custom.example.test/api/relay"}})");
  auto loaded = pbr::Config::LoadFromFile(path);
  ASSERT_TRUE(static_cast<bool>(loaded));
  EXPECT_EQ(loaded->relay.base_url, "https://backend.example.test/api/relay");
  EXPECT_EQ(loaded->backend.saved_relay.base_url, "https://custom.example.test/api/relay");
  std::filesystem::remove(path);
  pp::core::ResetActiveBackendForTest();
}

TEST(ConfigBackendTest, ReloadAfterChoosingAnotherBackendKeepsTheLatchedOne) {
  pp::core::ResetActiveBackendForTest();
  ScopedOrigin origin(nullptr);
  const std::string path = WriteConfig("pp_browser_config_backend_latch.json", kBackendProdConfig);
  ASSERT_TRUE(static_cast<bool>(pbr::Config::LoadFromFile(path)));
  const std::string switched = WriteConfig("pp_browser_config_backend_latch2.json",
                                           R"({"config_version": 1, "backend": {"env": "custom"},
          "relay": {"base_url": "https://custom.example.test/api/relay"}})");
  auto loaded = pbr::Config::LoadFromFile(switched);
  ASSERT_TRUE(static_cast<bool>(loaded));
  EXPECT_EQ(loaded->backend.env, "custom") << "the pick is kept for the next start";
  EXPECT_EQ(pp::core::ActiveBackend(),
            pp::core::ResolveLatchedBackend(pbr::BackendEnv::Prod, pp::core::BuildCompiledOrigins()))
      << "this run keeps its backend";
  EXPECT_EQ(loaded->relay.base_url, pp::core::BriefRelayBaseUrl());
  std::filesystem::remove(path);
  std::filesystem::remove(switched);
  pp::core::ResetActiveBackendForTest();
}

// Multi-relay MR008, SIGNED_FORMATS § 3.3: a custom backend's relay address carries its relay id (`relay.relay_id`,
// `registration.relay_id`); prod / qa take the build's.
TEST(ConfigRelayIdTest, ACustomBackendNamesItsRelaysIdAndWritesItBack) {
  pp::core::ResetActiveBackendForTest();
  ScopedOrigin origin(nullptr);
  const std::string path = WriteConfig("pp_browser_config_relay_peer_id.json",
                                       R"({"config_version": 1, "backend": {"env": "custom"},
          "relay": {"base_url": "https://custom.example.test/api/relay", "relay_id": "relay:AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8"},
          "registration": {"base_url": "https://custom.example.test/api/relay", "relay_id": "relay:AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8"}})");
  auto loaded = pbr::Config::LoadFromFile(path);
  ASSERT_TRUE(static_cast<bool>(loaded));
  EXPECT_EQ(loaded->relay.relay_id, "relay:AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8");
  EXPECT_EQ(loaded->registration.relay_id, "relay:AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8");
  const std::string out = (std::filesystem::temp_directory_path() / "pp_browser_config_peer_id_out.json").string();
  ASSERT_TRUE(static_cast<bool>(pbr::Config::SaveToFile(out, *loaded)));
  pp::core::ResetActiveBackendForTest();
  auto reloaded = pbr::Config::LoadFromFile(out);
  ASSERT_TRUE(static_cast<bool>(reloaded));
  EXPECT_EQ(reloaded->relay.relay_id, "relay:AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8");
  std::filesystem::remove(path);
  std::filesystem::remove(out);
  pp::core::ResetActiveBackendForTest();
}
