// Whether a relay file of ours is known to be gone (B236: before a message of ours is sent again as itself, messaging's
// SentRelayFileGone checks the link it carries).
#include "domain/content/RelayFile.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>

namespace pbr {
namespace {

constexpr int64_t kSentAt = 1'000'000'000;
constexpr const char kBlobId[] = "0b8c2a52-6f2e-4a52-9d1e-1f2a3b4c5d6e";

std::string Link(const std::string& blob_id) {
  return "https://api.pp.example/api/relay/v1/blob/" + blob_id + "/download?t=token";
}

RelayFileListResult Files(const std::vector<std::string>& blob_ids) {
  RelayFileListResult listed;
  for (const std::string& id : blob_ids) {
    listed.files.push_back(RelayFileRecord{.blob_id = id, .status = "complete"});
  }
  return listed;
}

// R6: the relay's own `expires_at` decides for a file it lists (the token lasts 7 days / 10 downloads,
// WIRE_SCHEMAS.md), not our guess from the send time.
TEST(RelayFileTest, AListedFileIsGoneOnceItsExpiryHasPassed) {
  RelayFileListResult ours = Files({kBlobId});
  ours.files[0].expires_at = "2001-09-09T01:46:40Z"; // 1'000'000'000'000 ms
  const int64_t expires_ms = 1'000'000'000'000;
  EXPECT_FALSE(RelayFileGone(Link(kBlobId), expires_ms - kRelayFileLifetimeMs * 3, expires_ms - 1, &ours))
      << "listed and not expired: kept, however long ago it was sent";
  EXPECT_TRUE(RelayFileGone(Link(kBlobId), expires_ms - 1000, expires_ms, &ours)) << "its expiry passed";
  ours.files[0].expires_at.clear();
  EXPECT_FALSE(RelayFileGone(Link(kBlobId), kSentAt, kSentAt + kRelayFileLifetimeMs * 2, &ours))
      << "listed with no expiry stated: kept";
}

TEST(RelayFileTest, OnTheServerStillIsNotGone) {
  const RelayFileListResult ours = Files({"other", kBlobId});
  EXPECT_FALSE(RelayFileGone(Link(kBlobId), kSentAt, kSentAt + 60'000, &ours));
}

TEST(RelayFileTest, DeletedFromOurFilesIsGone) {
  const RelayFileListResult ours = Files({"other"});
  EXPECT_TRUE(RelayFileGone(Link(kBlobId), kSentAt, kSentAt + 60'000, &ours)) << "Me > Storage freed it";
}

TEST(RelayFileTest, PastTheRelaysFileLifetimeIsGone) {
  EXPECT_FALSE(RelayFileGone(Link(kBlobId), kSentAt, kSentAt + kRelayFileLifetimeMs, nullptr));
  EXPECT_TRUE(RelayFileGone(Link(kBlobId), kSentAt, kSentAt + kRelayFileLifetimeMs + 1, nullptr));
}

TEST(RelayFileTest, WhatCannotBeToldIsNotGone) {
  EXPECT_FALSE(RelayFileGone(Link(kBlobId), kSentAt, kSentAt + 1, nullptr)) << "no listing (offline)";
  RelayFileListResult full;
  for (size_t i = 0; i < kRelayFileListCap; ++i) {
    full.files.push_back(RelayFileRecord{.blob_id = "f" + std::to_string(i)});
  }
  EXPECT_FALSE(RelayFileGone(Link(kBlobId), kSentAt, kSentAt + 1, &full)) << "a full list may leave it out";
  const RelayFileListResult none = Files({});
  EXPECT_FALSE(RelayFileGone("", kSentAt, kSentAt + kRelayFileLifetimeMs * 2, &none))
      << "a direct push carried it: no server copy to lose";
  EXPECT_FALSE(RelayFileGone("https://cdn.example/old-file", kSentAt, kSentAt + 1, &none)) << "not a relay file link";
}

} // namespace
} // namespace pbr
