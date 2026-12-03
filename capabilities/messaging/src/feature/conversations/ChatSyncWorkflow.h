#pragma once

#include "lib/delivery/RelayClients.h"
#include "common/thread/IThreadStore.h"
#include "common/thread/ThreadTypes.h"
#include "core/net/OrgBackendClients.h"
#include "core/people/IdentityStore.h"
#include "lib/messaging/RelayReceivePipeline.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include "common/PbrCompat.h"

namespace pbr {

class InboxController;
class AttachmentFetchWorkflow;
class IChatHistoryPeerClient;

struct ChatSyncResult {
  size_t ingested = 0;
  bool empty_gap_closed = false;
};

/** D058 unified E2E backfill — peer-direct (D060) then relay (D027). */
class ChatSyncWorkflow {
public:
  ChatSyncWorkflow(IThreadStore& store, IdentityStore& identity, std::shared_ptr<IRelayClient> relay,
                   RelayReceivePipeline& receive_pipeline, InboxController& inbox,
                   IChatHistoryPeerClient* peer_client = nullptr);

  Roe<ChatSyncResult> FetchChatTargetMessages(const std::string& thread_id, ChatHistoryRequest request);
  void FetchChatTargetMessagesAsync(const std::string& thread_id, ChatHistoryRequest request,
                                    std::function<void(Roe<ChatSyncResult>)> on_done);
  Roe<ChatSyncResult> TailSync(const std::string& thread_id);
  void TailSyncAsync(const std::string& thread_id, std::function<void(Roe<ChatSyncResult>)> on_done);
  Roe<ChatSyncResult> RepairGap(const std::string& thread_id, uint64_t gap_min, uint64_t gap_max);
  void RepairGapAsync(const std::string& thread_id, uint64_t gap_min, uint64_t gap_max,
                      std::function<void(Roe<ChatSyncResult>)> on_done);
  /** D059 — tail + known gap repair + one older-history page when applicable. */
  Roe<ChatSyncResult> UserInitiatedSync(const std::string& thread_id);
  void UserInitiatedSyncAsync(const std::string& thread_id, std::function<void(Roe<ChatSyncResult>)> on_done);
  /** D059 — gap banner: repair known gap range only (not unsent outbox). */
  Roe<ChatSyncResult> RetryGapSync(const std::string& thread_id);
  void RetryGapSyncAsync(const std::string& thread_id, std::function<void(Roe<ChatSyncResult>)> on_done);
  /** D052 — scroll-triggered older history page. */
  Roe<ChatSyncResult> ScrollBackfill(const std::string& thread_id);
  void ScrollBackfillAsync(const std::string& thread_id, std::function<void(Roe<ChatSyncResult>)> on_done);

  void SetOnMessagesChanged(std::function<void()> callback);
  void SetAttachmentDownloads(AttachmentFetchWorkflow* downloads);
  /**
   * Where stream history is asked from now on (multi-relay MR006: the relay that holds it; it follows My relays). A
   * sync in flight finishes on the relay it started with. Any thread.
   */
  void SetHistoryRelay(std::shared_ptr<IRelayClient> relay);
  /** Clear Amp history client before MeshHost/Amp teardown (non-owning). */
  void SetPeerHistoryClient(IChatHistoryPeerClient* peer_client);

private:
  Roe<ChatSyncResult> RepairKnownGap(const std::string& thread_id);
  void RepairKnownGapAsync(const std::string& thread_id, std::function<void(Roe<ChatSyncResult>)> on_done);
  void MergeSyncResult(ChatSyncResult& aggregate, const ChatSyncResult& partial) const;
  void AdvanceContiguousThroughStoredSeqs(const std::string& thread_id, uint32_t session_epoch);
  Roe<ChatHistoryRequest> BuildRequest(const Thread& thread, uint32_t session_epoch, uint64_t history_floor_seq,
                                       std::optional<uint64_t> min_sender_seq, std::optional<uint64_t> max_sender_seq,
                                       size_t limit, const std::string& order) const;
  Roe<ChatSyncResult> IngestHistoryResponse(const std::string& thread_id, const ChatHistoryRequest& request,
                                            const ChatHistoryResponse& response,
                                            MessageTransport transport = MessageTransport::Relay);
  bool PassesEmptyGapGuard(const std::string& thread_id, uint32_t session_epoch, const std::string& seq_owner,
                           uint64_t gap_max) const;
  std::shared_ptr<IRelayClient> HistoryRelay() const;

  IThreadStore& store_;
  IdentityStore& identity_;
  mutable std::mutex relay_mu_;
  std::shared_ptr<IRelayClient> relay_;
  IChatHistoryPeerClient* peer_client_ = nullptr;
  RelayReceivePipeline& receive_pipeline_;
  InboxController& inbox_;
  AttachmentFetchWorkflow* attachment_downloads_ = nullptr;
  std::function<void()> on_messages_changed_;
};

} // namespace pbr
