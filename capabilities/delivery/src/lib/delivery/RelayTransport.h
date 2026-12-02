#pragma once

#include "common/Error.h"
#include "common/ValueJson.h"

#include <string>
#include <string_view>
#include "common/PbrCompat.h"

namespace pbr {

/** The relay calls' names (pp-specs contracts/relay/AMP.md § Frames): an op over Amp, a path over HTTPS. */
namespace relay_op {
inline constexpr std::string_view kSend = "send";
inline constexpr std::string_view kPollInbox = "poll_inbox";
inline constexpr std::string_view kAckInbox = "ack_inbox";
inline constexpr std::string_view kClearInbox = "clear_inbox";
inline constexpr std::string_view kStreamHistory = "stream_history";
/** Unsigned: the relay's id and certificate (`GET /v1/relay-identity` over HTTPS). */
inline constexpr std::string_view kRelayIdentity = "relay_identity";
} // namespace relay_op

/**
 * A relay's answer to one call: its status and its JSON body as text, with the refusal's `code` in the body as over
 * HTTPS (pp-specs contracts/relay/PROTOCOL.md § Refusals; one table for both bindings).
 */
struct RelayAnswer {
  long status = 0;
  std::string body;
};

/**
 * How a relay's calls reach it: HTTPS (HttpRelayTransport) or Amp's `/pp/rpc/relay/1.0.0` (node-relay NR002). A call
 * is its op and the HTTPS request's JSON body, already signed: the same bytes on both bindings (AMP.md § Frames).
 * Blocking: worker threads only.
 */
class IRelayTransport {
public:
  virtual ~IRelayTransport() = default;
  /**
   * The relay's answer, whatever its status; an error when there is none (no relay configured, unreachable, timed
   * out, an op this binding does not carry).
   */
  virtual Roe<RelayAnswer> Call(std::string_view op, const Object& body) = 0;
};

} // namespace pbr
