#include "lib/delivery/testing/InMemoryDeliveryStores.h"

#include <algorithm>

namespace pbr {

namespace {

auto AccountKeyOf(const PeerSessionKey& key) {
  return std::make_tuple(key.peer_identity_kind, key.peer_identity_value, key.channel);
}

auto DeviceKeyOf(const PeerSessionKey& key) {
  return std::make_tuple(key.peer_identity_kind, key.peer_identity_value, key.channel, key.peer_device);
}

bool HasKeyMaterial(const PeerSessionRecord& record) {
  return record.master_psk_b64.has_value() || !record.retired_psks.empty();
}

} // namespace

Roe<std::optional<PeerSessionRecord>> InMemoryPeerSessionStore::Load(const PeerSessionKey& key) const {
  std::lock_guard lock(mutex_);
  if (!key.peer_device.empty()) {
    auto device = devices_.find(DeviceKeyOf(key));
    if (device == devices_.end()) {
      return std::optional<PeerSessionRecord>();
    }
    return std::optional<PeerSessionRecord>(device->second.session);
  }
  auto account = accounts_.find(AccountKeyOf(key));
  if (account == accounts_.end()) {
    return std::optional<PeerSessionRecord>();
  }
  PeerSessionRecord record = account->second;
  record.key = key;
  return std::optional<PeerSessionRecord>(record);
}

Roe<std::vector<PeerSessionRecord>> InMemoryPeerSessionStore::List() const {
  std::lock_guard lock(mutex_);
  std::vector<PeerSessionRecord> out;
  for (const auto& [key, session] : accounts_) {
    if (HasKeyMaterial(session)) {
      out.push_back(session);
    }
  }
  for (const auto& [key, device] : devices_) {
    if (HasKeyMaterial(device.session)) {
      out.push_back(device.session);
    }
  }
  return out;
}

Roe<void> InMemoryPeerSessionStore::Save(const PeerSessionRecord& record) {
  std::lock_guard lock(mutex_);
  if (!record.key.peer_device.empty()) {
    DeviceSessionRow& device = devices_[DeviceKeyOf(record.key)];
    if (device.session.session_epoch != record.session_epoch) {
      device.next_outgoing_seq = 1; // a new epoch numbers from 1
    }
    device.session = record;
    return {};
  }
  accounts_[AccountKeyOf(record.key)] = record;
  return {};
}

Roe<uint64_t> InMemoryPeerSessionStore::AllocateSenderSeq(const PeerSessionKey& key) {
  if (key.peer_device.empty()) {
    return Error("AllocateSenderSeq: a device-pair session only (the account's numbering is the thread's)");
  }
  std::lock_guard lock(mutex_);
  auto device = devices_.find(DeviceKeyOf(key));
  if (device == devices_.end()) {
    return Error("No device session to number in");
  }
  return device->second.next_outgoing_seq++;
}

Roe<ThreadMessage> InMemoryMessageRows::AppendMessage(const ThreadMessage& message) {
  std::lock_guard lock(mutex_);
  std::vector<ThreadMessage>& rows = rows_[message.thread_id];
  for (const ThreadMessage& row : rows) {
    if (row.id == message.id) {
      return Error("Message id already in thread: " + message.id);
    }
  }
  ThreadMessage stored = message;
  if (stored.display_order <= 0) {
    stored.display_order = rows.empty() ? 1 : rows.back().display_order + 1;
  }
  auto at = std::upper_bound(rows.begin(), rows.end(), stored.display_order,
                             [](int64_t order, const ThreadMessage& row) { return order < row.display_order; });
  rows.insert(at, stored);
  return stored;
}

Roe<std::optional<ThreadMessage>> InMemoryMessageRows::GetMessage(const std::string& thread_id,
                                                                  const std::string& message_id) const {
  std::lock_guard lock(mutex_);
  auto rows = rows_.find(thread_id);
  if (rows != rows_.end()) {
    for (const ThreadMessage& row : rows->second) {
      if (row.id == message_id) {
        return std::optional<ThreadMessage>(row);
      }
    }
  }
  return std::optional<ThreadMessage>();
}

Roe<bool> InMemoryMessageRows::UpdateMessageDelivery(const std::string& thread_id, const std::string& message_id,
                                                     MessageDelivery delivery,
                                                     std::optional<MessageTransport> transport, bool unless_delivered) {
  std::lock_guard lock(mutex_);
  auto rows = rows_.find(thread_id);
  if (rows == rows_.end()) {
    return false;
  }
  for (ThreadMessage& row : rows->second) {
    if (row.id != message_id) {
      continue;
    }
    if (unless_delivered && row.delivery == MessageDelivery::Relayed) {
      return false;
    }
    row.delivery = delivery;
    if (transport) {
      row.transport = transport;
    }
    return true;
  }
  return false;
}

Roe<int64_t> InMemoryMessageRows::CountAnnotationsForTarget(const std::string& thread_id,
                                                            const std::string& target_message_id) const {
  auto annotations = GetAnnotationsForTarget(thread_id, target_message_id);
  if (!annotations) {
    return annotations.error();
  }
  return static_cast<int64_t>(annotations->size());
}

Roe<std::vector<ThreadMessage>> InMemoryMessageRows::GetAnnotationsForTarget(
    const std::string& thread_id, const std::string& target_message_id) const {
  std::lock_guard lock(mutex_);
  std::vector<ThreadMessage> out;
  auto rows = rows_.find(thread_id);
  if (rows != rows_.end()) {
    for (const ThreadMessage& row : rows->second) {
      if (row.content_type == ChatContentType::Annotation && row.target_message_id == target_message_id) {
        out.push_back(row);
      }
    }
  }
  return out;
}

Roe<bool> InMemoryControlLaneSeenStore::FirstSight(const std::string& sender, const std::string& control_id,
                                                   int64_t /*now_ms*/) {
  std::lock_guard lock(mutex_);
  return seen_.insert({sender, control_id}).second;
}

void InMemoryControlLaneSeenStore::Forget(const std::string& sender, const std::string& control_id) {
  std::lock_guard lock(mutex_);
  seen_.erase({sender, control_id});
}

Roe<std::optional<RelayGrant>> InMemoryRelayGrantStore::Received(const std::string& recipient_account_id) {
  std::lock_guard lock(mutex_);
  const auto it = received_.find(recipient_account_id);
  return it == received_.end() ? std::optional<RelayGrant>() : std::optional<RelayGrant>(it->second);
}

Roe<void> InMemoryRelayGrantStore::PutReceived(const RelayGrant& grant) {
  std::lock_guard lock(mutex_);
  auto [it, added] = received_.try_emplace(grant.recipient_account_id, grant);
  if (!added && grant.issued_at > it->second.issued_at) {
    it->second = grant;
  }
  return {};
}

Roe<void> InMemoryRelayGrantStore::DropReceived(const std::string& recipient_account_id) {
  std::lock_guard lock(mutex_);
  received_.erase(recipient_account_id);
  return {};
}

Roe<std::vector<RelayGrant>> InMemoryRelayGrantStore::AllReceived() {
  std::lock_guard lock(mutex_);
  std::vector<RelayGrant> all;
  for (const auto& [grantor, grant] : received_) {
    all.push_back(grant);
  }
  return all;
}

Roe<std::optional<IRelayGrantStore::Issued>> InMemoryRelayGrantStore::IssuedTo(const std::string& sender_account_id) {
  std::lock_guard lock(mutex_);
  const auto it = issued_.find(sender_account_id);
  return it == issued_.end() ? std::optional<Issued>() : std::optional<Issued>(it->second);
}

Roe<void> InMemoryRelayGrantStore::PutIssued(const Issued& issued) {
  std::lock_guard lock(mutex_);
  issued_[issued.grant.sender_account_id] = issued;
  return {};
}

Roe<void> InMemoryRelayGrantStore::DropIssued(const std::string& sender_account_id) {
  std::lock_guard lock(mutex_);
  issued_.erase(sender_account_id);
  return {};
}

} // namespace pbr
