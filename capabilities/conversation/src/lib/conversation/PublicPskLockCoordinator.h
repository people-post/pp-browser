#pragma once

#include "lib/delivery/IPeerSessionStore.h"
#include "common/thread/IThreadKeyState.h"
#include "lib/delivery/PskRotateCodec.h"
#include "common/chat/RelayEnvelope.h"

#include "common/Error.h"

#include <cstdint>
#include <string>
#include "common/PbrCompat.h"

namespace pbr {

enum class PublicPskRotateKind { Lock, Auto };

struct PublicPskRotatePlan {
  PeerSessionKey key;
  std::string thread_id;
  uint32_t old_epoch = 1;
  ByteVector old_master_psk;
  ByteVector new_master_psk;
  std::string key_init_b64;
  PskRotateDetail detail;
  PublicKeyScope next_scope = PublicKeyScope::DeviceSelf;
  PublicPskRotateKind kind = PublicPskRotateKind::Lock;
};

/** E027 — in-band public 1:1 device-lock / D2D auto-rekey. Not private OOB rotate. */
class PublicPskLockCoordinator {
public:
  PublicPskLockCoordinator(IThreadKeyState& targets, IPeerSessionStore& psk_store);

  Roe<PublicKeyScope> GetKeyScope(const std::string& thread_id) const;
  Roe<bool> CanLockToThisDevice(const std::string& thread_id) const;
  Roe<bool> ShouldAutoRekey(const std::string& thread_id, int64_t now_ms) const;
  Roe<void> NoteTraffic(const std::string& thread_id);

  Roe<PublicPskRotatePlan> PrepareLock(const std::string& thread_id, const ByteVector& peer_account_kem_pk,
                                       int64_t now_ms);
  Roe<PublicPskRotatePlan> PrepareAutoRekey(const std::string& thread_id, int64_t now_ms);
  Roe<void> Commit(const PublicPskRotatePlan& plan, int64_t now_ms);
  Roe<void> AbortPrepare(const PublicPskRotatePlan& plan);

  Roe<PublicKeyScope> ApplyInbound(const std::string& thread_id, const RelayEnvelope& envelope,
                                   const ThreadMessage& message, const ByteVector& local_account_kem_sk,
                                   const std::string& local_account_id, int64_t now_ms);

private:
  Roe<PeerSessionKey> TargetKeyForPublicThread(const std::string& thread_id) const;
  Roe<PeerSessionRecord> LoadRequired(const PeerSessionKey& key) const;
  Roe<void> EnsureConversationKem(PeerSessionRecord& record);
  Roe<PublicPskRotatePlan> PrepareRotate(const std::string& thread_id, PublicPskRotateKind kind,
                                         const ByteVector& peer_account_kem_pk, int64_t now_ms);

  IThreadKeyState& targets_;
  IPeerSessionStore& psk_store_;
};

} // namespace pbr
