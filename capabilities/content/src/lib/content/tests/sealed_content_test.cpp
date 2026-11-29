// Sealed content (CR029): a file by reference opens only with its own key and nonce, at exactly its declared length.
#include "lib/content/SealedContent.h"

#include "lib/content/AttachmentContentCipher.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "common/PbrCompat.h"

namespace pbr {
namespace {

std::vector<uint8_t> Bytes(const size_t n) {
  std::vector<uint8_t> bytes(n);
  for (size_t i = 0; i < n; ++i) {
    bytes[i] = static_cast<uint8_t>(i * 7 + 3);
  }
  return bytes;
}

TEST(SealedContentTest, SealedBytesOpenAgainWithTheirReference) {
  const std::vector<uint8_t> plaintext = Bytes(4096);
  auto sealed = SealContent(plaintext);
  ASSERT_TRUE(sealed) << sealed.error().message;
  EXPECT_EQ(sealed->ref.byte_length, plaintext.size());
  EXPECT_EQ(sealed->ciphertext.size(), SealedBytesOf(sealed->ref));
  EXPECT_TRUE(sealed->ref.url.empty() && sealed->ref.filename.empty() && sealed->ref.mime.empty())
      << "where it goes and what it is called are the caller's";
  auto opened = OpenContent(sealed->ref, sealed->ciphertext);
  ASSERT_TRUE(opened) << opened.error().message;
  EXPECT_EQ(*opened, plaintext);
}

TEST(SealedContentTest, EachSealHasItsOwnKey) {
  const std::vector<uint8_t> plaintext = Bytes(100);
  auto first = SealContent(plaintext);
  auto second = SealContent(plaintext);
  ASSERT_TRUE(first && second);
  EXPECT_EQ(first->ref.content_hash, second->ref.content_hash) << "the hash is the plaintext's";
  EXPECT_NE(first->ref.content_key, second->ref.content_key);
  EXPECT_FALSE(OpenContent(first->ref, second->ciphertext)) << "another seal's ciphertext";
}

TEST(SealedContentTest, NothingIsSealedFromNothing) {
  EXPECT_FALSE(SealContent({}));
}

TEST(SealedContentTest, AnotherLengthThanDeclaredIsNeverOpened) {
  auto sealed = SealContent(Bytes(512));
  ASSERT_TRUE(sealed);
  std::vector<uint8_t> longer = sealed->ciphertext;
  longer.push_back(0);
  EXPECT_FALSE(OpenContent(sealed->ref, longer));
  std::vector<uint8_t> shorter(sealed->ciphertext.begin(), sealed->ciphertext.end() - 1);
  EXPECT_FALSE(OpenContent(sealed->ref, shorter));
  ContentRef undeclared = sealed->ref;
  undeclared.byte_length = 0;
  EXPECT_FALSE(OpenContent(undeclared, sealed->ciphertext)) << "a reference that declares no size";
}

TEST(SealedContentTest, ABitFlipFailsTheOpen) {
  auto sealed = SealContent(Bytes(256));
  ASSERT_TRUE(sealed);
  std::vector<uint8_t> flipped = sealed->ciphertext;
  flipped[10] ^= 0x01;
  EXPECT_FALSE(OpenContent(sealed->ref, flipped));
}

} // namespace
} // namespace pbr
