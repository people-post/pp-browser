// Relay files of ours (CR029: content's): deleting our copy by the link's blob id, and which download failures spent
// one of a file's downloads.
#include "domain/content/RelayFileTransfer.h"

#include "foundation/error/AppError.h"
#include "lib/net/testing/MockOrgBackendClients.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "common/PbrCompat.h"

namespace pbr {
namespace {

TEST(RelayFileCopyTest, DeletingTheServerCopyUsesTheLinksBlobId) {
  MockBlobClient blob;
  EXPECT_TRUE(DeleteRelayFileCopy(blob, "account:u1", "")) << "sent peer-direct: nothing to delete";
  EXPECT_TRUE(blob.DeletedFileIds().empty());

  ASSERT_TRUE(
      DeleteRelayFileCopy(blob, "account:u1", "https://www.brief.global/api/relay/v1/blob/abc-123/download?t=tok"));
  EXPECT_EQ(blob.DeletedFileIds(), (std::vector<std::string>{"abc-123"}));
}

TEST(RelayFileCopyTest, ALinkSentBeforeTheBlobRoutesIsStillDeletedByItsId) {
  // A message sent before the app moved to the `blob/` routes carries a `files/` link; the relay serves both until relay 1.0.
  MockBlobClient blob;
  ASSERT_TRUE(
      DeleteRelayFileCopy(blob, "account:u1", "https://www.brief.global/api/relay/v1/files/abc-123/download?t=tok"));
  EXPECT_EQ(blob.DeletedFileIds(), (std::vector<std::string>{"abc-123"}));
}

TEST(RelayFileCopyTest, AnOldCdnLinkHasNothingToDeleteAndIsSkipped) {
  MockBlobClient blob;
  EXPECT_TRUE(DeleteRelayFileCopy(blob, "account:u1", "https://cdn.example/pp/files/abc-123?sig=1"));
  EXPECT_TRUE(blob.DeletedFileIds().empty());
  EXPECT_TRUE(blob.DeletedBlobIds().empty());
}

/** A blob client whose file delete fails with a given error. */
class FailingDeleteBlob : public MockBlobClient {
public:
  explicit FailingDeleteBlob(Error error) : error_(std::move(error)) {}
  Roe<void> FileDelete(const std::string&, const std::string&) override { return error_; }

private:
  Error error_;
};

TEST(RelayFileCopyTest, AFailedDeleteKeepsItsOwnErrorAndNamesTheBlob) {
  FailingDeleteBlob limited(AppError::Blob(Err::Blob::RateLimited, "HTTP 429: Rate limit exceeded"));
  auto deleted = DeleteRelayFileCopy(limited, "account:u1", "https://h/api/relay/v1/blob/abc-1/download?t=tok");
  ASSERT_FALSE(deleted);
  EXPECT_EQ(deleted.error().code, static_cast<int32_t>(Err::Blob::RateLimited));
  EXPECT_NE(deleted.error().message.find("blob=abc-1"), std::string::npos);
  EXPECT_EQ(deleted.error().message.find("t=tok"), std::string::npos);

  FailingDeleteBlob offline(AppError::Network(Err::Network::ConnectFailed, "HTTP request failed: no route"));
  auto down = DeleteRelayFileCopy(offline, "account:u1", "https://h/api/relay/v1/blob/abc-1/download?t=tok");
  ASSERT_FALSE(down);
  EXPECT_EQ(down.error().code, static_cast<int32_t>(Err::Network::ConnectFailed));

  FailingDeleteBlob gone(AppError::Blob(Err::Blob::Expired, "HTTP 404 BLOB_NOT_FOUND: Blob not found"));
  EXPECT_TRUE(DeleteRelayFileCopy(gone, "account:u1", "https://h/api/relay/v1/blob/abc-1/download?t=tok"))
      << "already gone is what was wanted";
}

TEST(RelayFileFetchReachTest, OnlyAFailureBeforeAnyAnswerSpentNothing) {
  EXPECT_FALSE(FetchFailureReachedTheServer(AppError::Network(Err::Network::DnsFailed, "")));
  EXPECT_FALSE(FetchFailureReachedTheServer(AppError::Network(Err::Network::ConnectFailed, "")));
  EXPECT_FALSE(FetchFailureReachedTheServer(AppError::Network(Err::Network::Unreachable, "")));
  EXPECT_FALSE(FetchFailureReachedTheServer(AppError::Network(Err::Network::Timeout, "")));
  EXPECT_FALSE(FetchFailureReachedTheServer(AppError::Network(Err::Network::TlsFailed, "")));
  EXPECT_TRUE(FetchFailureReachedTheServer(AppError::Network(Err::Network::HttpError, "after a redirect")));
  EXPECT_TRUE(FetchFailureReachedTheServer(AppError::Blob(Err::Blob::Expired, "status 404")));
  EXPECT_TRUE(FetchFailureReachedTheServer(Error("Attachment size does not match what the message declared")));
}

} // namespace
} // namespace pbr
