// A received attachment's way out in the message menu (DEV/PLAN-received-file-save-as.md step 4): "Save as…" on a
// computer for every attachment but a voice message; nothing for a text message. ChatMenus::ForRequest needs a live
// facade, so the items are built by the function it calls (AppendAttachmentExitActions) and its call is read from the
// source.
#include "gui/chat/ChatMenus.h"

#include "foundation/i18n/LocalizationService.h"

#include <gtest/gtest.h>

#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace pbr {
namespace {

/** The ids of the items a message menu gets for an attachment of `kind` (none: a text message). */
std::vector<std::string> ExitItems(const AttachmentLayout layout, const bool can_share_file,
                                   const std::optional<AttachmentExitKind> kind, int* ran = nullptr) {
  std::vector<ContextMenuAction> actions;
  const auto count = [ran]() {
    if (ran) {
      ++*ran;
    }
  };
  AppendAttachmentExitActions(actions, DecideMenuEntries(layout, can_share_file, kind), count, count);
  std::vector<std::string> ids;
  for (const ContextMenuAction& action : actions) {
    ids.push_back(action.id);
    if (ran && action.run) {
      action.run();
    }
  }
  return ids;
}

class ChatAttachmentMenuTest : public ::testing::Test {
protected:
  void SetUp() override {
    ASSERT_TRUE(LocalizationService::Instance().LoadFromAssets(PP_BROWSER_ASSETS_DIR));
    LocalizationService::Instance().SetPreferredLanguage("zh-Hans");
  }
  void TearDown() override { LocalizationService::Instance().SetPreferredLanguage("en"); }
};

TEST_F(ChatAttachmentMenuTest, TheDesktopOffersSaveAsForEveryReceivedAttachment) {
  for (const AttachmentExitKind kind : {AttachmentExitKind::Picture, AttachmentExitKind::Video,
                                        AttachmentExitKind::AudioFile, AttachmentExitKind::File}) {
    int ran = 0;
    EXPECT_EQ(ExitItems(AttachmentLayout::Desktop, false, kind, &ran), std::vector<std::string>{"save_attachment_as"});
    EXPECT_EQ(ran, 1) << "the item runs the save";
  }
  std::vector<ContextMenuAction> actions;
  AppendAttachmentExitActions(actions, DecideMenuEntries(AttachmentLayout::Desktop, false, AttachmentExitKind::File),
                              {}, {});
  ASSERT_EQ(actions.size(), 1u);
  EXPECT_EQ(actions[0].label, "存储为…");
}

TEST_F(ChatAttachmentMenuTest, NoSaveAsForATextOrVoiceMessageOrOnAPhone) {
  EXPECT_TRUE(ExitItems(AttachmentLayout::Desktop, false, std::nullopt).empty()) << "a text message";
  EXPECT_TRUE(ExitItems(AttachmentLayout::Desktop, false, AttachmentExitKind::Voice).empty())
      << "an in-app voice message";
  EXPECT_TRUE(ExitItems(AttachmentLayout::Phone, false, AttachmentExitKind::File).empty());
}

// Phones (iOS, iPadOS, Android: PlatformCanShareFile): "Share…" for every received attachment, never "Save as…".
TEST_F(ChatAttachmentMenuTest, APhoneOffersShareForEveryReceivedAttachment) {
  for (const AttachmentExitKind kind : {AttachmentExitKind::Picture, AttachmentExitKind::Video,
                                        AttachmentExitKind::AudioFile, AttachmentExitKind::File}) {
    int ran = 0;
    EXPECT_EQ(ExitItems(AttachmentLayout::Phone, true, kind, &ran), std::vector<std::string>{"share_attachment"});
    EXPECT_EQ(ran, 1) << "the item runs the share";
  }
  EXPECT_TRUE(ExitItems(AttachmentLayout::Phone, true, std::nullopt).empty()) << "a text message";
  EXPECT_TRUE(ExitItems(AttachmentLayout::Phone, true, AttachmentExitKind::Voice).empty()) << "an in-app voice message";
  std::vector<ContextMenuAction> actions;
  AppendAttachmentExitActions(actions, DecideMenuEntries(AttachmentLayout::Phone, true, AttachmentExitKind::Picture),
                              {}, {});
  ASSERT_EQ(actions.size(), 1u);
  EXPECT_EQ(actions[0].label, "分享…");
}

std::string ReadSource(const std::string& file) {
  std::ifstream in(std::string(PP_SOURCE_DIR) + "/" + file, std::ios::binary);
  std::ostringstream out;
  out << in.rdbuf();
  return out.str();
}

// ForRequest puts the items after Copy / Edit and before Delete, from the attachment as its row was drawn.
TEST_F(ChatAttachmentMenuTest, TheMessageMenuAddsTheItemsBeforeDelete) {
  const std::string menus = ReadSource("src/gui/chat/ChatMenus.cpp");
  const size_t for_request = menus.find("std::vector<ContextMenuAction> ChatMenus::ForRequest(");
  ASSERT_NE(for_request, std::string::npos);
  const size_t edit = menus.find("InsertEditAction(actions,", for_request);
  const size_t drawn = menus.find("host_.DrawnAttachmentOf(message_id)", for_request);
  const size_t exit = menus.find("AppendAttachmentExitActions(", for_request);
  const size_t remove = menus.find("\"delete_message\"", for_request);
  ASSERT_NE(exit, std::string::npos) << "the message menu no longer offers the way out";
  EXPECT_LT(edit, exit);
  EXPECT_LT(drawn, exit);
  EXPECT_LT(exit, remove);
  EXPECT_NE(menus.find("DecideMenuEntries(CurrentAttachmentLayout(), PlatformCanShareFile()", for_request),
            std::string::npos);
  EXPECT_NE(menus.find("MenuKindOf(attachment)", for_request), std::string::npos) << "nothing before it is downloaded";
  EXPECT_NE(menus.find("host_.ShareAttachment(message_id, position)", for_request), std::string::npos);
}

// The side panel is the general assistant (the desktop counterpart of the phone's floating dot): its top-bar button is in
// every chat with people, a group included; the phone's group "More" menu stays without "Ask AI" (the dot is there).
TEST_F(ChatAttachmentMenuTest, TheTopBarAskAiIsInGroupsTooAndThePhonesGroupMenuStaysWithoutIt) {
  const bool group_is_ai = false;
  EXPECT_TRUE(TopBarOffersAskAi(true, true, true, group_is_ai)) << "a group chat on the wide layout";
  EXPECT_TRUE(TopBarOffersAskAi(true, true, true, false)) << "a chat with one person";
  EXPECT_FALSE(TopBarOffersAskAi(true, true, true, true)) << "an AI chat is the AI already";
  EXPECT_FALSE(TopBarOffersAskAi(false, true, true, false)) << "no side slot (phone)";
  EXPECT_FALSE(TopBarOffersAskAi(true, true, false, false)) << "no chat open";
  EXPECT_FALSE(ThreadMenuOffersAskAi(true, false, /*thread_is_group=*/true)) << "the phone's group More menu";
}

// Backlog #158: a group's "⋯" menu has no "Ask AI" (it only popped the small window); a chat with one person keeps it;
// the message menu's own "Ask AI" item is not gated by this rule.
TEST_F(ChatAttachmentMenuTest, TheThreadMenuHasNoAskAiInAGroup) {
  EXPECT_TRUE(ThreadMenuOffersAskAi(true, false, false)) << "a chat with one person";
  EXPECT_FALSE(ThreadMenuOffersAskAi(true, false, true)) << "a group";
  EXPECT_FALSE(ThreadMenuOffersAskAi(true, true, false)) << "an AI chat is the AI already";
  EXPECT_FALSE(ThreadMenuOffersAskAi(false, false, false)) << "no panel (desktop)";
  const std::string menus = ReadSource("src/gui/chat/ChatMenus.cpp");
  const size_t thread_menu = menus.find("void ChatMenus::OpenThreadActions(");
  ASSERT_NE(thread_menu, std::string::npos);
  const size_t gate = menus.find(
      "ThreadMenuOffersAskAi(host_.AskAiPanelAvailable(), chat_.thread_is_ai, "
      "chat_.thread_is_group)",
      thread_menu);
  const size_t item = menus.find("\"ask_ai\",", thread_menu);
  ASSERT_NE(gate, std::string::npos);
  EXPECT_LT(gate, item) << "the item is behind the rule";
  // The message menu's items ("ask_ai_message", "ask_ai_item") do not use it.
  const size_t for_request = menus.find("std::vector<ContextMenuAction> ChatMenus::ForRequest(");
  ASSERT_NE(for_request, std::string::npos);
  ASSERT_LT(for_request, thread_menu);
  EXPECT_EQ(menus.substr(for_request, thread_menu - for_request).find("ThreadMenuOffersAskAi"), std::string::npos)
      << "ForRequest does not call it";
}

} // namespace
} // namespace pbr
