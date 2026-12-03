#include "lib/delivery/InboundCopy.h"

#include "core/people/types/DirectoryJson.h"
#include "common/MeshAlias.h"

namespace pbr {

CopyTo WhoseCopy(const RelayEnvelope& envelope, const LocalKeys& local_keys) {
  if (envelope.recipient_device.empty()) {
    return CopyTo::Account;
  }
  auto self = local_keys.device_peer_id ? local_keys.device_peer_id() : Roe<std::string>(Error("no device"));
  return self && *self == envelope.recipient_device ? CopyTo::ThisDevice : CopyTo::Sibling;
}

Roe<ByteVector> CopyKemPrivateKey(const RelayEnvelope& envelope, const LocalKeys& local_keys) {
  if (envelope.recipient_device.empty()) {
    return local_keys.kem_private_key();
  }
  if (!local_keys.device_kem_private_key) {
    return Error("No device KEM key");
  }
  return local_keys.device_kem_private_key();
}

DirectChatTarget InboundTargetFromEnvelope(const RelayEnvelope& envelope) {
  DirectChatTarget target;
  target.peer_identity_kind = ContactIdKindToString(mesh::ContactIdKind::Account);
  target.peer_identity_value = envelope.sender_contact_id;
  target.channel = envelope.route.channel;
  return target;
}

PeerSessionKey CopyTargetKey(const RelayEnvelope& envelope, const DirectChatTarget& sender,
                             const CryptoChannel channel) {
  PeerSessionKey key;
  key.peer_identity_kind = sender.peer_identity_kind;
  key.peer_identity_value = sender.peer_identity_value;
  key.channel = channel;
  if (!envelope.recipient_device.empty()) {
    key.peer_device = envelope.sender_device;
  }
  return key;
}

std::string CopyNumbering(const RelayEnvelope& envelope) {
  if (!envelope.recipient_device.empty()) {
    return envelope.sender_device;
  }
  if (envelope.route.kind == kRelayRouteDirect && envelope.route.channel == ThreadChannel::E2e) {
    return {};
  }
  return envelope.sender_device + "@account";
}

std::optional<std::string> RowDevice(const std::string& numbering) {
  return numbering.empty() ? std::nullopt : std::optional<std::string>(numbering);
}

} // namespace pbr
