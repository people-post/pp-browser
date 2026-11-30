// The receive pipeline's timeline step on its own (ThreadTimelineIngest), over the store in memory: a copy stored
// moves its numbering's tail and another message at its seq is dropped, a refused message's seq is consumed, a newer
// app's seq is closed, a group copy's numbering starts from scratch, a copy the store failed to keep is taken when it
// comes again; and the tail's rule (AdvanceContiguous). The pipeline's paths through it run in messaging's tests
// (e2e_relay_crypto, group_invite_ingest, concurrent_receive and the rest).
#include "lib/conversation/ThreadTimelineIngest.h"
#include "lib/conversation/testing/InMemoryConversationStore.h"

#include <gtest/gtest.h>

#include <set>
#include <string>
#include "common/PbrCompat.h"

namespace pbr {
namespace {

constexpr char kPeer[] = "account:peer";

/** The store in memory, but the append of `fail_id` fails once (a write the disk refused). */
class FailingAppendStore : public InMemoryConversationStore {
public:
  std::string fail_id;

  Roe<ThreadMessage> AppendMessage(const ThreadMessage& message) override {
    if (!fail_id.empty() && message.id == fail_id) {
      fail_id.clear();
      return Error("append failed");
    }
    return InMemoryConversationStore::AppendMessage(message);
  }
};

class ThreadTimelineIngestTest : public ::testing::Test {
protected:
  void SetUp() override {
    DirectChatTarget target{
        .peer_identity_kind = "account", .peer_identity_value = kPeer, .channel = ThreadChannel::E2ePublic};
    auto thread = store_.FindOrCreateDirectThread(target, kPeer, "Peer");
    ASSERT_TRUE(thread);
    thread_id_ = thread->id;
  }

  TimelineCopy Copy(const uint64_t seq) const {
    return {.thread_id = thread_id_,
            .session_epoch = 1,
            .sender_seq = seq,
            .message_id = "m" + std::to_string(seq),
            .sender = kPeer,
            .seq_owner = kPeer,
            .numbering = ""};
  }

  static ThreadMessage Row(const TimelineCopy& copy) {
    ThreadMessage row;
    row.id = copy.message_id;
    row.thread_id = copy.thread_id;
    row.sender_contact_id = copy.seq_owner;
    row.content_type = ChatContentType::Text;
    row.text = "hello";
    row.sender_seq = copy.sender_seq;
    row.session_epoch = copy.session_epoch;
    row.timestamp = static_cast<int64_t>(copy.sender_seq);
    row.delivery = MessageDelivery::Relayed;
    row.relay_visible = true;
    return row;
  }

  IngestClassifierResult Classify(const TimelineCopy& copy, const bool strict = false) {
    auto start = timeline_.DirectSyncState(copy, false, false, std::nullopt);
    EXPECT_TRUE(start);
    return timeline_.Classify(copy, start ? start->sync_state : PeerSyncState{}, 1, strict, false);
  }

  /** A private chat's copy at `seq` classified and committed; whether it was stored. */
  bool TakePrivate(const uint64_t seq) {
    const TimelineCopy copy = Copy(seq);
    const IngestClassifierResult classified = Classify(copy, /*strict=*/true);
    EXPECT_TRUE(classified.persist_message) << "seq " << seq << ": " << classified.reason;
    return classified.persist_message && timeline_.Commit(copy, Row(copy), classified, std::nullopt);
  }

  PeerSyncState State() const { return store_.GetPeerSyncState(thread_id_, 1).value(); }

  FailingAppendStore store_;
  ThreadTimelineIngest timeline_{store_};
  std::string thread_id_;
};

TEST_F(ThreadTimelineIngestTest, AStoredCopyMovesTheTailAndAnotherMessageAtItsSeqIsDropped) {
  const TimelineCopy first = Copy(1);
  const IngestClassifierResult classified = Classify(first);
  ASSERT_TRUE(classified.persist_message);
  ASSERT_TRUE(timeline_.Commit(first, Row(first), classified, std::nullopt));
  EXPECT_EQ(State().contiguous_peer_seq, 1u);

  TimelineCopy rewound = Copy(1);
  rewound.message_id = "another";
  const IngestClassifierResult again = Classify(rewound);
  EXPECT_FALSE(again.persist_message);
  EXPECT_EQ(again.decision, IngestDecision::SilentDiscard) << "the first seen keeps its seq (D046)";
}

TEST_F(ThreadTimelineIngestTest, ARefusedMessagesSeqIsConsumed) {
  const TimelineCopy refused = Copy(1);
  const IngestClassifierResult classified = Classify(refused);
  timeline_.ConsumeRefusedSeq(refused, classified);
  EXPECT_EQ(State().empty_closed_seqs, (std::vector<uint64_t>{1}));
  EXPECT_TRUE(store_.GetMessages(thread_id_).value().empty()) << "nothing is stored for it";
}

TEST_F(ThreadTimelineIngestTest, ANewerAppsSeqIsClosedAndTheTailMovesThroughIt) {
  const TimelineCopy first = Copy(1);
  ASSERT_TRUE(timeline_.Commit(first, Row(first), Classify(first), std::nullopt));
  timeline_.CloseNewerSeq(Copy(2));
  EXPECT_EQ(State().contiguous_peer_seq, 2u);
  EXPECT_EQ(State().empty_closed_seqs, (std::vector<uint64_t>{2}));

  timeline_.CloseNewerSeq(Copy(1)); // a row holds seq 1: nothing changes
  EXPECT_EQ(State().empty_closed_seqs, (std::vector<uint64_t>{2}));
}

TEST_F(ThreadTimelineIngestTest, AGroupCopysNumberingStartsFromScratch) {
  TimelineCopy copy = Copy(5);
  copy.numbering = "device-a";
  const PeerSyncState state = timeline_.GroupSyncState(copy);
  EXPECT_EQ(state.contiguous_peer_seq, 0u);
  EXPECT_EQ(state.loaded_max_seq, 0u);
}

// A copy the store failed to keep is not in the replay window either: when it comes again (a resend, the relay, a
// repair) it is taken, not refused as a replay — in a private chat that would mark the chat compromised.
TEST_F(ThreadTimelineIngestTest, ACopyTheStoreFailedToKeepIsTakenWhenItComesAgain) {
  ASSERT_TRUE(TakePrivate(1));
  store_.fail_id = "m3";
  EXPECT_FALSE(TakePrivate(3)) << "a gap the store did not keep";
  const IngestClassifierResult again = Classify(Copy(3), /*strict=*/true);
  EXPECT_EQ(again.decision, IngestDecision::AcceptGap) << again.reason;
  EXPECT_TRUE(again.persist_message);
}

// Nor does the tail move over it: the next seq is a gap until the failed one comes again.
TEST_F(ThreadTimelineIngestTest, TheTailDoesNotMoveOverACopyTheStoreFailedToKeep) {
  ASSERT_TRUE(TakePrivate(1));
  store_.fail_id = "m2";
  EXPECT_FALSE(TakePrivate(2));
  ASSERT_TRUE(TakePrivate(3));
  EXPECT_EQ(State().contiguous_peer_seq, 1u) << "seq 2 is not stored";
  EXPECT_EQ(State().phase, PeerSyncPhase::Gap);
  ASSERT_TRUE(TakePrivate(2)); // it comes again
  EXPECT_EQ(State().contiguous_peer_seq, 3u);
  EXPECT_EQ(State().phase, PeerSyncPhase::Ok);
}

TEST(ThreadTimelineTest, TheTailMovesThroughStoredSeqsAndStopsAtTheFirstMissing) {
  PeerSyncState state;
  state.phase = PeerSyncPhase::Gap;
  state.contiguous_peer_seq = 5;
  state.loaded_max_seq = 9;
  const std::set<uint64_t> stored{6, 7, 9};
  EXPECT_TRUE(thread_timeline::AdvanceContiguous(state, [&](uint64_t seq) { return stored.count(seq) > 0; }));
  EXPECT_EQ(state.contiguous_peer_seq, 7u) << "stops at the first missing";
  EXPECT_EQ(state.phase, PeerSyncPhase::Gap);
  EXPECT_FALSE(thread_timeline::AdvanceContiguous(state, [&](uint64_t seq) { return stored.count(seq) > 0; }));
  EXPECT_TRUE(thread_timeline::AdvanceContiguous(state, [](uint64_t) { return true; }));
  EXPECT_EQ(state.contiguous_peer_seq, 9u);
  EXPECT_EQ(state.phase, PeerSyncPhase::Ok);
}

// T5: a refused message's seq, closed as empty, does not stop the tail when the gap before it fills.
TEST(ThreadTimelineTest, TheTailPassesASeqClosedAsEmpty) {
  PeerSyncState state = DefaultPeerSyncState();
  state.contiguous_peer_seq = 3;
  state.loaded_max_seq = 6;
  state.phase = PeerSyncPhase::Gap;
  state.empty_closed_seqs = {5};
  const std::set<uint64_t> stored = {4, 6};
  EXPECT_TRUE(thread_timeline::AdvanceContiguous(state, [&](uint64_t seq) { return stored.count(seq) > 0; }));
  EXPECT_EQ(state.contiguous_peer_seq, 6u);
  EXPECT_EQ(state.phase, PeerSyncPhase::Ok);
}

} // namespace
} // namespace pbr
