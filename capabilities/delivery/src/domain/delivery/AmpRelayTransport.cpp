#include "domain/delivery/AmpRelayTransport.h"

#include "foundation/error/AppError.h"
#include "amp/L3/ChannelPolicy.h"
#include "amp/L3/ChannelSession.h"

#include <future>
#include <memory>
#include <utility>
#include "common/ValueJson.h"
#include "mesh/shared/AmpParkUntil.h"

namespace pbr {

namespace {

using Clock = std::chrono::steady_clock;

constexpr std::string_view kP2pPart = "/p2p/";

int64_t SteadyDeadlineMs(const Clock::time_point deadline) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(deadline.time_since_epoch()).count();
}

std::chrono::milliseconds Remaining(const Clock::time_point deadline) {
  const auto now = Clock::now();
  return now >= deadline ? std::chrono::milliseconds(1)
                         : std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
}

/** Each hint ending in `/p2p/<peer_id>`: one without a `/p2p/` part gets it, one naming another PeerId is dropped. */
std::vector<std::string> HintsFor(const std::string& peer_id, std::vector<std::string> hints) {
  std::vector<std::string> out;
  for (std::string& hint : hints) {
    const size_t at = hint.rfind(kP2pPart);
    if (at == std::string::npos) {
      out.push_back(hint + std::string(kP2pPart) + peer_id);
    } else if (hint.compare(at + kP2pPart.size(), std::string::npos, peer_id) == 0) {
      out.push_back(std::move(hint));
    }
  }
  return out;
}

Error NoAnswer(const Err::Network code, const std::string& why) {
  return AppError::Network(code, "Relay over Amp: " + why);
}

} // namespace

Roe<RelayAnswer> ReadRelayAmpAnswer(const std::string& frame) {
  auto root = TryParseObject(frame);
  if (!root) {
    return Error("Relay over Amp: the answer is not a JSON object");
  }
  const auto status = root->getIf<int64_t>("status");
  if (!status || *status < 100 || *status > 599) {
    return Error("Relay over Amp: the answer has no status");
  }
  Object body;
  if (const Object* given = root->getObject("body")) {
    body = *given;
  }
  if (auto code = root->getString("code"); code && !body.contains("code")) {
    body.set("code", *code);
  }
  return RelayAnswer{.status = static_cast<long>(*status), .body = DumpJson(body)};
}

AmpRelayTransport::AmpRelayTransport(mesh::IChatPeerLinks& links, std::string relay_peer_id,
                                     std::vector<std::string> hints, IoPump io_pump, IoPost post_io, IoAfter post_after)
    : links_(links),
      relay_peer_id_(std::move(relay_peer_id)),
      hints_(HintsFor(relay_peer_id_, std::move(hints))),
      io_pump_(std::move(io_pump)),
      post_io_(std::move(post_io)),
      post_after_(std::move(post_after)) {}

void AmpRelayTransport::RegisterHintsOnce() {
  std::call_once(hints_registered_, [this] {
    if (!hints_.empty()) {
      (void)links_.RegisterEndpoints(relay_peer_id_, hints_);
    }
  });
}

Roe<RelayAnswer> AmpRelayTransport::Call(const std::string_view op, const Object& body) {
  if (relay_peer_id_.empty()) {
    return AppError::Config(Err::Config::MissingKey, "Relay over Amp: no PeerId");
  }
  Object request;
  request.set("op", std::string(op));
  request.set("body", body);
  const std::string request_json = DumpJson(request);
  if (request_json.size() > kMaxRelayAmpMessageBytes) {
    return AppError::Network(Err::Network::HttpRejected, "Relay over Amp: the request is over 256 KiB");
  }
  RegisterHintsOnce();

  const auto deadline = Clock::now() + answer_timeout_;
  const auto read_timeout = Remaining(deadline);
  auto settled = std::make_shared<std::atomic<bool>>(false);
  auto promise = std::make_shared<std::promise<Roe<std::string>>>();
  auto future = promise->get_future();
  auto session_holder = std::make_shared<std::shared_ptr<pp::amp::ChannelSession>>();
  // Once, whichever comes first: the answer, a failure or the deadline; the channel closes with it.
  auto finish = std::make_shared<std::function<void(Roe<std::string>)>>(
      [settled, promise, session_holder](Roe<std::string> value) {
        if (settled->exchange(true, std::memory_order_acq_rel)) {
          return;
        }
        if (*session_holder) {
          (*session_holder)->Close();
        }
        promise->set_value(std::move(value));
      });

  const std::string peer = relay_peer_id_;
  // The callbacks may run after a timed-out Call returned: they hold the links (the mesh's, which outlive any call)
  // and copies of the io hooks, never this transport.
  mesh::IChatPeerLinks* links = &links_;
  const IoPump io_pump = io_pump_;
  const IoPost post_io = post_io_;
  const IoAfter post_after = post_after_;
  links->EnsureAssociation(peer, [links, io_pump, post_io, post_after, peer, request_json, finish, settled,
                                  session_holder, deadline, read_timeout](mesh::IChatPeerLinks::LinkRoe link) {
    if (!link) {
      (*finish)(NoAnswer(Err::Network::Unreachable, "no link: " + link.error().message));
      return;
    }
    links->OpenChannel(
        peer, kRpcRelayProtocolId, pp::amp::ControlJsonChannelPolicy(read_timeout),
        [links, io_pump, post_io, post_after, peer, request_json, finish, settled, session_holder, deadline,
         read_timeout](mesh::IChatPeerLinks::ChannelRoe channel) {
          if (!channel) {
            (*finish)(NoAnswer(Err::Network::Unreachable, "no channel: " + channel.error().message));
            return;
          }
          const uint32_t channel_id = *channel;
          links->WhenChannelOpen(
              peer, channel_id, SteadyDeadlineMs(deadline),
              [links, io_pump, post_io, post_after, peer, channel_id, request_json, finish, settled, session_holder,
               deadline, read_timeout](const bool open) {
                if (!open) {
                  (*finish)(NoAnswer(Err::Network::Unreachable, "the channel did not open"));
                  return;
                }
                *session_holder = links->BindChannel(
                    peer, channel_id, pp::amp::ControlJsonChannelPolicy(read_timeout),
                    [finish](Roe<std::vector<uint8_t>> frame) {
                      if (!frame) {
                        (*finish)(NoAnswer(Err::Network::Unreachable, "the channel closed before an answer"));
                      } else {
                        (*finish)(std::string(frame->begin(), frame->end()));
                      }
                      return false; // one answer per channel
                    });
                if (!*session_holder ||
                    !(*session_holder)
                         ->EnqueueOutbound(std::vector<uint8_t>(request_json.begin(), request_json.end()))) {
                  (*finish)(NoAnswer(Err::Network::Unreachable, "the request could not be sent"));
                  return;
                }
                mesh::AmpScheduleUntilSettled(
                    post_io, io_pump, settled, deadline,
                    [finish]() { (*finish)(NoAnswer(Err::Network::Timeout, "no answer in time")); }, post_after);
              });
        });
  });

  mesh::AmpParkUntil([&] { return future.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready; },
                     deadline, io_pump_);
  if (future.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
    (*finish)(NoAnswer(Err::Network::Timeout, "no answer in time"));
  }
  auto frame = future.get();
  if (!frame) {
    return frame.error();
  }
  return ReadRelayAmpAnswer(*frame);
}

} // namespace pbr
