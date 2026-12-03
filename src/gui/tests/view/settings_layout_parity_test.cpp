// The desktop (wide) Settings follow the phone's arrangement: the same rows, in the same order, with the same labels,
// captions, "?" marks and handlers; only mouse and the two-pane window may differ (Kenneth 2026-12-03).
//
// Every settings view is one file for both layouts; the phone and the wide layout differ only through the classes
// settings-phone-only / settings-desktop-only / settings-wide-too (components.rcss, wide.rcss). This test replays that
// visibility from the markup and the two stylesheets' rules and compares, per view, the sequence of what each layout
// shows: handlers (data-event-*), bindings and label keys. What is allowed to differ is listed below with the reason, so
// a row added to one layout only (or moved on one) fails here instead of drifting.
//
// Also pinned: the phone's sequence (data/settings_phone_rows.txt: it must not change with a desktop-only change) and
// how often each high-risk handler (PIN, recovery phrase, linked devices, service, resets) is bound on each layout.
#include <gtest/gtest.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace pbr {
namespace {

std::string ReadFile(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream buffer;
  buffer << in.rdbuf();
  std::string text = buffer.str();
  text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
  return text;
}

std::string ReadAsset(const std::string& relative) {
  return ReadFile(std::filesystem::path(PP_BROWSER_ASSETS_DIR) / relative);
}

std::string StripComments(const std::string& text) {
  std::string out;
  size_t at = 0;
  while (at < text.size()) {
    const size_t open = text.find("<!--", at);
    if (open == std::string::npos) {
      out.append(text, at, std::string::npos);
      break;
    }
    out.append(text, at, open - at);
    const size_t close = text.find("-->", open);
    if (close == std::string::npos) {
      break;
    }
    at = close + 3;
  }
  return out;
}

bool HasClass(const std::string& tag, const std::string& cls) {
  const size_t at = tag.find("class=\"");
  if (at == std::string::npos) {
    return false;
  }
  const size_t start = at + 7;
  const std::string value = " " + tag.substr(start, tag.find('"', start) - start) + " ";
  return value.find(" " + cls + " ") != std::string::npos;
}

struct Open {
  bool phone_only = false;   // hidden on the wide layout (wide.rcss) unless wide_too
  bool desktop_only = false; // hidden on the phone
  bool wide_too = false;     // settings-wide-too beside settings-phone-only: shown on the wide layout as well
  bool head = false;         // a group heading: hidden in both layouts' grouped pages
  bool q_head = false;       // settings-q-head: the heading that carries a "?" stays on the wide layout
};

struct Token {
  std::string text;
  bool phone = false; // shown on the phone
  bool wide = false;  // shown on the wide layout
};

// Handlers, bindings and labels of one view, in document order, with where each is shown.
std::vector<Token> Scan(const std::string& raw, bool profile_page) {
  static const std::regex token_re(
      R"((\{\{[^}]*\}\}|data-event-[a-z]+="[^"]*"|data-value="[^"]*"|data-class-settings-switch--on="[^"]*"|data-help-key="[^"]*"))");
  const std::string text = StripComments(raw);
  std::vector<Token> found;
  std::vector<Open> stack;
  const auto add = [&](const std::string& segment) {
    bool phone_only = false;
    bool desktop_only = false;
    bool head = false;
    bool q_head = false;
    bool phone_only_hidden_on_wide = false;
    for (const Open& open : stack) {
      phone_only = phone_only || open.phone_only;
      desktop_only = desktop_only || open.desktop_only;
      head = head || open.head;
      q_head = q_head || open.q_head;
      phone_only_hidden_on_wide = phone_only_hidden_on_wide || (open.phone_only && !open.wide_too);
    }
    for (std::sregex_iterator it(segment.begin(), segment.end(), token_re), end; it != end; ++it) {
      Token token;
      token.text = (*it)[1].str();
      token.phone = !desktop_only && !head;
      // My profile on the wide layout shows the phone's rows and hides the desktop's (wide.rcss, .settings-detail--profile).
      token.wide = profile_page ? (!desktop_only && !head) : (!phone_only_hidden_on_wide && (!head || q_head));
      found.push_back(token);
    }
  };
  size_t cur = 0;
  size_t at = 0;
  while (at < text.size()) {
    if (text[at] != '<') {
      ++at;
      continue;
    }
    size_t end = at + 1;
    bool quoted = false;
    while (end < text.size()) {
      const char c = text[end];
      if (c == '"') {
        quoted = !quoted;
      } else if (c == '>' && !quoted) {
        break;
      }
      ++end;
    }
    ++end;
    add(text.substr(cur, at - cur));
    const std::string tag = text.substr(at, end - at);
    if (tag.compare(0, 2, "</") == 0) {
      if (!stack.empty()) {
        stack.pop_back();
      }
    } else {
      Open open;
      open.phone_only = HasClass(tag, "settings-phone-only");
      open.desktop_only = HasClass(tag, "settings-desktop-only");
      open.wide_too = HasClass(tag, "settings-wide-too");
      open.head = HasClass(tag, "group-head") && !HasClass(tag, "group-head--field");
      open.q_head = HasClass(tag, "settings-q-head");
      stack.push_back(open);
      add(tag);
      stack.pop_back();
      if (tag.size() < 2 || tag.compare(tag.size() - 2, 2, "/>") != 0) {
        stack.push_back(open);
      }
    }
    cur = end;
    at = end;
  }
  add(text.substr(cur));
  EXPECT_TRUE(stack.empty()) << "unbalanced tags";
  return found;
}

// Every settings view that renders in a page body (sections and their sub-page fragments); the two list / detail hosts
// have their own tests (settings_wide_layout_test).
std::vector<std::string> Views() {
  std::vector<std::string> names;
  for (const auto& entry : std::filesystem::directory_iterator(std::filesystem::path(PP_BROWSER_ASSETS_DIR) / "views")) {
    const std::string name = entry.path().stem().string();
    if (name.rfind("settings_", 0) == 0 && name != "settings_wide" && name != "settings_detail" &&
        name != "settings_sections") {
      names.push_back(name);
    }
  }
  std::sort(names.begin(), names.end());
  return names;
}

std::vector<Token> ScanView(const std::string& name) {
  return Scan(ReadAsset("views/" + name + ".rml"), name == "settings_section_profile");
}

std::vector<std::string> Shown(const std::vector<Token>& tokens, bool wide, const std::set<std::string>& skip) {
  std::vector<std::string> out;
  for (const Token& token : tokens) {
    if ((wide ? token.wide : token.phone) && skip.count(token.text) == 0) {
      out.push_back(token.text);
    }
  }
  return out;
}

using Allow = std::map<std::string, std::set<std::string>>;

// What a layout shows that the other does not, per view, each with its mark:
//  (W) the wide window or the mouse needs it (pickers are float menus there, the pane has no page stack, so a page the
//      phone pushes is shown inline under it);
//  (Q) not decided: the owner is asked (PIN, recovery phrase, linked devices, service, relays; docs/ui/UI_DESIGN_SYSTEM.md, Settings / Me).
// The handler of every such row is the same on both layouts (HighRiskHandlersAreBoundOnBothLayouts).
const Allow& Allowed() {
  static const Allow allowed = {
      {"settings_section_advanced",
       {// (Q) Service / custom addresses, My relays: the phone opens pages, the wide layout shows the same files inline.
        "data-event-click=\"show_setting_note('settings.network.backend','settings.network.backend.help')\"",
        "{{i18n:settings.network.backend.help}}", "data-event-click=\"open_security_page('backend_custom')\"",
        "{{i18n:settings.network.backend.custom_addresses}}", "data-event-click=\"open_security_page('relays')\"",
        "data-event-click=\"ask_setting_help('settings.relays.title')\"", "{{i18n:settings.relays.title}}",
        "{{include:settings_section_advanced_backend}}", "{{include:settings_section_advanced_relays}}",
        // (W) Preset: a chooser row on the phone, the desktop's own <select>; both go through ApplyLlmPresetChoice /
        // on_llm_preset_changed (SettingsRealViewTest compares the two paths).
        "data-event-click=\"on_choose_llm_preset()\"", "{{llm_preset_label}}", "data-event-change=\"on_llm_preset_changed()\"",
        "data-value=\"llm_preset\"", "{{i18n:settings.llm.preset_brief}}", "{{i18n:settings.llm.preset_cloud}}",
        "{{i18n:settings.llm.preset_custom}}", "{{i18n:settings.llm.preset_ollama}}",
        // (W) the free-text pages (custom AI endpoint, integrations): a row to a page on the phone, the fields inline.
        "data-event-click=\"open_security_page('ai_endpoint')\"", "{{i18n:settings.llm.endpoint.title}}",
        "{{llm_model}}", "{{i18n:settings.advanced.not_set}}", "{{include:settings_section_advanced_endpoint}}",
        "data-event-click=\"open_security_page('integrations')\"", "{{i18n:settings.integrations.page.title}}",
        "{{search_provider}}", "{{include:settings_section_advanced_integrations}}"}},
      {"settings_section_advanced_backend", {"{{i18n:settings.network.backend.custom_caption}}"}}, // (Q) service
      {"settings_section_appearance",
       {// Hidden on both layouts by an inline display:none until Home has a widgets page (ChatController kWidgetsPageOnHome).
        "data-class-settings-switch--on=\"home_show_dynamic == 'on'\"", "data-event-click=\"open_home_edit()\"",
        "data-event-click=\"toggle_home_show_dynamic()\"", "{{i18n:settings.home_dynamic.help}}",
        "{{i18n:settings.home_dynamic.label}}", "{{i18n:settings.home_widgets.help}}",
        "{{i18n:settings.home_widgets.label}}"}},
      {"settings_section_devices",
       {// (Q) Linked devices: the phone's hero, one row per device (a tap opens the action sheet) and the read-only list of a
        // linked device; the wide layout has the transfer block inline and a card with buttons per device.
        "data-event-click=\"ask_setting_help('settings.security.transfer_row')\"",
        "data-event-click=\"make_main_device(device_index)\"", "data-event-click=\"open_own_device_actions(device_index)\"",
        "data-event-click=\"open_security_page('transfer')\"", "data-event-click=\"remove_own_device(device_index)\"",
        "{{device.name}}", "{{i18n:settings.security.copy.help}}", "{{i18n:settings.security.devices.handover_hint}}",
        "{{i18n:settings.security.devices.help}}", "{{i18n:settings.security.devices.hero_sub}}",
        "{{i18n:settings.security.devices.hero}}", "{{i18n:settings.security.devices.linked_note_sub}}",
        "{{i18n:settings.security.devices.linked_note}}", "{{i18n:settings.security.devices.main}}",
        "{{i18n:settings.security.devices.make_main}}", "{{i18n:settings.security.devices.none}}",
        "{{i18n:settings.security.devices.not_main}}", "{{i18n:settings.security.devices.remove}}",
        "{{i18n:settings.security.devices.rename}}", "{{i18n:settings.security.devices.role_main_manage}}",
        "{{i18n:settings.security.devices.role_other}}", "{{i18n:settings.security.transfer_row}}",
        "{{include:settings_security_transfer}}", "{{own_main_note}}"}},
      {"settings_section_security",
       {// (Q) PIN and recovery phrase: the phone has the PIN row (a page of its own) and the recovery row (a page with the
        // words); the wide layout has the status line, the PIN buttons inline and the words under a heading.
        "data-event-click=\"ask_setting_help('settings.help.topic.pin')\"",
        "data-event-click=\"hide_recovery_phrase()\"",
        "data-event-click=\"open_security_page('pin')\"", "{{i18n:settings.security.pin_row}}",
        "{{i18n:settings.security.protection_title}}", "{{i18n:settings.security.protection}}",
        "{{i18n:settings.security.recovery.done}}", "{{i18n:settings.security.recovery.shown_hint}}",
        "{{i18n:settings.security.recovery.write_down}}", "{{i18n:settings.security.recovery}}",
        "{{include:settings_security_pin}}", "{{include:settings_security_recovery}}", "{{pin_protection_status}}"}},
      {"settings_security_transfer",
       {// (Q) Link a new device: the wide layout adds two captions (its heading is hidden like every group heading).
        "{{i18n:settings.security.link_device.help}}", "{{i18n:settings.security.link_device.reset_hint}}"}},
  };
  return allowed;
}

// (Q) Tokens that both layouts show the same number of times but at another place in the view (a "?" in a heading on one
// layout and in the row on the other; the device role labels in a card of buttons vs rows).
const Allow& Moved() {
  static const Allow moved = {
      {"settings_section_devices",
       {"{{i18n:settings.security.devices.role_this_main}}", "{{i18n:settings.security.devices.role_this}}"}},
      {"settings_section_security", {"data-event-click=\"ask_setting_help('settings.security.recovery')\""}},
  };
  return moved;
}

// Views whose rows are the same on both layouts but laid out in another order (the multiset is still compared).
const std::set<std::string>& OrderMayDiffer() {
  static const std::set<std::string> views = {
      "settings_security_pin", // (Q) PIN: buttons under a caption on the wide layout, one card of rows on the phone
  };
  return views;
}

} // namespace

TEST(SettingsLayoutParityTest, EveryViewShowsTheSameRowsInTheSameOrderOnBothLayouts) {
  const std::vector<std::string> views = Views();
  ASSERT_GE(views.size(), 17u);
  const Allow& allowed = Allowed();
  for (const std::string& name : views) {
    const std::vector<Token> tokens = ScanView(name);
    const auto it = allowed.find(name);
    std::set<std::string> skip = it == allowed.end() ? std::set<std::string>() : it->second;
    const auto moved_it = Moved().find(name);
    const std::set<std::string> moved = moved_it == Moved().end() ? std::set<std::string>() : moved_it->second;
    skip.insert(moved.begin(), moved.end());
    std::vector<std::string> phone = Shown(tokens, false, skip);
    std::vector<std::string> wide = Shown(tokens, true, skip);
    if (OrderMayDiffer().count(name)) {
      std::sort(phone.begin(), phone.end());
      std::sort(wide.begin(), wide.end());
    }
    EXPECT_EQ(phone, wide) << name << ": a row, caption, \"?\" or handler is on one layout only (or in another order)";
    // An allow-list entry that no longer differs is stale: remove it so the list stays the whole truth.
    for (const std::string& entry : skip) {
      const auto count = [&](bool wide_side) {
        return std::count_if(tokens.begin(), tokens.end(), [&](const Token& token) {
          return token.text == entry && (wide_side ? token.wide : token.phone);
        });
      };
      if (moved.count(entry)) {
        EXPECT_EQ(count(false), count(true)) << name << ": " << entry << " is listed as moved but its count differs";
        EXPECT_GT(count(false), 0) << name << ": " << entry << " is listed as moved but is not there";
      } else {
        EXPECT_NE(count(false), count(true)) << name << ": " << entry << " is listed as different but is not";
      }
    }
  }
  for (const std::string& name : OrderMayDiffer()) {
    EXPECT_NE(std::find(views.begin(), views.end(), name), views.end()) << name;
  }
}

// The stylesheets' rules the replay above assumes.
TEST(SettingsLayoutParityTest, TheWideStylesheetHidesPhoneOnlyPiecesAndHeadingsAsAssumed) {
  const std::string wide = ReadAsset("themes/wide.rcss");
  EXPECT_NE(wide.find(".shell-body--wide .settings-phone-only {\n  display: none;"), std::string::npos);
  EXPECT_NE(wide.find(".shell-body--wide .settings-wide-too.settings-phone-only {\n  display: block;"), std::string::npos);
  EXPECT_NE(wide.find(".shell-body--wide .settings-section--grouped .group-head {\n  display: none;"), std::string::npos);
  EXPECT_NE(wide.find(".shell-body--wide .settings-detail--profile .settings-desktop-only"), std::string::npos);
  const std::string components = ReadAsset("themes/components.rcss");
  EXPECT_NE(components.find(".shell-layer-compact .settings-section--grouped .group-head {\n  display: none;"),
            std::string::npos);
  EXPECT_NE(components.find(".shell-layer-compact .settings-section--grouped .settings-desktop-only {\n  display: none;"),
            std::string::npos);
}

// The desktop alignment must not touch the phone: its sequence of rows is the one recorded from origin/main.
TEST(SettingsLayoutParityTest, ThePhonesRowsAreTheRecordedOnes) {
  std::map<std::string, std::vector<std::string>> recorded;
  std::istringstream in(ReadFile(std::filesystem::path(PP_SOURCE_DIR) / "src/gui/tests/data/settings_phone_rows.txt"));
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') {
      continue;
    }
    const size_t tab = line.find('\t');
    ASSERT_NE(tab, std::string::npos) << line;
    recorded[line.substr(0, tab)].push_back(line.substr(tab + 1));
  }
  const std::vector<std::string> views = Views();
  for (const std::string& name : views) {
    EXPECT_EQ(Shown(ScanView(name), false, {}), recorded[name]) << name << ": the phone's rows changed";
    recorded.erase(name);
  }
  for (const auto& left : recorded) {
    EXPECT_TRUE(left.second.empty()) << left.first << " is recorded but has no view";
  }
}

// The rows the owner named as high risk (PIN, recovery phrase, linked devices, service, resets) keep their handler on
// both layouts, exactly as many times as before the alignment. {phone, wide}.
TEST(SettingsLayoutParityTest, HighRiskHandlersAreBoundOnBothLayouts) {
  const std::vector<std::pair<std::string, std::pair<int, int>>> pinned = {
      {"change_pin()", {2, 2}},
      {"remove_pin()", {1, 1}},
      {"show_recovery_phrase()", {1, 1}},
      {"hide_recovery_phrase()", {0, 1}}, // the phone's is on its own page (settings.rml)
      {"save_account_copy()", {1, 1}},
      {"open_security_page('pin')", {1, 0}},
      {"open_security_page('transfer')", {1, 0}},
      {"open_security_page('relays')", {1, 0}},
      {"open_security_page('backend_custom')", {2, 0}},
      {"link_scan_offer()", {1, 1}},
      {"link_paste_offer()", {2, 2}},
      {"copy_link_reply()", {1, 1}},
      {"send_link_reply()", {1, 1}},
      {"clear_link_reply()", {1, 1}},
      {"rename_own_device(device_index)", {2, 2}},
      {"make_main_device(device_index)", {0, 1}}, // the phone's is in the action sheet (SettingsOwnDevices)
      {"remove_own_device(device_index)", {0, 1}},
      {"open_own_device_actions(device_index)", {1, 0}},
      {"start_new_device_list()", {1, 1}},
      {"on_choose_backend()", {1, 1}},
      {"reset_chats()", {1, 1}},
      {"reset_profile()", {1, 1}},
      {"reset_section('appearance')", {1, 1}},
      {"reset_section('llm')", {1, 1}},
      {"reset_section('integrations')", {1, 1}},
      {"reset_tool_permissions()", {1, 1}},
      {"remove_my_relay(relay_index)", {1, 1}},
      {"make_relay_preferred(relay_index)", {1, 1}},
      {"toggle_biometric()", {1, 1}},
      {"on_choose_unlock_grace()", {1, 1}},
      {"register_profile()", {2, 2}},
  };
  std::map<std::string, std::pair<int, int>> actual;
  for (const std::string& name : Views()) {
    for (const Token& token : ScanView(name)) {
      for (const auto& handler : pinned) {
        if (token.text == "data-event-click=\"" + handler.first + "\"") {
          actual[handler.first].first += token.phone ? 1 : 0;
          actual[handler.first].second += token.wide ? 1 : 0;
        }
      }
    }
  }
  for (const auto& handler : pinned) {
    EXPECT_EQ(actual[handler.first], handler.second) << handler.first;
  }
}

} // namespace pbr
