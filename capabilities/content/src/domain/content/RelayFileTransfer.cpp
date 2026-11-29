#include "domain/content/RelayFileTransfer.h"

#include "domain/content/RelayFileUrl.h"
#include "foundation/error/AppError.h"
#include "foundation/runtime/BackgroundActivity.h"
#include "lib/content/SealedContent.h"
#include "lib/net/BlobQuota.h"
#include "lib/net/HttpClient.h"
#include "common/Logger.h"
#include "foundation/crypto/CryptoUtil.h"
#include "common/PlatformLimits.h"
#include "common/Utilities.h"

#include <filesystem>
#include <fstream>

#include "common/PbrCompat.h"

namespace pbr {

namespace {

/**
 * One line per server download: the blob id, the final status and the redirects followed. Never the link (its
 * `t=` is the download credential) nor where it redirected (a presigned storage URL).
 */
void LogServerFetch(const ContentRef& fields, const long status, const long redirects) {
  const std::string blob_id = RelayFileUrl::BlobIdOf(fields.url);
  logging::getLogger("AttachmentFetch").info << "attachment fetch blob=" << (blob_id.empty() ? "-" : blob_id)
                                             << " http=" << status << " redirects=" << redirects;
}

void LogServerFetchFailed(const ContentRef& fields, const Error& why) {
  const std::string blob_id = RelayFileUrl::BlobIdOf(fields.url);
  logging::getLogger("AttachmentFetch").info << "attachment fetch blob=" << (blob_id.empty() ? "-" : blob_id)
                                             << " failed: " << why.message;
}

/** A non-2xx download answer. The relay gives one 404 for expired, used up and deleted alike. */
Error ServerFetchStatusError(const long status) {
  return AppError::Blob(status == 404 ? Err::Blob::Expired : Err::Blob::Generic,
                        "Attachment download failed with status " + std::to_string(status));
}

} // namespace

Roe<std::vector<uint8_t>> FetchRelayFileCiphertext(const ContentRef& fields, const RelayFileFetchOptions& context) {
  if (fields.url.empty()) {
    return Error("Attachment URL is required");
  }
  if (fields.byte_length == 0) {
    return Error("Attachment declares no size");
  }
  const uint64_t cap = SealedBytesOf(fields);
  // fields.url is peer-controlled (sender's attachment URL): restrict to https + public hosts, and stop at the
  // declared size (plus the AEAD tag) instead of taking whatever the host sends.
  if (context.profile_data_dir.empty()) {
    if (cap > kMaxHttpClientBodyBytes) {
      return Error("Attachment download needs a profile directory");
    }
    // The relay answers 302 to a short-lived storage URL; each hop is held to the same https + public rules.
    const auto response = HttpClient::Get(fields.url, {}, static_cast<size_t>(cap), HttpTimeout{},
                                          /*restrict_to_public_https=*/!context.allow_local_for_test,
                                          /*follow_redirects=*/true);
    if (!response) {
      LogServerFetchFailed(fields, response.error());
      return response.error();
    }
    const HttpResponse& http = response.value();
    LogServerFetch(fields, http.status_code, http.redirect_count);
    if (http.status_code < 200 || http.status_code >= 300) {
      return ServerFetchStatusError(http.status_code);
    }
    if (http.body.empty()) {
      return Error("Attachment download returned empty body");
    }
    return std::vector<uint8_t>(http.body.begin(), http.body.end());
  }

  // Streamed to a temp file (no whole-body buffer in the HTTP layer), then read back once.
  const std::string dir = IncomingCiphertextDir(context.profile_data_dir);
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  const std::string part = (std::filesystem::path(dir) /
                            (BytesToHex(ByteVector(fields.content_hash.begin(), fields.content_hash.end())) + ".part"))
                               .string();
  auto downloaded = HttpClient::GetToFile(fields.url, part, cap, context.progress,
                                          /*restrict_to_public_https=*/!context.allow_local_for_test, {},
                                          /*follow_redirects=*/true);
  if (!downloaded) {
    LogServerFetchFailed(fields, downloaded.error());
    return downloaded.error();
  }
  LogServerFetch(fields, downloaded->status_code, downloaded->redirect_count);
  if (downloaded->status_code < 200 || downloaded->status_code >= 300) {
    return ServerFetchStatusError(downloaded->status_code);
  }
  std::ifstream input(part, std::ios::binary);
  std::vector<uint8_t> bytes(static_cast<size_t>(downloaded->bytes));
  input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  const bool read_ok = static_cast<bool>(input) || input.gcount() == static_cast<std::streamsize>(bytes.size());
  input.close();
  std::filesystem::remove(part, ec);
  if (!read_ok || bytes.empty()) {
    return Error("Attachment download returned empty body");
  }
  return bytes;
}

Roe<ContentRef> UploadSealedToRelay(IBlobClient& blob, const std::string& account_id, const ContentRef& ref,
                                    const std::vector<uint8_t>& ciphertext) {
  const BackgroundActivity background("attachment upload");
  const std::string body(reinterpret_cast<const char*>(ciphertext.data()), ciphertext.size());
  auto uploaded = UploadRelayFileBytes(blob, account_id, body);
  if (!uploaded) {
    return uploaded.error();
  }

  ContentRef fields = ref;
  fields.url = uploaded->url;
  return fields;
}

Roe<void> DeleteRelayFileCopy(IBlobClient& blob, const std::string& account_id, const std::string& url) {
  if (url.empty()) {
    return {}; // nothing was uploaded (sent peer-direct)
  }
  const std::string blob_id = RelayFileUrl::BlobIdOf(url);
  if (blob_id.empty()) {
    // An old CDN link: nothing this account can delete through the files relay.
    logging::getLogger("AttachmentClient").info << "uploaded copy skipped: not a relay file link";
    return {};
  }
  auto deleted = DeleteRelayFile(blob, account_id, blob_id);
  if (!deleted && !(AppError::CategoryOf(deleted.error()) == ErrorCategory::Blob &&
                    deleted.error().code == static_cast<int32_t>(Err::Blob::Expired))) {
    Error failed = deleted.error(); // its own code (network, rate limit, ...), with the id for the log
    failed.message = "blob=" + blob_id + " " + failed.message;
    return failed;
  }
  return {}; // deleted, or already gone
}

std::string IncomingCiphertextDir(const std::string& profile_data_dir) {
  return (std::filesystem::path(profile_data_dir) / "blob_cipher" / "incoming").string();
}

void CleanIncomingCiphertext(const std::string& profile_data_dir) {
  if (profile_data_dir.empty()) {
    return;
  }
  std::error_code ec;
  std::filesystem::remove_all(IncomingCiphertextDir(profile_data_dir), ec);
}

bool FetchFailureReachedTheServer(const Error& error) {
  if (AppError::CategoryOf(error) != ErrorCategory::Network) {
    return true;
  }
  switch (static_cast<Err::Network>(error.code)) {
    case Err::Network::Unreachable:
    case Err::Network::DnsFailed:
    case Err::Network::ConnectFailed:
    case Err::Network::TlsFailed:
    case Err::Network::Timeout:
      return false; // HttpClient reports a failure after a followed redirect as HttpError
    default:
      return true;
  }
}

} // namespace pbr
