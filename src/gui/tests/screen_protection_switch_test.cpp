// P012 — the Screen protection switch (Me → Account & security). The real SettingsController with its real event, a real
// SessionStore over a scratch profile directory: one tap flips the value, saves it at once (no debounce), and the
// callback the app installs (ScreenProtectionOnFrom) reads the new value through the real save path.
#include "feature/settings/SettingsCommands.h"
#include "foundation/data/SessionStore.h"
#include "foundation/data/UserPreferences.h"
#include "foundation/error/AppError.h"
#include "foundation/i18n/LocalizationService.h"
#include "foundation/platform/Platform.h"
#include "gui/ProfileSettingsSection.h"
#include "gui/SettingsController.h"
#include "gui/SettingsHost.h"
#include "gui/shell/DataModelHost.h"
#include "gui/shell/SecureScreenPolicy.h"
#include "lib/ui/UiEditSession.h"

#include <ui/base/SystemInterface.h>
#include <ui/core/Core.h>
#include <ui/dom/Context.h>
#include <ui/dom/Element.h>
#include <ui/dom/ElementDocument.h>
#include <ui/dom/Event.h>
#include <ui/paint/RenderInterface.h>
#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace pbr {
namespace {

class NullRender : public ui::RenderInterface {
public:
  ui::CompiledGeometryHandle CompileGeometry(ui::Span<const ui::Vertex>, ui::Span<const int>) override { return 1; }
  void RenderGeometry(ui::CompiledGeometryHandle, ui::Vector2f, ui::TextureHandle) override {}
  void ReleaseGeometry(ui::CompiledGeometryHandle) override {}
  ui::TextureHandle LoadTexture(ui::Vector2i&, const ui::String&) override { return 0; }
  ui::TextureHandle GenerateTexture(ui::Span<const ui::byte>, ui::Vector2i) override { return 1; }
  void ReleaseTexture(ui::TextureHandle) override {}
  void EnableScissorRegion(bool) override {}
  void SetScissorRegion(ui::Rectanglei) override {}
};

class QuietSystem : public ui::SystemInterface {
public:
  double GetElapsedTime() override { return 0.0; }
};

constexpr const char* kContext = "screen-protection-switch-test";

class ScreenProtectionSwitchTest : public testing::Test {
protected:
  void SetUp() override {
    ASSERT_TRUE(LocalizationService::Instance().LoadFromAssets(PP_BROWSER_ASSETS_DIR));
    LocalizationService::Instance().SetPreferredLanguage("en");
    ui::SetRenderInterface(&render);
    ui::SetSystemInterface(&system);
    initialized = ui::Initialise();
    ASSERT_TRUE(initialized);
    context = ui::CreateContext(kContext, {400, 800});
    ASSERT_NE(context, nullptr);

    dir = std::filesystem::temp_directory_path() /
          ("pp-screen-protection-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(dir);
    BootstrapResult bootstrap;
    bootstrap.profile_data_dir = dir.string();
    bootstrap.profile_prefs.screen_protection = true; // a profile that has the switch on
    store.Initialize(std::move(bootstrap));

    commands.session_store = [this]() -> SessionStore& { return store; };
    settings.BindCommands(commands);
    host().UiState().screen_protection = "on";
    host().PushToView(false);

    ASSERT_TRUE(settings.RegisterModel(context));
    document = context->LoadDocumentFromMemory(
        "<rml><body><div data-model=\"settings\">"
        "<button id=\"toggle\" data-event-click=\"toggle_screen_protection()\">x</button>"
        "<button id=\"notify\" data-event-click=\"toggle_show_notifications()\">x</button></div></body></rml>");
    ASSERT_NE(document, nullptr);
    document->Show();
    context->Update();
  }
  void TearDown() override {
    while (UiEditSession::Instance().RemountBlocking()) {
      UiEditSession::Instance().EndRemount();
    }
    DataModelHost::Instance().Clear();
    if (context) {
      ui::RemoveContext(kContext);
    }
    if (initialized) {
      ui::Shutdown();
    }
    ui::SetSystemInterface(nullptr);
    ui::SetRenderInterface(nullptr);
    std::error_code ignored;
    std::filesystem::remove_all(dir, ignored);
  }

  void Tap() {
    document->GetElementById("toggle")->DispatchEvent(ui::EventId::Click, {});
    context->Update();
  }
  void TapNotifications() {
    document->GetElementById("notify")->DispatchEvent(ui::EventId::Click, {});
    context->Update();
  }
  SettingsHost& host() { return settings; }
  /** What the next launch would read: the file on disk, not the store's memory. */
  bool ValueOnDisk() const {
    auto loaded = UserPreferences::LoadProfile(dir.string());
    EXPECT_TRUE(static_cast<bool>(loaded));
    return static_cast<bool>(loaded) && loaded->screen_protection;
  }

  NullRender render;
  QuietSystem system;
  SessionStore store;
  SettingsCommands commands;
  SettingsController settings;
  ui::Context* context = nullptr;
  ui::ElementDocument* document = nullptr;
  bool initialized = false;
  std::filesystem::path dir;
};

// iOS can only cover the app switcher (SecureScreen_Ios.mm), so its caption must not promise screenshot blocking.
TEST(ScreenProtectionHintTest, OnlyIosGetsTheAppSwitcherCaption) {
  EXPECT_TRUE(ScreenProtectionHintIsIos(PlatformKind::IOS));
  EXPECT_FALSE(ScreenProtectionHintIsIos(PlatformKind::Android));
  EXPECT_FALSE(ScreenProtectionHintIsIos(PlatformKind::Desktop));
}

// Linux has no SecureScreen backend; Windows and macOS (and the phones) have one.
TEST(ScreenProtectionHintTest, TheRowIsHiddenOnlyOnLinux) {
  EXPECT_FALSE(ScreenProtectionIsAvailable("linux"));
  for (const char* os : {"windows", "macos", "ios", "android"}) {
    EXPECT_TRUE(ScreenProtectionIsAvailable(os)) << os;
  }
  EXPECT_EQ(ScreenProtectionIsAvailable(Platform::OsName()), std::string(Platform::OsName()) != "linux");
}

TEST(ScreenProtectionHintTest, BothCaptionsExistInBothLanguages) {
  for (const char* lang : {"en", "zh-Hans"}) {
    ASSERT_TRUE(LocalizationService::Instance().LoadFromAssets(PP_BROWSER_ASSETS_DIR));
    LocalizationService::Instance().SetPreferredLanguage(lang);
    EXPECT_NE(Tr("settings.security.screen_protection_hint_ios"), "settings.security.screen_protection_hint_ios")
        << lang;
    EXPECT_NE(Tr("settings.security.screen_protection_hint_ios"), Tr("settings.security.screen_protection_hint"))
        << lang;
  }
}

// Item: the state a page starts from agrees with the build default, so nothing that renders or flushes it before the
// session sync fills it can show or write the other value.
TEST(ScreenProtectionDefaultTest, ADefaultConstructedStateAgreesWithTheBuildDefault) {
  EXPECT_EQ(SettingsUiState{}.screen_protection == "on", kScreenProtectionDefault);
}

TEST(ScreenProtectionDefaultTest, AFlushBeforeAnySyncLeavesAProfileThatNeverSavedTheSwitchAlone) {
  const std::filesystem::path scratch =
      std::filesystem::temp_directory_path() /
      ("pp-screen-protection-flush-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(scratch);
  BootstrapResult bootstrap;
  bootstrap.profile_data_dir = scratch.string();
  SessionStore fresh_store;
  fresh_store.Initialize(std::move(bootstrap));
  ASSERT_EQ(fresh_store.Snapshot().profile_prefs.screen_protection, kScreenProtectionDefault);

  SettingsCommands no_commands;
  ProfileSettingsSection section;
  section.BindPorts(&no_commands);
  SettingsUiState never_synced;
  ASSERT_TRUE(static_cast<bool>(section.Flush(never_synced, fresh_store)));
  EXPECT_EQ(fresh_store.Snapshot().profile_prefs.screen_protection, kScreenProtectionDefault);
}

// The toggle saves its own field only: a pending edit of another profile field neither goes out with it nor can hold it back.
TEST_F(ScreenProtectionSwitchTest, APendingUnrelatedProfileEditIsNotSavedByTheToggle) {
  const bool notifications = store.Snapshot().profile_prefs.show_notifications;
  TapNotifications(); // debounced: pending in the page, not in the store
  ASSERT_EQ(store.Snapshot().profile_prefs.show_notifications, notifications);
  Tap();
  EXPECT_FALSE(store.Snapshot().profile_prefs.screen_protection);
  EXPECT_FALSE(ValueOnDisk());
  EXPECT_EQ(store.Snapshot().profile_prefs.show_notifications, notifications) << "still pending, not saved early";
  // The section's own later flush saves the pending edit and does not write a stale switch value back.
  settings.OnMeSurfaceClosed();
  EXPECT_EQ(store.Snapshot().profile_prefs.show_notifications, !notifications);
  EXPECT_FALSE(store.Snapshot().profile_prefs.screen_protection);
  EXPECT_FALSE(ValueOnDisk());
}

// A profile section flush that fails on another field (the nickname save) must neither run for the toggle nor keep it from being saved.
TEST_F(ScreenProtectionSwitchTest, TheToggleIsSavedEvenWhenTheNicknameSaveWouldFail) {
  int nickname_saves = 0;
  commands.save_profile_nickname = [&nickname_saves](const std::string&) -> Roe<void> {
    ++nickname_saves;
    return AppError::Network(Err::Network::HttpRejected, "refused");
  };
  settings.BindCommands(commands);
  Tap();
  EXPECT_EQ(nickname_saves, 0);
  EXPECT_FALSE(store.Snapshot().profile_prefs.screen_protection);
  EXPECT_FALSE(ValueOnDisk());
}

TEST_F(ScreenProtectionSwitchTest, ATapFlipsTheValueAndItIsSavedAtOnceWithoutWaitingForTheDebounce) {
  ASSERT_TRUE(store.Snapshot().profile_prefs.screen_protection);
  Tap();
  EXPECT_FALSE(store.Snapshot().profile_prefs.screen_protection) << "in the store at once";
  EXPECT_FALSE(ValueOnDisk()) << "on disk at once: killing the app now keeps it";
  Tap();
  EXPECT_TRUE(store.Snapshot().profile_prefs.screen_protection);
  EXPECT_TRUE(ValueOnDisk());
}

TEST_F(ScreenProtectionSwitchTest, TheInstalledCallbackFollowsTheStoreInBothDirections) {
  const std::function<bool()> installed = ScreenProtectionOnFrom(store);
  EXPECT_TRUE(installed()) << "before the settings page was ever used";
  Tap();
  EXPECT_FALSE(installed());
  Tap();
  EXPECT_TRUE(installed());
}

TEST_F(ScreenProtectionSwitchTest, AStoredValueIsNotTheBuildsDefault) {
  ProfilePreferences prefs = store.Snapshot().profile_prefs;
  prefs.screen_protection = !kScreenProtectionDefault;
  ASSERT_TRUE(static_cast<bool>(store.SaveProfilePrefs(prefs)));
  EXPECT_EQ(ScreenProtectionOnFrom(store)(), !kScreenProtectionDefault);
}

// The switch must show what protection reads (the store), also when the save did not happen.
TEST_F(ScreenProtectionSwitchTest, AFailedSaveLeavesTheSwitchShowingTheValueInForce) {
  const std::filesystem::path blocker = dir / "not-a-directory";
  std::ofstream(blocker).put('x'); // a file where the profile directory should be: the save cannot succeed
  BootstrapResult bootstrap;
  bootstrap.profile_data_dir = (blocker / "profile").string();
  bootstrap.profile_prefs.screen_protection = true;
  SessionStore failing;
  failing.Initialize(std::move(bootstrap));
  commands.session_store = [&failing]() -> SessionStore& { return failing; };
  settings.BindCommands(commands);

  Tap();
  EXPECT_TRUE(failing.Snapshot().profile_prefs.screen_protection) << "the store kept the old value";
  EXPECT_EQ(std::string(host().UiState().screen_protection.c_str()), "on") << "the switch shows it, not the tap";
  Tap();
  EXPECT_EQ(std::string(host().UiState().screen_protection.c_str()), "on");
}

TEST_F(ScreenProtectionSwitchTest, ATapWhileSavingIsHeldBackLeavesTheSwitchShowingTheValueInForce) {
  UiEditSession::Instance().BeginRemount(); // MarkSectionDirty / FlushSection do nothing meanwhile
  Tap();
  UiEditSession::Instance().EndRemount();
  EXPECT_TRUE(store.Snapshot().profile_prefs.screen_protection);
  EXPECT_EQ(std::string(host().UiState().screen_protection.c_str()), "on");
}

} // namespace
} // namespace pbr
