#pragma once

// A received envelope's copy as this device reads it (M021, M022): whose copy it is, the key that opens it, the
// session and the numbering it is read in. What the control lane and the chat steps of the receive pipeline share.

#include "common/chat/MessageRecordTypes.h"
#include "common/chat/RelayEnvelope.h"
#include "foundation/crypto/CryptoTypes.h"
#include "lib/delivery/LocalKeys.h"
#include "lib/delivery/PeerSessionKey.h"
#include "common/Error.h"

#include <optional>
#include <string>
#include "common/PbrCompat.h"

namespace pbr {

/** Which copy of a message an envelope is, to this device (M021). */
enum class CopyTo { ThisDevice, Account, Sibling };
CopyTo WhoseCopy(const RelayEnvelope& envelope, const LocalKeys& local_keys);

/** The KEM secret that opens a copy's key_init: this device's for its device pair, the account's for an account copy. */
Roe<ByteVector> CopyKemPrivateKey(const RelayEnvelope& envelope, const LocalKeys& local_keys);

/** The envelope's sender as a direct chat's target: its account, on the envelope's channel. */
DirectChatTarget InboundTargetFromEnvelope(const RelayEnvelope& envelope);

/**
 * The session a copy is read under (M021): the pair with the sending device for a copy to this device,
 * the account-level session for an account copy.
 */
PeerSessionKey CopyTargetKey(const RelayEnvelope& envelope, const DirectChatTarget& sender, CryptoChannel channel);

/**
 * Whose numbering a copy is in (M021): the sending device's in its pair with us; for an account copy that
 * device's account copies (two linked devices both write to a contact that knows neither yet — each numbers
 * its own). A private chat is one device's (M014): the account's numbering, which its integrity checks read.
 */
std::string CopyNumbering(const RelayEnvelope& envelope);

/** A row's sending device: the device pair's, none for an account copy. */
std::optional<std::string> RowDevice(const std::string& numbering);

} // namespace pbr
