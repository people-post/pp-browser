// A live session's thread resolved over the app's SQLite thread store (the conversation's ResolveSessionThread): a
// group's session lands where the group's messages are filed — the group's target (`group_targets`), as the receive
// pipeline's membership step finds it — not in whichever thread with its group id the thread list shows first.
#include "lib/conversation/LiveSessionConversation.h"
#include "lib/storage/SqliteThreadStore.h"

#include "UnlockedThreadStore.h"
#include "common/Utilities.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace pbr {
namespace {

/** People's contacts with nobody in them: a group's session reads none. */
class NoContacts : public IContactBook {
public:
  Roe<std::vector<Contact>> List() const override { return std::vector<Contact>{}; }
  Roe<std::optional<Contact>> FindByIdentity(const std::string& /*identity_value*/,
                                             std::optional<mesh::ContactIdKind> /*kind*/) const override {
    return std::optional<Contact>();
  }
  Roe<Contact> Upsert(const Contact& contact) override { return contact; }
};

class LiveSessionThreadSqliteTest : public ::testing::Test {
protected:
  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() / ("pp_live_session_thread_" + util::GenerateUuid());
    std::filesystem::create_directories(dir_);
    store_ = test::MakeUnlockedThreadStore(dir_.string());
  }
  void TearDown() override {
    store_.reset();
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }

  std::filesystem::path dir_;
  std::unique_ptr<SqliteThreadStore> store_;
  NoContacts contacts_;
};

// Two threads carry the group's id; its target names the older one, which the thread list shows second. The session
// lands in the group's target, as its messages do.
TEST_F(LiveSessionThreadSqliteTest, AGroupsSessionLandsInTheGroupsTarget) {
  auto target = store_->FindOrCreateGroupThread("group:1", "Group", {});
  ASSERT_TRUE(target) << target.error().message;
  Thread other;
  other.id = "thread-group-1-other";
  other.kind = ThreadKind::Group;
  other.title = "Group";
  other.group_id = "group:1";
  other.updated_at = target->updated_at + 60'000; // newer: listed first
  ASSERT_TRUE(store_->UpsertThread(other));
  auto listed = store_->ListThreads();
  ASSERT_TRUE(listed && !listed->empty());
  ASSERT_EQ(listed->front().id, other.id) << "the list shows the other thread first";
  auto filed = store_->FindGroupThread("group:1");
  ASSERT_TRUE(filed && *filed);
  ASSERT_EQ((*filed)->id, target->id) << "the group's messages are filed in its target";

  auto resolved = ResolveSessionThread(*store_, contacts_, "account:bob", std::string("group:1"));
  ASSERT_TRUE(resolved) << resolved.error().message;
  ASSERT_TRUE(*resolved);
  EXPECT_EQ(**resolved, target->id);
}

} // namespace
} // namespace pbr
