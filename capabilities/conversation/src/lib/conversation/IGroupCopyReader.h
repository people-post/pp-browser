#pragma once

// A group copy as its member reads it (G010, G011, G018 items 5 and 7), and the port to the codec that opens it
// (messaging's GroupE2ePayloadCodec, which CR029 keeps there).

#include "common/Error.h"
#include "common/chat/RelayEnvelope.h"
#include "common/thread/ThreadTypes.h"
#include "foundation/crypto/CryptoTypes.h"
#include "lib/conversation/GroupCopyState.h"
#include "lib/delivery/E2ePublicSessionLogic.h"
#include "lib/delivery/IPeerSessionStore.h"
#include "lib/delivery/PeerSessionKey.h"

#include <string>
#include "common/PbrCompat.h"

namespace pbr {

/** A group copy as its member reads it: the group it names (inside the ciphertext, G018 item 7) and the message. */
struct GroupCopyRead {
  std::string group_id;
  ThreadMessage message;
  /** The sender's roster as the copy states it (G018 item 5). */
  GroupCopyState state;
};

/** Opens a group copy for this member (the receive's thread steps read group copies through it). */
class IGroupCopyReader {
public:
  virtual ~IGroupCopyReader() = default;

  /**
   * The local member's copy, read as the pairwise e2e_public message it is: under the pair's session (`pair_key`) at
   * the envelope's epoch, or the key_init it carries, opened with `kem_private`. `read` says which
   * (ReconcileE2ePublicSession). A newer copy or blob version is an AppError NewerFormat. The group it names is the
   * caller's to check against the groups we share with its sender.
   */
  virtual Roe<GroupCopyRead> Read(const RelayEnvelope& envelope, const std::string& local_account,
                                  const PeerSessionKey& pair_key, IPeerSessionStore& psk_store,
                                  const ByteVector& kem_private, AutoKeyRead* read) const = 0;
};

} // namespace pbr
