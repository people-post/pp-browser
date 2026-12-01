#include "lib/delivery/testing/MockRelayClients.h"
#include "foundation/crypto/CryptoConstants.h"
#include "foundation/crypto/CryptoUtil.h"
#include "lib/delivery/E2eRelayPayloadCodec.h"
#include "lib/delivery/EnvelopeSigner.h"
#include "lib/people/PeerSigningKeyStore.h"
#include "common/chat/RelayStreamKey.h"
#include "lib/delivery/RelayWirePayload.h"
#include "lib/conversation/testing/InMemoryConversationStore.h"
#include "lib/messaging/SyncStateCodec.h"
#include "lib/net/testing/MockOrgBackendClients.h"
#include "lib/people/ContactsStore.h"
#include "foundation/crypto/MlDsa.h"
#include "lib/people/IdentityStore.h"
#include "feature/conversations/ChatSyncWorkflow.h"
#include "domain/peers/DirectoryShadowCache.h"
#include "feature/conversations/InboxController.h"
#include "feature/conversations/PeerDisplaySources.h"
#include "lib/conversation/testing/InMemoryGroupStores.h"
#include "lib/messaging/RelayReceivePipeline.h"
#include "lib/messaging/tests/TestAccount.h"
#include "lib/delivery/LocalKeysFromIdentity.h"
#include "common/MeshAlias.h"

#include <filesystem>
#include <functional>
#include <gtest/gtest.h>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace {

using namespace pbr;

ByteVector TestDek() {
  ByteVector dek(kDataEncryptionKeySize);
  for (size_t i = 0; i < dek.size(); ++i) {
    dek[i] = static_cast<uint8_t>(0xa0 + i);
  }
  return dek;
}

/**
 * The store in memory, with a hook run inside the seq-range query it is armed for (once): the point where history sync
 * reads the rows between its sync state's read and its write.
 */
class HookedStore : public InMemoryConversationStore {
public:
  Roe<std::vector<ThreadMessage>> GetMessagesBySeqRange(const std::string& thread_id,
                                                        const SeqRangeQuery& query) const override {
    auto rows = InMemoryConversationStore::GetMessagesBySeqRange(thread_id, query);
    if (hook && arm(query)) {
      std::function<void()> once = std::move(hook);
      hook = nullptr;
      once();
    }
    return rows;
  }

  mutable std::function<bool(const SeqRangeQuery&)> arm;
  mutable std::function<void()> hook;
};

class SyncTestHarness {
public:
  explicit SyncTestHarness(const std::string& suffix)
      : data_dir(std::filesystem::temp_directory_path() / ("pp_browser_chat_sync_" + suffix)),
        store(),
        identity(data_dir.string(), "test"),
        psk_store(store),
        peer(test::TestAccount::Make()),
        roster_store(store),
        contacts(data_dir.string()),
        shadows(directory),
        labels(contacts, PeerDisplaySourcesFrom(shadows)),
        inbox(store, contacts, labels, &shadows),
        receive_pipeline(
            store,
            [this](const std::string& account) -> std::optional<AccountCard> {
              // The peer's device as its kept card lists it (filed under the fixture's readable id).
              return account == "account:peer" ? std::optional<AccountCard>(peer.DeviceCard()) : std::nullopt;
            },
            psk_store, LocalKeysFromIdentity(identity), roster_store),
        sync(store, identity, relay, receive_pipeline, inbox, &peer_history) {
    std::filesystem::remove_all(data_dir);
    if (!identity.SetDek(TestDek()) || !psk_store.SetDek(TestDek()) || !store.SetDek(TestDek())) {
      throw std::runtime_error("Failed to set test DEK");
    }

    Contact peer_contact;
    peer_contact.id = "contact-peer";
    peer_contact.remote.ids = {{mesh::ContactIdKind::Account, "account:peer", true}};
    SyncContactMirrors(peer_contact);
    if (!contacts.Upsert(peer_contact)) {
      throw std::runtime_error("Failed to upsert peer contact");
    }

    DirectChatTarget target;
    target.peer_identity_kind = "account";
    target.peer_identity_value = "account:peer";
    target.channel = ThreadChannel::E2e;

    auto created = store.FindOrCreateDirectThread(target, "contact-peer", "Peer");
    if (!created) {
      throw std::runtime_error("Failed to create thread");
    }
    thread = *created;

    if (!identity.LoadOrCreate()) {
      throw std::runtime_error("Failed to load identity");
    }
    {
      LocalIdentity updated = *identity.Get();
      updated.registered = true;
      if (!identity.Update(updated)) {
        throw std::runtime_error("Failed to set test relay id");
      }
    }
    local_account_id = identity.Get()->account_id;

    PeerSessionRecord psk;
    psk.key = E2eRelayPayloadCodec::ChatTargetFromThread(DirectChatTargetOf(thread));
    psk.session_epoch = 1;
    const auto master = HexToBytes("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    if (!master) {
      throw std::runtime_error("Failed to build test PSK");
    }
    psk.master_psk_b64 = Base64Encode(*master);
    psk.psk_verified_at = 1;
    if (!psk_store.Save(psk)) {
      throw std::runtime_error("Failed to save test PSK");
    }
  }

  RelayEnvelope MakePeerEnvelope(uint64_t seq, const std::string& text) const {
    RelayEnvelope envelope;
    envelope.envelope_version = kRelayEnvelopeVersion;
    envelope.message_id = "peer-msg-" + std::to_string(seq);
    envelope.sender_contact_id = "account:peer";
    envelope.route.kind = "direct";
    envelope.route.channel = ThreadChannel::E2e;

    const auto master = HexToBytes("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    if (!master) {
      throw std::runtime_error("Failed to build test PSK");
    }
    E2eEncryptParams params;
    params.text = text;
    params.channel = CryptoChannel::E2e;
    params.peer_contact_id = local_account_id;
    params.sender_contact_id = "account:peer";
    params.message_id = envelope.message_id;
    params.sender_seq = seq;
    params.session_epoch = 1;
    params.timestamp = static_cast<int64_t>(seq);
    auto payload = E2eRelayPayloadCodec::EncryptText(params, *master);
    if (!payload) {
      throw std::runtime_error("Failed to encode encrypted payload");
    }
    envelope.body.e2e.payload_b64 = *payload;
    envelope.sender_seq = seq;
    envelope.session_epoch = 1;
    envelope.timestamp = static_cast<int64_t>(seq);
    envelope.stream_key =
        BuildCanonicalRelayStreamKey(local_account_id, "account:peer", ThreadChannel::E2e, envelope.session_epoch);
    test::SignEnvelopeAs(peer, envelope);
    return envelope;
  }

  void SeedPeerSeq(uint64_t seq, const std::string& text) {
    ThreadMessage message;
    message.id = "local-seed-" + std::to_string(seq);
    message.thread_id = thread.id;
    message.sender_contact_id = "contact-peer";
    message.text = text;
    message.timestamp = static_cast<int64_t>(seq);
    message.delivery = MessageDelivery::Relayed;
    message.relay_visible = true;
    message.transport = MessageTransport::Relay;
    message.sender_seq = seq;
    message.session_epoch = 1;
    if (!store.AppendMessage(message)) {
      throw std::runtime_error("Failed to append seed message");
    }

    PeerSyncState state = DefaultPeerSyncState();
    state.contiguous_peer_seq = seq;
    state.loaded_min_seq = seq;
    state.loaded_max_seq = seq;
    if (!store.SetPeerSyncState(thread.id, 1, state)) {
      throw std::runtime_error("Failed to set sync state");
    }
  }

  std::filesystem::path data_dir;
  HookedStore store;
  IdentityStore identity;
  InMemoryPeerSessions psk_store;
  std::shared_ptr<MockRelayClient> relay = std::make_shared<MockRelayClient>();
  MockChatHistoryPeerClient peer_history;
  /** The peer: its device signs what it sends. */
  test::TestAccount peer;
  InMemoryGroupRosterStore roster_store;
  ContactsStore contacts;
  MockDirectoryClient directory;
  DirectoryShadowCache shadows;
  PeerDisplayResolver labels;
  InboxController inbox;
  RelayReceivePipeline receive_pipeline;
  ChatSyncWorkflow sync;
  Thread thread;
  std::string local_account_id;
};

} // namespace

TEST(ChatSyncTest, MockFetchReturnsInjectedEnvelope) {
  SyncTestHarness harness("mock_fetch");
  harness.relay->AddDeliveredEnvelope(harness.MakePeerEnvelope(2, "two"));

  ChatHistoryRequest request;
  request.requester_identity_kind = "account";
  request.requester_identity_value = harness.local_account_id;
  request.peer_identity_kind = "account";
  request.peer_identity_value = "account:peer";
  request.channel = ThreadChannel::E2e;
  request.session_epoch = 1;
  request.min_sender_seq = 2;
  request.max_sender_seq = 2;
  request.limit = 10;
  request.order = "asc";

  auto response = harness.relay->FetchChatHistory(request);
  ASSERT_TRUE(static_cast<bool>(response));
  ASSERT_EQ(response->messages.size(), 1u);
}

TEST(ChatSyncTest, ReceivePipelineIngestsGapFill) {
  SyncTestHarness harness("pipeline");
  harness.SeedPeerSeq(1, "one");

  const RelayReceiveOutcome outcome =
      harness.receive_pipeline.ProcessEnvelope(harness.MakePeerEnvelope(2, "two"), harness.local_account_id);
  EXPECT_EQ(outcome.decision, IngestDecision::AcceptContiguous);
  EXPECT_TRUE(outcome.persisted);
}

TEST(ChatSyncTest, RepairGapIngestsMissingPeerMessage) {
  SyncTestHarness harness("gap_repair");
  harness.SeedPeerSeq(1, "one");

  harness.relay->AddDeliveredEnvelope(harness.MakePeerEnvelope(2, "two"));

  auto result = harness.sync.RepairGap(harness.thread.id, 2, 2);
  ASSERT_TRUE(static_cast<bool>(result));
  EXPECT_EQ(result->ingested, 1u);
  EXPECT_FALSE(result->empty_gap_closed);

  auto messages = harness.store.GetMessages(harness.thread.id);
  ASSERT_TRUE(static_cast<bool>(messages));
  ASSERT_EQ(messages->size(), 2u);
  EXPECT_EQ(messages->back().text, "two");
  EXPECT_EQ(*messages->back().sender_seq, 2u);

  auto sync_state = harness.store.GetPeerSyncState(harness.thread.id, 1);
  ASSERT_TRUE(static_cast<bool>(sync_state));
  EXPECT_EQ(sync_state->contiguous_peer_seq, 2u);
}

TEST(ChatSyncTest, HistoryIsAskedOfTheRelaySetLaterTheOldOneLetGo) {
  // My relays moved stream history to another relay (MR006): the same workflow asks it from then on.
  SyncTestHarness harness("history_relay_moves");
  harness.SeedPeerSeq(1, "one");
  auto moved = std::make_shared<MockRelayClient>();
  moved->AddDeliveredEnvelope(harness.MakePeerEnvelope(2, "two"));
  std::weak_ptr<MockRelayClient> before = harness.relay;
  harness.sync.SetHistoryRelay(moved);
  harness.relay.reset();
  EXPECT_TRUE(before.expired()) << "the workflow no longer holds the relay it was given first";

  auto result = harness.sync.RepairGap(harness.thread.id, 2, 2);
  ASSERT_TRUE(static_cast<bool>(result)) << result.error().message;
  EXPECT_EQ(result->ingested, 1u) << "the gap is filled from the relay set later";
}

TEST(ChatSyncTest, EmptyGapCloseWhenAuthoritativeGuardPasses) {
  SyncTestHarness harness("empty_gap");
  harness.SeedPeerSeq(1, "one");

  auto result = harness.sync.RepairGap(harness.thread.id, 2, 2);
  ASSERT_TRUE(static_cast<bool>(result));
  EXPECT_EQ(result->ingested, 0u);
  EXPECT_TRUE(result->empty_gap_closed);

  auto sync_state = harness.store.GetPeerSyncState(harness.thread.id, 1);
  ASSERT_TRUE(static_cast<bool>(sync_state));
  EXPECT_EQ(sync_state->contiguous_peer_seq, 2u);
  ASSERT_EQ(sync_state->empty_closed_seqs.size(), 1u);
  EXPECT_EQ(sync_state->empty_closed_seqs.front(), 2u);
}

TEST(ChatSyncTest, EmptyGapCloseBlockedWhenHigherSeqHeld) {
  SyncTestHarness harness("empty_gap_guard_fail");
  harness.SeedPeerSeq(1, "one");

  ThreadMessage higher;
  higher.id = "local-three";
  higher.thread_id = harness.thread.id;
  higher.sender_contact_id = "contact-peer";
  higher.text = "three";
  higher.timestamp = 3;
  higher.delivery = MessageDelivery::Relayed;
  higher.relay_visible = true;
  higher.transport = MessageTransport::Relay;
  higher.sender_seq = 3;
  higher.session_epoch = 1;
  ASSERT_TRUE(static_cast<bool>(harness.store.AppendMessage(higher)));

  auto result = harness.sync.RepairGap(harness.thread.id, 2, 2);
  ASSERT_TRUE(static_cast<bool>(result));
  EXPECT_EQ(result->ingested, 0u);
  EXPECT_FALSE(result->empty_gap_closed);

  auto sync_state = harness.store.GetPeerSyncState(harness.thread.id, 1);
  ASSERT_TRUE(static_cast<bool>(sync_state));
  EXPECT_EQ(sync_state->contiguous_peer_seq, 1u);
  EXPECT_TRUE(sync_state->empty_closed_seqs.empty());
}

TEST(ChatSyncTest, LateFillAcceptsAfterAuthoritativeEmptyClose) {
  SyncTestHarness harness("late_fill");
  harness.SeedPeerSeq(1, "one");

  auto empty_close = harness.sync.RepairGap(harness.thread.id, 2, 2);
  ASSERT_TRUE(static_cast<bool>(empty_close));
  EXPECT_TRUE(empty_close->empty_gap_closed);

  harness.relay->AddDeliveredEnvelope(harness.MakePeerEnvelope(2, "two"));
  const RelayReceiveOutcome outcome =
      harness.receive_pipeline.ProcessEnvelope(harness.MakePeerEnvelope(2, "two"), harness.local_account_id);
  EXPECT_EQ(outcome.decision, IngestDecision::AcceptLateFill);
  EXPECT_TRUE(outcome.persisted);

  auto sync_state = harness.store.GetPeerSyncState(harness.thread.id, 1);
  ASSERT_TRUE(static_cast<bool>(sync_state));
  EXPECT_EQ(sync_state->contiguous_peer_seq, 2u);
  EXPECT_TRUE(sync_state->empty_closed_seqs.empty());
}

TEST(ChatSyncTest, UserInitiatedSyncFetchesOlderHistory) {
  SyncTestHarness harness("user_older");
  harness.SeedPeerSeq(5, "five");

  harness.relay->AddDeliveredEnvelope(harness.MakePeerEnvelope(3, "three"));

  auto result = harness.sync.UserInitiatedSync(harness.thread.id);
  ASSERT_TRUE(static_cast<bool>(result));
  EXPECT_GE(result->ingested, 1u);

  auto messages = harness.store.GetMessages(harness.thread.id);
  ASSERT_TRUE(static_cast<bool>(messages));
  bool found_three = false;
  for (const ThreadMessage& message : *messages) {
    if (message.text == "three") {
      found_three = true;
      break;
    }
  }
  EXPECT_TRUE(found_three);
}

TEST(ChatSyncTest, PeerDirectPreferredOverRelay) {
  SyncTestHarness harness("peer_first");
  harness.SeedPeerSeq(1, "one");

  harness.peer_history.SetPeerReachable("account:peer");
  harness.peer_history.AddDeliveredEnvelope(harness.MakePeerEnvelope(2, "via-direct"));

  auto result = harness.sync.RepairGap(harness.thread.id, 2, 2);
  ASSERT_TRUE(static_cast<bool>(result));
  EXPECT_EQ(result->ingested, 1u);

  auto messages = harness.store.GetMessages(harness.thread.id);
  ASSERT_TRUE(static_cast<bool>(messages));
  ASSERT_EQ(messages->size(), 2u);
  EXPECT_EQ(messages->back().text, "via-direct");
  EXPECT_EQ(*messages->back().transport, MessageTransport::Direct);
}

TEST(ChatSyncTest, RetryGapSyncRepairsKnownGap) {
  SyncTestHarness harness("retry_gap");
  harness.SeedPeerSeq(1, "one");

  const RelayReceiveOutcome gap_outcome =
      harness.receive_pipeline.ProcessEnvelope(harness.MakePeerEnvelope(3, "three"), harness.local_account_id);
  EXPECT_EQ(gap_outcome.decision, IngestDecision::AcceptGap);

  harness.relay->AddDeliveredEnvelope(harness.MakePeerEnvelope(2, "two"));

  auto result = harness.sync.RetryGapSync(harness.thread.id);
  ASSERT_TRUE(static_cast<bool>(result));
  EXPECT_EQ(result->ingested, 1u);

  auto sync_state = harness.store.GetPeerSyncState(harness.thread.id, 1);
  ASSERT_TRUE(static_cast<bool>(sync_state));
  EXPECT_EQ(sync_state->contiguous_peer_seq, 3u);
  EXPECT_EQ(sync_state->phase, PeerSyncPhase::Ok);
}

TEST(ChatSyncTest, ScrollBackfillFetchesOlderHistory) {
  SyncTestHarness harness("scroll_backfill");
  harness.SeedPeerSeq(10, "ten");

  PeerSyncState state = DefaultPeerSyncState();
  state.contiguous_peer_seq = 10;
  state.loaded_min_seq = 10;
  state.loaded_max_seq = 10;
  state.history_floor_seq = 4;
  ASSERT_TRUE(static_cast<bool>(harness.store.SetPeerSyncState(harness.thread.id, 1, state)));

  harness.relay->AddDeliveredEnvelope(harness.MakePeerEnvelope(7, "seven"));

  auto result = harness.sync.ScrollBackfill(harness.thread.id);
  ASSERT_TRUE(static_cast<bool>(result));
  EXPECT_GE(result->ingested, 1u);

  auto messages = harness.store.GetMessages(harness.thread.id);
  ASSERT_TRUE(static_cast<bool>(messages));
  bool found_seven = false;
  for (const ThreadMessage& message : *messages) {
    if (message.text == "seven") {
      found_seven = true;
      break;
    }
  }
  EXPECT_TRUE(found_seven);
}

TEST(ChatSyncTest, GapRepairClampsWideSeqSpan) {
  SyncTestHarness harness("gap_clamp");
  harness.SeedPeerSeq(1, "one");

  harness.relay->AddDeliveredEnvelope(harness.MakePeerEnvelope(2, "near"));
  harness.relay->AddDeliveredEnvelope(harness.MakePeerEnvelope(502, "far"));

  auto result = harness.sync.RepairGap(harness.thread.id, 2, 600);
  ASSERT_TRUE(static_cast<bool>(result));
  EXPECT_GE(result->ingested, 1u);

  auto messages = harness.store.GetMessages(harness.thread.id);
  ASSERT_TRUE(static_cast<bool>(messages));
  bool found_near = false;
  bool found_far = false;
  for (const ThreadMessage& message : *messages) {
    if (message.text == "near") {
      found_near = true;
    }
    if (message.text == "far") {
      found_far = true;
    }
  }
  EXPECT_TRUE(found_near);
  EXPECT_FALSE(found_far);
}

TEST(ChatSyncTest, CompromisedThreadBlocksSync) {
  SyncTestHarness harness("compromised_sync");
  harness.SeedPeerSeq(1, "one");

  PeerSyncState compromised = DefaultPeerSyncState();
  compromised.contiguous_peer_seq = 1;
  compromised.loaded_min_seq = 1;
  compromised.loaded_max_seq = 1;
  compromised.phase = PeerSyncPhase::Compromised;
  ASSERT_TRUE(static_cast<bool>(harness.store.SetPeerSyncState(harness.thread.id, 1, compromised)));

  auto tail = harness.sync.TailSync(harness.thread.id);
  ASSERT_FALSE(static_cast<bool>(tail));
  EXPECT_NE(tail.error().message.find("compromised"), std::string::npos);
}

TEST(ChatSyncTest, RelayFetch403ForNonPartyReturnsError) {
  SyncTestHarness harness("relay_403");
  harness.relay->SetFetchHistoryError("Relay history fetch failed with status 403");

  ChatHistoryRequest request;
  request.requester_identity_kind = "account";
  request.requester_identity_value = harness.local_account_id;
  request.peer_identity_kind = "account";
  request.peer_identity_value = "account:peer";
  request.channel = ThreadChannel::E2e;
  request.session_epoch = 1;
  request.min_sender_seq = 2;
  request.max_sender_seq = 2;
  request.limit = 10;
  request.order = "asc";

  auto response = harness.relay->FetchChatHistory(request);
  ASSERT_FALSE(static_cast<bool>(response));
  EXPECT_NE(response.error().message.find("403"), std::string::npos);
}

namespace {

/** The timeline's turn, as a mutex to try (taken and released at once: only its address); never inside the turn. */
std::mutex* TurnOf(SyncTestHarness& harness) {
  return harness.receive_pipeline.Timeline().Turn().mutex();
}

/**
 * The peer's `seq` taken on another worker at the hook's point, if the timeline's turn is free there (history sync
 * not in it): true when it was taken then. The turn's mutex is tried, never waited on: no timing.
 */
bool TakeElsewhereIfTurnFree(SyncTestHarness& harness, std::mutex* turn, const uint64_t seq) {
  const RelayEnvelope envelope = harness.MakePeerEnvelope(seq, "taken elsewhere");
  bool taken = false;
  std::thread worker([&]() {
    if (!turn->try_lock()) {
      return; // history sync is in the turn: the copy would wait for it
    }
    turn->unlock();
    taken = harness.receive_pipeline.ProcessEnvelope(envelope, harness.local_account_id).persisted;
  });
  worker.join();
  return taken;
}

} // namespace

// History sync's own sync-state writes (an empty gap closed, the tail moved through stored rows) take the timeline's
// turn: a copy committed on another worker meanwhile is neither overwritten nor overwrites them. The copy is taken
// in the middle of history sync's read-modify-write when that is outside the turn (before the fix), else after it.
TEST(ChatSyncTest, ACopyTakenWhileAnEmptyGapClosesIsKept) {
  SyncTestHarness harness("empty_gap_race");
  harness.SeedPeerSeq(1, "one");
  bool taken_inside = false;
  harness.store.arm = [](const SeqRangeQuery& query) {
    return query.min_sender_seq == std::optional<uint64_t>(3) && !query.max_sender_seq; // the empty-gap guard
  };
  harness.store.hook = [&, turn = TurnOf(harness)]() { taken_inside = TakeElsewhereIfTurnFree(harness, turn, 3); };

  auto result = harness.sync.RepairGap(harness.thread.id, 2, 2); // the relay has nothing at 2
  ASSERT_TRUE(static_cast<bool>(result));
  EXPECT_FALSE(harness.store.hook) << "the hook ran";
  if (!taken_inside) {
    ASSERT_TRUE(harness.receive_pipeline.ProcessEnvelope(harness.MakePeerEnvelope(3, "three"), harness.local_account_id)
                    .persisted);
  }
  const PeerSyncState state = harness.store.GetPeerSyncState(harness.thread.id, 1).value();
  EXPECT_EQ(state.loaded_max_seq, 3u) << "the copy at 3 is not dropped from the state (taken inside: " << taken_inside
                                      << ")";
  EXPECT_EQ(state.contiguous_peer_seq, 3u);
  EXPECT_EQ(state.phase, PeerSyncPhase::Ok);
}

TEST(ChatSyncTest, ACopyTakenWhileTheTailMovesThroughStoredRowsIsKept) {
  SyncTestHarness harness("advance_race");
  harness.SeedPeerSeq(1, "one");
  // 3 is here, 2 is not: the chat waits in Gap.
  ThreadMessage three;
  three.id = "local-three";
  three.thread_id = harness.thread.id;
  three.sender_contact_id = "contact-peer";
  three.text = "three";
  three.timestamp = 3;
  three.delivery = MessageDelivery::Relayed;
  three.relay_visible = true;
  three.transport = MessageTransport::Relay;
  three.sender_seq = 3;
  three.session_epoch = 1;
  ASSERT_TRUE(static_cast<bool>(harness.store.AppendMessage(three)));
  PeerSyncState gap = harness.store.GetPeerSyncState(harness.thread.id, 1).value();
  gap.loaded_max_seq = 3;
  gap.phase = PeerSyncPhase::Gap;
  ASSERT_TRUE(static_cast<bool>(harness.store.SetPeerSyncState(harness.thread.id, 1, gap)));
  harness.relay->AddDeliveredEnvelope(harness.MakePeerEnvelope(2, "two"));

  bool taken_inside = false;
  harness.store.arm = [](const SeqRangeQuery& query) {
    return query.min_sender_seq == std::optional<uint64_t>(3) && query.max_sender_seq == std::optional<uint64_t>(3);
  };
  harness.store.hook = [&, turn = TurnOf(harness)]() { taken_inside = TakeElsewhereIfTurnFree(harness, turn, 4); };

  auto result = harness.sync.RepairGap(harness.thread.id, 2, 2);
  ASSERT_TRUE(static_cast<bool>(result));
  EXPECT_EQ(result->ingested, 1u);
  EXPECT_FALSE(harness.store.hook) << "the hook ran";
  if (!taken_inside) {
    ASSERT_TRUE(harness.receive_pipeline.ProcessEnvelope(harness.MakePeerEnvelope(4, "four"), harness.local_account_id)
                    .persisted);
  }
  const PeerSyncState state = harness.store.GetPeerSyncState(harness.thread.id, 1).value();
  EXPECT_EQ(state.loaded_max_seq, 4u) << "the copy at 4 is not dropped from the state (taken inside: " << taken_inside
                                      << ")";
  EXPECT_EQ(state.contiguous_peer_seq, 4u);
  EXPECT_EQ(state.phase, PeerSyncPhase::Ok);
}
