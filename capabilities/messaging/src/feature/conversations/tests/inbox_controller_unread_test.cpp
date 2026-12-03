#include "lib/conversation/GroupMembershipCodec.h"
#include "lib/messaging/testing/InMemoryMessagingStores.h"
#include "lib/conversation/testing/InMemoryConversationStore.h"
#include "core/net/testing/MockOrgBackendClients.h"
#include "core/people/ContactsStore.h"
#include "core/people/ContactTypes.h"
#include "core/people/DirectoryShadowCache.h"
#include "feature/conversations/InboxController.h"
#include "lib/messaging/EditMessage.h"
#include "lib/conversation/GroupMembershipCodec.h"
#include "common/Utilities.h"
#include "core/people/ProfileIconCache.h"
#include "feature/conversations/PeerDisplaySources.h"

#include <filesystem>
#include <gtest/gtest.h>
#include <memory>
#include <set>
#include <stdexcept>
#include <thread>

namespace pbr {
namespace {

ByteVector TestDek() {
  ByteVector dek(32);
  for (size_t i = 0; i < dek.size(); ++i) {
    dek[i] = static_cast<uint8_t>(0xa0 + i);
  }
  return dek;
}

struct InboxTestEnv {
  explicit InboxTestEnv(const std::string& suffix) {
    data_dir = std::filesystem::temp_directory_path() / ("pp_browser_inbox_" + suffix);
    std::filesystem::remove_all(data_dir);
    store = std::make_unique<InMemoryConversationStore>();
    store->SetHiddenInDirectThread(&GroupMembershipCodec::IsHiddenInDirectThread); // as the app's storage does
    if (!store->SetDek(TestDek())) {
      throw std::runtime_error("Failed to set test DEK");
    }
    contacts = std::make_unique<ContactsStore>(data_dir.string());
    shadows = std::make_unique<DirectoryShadowCache>(directory);
    labels = std::make_unique<PeerDisplayResolver>(*contacts, PeerDisplaySourcesFrom(*shadows));
    inbox = std::make_unique<InboxController>(*store, *contacts, *labels, shadows.get());
  }

  std::filesystem::path data_dir;
  MockDirectoryClient directory;
  std::unique_ptr<InMemoryConversationStore> store;
  std::unique_ptr<ContactsStore> contacts;
  std::unique_ptr<DirectoryShadowCache> shadows;
  std::unique_ptr<PeerDisplayResolver> labels;
  std::unique_ptr<InboxController> inbox;
};

TEST(InboxControllerUnreadTest, IncrementSumAndMarkRead) {
  InboxTestEnv env("unread_test");
  ASSERT_TRUE(env.inbox->ListThreads());

  Thread direct;
  direct.id = "thread-direct-1";
  direct.kind = ThreadKind::Direct;
  direct.title = "Peer";
  direct.participant_contact_ids = {"contact-1"};
  direct.updated_at = 1;
  ASSERT_TRUE(env.store->UpsertThread(direct));

  env.inbox->IncrementUnread(direct.id);
  env.inbox->IncrementUnread(direct.id);

  auto loaded = env.store->GetThread(direct.id);
  ASSERT_TRUE(loaded);
  ASSERT_TRUE(*loaded);
  EXPECT_EQ((*loaded)->unread_count, 2);
  EXPECT_EQ(env.inbox->SumUnread(), 2);
  EXPECT_EQ(env.inbox->SumUnreadForContact("contact-1"), 2);
  EXPECT_EQ(env.inbox->SumUnreadForContact("missing"), 0);

  ASSERT_TRUE(env.inbox->OpenThread(direct.id));
  loaded = env.store->GetThread(direct.id);
  ASSERT_TRUE(loaded);
  ASSERT_TRUE(*loaded);
  EXPECT_EQ((*loaded)->unread_count, 0);
  EXPECT_EQ(env.inbox->SumUnread(), 0);
}

TEST(InboxControllerUnreadTest, ActiveThreadSkipsInboundUnread) {
  InboxTestEnv env("unread_active_test");
  ASSERT_TRUE(env.inbox->ListThreads());

  Thread direct;
  direct.id = "thread-direct-active";
  direct.kind = ThreadKind::Direct;
  direct.title = "Peer";
  direct.updated_at = 1;
  ASSERT_TRUE(env.store->UpsertThread(direct));

  ASSERT_TRUE(env.inbox->OpenThread(direct.id));
  env.inbox->OnInboundMessagePersisted(direct.id, "hello", true);

  auto loaded = env.store->GetThread(direct.id);
  ASSERT_TRUE(loaded);
  ASSERT_TRUE(*loaded);
  EXPECT_EQ((*loaded)->unread_count, 0);
  EXPECT_EQ(loaded->value().preview, "hello");
}

TEST(InboxControllerUnreadTest, InboundUnreadFollowsOpenThreadAndAttention) {
  // The four combinations (open x looking): only "open and looking" is not unread.
  struct Case {
    bool open;
    bool attentive;
    int expected_unread;
  };
  const Case cases[] = {{true, true, 0}, {true, false, 1}, {false, true, 1}, {false, false, 1}};
  int index = 0;
  for (const Case& c : cases) {
    InboxTestEnv env("unread_attention_matrix_" + std::to_string(index++));
    ASSERT_TRUE(env.inbox->ListThreads());

    Thread direct;
    direct.id = "thread-direct-attention";
    direct.kind = ThreadKind::Direct;
    direct.title = "Peer";
    direct.updated_at = 1;
    ASSERT_TRUE(env.store->UpsertThread(direct));
    if (c.open) {
      ASSERT_TRUE(env.inbox->OpenThread(direct.id));
    }

    env.inbox->OnInboundMessagePersisted(direct.id, "hi", c.attentive);

    auto loaded = env.store->GetThread(direct.id);
    ASSERT_TRUE(loaded);
    ASSERT_TRUE(*loaded);
    EXPECT_EQ((*loaded)->unread_count, c.expected_unread) << "open=" << c.open << " attentive=" << c.attentive;
    EXPECT_EQ(env.inbox->SumUnread(), c.expected_unread);
  }
}

TEST(InboxControllerUnreadTest, CountsAsUnreadIsFalseOnlyForTheOpenChatWhileLooking) {
  EXPECT_FALSE(CountsAsUnread("a", "a", true));
  EXPECT_TRUE(CountsAsUnread("a", "a", false)); // the same rule marks "you were mentioned"
  EXPECT_TRUE(CountsAsUnread("a", "b", true));
  EXPECT_TRUE(CountsAsUnread("a", "b", false));
  EXPECT_TRUE(CountsAsUnread("a", "", true)); // no chat open
}

TEST(InboxControllerUnreadTest, InboundAndMarkReadFromTwoThreadsLoseNoUpdate) {
  // The ingest thread adds unread while another thread rewrites the same row (a preview update): without the row
  // lock a read-modify-write overlapping the increment drops it.
  InboxTestEnv env("unread_row_race");
  ASSERT_TRUE(env.inbox->ListThreads());
  Thread direct;
  direct.id = "thread-race";
  direct.kind = ThreadKind::Direct;
  direct.title = "Peer";
  direct.updated_at = 1;
  ASSERT_TRUE(env.store->UpsertThread(direct));

  constexpr int kInbound = 400;
  std::thread ingest([&]() {
    for (int i = 0; i < kInbound; ++i) {
      env.inbox->OnInboundMessagePersisted(direct.id, std::nullopt, false);
    }
  });
  std::thread ui([&]() {
    for (int i = 0; i < kInbound; ++i) {
      (void)env.inbox->UpdatePreview(direct.id, "p" + std::to_string(i));
    }
  });
  ingest.join();
  ui.join();

  auto loaded = env.store->GetThread(direct.id);
  ASSERT_TRUE(loaded);
  ASSERT_TRUE(*loaded);
  EXPECT_EQ((*loaded)->unread_count, kInbound);
}

TEST(InboxControllerUnreadTest, AnAnswerToTheActiveThreadCountsWhenItsPageIsNotShown) {
  // Compact layout: back on the list, the thread is still "active" but its page is closed; an AI answer that
  // lands there must show as unread (even_if_active). Without the flag the active thread is skipped as before.
  InboxTestEnv env("unread_even_if_active_test");
  ASSERT_TRUE(env.inbox->ListThreads());
  Thread ai;
  ai.id = "thread-ai-active";
  ai.kind = ThreadKind::Ai;
  ai.title = "AI";
  ai.updated_at = 1;
  ASSERT_TRUE(env.store->UpsertThread(ai));
  ASSERT_TRUE(env.inbox->OpenThread(ai.id));

  env.inbox->IncrementUnread(ai.id);
  EXPECT_EQ((*env.store->GetThread(ai.id))->unread_count, 0);
  env.inbox->IncrementUnread(ai.id, 1, /*even_if_active=*/true);
  EXPECT_EQ((*env.store->GetThread(ai.id))->unread_count, 1);
  ASSERT_TRUE(env.inbox->OpenThread(ai.id)); // opening it again reads it
  EXPECT_EQ((*env.store->GetThread(ai.id))->unread_count, 0);
}

TEST(InboxControllerUnreadTest, AiThreadsDoNotCountTowardSumUnread) {
  // Kenneth 2026-11-05: an AI conversation never shows as unread (the assistant's answer to your own question is not
  // a waiting message), so it must not add to the unread total that drives the nav badge.
  InboxTestEnv env("unread_ai_excluded_test");
  ASSERT_TRUE(env.inbox->ListThreads());
  Thread direct;
  direct.id = "thread-direct-x";
  direct.kind = ThreadKind::Direct;
  direct.updated_at = 1;
  ASSERT_TRUE(env.store->UpsertThread(direct));
  env.inbox->IncrementUnread(direct.id);
  Thread ai;
  ai.id = "thread-ai-x";
  ai.kind = ThreadKind::Ai;
  ai.updated_at = 2;
  ASSERT_TRUE(env.store->UpsertThread(ai));
  env.inbox->IncrementUnread(ai.id, 3, /*even_if_active=*/true);
  EXPECT_EQ((*env.store->GetThread(ai.id))->unread_count, 3);
  EXPECT_EQ(env.inbox->SumUnread(), 1) << "only the human chat counts; the AI thread's unread is excluded";
}

TEST(InboxControllerUnreadTest, InactiveThreadIncrementsOnInbound) {
  InboxTestEnv env("unread_inbound_test");
  ASSERT_TRUE(env.inbox->ListThreads());

  Thread direct;
  direct.id = "thread-direct-inbound";
  direct.kind = ThreadKind::Direct;
  direct.title = "Peer";
  direct.updated_at = 1;
  ASSERT_TRUE(env.store->UpsertThread(direct));

  env.inbox->OnInboundMessagePersisted(direct.id, "ping", true);

  auto loaded = env.store->GetThread(direct.id);
  ASSERT_TRUE(loaded);
  ASSERT_TRUE(*loaded);
  EXPECT_EQ((*loaded)->unread_count, 1);
  EXPECT_EQ(loaded->value().preview, "ping");
}

TEST(InboxControllerUnreadTest, ClearingAChatsHistoryDropsItsMentionMarker) {
  InboxTestEnv env("clear_drops_mentions");
  ASSERT_TRUE(env.inbox->ListThreads());
  InMemoryThreadMentionsStore mentions;
  env.inbox->SetThreadMentions(&mentions);

  Thread group;
  group.id = "thread-group-1";
  group.kind = ThreadKind::Group;
  group.title = "Hike";
  group.updated_at = 1;
  ASSERT_TRUE(env.store->UpsertThread(group));
  Thread other = group;
  other.id = "thread-group-2";
  ASSERT_TRUE(env.store->UpsertThread(other));
  ASSERT_TRUE(mentions.Add(group.id, "m-1", 2000));
  ASSERT_TRUE(env.inbox->OpenThread(group.id)); // read: m-1 becomes the chat's read-mention row
  env.inbox->ClearActiveThread();
  ASSERT_TRUE(mentions.Add(group.id, "m-3", 3000));
  ASSERT_TRUE(mentions.Add(other.id, "m-2", 1000));
  ASSERT_EQ(*mentions.Threads(), (std::set<std::string>{group.id, other.id}));
  ASSERT_EQ(mentions.Latest().value()->message_id, "m-3");

  ASSERT_TRUE(env.inbox->ClearThreadHistory(group.id, /*forget_memory=*/false));
  EXPECT_EQ(*mentions.Threads(), (std::set<std::string>{other.id})) << "only the cleared chat loses its marker";
  EXPECT_FALSE(mentions.Oldest(group.id).value());
  // The cleared chat's read row (m-1, newer than m-2) went too: only the other chat's older mention is left.
  const auto latest = mentions.Latest().value();
  ASSERT_TRUE(latest);
  EXPECT_EQ(latest->thread_id, other.id);
  EXPECT_EQ(latest->message_id, "m-2");
}

TEST(InboxControllerUnreadTest, DeletingAChatDropsItsReadMention) {
  InboxTestEnv env("close_drops_read_mention");
  ASSERT_TRUE(env.inbox->ListThreads());
  InMemoryThreadMentionsStore mentions;
  env.inbox->SetThreadMentions(&mentions);
  Thread group;
  group.id = "thread-group-close";
  group.kind = ThreadKind::Group;
  group.title = "Hike";
  group.updated_at = 1;
  ASSERT_TRUE(env.store->UpsertThread(group));
  ASSERT_TRUE(mentions.Add(group.id, "m-1", 1000));
  ASSERT_TRUE(env.inbox->OpenThread(group.id)); // read: m-1 becomes the chat's read-mention row
  ASSERT_TRUE(mentions.Threads()->empty());
  ASSERT_TRUE(mentions.Latest().value());

  ASSERT_TRUE(env.inbox->CloseThread(group.id));
  EXPECT_FALSE(mentions.Latest().value()) << "a deleted chat leaves no recent mention";
}

TEST(InboxControllerUnreadTest, DeletingTheNewestReadMentionDropsItsRow) {
  InboxTestEnv env("delete_drops_read_mention");
  ASSERT_TRUE(env.inbox->ListThreads());
  InMemoryThreadMentionsStore mentions;
  env.inbox->SetThreadMentions(&mentions);
  Thread group;
  group.id = "thread-group-delete";
  group.kind = ThreadKind::Group;
  group.title = "Hike";
  group.updated_at = 1;
  ASSERT_TRUE(env.store->UpsertThread(group));
  ASSERT_TRUE(mentions.Add(group.id, "m-1", 1000));
  ASSERT_TRUE(mentions.Add(group.id, "m-2", 2000));
  ASSERT_TRUE(env.inbox->OpenThread(group.id)); // read: the newest, m-2, is kept as the read-mention row
  ASSERT_EQ(mentions.Latest().value()->message_id, "m-2");

  ThreadMessage deleted;
  deleted.id = "m-2";
  deleted.thread_id = group.id;
  deleted.content_type = ChatContentType::Text;
  env.inbox->AfterMessageDeleted(group.id, deleted);
  EXPECT_FALSE(mentions.Latest().value()) << "the deleted mention was the chat's only remembered one";
}

// A direct chat the group traffic made (store creation: not listed until it is the user's).
Thread EventChat(InboxTestEnv& env, const std::string& peer) {
  DirectChatTarget target;
  target.peer_identity_kind = "account";
  target.peer_identity_value = peer;
  target.channel = ThreadChannel::E2ePublic;
  auto direct = env.store->FindOrCreateDirectThread(target, "contact-" + peer, peer);
  EXPECT_TRUE(direct);
  return *direct;
}

ThreadMessage Event(const Thread& thread, const GroupMembershipControlType type, const int64_t at) {
  auto event = GroupMembershipCodec::BuildSystemMessage(thread.id, type, "Member removed", "{}", "account:bob");
  EXPECT_TRUE(event);
  event->timestamp = at;
  return *event;
}

ThreadMessage Said(const Thread& thread, const std::string& id, const std::string& text, const int64_t at) {
  ThreadMessage message;
  message.id = id;
  message.thread_id = thread.id;
  message.sender_contact_id = "account:bob";
  message.text = text;
  message.timestamp = at;
  return message;
}

TEST(InboxControllerUnreadTest, ADirectChatMadeOnlyByGroupEventsIsNotListedUntilItIsReadable) {
  InboxTestEnv env("control_only");
  ASSERT_TRUE(env.inbox->ListThreads());
  const Thread direct = EventChat(env, "account:bob");
  ASSERT_TRUE(
      env.store->AppendMessage(Event(direct, GroupMembershipControlType::MemberRemoved, direct.updated_at + 5000)));
  auto after = env.store->GetThread(direct.id);
  ASSERT_TRUE(after && *after);
  EXPECT_TRUE((*after)->preview.empty()) << "the event is not the preview";
  EXPECT_EQ((*after)->updated_at, direct.updated_at) << "and does not reorder the list";
  EXPECT_TRUE(env.inbox->ListThreads()->empty()) << "control-only: hidden";

  ASSERT_TRUE(env.store->AppendMessage(Said(direct, "hello-1", "hi there", direct.updated_at + 6000)));
  auto listed = env.inbox->ListThreads();
  ASSERT_TRUE(listed);
  ASSERT_EQ(listed->size(), 1u);
  EXPECT_EQ((*listed)[0].preview, "hi there");

  // A later event leaves the last readable message as the preview.
  ASSERT_TRUE(
      env.store->AppendMessage(Event(direct, GroupMembershipControlType::GroupRenamed, direct.updated_at + 7000)));
  EXPECT_EQ((*env.inbox->ListThreads())[0].preview, "hi there");
}

TEST(InboxControllerUnreadTest, ARealChatNeverVanishesNotEvenClearedAndRenamed) {
  InboxTestEnv env("never_vanishes");
  ASSERT_TRUE(env.inbox->ListThreads());
  const Thread direct = EventChat(env, "account:bob");
  ASSERT_TRUE(env.store->AppendMessage(Said(direct, "m-1", "hello", direct.updated_at + 1000)));
  ASSERT_EQ(env.inbox->ListThreads()->size(), 1u);
  ASSERT_TRUE(env.inbox->ClearThreadHistory(direct.id, /*forget_memory=*/false));
  ASSERT_TRUE(
      env.store->AppendMessage(Event(direct, GroupMembershipControlType::GroupRenamed, direct.updated_at + 9000)));
  EXPECT_EQ(env.inbox->ListThreads()->size(), 1u) << "cleared, then only an event in it: still the user's chat";
}

TEST(InboxControllerUnreadTest, AnOpenedOrPinnedEmptyChatStaysListed) {
  InboxTestEnv env("opened_pinned");
  ASSERT_TRUE(env.inbox->ListThreads());
  const Thread started = EventChat(env, "account:started");
  const Thread pinned = EventChat(env, "account:pinned");
  const Thread untouched = EventChat(env, "account:untouched");
  EXPECT_TRUE(env.inbox->ListThreads()->empty());
  ASSERT_TRUE(env.inbox->OpenThread(started.id)); // the user started a chat with a contact
  env.inbox->ClearActiveThread();
  env.inbox->KeepListed(pinned.id); // what pinning does
  ASSERT_TRUE(
      env.store->AppendMessage(Event(started, GroupMembershipControlType::MemberLeft, started.updated_at + 100)));
  std::set<std::string> ids;
  const auto listed = env.inbox->ListThreads();
  ASSERT_TRUE(listed);
  for (const Thread& thread : *listed) {
    ids.insert(thread.id);
  }
  EXPECT_EQ(ids, (std::set<std::string>{started.id, pinned.id}));
  EXPECT_EQ(ids.count(untouched.id), 0u);
}

TEST(InboxControllerUnreadTest, ALongRunOfEventsOnTopOfHistoryStillShowsTheHistory) {
  InboxTestEnv env("long_run");
  ASSERT_TRUE(env.inbox->ListThreads());
  const Thread direct = EventChat(env, "account:bob");
  for (int i = 0; i < 10; ++i) {
    ASSERT_TRUE(
        env.store->AppendMessage(Said(direct, "m-" + std::to_string(i), "real " + std::to_string(i), 1000 + i)));
  }
  for (int i = 0; i < 150; ++i) {
    ASSERT_TRUE(env.store->AppendMessage(Event(direct, GroupMembershipControlType::GroupRenamed, 2000 + i)));
  }
  const auto rows = env.inbox->BuildTranscript(direct.id, std::nullopt);
  EXPECT_EQ(rows.size(), 10u) << "more than a page of events on top: the page is not blank";
  // A window asked for by the caller is exactly that window.
  EXPECT_TRUE(env.inbox->BuildTranscript(direct.id, 130).empty());
}

TEST(InboxControllerTest, CreateClearCloseLeavesNoForcedAiHome) {
  InboxTestEnv env("ai_session_lifecycle");

  auto listed = env.inbox->ListThreads();
  ASSERT_TRUE(listed);
  EXPECT_TRUE(listed->empty());
  EXPECT_TRUE(env.inbox->ActiveThreadId().empty());

  auto created = env.inbox->CreateNewAiThread();
  ASSERT_TRUE(created);
  EXPECT_EQ(created->kind, ThreadKind::Ai);
  EXPECT_EQ(env.inbox->ActiveThreadId(), created->id);

  env.inbox->ClearActiveThread();
  EXPECT_TRUE(env.inbox->ActiveThreadId().empty());

  ASSERT_TRUE(env.inbox->CloseThread(created->id));
  listed = env.inbox->ListThreads();
  ASSERT_TRUE(listed);
  EXPECT_TRUE(listed->empty());
  EXPECT_TRUE(env.inbox->ActiveThreadId().empty());
}

// The ask-AI panel's first question makes its AI chat without opening it: the chat on screen stays the open one.
TEST(InboxControllerTest, AnAiChatCanBeMadeWithoutOpeningIt) {
  InboxTestEnv env("ai_thread_not_opened");
  auto open = env.inbox->CreateNewAiThread();
  ASSERT_TRUE(open);
  auto made = env.inbox->CreateAiThread();
  ASSERT_TRUE(made);
  EXPECT_EQ(made->kind, ThreadKind::Ai);
  EXPECT_NE(made->id, open->id);
  EXPECT_EQ(env.inbox->ActiveThreadId(), open->id) << "the open chat did not change";
  auto listed = env.inbox->ListThreads();
  ASSERT_TRUE(listed);
  EXPECT_EQ(listed->size(), 2u);
}

// G016: a dissolved group's chat is deleted like any chat (nobody is left to tell); the line shows in the group only.
TEST(InboxControllerTest, ADissolvedGroupChatReadsWithItsLineAndDeletes) {
  InboxTestEnv env("dissolved_group_chat");
  auto group = env.store->FindOrCreateGroupThread("group:hike", "Weekend hike", {});
  ASSERT_TRUE(group);
  ThreadMessage said;
  said.id = "m1";
  said.thread_id = group->id;
  said.sender_contact_id = "account:carol";
  said.content_type = ChatContentType::Text;
  said.text = "see you at eight";
  said.timestamp = 1;
  ASSERT_TRUE(env.store->AppendMessage(said));
  const std::string detail = GroupMembershipCodec::EncodeGroupDissolved("group:hike", "account:alice").value();
  auto line = GroupMembershipCodec::BuildSystemMessage(group->id, GroupMembershipControlType::GroupDissolved,
                                                       "Group dissolved", detail, "account:alice");
  ASSERT_TRUE(line);
  ASSERT_TRUE(env.store->AppendMessage(*line));

  // The same control message that reached the owner's direct chat is stored there too, and never shown.
  DirectChatTarget target;
  target.peer_identity_kind = "account";
  target.peer_identity_value = "account:alice";
  target.channel = ThreadChannel::E2ePublic;
  auto dm = env.store->FindOrCreateDirectThread(target, "", "Alice");
  ASSERT_TRUE(dm);
  auto wire = GroupMembershipCodec::BuildSystemMessage(dm->id, GroupMembershipControlType::GroupDissolved,
                                                       "The group owner dissolved this group", detail, "account:alice");
  ASSERT_TRUE(wire);
  ASSERT_TRUE(env.store->AppendMessage(*wire));

  const auto group_rows = env.inbox->BuildTranscript(group->id, std::nullopt, std::nullopt);
  ASSERT_EQ(group_rows.size(), 2u);
  EXPECT_EQ(group_rows.back().message.sender_contact_id, "account:alice");
  EXPECT_TRUE(env.inbox->BuildTranscript(dm->id, std::nullopt, std::nullopt).empty());

  ASSERT_TRUE(env.inbox->CloseThread(group->id));
  EXPECT_FALSE(env.store->FindGroupThread("group:hike")->has_value());
}

// A group row's sender can be an account id of someone who is not a contact (Kenneth 2026-11-04: no avatar column).
TEST(InboxControllerUnreadTest, SenderIconResolvesANonContactAccountThroughTheIdentityCache) {
  InboxTestEnv env("sender_icon_test");
  const std::string profile = env.data_dir.string();
  env.inbox->SetProfileDataDir(profile);
  ProfileIconCacheMeta meta;
  ASSERT_TRUE(SaveProfileIconCache(profile, {1, 2, 3}, "jpg", meta, SanitizeProfileIconCacheKey("account:stranger")));
  const std::string expected = ProfileIconLocalPath(profile, SanitizeProfileIconCacheKey("account:stranger"));
  ASSERT_FALSE(expected.empty());

  const TranscriptFacts facts = env.inbox->Facts();
  EXPECT_EQ(facts.sender_icon("account:stranger"), expected);
  EXPECT_TRUE(facts.sender_icon("account:nobody").empty());
}

// A contact card's photo and colour come only from a card that passes the check, which runs once per message.
TEST(InboxControllerUnreadTest, ACardIsCheckedOncePerMessageAndTheAnswerKept) {
  InboxTestEnv env("card_check_once");
  int checks = 0;
  env.inbox->SetCardCheckForTest([&checks](const ChatContactCardFields& card) -> Roe<std::string> {
    ++checks;
    if (card.display_name == "Forger") {
      return Error("contact card: bad signature");
    }
    return std::string("account:real");
  });
  const TranscriptFacts facts = env.inbox->Facts();
  ASSERT_TRUE(facts.card_account);
  ChatContactCardFields good;
  good.display_name = "Alice";
  ChatContactCardFields forged;
  forged.display_name = "Forger";
  EXPECT_EQ(facts.card_account("m-good", good), "account:real");
  EXPECT_EQ(facts.card_account("m-good", good), "account:real");
  EXPECT_EQ(facts.card_account("m-good", good), "account:real");
  EXPECT_EQ(checks, 1) << "repeated draws of one message check once";
  EXPECT_TRUE(facts.card_account("m-forged", forged).empty()) << "a card that fails names nobody";
  EXPECT_TRUE(facts.card_account("m-forged", forged).empty());
  EXPECT_EQ(checks, 2) << "a failure is kept too";
}

// ---- Editing a sent message (DEV/PLAN-message-edit.md): what follows on this device ----

namespace {

Thread EditChat(InboxTestEnv& env, const std::string& id, ThreadKind kind = ThreadKind::Direct) {
  Thread thread;
  thread.id = id;
  thread.kind = kind;
  thread.title = "Bob";
  thread.updated_at = 1;
  EXPECT_TRUE(env.store->UpsertThread(thread));
  return thread;
}

ThreadMessage EditText(const std::string& thread_id, const std::string& id, const std::string& text, int64_t at) {
  ThreadMessage message;
  message.id = id;
  message.thread_id = thread_id;
  message.sender_contact_id = "account:bob";
  message.text = text;
  message.timestamp = at;
  return message;
}

ThreadMessage EditOf(const ThreadMessage& target, const std::string& id, const std::string& text, int64_t at) {
  ThreadMessage edit;
  edit.id = id;
  edit.thread_id = target.thread_id;
  edit.sender_contact_id = target.sender_contact_id;
  edit.content_type = ChatContentType::Annotation;
  edit.target_message_id = target.id;
  edit.text = text;
  edit.payload_json = BuildEditPayloadJson(target.id, text);
  edit.timestamp = at;
  return edit;
}

} // namespace

TEST(InboxMessageEditTest, AnEditOfTheNewestMessageIsThePreviewAndTheChatDoesNotMove) {
  InboxTestEnv env("edit_preview");
  const Thread chat = EditChat(env, "thread-edit-1");
  ASSERT_TRUE(env.store->AppendMessage(EditText(chat.id, "m1", "older", 1000)));
  const ThreadMessage newest = *env.store->AppendMessage(EditText(chat.id, "m2", "see you at 8", 2000));
  const int64_t moved_at = env.store->GetThread(chat.id).value().value().updated_at;
  const ThreadMessage edit = *env.store->AppendMessage(EditOf(newest, "e1", "see you at 9", 2500));
  const ThreadMessage after = WithEdit(newest, edit);
  ASSERT_TRUE(env.store->UpdateMessage(after));

  env.inbox->AfterMessageEdited(chat.id, newest, after);
  const Thread loaded = env.store->GetThread(chat.id).value().value();
  EXPECT_EQ(loaded.preview, "see you at 9");
  EXPECT_EQ(loaded.updated_at, moved_at) << "an edit does not move the chat up the list";
  EXPECT_EQ(loaded.unread_count, 0);
}

// A news read's request and digest after the list (DEV/PLAN-news-inline-digest.md) are hidden and never the preview:
// the list is still the newest message shown, so editing it changes the preview.
TEST(InboxMessageEditTest, AnEditOfTheMessageBeforeANewsReadIsThePreview) {
  InboxTestEnv env("edit_preview_news");
  const Thread chat = EditChat(env, "thread-edit-news", ThreadKind::Ai);
  const ThreadMessage list = *env.store->AppendMessage(EditText(chat.id, "list", "1. the list", 1000));
  ThreadMessage request = EditText(chat.id, "r1", "https://n.example/a\n这篇讲了什么", 2000);
  request.generation = kNewsRequestGeneration;
  ThreadMessage digest = EditText(chat.id, "d1", "the digest", 3000);
  digest.generation = kNewsDigestTranslatedGeneration; // a translated digest is hidden like any other
  ASSERT_TRUE(env.store->AppendMessage(request));
  ASSERT_TRUE(env.store->AppendMessage(digest));
  ASSERT_EQ(env.store->GetThread(chat.id).value().value().preview, "1. the list") << "hidden rows set no preview";
  const ThreadMessage edit = *env.store->AppendMessage(EditOf(list, "e1", "1. the list, edited", 3500));
  const ThreadMessage after = WithEdit(list, edit);
  ASSERT_TRUE(env.store->UpdateMessage(after));

  env.inbox->AfterMessageEdited(chat.id, list, after);
  EXPECT_EQ(env.store->GetThread(chat.id).value().value().preview, "1. the list, edited");
}

// Deleting that list: its text must not stay in the chat list (the hidden rows behind it are not "newer").
TEST(InboxMessageEditTest, DeletingTheMessageBeforeANewsReadClearsThePreview) {
  InboxTestEnv env("delete_preview_news");
  const Thread chat = EditChat(env, "thread-delete-news", ThreadKind::Ai);
  ASSERT_TRUE(env.store->AppendMessage(EditText(chat.id, "list", "1. secret list", 1000)));
  for (const auto& [id, generation] :
       {std::pair{"r1", kNewsRequestGeneration}, std::pair{"f1", kNewsFailedGeneration},
        std::pair{"r2", kNewsRequestGeneration}, std::pair{"d2", kNewsDigestGeneration},
        std::pair{"r3", kNewsRequestGeneration}, std::pair{"t3", kNewsDigestTranslatedGeneration}}) {
    ThreadMessage hidden = EditText(chat.id, id, "hidden", 2000);
    hidden.generation = generation;
    ASSERT_TRUE(env.store->AppendMessage(hidden));
  }
  ASSERT_TRUE(env.inbox->DeleteMessageForMe(chat.id, "list"));
  EXPECT_EQ(env.store->GetThread(chat.id).value().value().preview.find("secret"), std::string::npos);
}

TEST(InboxMessageEditTest, AnEditOfAnOlderMessageLeavesThePreview) {
  InboxTestEnv env("edit_preview_older");
  const Thread chat = EditChat(env, "thread-edit-2");
  const ThreadMessage older = *env.store->AppendMessage(EditText(chat.id, "m1", "older", 1000));
  ASSERT_TRUE(env.store->AppendMessage(EditText(chat.id, "m2", "newest", 2000)));
  const ThreadMessage edit = *env.store->AppendMessage(EditOf(older, "e1", "older, edited", 1500));
  const ThreadMessage after = WithEdit(older, edit);
  ASSERT_TRUE(env.store->UpdateMessage(after));
  const std::string preview_before = env.store->GetThread(chat.id).value().value().preview;

  env.inbox->AfterMessageEdited(chat.id, older, after);
  EXPECT_EQ(env.store->GetThread(chat.id).value().value().preview, preview_before);
}

// The edited text is plain: "you were mentioned" for it goes.
TEST(InboxMessageEditTest, AnEditDropsTheMessagesMentionMarker) {
  InboxTestEnv env("edit_mention");
  InMemoryThreadMentionsStore mentions;
  env.inbox->SetThreadMentions(&mentions);
  const Thread group = EditChat(env, "thread-edit-group", ThreadKind::Group);
  const ThreadMessage said = *env.store->AppendMessage(EditText(group.id, "m1", "@Me look", 1000));
  ASSERT_TRUE(mentions.Add(group.id, "m1", 1000));
  ASSERT_EQ(*mentions.Threads(), (std::set<std::string>{group.id}));
  const ThreadMessage edit = *env.store->AppendMessage(EditOf(said, "e1", "@Me look again", 1500));

  env.inbox->AfterMessageEdited(group.id, said, WithEdit(said, edit));
  EXPECT_TRUE(mentions.Threads()->empty());
}

// A summary that folded the message in still has the old words: it is forgotten.
TEST(InboxMessageEditTest, AnEditOfASummarisedMessageForgetsTheSummary) {
  InboxTestEnv env("edit_memory");
  const Thread chat = EditChat(env, "thread-edit-memory");
  const ThreadMessage said = *env.store->AppendMessage(EditText(chat.id, "m1", "old words", 1000));
  ASSERT_TRUE(env.store->AppendMessage(EditText(chat.id, "m2", "later", 2000)));
  ConversationSummary summary;
  summary.text = "they said old words";
  summary.compacted_through_display_order = said.display_order;
  ASSERT_TRUE(env.store->SetThreadMemory(chat.id, summary));
  const ThreadMessage edit = *env.store->AppendMessage(EditOf(said, "e1", "new words", 1500));

  env.inbox->AfterMessageEdited(chat.id, said, WithEdit(said, edit));
  EXPECT_FALSE(env.store->GetThreadMemory(chat.id).value().has_value());
}

// Deleted for me: the message's edit rows lose their words too.
TEST(InboxMessageEditTest, DeletingAnEditedMessageForMeBlanksItsEditRows) {
  InboxTestEnv env("edit_delete_for_me");
  const Thread chat = EditChat(env, "thread-edit-delete");
  const ThreadMessage said = *env.store->AppendMessage(EditText(chat.id, "m1", "see you at 8", 1000));
  const ThreadMessage edit = *env.store->AppendMessage(EditOf(said, "e1", "see you at 9", 1500));
  ASSERT_TRUE(env.store->UpdateMessage(WithEdit(said, edit)));

  ASSERT_TRUE(env.inbox->DeleteMessageForMe(chat.id, "m1"));
  const std::vector<ThreadMessage> rows = env.store->GetMessages(chat.id).value();
  for (const ThreadMessage& row : rows) {
    EXPECT_EQ(row.text.find("see you"), std::string::npos) << row.id;
    EXPECT_EQ(row.payload_json.find("see you"), std::string::npos) << row.id;
  }
}

// Deleted here (for me, or for everyone — which deletes it here too): an edit of ours still queued is not sent, and
// an edit someone else made is only blanked (nothing of theirs is in our queue).
TEST(InboxMessageEditTest, DeletingOurEditedMessageCancelsItsUnsentEdit) {
  InboxTestEnv env("edit_delete_cancels");
  std::vector<std::string> cancelled;
  env.inbox->SetCancelPendingSend([&](const std::string& id) { cancelled.push_back(id); });
  const Thread chat = EditChat(env, "thread-edit-cancel");
  ThreadMessage ours = EditText(chat.id, "m1", "see you at 8", 1000);
  ours.sender_contact_id = kLocalSelfContactId;
  const ThreadMessage said = *env.store->AppendMessage(ours);
  ThreadMessage unsent = EditOf(said, "e1", "see you at 9", 1500);
  unsent.delivery = MessageDelivery::Pending;
  ASSERT_TRUE(env.store->AppendMessage(unsent));
  ASSERT_TRUE(env.store->UpdateMessage(WithEdit(said, unsent)));
  const ThreadMessage theirs = *env.store->AppendMessage(EditText(chat.id, "m2", "later", 2000));
  const ThreadMessage their_edit = *env.store->AppendMessage(EditOf(theirs, "e2", "later, edited", 2500));
  ASSERT_TRUE(env.store->UpdateMessage(WithEdit(theirs, their_edit)));

  ASSERT_TRUE(env.inbox->DeleteMessageForMe(chat.id, "m1"));
  EXPECT_EQ(cancelled, std::vector<std::string>{"e1"});
  ASSERT_TRUE(env.inbox->DeleteMessageForMe(chat.id, "m2"));
  EXPECT_EQ(cancelled, std::vector<std::string>{"e1"}) << "not ours: nothing to cancel";
  EXPECT_TRUE(EditTextOf(env.store->GetMessage(chat.id, "e1").value().value()).value().empty());
}

} // namespace
} // namespace pbr

namespace pbr {
namespace {

// A call from a contact's page looks the chat up without opening it: the active chat stays, the unread count stays;
// opening it (the Message button) still clears the count and makes it active.
TEST(InboxControllerUnreadTest, QuietDirectThreadLookupDoesNotActivateOrMarkRead) {
  InboxTestEnv env("unread_quiet_lookup_test");
  ASSERT_TRUE(env.inbox->ListThreads());

  Contact ann;
  ann.id = "contact-ann";
  ann.display_name = "Ann";
  ann.remote.ids = {{mesh::ContactIdKind::Account, "account:ann", true}};
  SyncContactMirrors(ann);
  ASSERT_TRUE(env.contacts->Upsert(ann));

  auto first = env.inbox->FindOrCreateDirectThreadQuietly("contact-ann", ThreadChannel::E2ePublic);
  ASSERT_TRUE(first);
  EXPECT_FALSE(env.inbox->GetActiveThread()) << "making the chat for a call does not open it";

  env.inbox->IncrementUnread(first->id);
  env.inbox->IncrementUnread(first->id);
  auto again = env.inbox->FindOrCreateDirectThreadQuietly("contact-ann", ThreadChannel::E2ePublic);
  ASSERT_TRUE(again);
  EXPECT_EQ(again->id, first->id) << "the same chat the Message button would open";
  EXPECT_FALSE(env.inbox->GetActiveThread());
  EXPECT_EQ(env.inbox->SumUnreadForContact("contact-ann"), 2) << "calling does not read their messages";

  auto opened = env.inbox->FindOrCreateDirectThread("contact-ann", ThreadChannel::E2ePublic);
  ASSERT_TRUE(opened);
  EXPECT_EQ(opened->id, first->id);
  ASSERT_TRUE(env.inbox->GetActiveThread());
  EXPECT_EQ(env.inbox->GetActiveThread()->id, first->id);
  EXPECT_EQ(env.inbox->SumUnreadForContact("contact-ann"), 0);
}

} // namespace
} // namespace pbr
