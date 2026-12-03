// The pages a Settings row pushes (the PIN page, Link a new device, the recovery phrase, Service addresses, My relays,
// the custom endpoint, integrations) on both layouts: the real settings views over the real controller, the phone with
// the page over the section (settings.rml), the wide layout with the page in the right pane in place of the section
// (settings_detail.rml). The same row opens the same page through the same handler; the wide pane's second level goes
// up with its arrow and with Escape (the local back), picking another section starts at the section again, and the
// recovery words are not in the document before the PIN passes and not after the page is left.
#include "common/runtime/AppRuntime.h"
#include "feature/settings/SettingsCommands.h"
#include "foundation/data/Config.h"
#include "foundation/data/SessionStore.h"
#include "foundation/data/UserPreferences.h"
#include "foundation/i18n/LocalizationService.h"
#include "gui/SettingsController.h"
#include "gui/UserFeedback.h"
#include "gui/shell/DataModelHost.h"
#include "lib/ui/UiEditSession.h"

#include <ui/base/SystemInterface.h>
#include <ui/core/Core.h>
#include <ui/dom/Context.h>
#include <ui/dom/Element.h>
#include <ui/dom/ElementDocument.h>
#include <ui/dom/Event.h>
#include <ui/paint/RenderInterface.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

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

std::string ReadAsset(const std::string& relative) {
  std::ifstream in(std::filesystem::path(PP_BROWSER_ASSETS_DIR) / relative);
  std::stringstream buffer;
  buffer << in.rdbuf();
  return buffer.str();
}

// A view the way the app loads it: localized, its {{include:x}} files spelled out.
std::string ExpandedView(const std::string& key, int depth = 0) {
  std::string text = LocalizationService::Instance().LocalizeText(ReadAsset("views/" + key + ".rml"));
  const std::string marker = "{{include:";
  for (size_t at = text.find(marker); at != std::string::npos && depth < 8; at = text.find(marker)) {
    const size_t end = text.find("}}", at);
    const std::string name = text.substr(at + marker.size(), end - at - marker.size());
    text.replace(at, end + 2 - at, ExpandedView(name, depth + 1));
  }
  return text;
}

constexpr const char* kContext = "settings-pushed-pages-test";
const std::vector<std::string> kWords = {"alpha",  "bravo",    "charlie", "delta",  "echo",    "foxtrot",
                                         "golf",   "hotel",    "india",   "juliet", "kilo",    "lima",
                                         "mike",   "november", "oscar",   "papa",   "quebec",  "romeo",
                                         "sierra", "tango",    "uniform", "victor", "whiskey", "xray"};

class SettingsPushedPagesTest : public testing::TestWithParam<LayoutMode> {
protected:
  bool Wide() const { return GetParam() != LayoutMode::Compact; }

  void SetUp() override {
    AppRuntime::Initialize();
    while (UiEditSession::Instance().RemountBlocking()) {
      UiEditSession::Instance().EndRemount();
    }
    ASSERT_TRUE(LocalizationService::Instance().LoadFromAssets(PP_BROWSER_ASSETS_DIR));
    LocalizationService::Instance().SetPreferredLanguage("en");
    ui::SetRenderInterface(&render);
    ui::SetSystemInterface(&system);
    initialized = ui::Initialise();
    ASSERT_TRUE(initialized);
    context = ui::CreateContext(kContext, {900, 800});
    ASSERT_NE(context, nullptr);

    root = std::filesystem::temp_directory_path() /
           ("pp_pushed_pages_" + std::to_string(reinterpret_cast<uintptr_t>(this)));
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root / "profile");
    BootstrapResult bootstrap{};
    bootstrap.config = Config::DefaultAppConfig();
    bootstrap.config_path = (root / "config.json").string();
    bootstrap.data_dir = root.string();
    bootstrap.profile_data_dir = (root / "profile").string();
    bootstrap.profile_prefs = UserPreferences::DefaultProfile();
    bootstrap.profile_prefs.pin_is_default = false;
    store.SetUiDemo(false);
    store.Initialize(std::move(bootstrap));

    std::string phrase;
    for (const std::string& word : kWords) {
      phrase += (phrase.empty() ? "" : " ") + word;
    }
    commands.session_store = [this]() -> SessionStore& { return store; };
    commands.recovery_phrase = [phrase](const SecretText&) -> Roe<std::optional<SecretText>> {
      return std::optional<SecretText>(SecretText(phrase));
    };
    settings.BindCommands(commands);
    settings.BindShellFeedback(ports);
    UserFeedback::BindPorts(ports);
    PinPromptPorts pin;
    pin.show_verify = [this](const PinVerifyPurpose, PinGateCheck check, std::function<void()> on_ok) {
      ++pin_asks;
      if (hold_pin) {
        held_check = std::move(check);
        held_ok = std::move(on_ok);
        return;
      }
      check(SecretText("1234"), [on_ok = std::move(on_ok)](Roe<void>) { on_ok(); });
    };
    settings.BindPinPrompt(pin);
    BindNavigation();
    SettingsHost& host = settings;
    host.UiState().show_advanced_settings = "off";
    host.UiState().show_tester_options = "off";
    // A custom service (its addresses page only opens then): saved, so the section's reload keeps it.
    AppConfig config = store.Snapshot().config;
    config.backend.env = "custom";
    config.registration.base_url = "https://custom.example.test/api/relay";
    ASSERT_TRUE(static_cast<bool>(store.SaveConfig(config)));
    host.UiState().backend_env = "custom";
    host.UiState().registration_base_url = config.registration.base_url;
    host.UiState().backend_prod_available = true;
    host.PushToView(false);
    ASSERT_TRUE(settings.RegisterModel(context));
    // The real page host (the phone's page stack or the wide pane) and every section beside it, bound to the model.
    document = context->LoadDocumentFromMemory(
        "<rml><body><div data-model=\"settings\">"
        "<button id=\"toggle_adv\" data-event-click=\"toggle_advanced_settings()\">x</button>"
        "<button id=\"sel_sec\" data-event-click=\"select_section('security')\">x</button>"
        "<button id=\"sel_dev\" data-event-click=\"select_section('devices')\">x</button>"
        "<button id=\"sel_adv\" data-event-click=\"select_section('advanced')\">x</button>"
        "<p id=\"sp\">{{security_page}}</p><p id=\"spt\">{{security_page_title}}</p><p id=\"sel\">{{selected_id}}</p>"
        "</div>" +
        ExpandedView(Wide() ? "settings_detail" : "settings") + "<div id=\"sections\" data-model=\"settings\">" +
        ExpandedView("settings_sections") + "</div></body></rml>");
    ASSERT_NE(document, nullptr);
    document->Show();
    context->Update();
    settings.SyncLayoutMode();
    Click("toggle_adv"); // builds the section list incl. Advanced
    Click("sel_sec");
  }
  void TearDown() override {
    settings.BindShellNavigation({});
    UserFeedback::BindPorts({});
    settings.BindShellFeedback({});
    settings.BindPinPrompt({});
    DataModelHost::Instance().Clear();
    if (context) {
      ui::RemoveContext(kContext);
    }
    if (initialized) {
      ui::Shutdown();
    }
    ui::SetSystemInterface(nullptr);
    ui::SetRenderInterface(nullptr);
    AppRuntime::Shutdown();
    std::filesystem::remove_all(root);
  }

  void BindNavigation() {
    layout_mode = GetParam();
    ShellNavigationPorts nav;
    nav.snapshot = [this]() {
      ShellChromeSnapshot chrome;
      chrome.layout_mode = layout_mode;
      chrome.nav_tab = nav_tab;
      chrome.settings_detail_primary = layout_mode != LayoutMode::Compact && !chat_in_pane;
      return chrome;
    };
    nav.push_local_back = [this](const std::string& id, std::function<void()> commit) {
      back_stack.push_back({id, std::move(commit)});
    };
    nav.has_local_back = [this](const std::string& id) {
      return std::any_of(back_stack.begin(), back_stack.end(), [&id](const auto& entry) { return entry.first == id; });
    };
    nav.clear_local_back = [this](const std::string& id) {
      back_stack.erase(
          std::remove_if(back_stack.begin(), back_stack.end(), [&id](const auto& entry) { return entry.first == id; }),
          back_stack.end());
    };
    // The arrow, the system back and Escape all end here: the top entry's commit (ShellHost::CommitDismiss).
    nav.request_dismiss_instant = [this]() { return Escape(); };
    nav.set_secret_page_open = [this](const bool open) { secret_page_open = open; };
    settings.BindShellNavigation(std::move(nav));
  }
  /** Entries of the local back stack that are pages pushed over a section (the phone's section itself is one too). */
  size_t PagesOnTheBackStack() {
    return static_cast<size_t>(std::count_if(back_stack.begin(), back_stack.end(),
                                             [](const auto& entry) { return entry.first == "settings_subpage"; }));
  }
  bool Escape() {
    if (back_stack.empty()) {
      return false;
    }
    auto commit = std::move(back_stack.back().second);
    back_stack.pop_back();
    commit();
    return true;
  }
  void Settle() {
    AppRuntime::DrainWorkersThenUI();
    AppRuntime::RunUITasks();
    context->Update();
    AppRuntime::RunUITasks();
    context->Update();
  }
  void Click(const char* id) {
    document->GetElementById(id)->DispatchEvent(ui::EventId::Click, {});
    context->Update();
    Settle();
  }
  /** Clicks the real element of the section markup that carries `event` (the row the person taps). */
  void ClickRow(const std::string& event) {
    ui::ElementList found;
    document->QuerySelectorAll(found, "#sections [data-event-click^=\"" + event + "\"]");
    ASSERT_FALSE(found.empty()) << event;
    found[0]->DispatchEvent(ui::EventId::Click, {});
    context->Update();
    Settle();
  }
  /** The element that holds the pushed page: the phone's page over the section, the wide pane's second level. */
  ui::Element* PageRoot() {
    ui::ElementList found;
    document->QuerySelectorAll(found, Wide() ? ".settings-subpage-pane" : "#settings-subpage-view");
    return found.empty() ? nullptr : found[0];
  }
  size_t InPage(const std::string& selector) {
    ui::Element* root_element = PageRoot();
    if (!root_element) {
      return 0;
    }
    ui::ElementList found;
    root_element->QuerySelectorAll(found, selector);
    return found.size();
  }
  bool PageShown() {
    ui::Element* page = PageRoot();
    return page && page->IsVisible(true);
  }
  /** Clicks the element of the pushed page that carries `event`. */
  void ClickInPage(const std::string& event) {
    ui::Element* page = PageRoot();
    ASSERT_NE(page, nullptr);
    ui::ElementList found;
    page->QuerySelectorAll(found, "[data-event-click^=\"" + event + "\"]");
    ASSERT_FALSE(found.empty()) << event;
    found[0]->DispatchEvent(ui::EventId::Click, {});
    context->Update();
    Settle();
  }
  /** Runs the workers and the UI until `done` holds or the budget passes (TEST_STRATEGY "Deterministic tests" 1). */
  bool RunUntil(const std::function<bool()>& done) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!done()) {
      if (std::chrono::steady_clock::now() >= deadline) {
        return false;
      }
      Settle();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return true;
  }
  std::string Text(const char* id) { return document->GetElementById(id)->GetInnerRML().c_str(); }
  bool DocumentHoldsAWord() {
    const std::string text = document->GetInnerRML().c_str();
    return std::any_of(kWords.begin(), kWords.end(),
                       [&](const std::string& word) { return text.find(">" + word + "<") != std::string::npos; });
  }
  SettingsSecurityActions& Actions() { return settings.SecurityActionsForTest(); }

  NullRender render;
  QuietSystem system;
  ShellFeedbackPorts ports;
  SessionStore store;
  SettingsCommands commands;
  SettingsController settings;
  ui::Context* context = nullptr;
  ui::ElementDocument* document = nullptr;
  bool initialized = false;
  bool secret_page_open = false;
  bool hold_pin = false;
  int pin_asks = 0;
  PinGateCheck held_check;
  std::function<void()> held_ok;
  LayoutMode layout_mode = LayoutMode::Compact;
  bool chat_in_pane = false; // wide: a chat has replaced the settings pane on the Me tab
  NavTab nav_tab = NavTab::Me;
  std::filesystem::path root;
  std::vector<std::pair<std::string, std::function<void()>>> back_stack;
};

// Each row that pushes a page opens it, on both layouts, through the same handler with the same argument; the page
// holds the same rows (its own handlers) on both.
TEST_P(SettingsPushedPagesTest, EveryPushingRowOpensItsPageWithTheSameRowsInsideOnBothLayouts) {
  const struct {
    const char* select;
    const char* row;
    const char* page;
    const char* inside; // a handler or binding the page holds
  } entries[] = {
      {"sel_sec", "open_security_page('pin')", "pin", "change_pin()"},
      {"sel_dev", "open_security_page('transfer')", "transfer", "link_paste_offer()"},
      {"sel_adv", "open_security_page('ai_endpoint')", "ai_endpoint", "data-value=\"llm_model\""},
      {"sel_adv", "open_security_page('integrations')", "integrations", "data-value=\"search_provider\""},
      {"sel_adv", "open_security_page('backend_custom')", "backend_custom", "data-value=\"relay_base_url\""},
      {"sel_adv", "open_security_page('relays')", "relays", "start_add_my_relay()"},
  };
  for (const auto& entry : entries) {
    SCOPED_TRACE(entry.row);
    Click(entry.select);
    ASSERT_EQ(Text("sp"), "") << "a section starts on its rows";
    ClickRow(entry.row);
    EXPECT_EQ(Text("sp"), entry.page);
    EXPECT_TRUE(PageShown());
    EXPECT_FALSE(Text("spt").empty()) << "the page has its title";
    const std::string inside = entry.inside;
    const std::string selector =
        inside.rfind("data-value", 0) == 0 ? "[" + inside + "]" : "[data-event-click^=\"" + inside + "\"]";
    EXPECT_GT(InPage(selector), 0u) << "the page holds " << inside;
    ASSERT_TRUE(Escape()) << "one level, on the local back";
    Settle();
    EXPECT_EQ(Text("sp"), "");
    EXPECT_FALSE(PageShown());
    EXPECT_EQ(PagesOnTheBackStack(), 0u);
  }
}

// The wide pane's second level: the section stays mounted under the page, the left list keeps its selection, the arrow
// and Escape go up one level, and picking another section starts at that section.
TEST_P(SettingsPushedPagesTest, ThePanesSecondLevelGoesUpWithTheArrowAndEscapeAndASectionPickResetsIt) {
  if (!Wide()) {
    GTEST_SKIP() << "the phone's page stack is covered by the settings page tests";
  }
  ui::Element* mount = document->GetElementById("settings-section-mount-pane");
  ASSERT_NE(mount, nullptr);
  EXPECT_TRUE(mount->IsVisible(true)) << "the section";
  EXPECT_FALSE(PageShown());
  ClickRow("open_security_page('pin')");
  ASSERT_EQ(Text("sp"), "pin");
  EXPECT_TRUE(PageShown());
  EXPECT_FALSE(mount->IsVisible(true)) << "the page replaces the section in the pane";
  EXPECT_NE(document->GetElementById("settings-section-mount-pane"), nullptr) << "and the section stays mounted";
  EXPECT_EQ(Text("sel"), "security") << "the list's selection is kept";
  ASSERT_EQ(back_stack.size(), 1u);
  EXPECT_EQ(back_stack[0].first, "settings_subpage");
  // The back arrow in the pane's bar.
  ui::ElementList arrows;
  document->QuerySelectorAll(arrows, ".settings-detail-header--page .settings-back-btn");
  ASSERT_EQ(arrows.size(), 1u);
  arrows[0]->DispatchEvent(ui::EventId::Click, {});
  context->Update();
  Settle();
  EXPECT_EQ(Text("sp"), "");
  EXPECT_TRUE(mount->IsVisible(true));
  EXPECT_EQ(Text("sel"), "security");
  EXPECT_EQ(PagesOnTheBackStack(), 0u);
  // Escape (the shell's back): the same commit.
  ClickRow("open_security_page('pin')");
  ASSERT_EQ(Text("sp"), "pin");
  ASSERT_TRUE(Escape());
  Settle();
  EXPECT_EQ(Text("sp"), "");
  EXPECT_TRUE(mount->IsVisible(true));
  // Picking another section while a page is open starts that section at its rows.
  ClickRow("open_security_page('pin')");
  ASSERT_EQ(Text("sp"), "pin");
  Click("sel_dev");
  EXPECT_EQ(Text("sp"), "");
  EXPECT_EQ(Text("sel"), "devices");
  EXPECT_TRUE(mount->IsVisible(true));
  EXPECT_EQ(PagesOnTheBackStack(), 0u) << "no page left on the back stack";
}

// The recovery words: not in the document before the PIN passes, covered on the page, in the page only once revealed
// (never on the Security section), and gone after the page is left, whichever way.
TEST_P(SettingsPushedPagesTest, TheRecoveryWordsAreNotInTheDocumentBeforeThePinOrAfterLeavingThePage) {
  hold_pin = true;
  ClickRow("show_recovery_phrase()");
  ASSERT_TRUE(held_check) << "the row asks for the PIN first";
  EXPECT_EQ(pin_asks, 1);
  EXPECT_EQ(Text("sp"), "") << "no page before the PIN passes";
  EXPECT_FALSE(DocumentHoldsAWord());
  EXPECT_EQ(InPage(".recovery-card"), 0u);
  held_check(SecretText("1234"), [this](Roe<void>) { held_ok(); });
  Settle();
  ASSERT_EQ(Text("sp"), "recovery");
  EXPECT_TRUE(PageShown());
  EXPECT_TRUE(secret_page_open);
  EXPECT_EQ(InPage(".recovery-card"), 24u) << "covered: the cards are there";
  EXPECT_FALSE(DocumentHoldsAWord()) << "and no word";
  hold_pin = false;
  ui::ElementList reveal;
  document->QuerySelectorAll(reveal, ".recovery-reveal");
  ASSERT_FALSE(reveal.empty());
  reveal[0]->DispatchEvent(ui::EventId::Click, {});
  context->Update();
  Settle();
  EXPECT_TRUE(DocumentHoldsAWord()) << "revealed on the page";
  ui::Element* sections = document->GetElementById("sections");
  const std::string section_markup = sections->GetInnerRML().c_str();
  for (const std::string& word : kWords) {
    EXPECT_EQ(section_markup.find(">" + word + "<"), std::string::npos) << word << " never on the Security section";
  }
  EXPECT_TRUE(Escape());
  Settle();
  EXPECT_FALSE(DocumentHoldsAWord()) << "gone with the page";
  EXPECT_FALSE(Actions().RecoveryPhraseShown());
  EXPECT_FALSE(secret_page_open);
  // And again by picking another section.
  ClickRow("show_recovery_phrase()");
  ASSERT_EQ(Text("sp"), "recovery");
  Click("sel_dev");
  EXPECT_FALSE(DocumentHoldsAWord());
  EXPECT_FALSE(Actions().RecoveryPhraseShown());
}

// A chat replacing the wide right pane on the Me tab (a desktop notification click) takes the pushed page with it, as
// the back arrow would: no page entry stays on the back stack (the next Escape is the chat's), what the page held (a
// link reply, the recovery words) is gone, and the pane comes back on the section. The PIN page holds no field (the PIN
// gate keeps them, B2).
TEST_P(SettingsPushedPagesTest, AChatReplacingTheWidePaneTakesEveryPushedPageWithIt) {
  if (!Wide()) {
    GTEST_SKIP() << "the wide right pane";
  }
  std::atomic<int> sealed{0};
  commands.scan_link_offer = [](std::function<void(std::string)> done) { done("offer"); };
  commands.link_offer_code = [](const std::string&) -> Roe<std::string> { return std::string("1234"); };
  commands.seal_link_reply = [&sealed](const std::string&) -> Roe<std::vector<uint8_t>> {
    ++sealed;
    return std::vector<uint8_t>{1, 2, 3};
  };
  commands.load_pin_protection = []() { return PinProtectionView{.ready = true, .unlocked = true}; };
  commands.verify_pin = [](const SecretText&) -> Roe<void> { return {}; };
  settings.BindCommands(commands);
  ports.show_confirm = [](const std::string&, const std::string&, std::function<void(bool)> on_result,
                          const std::string&) { on_result(true); };
  settings.BindShellFeedback(ports);

  const struct {
    const char* select;
    const char* section;
    const char* row;
    const char* page;
  } entries[] = {
      {"sel_sec", "security", "open_security_page('pin')", "pin"},
      {"sel_sec", "security", "show_recovery_phrase()", "recovery"},
      {"sel_dev", "devices", "open_security_page('transfer')", "transfer"},
      {"sel_adv", "advanced", "open_security_page('backend_custom')", "backend_custom"},
      {"sel_adv", "advanced", "open_security_page('relays')", "relays"},
      {"sel_adv", "advanced", "open_security_page('ai_endpoint')", "ai_endpoint"},
      {"sel_adv", "advanced", "open_security_page('integrations')", "integrations"},
  };
  ui::Element* mount = document->GetElementById("settings-section-mount-pane");
  ASSERT_NE(mount, nullptr);
  for (const auto& entry : entries) {
    SCOPED_TRACE(entry.page);
    Click(entry.select);
    ClickRow(entry.row);
    ASSERT_EQ(Text("sp"), entry.page);
    ASSERT_EQ(PagesOnTheBackStack(), 1u);
    if (std::string(entry.page) == "transfer") {
      ClickInPage("link_scan_offer()");
      ASSERT_TRUE(RunUntil([&] { return Actions().LinkReplyShown(); })) << "the link reply is up";
    }

    chat_in_pane = true;
    settings.OnShellLayoutSynced();
    Settle();
    EXPECT_EQ(Text("sp"), "") << "the page goes with the pane";
    EXPECT_EQ(PagesOnTheBackStack(), 0u) << "the next Escape is the chat's";
    EXPECT_FALSE(secret_page_open);
    EXPECT_FALSE(Actions().LinkReplyShown()) << "the link reply does not wait behind the chat";
    EXPECT_FALSE(Actions().RecoveryPhraseShown());
    EXPECT_FALSE(DocumentHoldsAWord());
    EXPECT_FALSE(Escape()) << "nothing of Settings answers Escape";

    chat_in_pane = false;
    settings.OnShellLayoutSynced();
    Settle();
    EXPECT_EQ(Text("sel"), entry.section) << "back on Settings: the section";
    EXPECT_EQ(Text("sp"), "");
    EXPECT_FALSE(PageShown());
    EXPECT_TRUE(mount->IsVisible(true));
  }
  EXPECT_EQ(sealed.load(), 1);
}

// ShowsSecuritySection feeds the app's secret-page protection (SetSecretPage / SetSecretLegible: no screen capture or
// sharing of the window, the iPad cover while recording, no AI dot). It is on while Account & security or one of its
// pages is in front of the person, and off on other sections, behind a chat that replaced the wide pane, and on another
// tab. The phone's values are as before (its tab is checked by Application).
TEST_P(SettingsPushedPagesTest, TheSecretPageFlagIsOnOnlyWhileTheSecuritySectionIsOnScreen) {
  EXPECT_TRUE(settings.ShowsSecuritySection()) << "the section";
  ClickRow("open_security_page('pin')");
  ASSERT_EQ(Text("sp"), "pin");
  EXPECT_TRUE(settings.ShowsSecuritySection()) << "its PIN page";
  ASSERT_TRUE(Escape());
  Settle();
  ClickRow("show_recovery_phrase()");
  ASSERT_EQ(Text("sp"), "recovery");
  EXPECT_TRUE(settings.ShowsSecuritySection()) << "its recovery phrase page";
  EXPECT_TRUE(settings.ShowsRecoveryPhrase());
  ASSERT_TRUE(Escape());
  Settle();
  EXPECT_FALSE(settings.ShowsRecoveryPhrase());
  Click("sel_dev");
  EXPECT_FALSE(settings.ShowsSecuritySection()) << "another section";
  Click("sel_adv");
  EXPECT_FALSE(settings.ShowsSecuritySection());
  Click("sel_sec");
  EXPECT_TRUE(settings.ShowsSecuritySection());

  if (Wide()) {
    chat_in_pane = true;
    settings.OnShellLayoutSynced();
    Settle();
    EXPECT_FALSE(settings.ShowsSecuritySection()) << "a chat replaced the pane";
    chat_in_pane = false;
    settings.OnShellLayoutSynced();
    Settle();
    EXPECT_TRUE(settings.ShowsSecuritySection()) << "the pane is back on the section";
  }

  nav_tab = NavTab::Sessions;
  settings.OnMeSurfaceClosed();
  if (Wide()) {
    EXPECT_FALSE(settings.ShowsSecuritySection()) << "another tab";
  } else {
    EXPECT_TRUE(settings.ShowsSecuritySection()) << "the phone's value as before (Application checks the tab)";
  }
}

INSTANTIATE_TEST_SUITE_P(Layouts, SettingsPushedPagesTest, testing::Values(LayoutMode::Compact, LayoutMode::Expanded),
                         [](const testing::TestParamInfo<LayoutMode>& info) {
                           return info.param == LayoutMode::Compact ? "Phone" : "Wide";
                         });

} // namespace
} // namespace pbr
