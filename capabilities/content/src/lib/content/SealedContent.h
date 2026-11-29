#pragma once

#include "common/content/ContentRef.h"
#include "common/Error.h"

#include <cstdint>
#include <vector>

#include "common/PbrCompat.h"

namespace pbr {

/** Bytes sealed for a file by reference: its reference (no url, file name or type yet: the caller's) and ciphertext. */
struct SealedContent {
  ContentRef ref;
  std::vector<uint8_t> ciphertext;
};

/**
 * Seal `plaintext` (not empty): a fresh content key, the AEAD ciphertext and its nonce (AttachmentContentCipher), the
 * plaintext's hash and size in `ref`.
 */
Roe<SealedContent> SealContent(const std::vector<uint8_t>& plaintext);

/** The ciphertext length the reference's declared plaintext length implies (the declared length is the sender's word). */
uint64_t SealedBytesOf(const ContentRef& ref);

/**
 * Open ciphertext against its reference: exactly SealedBytesOf(ref) long, decrypted with its key and nonce and checked
 * against its hash. Consumes the ciphertext, so a large file is not held twice over.
 */
Roe<std::vector<uint8_t>> OpenContent(const ContentRef& ref, std::vector<uint8_t> ciphertext);

} // namespace pbr
