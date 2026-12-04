#include "lib/ui/ViewCatalog.h"

#include "foundation/i18n/LocalizationService.h"
#include "foundation/platform/AssetIO.h"
#include "foundation/platform/IAssetLocator.h"
#include "common/Logger.h"

#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace pbr {

namespace {

constexpr std::string_view kIncludePrefix = "{{include:";

logging::Logger& CatalogLog() {
  static logging::Logger log = logging::getLogger("ViewCatalog");
  return log;
}

/** Once per missing view: panes and overlays remount often and empty bodies are never cached. */
void WarnViewMissing(const std::string& key_or_path, const std::string& relative) {
  static std::unordered_set<std::string> reported;
  if (!reported.insert(relative).second) {
    return;
  }
  // Silent before 2026-10-13: the first-run wizard mounted an empty body for a week because its key
  // was never registered. Say which view and whether it was looked up as a key or a path.
  const bool looked_like_key =
      key_or_path.find('/') == std::string::npos && key_or_path.find('\\') == std::string::npos;
  CatalogLog().warning << "View missing or empty: \"" << key_or_path << "\" -> " << relative
                       << (looked_like_key && relative == key_or_path ? " (key not registered)" : "");
}

const std::unordered_map<std::string, std::string>& KnownKeys() {
  static const std::unordered_map<std::string, std::string> keys = {
      {"sidebar", "views/sidebar.rml"},
      {"chat", "views/chat.rml"},
      {"chat_wide", "views/chat_wide.rml"},
      {"home", "views/home.rml"},
      {"ai_list_wide", "views/ai_list_wide.rml"},
      {"ai_drawer", "views/ai_drawer.rml"},
      {"preview", "views/preview.rml"},
      {"dialog", "views/dialog.rml"},
      {"composer", "views/composer.rml"},
      {"composer_wide", "views/composer_wide.rml"},
      {"nav_rail", "views/nav_rail.rml"},
      {"contacts", "views/contacts.rml"},
      {"contacts_wide", "views/contacts_wide.rml"},
      {"contact_detail", "views/contact_detail.rml"},
      {"contact_detail_wide", "views/contact_detail_wide.rml"},
      {"new_chat", "views/new_chat.rml"},
      {"add_contact", "views/add_contact.rml"},
      {"my_qr", "views/my_qr.rml"},
      {"ask_ai", "views/ask_ai.rml"},
      {"group_info", "views/group_info.rml"},
      {"group_link", "views/group_link.rml"},
      {"group_leave", "views/group_leave.rml"},
      {"home_edit", "views/home_edit.rml"},
      {"reactors_sheet", "views/reactors_sheet.rml"},
      {"news_reader", "views/news_reader.rml"},
      {"news_reader_wide", "views/news_reader_wide.rml"},
      {"blocked_people", "views/blocked_people.rml"},
      {"group_list", "views/group_list.rml"},
      {"group_list_wide", "views/group_list_wide.rml"},
      {"people_picker", "views/people_picker.rml"},
      {"people_picker_wide", "views/people_picker_wide.rml"},
      {"qr_scan", "views/qr_scan.rml"},
      {"avatar_crop", "views/avatar_crop.rml"},
      {"avatar_view", "views/avatar_view.rml"},
      {"picture_send", "views/picture_send.rml"},
      {"picture_send_wide", "views/picture_send_wide.rml"},
      {"forward_progress", "views/forward_progress.rml"},
      {"forward_progress_wide", "views/forward_progress_wide.rml"},
      {"onboarding", "views/onboarding.rml"},
      {"emoji_picker", "views/emoji_picker.rml"},
      {"settings", "views/settings.rml"},
      {"settings_wide", "views/settings_wide.rml"},
      {"settings_detail", "views/settings_detail.rml"},
      {"settings_sections", "views/settings_sections.rml"},
      {"settings_subpages", "views/settings_subpages.rml"},
      {"settings_section_profile", "views/settings_section_profile.rml"},
      {"settings_section_privacy", "views/settings_section_privacy.rml"},
      {"settings_section_security", "views/settings_section_security.rml"},
      {"settings_section_devices", "views/settings_section_devices.rml"},
      {"settings_section_advanced_relays", "views/settings_section_advanced_relays.rml"},
      {"settings_section_notifications", "views/settings_section_notifications.rml"},
      {"settings_section_appearance", "views/settings_section_appearance.rml"},
      {"settings_section_storage", "views/settings_section_storage.rml"},
      {"settings_section_help", "views/settings_section_help.rml"},
      {"settings_section_advanced", "views/settings_section_advanced.rml"},
      {"settings_section_tester", "views/settings_section_tester.rml"},
      {"settings_security_pin", "views/settings_security_pin.rml"},
      {"settings_security_transfer", "views/settings_security_transfer.rml"},
      {"settings_security_recovery", "views/settings_security_recovery.rml"},
      {"settings_section_advanced_backend", "views/settings_section_advanced_backend.rml"},
      {"settings_section_advanced_endpoint", "views/settings_section_advanced_endpoint.rml"},
      {"settings_section_advanced_integrations", "views/settings_section_advanced_integrations.rml"},
      {"ui_perf_test", "views/ui_perf_test.rml"},
  };
  return keys;
}

std::string LoadRawBody(const std::string& key_or_path) {
  const std::string relative = ViewCatalog::ResolvePath(key_or_path);
  const std::string raw = ViewCatalog::LoadFile(IAssetLocator::Instance().Resolve(relative));
  if (raw.empty()) {
    WarnViewMissing(key_or_path, relative);
    return raw;
  }
  return LocalizationService::Instance().LocalizeText(raw);
}

std::string ExpandIncludes(std::string body, int depth = 0) {
  if (depth > 8) {
    return body;
  }

  for (;;) {
    const size_t start = body.find(kIncludePrefix);
    if (start == std::string::npos) {
      break;
    }
    const size_t key_start = start + kIncludePrefix.size();
    const size_t end = body.find("}}", key_start);
    if (end == std::string::npos) {
      break;
    }
    const std::string key = body.substr(key_start, end - key_start);
    const std::string fragment = ExpandIncludes(LoadRawBody(key), depth + 1);
    body.replace(start, end + 2 - start, fragment);
  }

  return body;
}

std::unordered_map<std::string, std::string>& BodyCache() {
  static std::unordered_map<std::string, std::string> cache;
  return cache;
}

} // namespace

std::vector<std::string> ViewCatalog::KnownViewPaths() {
  std::vector<std::string> out;
  out.reserve(KnownKeys().size());
  for (const auto& [key, path] : KnownKeys()) {
    out.push_back(path);
  }
  return out;
}

std::string ViewCatalog::KeyForLayout(const std::string& key, const bool wide) {
  if (!wide) {
    return key;
  }
  const std::string wide_key = key + "_wide";
  return KnownKeys().count(wide_key) != 0 ? wide_key : key;
}

std::string ViewCatalog::ResolvePath(const std::string& key_or_path) {
  if (key_or_path.find('/') != std::string::npos || key_or_path.find('\\') != std::string::npos) {
    return key_or_path;
  }
  const auto it = KnownKeys().find(key_or_path);
  if (it != KnownKeys().end()) {
    return it->second;
  }
  return key_or_path;
}

std::string ViewCatalog::LoadFile(const std::string& absolute_path) {
  std::string contents;
  if (!AssetIO::ReadText(absolute_path, contents)) {
    return {};
  }
  return contents;
}

std::string ViewCatalog::LoadBody(const std::string& key_or_path) {
  const std::string cache_key = ResolvePath(key_or_path);
  auto& cache = BodyCache();
  if (const auto it = cache.find(cache_key); it != cache.end()) {
    return it->second;
  }
  std::string body = ExpandIncludes(LoadRawBody(key_or_path));
  // Do not cache empty (missing asset) so a later successful read can populate.
  if (!body.empty()) {
    cache.emplace(cache_key, body);
  }
  return body;
}

void ViewCatalog::ClearCache() {
  BodyCache().clear();
}

} // namespace pbr
