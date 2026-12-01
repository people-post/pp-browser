// The receive pipeline taken from more than one thread at once, as the app does (relay batches, peer links and history
// sync each ingest on a worker): a chat's copies taken together leave it as if taken one after another — every message
// stored once, the tail at the last seq, a private chat not marked compromised.
#include "foundation/crypto/CryptoConstants.h"
#include "foundation/crypto/CryptoUtil.h"
#include "lib/delivery/ChatPayloadCodec.h"
#include "lib/delivery/E2eRelayPayloadCodec.h"
#include "lib/conversation/testing/InMemoryConversationStore.h"
#include "lib/conversation/testing/InMemoryGroupStores.h"
#include "lib/messaging/RelayReceivePipeline.h"
#include "lib/messaging/tests/TestAccount.h"

#include <gtest/gtest.h>

#include <latch>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace pbr {
namespace {

constexpr const char* kPeer = "account:peer";
constexpr uint64_t kMessages = 40;

ByteVector TestMasterPsk() {
  return *HexToBytes("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
}

ByteVector TestDek() {
  ByteVector dek(kDataEncryptionKeySize);
  for (size_t i = 0; i < dek.size(); ++i) {
    dek[i] = static_cast<uint8_t>(0xc0 + i);
  }
  return dek;
}

class ConcurrentReceiveTest : public ::testing::Test {
protected:
  void SetUp() override {
    ASSERT_TRUE(store_.SetDek(TestDek()));
    ASSERT_TRUE(psk_store_.SetDek(TestDek()));
    DirectChatTarget target;
    target.peer_identity_kind = "account";
    target.peer_identity_value = kPeer;
    target.channel = ThreadChannel::E2e; // private: strict numbering, a seq out of place latches compromised
    auto thread = store_.FindOrCreateDirectThread(target, "contact-peer", "Peer");
    ASSERT_TRUE(thread);
    thread_ = *thread;
    PeerSessionRecord record;
    record.key = E2eRelayPayloadCodec::ChatTargetFromThread(DirectChatTargetOf(thread_));
    record.session_epoch = 1;
    record.master_psk_b64 = Base64Encode(TestMasterPsk());
    record.psk_verified_at = 1;
    ASSERT_TRUE(psk_store_.Save(record));
    pipeline_ = std::make_unique<RelayReceivePipeline>(
        store_,
        [card = peer_.DeviceCard()](const std::string& account) -> std::optional<AccountCard> {
          return account == kPeer ? std::optional<AccountCard>(card) : std::nullopt;
        },
        psk_store_, test::ReceiveKeysOf(local_), roster_store_);
  }

  /** The peer's text at `seq`, encrypted and signed. */
  RelayEnvelope TextEnvelope(const uint64_t seq) {
    RelayEnvelope envelope;
    envelope.envelope_version = kRelayEnvelopeVersion;
    envelope.message_id = "peer-msg-" + std::to_string(seq);
    envelope.sender_contact_id = kPeer;
    envelope.route.kind = "direct";
    envelope.route.channel = ThreadChannel::E2e;
    envelope.sender_seq = seq;
    envelope.session_epoch = 1;
    envelope.timestamp = static_cast<int64_t>(1000 + seq);
    E2eEncryptParams params;
    params.channel = CryptoChannel::E2e;
    params.peer_contact_id = local_.account_id;
    params.sender_contact_id = kPeer;
    params.message_id = envelope.message_id;
    params.sender_seq = seq;
    params.session_epoch = 1;
    params.timestamp = envelope.timestamp;
    auto payload_b64 = E2eRelayPayloadCodec::EncryptChatPayloadBytes(
        params, *ChatPayloadCodec::EncodeText("message " + std::to_string(seq)), TestMasterPsk());
    EXPECT_TRUE(payload_b64);
    envelope.body.e2e.payload_b64 = payload_b64 ? *payload_b64 : std::string();
    test::SignEnvelopeAs(peer_, envelope);
    return envelope;
  }

  /** Each lane's envelopes through the pipeline, in order, on its own thread; the lanes start together. */
  void TakeTogether(const std::vector<std::vector<RelayEnvelope>>& lanes) {
    std::latch start(static_cast<std::ptrdiff_t>(lanes.size()));
    std::vector<std::thread> threads;
    threads.reserve(lanes.size());
    for (const std::vector<RelayEnvelope>& lane : lanes) {
      threads.emplace_back([this, &start, &lane]() {
        start.arrive_and_wait();
        for (const RelayEnvelope& envelope : lane) {
          (void)pipeline_->ProcessEnvelope(envelope, local_.account_id);
        }
      });
    }
    for (std::thread& thread : threads) {
      thread.join();
    }
  }

  PeerSyncState Sync() { return store_.GetPeerSyncState(thread_.id, 1).value(); }
  size_t Rows() { return store_.GetMessages(thread_.id).value().size(); }

  InMemoryConversationStore store_;
  InMemoryPeerSessions psk_store_{store_};
  InMemoryGroupRosterStore roster_store_{store_};
  test::TestAccount local_ = test::TestAccount::Make();
  test::TestAccount peer_ = test::TestAccount::Make();
  Thread thread_;
  std::unique_ptr<RelayReceivePipeline> pipeline_;
};

// After the first message, one lane the even seqs and the other the odd ones: each a gap or its fill, whichever comes
// first, all within the replay window (a private chat refuses a seq further ahead, however it is taken).
TEST_F(ConcurrentReceiveTest, MessagesOfOneChatTakenTogetherAllCount) {
  ASSERT_TRUE(pipeline_->ProcessEnvelope(TextEnvelope(1), local_.account_id).persisted);
  constexpr uint64_t kLast = 1 + kReplayWindowSize - 2;
  std::vector<std::vector<RelayEnvelope>> lanes(2);
  for (uint64_t seq = 2; seq <= kLast; ++seq) {
    lanes[seq % 2].push_back(TextEnvelope(seq));
  }
  TakeTogether(lanes);
  EXPECT_EQ(Rows(), kLast);
  const PeerSyncState state = Sync();
  EXPECT_EQ(state.contiguous_peer_seq, kLast) << "no lane's state overwrote the other's";
  EXPECT_EQ(state.loaded_max_seq, kLast);
  EXPECT_EQ(state.phase, PeerSyncPhase::Ok);
}

// The same copies on two lanes (a message over a peer link and from the relay): each stored once, none a compromise.
TEST_F(ConcurrentReceiveTest, TheSameCopiesTakenTogetherAreStoredOnce) {
  std::vector<RelayEnvelope> copies;
  for (uint64_t seq = 1; seq <= kMessages; ++seq) {
    copies.push_back(TextEnvelope(seq));
  }
  TakeTogether({copies, copies});
  EXPECT_EQ(Rows(), kMessages);
  const PeerSyncState state = Sync();
  EXPECT_EQ(state.contiguous_peer_seq, kMessages);
  EXPECT_EQ(state.phase, PeerSyncPhase::Ok) << "a second copy is a duplicate, not a seq out of place";
}

} // namespace
} // namespace pbr
