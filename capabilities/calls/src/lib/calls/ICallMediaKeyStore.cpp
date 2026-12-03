#include "lib/calls/ICallMediaKeyStore.h"

#include "core/crypto/CryptoConstants.h"
#include "core/crypto/CryptoUtil.h"

#include <sodium.h>

namespace pbr {

// A call media key's logic (CR024): calls', over any store.

Roe<ByteVector> ICallMediaKeyStore::GenerateEpochKey() const {
  EnsureSodiumInit();
  ByteVector key(32);
  randombytes_buf(key.data(), key.size());
  return key;
}

} // namespace pbr
