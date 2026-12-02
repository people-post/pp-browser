#include "lib/delivery/HttpRelayTransport.h"

#include "foundation/error/AppError.h"
#include "foundation/tls/RelayClientHeader.h"
#include "lib/net/HttpClient.h"

#include <array>
#include <utility>

namespace pbr {

namespace {

struct RelayPath {
  std::string_view op;
  std::string_view path;
};

constexpr std::array kPaths = {
    RelayPath{relay_op::kSend, "/v1/messages"},
    RelayPath{relay_op::kPollInbox, "/v1/inbox/poll"},
    RelayPath{relay_op::kAckInbox, "/v1/inbox/ack"},
    RelayPath{relay_op::kClearInbox, "/v1/inbox/clear"},
    RelayPath{relay_op::kStreamHistory, "/v1/streams/messages/query"},
};

} // namespace

HttpRelayTransport::HttpRelayTransport(std::string base_url, const bool public_only)
    : base_url_(std::move(base_url)), public_only_(public_only) {}

Roe<RelayAnswer> HttpRelayTransport::Call(const std::string_view op, const Object& body) {
  if (base_url_.empty()) {
    return AppError::Config(Err::Config::MissingKey, "Relay base_url not configured");
  }
  std::string_view path;
  for (const RelayPath& known : kPaths) {
    if (known.op == op) {
      path = known.path;
    }
  }
  if (path.empty()) {
    return Error("Relay call over HTTPS: no path for op " + std::string(op));
  }
  // B30: poll-specific fail-fast (serialized polls on cellular; global 30s starved Accept/MediaKey).
  // Other relay HTTP keeps default HttpTimeout{30}. Not an env knob.
  constexpr HttpTimeout kRelayPollTimeout{.total_s = 10, .connect_s = 5};
  const auto response = HttpClient::Post(
      base_url_ + std::string(path), DumpJson(body), WithRelayClientHeader({{"Content-Type", "application/json"}}),
      kMaxHttpClientBodyBytes, op == relay_op::kPollInbox ? kRelayPollTimeout : HttpTimeout{}, public_only_);
  if (!response) {
    return response.error();
  }
  return RelayAnswer{.status = response.value().status_code, .body = response.value().body};
}

} // namespace pbr
