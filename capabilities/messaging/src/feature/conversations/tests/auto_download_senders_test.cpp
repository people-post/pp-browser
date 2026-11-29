// A contact removed or blocked: its queued automatic downloads go (ConversationsHub compares the senders before and
// after each contacts change, then AttachmentFetchWorkflow::CancelQueuedFromSender). Opens no device.
#include "feature/conversations/ConversationsHub.h"

#include <algorithm>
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

} // namespace
} // namespace pbr
