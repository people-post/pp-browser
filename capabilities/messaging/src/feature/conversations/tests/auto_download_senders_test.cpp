// A contact removed or blocked: its queued automatic downloads go (ConversationsHub compares the senders before and
// after each contacts change, then AttachmentFetchWorkflow::CancelQueuedFromSender). Opens no device.
#include "feature/conversations/ConversationsHub.h"

#include "common/Utilities.h"
#include "common/thread/ThreadRecordTypes.h"
#include "domain/attachments/AttachmentFetchWorkflow.h"
#include "foundation/crypto/AttachmentContentHash.h"
#include "foundation/crypto/CryptoConstants.h"
#include "lib/content/testing/InMemoryObjectIndex.h"
#include "lib/delivery/ChatPayloadCodec.h"
#include "lib/conversation/testing/InMemoryConversationStore.h"
#include "lib/people/ContactTypes.h"

#include <algorithm>
#include <filesystem>
#include <gtest/gtest.h>

namespace pbr {
namespace {

Contact Person(const std::string& id, const std::string& account, const TrustLevel trust = TrustLevel::Unknown) {
  Contact contact;
  contact.id = id;
  contact.ids.push_back(mesh::ContactId{.kind = mesh::ContactIdKind::Account, .value = account, .primary = true});
  contact.trust = trust;
  return contact;
}

std::vector<std::string> Sorted(std::vector<std::string> values) {
  std::sort(values.begin(), values.end());
  return values;
}

TEST(AutoDownloadSendersTest, EveryContactNotBlockedByIdAndAccount) {
  const auto senders = AutoDownloadSenders(
      {Person("c1", "acct1"), Person("c2", "acct2", TrustLevel::Friendly), Person("c3", "acct3", TrustLevel::Blocked)});
  EXPECT_TRUE(senders.contains("c1"));
  EXPECT_TRUE(senders.contains("acct1"));
  EXPECT_TRUE(senders.contains("acct2"));
  EXPECT_FALSE(senders.contains("c3"));
  EXPECT_FALSE(senders.contains("acct3"));
}

TEST(AutoDownloadSendersTest, ARemovedOrBlockedContactIsGoneAndNoOneElse) {
  const auto before = AutoDownloadSenders({Person("c1", "acct1"), Person("c2", "acct2"), Person("c3", "acct3")});
  const auto after = AutoDownloadSenders({Person("c2", "acct2", TrustLevel::Blocked), Person("c3", "acct3"),
                                          Person("c4", "acct4")}); // c1 removed, c2 blocked, c4 added
  EXPECT_EQ(Sorted(SendersNoLongerAutoDownloaded(before, after)),
            (std::vector<std::string>{"acct1", "acct2", "c1", "c2"}));
}

TEST(AutoDownloadSendersTest, NothingChangedOrSomeoneAddedOrUnblockedDropsNothing) {
  const auto before = AutoDownloadSenders({Person("c1", "acct1"), Person("c2", "acct2", TrustLevel::Blocked)});
  EXPECT_TRUE(SendersNoLongerAutoDownloaded(before, before).empty());
  const auto after = AutoDownloadSenders({Person("c1", "acct1"), Person("c2", "acct2"), Person("c3", "acct3")});
  EXPECT_TRUE(SendersNoLongerAutoDownloaded(before, after).empty());
}

/**
 * From the stores to the queue: a contact in the real contacts store, their file's message stored as the receive path
 * stores it (sender = the sender's account id, RelayReceivePipeline's `persisted`), queued by the chat's look while their
 * minute is spent; then the contact removed or blocked the way the app does it. What the hub does on a contacts change
 * (AutoDownloadSenderWatch, called from its SetOnChanged hook on the UI thread) drops that waiting download only.
 * No runtime: nothing is downloaded, the queue is only looked at.
 */
class GoneContactDownloadsTest : public ::testing::Test {
protected:
  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() / ("pp_gone_contact_dl_" + util::GenerateUuid());
    std::filesystem::create_directories(dir_);
    contacts_ = std::make_unique<ContactsStore>(dir_.string());
    workflow_.SetProfileDataDir(dir_.string());
    workflow_.SetContent(MakeInMemoryIndexedCasStore(dir_.string(), "test"));
    ASSERT_TRUE(workflow_.SetDek(ByteVector(kDataEncryptionKeySize, 0x41)));
    workflow_.SetDiskUsageProvider([] { return uint64_t{0}; });
    AttachmentLimits limits = workflow_.Limits();
    limits.auto_download_max_count_per_minute = 0; // every sender's minute is spent: their files wait queued
    workflow_.SetLimits(limits);
    ASSERT_TRUE(AddContact("c-alice", "acct-alice"));
    ASSERT_TRUE(AddContact("c-bob", "acct-bob"));
    StoreReceivedFile("m-alice", "acct-alice", 1);
    StoreReceivedFile("m-bob", "acct-bob", 2);
    watch_.Reset(*contacts_);
    contacts_->SetOnChanged([this] { watch_.OnContactsChanged(*contacts_, &workflow_); });
    workflow_.EnsureThreadQueued("t1", store_); // the chat's look
    ASSERT_EQ(workflow_.AwaitingBudgetForTest("acct-alice"), 1u);
    ASSERT_EQ(workflow_.AwaitingBudgetForTest("acct-bob"), 1u);
  }
  void TearDown() override {
    contacts_->SetOnChanged(nullptr);
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }

  bool AddContact(const std::string& id, const std::string& account) {
    Contact contact;
    contact.id = id;
    contact.local.display_name = id;
    contact.remote.ids.push_back(
        mesh::ContactId{.kind = mesh::ContactIdKind::Account, .value = account, .primary = true});
    SyncContactMirrors(contact);
    return static_cast<bool>(contacts_->Upsert(contact));
  }
  /** What ConversationsFacade::SetContactTrust does. */
  void Block(const std::string& id) {
    auto found = contacts_->Get(id);
    ASSERT_TRUE(found && *found);
    Contact updated = **found;
    updated.local.trust = TrustLevel::Blocked;
    SyncContactMirrors(updated);
    ASSERT_TRUE(contacts_->Upsert(updated));
  }
  void StoreReceivedFile(const std::string& id, const std::string& sender_account, const uint8_t seed) {
    ContentRef fields;
    fields.url = "https://cdn.example/blob/" + id;
    fields.mime = "application/pdf";
    fields.filename = id + ".pdf";
    fields.byte_length = 5'000;
    fields.content_hash.assign(kAttachmentContentHashSize, seed);
    fields.content_key.assign(kSessionKeySize, 1);
    fields.blob_nonce.assign(kAeadNonceSize, 2);
    fields_[id] = fields;
    ThreadMessage message;
    message.id = id;
    message.thread_id = "t1";
    message.sender_contact_id = sender_account; // envelope.sender_contact_id: the sender's account id
    message.timestamp = 1'000;
    message.delivery = MessageDelivery::Relayed;
    message.relay_visible = true;
    message.content_type = ChatContentType::Attachment;
    message.payload_json = ChatPayloadCodec::AttachmentFieldsToJson(fields);
    ASSERT_TRUE(store_.AppendMessage(message));
  }
  AttachmentFetchWorkflow::DownloadState StateOf(const std::string& id) {
    return workflow_.StateFor("t1", fields_[id]);
  }

  std::filesystem::path dir_;
  std::map<std::string, ContentRef> fields_;
  InMemoryConversationStore store_;
  std::unique_ptr<ContactsStore> contacts_;
  AttachmentFetchWorkflow workflow_;
  AutoDownloadSenderWatch watch_;
};

TEST_F(GoneContactDownloadsTest, ARemovedContactsWaitingDownloadIsDroppedAndNoOneElses) {
  ASSERT_TRUE(contacts_->Remove("c-alice"));
  EXPECT_EQ(workflow_.AwaitingBudgetForTest("acct-alice"), 0u);
  EXPECT_EQ(StateOf("m-alice"), AttachmentFetchWorkflow::DownloadState::Pending) << "a Download row";
  EXPECT_EQ(workflow_.AwaitingBudgetForTest("acct-bob"), 1u);
  workflow_.EnsureThreadQueued("t1", store_);
  EXPECT_EQ(workflow_.AwaitingBudgetForTest("acct-alice"), 0u) << "the chat's look does not queue it again";
}

TEST_F(GoneContactDownloadsTest, ABlockedContactsWaitingDownloadIsDroppedAndNoOneElses) {
  Block("c-alice");
  EXPECT_EQ(workflow_.AwaitingBudgetForTest("acct-alice"), 0u);
  EXPECT_EQ(StateOf("m-alice"), AttachmentFetchWorkflow::DownloadState::Pending);
  EXPECT_EQ(workflow_.AwaitingBudgetForTest("acct-bob"), 1u);
}

TEST_F(GoneContactDownloadsTest, AnotherChangeDropsNothing) {
  ASSERT_TRUE(AddContact("c-carol", "acct-carol"));
  EXPECT_EQ(workflow_.AwaitingBudgetForTest("acct-alice"), 1u);
  EXPECT_EQ(workflow_.AwaitingBudgetForTest("acct-bob"), 1u);
}

// A contacts list that cannot be read when the run starts: no senders known (never an earlier run's), so the first
// change drops nothing, and the one after that compares with what it saw.
TEST_F(GoneContactDownloadsTest, AnUnreadableListAtTheStartLeavesNoOldSendersBehind) {
  watch_.Reset(*contacts_); // known: alice and bob
  std::filesystem::path unreadable = dir_ / "unreadable";
  std::filesystem::create_directories(unreadable);
  ContactsStore broken(unreadable.string());
  {
    std::error_code ec;
    std::filesystem::create_directories(unreadable / "contacts.json", ec); // a directory where the file goes
  }
  if (broken.List()) {
    GTEST_SKIP() << "could not make an unreadable contacts list here";
  }
  watch_.Reset(broken);                      // the earlier set is gone
  ASSERT_TRUE(contacts_->Remove("c-alice")); // the first change after it: nothing known to compare with
  EXPECT_EQ(workflow_.AwaitingBudgetForTest("acct-alice"), 1u);
  ASSERT_TRUE(contacts_->Remove("c-bob")); // compared with the first change's look
  EXPECT_EQ(workflow_.AwaitingBudgetForTest("acct-bob"), 0u);
}

} // namespace
} // namespace pbr
