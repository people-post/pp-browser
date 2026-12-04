#pragma once

#include "foundation/data/SessionStore.h"
#include "feature/settings/SettingsCommands.h"
#include "feature/settings/SettingsSectionHandler.h"
#include "feature/settings/SettingsSections.h"
#include "feature/settings/SettingsUiState.h"
#include "feature/settings/VersionTapCounter.h"
#include "gui/SettingsCasLibrary.h"
#include "gui/SettingsChoicePage.h"
#include "gui/SettingsHost.h"
#include "gui/SettingsProfileActions.h"
#include "gui/SettingsMyRelays.h"
#include "gui/SettingsOwnDevices.h"
#include "gui/SettingsRunLogsActions.h"
#include "gui/SettingsSecurityActions.h"
#include "gui/StorageManagerController.h"
#include "gui/shell/ShellFeedbackPorts.h"
#include "foundation/platform/PlatformNotificationSettings.h"
#include "foundation/platform/PlatformShare.h"
#include "gui/shell/ShellNavigationPorts.h"
#include "gui/PinPromptPorts.h"
#include "gui/UnlockEnsurePorts.h"
#include "common/Error.h"
#include "common/Module.h"

#include <ui/data/DataModelHandle.h>
#include <ui/dom/Event.h>
#include <ui/base/Types.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "common/PbrCompat.h"

namespace ui {
class Context;
}

namespace pbr {

/**
 * Tester row: the Ask AI privacy card shows again on the next open (clears `ai_panel_intro_seen`). Saved at once.
 */
Roe<void> ClearAskAiIntroSeen(SessionStore& store);

/** Me → Notifications shows the "set Banner Style to Persistent" row only for a banner that goes away by itself. */
inline bool ShowCallBannerTip(BannerStyle style) {
  return style == BannerStyle::Temporary;
}

/** Which tips Me → Notifications shows on Android, and which sentence sits under "Stay connected". */
struct NotificationTips {
  bool notifications_blocked = false;
  bool silenced = false;
  bool battery = false;
  bool autostart = false;
  PushGap stay_help = PushGap::None;
};

/**
 * What the Android tips show. A row appears only for what the system said is wrong (a default NotificationHealth shows
 * nothing); the exception is auto-start, which cannot be read: it shows on the makers that have the switch, and only
 * while "Stay connected" is on. Battery follows the same switch. With notifications off, total silence adds nothing.
 */
inline NotificationTips ComputeNotificationTips(const NotificationHealth& health, bool stay_connected_on) {
  NotificationTips tips;
  tips.notifications_blocked = health.notifications_blocked;
  tips.silenced = health.silenced && !health.notifications_blocked;
  tips.battery = stay_connected_on && health.battery_restricted;
  tips.autostart = stay_connected_on && health.autostart_vendor;
  tips.stay_help = health.push_gap;
  return tips;
}

class SettingsController : public Module, public SettingsHost {
public:
  struct SectionListRow {
    ui::String id;
    ui::String title;
    ui::String subtitle;
    /** The Home list group (SettingsPage::home_group). */
    int group = 0;
  };

  struct McpServerRow {
    ui::String id;
    ui::String url;
    ui::String command;
    ui::String args_text;
    bool enabled = true;
  };

  /** A look's button in Me → AI assistant → Look (after the fixed "Auto"): its id, picture and name. */
  struct AiLookOption {
    ui::String id;
    ui::String icon; ///< Relative to the settings views.
    ui::String name;
  };
  /** The look buttons: the pickable looks in use, in their order (MascotPack.h: built-in and downloaded; no holiday
   * looks). */
  static std::vector<AiLookOption> AiLookOptions();
  /** The button lit for the stored pref: its own, or Auto when no button has that id (the pref is not changed). */
  static std::string AiLookShown(const std::string& pref, const std::vector<AiLookOption>& options);

  SettingsController();
  ~SettingsController() override;

  /** App fills ports (session, messaging views, register, UPnP, …). Not a process singleton. */
  void BindCommands(SettingsCommands commands);
  /**
   * A "?" beside a hard setting: phones ask the AI in the ask-AI panel (a one-off question; the panel offers PP 客服
   * too), the desktop asks PP 客服 (sends the question; the answer arrives in that chat).
   */
  void OnAskSettingHelp(const std::string& label_key);
  /**
   * A "?" that explains a setting from this app's own text: a small alert with `title_key`'s text as its title and
   * `text_key`'s as its body (both `settings.*` locale keys) and one OK. Local only: no AI, no support chat, no network.
   */
  void OnShowSettingNote(const std::string& title_key, const std::string& text_key);
  /** Shell layout / navigation. Clear via BindShellNavigation({}). */
  void BindShellNavigation(ShellNavigationPorts ports);
  /** Toast / dialog feedback. Clear via BindShellFeedback({}). */
  void BindShellFeedback(ShellFeedbackPorts ports);
  /** Developer builds only: Settings -> About -> Engine test. Clear via BindOpenUiPerfTest({}). */
  void BindOpenUiPerfTest(std::function<void()> open);
  /** Developer builds only: Settings -> About -> "Simulate: offline / online" drives the Chats header's status line. */
  void BindSimulateChatsLink(std::function<void(const std::string& state)> simulate);
  /** Phones: Me -> Appearance -> Home widgets opens the Edit Home sheet (ChatController). */
  void BindOpenHomeEdit(std::function<void()> open);
  void BindUnlockEnsure(UnlockEnsurePorts ports);
  /** B2: settings asks for the PIN on the PIN gate (Application fills from PinGateController). */
  void BindPinPrompt(PinPromptPorts ports);
  SettingsCommands& Commands();
  const SettingsCommands& Commands() const;
  bool RegisterModel(ui::Context* context);
  void OnNavTabActivated();
  /** Persist nickname / dirty sections when leaving Me (tab or sheet). */
  void OnMeSurfaceClosed();
  /**
   * A call screen (a ring, an answer, a call, a failed page, or the phone's own call screen) has just come up. The
   * recovery phrase, masked or revealed, does not stay behind it: words and private copy go, the page closes, and seeing
   * it again takes the PIN. A reveal still being checked is void.
   */
  void OnCallUiShown();
  void SyncLayoutMode();
  /** Clear detail UI without touching the shell local-back stack (used by sheet dismiss). */
  void ApplyBackToListUi();
  void OnDetailDismissed();
  /** Re-reads the "Blocked" row's count (the blocked list closed, or a person was blocked or unblocked). */
  void RefreshBlockedCount();
  /** Phones: the open section's mount was emptied by a shell remount (a page pushed over it and popped). */
  bool SheetMountEmpty() const;
  /** Phones: Account & security is the open section (change PIN, recovery phrase: the AI dot keeps off). */
  bool ShowsSecuritySection() const { return show_detail_ && selected_id_ == "security"; }
  /** Me → Account & security shows the recovery phrase now (it can be read, not only typed). */
  bool ShowsRecoveryPhrase() const { return ShowsSecuritySection() && security_actions_.RecoveryPhraseShown(); }
  void OnShellLayoutSynced();
  void Tick();
  /** The looks in use changed since the look buttons were made (a pack applied or dropped): made again, true. */
  bool RefreshAiLooksIfChanged();
  /** The look buttons and the lit one now (tests). */
  const std::vector<AiLookOption>& AiLookOptionsShown() const { return ai_look_options_; }
  std::string AiLookLit() const { return ai_dot_look_.c_str(); }
  /** Rebuild localized section titles / bindings after UI language changes. */
  void RefreshLocalizedChrome();
  /** The vault has opened: the profile (name, picture) is readable now. The Chats bar and the AI drawer read it from
   *  this model, which was filled while it was still locked. */
  void OnProfileUnlocked();
  /** Our own photo changed (fetched from another device of the account): the Me page and the Chats bar redraw it. */
  void OnOwnIconChanged();
  /** The unlock gate found face / fingerprint unlock gone (its pieces deleted): Security's switch reads off. */
  void OnBiometricLost();
  /** Refresh PP Support Me-row from client-compat discovery (via SettingsCommands). */
  void SyncSupportDiscovery();
  /** Deep-link: select Me (if needed) and open the Network section. */
  void OpenNetworkSettings();
  /** Me → `section_id` from elsewhere in the app (Home's Security widget opens "security"). */
  void OpenSection(const std::string& section_id);
  /**
   * Me → Storage → Reset my profile from elsewhere (the Chats page's "this device is no longer on your account"
   * notice): the same confirm, then the same reset.
   */
  void StartResetProfile() { security_actions_.ResetProfile(); }
  /**
   * The chats list's "reconnect" row or alert (B216): register again, as Me → Profile's button does, without its
   * "renewed" line ("Reconnected" comes when a poll gets through). `done(registered)` when it ends
   * (SettingsProfileActions::Register).
   */
  void ReconnectAccount(std::function<void(bool ok)> done = {});
  /** A registration waits for the automatic renewal in flight (ChatController::RunWhenRegistrationIdle). */
  void BindRunWhenRegistrationIdle(std::function<void(SettingsProfileActions::RegistrationSlotRun)> run);
  /** Messaging was torn down (profile reset): the update button and the callers waiting for a registration let go. */
  void OnMessagingTornDown();
  /**
   * Reset my profile succeeded: nothing of the old account stays on the Me card (name, ids, picture, registration) —
   * the fields go back to a fresh install's, before the first-run page shows over them.
   */
  void OnProfileReset();
  /** The Me card's "QR code" button opens the full-page My QR code. */
  void BindShowMyQr(std::function<void()> show);
  /** The rows "Service" offers now (prod, custom, and staging / dev only with that address in the build and the tester options on); `OnChooseBackend` shows exactly these. */
  std::vector<SettingsChoicePage::Option> BackendChoiceOptions() const;
  /** Test seam: what the Service chooser does for a picked row id (a public forwarder; tests must not widen access with `#define private public`, which breaks the MSVC link). */
  void ChooseBackendForTest(const std::string& id) { ApplyBackendChoice(id); }
  /** Test seam: replaces the platform's quit (`can_quit` false = the platform has none: a "reopen the app" note instead). */
  void SetQuitForTest(bool can_quit, std::function<void()> quit) {
    quit_override_ = QuitOverride{can_quit, std::move(quit)};
  }
  /** Test seam: the security actions (the recovery phrase's bound words and private copy). */
  SettingsSecurityActions& SecurityActionsForTest() { return security_actions_; }
  /** Test seam: the phone's Preset chooser, by preset id (as `ShowChoice` would call it). */
  void ChooseLlmPresetForTest(const std::string& id) { ApplyLlmPresetChoice(id); }
  /** Test seam: how many times the preset was applied (each pick must apply once). */
  size_t LlmPresetAppliesForTest() const { return llm_preset_applies_; }
  /** Refresh reachability Connection card via SettingsCommands ports. */
  void SyncReachability();
  /** Persist skip/ack for the Me → Network reachability nudge (condition-keyed). */
  void AckReachabilityNudge(const std::string& status_key);

private:
  struct SettingsBindings {
    ui::String llm_preset = "brief";
    ui::String llm_preset_label;
    ui::String llm_base_url;
    ui::String llm_model;
    ui::String llm_api_key;
    ui::String llm_api_key_env;
    ui::String promoted_mcp_url;
    ui::String search_provider = "duckduckgo";
    std::vector<McpServerRow> mcp_servers;
    ui::String relay_base_url;
    ui::String directory_base_url;
    ui::String registration_base_url;
    ui::String service_account_locker;
    ui::String service_client_compat;
    ui::String service_llm_gateway;
    ui::String service_llm_token;
    ui::String service_crash_intake;
    ui::String service_mesh_nodes;
    ui::String service_promoted_mcp;
    ui::String backend_services_missing;
    ui::String node_enabled = "on";
    bool show_node_toggle = true;
    ui::String amp_listen_multiaddr;
    ui::String mesh_status_message;
    ui::String reachability_status_label;
    ui::String reachability_summary;
    ui::String reachability_help_kind;
    bool show_connection_card = false;
    bool show_reachability_help = false;
    ui::String circuit_relay_enabled = "off";
    bool show_circuit_relay_toggle = false;
    ui::String media_relay_enabled = "on";
    bool show_media_relay_toggle = false;
    ui::String dht_enabled = "off";
    bool show_dht_toggle = false;
    ui::String prefer_contacts_for_routing = "on";
    ui::String backend_env = "prod";
    ui::String backend_label;
    bool backend_restart_pending = false;
    bool backend_is_custom = false;
    /** The backend's relay names no relay ID: not used in this build (MR008). */
    bool relay_id_missing = false;
    bool registration_required = false;
    /** Hidden in the UI demo app (BackendSwitchVisible). */
    bool show_backend_switch = true;
    ui::String direct_connections = "contacts";
    ui::String direct_connections_label;
    ui::String trusted_relays_only = "off";
    ui::String reachable_without_relay = "off";
    bool show_prefer_contacts_toggle = false;
    ui::String profile_nickname;
    ui::String profile_peer_id;
    ui::String profile_account_id;
    ui::String profile_registered = "no";
    ui::String profile_registration_status = "not registered";
    ui::String profile_registration_expires;
    ui::String profile_register_label = "Register on network";
    bool profile_show_register = true;
    bool profile_register_primary = true;
    bool profile_show_rotate = false;
    ui::String profile_icon_src;
    bool profile_has_icon = false;
    bool profile_icon_uploading = false;
    bool profile_show_clear_icon = false;
    ui::String profile_avatar_letter = "?";
    int profile_avatar_tone = 0;
    ui::String auto_renew_registration = "auto";
    ui::String show_notifications = "on";
    ui::String show_notification_preview = "on";
    ui::String stay_connected = "off";
    /** The "Stay connected" row shows (Android: phones without a push service). */
    bool stay_connected_available = false;
    /** The "banner style" tip row shows (iOS: PP's banner style is "Temporary", which cuts a call ringtone short). */
    bool call_banner_tip_available = false;
    /** The Android tips on Me → Notifications (ComputeNotificationTips). */
    bool tip_notifications_blocked = false;
    bool tip_silenced = false;
    bool tip_battery = false;
    bool tip_autostart = false;
    /** The sentence under "Stay connected": the plain one, or the one that says why the phone needs the switch. */
    bool stay_help_plain = true;
    bool stay_help_build = false;
    bool stay_help_no_google = false;
    /** kDevToolsBuild: the About page shows the developer-only rows. */
    bool dev_tools_available = false;
    ui::String brief_llm_key_masked;
    ui::String appearance = "system";
    ui::String appearance_label = "System";
    ui::String language = "system";
    ui::String language_label = "System";
    ui::String reduce_transparency = "off";
    ui::String call_diagnostics = "off";
    ui::String home_show_dynamic = "off";
    ui::String home_animated_logo = "on";
    ui::String crash_reports_enabled = "off";
    ui::String show_advanced_settings = "off";
    /** show_advanced_settings == "on"; templates gate technical rows on it. */
    bool advanced = false;
    ui::String show_tester_options = "off";
    /** show_tester_options == "on"; the Test options page gates on it. */
    bool tester = false;
    ui::String profile_label;
    ui::String config_dir;
    ui::String data_dir;
    ui::String profile_dir;
    ui::String attachment_download_policy = "smart";
    ui::String attachment_download_policy_label;
    ui::String attachment_auto_on_wifi = "on";
    ui::String attachment_auto_on_cellular = "off";
    /** Phone and "everything" chosen: the Wi-Fi / mobile-network ticks show. */
    bool attachment_auto_toggles_visible = false;
    ui::String pin_protection_status;
    bool pin_protection_is_default = false;
    bool pin_protection_not_setup = false;
    bool security_can_change_pin = false;
    bool security_can_export_link = false;
    bool security_has_recovery_phrase = false;
    /** PIN grace window (#21): the minutes (not bound) and the row's label; the row shows when grace_shown. */
    int unlock_grace_minutes = 15;
    ui::String unlock_grace_label;
    bool pin_calls_note_shown = false; // PIN page caption about calls: an own PIN on an iPhone
    bool security_grace_shown = false;
    /** Face / fingerprint unlock (at-rest A014): the switch shows, its state, its title. */
    bool security_biometric_shown = false;
    bool security_biometric_on = false;
    ui::String security_biometric_label;
    ui::String group_invite_policy = "everyone";
    ui::String group_invite_policy_label = "Everyone";
    ui::String call_invite_policy = "everyone";
    ui::String call_invite_policy_label = "Everyone";
    ui::String tool_permissions_summary = "None saved";
    bool tool_permissions_has_saved = false;
    ui::String app_name;
    ui::String app_version;
    ui::String app_build;
    /** "" in a store build: the "Tester build" line is hidden (RC022). */
    ui::String tester_build_number;
    bool support_visible = false;
    ui::String support_display_name;
    ui::String support_subtitle;
  };

  // Data-model events with more to them than one call.
  void OnLlmPresetChanged(ui::Event& ev);
  /** The phone's "Preset" row: the chooser page lists the same four presets as the desktop `<select>`. */
  void OnChooseLlmPreset(ui::Event& ev);
  /** What a pick in either control does once `bindings_.llm_preset` holds the new value (defaults, save). */
  void ApplyLlmPreset();
  /** The preset the phone chooser applied last: change events echoing it from the hidden <select> are ignored. */
  std::string llm_preset_chosen_;
  size_t llm_preset_applies_ = 0;
  void ToggleNodeEnabled();
  void RetestReachability();
  void TryUpnpPort();
  void ShowReachabilityHelp();
  void DismissReachabilityHelp();
  void ToggleCircuitRelay();
  void ToggleMediaRelay();
  void ToggleDht();
  void TogglePreferContacts();
  void ToggleReachableWithoutRelay();
  void ToggleTrustedRelays();
  void ToggleShowNotifications();
  void ToggleShowNotificationPreview();
  void ToggleStayConnected();
  /** Reads PP's notification banner style again (Me → Notifications entered, app back in the foreground). */
  void RefreshBannerTip();
  /** Reads the phone's notification settings again (Android); the page opened, the app back in the foreground. */
  void RefreshNotificationTips();
  /** Shows the tips for `last_health_` (the "Stay connected" switch changes two of them without a new read). */
  void ApplyNotificationTips();
  /** Me → Appearance → Transparency: flips the reduce_transparency pref (the switch shows it inverted). */
  void ToggleTransparency();
  void ToggleCallDiagnostics();
  void ToggleHomeShowDynamic();
  void ToggleShowAdvancedSettings();
  void ToggleShowTesterOptions();
  void OnTapVersion();
  /** Me → AI assistant: the AI dot's switch, look (`a`–`d`) and size (`s` / `m` / `l`), saved to the profile prefs at once. */
  void ToggleHomeAnimatedLogo();
  void ShowAskAiIntroAgain();
  void ToggleAiDot();
  void SetAiDotLook(const std::string& look);
  /** "Assistant size": the pushed choice page (phones) with small / medium / large. */
  void OnChooseAiDotSize(ui::Event& ev);
  void SaveAiDot(bool shown, const std::string& look, const std::string& size);
  void ToggleCrashReports();
  void ToggleAutoRenewRegistration();

  void InitSections();
  SettingsSectionHandler* FindHandler(const std::string& section_id);
  const SettingsSectionHandler* FindHandler(const std::string& section_id) const;
  void PullBindingsToUiState();
  void PushUiStateToBindings();
  void ReloadFromDisk();
  void SyncBindingsFromSession();
  void ApplyReachability();
  void ApplySupportDiscovery();
  // SettingsHost
  SessionStore& Store() override;
  void ShowStatus(const std::string& status) override;
  void Resync(bool include_profile_nickname) override;
  SettingsUiState& UiState() override;
  void PullFromView() override;
  void PushToView(bool include_profile_nickname) override;
  void SaveProfileNickname() override;
  void RequestSyncLayout(const char* reason) override;
  Roe<void> ForgetToolPermissions() override;
  void OpenChangePin() override;
  std::string LinkQrSide() const override;
  bool RecoveryOnOwnPage() const override { return compact_layout_; }
  void OpenRecoveryPage() override;
  void CloseRecoveryPage() override;
  void FinishPaneResync();
  /** Mount selected section RML into #settings-section-mount (one section at a time). */
  void MountSelectedSettingsSection();
  void OnSelectSection(const std::string& section_id);
  void OpenSettingsDetailPane();
  bool CloseSettingsDetailPane();
  void OnBackToList();
  /**
   * Phones: a page pushed over the section with the local-back stack ("pin" on Security: the rows that start the PIN
   * gate's steps, B2; "transfer" on Devices; the Advanced pages).
   */
  void OpenSecurityPage(const std::string& page);
  void OnCloseSecurityPage();
  /** Drops the open security page (state only; the local-back entry is the caller's). */
  void ApplyCloseSecurityPage();
  /** Closes the security page with no animation and forgets its local-back entry (the detail is going away). */
  void ResetSecurityPage();
  void OnResetSection(const std::string& section_id);
  void PerformResetSection(const std::string& section_id);
  /** `show_toast=false` for switches: the knob moving is the feedback (Kenneth 2026-10-14). */
  void MarkSectionDirty(const std::string& section_id, bool show_toast = true);
  void FlushPending();
  void FlushAllDirty();
  bool FlushSection(const std::string& section_id, bool show_toast = true);
  /** Blur / leave-Me: flush nickname only when it differs from last loaded/saved. */
  void CommitProfileNickname(bool show_toast = false);
  /** Phone profile page: the nickname row opens the rename dialog (`show_prompt`); nothing without that port. */
  void EditProfileNickname();
  /** The dialog's OK: saves through FlushSection; the page shows the new name only once it was saved. */
  void ApplyProfileNicknameFromDialog(const std::string& value);
  void MaybeShowSaveToast(const std::string& section_id);
  void ReportFailure(const Error& err) override;
  void ReportFailure(const std::string& technical_message);
  void DirtyAll(bool include_profile_nickname = true);
  void OnOpenSupportChat();
  void OnAddMcpServer();
  void OnRemoveMcpServer(int index);
  /**
   * A row that picks one value: on a phone the choice page (SettingsChoicePage, pushed like Security's pages), on the
   * desktop the float menu under the row as before. `apply` is the same path for both.
   */
  void ShowChoice(ui::Event& ev, const std::string& kind, const std::string& title, const std::string& foot,
                  const std::string& help_topic, std::vector<SettingsChoicePage::Option> options,
                  std::function<void(const std::string&)> apply);
  void OnPickChoice(const std::string& id);
  void OnChooseTheme(ui::Event& ev);
  void ApplyThemeChoice(const std::string& appearance_pref);
  void OnChooseLanguage(ui::Event& ev);
  void ApplyLanguageChoice(const std::string& language_pref);
  void OnChooseGroupInvitePolicy(ui::Event& ev);
  void OnChooseBackend(ui::Event& ev);
  void OnChooseDirectConnections(ui::Event& ev);
  void OnChooseCallInvitePolicy(ui::Event& ev);
  void ApplyCallInvitePolicyChoice(const std::string& policy);
  /** Me → Security → "Ask for PIN again after": every time / 5 / 15 / 60 minutes (#21). */
  void OnChooseUnlockGrace(ui::Event& ev);
  void ApplyUnlockGraceChoice(const std::string& minutes_id);
  void ApplyBackendChoice(const std::string& env);
  /** Persists `env` as the saved service (Me → Network). */
  void SaveBackendChoice(const std::string& env);
  void ApplyLlmPresetChoice(const std::string& preset);
  void ApplyDirectConnectionsChoice(const std::string& audience);
  void ApplyGroupInvitePolicyChoice(const std::string& policy);
  void ApplyAttachmentDownloadPolicyChoice(const std::string& policy);
  void ToggleAttachmentAutoNetwork(bool cellular);

  ShellChromeSnapshot ChromeSnapshot() const;

  std::vector<std::unique_ptr<SettingsSectionHandler>> section_handlers_;
  std::unordered_map<std::string, SettingsSectionHandler*> section_handlers_by_id_;
  std::vector<SectionListRow> sections_;
  /** Five quick taps on Help's version row toggle the advanced flag. */
  VersionTapCounter version_taps_;
  ui::String selected_id_;
  ui::String selected_title_;
  bool show_detail_ = false;
  /**
   * Phones: the page pushed over the section ("" none; Security's "change_pin", "transfer"; "choice", a pick-one-value
   * page of any section) and its title.
   */
  ui::String security_page_;
  ui::String security_page_title_;
  SettingsChoicePage choice_page_;
  ui::String choice_foot_;
  ui::String choice_help_topic_;
  /** Each pick schedules the page's way back; an older schedule finding a newer pick (or another page) does nothing. */
  uint64_t choice_pop_generation_ = 0;
  /** Security's "Blocked" row: how many people are blocked (0: no number shown). */
  int blocked_count_ = 0;
  /** Me → AI assistant (phones): the AI dot's switch, its look and size (with the size's name for its row). */
  bool ai_dot_shown_ = true;
  ui::String ai_dot_look_ = "auto";       ///< The lit button (AiLookShown).
  std::string ai_dot_look_pref_ = "auto"; ///< The stored pref, saved back as it is with the switch and the size.
  std::vector<AiLookOption> ai_look_options_;
  uint64_t ai_look_generation_ = UINT64_MAX; ///< ActiveMascotPackGeneration when ai_look_options_ was made (none yet)
  ui::String ai_dot_size_ = "m";
  ui::String ai_dot_size_label_;
  bool compact_layout_ = false;
  SettingsUiState ui_state_;
  SettingsBindings bindings_;
  ui::String status_;
  ui::Context* context_ = nullptr;
  /** Pane hydrate gate; also mirrored into UiEditSession remount depth. */
  bool suppress_auto_save_ = false;
  std::unordered_set<std::string> dirty_sections_;
  /** Dirty sections whose next flush must not toast (switch toggles). */
  std::unordered_set<std::string> quiet_sections_;
  uint64_t debounce_deadline_ms_ = 0;
  /** The app-foreground listener (AppLifecycle) that re-reads the banner style. */
  uint64_t foreground_listener_ = 0;
  NotificationHealth last_health_;
  /** Cleared when this controller goes: a banner-style answer or a chooser's pop still in flight then does nothing. */
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
  std::optional<std::string> last_toast_section_;
  uint64_t last_toast_at_ms_ = 0;
  SettingsCommands commands_;
  ShellNavigationPorts shell_navigation_;
  ShellFeedbackPorts shell_feedback_;
  struct QuitOverride {
    bool can_quit = true;
    std::function<void()> quit;
  };
  std::optional<QuitOverride> quit_override_;
  /** Mobile has no sanctioned programmatic quit: a confirmed environment switch asks the user to reopen the app. */
  bool CanQuit() const;
  void QuitApp();
  /** The restart banner while a backend switch awaits a restart (BackendSwitchPending); dismissed once it does not. */
  void ShowRestartBanner(bool pending);
  bool restart_banner_shown_ = false;
  std::function<void()> open_ui_perf_test_;
  std::function<void(const std::string& state)> simulate_chats_link_; // "online" / "connecting" / "offline"
  std::function<void()> open_home_edit_;
  UnlockEnsurePorts unlock_ensure_;
  PinPromptPorts pin_prompt_;
  SettingsCasLibrary cas_library_{commands_, shell_feedback_, unlock_ensure_,
                                  [this](const Error& err) { ReportFailure(err); }};
  SettingsSecurityActions security_actions_{*this, commands_, shell_feedback_, unlock_ensure_, pin_prompt_};
  SettingsRunLogsActions run_logs_actions_{*this, commands_, shell_feedback_};
  SettingsOwnDevices own_devices_{commands_, shell_feedback_, [this](const Error& err) { ReportFailure(err); }};
  SettingsMyRelays my_relays_{commands_, shell_feedback_, [this](const Error& err) { ReportFailure(err); }};
  SettingsProfileActions profile_actions_{*this, commands_, unlock_ensure_};
  StorageManagerController storage_manager_{commands_, shell_navigation_, shell_feedback_, [this]() {
                                              const ShellChromeSnapshot chrome = ChromeSnapshot();
                                              return selected_id_ == "storage" && chrome.nav_tab == NavTab::Me;
                                            }};
};

/**
 * What a "?" beside a setting asks PP 客服: "What does “<label>” do?" in the UI language. `label_key` is the
 * setting's own label key (a "settings." key); anything else asks nothing ("").
 */
std::string SettingHelpQuestion(const std::string& label_key);

} // namespace pbr
