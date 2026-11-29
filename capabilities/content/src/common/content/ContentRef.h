#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace pbr {

/**
 * A file by reference (capability-repos CR029: the records plane's, for messages and posts alike): where its
 * ciphertext is (`url`: a relay file's share link, empty when it went peer-direct), what it is (`mime`, `filename`,
 * `byte_length` of the plaintext), its content hash, and the key and nonce that open it (AttachmentContentCipher).
 * A chat message carries one as its attachment (WIRE_SCHEMAS.md; R004/R007).
 */
struct ContentRef {
  std::string url;
  std::string mime;
  std::string filename;
  uint64_t byte_length = 0;
  std::vector<uint8_t> content_hash;
  std::vector<uint8_t> content_key;
  std::vector<uint8_t> blob_nonce;
};

} // namespace pbr
