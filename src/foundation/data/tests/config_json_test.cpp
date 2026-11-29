#include "foundation/crypto/CryptoConstants.h"
#include "foundation/data/ConfigJson.h"
#include "foundation/data/UserPreferences.h"
#include "common/ValueJson.h"
#include "foundation/platform/ICredentialStore.h"

#include <gtest/gtest.h>
#include "common/PbrCompat.h"

// Keys from before a rename (`mcp`, `libp2p`) are not read: pre-release, no leftover config is carried over.
TEST(ConfigJsonTest, ParsesTheCurrentKeysOnly) {
  auto old_keys = pbr::TryParseObject(R"({
    "mcp": { "url": "https://old.example/mcp" },
    "libp2p": { "mesh_publish": true },
    "mcp_servers": [
      { "id": "custom-a", "url": "https://custom.example/mcp" }
    ]
  })");
  ASSERT_TRUE(old_keys.has_value());

  pbr::AppConfig config;
  const pbr::AppConfig untouched = config;
  pbr::AppConfigFromObject(*old_keys, config);
  EXPECT_EQ(config.promoted_mcp.url, untouched.promoted_mcp.url);
  EXPECT_EQ(config.mesh.mesh_publish, untouched.mesh.mesh_publish);
  ASSERT_EQ(config.mcp_servers.size(), 1u);
  EXPECT_EQ(config.mcp_servers[0].id, "custom-a");

  auto modern = pbr::TryParseObject(R"({
    "promoted_mcp": { "url": "https://promoted.example/mcp" },
    "mcp_servers": [
      { "id": "b", "command": "mock", "enabled": true }
    ],
    "relay": { "base_url": "https://relay.example" },
    "directory": { "base_url": "" },
    "registration": { "base_url": "" }
  })");
  ASSERT_TRUE(modern.has_value());

  pbr::AppConfigFromObject(*modern, config);
  EXPECT_EQ(config.promoted_mcp.url, "https://promoted.example/mcp");
  ASSERT_EQ(config.mcp_servers.size(), 1u);
  EXPECT_EQ(config.mcp_servers[0].command, "mock");
  EXPECT_EQ(config.relay.base_url, "https://relay.example");
}

TEST(ConfigJsonTest, EmitsModernConfigKeys) {
  pbr::AppConfig config;
  config.promoted_mcp.url = "https://promoted.example/mcp";
  config.promoted_mcp.user_set = true;

  const pbr::Object out = pbr::AppConfigToObject(config);
  EXPECT_FALSE(out.contains("promoted_mcp")) << "the user's is the profile's (services.json, profile-model PM011)";
  EXPECT_FALSE(out.contains("mcp"));
}

TEST(ConfigJsonTest, ResolvesPromotedMcpFallbacks) {
  pbr::AppConfig defaults;
  defaults.promoted_mcp.url = "https://backend.example.test/mcp";

  EXPECT_EQ(pbr::ResolvePromotedMcp(defaults, defaults).url, "https://backend.example.test/mcp");

  pbr::AppConfig empty_promoted;
  EXPECT_EQ(pbr::ResolvePromotedMcp(empty_promoted, defaults).url, "https://backend.example.test/mcp");
}

TEST(ConfigJsonTest, RoundTripsMeshRoleFields) {
  pbr::AppConfig config;
  config.mesh.node_enabled = false;
  config.mesh.bootstrap_peers = {
      "/ip4/3.208.41.58/udp/443/adp/2/p2p/12D3KooWCmqCKgBL47m25WzUgiAPayf3GqKiRosmPvAqp2MQUFYR"};
  config.mesh.prefer_contacts_for_routing = false;
  config.mesh.direct_connections = pp::mesh::DirectAudience::Friendly;
  config.mesh.trusted_relays_only = true;
  config.mesh.reachable_without_relay = true;
  config.mesh.mesh_enabled = false;
  config.mesh.amp_udp_port = 18518;
  config.mesh.capabilities.circuit_relay = true;
  config.mesh.capabilities.media_relay = false;
  config.mesh.capabilities.dht = true;
  config.mesh.capabilities.ledger_gateway = true;
  config.mesh.dht.record_ttl_seconds = 7200;
  config.mesh.dht.find_peer_timeout_ms = 8000;
  config.mesh.pricing.media_relay.mode = "volunteer";
  config.mesh.media_relay_budget.default_per_user_up_bps = 12345;
  config.mesh.media_relay_video.serve_levels = {2};
  config.mesh.media_relay_video.carry_levels = 1;
  config.mesh.media_relay_video.strict = true;
  config.mesh.capacity.links = 20000;
  config.mesh.capacity.group_calls = 64;

  const pbr::Object out = pbr::AppConfigToObject(config);
  ASSERT_TRUE(out.contains("mesh"));
  const pbr::Object* mesh = out.getObject("mesh");
  ASSERT_NE(mesh, nullptr);
  EXPECT_EQ(mesh->getIf<bool>("node_enabled"), false);
  EXPECT_FALSE(mesh->contains("listen_multiaddr"));
  EXPECT_FALSE(mesh->contains("enable_amp_stack"));
  EXPECT_FALSE(mesh->contains("max_connections"));
  ASSERT_NE(mesh->getArray("bootstrap_peers"), nullptr);
  EXPECT_EQ(mesh->getArray("bootstrap_peers")->elements.size(), 1u);
  EXPECT_EQ(mesh->getIf<bool>("prefer_contacts_for_routing"), false);
  EXPECT_EQ(mesh->getString("direct_connections"), "friendly");
  EXPECT_EQ(mesh->getIf<bool>("mesh_enabled"), false);
  EXPECT_EQ(mesh->getNonNegInt("amp_udp_port"), 18518);
  const pbr::Object* caps = mesh->getObject("capabilities");
  ASSERT_NE(caps, nullptr);
  EXPECT_EQ(caps->getIf<bool>("circuit_relay"), true);
  EXPECT_EQ(caps->getIf<bool>("media_relay"), false);
  EXPECT_EQ(caps->getIf<bool>("dht"), true);
  EXPECT_EQ(caps->getIf<bool>("ledger_gateway"), true);
  const pbr::Object* dht = mesh->getObject("dht");
  ASSERT_NE(dht, nullptr);
  EXPECT_EQ(dht->getNonNegInt("record_ttl_seconds"), 7200);

  pbr::AppConfig parsed;
  pbr::AppConfigFromObject(out, parsed);
  EXPECT_FALSE(parsed.mesh.node_enabled);
  ASSERT_EQ(parsed.mesh.bootstrap_peers.size(), 1u);
  EXPECT_EQ(parsed.mesh.bootstrap_peers[0], config.mesh.bootstrap_peers[0]);
  EXPECT_FALSE(parsed.mesh.prefer_contacts_for_routing);
  EXPECT_EQ(parsed.mesh.direct_connections, pp::mesh::DirectAudience::Friendly);
  EXPECT_TRUE(parsed.mesh.trusted_relays_only);
  EXPECT_TRUE(parsed.mesh.reachable_without_relay);
  EXPECT_FALSE(parsed.mesh.mesh_enabled);
  EXPECT_EQ(parsed.mesh.amp_udp_port, 18518);
  EXPECT_TRUE(parsed.mesh.capabilities.circuit_relay);
  EXPECT_FALSE(parsed.mesh.capabilities.media_relay);
  EXPECT_TRUE(parsed.mesh.capabilities.dht);
  EXPECT_TRUE(parsed.mesh.capabilities.ledger_gateway);
  EXPECT_EQ(parsed.mesh.dht.record_ttl_seconds, 7200);
  EXPECT_EQ(parsed.mesh.dht.find_peer_timeout_ms, 8000);
  EXPECT_EQ(parsed.mesh.media_relay_budget.default_per_user_up_bps, 12345);
  EXPECT_EQ(parsed.mesh.media_relay_video.serve_levels, std::vector<int>{2});
  EXPECT_EQ(parsed.mesh.media_relay_video.carry_levels, 1);
  EXPECT_TRUE(parsed.mesh.media_relay_video.strict);
  EXPECT_EQ(parsed.mesh.capacity.links, 20000u);
  EXPECT_EQ(parsed.mesh.capacity.group_calls, 64u);
  EXPECT_EQ(parsed.mesh.capacity.reservations, 0u) << "unset keeps the default";
}

TEST(ConfigJsonTest, RoundTripsDirectoryProviders) {
  pbr::AppConfig config;
  config.directory.base_url = "https://primary.example/api/relay";
  config.directory.transport = "http";
  config.directory.providers = {{"https://a.example/api/relay", "http"}, {"https://b.example/api/relay", "http"}};

  const pbr::Object out = pbr::AppConfigToObject(config);
  const pbr::Object* directory = out.getObject("directory");
  ASSERT_NE(directory, nullptr);
  ASSERT_NE(directory->getArray("providers"), nullptr);
  EXPECT_EQ(directory->getArray("providers")->elements.size(), 2u);

  pbr::AppConfig parsed;
  pbr::AppConfigFromObject(out, parsed);
  ASSERT_EQ(parsed.directory.providers.size(), 2u);
  EXPECT_EQ(parsed.directory.providers[0].base_url, "https://a.example/api/relay");
  EXPECT_EQ(parsed.directory.base_url, "https://primary.example/api/relay");

  pbr::DirectoryConfig providers_only;
  providers_only.providers = {{"https://only.example", "http"}};
  pbr::NormalizeDirectoryConfig(providers_only);
  EXPECT_EQ(providers_only.base_url, "https://only.example");
  ASSERT_EQ(pbr::EffectiveDirectoryProviders(providers_only).size(), 1u);
}

TEST(ConfigJsonTest, ProfilePrefsSidebarFieldsDefaultWhenAbsentAndRoundTrip) {
  // Preferences written before the sidebar fields existed must still load with defaults.
  auto legacy = pbr::TryParseObject(R"({ "schema_version": 14, "appearance": "dark" })");
  ASSERT_TRUE(legacy.has_value());
  pbr::ProfilePreferences loaded;
  loaded.sidebar_width_dp = 999;
  loaded.sidebar_collapsed = true;
  loaded.auxiliary_width_dp = 999;
  pbr::ProfilePrefsFromObject(*legacy, loaded);
  EXPECT_EQ(loaded.appearance, "dark");
  EXPECT_EQ(loaded.sidebar_width_dp, 320);
  EXPECT_FALSE(loaded.sidebar_collapsed);
  EXPECT_EQ(loaded.auxiliary_width_dp, 320);
  EXPECT_FALSE(loaded.show_advanced_settings) << "technical options stay hidden unless the user opted in";

  pbr::ProfilePreferences edited;
  edited.show_advanced_settings = true;
  edited.sidebar_width_dp = 360;
  edited.sidebar_collapsed = true;
  edited.auxiliary_width_dp = 400;
  pbr::ProfilePreferences parsed;
  pbr::ProfilePrefsFromObject(pbr::ProfilePrefsToObject(edited), parsed);
  EXPECT_EQ(parsed.sidebar_width_dp, 360);
  EXPECT_TRUE(parsed.sidebar_collapsed);
  EXPECT_EQ(parsed.auxiliary_width_dp, 400);
  EXPECT_TRUE(parsed.show_advanced_settings);
}

TEST(ConfigJsonTest, ProfilePrefsInvitePoliciesDefaultToEveryone) {
  pbr::ProfilePreferences fresh;
  EXPECT_EQ(fresh.call_invite_policy, "everyone");
  EXPECT_EQ(fresh.group_invite_policy, "everyone");
  EXPECT_EQ(pbr::UserPreferences::DefaultProfile().call_invite_policy, "everyone");
  EXPECT_EQ(pbr::UserPreferences::DefaultProfile().group_invite_policy, "everyone");

  auto parse = [](const char* json) {
    auto object = pbr::TryParseObject(json);
    EXPECT_TRUE(object.has_value());
    pbr::ProfilePreferences prefs;
    pbr::ProfilePrefsFromObject(*object, prefs);
    return prefs;
  };
  // The stored value stands (release 1 keeps no one-time reset from before it, RC017); a missing key reads as
  // everyone.
  const auto kept =
      parse(R"({ "schema_version": 16, "call_invite_policy": "contacts_only", "group_invite_policy": "nobody" })");
  EXPECT_EQ(kept.call_invite_policy, "contacts_only");
  EXPECT_EQ(kept.group_invite_policy, "nobody");
  const auto nobody = parse(R"({ "schema_version": 16, "call_invite_policy": "nobody" })");
  EXPECT_EQ(nobody.call_invite_policy, "nobody");
  EXPECT_EQ(nobody.group_invite_policy, "everyone");
  EXPECT_EQ(parse(R"({ "schema_version": 16 })").call_invite_policy, "everyone");
  EXPECT_EQ(parse(R"({ "schema_version": 16 })").group_invite_policy, "everyone");

  // A saved file survives a round trip unchanged.
  pbr::ProfilePreferences edited;
  edited.call_invite_policy = "contacts_only";
  pbr::ProfilePreferences round;
  pbr::ProfilePrefsFromObject(pbr::ProfilePrefsToObject(edited), round);
  EXPECT_EQ(round.call_invite_policy, "contacts_only");
}

TEST(ConfigJsonTest, ProfilePrefsHomeWidgetsHiddenDefaultsEmptyAndRoundTrips) {
  // Edit Home (DESIGN-pp-ui 8.16): the widgets switched off, device-only; absent = every widget shown.
  auto absent = pbr::TryParseObject(R"({ "schema_version": 14 })");
  ASSERT_TRUE(absent.has_value());
  pbr::ProfilePreferences loaded;
  loaded.home_widgets_hidden = {"stale"};
  pbr::ProfilePrefsFromObject(*absent, loaded);
  EXPECT_TRUE(loaded.home_widgets_hidden.empty());

  pbr::ProfilePreferences edited;
  edited.home_widgets_hidden = {"brief", "new_people"};
  pbr::ProfilePreferences parsed;
  pbr::ProfilePrefsFromObject(pbr::ProfilePrefsToObject(edited), parsed);
  EXPECT_EQ(parsed.home_widgets_hidden, (std::vector<std::string>{"brief", "new_people"}));

  // Edit Home's order: absent reads back as none (the default order), a written one comes back as it was.
  EXPECT_TRUE(loaded.home_widgets_order.empty());
  edited.home_widgets_order = {"brief", "favorites", "calls"};
  pbr::ProfilePreferences ordered;
  pbr::ProfilePrefsFromObject(pbr::ProfilePrefsToObject(edited), ordered);
  EXPECT_EQ(ordered.home_widgets_order, (std::vector<std::string>{"brief", "favorites", "calls"}));
}

TEST(ConfigJsonTest, ProfilePrefsStarredContactsRoundTripInStarOrder) {
  // Starred contacts (常用联系人) are kept in the order they were starred; absent reads back as none, a repeat once.
  auto absent = pbr::TryParseObject(R"({ "schema_version": 14 })");
  ASSERT_TRUE(absent.has_value());
  pbr::ProfilePreferences loaded;
  loaded.starred_contacts = {"stale"};
  pbr::ProfilePrefsFromObject(*absent, loaded);
  EXPECT_TRUE(loaded.starred_contacts.empty());

  pbr::ProfilePreferences edited;
  edited.starred_contacts = {"c-2", "c-1"};
  pbr::ProfilePreferences parsed;
  pbr::ProfilePrefsFromObject(pbr::ProfilePrefsToObject(edited), parsed);
  EXPECT_EQ(parsed.starred_contacts, (std::vector<std::string>{"c-2", "c-1"}));

  auto repeated = pbr::TryParseObject(R"({ "starred_contacts": ["a", "", "b", "a", 3] })");
  ASSERT_TRUE(repeated.has_value());
  pbr::ProfilePreferences cleaned;
  pbr::ProfilePrefsFromObject(*repeated, cleaned);
  EXPECT_EQ(cleaned.starred_contacts, (std::vector<std::string>{"a", "b"}));
}

TEST(ConfigJsonTest, ProfilePrefsRecoveryPhraseSeenRoundTripsAndDefaultsOff) {
  // Home's Security widget: absent (a fresh profile) reads as not yet seen; once set it stays set.
  auto absent = pbr::TryParseObject(R"({ "schema_version": 14 })");
  ASSERT_TRUE(absent.has_value());
  pbr::ProfilePreferences loaded;
  loaded.recovery_phrase_seen = true;
  pbr::ProfilePrefsFromObject(*absent, loaded);
  EXPECT_FALSE(loaded.recovery_phrase_seen);

  pbr::ProfilePreferences edited;
  edited.recovery_phrase_seen = true;
  pbr::ProfilePreferences parsed;
  pbr::ProfilePrefsFromObject(pbr::ProfilePrefsToObject(edited), parsed);
  EXPECT_TRUE(parsed.recovery_phrase_seen);
}

TEST(ConfigJsonTest, ProfilePrefsUnlockGraceMinutesRoundTripsAndRejectsOddValues) {
  // PIN grace window (#21): absent reads 15; 0/5/15/60/-1 (always) round-trip; anything else reads back as 15.
  auto absent = pbr::TryParseObject(R"({ "schema_version": 14 })");
  ASSERT_TRUE(absent.has_value());
  pbr::ProfilePreferences loaded;
  loaded.unlock_grace_minutes = 60;
  pbr::ProfilePrefsFromObject(*absent, loaded);
  EXPECT_EQ(loaded.unlock_grace_minutes, 15);

  for (int minutes : {0, 5, 15, 60, pbr::kUnlockGraceAlways}) {
    pbr::ProfilePreferences edited;
    edited.unlock_grace_minutes = minutes;
    pbr::ProfilePreferences parsed;
    pbr::ProfilePrefsFromObject(pbr::ProfilePrefsToObject(edited), parsed);
    EXPECT_EQ(parsed.unlock_grace_minutes, minutes);
  }

  for (const char* odd_json :
       {R"({ "unlock_grace_minutes": 7 })", R"({ "unlock_grace_minutes": -2 })", R"({ "unlock_grace_minutes": -60 })",
        R"({ "unlock_grace_minutes": 100000 })", R"({ "unlock_grace_minutes": "15" })"}) {
    auto odd = pbr::TryParseObject(odd_json);
    ASSERT_TRUE(odd.has_value());
    pbr::ProfilePreferences parsed;
    parsed.unlock_grace_minutes = 0;
    pbr::ProfilePrefsFromObject(*odd, parsed);
    EXPECT_EQ(parsed.unlock_grace_minutes, 15) << odd_json;
  }
}

TEST(ConfigJsonTest, ProfilePrefsPinDigitsUnknownWhenAbsentAndRejectsOddValues) {
  // DEV/PLAN-pin-gate-redesign.md B: absent = unknown (no schema bump); 0 (a text PIN) and 4..8 round-trip; anything
  // else reads back as unknown.
  auto absent = pbr::TryParseObject(R"({ "schema_version": 14 })");
  ASSERT_TRUE(absent.has_value());
  pbr::ProfilePreferences loaded;
  loaded.pin_digits = 6;
  pbr::ProfilePrefsFromObject(*absent, loaded);
  EXPECT_EQ(loaded.pin_digits, std::nullopt);
  EXPECT_FALSE(pbr::ProfilePrefsToObject(loaded).getIf<int64_t>("pin_digits").has_value()) << "unknown is not written";

  for (int digits : {0, 6}) {
    pbr::ProfilePreferences edited;
    edited.pin_digits = digits;
    pbr::ProfilePreferences parsed;
    pbr::ProfilePrefsFromObject(pbr::ProfilePrefsToObject(edited), parsed);
    EXPECT_EQ(parsed.pin_digits, digits);
  }

  for (const char* odd_json :
       {R"({ "pin_digits": 3 })", R"({ "pin_digits": 9 })", R"({ "pin_digits": -1 })", R"({ "pin_digits": true })"}) {
    auto odd = pbr::TryParseObject(odd_json);
    ASSERT_TRUE(odd.has_value());
    pbr::ProfilePreferences parsed;
    parsed.pin_digits = 6;
    pbr::ProfilePrefsFromObject(*odd, parsed);
    EXPECT_EQ(parsed.pin_digits, std::nullopt) << odd_json;
  }
}

TEST(ConfigJsonTest, ProfilePrefsComposerVoiceModeLastRoundTripsAndDefaultsOff) {
  // Additive optional device-local boolean (no schema bump): absent reads false (keyboard); once set it stays set.
  pbr::ProfilePreferences fresh;
  EXPECT_FALSE(fresh.composer_voice_mode_last);

  pbr::ProfilePreferences edited;
  edited.composer_voice_mode_last = true;
  pbr::ProfilePreferences parsed;
  pbr::ProfilePrefsFromObject(pbr::ProfilePrefsToObject(edited), parsed);
  EXPECT_TRUE(parsed.composer_voice_mode_last);

  auto absent = pbr::TryParseObject(R"({ "schema_version": 16 })");
  ASSERT_TRUE(absent.has_value());
  pbr::ProfilePreferences loaded;
  loaded.composer_voice_mode_last = true;
  pbr::ProfilePrefsFromObject(*absent, loaded);
  EXPECT_FALSE(loaded.composer_voice_mode_last);
}

TEST(ConfigJsonTest, ProfilePrefsAccountSyncPendingRoundTripsAndAbsentMeansNotPending) {
  pbr::ProfilePreferences fresh;
  EXPECT_FALSE(fresh.account_sync_pending);

  pbr::ProfilePreferences edited;
  edited.account_sync_pending = true;
  pbr::ProfilePreferences parsed;
  pbr::ProfilePrefsFromObject(pbr::ProfilePrefsToObject(edited), parsed);
  EXPECT_TRUE(parsed.account_sync_pending);

  auto absent = pbr::TryParseObject(R"({ "schema_version": 16 })");
  ASSERT_TRUE(absent.has_value());
  pbr::ProfilePreferences loaded;
  loaded.account_sync_pending = true;
  pbr::ProfilePrefsFromObject(*absent, loaded);
  EXPECT_FALSE(loaded.account_sync_pending);
}

TEST(ConfigJsonTest, ProfilePrefsOldFileWithoutComposerVoiceModeReadsUnchanged) {
  auto old_file = pbr::TryParseObject(R"({ "schema_version": 16, "theme": "themes/base.rcss", "language": "en",
                                           "pin_digits": 6, "show_notifications": false })");
  ASSERT_TRUE(old_file.has_value());
  pbr::ProfilePreferences parsed;
  pbr::ProfilePrefsFromObject(*old_file, parsed);
  EXPECT_FALSE(parsed.composer_voice_mode_last);
  EXPECT_EQ(parsed.schema_version, 16);
  EXPECT_EQ(parsed.language, "en");
  EXPECT_EQ(parsed.pin_digits, 6);
  EXPECT_FALSE(parsed.show_notifications);
}

TEST(ConfigJsonTest, ProfilePrefsHomeShowDynamicRoundTripsAndDefaultsOff) {
  // Minimal AI-first Home: absent (a fresh or pre-existing profile) reads off; once set it stays set.
  auto absent = pbr::TryParseObject(R"({ "schema_version": 14 })");
  ASSERT_TRUE(absent.has_value());
  pbr::ProfilePreferences loaded;
  loaded.home_show_dynamic = true;
  pbr::ProfilePrefsFromObject(*absent, loaded);
  EXPECT_FALSE(loaded.home_show_dynamic);

  pbr::ProfilePreferences edited;
  edited.home_show_dynamic = true;
  pbr::ProfilePreferences parsed;
  pbr::ProfilePrefsFromObject(pbr::ProfilePrefsToObject(edited), parsed);
  EXPECT_TRUE(parsed.home_show_dynamic);
}

TEST(ConfigJsonTest, ProfilePrefsHomeAnimatedLogoRoundTripsAndDefaultsOn) {
  auto absent = pbr::TryParseObject(R"({ "schema_version": 14 })");
  ASSERT_TRUE(absent.has_value());
  pbr::ProfilePreferences loaded;
  loaded.home_animated_logo = false;
  pbr::ProfilePrefsFromObject(*absent, loaded);
  EXPECT_TRUE(loaded.home_animated_logo);

  pbr::ProfilePreferences edited;
  edited.home_animated_logo = false;
  pbr::ProfilePreferences parsed;
  pbr::ProfilePrefsFromObject(pbr::ProfilePrefsToObject(edited), parsed);
  EXPECT_FALSE(parsed.home_animated_logo);
}

TEST(ConfigJsonTest, ProfilePrefsAiDotDefaultsRoundTripAndUnknownLook) {
  // Phone AI dot (DESIGN-pp-ui §8.14): on, two eyes, medium, right edge, 600 down its band unless written otherwise.
  auto absent = pbr::TryParseObject(R"({ "schema_version": 14 })");
  ASSERT_TRUE(absent.has_value());
  pbr::ProfilePreferences loaded;
  pbr::ProfilePrefsFromObject(*absent, loaded);
  EXPECT_TRUE(loaded.ai_dot_shown);
  EXPECT_EQ(loaded.ai_dot_look, "auto") << "a different look each day unless one is picked";
  EXPECT_EQ(loaded.ai_dot_size, "m");
  EXPECT_FALSE(loaded.ai_dot_left);
  EXPECT_EQ(loaded.ai_dot_y_permille, 600);

  pbr::ProfilePreferences edited;
  edited.ai_dot_shown = false;
  edited.ai_dot_look = "c";
  edited.ai_dot_size = "l";
  edited.ai_dot_left = true;
  edited.ai_dot_y_permille = 125;
  pbr::ProfilePreferences parsed;
  pbr::ProfilePrefsFromObject(pbr::ProfilePrefsToObject(edited), parsed);
  EXPECT_FALSE(parsed.ai_dot_shown);
  EXPECT_EQ(parsed.ai_dot_look, "c");
  EXPECT_EQ(parsed.ai_dot_size, "l");
  EXPECT_TRUE(parsed.ai_dot_left);
  EXPECT_EQ(parsed.ai_dot_y_permille, 125);

  pbr::ProfilePreferences automatic;
  automatic.ai_dot_look = "auto";
  pbr::ProfilePreferences automatic_parsed;
  automatic_parsed.ai_dot_look = "d";
  pbr::ProfilePrefsFromObject(pbr::ProfilePrefsToObject(automatic), automatic_parsed);
  EXPECT_EQ(automatic_parsed.ai_dot_look, "auto") << "auto survives a round trip";

  auto odd = pbr::TryParseObject(R"({ "ai_dot_look": "z", "ai_dot_size": "xl", "ai_dot_y_permille": 5000 })");
  ASSERT_TRUE(odd.has_value());
  pbr::ProfilePreferences clamped;
  pbr::ProfilePrefsFromObject(*odd, clamped);
  EXPECT_EQ(clamped.ai_dot_look, "auto");
  EXPECT_EQ(clamped.ai_dot_size, "m");
  EXPECT_EQ(clamped.ai_dot_y_permille, 1000);
}

TEST(ConfigJsonTest, AttachmentAutoNetworkFlagsDefaultRoundTripAndNormalize) {
  auto legacy = pbr::TryParseObject(R"({ "schema_version": 14, "attachment_download_policy": "always_auto" })");
  ASSERT_TRUE(legacy.has_value());
  pbr::ProfilePreferences loaded;
  loaded.attachment_auto_on_wifi = false;
  loaded.attachment_auto_on_cellular = true;
  pbr::ProfilePrefsFromObject(*legacy, loaded);
  EXPECT_EQ(loaded.attachment_download_policy, "always_auto");
  EXPECT_TRUE(loaded.attachment_auto_on_wifi);
  EXPECT_FALSE(loaded.attachment_auto_on_cellular);

  pbr::ProfilePreferences edited;
  edited.attachment_download_policy = "always_auto";
  edited.attachment_auto_on_wifi = false;
  edited.attachment_auto_on_cellular = true;
  pbr::ProfilePreferences parsed;
  pbr::ProfilePrefsFromObject(pbr::ProfilePrefsToObject(edited), parsed);
  EXPECT_EQ(parsed.attachment_download_policy, "always_auto");
  EXPECT_FALSE(parsed.attachment_auto_on_wifi);
  EXPECT_TRUE(parsed.attachment_auto_on_cellular);

  edited.attachment_auto_on_cellular = false;
  pbr::ProfilePrefsFromObject(pbr::ProfilePrefsToObject(edited), parsed);
  EXPECT_EQ(parsed.attachment_download_policy, "smart") << "all automatic with no network ticked is the default";
}

TEST(ConfigJsonTest, NotificationPreviewDefaultsToShownWhenAbsentAndRoundTrips) {
  auto legacy = pbr::TryParseObject(R"({ "schema_version": 14, "show_notifications": true })");
  ASSERT_TRUE(legacy.has_value());
  pbr::ProfilePreferences loaded;
  loaded.show_notification_preview = false;
  pbr::ProfilePrefsFromObject(*legacy, loaded);
  EXPECT_TRUE(loaded.show_notification_preview);

  pbr::ProfilePreferences hidden;
  hidden.show_notification_preview = false;
  pbr::ProfilePreferences parsed;
  pbr::ProfilePrefsFromObject(pbr::ProfilePrefsToObject(hidden), parsed);
  EXPECT_FALSE(parsed.show_notification_preview);
}

namespace {

// Answers every lookup, so the test sees which names the config layer is willing to ask for.
class RecordingCredentialStore final : public pbr::ICredentialStore {
public:
  std::string Get(const std::string& key) const override {
    asked.push_back(key);
    return "value-of-" + key;
  }
  mutable std::vector<std::string> asked;
};

} // namespace

// PB-035: `api_key_env` names an API-key variable, nothing else. A config file must not be able to read an
// arbitrary environment variable (a cloud secret, a session token) and send it as the bearer key.
TEST(ConfigJsonTest, ApiKeyEnvOnlyReadsApiKeyVariables) {
  RecordingCredentialStore store;
  pbr::ICredentialStore::SetInstance(&store);

  EXPECT_TRUE(pbr::IsApiKeyEnvName("OPENAI_API_KEY"));
  EXPECT_TRUE(pbr::IsApiKeyEnvName("BRAVE_SEARCH_API_KEY"));
  EXPECT_FALSE(pbr::IsApiKeyEnvName("AWS_SECRET_ACCESS_KEY"));
  EXPECT_FALSE(pbr::IsApiKeyEnvName("HOME"));
  EXPECT_FALSE(pbr::IsApiKeyEnvName("_API_KEY"));
  EXPECT_FALSE(pbr::IsApiKeyEnvName("openai_api_key"));
  EXPECT_FALSE(pbr::IsApiKeyEnvName("X_API_KEY "));

  auto bad = pbr::TryParseObject(R"({
    "llm": { "api_key_env": "AWS_SECRET_ACCESS_KEY" }
  })");
  ASSERT_TRUE(bad.has_value());
  pbr::AppConfig config;
  pbr::AppConfigFromObject(*bad, config);
  pbr::ResolveConfigCredentials(config);
  EXPECT_TRUE(config.llm.api_key.empty());
  EXPECT_TRUE(store.asked.empty()) << "a rejected name must not even be looked up";

  auto good = pbr::TryParseObject(R"({
    "llm": { "api_key_env": "OPENAI_API_KEY" }
  })");
  ASSERT_TRUE(good.has_value());
  pbr::AppConfig ok;
  pbr::AppConfigFromObject(*good, ok);
  pbr::ResolveConfigCredentials(ok);
  EXPECT_EQ(ok.llm.api_key, "value-of-OPENAI_API_KEY");

  pbr::ICredentialStore::SetInstance(nullptr);
}

// PB-037: a key that came from an environment variable is never written back to config.json. Saving keeps
// the `api_key_env` reference and omits the resolved value.
TEST(ConfigJsonTest, SavingKeepsEnvReferencesAndNeverWritesResolvedKeys) {
  RecordingCredentialStore store;
  pbr::ICredentialStore::SetInstance(&store);

  auto parsed = pbr::TryParseObject(R"({
    "llm": { "api_key_env": "OPENAI_API_KEY" }
  })");
  ASSERT_TRUE(parsed.has_value());
  pbr::AppConfig config;
  pbr::AppConfigFromObject(*parsed, config);
  pbr::ResolveConfigCredentials(config);
  ASSERT_EQ(config.llm.api_key, "value-of-OPENAI_API_KEY");

  const std::string saved = pbr::DumpJson(pbr::ConfigToObject(config, 1));
  EXPECT_EQ(saved.find("value-of-"), std::string::npos) << saved;
  EXPECT_NE(saved.find("OPENAI_API_KEY"), std::string::npos) << saved;

  // A key the user typed never reaches config.json either: it belongs to the profile's secrets.enc.
  pbr::AppConfig typed;
  typed.llm.api_key = "sk-typed";
  typed.llm_api_key_env.clear();
  const std::string typed_saved = pbr::DumpJson(pbr::ConfigToObject(typed, 1));
  EXPECT_EQ(typed_saved.find("sk-typed"), std::string::npos) << typed_saved;
  EXPECT_EQ(typed_saved.find("\"api_key\""), std::string::npos) << typed_saved;

  pbr::ICredentialStore::SetInstance(nullptr);
}

TEST(ConfigJsonTest, ProfilePrefsRecoveryReminderRoundTripsAndClamps) {
  pbr::ProfilePreferences edited;
  edited.recovery_reminder_dismissals = 1;
  edited.recovery_reminder_dismissed_ms = 1700000000000;
  pbr::ProfilePreferences parsed;
  pbr::ProfilePrefsFromObject(pbr::ProfilePrefsToObject(edited), parsed);
  EXPECT_EQ(parsed.recovery_reminder_dismissals, 1);
  EXPECT_EQ(parsed.recovery_reminder_dismissed_ms, 1700000000000);

  auto odd = pbr::TryParseObject(R"({ "recovery_reminder_dismissals": 9, "recovery_reminder_dismissed_ms": -5 })");
  ASSERT_TRUE(odd.has_value());
  pbr::ProfilePrefsFromObject(*odd, parsed);
  EXPECT_EQ(parsed.recovery_reminder_dismissals, 2);
  EXPECT_EQ(parsed.recovery_reminder_dismissed_ms, 0);
}

TEST(ConfigJsonTest, MachinePrefsUpdateCardFieldsAreOptionalAndRoundTrip) {
  pbr::MachinePreferences fresh;
  auto absent = pbr::TryParseObject(R"({ "schema_version": 1, "active_profile_id": "qa", "collect_run_logs": true })");
  ASSERT_TRUE(absent.has_value());
  pbr::MachinePrefsFromObject(*absent, fresh);
  EXPECT_EQ(fresh.update_card_version, "");
  EXPECT_EQ(fresh.update_card_dismissals, 0);
  EXPECT_EQ(fresh.update_card_dismissed_ms, 0);
  EXPECT_TRUE(fresh.collect_run_logs);

  pbr::MachinePreferences edited;
  edited.update_card_version = "1.2.0";
  edited.update_card_dismissals = 1;
  edited.update_card_dismissed_ms = 1700000000000;
  pbr::MachinePreferences parsed;
  pbr::MachinePrefsFromObject(pbr::MachinePrefsToObject(edited), parsed);
  EXPECT_EQ(parsed.update_card_version, "1.2.0");
  EXPECT_EQ(parsed.update_card_dismissals, 1);
  EXPECT_EQ(parsed.update_card_dismissed_ms, 1700000000000);
}

// projects/node-relay NR001: `node.<service>` is kept as the file has it — a build reads the services it has, and a
// writer never drops the others'.
TEST(ConfigJsonTest, KeepsTheNodeServicesSectionAsWritten) {
  auto file = pbr::TryParseObject(R"({ "node": { "relay": { "enabled": true, "retention_days": 3 },
                                                  "files": { "max_bytes": 1024 } } })");
  ASSERT_TRUE(file.has_value());
  pbr::AppConfig config;
  pbr::AppConfigFromObject(*file, config);
  const pbr::Object* relay = config.node.getObject("relay");
  ASSERT_NE(relay, nullptr);
  EXPECT_EQ(relay->getIf<bool>("enabled"), true);
  EXPECT_EQ(relay->getIf<int64_t>("retention_days"), 3);
  ASSERT_NE(config.node.getObject("files"), nullptr) << "a service this build does not know is kept too";

  const pbr::Object out = pbr::AppConfigToObject(config);
  ASSERT_NE(out.getObject("node"), nullptr);
  EXPECT_EQ(out.getObject("node")->getObject("relay")->getIf<int64_t>("retention_days"), 3);
  EXPECT_FALSE(pbr::AppConfigToObject(pbr::AppConfig{}).contains("node")) << "nothing written when there is none";
}

// P012 — Screen protection (preferences.json "screen_protection"): a missing key reads the build's default, a stored
// value is kept whatever the default is, and files with or without the key read each other without harm.
TEST(ConfigJsonTest, ScreenProtectionDefaultIsOnExceptInADevScreenProtectionOffBuild) {
#ifdef PP_BROWSER_DEV_SCREEN_PROTECTION_OFF
  EXPECT_FALSE(pbr::kScreenProtectionDefault);
#else
  EXPECT_TRUE(pbr::kScreenProtectionDefault);
#endif
  EXPECT_EQ(pbr::ProfilePreferences{}.screen_protection, pbr::kScreenProtectionDefault);
}

TEST(ConfigJsonTest, ScreenProtectionMissingKeyReadsTheDefaultWhateverWasThereBefore) {
  auto old_file = pbr::TryParseObject(R"({ "schema_version": 16, "show_notifications": false })");
  ASSERT_TRUE(old_file.has_value());
  pbr::ProfilePreferences loaded;
  loaded.screen_protection = !pbr::kScreenProtectionDefault;
  pbr::ProfilePrefsFromObject(*old_file, loaded);
  EXPECT_EQ(loaded.screen_protection, pbr::kScreenProtectionDefault);
  EXPECT_FALSE(loaded.show_notifications) << "the other keys of an old file are read as before";
}

TEST(ConfigJsonTest, ScreenProtectionStoredValueRoundTripsBothWaysAndIgnoresTheDefault) {
  for (const bool value : {true, false}) {
    pbr::ProfilePreferences saved;
    saved.screen_protection = value;
    pbr::ProfilePreferences parsed;
    parsed.screen_protection = !value;
    pbr::ProfilePrefsFromObject(pbr::ProfilePrefsToObject(saved), parsed);
    EXPECT_EQ(parsed.screen_protection, value);
  }
}

TEST(ConfigJsonTest, ScreenProtectionUnknownKeysNextToItAreIgnored) {
  auto newer = pbr::TryParseObject(R"({ "schema_version": 16, "screen_protection": false, "some_future_key": 7,
                                        "show_notifications": false })");
  ASSERT_TRUE(newer.has_value());
  pbr::ProfilePreferences parsed;
  pbr::ProfilePrefsFromObject(*newer, parsed);
  EXPECT_FALSE(parsed.screen_protection);
  EXPECT_FALSE(parsed.show_notifications);
}
