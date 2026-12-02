#pragma once

#include "lib/delivery/RelayTransport.h"
#include "mesh/host/MeshPorts.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <mutex>
#include <string>
#include <vector>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {

/** The relay protocol's Amp binding (pp-specs contracts/relay/AMP.md; node-relay NR002). */
inline constexpr const char kRpcRelayProtocolId[] = "/pp/rpc/relay/1.0.0";
/** One relay message at most (AMP.md § Limits: Amp's control-class channel limit). */
inline constexpr size_t kMaxRelayAmpMessageBytes = 256 * 1024;

/** `hints` as a relay is dialled: each ending in `/p2p/<peer_id>` (one without a `/p2p/` part gets it); others dropped. */
std::vector<std::string> RelayDialHints(const std::string& peer_id, std::vector<std::string> hints);

/**
 * A relay's answer frame (`{status, code?, body}`, AMP.md § Frames) as the transport hands it up: its status, and its
 * body with the refusal's `code` in it, as over HTTPS. Not a frame of that shape (a `{op}` frame, no status): refused.
 */
Roe<RelayAnswer> ReadRelayAmpAnswer(const std::string& frame);

/**
 * Relay calls over Amp: each call one channel to the relay's PeerId on `/pp/rpc/relay/1.0.0`, `{op, body}` out, and
 * the first frame back its answer (ReadRelayAmpAnswer); then the channel closes. The answer is awaited 8 s (AMP.md
 * § Limits); a request over 256 KiB is refused before it goes (final, as an HTTP 4xx).
 *
 * The relay is dialled at its PeerId over the plain links — a relay's operator sees addresses (privacy T4), so not the
 * disclosure-gated people links — at its address hints, registered on the first call: multiaddrs, each ending in
 * `/p2p/<the relay's PeerId>` (one without it gets it; one naming another PeerId is dropped). Amp authenticates the
 * PeerId it dials; the relay's certificate must certify it (AmpRelayIdentity) before calls are signed for it.
 *
 * Call blocks until the answer: a worker thread, never the io lane (it parks with `io_pump` when there is no
 * `post_io`). Errors: no answer is Err::Network Unreachable (no link, no channel) or Timeout.
 */
class AmpRelayTransport : public IRelayTransport {
public:
  using IoPump = std::function<void()>;
  using IoPost = std::function<void(std::function<void()>)>;
  using IoAfter = std::function<void(std::chrono::milliseconds, std::function<void()>)>;

  AmpRelayTransport(mesh::IChatPeerLinks& links, std::string relay_peer_id, std::vector<std::string> hints,
                    IoPump io_pump, IoPost post_io = {}, IoAfter post_after = {});
  Roe<RelayAnswer> Call(std::string_view op, const Object& body) override;

  /** The relay's PeerId: the link key, and the audience its certificate must certify. */
  const std::string& RelayPeerId() const { return relay_peer_id_; }
  /** The hints as dialled: each ending in the relay's `/p2p/` PeerId; others dropped. */
  const std::vector<std::string>& Hints() const { return hints_; }
  /** How long a call waits for its answer (8 s; tests shorten it). */
  void SetAnswerTimeoutForTest(std::chrono::milliseconds timeout) { answer_timeout_ = timeout; }

private:
  /** Registers the hints with the links once (none: the links' own knowledge of the PeerId). */
  void RegisterHintsOnce();

  mesh::IChatPeerLinks& links_;
  std::string relay_peer_id_;
  std::vector<std::string> hints_;
  IoPump io_pump_;
  IoPost post_io_;
  IoAfter post_after_;
  std::chrono::milliseconds answer_timeout_{8000};
  std::once_flag hints_registered_;
};

} // namespace pbr
