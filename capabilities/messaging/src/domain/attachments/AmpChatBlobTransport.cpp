#include "domain/attachments/AmpChatBlobTransport.h"

#include "lib/people/DevicePeerId.h"
#include "lib/delivery/PeerRequestAuth.h"

#include "mesh/l4/shared/InboundReply.h"

#include "foundation/crypto/CryptoConstants.h"
#include "lib/content/CasLibrary.h"
#include "lib/messaging/ChatBlobResponder.h"
#include "domain/attachments/AttachmentContent.h"
#include "common/chat/MessagingJson.h"
#include "foundation/error/AppError.h"
#include "mesh/l4/shared/ProductChannelPolicies.h"
#include "amp/L3/ChannelSession.h"
#include "amp/link/LinkIdentity.h"

#include <atomic>
#include <chrono>
#include <future>
#include <mutex>
#include <optional>
#include <sodium.h>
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
constexpr auto kChatBlobOperationTimeout = std::chrono::milliseconds(15000);

std::vector<uint8_t> JsonToBody(const std::string& json_utf8) {
  return std::vector<uint8_t>(json_utf8.begin(), json_utf8.end());
}

void RunWorker(const AmpChatBlobTransport::WorkerPost& post_worker, std::function<void()> task) {
  if (post_worker) {
    post_worker(std::move(task));
  } else {
    task();
  }
}

int64_t SteadyDeadlineMs(const Clock::time_point deadline) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(deadline.time_since_epoch()).count();
}

std::chrono::milliseconds RemainingTimeout(const Clock::time_point deadline) {
  const auto now = Clock::now();
  if (now >= deadline) {
    return std::chrono::milliseconds(1);
  }
  return std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
}

Roe<std::vector<uint8_t>> ParseFetchResponseBody(const std::vector<uint8_t>& body) {
  if (body.empty()) {
    return Error("Empty chat-blob fetch response");
  }
  if (body.front() == '{') {
    const std::string json_utf8(body.begin(), body.end());
    auto root = TryParseObject(json_utf8);
    if (root && root->contains("ok")) {
      if (root->getIf<bool>("ok").value_or(false)) {
        return Error("Unexpected chat-blob ack on fetch");
      }
      if (IsUpdateNeededRefusal(*root)) {
        return Error("chat-blob: the peer's app cannot read the request (update_needed)");
      }
      if (auto err = root->getString("error")) {
        return Error(*err);
      }
      return Error("Chat-blob fetch failed");
    }
  }
  return body;
}

Roe<void> ParsePushAckBody(const std::vector<uint8_t>& body) {
  if (body.empty()) {
    return Error("Empty chat-blob push ack");
  }
  const std::string json_utf8(body.begin(), body.end());
  auto root = TryParseObject(json_utf8);
  if (!root || !root->contains("ok")) {
    return Error("Invalid chat-blob push ack");
  }
  if (!root->getIf<bool>("ok").value_or(false)) {
    if (IsUpdateNeededRefusal(*root)) {
      return Error("chat-blob: the peer's app cannot read the request (update_needed)");
    }
    if (auto err = root->getString("error")) {
      return Error(*err);
    }
    return Error("Chat-blob push rejected");
  }
  return {};
}

/** The one refusal a peer sees (the reason is logged here, not told to the asker). */
constexpr const char* kChatBlobRefused = "Not available";

/** That refusal — or, for a request this app cannot read (PeerRequestAuth v2), `update_needed`. */
Object RefusalFor(const Error& error) {
  return AppError::IsNewerFormat(error) ? UpdateNeededRefusalToJson() : ChatBlobAckToJson(false, kChatBlobRefused);
}

/** Sign a peer request as this device's account, for this device's link (PeerRequestAuth). */
Roe<ChatBlobRequest> SignedForSend(ChatBlobRequest request, IdentityStore& identity, const std::string& peer_override) {
  auto local = identity.Get();
  if (!local) {
    return local.error();
  }
  auto peer_id = peer_override.empty() ? DevicePeerIdFromKey(local->public_key_b64) : Roe<std::string>(peer_override);
  if (!peer_id) {
    return peer_id.error();
  }
  if (auto signed_ok =
          PeerRequestAuth::Sign(request, local->account_id, *peer_id, util::NowUnixMs(),
                                [&identity](const std::vector<uint8_t>& bytes) { return identity.SignBytes(bytes); });
      !signed_ok) {
    return signed_ok.error();
  }
  return request;
}

} // namespace

struct AmpChatBlobTransport::Impl {
  Impl(IThreadStore& store_in, IdentityStore& identity_in, IPeerSigningKeyResolver& signing_keys_in)
      : store(store_in), identity(identity_in), signing_keys(signing_keys_in) {}

  IThreadStore& store;
  IdentityStore& identity;
  IPeerSigningKeyResolver& signing_keys;
  std::string profile_data_dir;
  ByteVector dek;
  mutable std::mutex content_mutex;
  std::shared_ptr<CasStore> content;
  std::shared_ptr<CasStore> CopyContent() const {
    std::lock_guard lock(content_mutex);
    return content;
  }
  mutable std::mutex dek_mutex;
  mutable std::mutex gate_mutex;
  ChatBlobPushGate push_gate;
  ChatBlobPushGate CopyPushGate() const {
    std::lock_guard lock(gate_mutex);
    return push_gate;
  }
  mesh::IChatPeerLinks* links = nullptr;
  IoPump io_pump;
  WorkerPost post_worker;
  IoPost post_io;
  std::atomic<bool> stopped{false};

  /** Guards protocol-handler raw Impl* past Stop — OWNERSHIP.md § Lifetime. */
  pp::Lifetime deferred;
  ByteVector CopyDek() const {
    std::lock_guard lock(dek_mutex);
    if (dek.size() != kDataEncryptionKeySize) {
      return {};
    }
    return dek;
  }

  void HandleInboundChannel(pp::amp::LinkHandle link, const std::string& remote_peer_id, const uint32_t channel_id) {
    if (stopped.load(std::memory_order_acquire) || !links || remote_peer_id.empty()) {
      return;
    }
    auto session_holder = std::make_shared<std::shared_ptr<pp::amp::ChannelSession>>();
    auto pending_push = std::make_shared<std::optional<ChatBlobRequest>>();
    // The client's whole operation deadline: a fetch reply (up to the blob cap) drains
    // outbound-only after Close, with nothing inbound to restart the read clock.
    auto policy = pp::amp::BulkChannelPolicy(/*read_once=*/false);
    policy.read_timeout = kChatBlobOperationTimeout;
    *session_holder = links->BindChannelOnLink(
        link, channel_id, policy,
        [this, session_holder, pending_push, remote_peer_id](Roe<std::vector<uint8_t>> frame) {
          auto session = *session_holder;
          if (!session || !frame || stopped.load(std::memory_order_acquire)) {
            return false;
          }
          auto body = std::move(*frame);

          if (!pending_push->has_value()) {
            const std::string json_utf8(body.begin(), body.end());
            auto root = TryParseObject(json_utf8);
            if (!root) {
              session->Close();
              return false;
            }
            auto request = ChatBlobRequestFromJson(*root);
            if (!request) {
              session->Close();
              return false;
            }
            if (request->op == ChatBlobOp::Push) {
              *pending_push = *request;
              return true;
            }

            // Keep the channel open for the worker (InboundReply.h); `reply` closes it.
            auto reply = mesh::MakeInboundReply(session, post_io);
            RunWorker(post_worker, [this, reply, request = *request, remote_peer_id]() mutable {
              if (stopped.load(std::memory_order_acquire)) {
                reply->Close();
                return;
              }
              auto local_identity = identity.Get();
              if (!local_identity) {
                reply->Close();
                return;
              }
              const ByteVector dek_copy = CopyDek();
              const std::shared_ptr<CasStore> cas = CopyContent();
              ChatBlobContentSource content;
              if (!dek_copy.empty() && cas) {
                content.private_plaintext = [&](const std::vector<uint8_t>& content_hash) {
                  return LoadAttachmentPlaintext(*cas, content_hash, dek_copy);
                };
              }
              if (cas) {
                content.pinned_public = [&](const ByteVector& content_id) {
                  return LoadPinnedPublicCasBytes(*cas, content_id);
                };
              }
              const ChatBlobRequester requester{remote_peer_id, &signing_keys, util::NowUnixMs()};
              auto ciphertext = ChatBlobResponder::ServeFetch(store, request, local_identity->account_id,
                                                              profile_data_dir, content, requester);
              if (ciphertext) {
                reply->Send(std::move(*ciphertext));
              } else {
                // One answer to the peer whatever the reason (no existence oracle); the reason stays here.
                logging::getLogger("AmpChatBlobTransport").info << "chat-blob fetch refused: "
                                                                << ciphertext.error().message;
                const std::string ack_json = DumpJson(RefusalFor(ciphertext.error()));
                reply->Send(JsonToBody(ack_json));
              }
              reply->Close();
            });
            return true;
          }

          const ChatBlobRequest request = **pending_push;
          pending_push->reset();
          auto reply = mesh::MakeInboundReply(session, post_io);
          RunWorker(post_worker, [this, reply, request, remote_peer_id, ciphertext = std::move(body)]() mutable {
            if (stopped.load(std::memory_order_acquire)) {
              reply->Close();
              return;
            }
            auto local_identity = identity.Get();
            if (!local_identity) {
              const std::string ack_json = DumpJson(ChatBlobAckToJson(false, kChatBlobRefused));
              reply->Send(JsonToBody(ack_json));
              reply->Close();
              return;
            }
            const ChatBlobRequester requester{remote_peer_id, &signing_keys, util::NowUnixMs()};
            auto pushed = ChatBlobResponder::ServePush(store, request, local_identity->account_id, profile_data_dir,
                                                       ciphertext, requester, CopyPushGate());
            if (!pushed) {
              logging::getLogger("AmpChatBlobTransport").info << "chat-blob push refused: " << pushed.error().message;
            }
            const std::string ack_json =
                pushed ? DumpJson(ChatBlobAckToJson(true)) : DumpJson(RefusalFor(pushed.error()));
            reply->Send(JsonToBody(ack_json));
            reply->Close();
          });
          return true;
        });
  }
};

AmpChatBlobTransport::AmpChatBlobTransport(mesh::IChatPeerLinks& links, IoPump io_pump, IThreadStore& store,
                                           IdentityStore& identity, IPeerSigningKeyResolver& signing_keys,
                                           WorkerPost post_worker, IoPost post_io, IoAfter post_after)
    : impl_(std::make_unique<Impl>(store, identity, signing_keys)),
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

AmpChatBlobTransport::~AmpChatBlobTransport() {
  Stop();
}

void AmpChatBlobTransport::SetProfileDataDir(std::string profile_data_dir) {
  impl_->profile_data_dir = std::move(profile_data_dir);
}

void AmpChatBlobTransport::SetPushGate(std::function<bool(const std::string&, uint64_t)> gate) {
  std::lock_guard lock(impl_->gate_mutex);
  impl_->push_gate = std::move(gate);
}

void AmpChatBlobTransport::SetContent(std::shared_ptr<CasStore> content) {
  std::lock_guard lock(impl_->content_mutex);
  impl_->content = std::move(content);
}

Roe<void> AmpChatBlobTransport::SetDek(ByteVector dek) {
  if (dek.size() != kDataEncryptionKeySize) {
    return Error("Invalid DEK size");
  }
  std::lock_guard lock(impl_->dek_mutex);
  if (!impl_->dek.empty()) {
    sodium_memzero(impl_->dek.data(), impl_->dek.size());
  }
  impl_->dek = std::move(dek);
  return {};
}

void AmpChatBlobTransport::ClearDek() {
  std::lock_guard lock(impl_->dek_mutex);
  if (!impl_->dek.empty()) {
    sodium_memzero(impl_->dek.data(), impl_->dek.size());
    impl_->dek.clear();
  }
}

void AmpChatBlobTransport::Start() {
  if (started_) {
    return;
  }
  started_ = true;
  impl_->stopped.store(false, std::memory_order_release);
  links_.SetProtocolHandler(
      kChatBlobProtocolId,
      impl_->deferred.Bind([impl = impl_.get()](pp::amp::LinkHandle handle, const std::string& remote_peer_id,
                                                const uint32_t channel_id) {
        impl->HandleInboundChannel(handle, remote_peer_id, channel_id);
      }));
}

void AmpChatBlobTransport::Stop() {
  // Idempotent: the destructor Stops again, possibly after MeshHost::Stop freed the runtime.
  if (!started_) {
    return;
  }
  started_ = false;
  impl_->stopped.store(true, std::memory_order_release);
  links_.RemoveProtocolHandler(kChatBlobProtocolId);
  impl_->deferred.Invalidate();
}

bool AmpChatBlobTransport::IsPeerReachable(const std::string& peer_identity_value) const {
  // What the io lane published (the live state on the lane): the send path never waits for its turn (#816).
  return links_.PublishedIsReachable(peer_identity_value) ||
         links_.PublishedLinkSnapshot(peer_identity_value).has_endpoint ||
         links_.PublishedIsConnected(peer_identity_value);
}

void AmpChatBlobTransport::FetchChatBlobAsync(const ChatBlobRequest& request,
                                              std::function<void(Roe<std::vector<uint8_t>>)> on_done) {
  auto settled = std::make_shared<std::atomic<bool>>(false);
  auto finish_once = std::make_shared<std::function<void(Roe<std::vector<uint8_t>>)>>();
  *finish_once = [on_done = std::move(on_done), settled](Roe<std::vector<uint8_t>> value) {
    if (settled->exchange(true, std::memory_order_acq_rel)) {
      return;
    }
    if (on_done) {
      on_done(std::move(value));
    }
  };

  if (!started_) {
    (*finish_once)(Error("amp chat-blob service not started"));
    return;
  }
  if (!IsPeerReachable(request.peer_identity_value)) {
    (*finish_once)(Error("Peer-direct endpoint not registered"));
    return;
  }

  const auto deadline = Clock::now() + kChatBlobOperationTimeout;
  auto session_holder = std::make_shared<std::shared_ptr<pp::amp::ChannelSession>>();

  // Every completion below runs on the io lane (a frame, a timeout, an open that failed): the caller's continuation goes
  // to a worker, never runs there. It may fetch from the relay's CDN or decrypt the whole file (#816).
  auto finish = [finish_once, session_holder, post_worker = post_worker_](Roe<std::vector<uint8_t>> value) {
    if (*session_holder) {
      (*session_holder)->Close();
    }
    RunWorker(post_worker, [finish_once, value = std::make_shared<Roe<std::vector<uint8_t>>>(
                                             std::move(value))]() mutable { (*finish_once)(std::move(*value)); });
  };

  const std::string peer_key = request.peer_identity_value;
  auto signed_request = SignedForSend(request, impl_->identity, local_peer_id_override_);
  if (!signed_request) {
    finish(signed_request.error());
    return;
  }
  const std::string request_json = DumpJson(ChatBlobRequestToJson(*signed_request));
  const auto read_timeout = RemainingTimeout(deadline);

  links_.EnsureAssociation(peer_key, [this, peer_key, request_json, finish, settled, session_holder, deadline,
                                      read_timeout](mesh::IChatPeerLinks::LinkRoe assoc) mutable {
    if (!assoc) {
      finish(Error(assoc.error().message));
      return;
    }
    links_.OpenChannel(peer_key, kChatBlobProtocolId, pp::amp::BulkChannelPolicy(/*read_once=*/true),
                       [this, peer_key, request_json, finish, settled, session_holder, deadline,
                        read_timeout](mesh::IChatPeerLinks::ChannelRoe channel) mutable {
                         if (!channel) {
                           finish(Error(channel.error().message));
                           return;
                         }
                         if (impl_->stopped.load(std::memory_order_acquire)) {
                           finish(Error("amp chat-blob service stopped"));
                           return;
                         }
                         const uint32_t channel_id = *channel;
                         links_.WhenChannelOpen(
                             peer_key, channel_id, SteadyDeadlineMs(deadline),
                             [this, peer_key, channel_id, request_json, finish, settled, session_holder, deadline,
                              read_timeout](bool open) mutable {
                               if (impl_->stopped.load(std::memory_order_acquire)) {
                                 finish(Error("amp chat-blob service stopped"));
                                 return;
                               }
                               if (!open) {
                                 finish(Error("amp chat-blob: channel open failed"));
                                 return;
                               }

                               auto policy = pp::amp::BulkChannelPolicy(/*read_once=*/true);
                               policy.read_timeout = read_timeout;
                               *session_holder = links_.BindChannel(
                                   peer_key, channel_id, std::move(policy), [finish](Roe<std::vector<uint8_t>> frame) {
                                     if (!frame) {
                                       finish(Error("Failed to read chat-blob response"));
                                       return false;
                                     }
                                     finish(ParseFetchResponseBody(*frame));
                                     return false;
                                   });
                               if (!*session_holder) {
                                 finish(Error("amp chat-blob: channel open failed"));
                                 return;
                               }

                               if (!(*session_holder)->EnqueueOutbound(JsonToBody(request_json))) {
                                 finish(Error("Failed to send chat-blob request"));
                                 return;
                               }

                               mesh::AmpScheduleUntilSettled(
                                   post_io_, io_pump_, settled, deadline,
                                   [finish]() { finish(Error("amp chat-blob fetch timed out")); }, post_after_);
                             });
                       });
  });
}

Roe<std::vector<uint8_t>> AmpChatBlobTransport::FetchChatBlob(const ChatBlobRequest& request) {
  auto result_promise = std::make_shared<std::promise<Roe<std::vector<uint8_t>>>>();
  auto result_future = result_promise->get_future();
  const auto deadline = Clock::now() + kChatBlobOperationTimeout;
  FetchChatBlobAsync(request, [result_promise](Roe<std::vector<uint8_t>> value) {
    try {
      result_promise->set_value(std::move(value));
    } catch (const std::future_error&) {
    }
  });
  mesh::AmpParkUntil([&] { return result_future.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready; },
                     deadline, io_pump_);
  if (result_future.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
    return Error("amp chat-blob fetch timed out");
  }
  return result_future.get();
}

void AmpChatBlobTransport::PushChatBlobAsync(const ChatBlobRequest& request, const std::vector<uint8_t>& ciphertext,
                                             std::function<void(Roe<void>)> on_done) {
  auto settled = std::make_shared<std::atomic<bool>>(false);
  auto finish_once = std::make_shared<std::function<void(Roe<void>)>>();
  *finish_once = [on_done = std::move(on_done), settled](Roe<void> value) {
    if (settled->exchange(true, std::memory_order_acq_rel)) {
      return;
    }
    if (on_done) {
      on_done(std::move(value));
    }
  };

  if (!started_) {
    (*finish_once)(Error("amp chat-blob service not started"));
    return;
  }
  if (!IsPeerReachable(request.peer_identity_value)) {
    (*finish_once)(Error("Peer-direct endpoint not registered"));
    return;
  }
  if (ciphertext.empty()) {
    (*finish_once)(Error("Empty chat-blob push body"));
    return;
  }

  const auto deadline = Clock::now() + kChatBlobOperationTimeout;
  auto session_holder = std::make_shared<std::shared_ptr<pp::amp::ChannelSession>>();

  auto finish = [finish_once, session_holder](Roe<void> value) {
    if (*session_holder) {
      (*session_holder)->Close();
    }
    (*finish_once)(std::move(value));
  };

  const std::string peer_key = request.peer_identity_value;
  auto signed_request = SignedForSend(request, impl_->identity, local_peer_id_override_);
  if (!signed_request) {
    finish(signed_request.error());
    return;
  }
  const std::string request_json = DumpJson(ChatBlobRequestToJson(*signed_request));
  const auto read_timeout = RemainingTimeout(deadline);

  links_.EnsureAssociation(peer_key, [this, peer_key, request_json, ciphertext, finish, settled, session_holder,
                                      deadline, read_timeout](mesh::IChatPeerLinks::LinkRoe assoc) mutable {
    if (!assoc) {
      finish(Error(assoc.error().message));
      return;
    }
    links_.OpenChannel(peer_key, kChatBlobProtocolId, pp::amp::BulkChannelPolicy(/*read_once=*/true),
                       [this, peer_key, request_json, ciphertext, finish, settled, session_holder, deadline,
                        read_timeout](mesh::IChatPeerLinks::ChannelRoe channel) mutable {
                         if (!channel) {
                           finish(Error(channel.error().message));
                           return;
                         }
                         if (impl_->stopped.load(std::memory_order_acquire)) {
                           finish(Error("amp chat-blob service stopped"));
                           return;
                         }
                         const uint32_t channel_id = *channel;
                         links_.WhenChannelOpen(
                             peer_key, channel_id, SteadyDeadlineMs(deadline),
                             [this, peer_key, channel_id, request_json, ciphertext, finish, settled, session_holder,
                              deadline, read_timeout](bool open) mutable {
                               if (impl_->stopped.load(std::memory_order_acquire)) {
                                 finish(Error("amp chat-blob service stopped"));
                                 return;
                               }
                               if (!open) {
                                 finish(Error("amp chat-blob: channel open failed"));
                                 return;
                               }

                               auto policy = pp::amp::BulkChannelPolicy(/*read_once=*/true);
                               policy.read_timeout = read_timeout;
                               *session_holder = links_.BindChannel(peer_key, channel_id, std::move(policy),
                                                                    [finish](Roe<std::vector<uint8_t>> frame) {
                                                                      if (!frame) {
                                                                        finish(Error("Failed to read chat-blob ack"));
                                                                        return false;
                                                                      }
                                                                      finish(ParsePushAckBody(*frame));
                                                                      return false;
                                                                    });
                               if (!*session_holder) {
                                 finish(Error("amp chat-blob: channel open failed"));
                                 return;
                               }

                               if (!(*session_holder)->EnqueueOutbound(JsonToBody(request_json))) {
                                 finish(Error("Failed to send chat-blob request"));
                                 return;
                               }
                               if (!(*session_holder)->EnqueueOutbound(ciphertext)) {
                                 finish(Error("Failed to send chat-blob body"));
                                 return;
                               }

                               mesh::AmpScheduleUntilSettled(
                                   post_io_, io_pump_, settled, deadline,
                                   [finish]() { finish(Error("amp chat-blob push timed out")); }, post_after_);
                             });
                       });
  });
}

Roe<void> AmpChatBlobTransport::PushChatBlob(const ChatBlobRequest& request, const std::vector<uint8_t>& ciphertext) {
  auto result_promise = std::make_shared<std::promise<Roe<void>>>();
  auto result_future = result_promise->get_future();
  const auto deadline = Clock::now() + kChatBlobOperationTimeout;
  PushChatBlobAsync(request, ciphertext, [result_promise](Roe<void> value) {
    try {
      result_promise->set_value(std::move(value));
    } catch (const std::future_error&) {
    }
  });
  mesh::AmpParkUntil([&] { return result_future.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready; },
                     deadline, io_pump_);
  if (result_future.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
    return Error("amp chat-blob push timed out");
  }
  return result_future.get();
}

} // namespace pbr
