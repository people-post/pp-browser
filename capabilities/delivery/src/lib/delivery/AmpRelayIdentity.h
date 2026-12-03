#pragma once

#include "core/net/RelayTransport.h"
#include "core/net/certificate/RelayCertificate.h"

#include "core/crypto/RelayId.h"

#include <cstdint>
#include <string>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * A node relay's identity, asked over Amp (`relay_identity`, pp-specs contracts/relay/AMP.md; node-relay NR002) and
 * checked before anything is signed for it: the answer as `GET /v1/relay-identity`'s (ParseRelayIdentity), its
 * certificate read as a reader that knows the Amp binding does (version 1 or 2, ReceiveRelayCertificate) for `pinned`
 * (empty: a first use), naming the relay id the answer names, serving Amp (`bindings` bit 1), and certifying
 * `peer_id` — the PeerId the Amp session dialled and authenticated, so calls are signed for the relay we reach.
 *
 * Refused (nothing pinned, nothing signed): no answer, the transport's error (Err::Network Unreachable, Timeout); a
 * refused answer or any check that fails, Err::Network::RelayIdentityUnavailable; a certificate newer than this app
 * reads, AppError::NewerFormat. Blocks: a worker thread.
 */
Roe<RelayCertificate> FetchAmpRelayIdentity(IRelayTransport& transport, const std::string& peer_id,
                                            const RelayId& pinned, int64_t now_ms);

/** The checks after the answer: what FetchAmpRelayIdentity applies to a `relay_identity` answer's body. */
Roe<RelayCertificate> CheckAmpRelayIdentity(const std::string& answer_body, const std::string& peer_id,
                                            const RelayId& pinned, int64_t now_ms);

} // namespace pbr
