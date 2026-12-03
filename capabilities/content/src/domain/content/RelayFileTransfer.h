#pragma once

#include "common/content/ContentRef.h"
#include "common/Error.h"
#include "core/net/BlobClient.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "common/PbrCompat.h"

namespace pbr {

/**
 * Upload sealed content to the relay we upload to as one of `account_id`'s files (UploadRelayFileBytes: start, PUT,
 * complete, also if the app goes to the background meanwhile): `ref` with the share link as its `url`.
 */
Roe<ContentRef> UploadSealedToRelay(IBlobClient& blob, const std::string& account_id, const ContentRef& ref,
                                    const std::vector<uint8_t>& ciphertext);

/**
 * Delete our relay copy a share link `url` names. An empty url (nothing was uploaded), a link that is not a relay file
 * link (an old CDN link: nothing to delete, logged) and a copy already gone are fine; a failed delete returns the
 * delete's own error, its detail naming the blob id.
 */
Roe<void> DeleteRelayFileCopy(IBlobClient& blob, const std::string& account_id, const std::string& url);

/** How a relay file is downloaded. */
struct RelayFileFetchOptions {
  /** Where a download is streamed to before it is read back (IncomingCiphertextDir); empty: in memory, up to 8 MiB. */
  std::string profile_data_dir;
  /** (bytes received, bytes expected); false cancels it. */
  std::function<bool(uint64_t done, uint64_t total)> progress;
  /** Tests only: allow a plain-http / loopback url (a peer-controlled url is https + public otherwise). */
  bool allow_local_for_test = false;
};

/** Where a download is written before it is read back: `{data_dir}/blob_cipher/incoming/<hash>.part`. */
std::string IncomingCiphertextDir(const std::string& profile_data_dir);

/** Remove leftovers of interrupted downloads (run at start). */
void CleanIncomingCiphertext(const std::string& profile_data_dir);

/**
 * Whether a failed fetch got as far as an answer from the server (any HTTP status, a followed redirect, or bytes
 * that then failed a check): false only for failures before any answer — offline, no DNS, no connection, a TLS
 * failure or a timeout waiting for the first answer. Only an answer spends one of a relay file's downloads.
 */
bool FetchFailureReachedTheServer(const Error& error);

/**
 * Download the ciphertext `ref.url` names. The url is the sender's word: https and public hosts only (each redirect
 * too), and never more than the declared size implies (SealedBytesOf). One log line per download: the blob id, the
 * final status and the redirects followed, never the link (its `t=` is the download credential).
 */
Roe<std::vector<uint8_t>> FetchRelayFileCiphertext(const ContentRef& ref, const RelayFileFetchOptions& options);

} // namespace pbr
