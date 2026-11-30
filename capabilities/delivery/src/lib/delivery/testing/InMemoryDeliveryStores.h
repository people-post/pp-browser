#pragma once

// Delivery's stores in memory, for tests of delivery's own code and of what rides it: the peer sessions
// (IPeerSessionStore) on their own, the message rows a send and its outcome write (IMessageRows), the control lane's
// seen ids and the relay grants. Never linked into the app or pp-node. The sessions a thread shares a row with
// (CR024) are the thread store's in memory, above delivery.

#include "common/chat/IMessageRows.h"
#include "foundation/crypto/IDekConsumer.h"
#include "lib/delivery/IControlLaneSeenStore.h"
#include "lib/delivery/IPeerSessionStore.h"
#include "lib/delivery/IRelayGrantStore.h"

#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * IPeerSessionStore in memory, as the app's store keeps sessions where no thread shares their row: an account-level
 * session per peer and channel (its numbering is its thread's, so AllocateSenderSeq refuses it), a device pair's per
 * device, which numbers from 1 and restarts at 1 in a new epoch; List has the sessions with key material.
 */
class InMemoryPeerSessionStore : public IPeerSessionStore, public IDekConsumer {
public:
  Roe<std::optional<PeerSessionRecord>> Load(const PeerSessionKey& key) const override;
  Roe<std::vector<PeerSessionRecord>> List() const override;
  Roe<void> Save(const PeerSessionRecord& record) override;
  Roe<uint64_t> AllocateSenderSeq(const PeerSessionKey& key) override;

  // IDekConsumer: it takes the profile's data key as the app's stores do, and keeps nothing at rest to use it on.
  Roe<void> SetDek(ByteVector /*dek*/) override { return {}; }
  void ClearDek() override {}

private:
  struct DeviceSessionRow {
    PeerSessionRecord session;
    uint64_t next_outgoing_seq = 1;
  };

  mutable std::mutex mutex_;
  std::map<std::tuple<std::string, std::string, CryptoChannel>, PeerSessionRecord> accounts_;
  std::map<std::tuple<std::string, std::string, CryptoChannel, std::string>, DeviceSessionRow> devices_;
};

/**
 * IMessageRows in memory: rows by thread, a new one at the next display order; an id is a thread's once. As the
 * transcript's defaults: a delivery mark changes the state (and the transport, when given), never over a delivered row
 * under `unless_delivered`.
 */
class InMemoryMessageRows : public IMessageRows {
public:
  Roe<ThreadMessage> AppendMessage(const ThreadMessage& message) override;
  Roe<std::optional<ThreadMessage>> GetMessage(const std::string& thread_id,
                                               const std::string& message_id) const override;
  Roe<bool> UpdateMessageDelivery(const std::string& thread_id, const std::string& message_id, MessageDelivery delivery,
                                  std::optional<MessageTransport> transport, bool unless_delivered) override;
  Roe<int64_t> CountAnnotationsForTarget(const std::string& thread_id,
                                         const std::string& target_message_id) const override;
  Roe<std::vector<ThreadMessage>> GetAnnotationsForTarget(const std::string& thread_id,
                                                          const std::string& target_message_id) const override;

private:
  mutable std::mutex mutex_;
  /** Per thread, ascending display order. */
  std::map<std::string, std::vector<ThreadMessage>> rows_;
};

/** IControlLaneSeenStore in memory (no pruning: a test's process is short). */
class InMemoryControlLaneSeenStore : public IControlLaneSeenStore {
public:
  Roe<bool> FirstSight(const std::string& sender, const std::string& control_id, int64_t now_ms) override;
  void Forget(const std::string& sender, const std::string& control_id) override;

private:
  std::mutex mutex_;
  std::set<std::pair<std::string, std::string>> seen_;
};

/** IRelayGrantStore in memory. */
class InMemoryRelayGrantStore : public IRelayGrantStore {
public:
  Roe<std::optional<RelayGrant>> Received(const std::string& recipient_account_id) override;
  Roe<void> PutReceived(const RelayGrant& grant) override;
  Roe<void> DropReceived(const std::string& recipient_account_id) override;
  Roe<std::vector<RelayGrant>> AllReceived() override;
  Roe<std::optional<Issued>> IssuedTo(const std::string& sender_account_id) override;
  Roe<void> PutIssued(const Issued& issued) override;
  Roe<void> DropIssued(const std::string& sender_account_id) override;

private:
  std::mutex mutex_;
  std::map<std::string, RelayGrant> received_;
  std::map<std::string, Issued> issued_;
};

} // namespace pbr
