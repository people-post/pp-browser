#pragma once

#include "domain/content/RelayFileTransfer.h"
#include "lib/delivery/RelayClients.h"
#include "common/chat/ChatPayloadTypes.h"
#include "common/thread/IThreadCatalog.h"
#include "core/net/OrgBackendClients.h"
#include "core/people/ContactsStore.h"
#include "core/people/IdentityStore.h"

#include "common/Error.h"

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

/** Where a fetch's bytes (or its final error) came from: a pushed copy on this device, the peer, or the server. */
enum class AttachmentFetchSource : int { None, Pushed, Peer, Server };

struct AttachmentFetchContext {
  std::string thread_id;
  IThreadCatalog* store = nullptr;
  ContactsStore* contacts = nullptr;
  IdentityStore* identity = nullptr;
  IChatBlobPeerClient* peer_client = nullptr;
  std::string profile_data_dir;
  /** (bytes received, bytes expected) of a CDN download; false cancels it. */
  std::function<bool(uint64_t done, uint64_t total)> progress;
  /** Tests only: allow a plain-http / loopback CDN url (a peer-controlled url is https + public otherwise). */
  bool allow_local_cdn_for_test = false;
  /**
   * Tests only: with no runtime running, a peer's answer continues on the answering thread (the server download, the
   * size check, the decrypt) instead of ending "not ready". The app never sets it: there the answer only posts.
   */
  bool run_peer_answer_inline_for_test = false;
  /** Optional: set to where the result came from (the `attachment.fetch` metric); read once the fetch has finished. */
  std::shared_ptr<std::atomic<AttachmentFetchSource>> source;
};

/**
 * The app was not running when the peer answered (start-up, quit): the fetch is not continued. Nothing was downloaded
 * and no server was asked, so FetchFailureReachedTheServer is false for it and a later look queues the file again.
 */
Error AttachmentFetchNotReadyError();
bool IsAttachmentFetchNotReady(const Error& error);

/** True when CDN URL, pending ciphertext, or peer fetch path may apply. */
bool CanFetchAttachment(const ContentRef& fields, const AttachmentFetchContext& context);

/** Fetch ciphertext: pending local → peer-direct → CDN GET. */
Roe<std::vector<uint8_t>> FetchAttachmentCiphertext(const ContentRef& fields, const AttachmentFetchContext& context);
void FetchAttachmentCiphertextAsync(const ContentRef& fields, const AttachmentFetchContext& context,
                                    std::function<void(Roe<std::vector<uint8_t>>)> on_done);

/** Decrypt verified attachment bytes (local → peer → CDN ladder). */
Roe<std::vector<uint8_t>> FetchAndDecryptAttachment(const ContentRef& fields, const AttachmentFetchContext& context);
void FetchAndDecryptAttachmentAsync(const ContentRef& fields, const AttachmentFetchContext& context,
                                    std::function<void(Roe<std::vector<uint8_t>>)> on_done);

} // namespace pbr
