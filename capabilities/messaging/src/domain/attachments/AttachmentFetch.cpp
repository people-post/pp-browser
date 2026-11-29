#include "domain/attachments/AttachmentFetch.h"

#include "common/chat/MessagingLimits.h"
#include "lib/content/SealedContent.h"
#include "foundation/crypto/AttachmentContentHash.h"
#include "foundation/error/AppError.h"
#include "lib/messaging/AttachmentCache.h"
#include "domain/attachments/ChatBlobRequest.h"
#include "common/Logger.h"
#include "common/runtime/AppRuntime.h"
#include "common/PbrCompat.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <thread>

namespace pbr {

namespace {

RelayFileFetchOptions RelayFileOptions(const AttachmentFetchContext& context) {
  return RelayFileFetchOptions{.profile_data_dir = context.profile_data_dir,
                               .progress = context.progress,
                               .allow_local_for_test = context.allow_local_cdn_for_test};
}

void NoteSource(const AttachmentFetchContext& context, const AttachmentFetchSource source) {
  if (context.source) {
    context.source->store(source);
  }
}

void FetchAttachmentCiphertextFromPeerAsync(const ContentRef& fields, const AttachmentFetchContext& context,
                                            std::function<void(Roe<std::vector<uint8_t>>)> on_done) {
  auto finish = [on_done = std::move(on_done)](Roe<std::vector<uint8_t>> value) {
    if (on_done) {
      on_done(std::move(value));
    }
  };
  if (!context.peer_client || !context.store || !context.contacts || !context.identity || context.thread_id.empty()) {
    finish(Error("Peer blob client not configured"));
    return;
  }
  auto thread = context.store->GetThread(context.thread_id);
  if (!thread || !*thread) {
    finish(Error("Thread not found"));
    return;
  }
  auto request = BuildChatBlobRequest(**thread, *context.contacts, *context.identity, ChatBlobOp::Fetch,
                                      context.thread_id, fields.content_hash);
  if (!request) {
    finish(request.error());
    return;
  }
  if (!context.peer_client->IsPeerReachable(request->peer_identity_value)) {
    finish(Error("Peer-direct endpoint not registered"));
    return;
  }
  context.peer_client->FetchChatBlobAsync(*request, std::move(finish));
}

} // namespace

Error AttachmentFetchNotReadyError() {
  return AppError::Network(Err::Network::Unreachable, "Attachment fetch: the app is not running");
}

bool IsAttachmentFetchNotReady(const Error& error) {
  const Error not_ready = AttachmentFetchNotReadyError();
  return error.category == not_ready.category && error.code == not_ready.code && error.message == not_ready.message;
}

bool CanFetchAttachment(const ContentRef& fields, const AttachmentFetchContext& context) {
  if (!fields.url.empty()) {
    return true;
  }
  if (!context.profile_data_dir.empty() && !context.thread_id.empty() &&
      fields.content_hash.size() == kAttachmentContentHashSize &&
      AttachmentPendingCiphertextExists(context.profile_data_dir, context.thread_id, fields.content_hash)) {
    return true;
  }
  if (context.peer_client && context.store && !context.thread_id.empty()) {
    return true;
  }
  return false;
}

void FetchAttachmentCiphertextAsync(const ContentRef& fields, const AttachmentFetchContext& context,
                                    std::function<void(Roe<std::vector<uint8_t>>)> on_done) {
  auto finish = [on_done = std::move(on_done)](Roe<std::vector<uint8_t>> value) {
    if (on_done) {
      on_done(std::move(value));
    }
  };

  if (fields.content_hash.size() == kAttachmentContentHashSize && !context.profile_data_dir.empty() &&
      !context.thread_id.empty()) {
    if (auto pending =
            LoadPendingAttachmentCiphertext(context.profile_data_dir, context.thread_id, fields.content_hash);
        pending) {
      NoteSource(context, AttachmentFetchSource::Pushed);
      finish(std::vector<uint8_t>(pending->begin(), pending->end()));
      return;
    }
  }

  // A large file with a server copy is fetched from the server: the direct path has a short timeout and the
  // sender's device is not asked to stream it.
  const bool large_with_url = fields.byte_length > kMaxDirectAttachmentBytes && !fields.url.empty();
  if (!large_with_url && context.peer_client && context.store && context.contacts && context.identity &&
      !context.thread_id.empty()) {
    // The peer transport answers on its own thread: the mesh pump, holding the mesh's io lock (B248). There the answer
    // only posts the rest to a worker: the server download, its progress (which notifies the UI), and on success the
    // size check, the decrypt and the file work all run on that worker, never on the answering thread.
    FetchAttachmentCiphertextFromPeerAsync(
        fields, context, [fields, context, finish](Roe<std::vector<uint8_t>> peer_bytes) mutable {
          auto rest = [fields, context, finish, peer_bytes = std::move(peer_bytes)]() mutable {
            if (peer_bytes) {
              NoteSource(context, AttachmentFetchSource::Peer);
              finish(std::move(peer_bytes));
              return;
            }
            NoteSource(context, AttachmentFetchSource::Server);
            finish(FetchRelayFileCiphertext(fields, RelayFileOptions(context)));
          };
          if (AppRuntime::IsRunning()) {
            AppRuntime::PostWorkerBackground(std::move(rest)); // one download at a time: one of the pool's threads
            return;
          }
          if (context.run_peer_answer_inline_for_test) {
            rest();
            return;
          }
          // A post now would be dropped without a word (start-up, quit): end it here, having asked no server. Peer
          // bytes that did arrive are dropped with `rest` on purpose: nothing can be decrypted and stored safely now,
          // so a later look may spend one more of the relay file's downloads to get them again.
          finish(AttachmentFetchNotReadyError());
        });
    return;
  }

  NoteSource(context, AttachmentFetchSource::Server);
  finish(FetchRelayFileCiphertext(fields, RelayFileOptions(context)));
}

Roe<std::vector<uint8_t>> FetchAttachmentCiphertext(const ContentRef& fields, const AttachmentFetchContext& context) {
  auto result_promise = std::make_shared<std::promise<Roe<std::vector<uint8_t>>>>();
  auto result_future = result_promise->get_future();
  FetchAttachmentCiphertextAsync(fields, context, [result_promise](Roe<std::vector<uint8_t>> value) {
    try {
      result_promise->set_value(std::move(value));
    } catch (const std::future_error&) {
    }
  });
  constexpr auto kWait = std::chrono::milliseconds(60000);
  const auto deadline = std::chrono::steady_clock::now() + kWait;
  while (result_future.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  if (result_future.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
    return Error("Attachment fetch timed out");
  }
  return result_future.get();
}

void FetchAndDecryptAttachmentAsync(const ContentRef& fields, const AttachmentFetchContext& context,
                                    std::function<void(Roe<std::vector<uint8_t>>)> on_done) {
  FetchAttachmentCiphertextAsync(
      fields, context, [fields, context, on_done = std::move(on_done)](Roe<std::vector<uint8_t>> ciphertext) {
        if (!ciphertext) {
          if (on_done) {
            on_done(ciphertext.error());
          }
          return;
        }

        // The length must be exactly what the message declared, whichever way the bytes came (pending push, peer,
        // CDN): a different one is a lying sender or a corrupt object, never decrypted. The ciphertext moves into the
        // open, so a large file is never held three times over. Whatever was bad — most likely a poisoned or corrupt
        // pending push (see ChatBlobResponder::ServePush) — the pending copy is dropped (by hash below, not by its
        // bytes), so the next attempt fetches again instead of repeating the same failing open forever.
        auto plaintext = OpenContent(fields, std::move(*ciphertext));
        if (!plaintext) {
          if (!context.profile_data_dir.empty() && !context.thread_id.empty() &&
              fields.content_hash.size() == kAttachmentContentHashSize) {
            RemovePendingAttachmentCiphertext(context.profile_data_dir, context.thread_id, fields.content_hash);
          }
          if (on_done) {
            on_done(plaintext.error());
          }
          return;
        }

        if (!context.profile_data_dir.empty() && !context.thread_id.empty() &&
            fields.content_hash.size() == kAttachmentContentHashSize) {
          RemovePendingAttachmentCiphertext(context.profile_data_dir, context.thread_id, fields.content_hash);
        }

        if (on_done) {
          on_done(std::move(*plaintext));
        }
      });
}

Roe<std::vector<uint8_t>> FetchAndDecryptAttachment(const ContentRef& fields, const AttachmentFetchContext& context) {
  auto result_promise = std::make_shared<std::promise<Roe<std::vector<uint8_t>>>>();
  auto result_future = result_promise->get_future();
  FetchAndDecryptAttachmentAsync(fields, context, [result_promise](Roe<std::vector<uint8_t>> value) {
    try {
      result_promise->set_value(std::move(value));
    } catch (const std::future_error&) {
    }
  });
  constexpr auto kWait = std::chrono::milliseconds(60000);
  const auto deadline = std::chrono::steady_clock::now() + kWait;
  while (result_future.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  if (result_future.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
    return Error("Attachment fetch timed out");
  }
  return result_future.get();
}

} // namespace pbr
