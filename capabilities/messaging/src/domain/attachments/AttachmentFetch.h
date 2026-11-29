#pragma once

#include "domain/content/RelayFileTransfer.h"
#include "lib/delivery/RelayClients.h"
#include "common/chat/ChatPayloadTypes.h"
#include "common/thread/IThreadCatalog.h"
#include "lib/net/OrgBackendClients.h"
#include "lib/people/ContactsStore.h"
#include "lib/people/IdentityStore.h"

#include "common/Error.h"

#include <functional>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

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
};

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
