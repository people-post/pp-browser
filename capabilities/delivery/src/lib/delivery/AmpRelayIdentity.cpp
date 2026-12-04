#include "lib/delivery/AmpRelayIdentity.h"

#include "core/error/AppError.h"
#include "core/net/RelayIdentity.h"

namespace pbr {

namespace {

Error Unavailable(const std::string& why) {
  return AppError::Network(Err::Network::RelayIdentityUnavailable,
                           std::string(kRelayIdentityUnavailable) + ": relay over Amp: " + why);
}

} // namespace

Roe<RelayCertificate> CheckAmpRelayIdentity(const std::string& answer_body, const std::string& peer_id,
                                            const RelayId& pinned, const int64_t now_ms) {
  auto identity = ParseRelayIdentity(answer_body);
  if (!identity) {
    return identity.error();
  }
  if (!pinned.empty() && identity->relay_id != pinned) {
    return Unavailable("it names another relay id than the one pinned");
  }
  const RelayCertificateCheck check =
      ReceiveRelayCertificateB64(identity->certificate_b64, pinned, now_ms, kRelayCertificateVersion2);
  if (!check.accepted()) {
    return check.ToError();
  }
  const RelayCertificate& certificate = *check.certificate;
  if (certificate.relay_id != identity->relay_id) {
    return Unavailable("its certificate is another relay's than the answer names");
  }
  if ((certificate.body.Bindings() & kRelayBindingAmp) == 0) {
    return Unavailable("its certificate does not say it serves Amp");
  }
  if (peer_id.empty() || certificate.audience_peer_id != peer_id) {
    return Unavailable("its certificate certifies another PeerId than the one dialled");
  }
  return certificate;
}

Roe<RelayCertificate> FetchAmpRelayIdentity(IRelayTransport& transport, const std::string& peer_id,
                                            const RelayId& pinned, const int64_t now_ms) {
  auto answer = transport.Call(relay_op::kRelayIdentity, Object{});
  if (!answer) {
    return answer.error(); // no answer: the transport's (Unreachable, Timeout), so "not reached" reads apart
  }
  if (answer->status < 200 || answer->status >= 300) {
    return Unavailable("answered " + std::to_string(answer->status));
  }
  return CheckAmpRelayIdentity(answer->body, peer_id, pinned, now_ms);
}

} // namespace pbr
