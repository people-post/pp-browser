#include "lib/content/SealedContent.h"

#include "foundation/crypto/AttachmentContentHash.h"
#include "lib/content/AttachmentContentCipher.h"

#include <utility>

#include "common/PbrCompat.h"

namespace pbr {

Roe<SealedContent> SealContent(const std::vector<uint8_t>& plaintext) {
  if (plaintext.empty()) {
    return Error("Attachment file is empty");
  }
  auto content_key = AttachmentContentCipher::GenerateContentKey();
  if (!content_key) {
    return content_key.error();
  }
  auto encrypted = AttachmentContentCipher::Encrypt(*content_key, plaintext);
  if (!encrypted) {
    return encrypted.error();
  }
  auto content_hash = AttachmentContentHash(plaintext);
  if (!content_hash) {
    return content_hash.error();
  }
  SealedContent sealed;
  sealed.ref.byte_length = plaintext.size();
  sealed.ref.content_hash = *content_hash;
  sealed.ref.content_key = *content_key;
  sealed.ref.blob_nonce = encrypted->nonce;
  sealed.ciphertext = std::move(encrypted->ciphertext); // no second copy
  return sealed;
}

uint64_t SealedBytesOf(const ContentRef& ref) {
  return ref.byte_length + kAttachmentCipherOverheadBytes;
}

Roe<std::vector<uint8_t>> OpenContent(const ContentRef& ref, std::vector<uint8_t> ciphertext) {
  if (ref.byte_length == 0 || ciphertext.size() != SealedBytesOf(ref)) {
    return Error("Attachment size does not match what the message declared");
  }
  return AttachmentContentCipher::Decrypt(ref.content_key, ref.blob_nonce, std::move(ciphertext), ref.content_hash);
}

} // namespace pbr
