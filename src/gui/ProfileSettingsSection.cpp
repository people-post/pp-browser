#include "gui/ProfileSettingsSection.h"

#include "foundation/data/SessionStore.h"
#include "foundation/i18n/LocalizationService.h"
#include "lib/people/AvatarGlyph.h"
#include "common/PbrCompat.h"

#include <string_view>

namespace pbr {

void RefreshProfileAvatarGlyph(SettingsUiState& state) {
  const std::string stable = AvatarStableId(state.profile_account_id, state.profile_peer_id);
  const AvatarGlyph glyph = MakeAvatarGlyph(state.profile_nickname, stable);
  state.profile_avatar_letter = glyph.letter;
  state.profile_avatar_tone = glyph.tone;
}

bool ScreenProtectionHintIsIos(const PlatformKind platform) {
  return platform == PlatformKind::IOS;
}

bool ScreenProtectionIsAvailable(const char* os_name) {
  // Linux has no SecureScreen backend (SecureScreen_Default.cpp does nothing): the switch would promise what it cannot do.
  return std::string_view(os_name) != "linux";
}

bool ProfileRegisterIsPrimary(bool show_register, const std::string& status_label) {
  return show_register && status_label != "active";
}

std::string ProfileExpiryToShow(const std::string& status_label, const std::string& expires) {
  return status_label == "not registered" ? std::string() : expires;
}

void ProfileSettingsSection::BindPorts(SettingsCommands* commands) {
  commands_ = commands;
}

namespace {

// The identity view carries fixed English labels (also asserted by registration tests); map them
// to localized text for display. Unknown values pass through unchanged.
std::string LocalizedRegistrationStatus(const std::string& label) {
  if (label == "not registered") {
    return Tr("settings.registration.not_registered");
  }
  if (label == "active") {
    return Tr("settings.registration.active");
  }
  if (label == "expiring soon") {
    return Tr("settings.registration.expiring_soon");
  }
  if (label == "expired") {
    return Tr("settings.registration.expired");
  }
  if (label == "needs renewal") {
    return Tr("settings.registration.needs_renewal");
  }
  return label;
}

std::string LocalizedRegisterLabel(const std::string& label) {
  if (label == "Register on network") {
    return Tr("settings.register_network");
  }
  if (label == "Renew registration") {
    return Tr("settings.registration.renew");
  }
  return label;
}

} // namespace

void ProfileSettingsSection::ApplyIdentityView(const ProfileIdentityView& view, SettingsUiState& state) const {
  if (!view.ready) {
    state.profile_registration_status = LocalizedRegistrationStatus(state.profile_registration_status);
    state.profile_register_label = LocalizedRegisterLabel(state.profile_register_label);
    return;
  }
  state.profile_nickname = view.nickname;
  state.profile_peer_id = view.peer_id;
  state.profile_contact_locator = view.contact_locator;
  state.profile_account_id = view.account_id;
  state.profile_registered = view.registered;
  state.profile_registration_status = LocalizedRegistrationStatus(view.registration_status);
  state.profile_registration_expires = ProfileExpiryToShow(view.registration_status, view.registration_expires);
  state.profile_register_label = LocalizedRegisterLabel(view.register_label);
  state.profile_show_register = view.show_register;
  state.profile_register_primary = ProfileRegisterIsPrimary(view.show_register, view.registration_status);
  state.profile_show_rotate = view.show_rotate;
  state.brief_llm_key_masked = view.brief_llm_key_masked;
  state.profile_icon_src = view.profile_icon_path;
  state.profile_has_icon = view.profile_has_icon;
  state.profile_show_clear_icon = view.profile_has_icon && view.registered == "yes";
  RefreshProfileAvatarGlyph(state);
}

const char* ProfileSettingsSection::Id() const {
  return "profile";
}

SettingsSectionListItem ProfileSettingsSection::ListItem() const {
  return {.id = Id(), .title = Tr("settings.profile.title"), .subtitle = Tr("settings.profile.subtitle")};
}

SettingsFlushMode ProfileSettingsSection::FlushMode() const {
  return SettingsFlushMode::Debounced;
}

void ProfileSettingsSection::SyncFromSession(const BootstrapResult& bootstrap, SettingsUiState& state) {
  state.auto_renew_registration = bootstrap.profile_prefs.auto_renew_registration ? "auto" : "off";
  state.show_notifications = bootstrap.profile_prefs.show_notifications ? "on" : "off";
  state.screen_protection = bootstrap.profile_prefs.screen_protection ? "on" : "off";
  state.show_notification_preview = bootstrap.profile_prefs.show_notification_preview ? "on" : "off";
  state.stay_connected = bootstrap.profile_prefs.stay_connected ? "on" : "off";
  if (!commands_ || !commands_->load_profile_identity) {
    return;
  }
  ApplyIdentityView(commands_->load_profile_identity(), state);
}

bool ProfileSettingsSection::IsPersisted(const SettingsUiState& state, const BootstrapResult& bootstrap) const {
  const bool auto_renew = state.auto_renew_registration != "off";
  if (auto_renew != bootstrap.profile_prefs.auto_renew_registration) {
    return false;
  }
  const bool show_notifications = state.show_notifications != "off";
  if (show_notifications != bootstrap.profile_prefs.show_notifications) {
    return false;
  }
  if ((state.show_notification_preview != "off") != bootstrap.profile_prefs.show_notification_preview) {
    return false;
  }
  if ((state.screen_protection != "off") != bootstrap.profile_prefs.screen_protection) {
    return false;
  }
  if ((state.stay_connected == "on") != bootstrap.profile_prefs.stay_connected) {
    return false;
  }
  if (!commands_ || !commands_->load_profile_identity) {
    return true;
  }
  const ProfileIdentityView view = commands_->load_profile_identity();
  if (!view.ready) {
    return true;
  }
  return state.profile_nickname == view.nickname;
}

Roe<void> ProfileSettingsSection::Flush(SettingsUiState& state, SessionStore& store) {
  const bool auto_renew = state.auto_renew_registration != "off";
  const bool show_notifications = state.show_notifications != "off";
  ProfilePreferences prefs = store.Snapshot().profile_prefs;
  bool prefs_dirty = false;
  if (auto_renew != prefs.auto_renew_registration) {
    prefs.auto_renew_registration = auto_renew;
    prefs_dirty = true;
  }
  if (show_notifications != prefs.show_notifications) {
    prefs.show_notifications = show_notifications;
    prefs_dirty = true;
  }
  if (const bool screen_protection = state.screen_protection != "off"; screen_protection != prefs.screen_protection) {
    prefs.screen_protection = screen_protection;
    prefs_dirty = true;
  }
  if (const bool show_preview = state.show_notification_preview != "off";
      show_preview != prefs.show_notification_preview) {
    prefs.show_notification_preview = show_preview;
    prefs_dirty = true;
  }
  if (const bool stay_connected = state.stay_connected == "on"; stay_connected != prefs.stay_connected) {
    prefs.stay_connected = stay_connected;
    prefs_dirty = true;
  }
  if (prefs_dirty) {
    prefs.schema_version = ProfilePreferences::kSchemaVersion;
    if (auto saved = store.SaveProfilePrefs(prefs); !saved) {
      return saved.error();
    }
  }

  if (commands_ && commands_->save_profile_nickname) {
    if (auto saved = commands_->save_profile_nickname(state.profile_nickname); !saved) {
      return saved.error();
    }
  }

  SyncFromSession(store.Snapshot(), state);
  return {};
}

void ProfileSettingsSection::ResetToDefaults(SettingsUiState& state, const SessionStore& store) {
  SyncFromSession(store.Snapshot(), state);
}

} // namespace pbr
