// The conversation's store in memory (CR024): a direct thread and its account-level session are one row, as in the
// app's SQLite store, whichever comes first; what a session's rows mean is delivery's (lib/delivery/tests).
#include "lib/conversation/testing/InMemoryConversationStore.h"

#include <gtest/gtest.h>

namespace pbr {
namespace {

PeerSessionKey AccountKey(CryptoChannel channel = CryptoChannel::E2e) {
  PeerSessionKey key;
  key.peer_identity_kind = "account";
  key.peer_identity_value = "bob";
  key.channel = channel;
  return key;
}

PeerSessionKey DeviceKey() {
  PeerSessionKey key = AccountKey(CryptoChannel::E2ePublic);
  key.peer_device = "QmBobPhone";
  return key;
}

PeerSessionRecord Session(const PeerSessionKey& key, uint32_t epoch, const std::string& master) {
  PeerSessionRecord record;
  record.key = key;
  record.session_epoch = epoch;
  record.master_psk_b64 = master;
  return record;
}

TEST(ConversationStoreSessionsTest, ADirectThreadAndItsAccountSessionShareTheEpoch) {
  InMemoryConversationStore store;
  // The session first (a key arrives before the chat is opened), then the thread joins its row.
  ASSERT_TRUE(store.Save(Session(AccountKey(), 4, "k")));
  DirectChatTarget target;
  target.peer_identity_kind = "account";
  target.peer_identity_value = "bob";
  target.channel = ThreadChannel::E2e;
  auto thread = store.FindOrCreateDirectThread(target, "contact:bob", "Bob");
  ASSERT_TRUE(thread);
  EXPECT_EQ(store.GetChatTargetSessionEpoch(thread->id).value(), 4u);

  // And the other way: the thread's epoch moves, the session sees it.
  ASSERT_TRUE(store.BumpLocalChatTargetEpoch(thread->id));
  EXPECT_EQ(store.Load(AccountKey()).value()->session_epoch, 5u);
  EXPECT_EQ(store.Load(AccountKey()).value()->master_psk_b64, std::optional<std::string>("k"));
}

TEST(ConversationStoreSessionsTest, ListHasTheSessionsWithKeysOnly) {
  InMemoryConversationStore store;
  DirectChatTarget target;
  target.peer_identity_kind = "account";
  target.peer_identity_value = "carol";
  ASSERT_TRUE(store.FindOrCreateDirectThread(target, "contact:carol", "Carol"));
  ASSERT_TRUE(store.Save(Session(AccountKey(), 1, "k")));
  ASSERT_TRUE(store.Save(Session(DeviceKey(), 1, "d")));
  EXPECT_EQ(store.List().value().size(), 2u) << "Carol's thread has no session key";
}

} // namespace
} // namespace pbr
