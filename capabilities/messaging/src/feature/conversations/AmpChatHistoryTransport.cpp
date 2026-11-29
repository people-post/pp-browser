#include "feature/conversations/AmpChatHistoryTransport.h"

#include "lib/people/DevicePeerId.h"
#include "mesh/l4/shared/InboundReply.h"

#include "lib/messaging/ChatHistoryResponder.h"
#include "lib/delivery/PeerRequestAuth.h"
#include "common/Utilities.h"
#include "common/chat/MessagingJson.h"
#include "foundation/error/AppError.h"
#include "common/chat/MessagingLimits.h"
#include "amp/L3/ChannelPolicy.h"
#include "amp/L3/ChannelSession.h"
#include "amp/link/LinkIdentity.h"

#include <atomic>
#include <chrono>
#include <future>
#include <string>
#include <vector>
#include "common/ValueJson.h"
#include "common/PbrCompat.h"
#include "mesh/shared/AmpParkUntil.h"
#include "common/Lifetime.h"
#include "common/MeshAlias.h"

namespace pbr {

namespace {

using Clock = std::chrono::steady_clock;

std::vector<uint8_t> JsonToBody(const std::string& json_utf8) {
  return std::vector<uint8_t>(json_utf8.begin(), json_utf8.end());
}

int64_t SteadyDeadlineMs(const Clock::time_point deadline) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(deadline.time_since_epoch()).count();
}

void RunWorker(const AmpChatHistoryTransport::WorkerPost& post_worker, std::function<void()> task) {
  if (post_worker) {
    post_worker(std::move(task));
  } else {
    task();
  }
}

std::chrono::milliseconds RemainingTimeout(const Clock::time_point deadline) {
  const auto now = Clock::now();
  if (now >= deadline) {
    return std::chrono::milliseconds(1);
  }
  return std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
}

} // namespace

struct AmpChatHistoryTransport::Impl {
  Impl(IThreadStore& store_in, IdentityStore& identity_in, IPeerSessionStore& psk_store_in,
       IPeerSigningKeyResolver& signing_keys_in)
      : store(store_in), identity(identity_in), psk_store(psk_store_in), signing_keys(signing_keys_in) {}

  IThreadStore& store;
  IdentityStore& identity;
  IPeerSessionStore& psk_store;
  IPeerSigningKeyResolver& signing_keys;
  mesh::IChatPeerLinks* links = nullptr;
  IoPump io_pump;
  WorkerPost post_worker;
  IoPost post_io;
  std::atomic<bool> stopped{false};

  /** Guards protocol-handler raw Impl* past Stop — OWNERSHIP.md § Lifetime. */
  pp::Lifetime deferred;

  void ServeRequest(std::shared_ptr<mesh::InboundReply> reply, std::vector<uint8_t> body,
                    const std::string& remote_peer_id) {
    RunWorker(post_worker, [this, reply, remote_peer_id, body = std::move(body)]() mutable {
      if (stopped.load(std::memory_order_acquire)) {
        return;
      }
      const std::string json_utf8(body.begin(), body.end());
      auto root = TryParseObject(json_utf8);
      if (!root) {
        return;
      }
      auto request = ChatHistoryRequestFromJson(*root);
      if (!request) {
        return;
      }
      auto local_identity = identity.Get();
      if (!local_identity) {
        return;
      }
      const std::string& local_account_id = local_identity->account_id;
      auto local_device = DevicePeerIdFromKey(local_identity->public_key_b64);
      if (!local_device) {
        return;
      }
      auto response = ChatHistoryResponder::Serve(
          store, psk_store, *request, local_account_id, *local_device,
          [this](const std::vector<uint8_t>& bytes) { return identity.SignDeviceBytes(bytes); }, remote_peer_id,
          signing_keys, util::NowUnixMs());
      if (!response) {
        // A request this app cannot read (a newer auth version or critical extension) is told so; any other refusal
        // or failure gets no answer.
        if (AppError::IsNewerFormat(response.error())) {
          reply->Send(JsonToBody(DumpJson(UpdateNeededRefusalToJson())));
        }
        return;
      }
      const std::string response_json = DumpJson(ChatHistoryResponseToJson(*response));
      reply->Send(JsonToBody(response_json));
    });
  }

  void HandleInboundChannel(pp::amp::LinkHandle link, const std::string& remote_peer_id, const uint32_t channel_id) {
    if (stopped.load(std::memory_order_acquire) || !links || remote_peer_id.empty()) {
      return;
    }
    auto session_holder = std::make_shared<std::shared_ptr<pp::amp::ChannelSession>>();
    *session_holder = links->BindChannelOnLink(
        link, channel_id, mesh::InboundReplyPolicy(pp::amp::ControlJsonChannelPolicy()),
        [this, session_holder, remote_peer_id](Roe<std::vector<uint8_t>> frame) {
          auto session = *session_holder;
          if (!session || !frame || stopped.load(std::memory_order_acquire)) {
            return false;
          }
          // Keep the channel open for the worker's reply (InboundReply.h); `reply` closes it.
          ServeRequest(mesh::MakeInboundReply(session, post_io), std::move(*frame), remote_peer_id);
          return true;
        });
  }
};

AmpChatHistoryTransport::AmpChatHistoryTransport(mesh::IChatPeerLinks& links, IoPump io_pump, IThreadStore& store,
                                                 IdentityStore& identity, IPeerSessionStore& psk_store,
                                                 IPeerSigningKeyResolver& signing_keys, WorkerPost post_worker,
                                                 IoPost post_io, IoAfter post_after)
    : impl_(std::make_unique<Impl>(store, identity, psk_store, signing_keys)),
      links_(links),
      io_pump_(std::move(io_pump)),
      post_worker_(std::move(post_worker)),
      post_io_(std::move(post_io)),
      post_after_(std::move(post_after)) {
  impl_->links = &links_;
  impl_->io_pump = io_pump_;
  impl_->post_worker = post_worker_;
  impl_->post_io = post_io_;
}

AmpChatHistoryTransport::~AmpChatHistoryTransport() {
  Stop();
}

void AmpChatHistoryTransport::Start() {
  if (started_) {
    return;
  }
  started_ = true;
  impl_->stopped.store(false, std::memory_order_release);
  links_.SetProtocolHandler(
      kChatHistoryProtocolId,
      impl_->deferred.Bind([impl = impl_.get()](pp::amp::LinkHandle handle, const std::string& remote_peer_id,
                                                const uint32_t channel_id) {
        impl->HandleInboundChannel(handle, remote_peer_id, channel_id);
      }));
}

void AmpChatHistoryTransport::Stop() {
  // Idempotent: the destructor Stops again, possibly after MeshHost::Stop freed the runtime.
  if (!started_) {
    return;
  }
  started_ = false;
  impl_->stopped.store(true, std::memory_order_release);
  links_.RemoveProtocolHandler(kChatHistoryProtocolId);
  impl_->deferred.Invalidate();
}

void AmpChatHistoryTransport::RegisterPeerEndpoint(const std::string& peer_account_id, const std::string& multiaddr) {
  (void)links_.RegisterEndpoint(peer_account_id, multiaddr);
}

bool AmpChatHistoryTransport::IsPeerReachable(const std::string& peer_identity_value) const {
  // What the io lane published (the live state on the lane): the send path never waits for its turn (#816).
  return links_.PublishedIsReachable(peer_identity_value) ||
         links_.PublishedLinkSnapshot(peer_identity_value).has_endpoint;
}

void AmpChatHistoryTransport::FetchChatHistoryAsync(const ChatHistoryRequest& request,
                                                    std::function<void(Roe<ChatHistoryResponse>)> on_done) {
  auto settled = std::make_shared<std::atomic<bool>>(false);
  auto finish_once = std::make_shared<std::function<void(Roe<ChatHistoryResponse>)>>();
  *finish_once = [on_done = std::move(on_done), settled](Roe<ChatHistoryResponse> value) {
    if (settled->exchange(true, std::memory_order_acq_rel)) {
      return;
    }
    if (on_done) {
      on_done(std::move(value));
    }
  };

  if (!started_) {
    (*finish_once)(Error("amp chat-history service not started"));
    return;
  }
  if (!IsPeerReachable(request.peer_identity_value)) {
    (*finish_once)(Error("Peer-direct endpoint not registered"));
    return;
  }

  constexpr auto kFetchTimeout = std::chrono::milliseconds(8000);
  const auto deadline = Clock::now() + kFetchTimeout;
  auto session_holder = std::make_shared<std::shared_ptr<pp::amp::ChannelSession>>();
  auto finish = std::make_shared<std::function<void(Roe<std::string>)>>();
  // A frame, a timeout or a failed open completes on the io lane: the response (up to a page of 100 messages) is parsed
  // on a worker, and the caller's continuation runs there too (#816).
  *finish = [finish_once, session_holder, post_worker = post_worker_](Roe<std::string> value) {
    if (*session_holder) {
      (*session_holder)->Close();
    }
    RunWorker(post_worker, [finish_once, value = std::make_shared<Roe<std::string>>(std::move(value))]() {
      if (!*value) {
        (*finish_once)(value->error());
        return;
      }
      auto root = TryParseObject(**value);
      if (!root) {
        (*finish_once)(Error("Invalid chat-history response JSON"));
        return;
      }
      if (IsUpdateNeededRefusal(*root)) {
        (*finish_once)(Error("chat history: the peer's app cannot read the request (update_needed)"));
        return;
      }
      (*finish_once)(ChatHistoryResponseFromJson(*root));
    });
  };

  const std::string peer_key = request.peer_identity_value;
  auto local = impl_->identity.Get();
  if (!local) {
    (*finish)(local.error());
    return;
  }
  ChatHistoryRequest signed_request = request;
  auto peer_id = local_peer_id_override_.empty() ? DevicePeerIdFromKey(local->public_key_b64)
                                                 : Roe<std::string>(local_peer_id_override_);
  if (!peer_id) {
    (*finish)(peer_id.error());
    return;
  }
  if (auto signed_ok =
          PeerRequestAuth::Sign(signed_request, local->account_id, *peer_id, util::NowUnixMs(),
                                [this](const std::vector<uint8_t>& bytes) { return impl_->identity.SignBytes(bytes); });
      !signed_ok) {
    (*finish)(signed_ok.error());
    return;
  }
  const std::string request_json = DumpJson(ChatHistoryRequestToJson(signed_request));
  const auto read_timeout = RemainingTimeout(deadline);

  links_.EnsureAssociation(peer_key, [this, peer_key, request_json, finish, settled, session_holder, deadline,
                                      read_timeout](mesh::IChatPeerLinks::LinkRoe assoc) mutable {
    if (!assoc) {
      (*finish)(Error(assoc.error().message));
      return;
    }
    links_.OpenChannel(peer_key, kChatHistoryProtocolId, pp::amp::ControlJsonChannelPolicy(read_timeout),
                       [this, peer_key, request_json, finish, settled, session_holder, deadline,
                        read_timeout](mesh::IChatPeerLinks::ChannelRoe channel) mutable {
                         if (!channel) {
                           (*finish)(Error(channel.error().message));
                           return;
                         }
                         if (impl_->stopped.load(std::memory_order_acquire)) {
                           (*finish)(Error("amp chat-history service stopped"));
                           return;
                         }
                         const uint32_t channel_id = *channel;
                         links_.WhenChannelOpen(
                             peer_key, channel_id, SteadyDeadlineMs(deadline),
                             [this, peer_key, channel_id, request_json, finish, settled, session_holder, deadline,
                              read_timeout](bool open) mutable {
                               if (impl_->stopped.load(std::memory_order_acquire)) {
                                 (*finish)(Error("amp chat-history service stopped"));
                                 return;
                               }
                               if (!open) {
                                 (*finish)(Error("amp chat-history: channel open failed"));
                                 return;
                               }

                               *session_holder = links_.BindChannel(
                                   peer_key, channel_id, pp::amp::ControlJsonChannelPolicy(read_timeout),
                                   [finish](Roe<std::vector<uint8_t>> frame) {
                                     if (!frame) {
                                       (*finish)(Error("Failed to read chat-history response"));
                                       return false;
                                     }
                                     (*finish)(std::string(frame->begin(), frame->end()));
                                     return false;
                                   });
                               if (!*session_holder) {
                                 (*finish)(Error("amp chat-history: channel open failed"));
                                 return;
                               }

                               if (!(*session_holder)->EnqueueOutbound(JsonToBody(request_json))) {
                                 (*finish)(Error("Failed to send chat-history request"));
                                 return;
                               }

                               mesh::AmpScheduleUntilSettled(
                                   post_io_, io_pump_, settled, deadline,
                                   [finish]() { (*finish)(Error("amp chat-history fetch timed out")); }, post_after_);
                             });
                       });
  });
}

Roe<ChatHistoryResponse> AmpChatHistoryTransport::FetchChatHistory(const ChatHistoryRequest& request) {
  auto result_promise = std::make_shared<std::promise<Roe<ChatHistoryResponse>>>();
  auto result_future = result_promise->get_future();
  constexpr auto kFetchTimeout = std::chrono::milliseconds(8000);
  const auto deadline = Clock::now() + kFetchTimeout;

  FetchChatHistoryAsync(request, [result_promise](Roe<ChatHistoryResponse> value) {
    try {
      result_promise->set_value(std::move(value));
    } catch (const std::future_error&) {
    }
  });

  mesh::AmpParkUntil([&] { return result_future.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready; },
                     deadline, io_pump_);
  if (result_future.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
    return Error("amp chat-history fetch timed out");
  }
  return result_future.get();
}

} // namespace pbr
