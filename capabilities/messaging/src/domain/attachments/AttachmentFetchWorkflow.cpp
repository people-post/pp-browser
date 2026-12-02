#include "domain/attachments/AttachmentFetchWorkflow.h"
#include "domain/attachments/AttachmentContent.h"
#include "domain/content/AttachmentMetrics.h"
#include "common/Metrics.h"
#include "common/Utilities.h"

#include "common/chat/MessagingLimits.h"
#include "foundation/crypto/AttachmentContentHash.h"
#include "foundation/crypto/CryptoConstants.h"
#include "foundation/runtime/BackgroundActivity.h"
#include "lib/messaging/AttachmentCache.h"
#include "lib/messaging/AttachmentPlaintextMemoryCache.h"
#include "lib/content/CasStore.h"
#include "lib/content/PrivateContent.h"
#include "lib/messaging/AiImageRef.h"
#include "lib/delivery/ChatPayloadCodec.h"
#include "lib/voice/AudioFileTags.h"
#include "domain/attachments/AttachmentFetch.h"
#include "common/runtime/AppRuntime.h"
#include "common/thread/ThreadRecordTypes.h"
#include "common/ImageMetadata.h"

#include <sodium.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace pbr {
namespace {

ShareWord FetchSourceWord(const AttachmentFetchSource source) {
  switch (source) {
    case AttachmentFetchSource::Pushed:
      return "pushed";
    case AttachmentFetchSource::Peer:
      return "peer";
    case AttachmentFetchSource::Server:
      return "server";
    case AttachmentFetchSource::None:
    default:
      return "none";
  }
}

/**
 * `attachment.fetch`: one line per finished download (B248). `source` pushed / peer / server, `ms` from its start to
 * stored, `bytes` the declared size, `result` ok / failed / not_ready / not_stored / cancelled, `queued` the jobs
 * still waiting when it started, `own` 1 when another of the account's devices sent it. No ids, names, hashes or
 * links.
 */
void EmitAttachmentFetchMetric(const AttachmentFetchSource source, const int64_t ms, const uint64_t bytes,
                               const ShareWord result, const size_t queued, const bool own) {
  MetricsLine("attachment.fetch")
      .Add("source", FetchSourceWord(source))
      .Add("ms", ms)
      .Add("bytes", bytes)
      .Add("result", result)
      .Add("queued", queued)
      .Add("own", own)
      .Emit();
}

/** Storage-grid thumbnails and chat previews made at once (one limit for both). */
constexpr size_t kMaxGridThumbnailJobs = 2;
/** Progress notifications (each redraws the chat) at least this far apart; state changes are not held back. */
constexpr int64_t kProgressNotifyGapMs = 250;
/** Of the others' files started, at most this many in a row while one from the account's other devices waits. */
constexpr int kOthersBeforeOwnFloor = 3;
/** AutoDownloadBudget's window (AttachmentLimits.cpp): a start counts against its sender for this long. */
constexpr int64_t kAutoDownloadBudgetWindowMs = 60 * 1000;
/**
 * How long a new download of a file waits for the end of its cancelled transfer when that end does not come (a peer or
 * mesh that never answers; a post the runtime's gate dropped in a reset is caught up by the epoch instead). By then the old transfer cannot reach the relay any
 * more: its progress callback refuses a cancelled transfer at its first step (curl calls it before the request goes
 * out: ACancelledTransferDoesNotAskTheRelayWhenThePeerFails), and an aborted relay download ends within its own limits
 * (connect 15 s, a stall of 30 s); the peer's request times out 15 s after its channel is bound. What the old one may still write is safe (only bytes it created are taken back, and its end cannot touch
 * the new transfer). Its wake is the budget wake (one window later), so it is no longer than that window.
 */
constexpr int64_t kCancelledTransferBoundMs = 60 * 1000;
static_assert(kCancelledTransferBoundMs <= kAutoDownloadBudgetWindowMs);
/**
 * Jobs waiting queued for the automatic limits: at most this many from one sender, and this many in all (the queue,
 * scanned at every drain step, stays bounded). One more is not recorded at all: its row still shows the download coming,
 * and the open chat's look every minute (EnsureThreadQueued) queues it once there is room.
 */
constexpr size_t kMaxAwaitingBudgetPerSender = 200;
constexpr size_t kMaxAwaitingBudget = 2000;

/** JobKey(thread_id, content_hash) == key, without building the key (the queue is scanned per row and per look). */
bool KeyIs(const std::string& key, const std::string& thread_id, const std::vector<uint8_t>& content_hash) {
  static constexpr char kHex[] = "0123456789abcdef"; // AttachmentHashHex's
  if (key.size() != thread_id.size() + 1 + content_hash.size() * 2 ||
      key.compare(0, thread_id.size(), thread_id) != 0 || key[thread_id.size()] != '|') {
    return false;
  }
  size_t at = thread_id.size() + 1;
  for (const uint8_t byte : content_hash) {
    if (key[at] != kHex[byte >> 4] || key[at + 1] != kHex[byte & 0x0f]) {
      return false;
    }
    at += 2;
  }
  return true;
}

/** Content hashes a message refers to (attachment, AI image). */
std::vector<std::vector<uint8_t>> MessageContentHashes(const ThreadMessage& message);
/** This thread's files of one object: its view, poster or thumbnail, and named link (not the stored object). */
void DeleteThreadViewFiles(const std::string& profile_dir, const std::string& thread_id,
                           const std::vector<uint8_t>& content_hash, const std::string& mime,
                           const std::string& filename);

} // namespace
} // namespace pbr
#include "common/PbrCompat.h"

namespace pbr {

AttachmentFetchWorkflow::~AttachmentFetchWorkflow() {
  std::unique_ptr<WorkerPool> pool;
  uint64_t budget_timer = 0;
  {
    std::unique_lock lock(mutex_);
    previews_stopped_ = true; // a worker's loop ends before its next job; nothing more is claimed
    grid_queue_.clear();
    chat_queue_.clear();
    // The jobs being made finish (each a decrypt and a downscale, nothing waits on this thread); a worker claimed but
    // not started yet still starts and ends at once. Only the workers' own threads touch this workflow from here.
    delete_cv_.wait(lock, [this] { return grid_running_ == 0; });
    pool = std::move(preview_pool_);
    budget_timer = std::exchange(budget_wake_timer_, 0);
  }
  if (budget_timer != 0) {
    AppRuntime::CancelCoordinatorTimer(budget_timer);
  }
  if (pool) {
    pool->Shutdown(); // every task has returned: the idle threads are joined
  }
}

void AttachmentFetchWorkflow::SetProfileDataDir(std::string profile_dir) {
  profile_dir_ = std::move(profile_dir);
}

void AttachmentFetchWorkflow::SetContent(std::shared_ptr<CasStore> content) {
  std::lock_guard lock(mutex_);
  content_ = std::move(content);
}

std::shared_ptr<CasStore> AttachmentFetchWorkflow::Content() const {
  std::lock_guard lock(mutex_);
  return content_;
}

void AttachmentFetchWorkflow::SetFetchDependencies(IThreadStore* store, ContactsStore* contacts,
                                                   IdentityStore* identity, IChatBlobPeerClient* peer_client) {
  store_ = store;
  contacts_ = contacts;
  identity_ = identity;
  peer_client_ = peer_client;
}

void AttachmentFetchWorkflow::SetSuppressionStore(AttachmentSuppressionStore* suppression) {
  suppression_ = suppression;
}

void AttachmentFetchWorkflow::SetDownloadPolicy(const AttachmentDownloadPolicy policy) {
  std::vector<Job> held_back;
  {
    std::lock_guard lock(mutex_);
    policy_ = policy;
    // A queued job no tap asked for that the new policy does not start by itself becomes a Download row now: the jobs
    // waiting for the minute may be many, and the drain judges again only those that depend on the network.
    for (auto it = queue_.begin(); it != queue_.end();) {
      const AutoVerdict verdict =
          !forced_.empty() && forced_.contains(JobKey(*it)) ? AutoVerdict::Yes : AutoVerdictLocked(it->fields);
      if (verdict == AutoVerdict::No || verdict == AutoVerdict::NotOnThisNetwork) {
        UnindexQueuedLocked(*it);
        held_back.push_back(*it);
        HoldBackLocked(std::move(*it), verdict);
        it = queue_.erase(it);
        continue;
      }
      ++it;
    }
  }
  for (const Job& job : held_back) {
    RefundBudget(job);
  }
  if (!held_back.empty()) {
    NotifyChanged();
  }
  KickDrain(); // queued jobs waiting for the network are judged again under the new policy
}

void AttachmentFetchWorkflow::SetAutoAllowedOnNetwork(const bool allowed) {
  std::vector<Job> again;
  {
    std::lock_guard lock(mutex_);
    network_allows_all_auto_ = allowed;
    // Locked: they keep waiting (nothing starts by itself without the key; a lock dropped those waiting then).
    if (allowed && dek_.size() == kDataEncryptionKeySize) {
      for (auto& [key, job] : waiting_for_network_) {
        pending_.erase(key);
        again.push_back(std::move(job));
      }
      waiting_for_network_.clear();
    }
  }
  // Back on a network that allows them: queued again, through the automatic limits like any new one.
  for (Job& job : again) {
    EnqueueJob(std::move(job), /*force=*/false);
  }
  KickDrain();
  if (!again.empty()) {
    NotifyChanged();
  }
}

void AttachmentFetchWorkflow::SetLimits(const AttachmentLimits& limits) {
  std::lock_guard lock(mutex_);
  limits_ = limits;
}

AttachmentLimits AttachmentFetchWorkflow::Limits() const {
  std::lock_guard lock(mutex_);
  return limits_;
}

void AttachmentFetchWorkflow::SetDiskUsageProvider(std::function<uint64_t()> provider) {
  std::lock_guard lock(mutex_);
  disk_usage_ = std::move(provider);
}

void AttachmentFetchWorkflow::SetStoreScanForTest(std::function<uint64_t()> scan) {
  std::lock_guard lock(mutex_);
  scan_override_ = std::move(scan);
}

void AttachmentFetchWorkflow::SetClockForTest(std::function<int64_t()> now_ms) {
  std::lock_guard lock(mutex_);
  clock_ = std::move(now_ms);
}

namespace {

int64_t SteadyNowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

/** What the attachment store holds: the private content blocks plus pushed ciphertext not yet opened. */
uint64_t ScanAttachmentStoreBytes(const std::string& profile_dir, const CasStore* content) {
  if (profile_dir.empty()) {
    return 0;
  }
  uint64_t total = PendingAttachmentCiphertextBytes(profile_dir);
  if (content != nullptr) {
    std::error_code ec;
    for (std::filesystem::recursive_directory_iterator it(content->BlocksRoot(CasRealm::Private), ec), end;
         !ec && it != end; it.increment(ec)) {
      std::error_code size_ec;
      if (it->is_regular_file(size_ec) && !size_ec) {
        total += it->file_size(size_ec);
      }
    }
  }
  return total;
}

} // namespace

AttachmentFetchWorkflow::BudgetVerdict AttachmentFetchWorkflow::AdmitByBudget(AutoDownloadBudget& budget,
                                                                              const std::string& sender,
                                                                              const uint64_t byte_length,
                                                                              const bool all_auto_pace) {
  AttachmentLimits limits;
  std::function<uint64_t()> provider;
  std::function<int64_t()> clock;
  std::function<uint64_t()> scan_override;
  bool need_scan = false;
  std::string profile_dir;
  std::shared_ptr<CasStore> content;
  {
    std::lock_guard lock(mutex_);
    limits = limits_;
    provider = disk_usage_;
    clock = clock_;
    scan_override = scan_override_;
    profile_dir = profile_dir_;
    content = content_;
  }
  const int64_t now_ms = clock ? clock() : SteadyNowMs();
  uint64_t used = 0;
  if (provider) {
    used = provider();
  } else {
    {
      std::lock_guard lock(mutex_);
      need_scan = scanned_at_ms_ == 0 || now_ms - scanned_at_ms_ >= 30 * 1000;
    }
    if (need_scan) {
      // A directory walk: never under mutex_, which StateFor (the transcript render) takes.
      const uint64_t total = scan_override ? scan_override() : ScanAttachmentStoreBytes(profile_dir, content.get());
      std::lock_guard lock(mutex_);
      scanned_disk_bytes_ = total;
      scanned_at_ms_ = now_ms;
      started_since_scan_bytes_ = 0;
    }
    std::lock_guard lock(mutex_);
    used = scanned_disk_bytes_ + started_since_scan_bytes_;
  }
  // A large file stops at the lower mark, so a store filled by large files still takes the small ones.
  const uint64_t disk_cap = byte_length > kMaxDirectAttachmentBytes ? limits.auto_download_disk_cap_bytes
                                                                    : limits.auto_download_small_disk_cap_bytes;
  if (used >= disk_cap) {
    return BudgetVerdict::DiskFull;
  }
  const uint64_t max_bytes =
      all_auto_pace ? limits.auto_download_all_max_bytes_per_minute : limits.auto_download_max_bytes_per_minute;
  if (!budget.TryAcquire(sender, byte_length, now_ms, limits.auto_download_max_count_per_minute, max_bytes)) {
    return BudgetVerdict::OverPace;
  }
  std::lock_guard lock(mutex_);
  started_since_scan_bytes_ += byte_length;
  return BudgetVerdict::Admitted;
}

AttachmentFetchWorkflow::BudgetVerdict AttachmentFetchWorkflow::AdmitAutoDownload(const std::string& sender,
                                                                                  const uint64_t byte_length) {
  bool all_auto_pace = false;
  {
    std::lock_guard lock(mutex_);
    all_auto_pace = policy_ == AttachmentDownloadPolicy::AlwaysAuto && network_allows_all_auto_.value_or(false);
  }
  return AdmitByBudget(budget_, sender, byte_length, all_auto_pace);
}

bool AttachmentFetchWorkflow::TryAutoDownloadBudget(const std::string& sender, const uint64_t byte_length) {
  return AdmitAutoDownload(sender, byte_length) == BudgetVerdict::Admitted;
}

bool AttachmentFetchWorkflow::TryAcceptDirectPush(const std::string& sender, const uint64_t ciphertext_bytes) {
  return AdmitByBudget(push_budget_, sender, ciphertext_bytes, /*all_auto_pace=*/false) == BudgetVerdict::Admitted;
}

void AttachmentFetchWorkflow::RefundBudget(const Job& job) {
  if (!job.charged) {
    return;
  }
  budget_.Refund(job.sender, job.fields.byte_length);
  std::lock_guard lock(mutex_);
  started_since_scan_bytes_ -= std::min(started_since_scan_bytes_, job.fields.byte_length);
}

void AttachmentFetchWorkflow::SetOnChanged(ChangedCallback callback) {
  {
    std::lock_guard lock(on_changed_mu_);
    on_changed_ = std::move(callback);
  }
  change_post_->posted.store(false); // a rewire (after a reset): a post dropped before it is not waited for
}

void AttachmentFetchWorkflow::SetOnGridThumbnailReady(GridThumbnailCallback callback) {
  std::lock_guard lock(mutex_);
  on_grid_thumbnail_ready_ = std::move(callback);
}

void AttachmentFetchWorkflow::SetOnChatPreviewDone(ChatPreviewCallback callback) {
  std::lock_guard lock(mutex_);
  on_chat_preview_done_ = std::move(callback);
}

Roe<void> AttachmentFetchWorkflow::SetDek(ByteVector dek) {
  if (dek.size() != kDataEncryptionKeySize) {
    return Error("Invalid DEK size");
  }
  size_t grid_workers = 0;
  {
    std::lock_guard lock(mutex_);
    if (!dek_.empty()) {
      sodium_memzero(dek_.data(), dek_.size());
    }
    dek_ = std::move(dek);
    ++dek_generation_;
    grid_failed_.clear(); // a picture that failed may thumbnail now (another key, another hook state)
    grid_workers = ClaimGridWorkersLocked(); // the grid's jobs that waited while locked
  }
  PostGridWorkers(grid_workers);
  KickDrain(); // the downloads tapped while locked start now
  return {};
}

void AttachmentFetchWorkflow::ClearDek() {
  {
    std::lock_guard lock(mutex_);
    if (!dek_.empty()) {
      sodium_memzero(dek_.data(), dek_.size());
      dek_.clear();
    }
    ++dek_generation_;
    audio_tags_.clear(); // read from plaintext: forgotten with the view cache
    audio_tags_requested_.clear();
  }
  CancelAutomaticDownloads(); // a lock: nothing starts by itself until the next unlock and look
  if (!profile_dir_.empty()) {
    (void)WipeAllAttachmentViewCaches(profile_dir_);
  }
}

bool AttachmentFetchWorkflow::HasDek() const {
  std::lock_guard lock(mutex_);
  return dek_.size() == kDataEncryptionKeySize;
}

ByteVector AttachmentFetchWorkflow::CopyDekUnlocked() const {
  if (dek_.size() != kDataEncryptionKeySize) {
    return {};
  }
  return dek_;
}

ByteVector AttachmentFetchWorkflow::CopyDek() const {
  std::lock_guard lock(mutex_);
  return CopyDekUnlocked();
}

std::string AttachmentFetchWorkflow::JobKey(const Job& job) const {
  if (!job.key.empty()) {
    return job.key;
  }
  return job.thread_id + "|" + AttachmentHashHex(job.fields.content_hash);
}

std::string AttachmentFetchWorkflow::JobKey(const std::string& thread_id,
                                            const std::vector<uint8_t>& content_hash) const {
  return thread_id + "|" + AttachmentHashHex(content_hash);
}

AttachmentFetchWorkflow::AutoVerdict AttachmentFetchWorkflow::AutoVerdictLocked(const ContentRef& fields) const {
  const uint64_t bytes = fields.byte_length;
  if (bytes == 0 || bytes > limits_.max_receive_bytes) {
    return AutoVerdict::No; // an undeclared size is the sender's word for nothing: only a tap fetches it
  }
  if (policy_ == AttachmentDownloadPolicy::OnDemand) {
    // "Download nothing" saves data, but a voice message may be urgent and is small.
    return IsDeclaredVoiceMessage(fields.mime, fields.filename, bytes) ? AutoVerdict::Yes : AutoVerdict::No;
  }
  if (bytes <= kMaxDirectAttachmentBytes && ShouldAutoEnqueueAttachment(policy_, bytes, limits_.auto_download_max_bytes,
                                                                        /*network_allows_all_auto=*/false)) {
    return AutoVerdict::Yes; // the Smart rule, whatever the network
  }
  if (policy_ != AttachmentDownloadPolicy::AlwaysAuto) {
    return AutoVerdict::No;
  }
  if (bytes > kMaxDirectAttachmentBytes && fields.url.empty()) {
    return AutoVerdict::No; // a large file comes from the server only (the peer refuses it): no link, only a tap
  }
  if (!network_allows_all_auto_) {
    return AutoVerdict::NetworkUnknown;
  }
  return ShouldAutoEnqueueAttachment(policy_, bytes, limits_.auto_download_max_bytes, *network_allows_all_auto_)
             ? AutoVerdict::YesOnThisNetwork
             : AutoVerdict::NotOnThisNetwork;
}

AttachmentFetchWorkflow::AutoVerdict AttachmentFetchWorkflow::AutoVerdictFor(const ContentRef& fields) const {
  std::lock_guard lock(mutex_);
  return AutoVerdictLocked(fields);
}

bool AttachmentFetchWorkflow::JobQueuedLocked(const std::string& key) const {
  return queued_keys_.contains(key);
}

void AttachmentFetchWorkflow::IndexQueuedLocked(const Job& job) {
  ++queued_keys_[JobKey(job)];
  if (job.awaits_budget) {
    ++awaiting_by_sender_[job.sender];
    ++awaiting_total_;
  }
}

void AttachmentFetchWorkflow::UnindexQueuedLocked(const Job& job) {
  if (const auto found = queued_keys_.find(JobKey(job)); found != queued_keys_.end() && --found->second <= 0) {
    queued_keys_.erase(found);
  }
  if (job.awaits_budget) {
    if (const auto found = awaiting_by_sender_.find(job.sender);
        found != awaiting_by_sender_.end() && --found->second == 0) {
      awaiting_by_sender_.erase(found);
    }
    awaiting_total_ -= std::min<size_t>(awaiting_total_, 1);
  }
}

bool AttachmentFetchWorkflow::QueueIndexConsistentForTest() const {
  std::lock_guard lock(mutex_);
  std::unordered_map<std::string, int> keys;
  std::unordered_map<std::string, size_t> by_sender;
  size_t total = 0;
  for (const Job& job : queue_) {
    ++keys[JobKey(job)];
    if (job.awaits_budget) {
      ++by_sender[job.sender];
      ++total;
    }
  }
  return keys == queued_keys_ && by_sender == awaiting_by_sender_ && total == awaiting_total_;
}

bool AttachmentFetchWorkflow::RoomToAwaitBudgetLocked(const std::string& sender) const {
  const auto found = awaiting_by_sender_.find(sender);
  const size_t from_sender = found == awaiting_by_sender_.end() ? 0 : found->second;
  return from_sender < kMaxAwaitingBudgetPerSender && awaiting_total_ < kMaxAwaitingBudget;
}

std::vector<AttachmentFetchWorkflow::Job> AttachmentFetchWorkflow::TakeQueuedLocked(
    const std::function<bool(const Job&)>& matches) {
  std::vector<Job> taken;
  for (auto it = queue_.begin(); it != queue_.end();) {
    const std::string key = JobKey(*it);
    if (forced_.contains(key) || !matches(*it)) {
      ++it;
      continue;
    }
    progress_.erase(key);
    UnindexQueuedLocked(*it);
    taken.push_back(std::move(*it));
    it = queue_.erase(it);
  }
  return taken;
}

bool AttachmentFetchWorkflow::RejudgeLocked(const Job& job) const {
  return job.network_dependent && (forced_.empty() || !forced_.contains(JobKey(job)));
}

void AttachmentFetchWorkflow::HoldBackLocked(Job job, const AutoVerdict verdict) {
  const std::string key = JobKey(job);
  pending_.insert(key);
  if (verdict == AutoVerdict::NotOnThisNetwork) {
    job.charged = false; // given back by the caller
    waiting_for_network_.insert_or_assign(key, std::move(job));
  }
}

void AttachmentFetchWorkflow::KickDrain() {
  bool start = false;
  bool continue_drain = false;
  {
    std::lock_guard lock(mutex_);
    continue_drain = CatchUpEpochLocked().continue_drain;
    if (!continue_drain && !queue_.empty() && !draining_) {
      draining_ = true;
      start = true;
    }
  }
  if (continue_drain) {
    ContinueDrainOnWorker();
  } else if (start) {
    PostDrain();
  }
}

void AttachmentFetchWorkflow::PostDrain() {
  {
    std::lock_guard lock(mutex_);
    // Read before the post: a reset in between errs towards a new step, never towards waiting on a dead one.
    drain_posted_epoch_ = AppRuntime::TeardownEpoch();
  }
  if (!AppRuntime::PostWorkerNormal([this]() { DrainQueue(); })) {
    std::lock_guard lock(mutex_);
    drain_posted_epoch_.reset();
    draining_ = false; // refused (no runtime, or a teardown under way): the next enqueue or kick drains again
  }
}

AttachmentFetchWorkflow::CaughtUp AttachmentFetchWorkflow::CatchUpEpochLocked() {
  CaughtUp caught;
  const uint64_t now = AppRuntime::TeardownEpoch();
  if (now == epoch_) {
    return caught;
  }
  epoch_ = now;
  // A profile reset ran since: the transfers of the run before (their posts may have been dropped with it, and their
  // bytes are not this run's to store) wind down as cancelled ones do. A new download of the same bytes waits for their
  // end, or for kCancelledTransferBoundMs; ActiveIsLocked already refuses them.
  const int64_t now_ms = NowMsLocked();
  for (const auto& [key, token] : active_) {
    winding_down_.insert_or_assign(key, WindingDown{.token = token, .since_ms = now_ms});
    progress_.erase(key);
    forced_.erase(key);
  }
  active_.clear();
  if (drain_holder_continued_) {
    caught.continue_drain = ReleaseDrainLocked(drain_holder_token_);
  }
  if (draining_ && drain_posted_epoch_ && *drain_posted_epoch_ != now) {
    // The drain step posted before the reset never runs: the drain is free again.
    draining_ = false;
    drain_posted_epoch_.reset();
  }
  return caught;
}

void AttachmentFetchWorkflow::EnqueueFromMessage(const std::string& thread_id, const ThreadMessage& message,
                                                 const bool force) {
  if (message.content_type != ChatContentType::Attachment) {
    return;
  }
  auto fields = ChatPayloadCodec::DecodeAttachmentJson(message.payload_json);
  if (!fields) {
    return;
  }
  EnqueueJob(Job{.thread_id = thread_id,
                 .message_id = message.id,
                 .sender = message.sender_contact_id,
                 .fields = std::move(*fields)},
             force);
}

void AttachmentFetchWorkflow::EnqueueJob(Job job, const bool force) {
  if (profile_dir_.empty() || job.thread_id.empty()) {
    return;
  }
  {
    std::lock_guard lock(mutex_);
    if (!force && dek_.size() != kDataEncryptionKeySize) {
      return; // locked: nothing is queued by itself (not marked either); the chat's look after the unlock queues it
    }
    if (deleting_.contains(AttachmentHashHex(job.fields.content_hash))) {
      deferred_jobs_.emplace_back(std::move(job), force); // judged once the delete is done
      return;
    }
  }
  AttachmentFetchContext fetch_context;
  fetch_context.thread_id = job.thread_id;
  fetch_context.store = store_;
  fetch_context.peer_client = peer_client_;
  fetch_context.profile_data_dir = profile_dir_;
  if (!CanFetchAttachment(job.fields, fetch_context)) {
    return;
  }
  if (const auto content = Content(); content && AttachmentBlobExists(*content, job.fields.content_hash)) {
    return;
  }
  if (job.fields.byte_length > Limits().max_receive_bytes) {
    return; // never downloaded, even on request: the card says it is too large
  }

  const std::string key = JobKey(job);
  job.key = key;
  if (!force && suppression_ && suppression_->IsSuppressed(job.thread_id, job.fields.content_hash)) {
    MarkPending(key);
    return;
  }
  job.network_dependent = false;
  job.charged = false;
  job.awaits_budget = false;
  if (!force) {
    const AutoVerdict verdict = AutoVerdictFor(job.fields);
    if (verdict == AutoVerdict::No) {
      MarkPending(key);
      return;
    }
    if (verdict == AutoVerdict::NotOnThisNetwork) {
      {
        std::lock_guard lock(mutex_);
        if (active_.contains(key) || JobQueuedLocked(key)) {
          return; // queued before the network changed: judged again when it starts
        }
        if (!failed_.contains(key) && !throttled_.contains(key)) {
          waiting_for_network_.insert_or_assign(key, job); // comes by itself once the network allows it
        }
      }
      MarkPending(key);
      return;
    }
    job.network_dependent = verdict != AutoVerdict::Yes;
    bool already_throttled = false;
    {
      std::lock_guard lock(mutex_);
      // Already downloading or queued: a repeat look must not spend the sender's budget again.
      if (active_.contains(key) || JobQueuedLocked(key)) {
        return;
      }
      already_throttled = throttled_.contains(key);
    }
    // A full store leaves the file as a "Download" row. A job waiting for the network to be known is charged when it is
    // judged, right before it starts. A file over its sender's minute waits queued and is charged when the minute
    // allows (Kenneth 2026-11-29: downloaded slowly in the background, whoever sent it).
    BudgetVerdict admit = BudgetVerdict::Admitted;
    if (!already_throttled && verdict != AutoVerdict::NetworkUnknown) {
      admit = AdmitAutoDownload(job.sender, job.fields.byte_length);
    }
    if (admit == BudgetVerdict::OverPace && !already_throttled) {
      job.awaits_budget = true;
    } else if (already_throttled || admit != BudgetVerdict::Admitted) {
      {
        std::lock_guard lock(mutex_);
        throttled_.insert(key);
      }
      MarkPending(key);
      return;
    }
    job.charged = verdict != AutoVerdict::NetworkUnknown && !job.awaits_budget;
  }

  bool should_start = false;
  bool duplicate = false;
  bool continue_drain = false;
  {
    std::lock_guard lock(mutex_);
    continue_drain = CatchUpEpochLocked().continue_drain;
    if (job.awaits_budget && !active_.contains(key) && !JobQueuedLocked(key) && !RoomToAwaitBudgetLocked(job.sender)) {
      return; // no room to wait: not recorded (nothing was charged); a later look queues it
    }
    pending_.erase(key);
    throttled_.erase(key); // asked for (or allowed): no longer held back
    waiting_for_network_.erase(key);
    duplicate = active_.contains(key) || JobQueuedLocked(key);
    if (force) {
      // A tap: it starts whatever the network, also one queued by itself or waiting in the large-file lane (the
      // drain and the lane judge it again right before it starts, and skip the network for a forced one).
      forced_.insert(key);
    }
    if (duplicate && force) {
      should_start = !draining_;
      draining_ = true;
    }
    if (!duplicate) {
      failed_.erase(key);
      queue_.push_back(job);
      IndexQueuedLocked(job);
      should_start = !draining_;
      draining_ = true;
    }
  }
  if (duplicate) {
    RefundBudget(job); // queued by another look meanwhile: this one spent nothing
  } else if (force) {
    // A tap on Download (or Retry): the card is the ring from this turn on. The state is Downloading as soon as the job
    // is queued, whatever the drain does with it (it may wait for a cancelled transfer of the same bytes to end, a
    // minute at most): without this the chat redraws at its next unrelated sync (B248).
    NotifyChanged();
  }
  if (continue_drain) {
    ContinueDrainOnWorker(); // the drain held by a transfer of the run before a reset goes on, this job included
  } else if (should_start) {
    PostDrain();
  }
}

int AttachmentFetchWorkflow::TierLocked(const Job& job) const {
  if (!forced_.empty() && forced_.contains(JobKey(job))) {
    return 1; // tapped
  }
  return job.sender == kLocalSelfContactId ? 3 : 2; // from another of the account's devices : from someone else
}

void AttachmentFetchWorkflow::DrainQueue() {
  // This pass: the senders whose minute is spent (a job of theirs was just refused by the automatic limits). Their jobs
  // not charged yet are skipped, others' go on; a wake is set for when the window has moved on.
  std::unordered_set<std::string> over_budget_senders;
  for (;;) {
    std::optional<Job> candidate;
    bool candidate_rejudged = false;
    bool awaits_cancelled_end = false;
    std::vector<Job> held_back;
    {
      std::lock_guard lock(mutex_);
      drain_posted_epoch_.reset(); // this step runs
      // A transfer of the run before a reset holds nothing: this is the drain now.
      (void)CatchUpEpochLocked();
      if (dek_.size() != kDataEncryptionKeySize) {
        draining_ = false; // locked: nothing starts (its bytes could not be stored); SetDek kicks the drain again
        return;
      }
      const int64_t now_ms = winding_down_.empty() ? 0 : NowMsLocked();
      // Whether a cancelled transfer of the same bytes (this chat's or another's: they share the relay download's
      // temporary file) has not ended yet. One past its bound is taken as ended.
      const auto winding_down = [&](const Job& job) {
        if (winding_down_.empty()) {
          return false;
        }
        const std::string key = JobKey(job);
        const std::string_view bytes = std::string_view(key).substr(key.rfind('|')); // "|" + the hash's hex
        bool waits = false;
        for (auto it = winding_down_.begin(); it != winding_down_.end();) {
          if (!std::string_view(it->first).ends_with(bytes)) {
            ++it;
          } else if (now_ms - it->second.since_ms >= kCancelledTransferBoundMs) {
            it = winding_down_.erase(it); // its end never came (a dropped post, a peer that never answered)
          } else {
            waits = true;
            ++it;
          }
        }
        awaits_cancelled_end = awaits_cancelled_end || waits;
        return waits;
      };
      // Every queued job that depends on the network is judged again here (unless a tap forced it): the network may
      // have changed since it was queued. One that may not start now becomes a Download row; one waiting for the
      // network to be known stays queued, not judged.
      std::optional<size_t> first_of_tier[4];
      for (auto it = queue_.begin(); it != queue_.end();) {
        const AutoVerdict verdict = RejudgeLocked(*it) ? AutoVerdictLocked(it->fields) : AutoVerdict::Yes;
        if (verdict == AutoVerdict::NetworkUnknown) {
          ++it;
          continue;
        }
        if (verdict != AutoVerdict::Yes && verdict != AutoVerdict::YesOnThisNetwork) {
          UnindexQueuedLocked(*it);
          held_back.push_back(*it);
          HoldBackLocked(std::move(*it), verdict);
          it = queue_.erase(it);
          continue;
        }
        const int tier = TierLocked(*it);
        // A job not charged yet needs its sender's limits when it starts (a tapped one never does): skipped while they
        // are spent this pass. A file whose cancelled transfer has not ended waits for that end (which kicks the drain),
        // or for its bound (the budget wake comes back for it).
        const bool skipped =
            (tier != 1 && !it->charged && over_budget_senders.contains(it->sender)) || winding_down(*it);
        if (!skipped && !first_of_tier[tier]) {
          first_of_tier[tier] = static_cast<size_t>(it - queue_.begin());
        }
        ++it;
      }
      // Tapped first; then others' files, first come first served; the own devices' after them, but one of theirs
      // after every kOthersBeforeOwnFloor of the others' so they are never starved; back to back when no other waits.
      std::optional<size_t> pick = first_of_tier[1];
      if (!pick && first_of_tier[3] && others_since_own_ >= kOthersBeforeOwnFloor) {
        pick = first_of_tier[3];
      }
      if (!pick) {
        pick = first_of_tier[2] ? first_of_tier[2] : first_of_tier[3];
      }
      if (pick) {
        candidate = queue_[*pick]; // stays queued until it starts: a repeat look sees it, a cancel removes it
        candidate_rejudged = RejudgeLocked(*candidate);
      } else {
        draining_ = false;
      }
    }
    for (const Job& job : held_back) {
      RefundBudget(job);
    }
    if (!held_back.empty()) {
      NotifyChanged();
    }
    if (!candidate) {
      if (!over_budget_senders.empty() || awaits_cancelled_end) {
        ScheduleBudgetWake();
      }
      return;
    }
    Job job = std::move(*candidate);
    const std::string key = JobKey(job);
    bool charged_now = false;
    if (!job.charged && (candidate_rejudged || (job.awaits_budget && !IsForced(key)))) {
      // Queued before any network was known (judged only now), or while its sender's minute was spent: the automatic
      // limits apply now.
      const BudgetVerdict admit = AdmitAutoDownload(job.sender, job.fields.byte_length);
      if (admit == BudgetVerdict::OverPace) {
        over_budget_senders.insert(job.sender); // it waits queued (not a Download row): started when the minute allows
        continue;
      }
      if (admit != BudgetVerdict::Admitted) {
        // A full store: this file and every other one waiting for the automatic limits that the same cap stops (one
        // whose cap is no higher: a small file's cap stops the large ones too) become Download rows in one pass, not
        // one rescan per file.
        {
          std::lock_guard lock(mutex_);
          const auto disk_cap = [this](const uint64_t bytes) {
            return bytes > kMaxDirectAttachmentBytes ? limits_.auto_download_disk_cap_bytes
                                                     : limits_.auto_download_small_disk_cap_bytes;
          };
          const uint64_t full_at = disk_cap(job.fields.byte_length);
          std::erase_if(queue_, [&](const Job& queued) {
            const bool held =
                KeyIs(key, queued.thread_id, queued.fields.content_hash) ||
                (queued.awaits_budget && !queued.charged && disk_cap(queued.fields.byte_length) <= full_at &&
                 (forced_.empty() || !forced_.contains(JobKey(queued))));
            if (!held) {
              return false;
            }
            const std::string held_key = JobKey(queued);
            UnindexQueuedLocked(queued);
            throttled_.insert(held_key);
            progress_.erase(held_key);
            if (!active_.contains(held_key) && !failed_.contains(held_key)) {
              pending_.insert(held_key);
            }
            return true;
          });
        }
        NotifyChanged();
        continue;
      }
      job.charged = true;
      job.awaits_budget = false;
      charged_now = true;
    }
    bool started = false;
    bool locked = false;
    const bool on_lane = lane_ && job.fields.byte_length > kMaxDirectAttachmentBytes;
    // A download on the drain's own worker continues the drain when it ends, or when it is cancelled (first of the two).
    std::shared_ptr<std::atomic<bool>> continued = on_lane ? nullptr : std::make_shared<std::atomic<bool>>(false);
    {
      std::lock_guard lock(mutex_);
      locked = dek_.size() != kDataEncryptionKeySize;
      if (locked) {
        draining_ = false; // locked meanwhile: it stays queued, SetDek kicks the drain again
      }
      const auto queued = locked ? queue_.end() : std::find_if(queue_.begin(), queue_.end(), [&](const Job& item) {
        return KeyIs(key, item.thread_id, item.fields.content_hash);
      });
      if (queued != queue_.end()) {
        UnindexQueuedLocked(*queued);
        queue_.erase(queued);
        job.token = ++last_token_;
        active_.insert_or_assign(key, job.token);
        if (continued) {
          drain_holder_token_ = job.token;
          drain_holder_continued_ = continued;
        }
        started = true;
        job.queued_behind = queue_.size();
        const int tier = TierLocked(job);
        if (tier == 2) {
          ++others_since_own_;
        } else if (tier == 3) {
          others_since_own_ = 0;
        }
      }
    }
    if (!started) {
      if (charged_now) {
        RefundBudget(job); // cancelled (message deleted) while the limits were asked, or locked meanwhile
      }
      if (locked) {
        return;
      }
      continue;
    }
    if (on_lane) {
      // A large download goes to its own lane (one at a time) and the drain goes on with the small ones: the
      // queue is not held for minutes by one big file. The lane drops a job it has not run when it stops (posted after
      // its stop, or still waiting at its Shutdown): the ticket's end then lets go of the file's key, which a cancel or a
      // tap again would otherwise wait on for the rest of the run.
      struct LaneTicket {
        LaneTicket() = default;
        LaneTicket(const LaneTicket&) = delete;
        LaneTicket& operator=(const LaneTicket&) = delete;
        ~LaneTicket() {
          if (!ran) {
            workflow->LaneJobDropped(job);
          }
        }
        AttachmentFetchWorkflow* workflow = nullptr;
        Job job;
        bool ran = false;
      };
      auto ticket = std::make_shared<LaneTicket>();
      ticket->workflow = this;
      ticket->job = std::move(job);
      lane_->Post(LargeTransferLane::Direction::Download, [this, ticket]() {
        ticket->ran = true;
        Job job = std::move(ticket->job);
        // It may have waited behind another large file: judged again now, unless a tap forced it meanwhile (a running
        // one is never stopped).
        bool start = true;
        bool cancelled = false;
        bool requeued = false;
        {
          std::lock_guard lock(mutex_);
          const std::string key = JobKey(job);
          cancelled = !ActiveIsLocked(key, job.token); // cancelled while it waited (a tap on its ring, a delete)
          if (!cancelled && dek_.size() != kDataEncryptionKeySize) {
            // Locked while it waited: not started (its bytes could not be stored). A tapped one goes back to the front
            // of the queue and starts at the unlock; one that came by itself goes (the chat's look queues it again).
            start = false;
            active_.erase(key);
            progress_.erase(key);
            if (forced_.contains(key)) {
              queue_.insert(queue_.begin(), job); // still charged if it was: given back only if it never starts
              IndexQueuedLocked(job);
              requeued = true;
            }
          } else if (!cancelled && RejudgeLocked(job)) {
            const AutoVerdict verdict = AutoVerdictLocked(job.fields);
            if (verdict != AutoVerdict::Yes && verdict != AutoVerdict::YesOnThisNetwork) {
              start = false;
              active_.erase(key);
              HoldBackLocked(job, verdict);
            }
          }
        }
        if (cancelled) {
          CancelledTransferEnded(job); // never fetched
          return;
        }
        if (!start) {
          if (!requeued) {
            RefundBudget(job);
          }
          NotifyChanged();
          return;
        }
        RunJobAsync(std::move(job), []() {});
      });
      ContinueDrainOnWorker();
      return;
    }
    RunJobAsync(std::move(job), [this, continued]() {
      if (!continued->exchange(true)) {
        ContinueDrainOnWorker(); // not continued by a cancel already
      }
    });
    return;
  }
}

void AttachmentFetchWorkflow::ContinueDrainOnWorker() {
  // Never run here: this may be the thread a peer answered on (the mesh pump), and the next job's server download would
  // run on it. Refused (no runtime, a teardown under way): the queue starts again with the next enqueue or kick.
  PostDrain();
}

bool AttachmentFetchWorkflow::IsForced(const std::string& key) const {
  std::lock_guard lock(mutex_);
  return forced_.contains(key);
}

void AttachmentFetchWorkflow::ScheduleBudgetWake() {
  std::function<void(int64_t, std::function<void()>)> schedule;
  uint64_t lost_timer = 0;
  uint64_t generation = 0;
  {
    std::lock_guard lock(mutex_);
    // A wake set in this teardown epoch will come (late, at worst, while the app is in the background). One set before a
    // reset never does (the timer runs only on an open gate and in the epoch it was set in), so another is set.
    const uint64_t epoch = AppRuntime::TeardownEpoch();
    if (budget_wake_pending_ && budget_wake_epoch_ == epoch) {
      return;
    }
    budget_wake_pending_ = true;
    budget_wake_epoch_ = epoch;
    lost_timer = std::exchange(budget_wake_timer_, 0);
    schedule = budget_wake_for_test_;
    generation = ++budget_wake_generation_; // the old one, should it come after all, does nothing
  }
  if (lost_timer != 0) {
    AppRuntime::CancelCoordinatorTimer(lost_timer); // of the run before: nothing to cancel, unless the reset kept it
  }
  // The automatic limits count one minute back from now: a minute on, at least the oldest start has left the window.
  auto wake = [this, generation]() {
    {
      std::lock_guard lock(mutex_);
      if (generation != budget_wake_generation_) {
        return; // stopped since (CancelAutomaticDownloads): it does nothing
      }
      budget_wake_pending_ = false;
      budget_wake_timer_ = 0;
    }
    KickDrain();
  };
  if (schedule) {
    schedule(kAutoDownloadBudgetWindowMs, std::move(wake));
    return;
  }
  const uint64_t timer =
      AppRuntime::ScheduleCoordinatorOneShot(std::chrono::milliseconds(kAutoDownloadBudgetWindowMs), std::move(wake));
  std::lock_guard lock(mutex_);
  if (timer == 0) {
    budget_wake_pending_ = false; // no runtime: none was set (the next enqueue or kick drains again)
    return;
  }
  budget_wake_timer_ = timer;
}

void AttachmentFetchWorkflow::SetBudgetWakeForTest(
    std::function<void(int64_t delay_ms, std::function<void()> wake)> schedule) {
  std::lock_guard lock(mutex_);
  budget_wake_for_test_ = std::move(schedule);
}

void AttachmentFetchWorkflow::RunJobAsync(Job job, std::function<void()> on_done) {
  const std::string key = JobKey(job);
  const int64_t started_ms = util::MonotonicNowMs();
  const uint64_t declared_bytes = job.fields.byte_length;
  AttachmentFetchContext context;
  context.thread_id = job.thread_id;
  context.store = store_;
  context.contacts = contacts_;
  context.identity = identity_;
  context.peer_client = peer_client_;
  context.profile_data_dir = profile_dir_;
  context.allow_local_cdn_for_test = allow_local_cdn_for_test_;
  context.run_peer_answer_inline_for_test = run_peer_answer_inline_for_test_;
  context.source = std::make_shared<std::atomic<AttachmentFetchSource>>(AttachmentFetchSource::None);
  // Percent of the CDN download for the card; a cancel (a tap on the ring, a deleted message) ends the transfer. Only
  // this transfer's own token counts: a newer download of the same file never keeps a cancelled one going.
  context.progress = [this, key, token = job.token](const uint64_t done, const uint64_t total) {
    if (lane_ && lane_->Stopping()) {
      return false; // the app is shutting down
    }
    const int percent = total > 0 ? static_cast<int>(std::min<uint64_t>(100, done * 100 / total)) : 0;
    bool notify = false;
    {
      std::lock_guard lock(mutex_);
      if (!ActiveIsLocked(key, token)) {
        return false;
      }
      notify = SetProgressLocked(key, percent);
    }
    if (notify) {
      NotifyProgress(key, percent);
    }
    return true;
  };

  // A copy of the fields for the call: the callback below moves `job` away, and the arguments of one call are
  // evaluated before it runs (reading job.fields there found them already moved-from: no url, no hash).
  const ContentRef fields = job.fields;
  // Download, decrypt and store, all of it, also if the app goes to the background meanwhile (released with the
  // last copy of the callbacks below).
  auto background = std::make_shared<BackgroundActivity>("attachment download");
  FetchAndDecryptAttachmentAsync(
      fields, context,
      [this, key, job = std::move(job), on_done = std::move(on_done), started_ms, declared_bytes, background,
       source = context.source](Roe<std::vector<uint8_t>> plaintext) mutable {
        // No runtime (start-up, quit): it finishes right here, which may be the thread the peer answered on (the
        // mesh pump): the job is still recorded (failed, so a later look queues it again) but no metric is written.
        const bool running = AppRuntime::IsRunning();
        auto finish_job = [this, key, job = std::move(job), on_done = std::move(on_done),
                           plaintext = std::move(plaintext), started_ms, declared_bytes,
                           background = std::move(background), source = std::move(source),
                           emit_metrics = running]() mutable {
          // Reported at the end, after the bytes are stored, so the peak covers the whole receive.
          const auto report = [&](const bool ok) {
            if (emit_metrics) {
              EmitAttachmentTransferMetric("receive", declared_bytes, util::MonotonicNowMs() - started_ms, ok);
            }
          };
          const auto fetch_metric = [&](const ShareWord result) {
            if (emit_metrics) {
              EmitAttachmentFetchMetric(source->load(), util::MonotonicNowMs() - started_ms, declared_bytes, result,
                                        job.queued_behind, job.sender == kLocalSelfContactId);
            }
          };
          // A cancelled job (a tap on its ring, a deleted message, a cleared history) ends without a trace: a transfer
          // that came back as an error is not a failure to show, and its percent went with the cancel. Only then may
          // a new download of the same file start.
          const auto end_cancelled = [&] {
            fetch_metric("cancelled");
            CancelledTransferEnded(job);
            if (on_done) {
              on_done();
            }
          };
          bool cancelled = false;
          {
            std::lock_guard lock(mutex_);
            cancelled = !ActiveIsLocked(key, job.token);
          }
          if (cancelled) {
            end_cancelled();
            return;
          }
          // Every answer of the relay spends one of the file's few downloads (expired, used up and deleted all look
          // the same 404): after one, no automatic retry asks again; the card's Download button does
          // (RetryDownload). A failure that never reached it (offline, no DNS, no connection) spent nothing.
          const auto end_failed = [&](const bool spent, const ShareWord result) {
            if (!EndTransfer(job, spent ? TransferEnd::FailedSpent : TransferEnd::Failed)) {
              end_cancelled(); // cancelled meanwhile: no failure, nothing suppressed
              return;
            }
            report(false);
            fetch_metric(result);
            if (on_done) {
              on_done();
            }
          };
          if (!plaintext) {
            end_failed(FetchFailureReachedTheServer(plaintext.error()),
                       IsAttachmentFetchNotReady(plaintext.error()) ? ShareWord("not_ready") : ShareWord("failed"));
            return;
          }
          const ByteVector bytes = std::move(*plaintext); // no second whole-file copy
          const ByteVector dek_copy = CopyDek();
          const std::shared_ptr<CasStore> content = Content();
          if (dek_copy.empty() || !content) {
            end_failed(/*spent=*/true, "not_stored"); // the bytes came, so the download was spent
            return;
          }
          // Content-addressed: the same bytes may be stored for another chat already. A cancel takes back only an
          // object this transfer creates (claimed under the lock, before the write).
          const bool owns = ClaimFetchWrite(job.fields.content_hash, *content);
          if (auto saved = SaveAttachmentPlaintext(*content, job.fields.content_hash, job.fields.mime, bytes,
                                                   job.fields.filename, dek_copy);
              !saved) {
            EndFetchWrite(job, *content, owns, /*take_back=*/false);
            end_failed(/*spent=*/true, "not_stored");
            return;
          }
          const uint64_t size_hint = job.fields.byte_length > 0 ? job.fields.byte_length : bytes.size();
          // A small file is ready to show at once. A large one is stored encrypted only: its plaintext view (and a
          // video's poster) is made when the person opens it, on a worker, and only for that session.
          if (size_hint <= kMaxDirectAttachmentBytes &&
              AttachmentAllowsInlinePrivateView(job.fields.mime, size_hint, Limits().max_receive_bytes)) {
            // From the bytes just decrypted, not read back from the store (that held the file two more times).
            (void)StoreAttachmentViewBytes(profile_dir_, job.thread_id, job.fields.content_hash, job.fields.mime,
                                           job.fields.filename, bytes);
          }
          MaybeBuildPoster(job.thread_id, job.fields);
          MaybeBuildImageThumbnail(job.thread_id, job.fields, bytes); // from the bytes in hand, no second decrypt
          // Cancelled while writing: take back what was just written (before a new download of it may start).
          const bool ended_ready = EndTransfer(job, TransferEnd::Ready);
          EndFetchWrite(job, *content, owns, /*take_back=*/!ended_ready);
          if (!ended_ready) {
            end_cancelled();
            return;
          }
          report(true);
          fetch_metric("ok");
          if (on_done) {
            on_done();
          }
        };
        // Amp blob completions may arrive off-worker; keep SQLite/DEK work on Normal.
        if (running) {
          AppRuntime::PostWorkerNormal(std::move(finish_job));
        } else {
          finish_job();
        }
      });
}

int64_t AttachmentFetchWorkflow::NowMsLocked() const {
  return clock_ ? clock_() : SteadyNowMs();
}

void AttachmentFetchWorkflow::SetProgress(const std::string& key, const int percent) {
  bool notify = false;
  {
    std::lock_guard lock(mutex_);
    notify = SetProgressLocked(key, percent);
  }
  if (notify) {
    NotifyProgress(key, percent);
  }
}

bool AttachmentFetchWorkflow::SetProgressLocked(const std::string& key, const int percent) {
  auto& progress = progress_[key];
  if (progress.latest == percent) {
    return false;
  }
  progress.latest = percent; // a refresh for any reason shows it
  // Every notification redraws the whole chat: one only at least five points on from the last told (the end at
  // once), and progress of all downloads together at most every kProgressNotifyGapMs. A step held back is told by
  // the next one after the gap; the last one by the end's state change, which is never held back.
  if (percent < 100 && percent - progress.told < 5) {
    return false;
  }
  const int64_t now_ms = NowMsLocked();
  if (last_progress_notify_ms_ && now_ms - *last_progress_notify_ms_ < kProgressNotifyGapMs) {
    return false;
  }
  last_progress_notify_ms_ = now_ms;
  progress.told = percent;
  return true;
}

int AttachmentFetchWorkflow::ProgressPercent(const std::string& thread_id,
                                             const std::vector<uint8_t>& content_hash) const {
  return ProgressPercentForKey(JobKey(thread_id, content_hash));
}

int AttachmentFetchWorkflow::ProgressPercentForKey(const std::string& key) const {
  std::lock_guard lock(mutex_);
  const auto found = progress_.find(key);
  return found == progress_.end() ? -1 : found->second.latest;
}

bool AttachmentFetchWorkflow::ActiveIsLocked(const std::string& key, const uint64_t token) const {
  const auto found = active_.find(key);
  // Every entry of active_ was started in epoch_ (CatchUpEpochLocked runs before one starts): once the epoch has moved,
  // none is of this run, also before the next look catches up.
  return found != active_.end() && found->second == token && epoch_ == AppRuntime::TeardownEpoch();
}

bool AttachmentFetchWorkflow::StopActiveLocked(const std::string& key) {
  const auto found = active_.find(key);
  if (found == active_.end()) {
    return false;
  }
  const uint64_t token = found->second;
  winding_down_.insert_or_assign(key, WindingDown{.token = token, .since_ms = NowMsLocked()});
  active_.erase(found);
  return ReleaseDrainLocked(token);
}

bool AttachmentFetchWorkflow::ReleaseDrainLocked(const uint64_t token) {
  if (!drain_holder_continued_ || drain_holder_token_ != token) {
    return false;
  }
  std::shared_ptr<std::atomic<bool>> continued = std::move(drain_holder_continued_);
  drain_holder_token_ = 0;
  return !continued->exchange(true); // false: its end continued the drain already
}

bool AttachmentFetchWorkflow::EndTransfer(const Job& job, const TransferEnd end) {
  const std::string key = JobKey(job);
  {
    std::lock_guard lock(mutex_);
    if (!ActiveIsLocked(key, job.token)) {
      return false;
    }
    if (end == TransferEnd::FailedSpent && suppression_ && !job.fields.url.empty()) {
      // Under the lock, with the check: a cancel and a new tap (which clears the suppression) cannot come between.
      (void)suppression_->Suppress(job.thread_id, job.fields.content_hash);
    }
    progress_.erase(key);
    active_.erase(key);
    forced_.erase(key);
    pending_.erase(key);
    if (end == TransferEnd::Ready) {
      failed_.erase(key);
    } else {
      failed_.insert(key);
    }
  }
  NotifyChanged();
  return true;
}

void AttachmentFetchWorkflow::CancelledTransferEnded(const Job& job) {
  const std::string key = JobKey(job);
  bool ended = false;
  {
    std::lock_guard lock(mutex_);
    if (const auto found = winding_down_.find(key); found != winding_down_.end() && found->second.token == job.token) {
      winding_down_.erase(found);
      ended = true;
    } else if (const auto stale = active_.find(key); stale != active_.end() && stale->second == job.token) {
      // Of the run before a reset, ended before a look caught up: nothing waits for it any more.
      active_.erase(stale);
      ended = true;
    }
    if (!active_.contains(key)) {
      progress_.erase(key);
    }
  }
  if (ended) {
    KickDrain(); // a new download of the file may have waited for this end
  }
}

void AttachmentFetchWorkflow::LaneJobDropped(const Job& job) {
  const std::string key = JobKey(job);
  bool was_running = false;
  {
    std::lock_guard lock(mutex_);
    if (ActiveIsLocked(key, job.token)) {
      // Not requeued: a stopped lane would drop it again at once. The chat's look (or a tap) asks again.
      active_.erase(key);
      forced_.erase(key);
      progress_.erase(key);
      was_running = true;
    }
  }
  if (was_running) {
    RefundBudget(job);
    NotifyChanged();
    return;
  }
  CancelledTransferEnded(job); // cancelled while it waited: it has ended, never fetched
}

bool AttachmentFetchWorkflow::ClaimFetchWrite(const std::vector<uint8_t>& content_hash, const CasStore& content) {
  const std::string hex = AttachmentHashHex(content_hash);
  std::lock_guard lock(mutex_);
  if (const auto found = fetch_writes_.find(hex); found != fetch_writes_.end()) {
    found->second = true; // another transfer is creating them: this one relies on them too
    return false;
  }
  if (AttachmentBlobExists(content, content_hash)) {
    return false; // stored before (another chat's download, a send, an AI image): never this transfer's to take back
  }
  fetch_writes_.emplace(hex, false);
  return true;
}

void AttachmentFetchWorkflow::EndFetchWrite(const Job& job, CasStore& content, const bool owns, const bool take_back) {
  const std::string hex = AttachmentHashHex(job.fields.content_hash);
  {
    std::lock_guard lock(mutex_);
    const auto found = owns ? fetch_writes_.find(hex) : fetch_writes_.end();
    const bool relied_on = found != fetch_writes_.end() && found->second;
    if (found != fetch_writes_.end()) {
      fetch_writes_.erase(found);
    }
    // Under the lock, as the local delete does: a send storing the same bytes (AcquireBytesForSend) came first and
    // keeps them, or comes after and writes them again.
    if (take_back && owns && !relied_on && !bytes_in_use_.contains(hex)) {
      (void)content.Delete(CasRealm::Private, job.fields.content_hash); // the object id is the content hash (R016)
      AttachmentPlaintextMemoryCache::Instance().Erase(hex);
    }
  }
  if (take_back) {
    DeleteThreadViewFiles(profile_dir_, job.thread_id, job.fields.content_hash, job.fields.mime, job.fields.filename);
  }
}

void AttachmentFetchWorkflow::MarkPending(const std::string& key) {
  {
    std::lock_guard lock(mutex_);
    if (active_.contains(key)) {
      return;
    }
    if (JobQueuedLocked(key)) {
      return;
    }
    if (failed_.contains(key)) {
      return;
    }
    if (!pending_.insert(key).second) {
      return;
    }
  }
  NotifyChanged();
}

void AttachmentFetchWorkflow::NotifyChanged() {
  PostChange(/*state=*/true, {}, 0);
}

void AttachmentFetchWorkflow::NotifyProgress(const std::string& key, const int percent) {
  PostChange(/*state=*/false, key, percent);
}

void AttachmentFetchWorkflow::PostChange(const bool state, const std::string& key, const int percent) {
  // No runtime (start-up, quit): no post. The caller may be the mesh pump with the mesh's io lock (a peer answer's
  // "not ready" end), and a post wakes the UI event loop (B248's lock class). The flag is left alone.
  ChangedCallback callback;
  {
    std::lock_guard lock(on_changed_mu_);
    callback = on_changed_;
  }
  if (!callback || !AppRuntime::IsRunning()) {
    return;
  }
  {
    std::lock_guard lock(change_post_->mu);
    if (state) {
      change_post_->state = true;
    } else {
      change_post_->progress[key] = percent; // the latest percent of each key
    }
  }
  {
    std::lock_guard lock(mutex_);
    // One waits on the UI thread already: it reads the state when it runs, this change included. Unless it was posted
    // before a reset: the gate skips it, so this change posts again.
    const uint64_t epoch = AppRuntime::TeardownEpoch();
    if (change_post_->posted.load() && change_post_->epoch == epoch) {
      return;
    }
    change_post_->posted.store(true);
    change_post_->epoch = epoch;
  }
  const bool posted = AppRuntime::PostUI([cb = std::move(callback), post = change_post_]() {
    post->posted.store(false); // first: a change while the callback reads the state posts one more
    AttachmentFetchWorkflow::Change change;
    bool state = false;
    {
      std::lock_guard lock(post->mu);
      state = post->state;
      change.progress.swap(post->progress);
      post->state = false;
    }
    if (!state && change.progress.empty()) {
      return; // an earlier task told it already (the change came while it ran)
    }
    change.progress_only = !state;
    if (cb) {
      cb(change);
    }
  });
  if (!posted) {
    // Refused (a teardown under way): nothing waits on the UI thread. What it was to tell stays recorded for the next.
    std::lock_guard lock(mutex_);
    change_post_->posted.store(false);
  }
}

void AttachmentFetchWorkflow::NotifyGridThumbnailReady(const std::string& thread_id,
                                                       const std::vector<uint8_t>& content_hash) {
  GridThumbnailCallback callback;
  {
    std::lock_guard lock(mutex_);
    callback = on_grid_thumbnail_ready_;
  }
  if (!callback) {
    return;
  }
  AppRuntime::PostUI(
      [callback = std::move(callback), thread_id, content_hash]() { callback(thread_id, content_hash); });
}

void AttachmentFetchWorkflow::NotifyChatPreviewDone(const std::string& thread_id,
                                                    const std::vector<uint8_t>& content_hash, const bool made) {
  ChatPreviewCallback callback;
  {
    std::lock_guard lock(mutex_);
    callback = on_chat_preview_done_;
  }
  if (!callback) {
    return;
  }
  AppRuntime::PostUI(
      [callback = std::move(callback), thread_id, content_hash, made]() { callback(thread_id, content_hash, made); });
}

AttachmentFetchWorkflow::DownloadState AttachmentFetchWorkflow::StateFor(const std::string& thread_id,
                                                                         const ContentRef& fields) const {
  const std::vector<uint8_t>& content_hash = fields.content_hash;
  const uint64_t byte_length = fields.byte_length;
  if (profile_dir_.empty() || thread_id.empty() || content_hash.size() != kAttachmentContentHashSize) {
    return DownloadState::Failed;
  }
  // Deleted from this chat (Me → Storage) while another chat keeps the bytes: "Download" here, not Ready.
  if (const auto content = Content();
      content && !SuppressedIn(thread_id, content_hash) && AttachmentBlobExists(*content, content_hash)) {
    return DownloadState::Ready;
  }
  const std::string key = JobKey(thread_id, content_hash);
  std::lock_guard lock(mutex_);
  if (byte_length > limits_.max_receive_bytes) {
    return DownloadState::TooLarge;
  }
  if (failed_.contains(key)) {
    return DownloadState::Failed;
  }
  if (active_.contains(key)) {
    return DownloadState::Downloading;
  }
  if (JobQueuedLocked(key)) {
    return DownloadState::Downloading;
  }
  if (pending_.contains(key)) {
    return DownloadState::Pending;
  }
  if (suppression_ && suppression_->IsSuppressed(thread_id, content_hash)) {
    return DownloadState::Pending;
  }
  if (throttled_.contains(key)) {
    return DownloadState::Pending;
  }
  // Not seen yet: what queueing it would do (the same rule). One waiting for the network to be known stays queued.
  switch (AutoVerdictLocked(fields)) {
    case AutoVerdict::Yes:
    case AutoVerdict::YesOnThisNetwork:
    case AutoVerdict::NetworkUnknown:
      return DownloadState::Downloading;
    case AutoVerdict::NotOnThisNetwork:
    case AutoVerdict::No:
    default:
      return DownloadState::Pending;
  }
}

Roe<std::string> AttachmentFetchWorkflow::EnsureLocalViewPath(const std::string& thread_id,
                                                              const std::vector<uint8_t>& content_hash,
                                                              const std::string& mime, const std::string& filename) {
  const ByteVector dek_copy = CopyDek();
  const std::shared_ptr<CasStore> content = Content();
  if (dek_copy.empty() || !content) {
    return Error("Attachment view requires unlocked DEK");
  }
  if (SuppressedIn(thread_id, content_hash)) {
    return Error("Attachment was deleted from this chat"); // another chat may still hold the bytes
  }
  return EnsureAttachmentView(profile_dir_, *content, thread_id, content_hash, mime, filename, dek_copy);
}

Roe<AttachmentFetchWorkflow::StoredLocalImage> AttachmentFetchWorkflow::StoreLocalImage(const std::string& thread_id,
                                                                                        const ByteVector& plaintext,
                                                                                        const std::string& mime) {
  const ByteVector dek_copy = CopyDek();
  const std::shared_ptr<CasStore> content = Content();
  if (dek_copy.empty() || !content) {
    return Error("Storing an image requires unlocked DEK");
  }
  auto hash = AttachmentContentHash(plaintext);
  if (!hash) {
    return hash.error();
  }
  AcquireBytesForSend(thread_id, *hash); // a delete of the same bytes running now keeps them (no wait)
  auto saved = SaveAttachmentPlaintext(*content, *hash, mime, plaintext, std::string(), dek_copy);
  ReleaseBytesForSend(*hash);
  if (!saved) {
    return saved.error();
  }
  auto view = EnsureAttachmentView(profile_dir_, *content, thread_id, *hash, mime, std::string(), dek_copy);
  if (!view) {
    return view.error();
  }
  return StoredLocalImage{.content_hash = std::move(*hash), .view_path = std::move(*view)};
}

namespace {

/** CAS object, RAM copy and this thread's view file of one object; errors are not reported (best effort). */
void DeleteLocalBytes(const std::string& profile_dir, CasStore& content, const std::string& thread_id,
                      const std::vector<uint8_t>& content_hash, const std::string& mime, const std::string& filename) {
  if (content_hash.size() != kAttachmentContentHashSize) {
    return;
  }
  (void)content.Delete(CasRealm::Private, content_hash); // the object id is the content hash (R016)
  AttachmentPlaintextMemoryCache::Instance().Erase(AttachmentHashHex(content_hash));
  DeleteThreadViewFiles(profile_dir, thread_id, content_hash, mime, filename);
}

void DeleteThreadViewFiles(const std::string& profile_dir, const std::string& thread_id,
                           const std::vector<uint8_t>& content_hash, const std::string& mime,
                           const std::string& filename) {
  std::error_code ec;
  if (const auto view = AttachmentLocalPath(profile_dir, thread_id, content_hash, mime, filename); !view.empty()) {
    std::filesystem::remove(view, ec);
  }
  std::filesystem::remove(AttachmentPosterPath(profile_dir, thread_id, content_hash), ec);      // video first frame
  std::filesystem::remove_all(AttachmentOpenLinkDir(profile_dir, thread_id, content_hash), ec); // its named link
}

/** What a message refers to in the private store: its attachment and / or the image of an AI question. */
struct MessageContentRef {
  std::vector<uint8_t> content_hash;
  std::string mime;
  std::string filename;
  bool has_url = false;
};

std::vector<MessageContentRef> MessageContentRefs(const ThreadMessage& message) {
  std::vector<MessageContentRef> refs;
  if (message.content_type == ChatContentType::Attachment) {
    if (auto fields = ChatPayloadCodec::DecodeAttachmentJson(message.payload_json)) {
      refs.push_back(MessageContentRef{.content_hash = std::move(fields->content_hash),
                                       .mime = std::move(fields->mime),
                                       .filename = std::move(fields->filename),
                                       .has_url = !fields->url.empty()});
    }
  }
  if (message.ai_image_json) {
    if (auto ref = AiImageRefFromJson(*message.ai_image_json)) {
      refs.push_back(MessageContentRef{.content_hash = std::move(ref->content_hash), .mime = std::move(ref->mime)});
    }
  }
  return refs;
}

std::vector<std::vector<uint8_t>> MessageContentHashes(const ThreadMessage& message) {
  std::vector<std::vector<uint8_t>> hashes;
  for (MessageContentRef& ref : MessageContentRefs(message)) {
    hashes.push_back(std::move(ref.content_hash));
  }
  return hashes;
}

/** Messages read per page when a whole thread is scanned. */
constexpr size_t kScanPageSize = 500;

/**
 * Every message of a thread, newest first, read in pages to the end (no cap). false when a page cannot be read
 * (what was visited before stays visited).
 */
bool ForEachMessageNewestFirst(const IThreadStore& store, const std::string& thread_id,
                               const std::function<void(const ThreadMessage&)>& visit) {
  std::optional<int64_t> before;
  for (;;) {
    auto page = store.GetMessagesPage(thread_id, before, kScanPageSize);
    if (!page) {
      return false;
    }
    for (auto it = page->rbegin(); it != page->rend(); ++it) {
      visit(*it);
    }
    if (page->size() < kScanPageSize) {
      return true;
    }
    const int64_t oldest = page->front().display_order;
    if (before && oldest >= *before) {
      return true; // the order did not go down: nothing older to ask for
    }
    before = oldest;
  }
}

/** This thread's view files of one object (the view, the poster or thumbnail): their names start with its hex. */
void RemoveThreadViewsOf(const std::string& profile_dir, const std::string& thread_id, const std::string& hex) {
  std::error_code ec;
  const std::filesystem::path root(AttachmentViewRoot(profile_dir, thread_id));
  std::vector<std::filesystem::path> doomed;
  for (std::filesystem::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
    if (it->path().filename().string().rfind(hex, 0) == 0) {
      doomed.push_back(it->path());
    }
  }
  for (const auto& path : doomed) {
    std::filesystem::remove(path, ec);
  }
}

/** The bytes a message refers to (a chat attachment, or the image of an AI question), unless still used. */
void DeleteMessageBytes(const std::string& profile_dir, CasStore& content, const std::string& thread_id,
                        const ThreadMessage& message, const std::unordered_set<std::string>& still_used) {
  if (message.content_type == ChatContentType::Attachment) {
    if (auto fields = ChatPayloadCodec::DecodeAttachmentJson(message.payload_json);
        fields && !still_used.contains(AttachmentHashHex(fields->content_hash))) {
      DeleteLocalBytes(profile_dir, content, thread_id, fields->content_hash, fields->mime, fields->filename);
    }
  }
  if (message.ai_image_json) {
    if (const auto ref = AiImageRefFromJson(*message.ai_image_json);
        ref && !still_used.contains(AttachmentHashHex(ref->content_hash))) {
      DeleteLocalBytes(profile_dir, content, thread_id, ref->content_hash, ref->mime, std::string());
    }
  }
}

} // namespace

Roe<void> AttachmentFetchWorkflow::DeleteThreadMedia(const std::string& thread_id, IThreadStore& store) {
  if (profile_dir_.empty() || !Content()) {
    return Error("Deleting media requires a profile");
  }
  auto page = store.GetMessagesPage(thread_id, std::nullopt, 10000);
  if (!page) {
    return page.error();
  }
  DeleteMessagesMedia(thread_id, *page, {});
  return {};
}

void AttachmentFetchWorkflow::DeleteMessagesMedia(const std::string& thread_id,
                                                  const std::vector<ThreadMessage>& messages,
                                                  const std::vector<ThreadMessage>& kept) {
  const std::shared_ptr<CasStore> content = Content();
  if (profile_dir_.empty() || !content) {
    return;
  }
  // Content-addressed: bytes another live message of this thread still shows stay.
  std::unordered_set<std::string> still_used;
  for (const ThreadMessage& message : kept) {
    for (const std::vector<uint8_t>& hash : MessageContentHashes(message)) {
      still_used.insert(AttachmentHashHex(hash));
    }
  }
  std::unordered_set<std::string> keys;
  for (const ThreadMessage& message : messages) {
    if (message.content_type != ChatContentType::Attachment) {
      continue;
    }
    if (auto fields = ChatPayloadCodec::DecodeAttachmentJson(message.payload_json);
        fields && !still_used.contains(AttachmentHashHex(fields->content_hash))) {
      keys.insert(JobKey(thread_id, fields->content_hash)); // a kept message's download goes on
    }
  }
  if (!keys.empty()) {
    CancelledJobs dropped;
    {
      std::lock_guard lock(mutex_);
      dropped = CancelJobsLocked([&keys](const std::string& key) { return keys.contains(key); });
    }
    AfterCancelJobs(dropped);
  }
  for (const ThreadMessage& message : messages) {
    DeleteMessageBytes(profile_dir_, *content, thread_id, message, still_used);
  }
}

void AttachmentFetchWorkflow::ForgetThread(const std::string& thread_id) {
  CancelledJobs dropped;
  {
    std::lock_guard lock(mutex_);
    const std::string prefix = thread_id + "|";
    dropped = CancelJobsLocked([&prefix](const std::string& key) { return key.rfind(prefix, 0) == 0; });
  }
  AfterCancelJobs(dropped);
  if (suppression_) {
    (void)suppression_->ClearThread(thread_id);
  }
}

AttachmentFetchWorkflow::CancelledJobs AttachmentFetchWorkflow::CancelJobsLocked(
    const std::function<bool(const std::string& key)>& matches) {
  CancelledJobs dropped;
  std::erase_if(queue_, [&](const Job& job) {
    if (!matches(JobKey(job))) {
      return false;
    }
    UnindexQueuedLocked(job);
    dropped.queued.push_back(job);
    return true;
  });
  for (auto it = active_.begin(); it != active_.end();) {
    if (!matches(it->first)) {
      ++it;
      continue;
    }
    // A new download of it waits for this transfer's end (at most kCancelledTransferBoundMs).
    winding_down_.insert_or_assign(it->first, WindingDown{.token = it->second, .since_ms = NowMsLocked()});
    dropped.continue_drain = ReleaseDrainLocked(it->second) || dropped.continue_drain;
    it = active_.erase(it);
  }
  std::erase_if(forced_, [&](const std::string& key) { return matches(key); });
  std::erase_if(pending_, [&](const std::string& key) { return matches(key); });
  std::erase_if(failed_, [&](const std::string& key) { return matches(key); });
  std::erase_if(throttled_, [&](const std::string& key) { return matches(key); });
  std::erase_if(waiting_for_network_, [&](const auto& entry) { return matches(entry.first); });
  std::erase_if(progress_, [&](const auto& entry) { return matches(entry.first); });
  // The chat's preview requests not started yet go with them (one being made sees the delete and takes it back).
  std::erase_if(chat_queue_, [&](const GridThumbnailJob& job) {
    const std::string key = JobKey(job.thread_id, job.content_hash);
    if (!matches(key)) {
      return false;
    }
    chat_preview_keys_.erase(key);
    return true;
  });
  std::erase_if(chat_preview_failed_, [&](const std::string& key) { return matches(key); });
  return dropped;
}

void AttachmentFetchWorkflow::AfterCancelJobs(const CancelledJobs& dropped) {
  bool refunded = false;
  for (const Job& job : dropped.queued) {
    RefundBudget(job);
    refunded = refunded || job.charged;
  }
  if (dropped.continue_drain) {
    ContinueDrainOnWorker(); // the queue goes on without waiting for the cancelled transfer's end
  } else if (refunded) {
    KickDrain(); // the minute given back may start a waiting one
  }
}

void AttachmentFetchWorkflow::MaybeBuildPoster(const std::string& thread_id, const ContentRef& fields,
                                               const bool after_open) {
  if (!IsAttachmentVideoMime(fields.mime) || profile_dir_.empty() || thread_id.empty()) {
    return;
  }
  if (fields.byte_length > kMaxDirectAttachmentBytes && !after_open) {
    return; // a large video gets its poster from the first open (that decrypts it for the session anyway)
  }
  const ByteVector dek_copy = CopyDek();
  const std::shared_ptr<CasStore> content = Content();
  if (dek_copy.empty() || !content) {
    return;
  }
  (void)EnsureAttachmentPosterFromContent(profile_dir_, *content, thread_id, fields.content_hash, fields.mime,
                                          fields.filename, dek_copy, fields.byte_length, Limits().max_receive_bytes);
}

void AttachmentFetchWorkflow::MaybeBuildImageThumbnail(const std::string& thread_id, const ContentRef& fields,
                                                       const ByteVector& plaintext) {
  if (!IsAttachmentImageMime(fields.mime) || profile_dir_.empty() || thread_id.empty()) {
    return;
  }
  if (fields.byte_length <= kMaxDirectAttachmentBytes) {
    // Its size is read from the bytes in hand: a picture no longer than the preview is shown from its own view (and
    // one whose head cannot be read is a file card, never decoded for a bubble).
    const auto header = ReadImageHeaderBytes(plaintext);
    if (!header || !ImageNeedsPreview(header->width, header->height)) {
      return;
    }
  }
  const std::string hex = AttachmentHashHex(fields.content_hash);
  uint64_t dek_generation = 0;
  {
    std::lock_guard lock(mutex_);
    if (dek_.empty() || deleting_.contains(hex)) {
      return; // locked: nothing derived from the plaintext is kept on disk
    }
    ++thumbnails_in_progress_[hex]; // a delete of these bytes waits for it
    dek_generation = dek_generation_;
  }
  auto made = EnsureAttachmentImageThumbnail(profile_dir_, thread_id, fields.content_hash, fields.mime, plaintext);
  {
    std::lock_guard lock(mutex_);
    // Locked (its view cache wiped) or unlocked again, or the message deleted, while it was written: taken back.
    if (made && (dek_.empty() || dek_generation_ != dek_generation || deleting_.contains(hex))) {
      std::error_code ec;
      std::filesystem::remove(*made, ec);
    }
    if (--thumbnails_in_progress_[hex] <= 0) {
      thumbnails_in_progress_.erase(hex);
    }
  }
  delete_cv_.notify_all();
}

void AttachmentFetchWorkflow::RequestChatPreview(const std::string& thread_id, const ContentRef& fields) {
  if (!IsAttachmentImageMime(fields.mime) || profile_dir_.empty() || thread_id.empty() ||
      fields.content_hash.size() != kAttachmentContentHashSize || !AppRuntime::IsRunning()) {
    return; // never on the caller's (render) thread
  }
  const std::string key = JobKey(thread_id, fields.content_hash);
  size_t workers = 0;
  {
    std::lock_guard lock(mutex_);
    if (!content_ || chat_preview_failed_.contains(key) || deleting_.contains(AttachmentHashHex(fields.content_hash))) {
      return;
    }
    const auto queued = std::find_if(chat_queue_.begin(), chat_queue_.end(), [&](const GridThumbnailJob& job) {
      return JobKey(job.thread_id, job.content_hash) == key;
    });
    if (queued != chat_queue_.end()) {
      // Asked again (the rows drawn again, oldest first): it goes to the front with the others in their new order.
      GridThumbnailJob job = std::move(*queued);
      chat_queue_.erase(queued);
      chat_queue_.push_back(std::move(job));
      return;
    }
    if (!chat_preview_keys_.insert(key).second) {
      return; // being made
    }
    chat_queue_.push_back(
        GridThumbnailJob{.thread_id = thread_id, .content_hash = fields.content_hash, .mime = fields.mime});
    workers = ClaimGridWorkersLocked(); // none while locked: the job waits for SetDek
  }
  PostGridWorkers(workers);
}

void AttachmentFetchWorkflow::CancelChatPreviews() {
  std::lock_guard lock(mutex_);
  for (const GridThumbnailJob& job : chat_queue_) {
    chat_preview_keys_.erase(JobKey(job.thread_id, job.content_hash));
  }
  chat_queue_.clear();
}

bool AttachmentFetchWorkflow::ChatPreviewFailed(const std::string& thread_id,
                                                const std::vector<uint8_t>& content_hash) const {
  std::lock_guard lock(mutex_);
  return chat_preview_failed_.contains(JobKey(thread_id, content_hash));
}

std::optional<AttachmentFetchWorkflow::AudioCardTags> AttachmentFetchWorkflow::AudioTags(
    const std::string& thread_id, const std::vector<uint8_t>& content_hash) const {
  std::lock_guard lock(mutex_);
  const auto found = audio_tags_.find(JobKey(thread_id, content_hash));
  if (found == audio_tags_.end()) {
    return std::nullopt;
  }
  return found->second;
}

void AttachmentFetchWorkflow::RequestAudioTags(const std::string& thread_id, const std::vector<uint8_t>& content_hash,
                                               const std::string& view_path) {
  if (profile_dir_.empty() || thread_id.empty() || view_path.empty() ||
      content_hash.size() != kAttachmentContentHashSize || !AppRuntime::IsRunning()) {
    return; // never on the caller's (render) thread
  }
  const std::string key = JobKey(thread_id, content_hash);
  const std::string hex = AttachmentHashHex(content_hash);
  {
    std::lock_guard lock(mutex_);
    if (dek_.empty() || deleting_.contains(hex) || !audio_tags_requested_.insert(key).second) {
      return; // locked, being deleted, or read (or being read) already
    }
    ++thumbnails_in_progress_[hex]; // a delete of these bytes waits for the cover
  }
  AppRuntime::PostWorkerBackground([this, thread_id, content_hash, key, hex, view_path]() {
    // No lock held: the system's reader parses the file. What it finds stays on this device.
    std::optional<AudioFileTags> read = ReadAudioFileTags(view_path);
    AudioCardTags tags;
    bool cover = false;
    if (read) {
      tags = {.title = std::move(read->title), .artist = std::move(read->artist), .duration_ms = read->duration_ms};
      if (!read->picture.empty() && HasDek()) {
        const ByteVector picture(read->picture.begin(), read->picture.end());
        cover = static_cast<bool>(EnsureAttachmentAudioCover(profile_dir_, thread_id, content_hash, picture));
      }
    }
    {
      std::lock_guard lock(mutex_);
      if (dek_.empty() || deleting_.contains(hex)) {
        // Locked (its view cache wiped) or deleted meanwhile: nothing read from it stays.
        if (cover) {
          std::error_code ec;
          std::filesystem::remove(AttachmentPosterPath(profile_dir_, thread_id, content_hash), ec);
        }
        audio_tags_requested_.erase(key);
      } else {
        audio_tags_[key] = std::move(tags);
      }
      if (--thumbnails_in_progress_[hex] <= 0) {
        thumbnails_in_progress_.erase(hex);
      }
    }
    delete_cv_.notify_all();
    NotifyChanged(); // the card re-renders with its title and cover
  });
}

void AttachmentFetchWorkflow::RetryDownload(const std::string& thread_id, const std::string& message_id,
                                            IThreadStore& store) {
  RequestDownload(thread_id, message_id, store);
}

void AttachmentFetchWorkflow::RequestDownload(const std::string& thread_id, const std::string& message_id,
                                              IThreadStore& store) {
  auto page = store.GetMessagesPage(thread_id, std::nullopt, 10000);
  if (!page) {
    return;
  }
  for (const ThreadMessage& message : *page) {
    if (message.id != message_id || message.content_type != ChatContentType::Attachment) {
      continue;
    }
    auto fields = ChatPayloadCodec::DecodeAttachmentJson(message.payload_json);
    if (!fields) {
      return;
    }
    {
      std::lock_guard lock(mutex_);
      if (deleting_.contains(AttachmentHashHex(fields->content_hash))) {
        // Asked for while its bytes are being deleted: done right after, so the delete cannot suppress it again.
        deferred_requests_.push_back(DeferredRequest{.thread_id = thread_id,
                                                     .message_id = message_id,
                                                     .store = &store,
                                                     .key = JobKey(thread_id, fields->content_hash)});
        return;
      }
    }
    if (suppression_) {
      (void)suppression_->ClearSuppression(thread_id, fields->content_hash);
    }
    if (const auto content = Content(); content && AttachmentBlobExists(*content, fields->content_hash)) {
      NotifyChanged(); // deleted here but kept for another chat: shown again at once, nothing to fetch
      return;
    }
    EnqueueFromMessage(thread_id, message, /*force=*/true);
    return;
  }
}

void AttachmentFetchWorkflow::CancelDownload(const std::string& key) {
  if (key.empty()) {
    return;
  }
  std::vector<Job> taken;
  bool continue_drain = false;
  {
    std::lock_guard lock(mutex_);
    forced_.erase(key); // a tapped one is cancelled too
    taken = TakeQueuedLocked([&](const Job& job) { return KeyIs(key, job.thread_id, job.fields.content_hash); });
    // One asked for while its bytes are being deleted waits for that delete: it goes too (tapped or not).
    std::erase_if(deferred_requests_, [&](const DeferredRequest& request) { return request.key == key; });
    std::erase_if(deferred_jobs_, [&](const std::pair<Job, bool>& deferred) {
      return KeyIs(key, deferred.first.thread_id, deferred.first.fields.content_hash);
    });
    // The one running: the same stop as a deleted message's (CancelJobsLocked): its progress callback ends a server
    // download at the next step, and its finish stores nothing and takes back what it wrote. A tap on Download meanwhile
    // waits queued for that end (or its bound), then asks once; other files do not wait for it.
    continue_drain = StopActiveLocked(key);
    progress_.erase(key);
    failed_.erase(key);
    waiting_for_network_.erase(key);
    // A Download row that no look queues again until a tap; also one not queued yet (no room to wait: its ring showed).
    pending_.insert(key);
    throttled_.insert(key);
  }
  for (const Job& job : taken) {
    RefundBudget(job);
  }
  NotifyChanged();
  if (continue_drain) {
    ContinueDrainOnWorker(); // the queue goes on without waiting for the cancelled transfer's end
  } else {
    KickDrain(); // the minute given back may start a waiting one
  }
}

void AttachmentFetchWorkflow::CancelQueuedFromSender(const std::string& sender) {
  std::vector<Job> taken;
  bool dropped_waiting = false;
  {
    std::lock_guard lock(mutex_);
    taken = TakeQueuedLocked([&](const Job& job) { return job.sender == sender; });
    for (const Job& job : taken) {
      const std::string key = JobKey(job);
      pending_.insert(key);
      throttled_.insert(key);
    }
    // Those that came by themselves while their bytes were being deleted (waiting for that delete) go the same way.
    std::erase_if(deferred_jobs_, [&](const std::pair<Job, bool>& deferred) {
      const auto& [job, force] = deferred;
      if (force || job.sender != sender) {
        return false;
      }
      const std::string key = JobKey(job);
      pending_.insert(key);
      throttled_.insert(key);
      dropped_waiting = true;
      return true;
    });
    // Those waiting for a network that allows them go the same way (they were never charged).
    for (auto it = waiting_for_network_.begin(); it != waiting_for_network_.end();) {
      if (it->second.sender != sender) {
        ++it;
        continue;
      }
      pending_.insert(it->first);
      throttled_.insert(it->first);
      it = waiting_for_network_.erase(it);
      dropped_waiting = true;
    }
  }
  for (const Job& job : taken) {
    RefundBudget(job);
  }
  if (!taken.empty() || dropped_waiting) {
    NotifyChanged();
  }
}

void AttachmentFetchWorkflow::CancelAutomaticDownloads() {
  std::vector<Job> taken;
  uint64_t timer = 0;
  {
    std::lock_guard lock(mutex_);
    ++budget_wake_generation_; // a wake set before does nothing when it comes
    budget_wake_pending_ = false;
    timer = std::exchange(budget_wake_timer_, 0);
    taken = TakeQueuedLocked([](const Job&) { return true; });
    // Those that came by themselves while their bytes were being deleted go too, unmarked (nothing charged yet).
    std::erase_if(deferred_jobs_, [](const std::pair<Job, bool>& deferred) { return !deferred.second; });
    // Those waiting for a network that allows them go too, unmarked: the chat's look after the unlock records them again.
    for (const auto& [key, job] : waiting_for_network_) {
      pending_.erase(key);
    }
    waiting_for_network_.clear();
  }
  if (timer != 0) {
    AppRuntime::CancelCoordinatorTimer(timer);
  }
  for (const Job& job : taken) {
    RefundBudget(job);
  }
}

size_t AttachmentFetchWorkflow::AwaitingBudgetForTest(const std::string& sender) const {
  std::lock_guard lock(mutex_);
  return static_cast<size_t>(std::count_if(queue_.begin(), queue_.end(), [&](const Job& job) {
    return job.awaits_budget && (sender.empty() || job.sender == sender);
  }));
}

void AttachmentFetchWorkflow::EnsureThreadQueued(const std::string& thread_id, IThreadStore& store) {
  auto page = store.GetMessagesPage(thread_id, std::nullopt, 10000);
  if (!page) {
    return;
  }
  for (const ThreadMessage& message : *page) {
    EnqueueFromMessage(thread_id, message);
  }
}

Roe<void> AttachmentFetchWorkflow::PrepareThreadHistoryClear(const std::string& thread_id, IThreadStore& store) {
  auto page = store.GetMessagesPage(thread_id, std::nullopt, 10000);
  if (!page) {
    return page.error();
  }

  std::vector<std::vector<uint8_t>> hashes;
  hashes.reserve(page->size());
  for (const ThreadMessage& message : *page) {
    if (message.content_type != ChatContentType::Attachment) {
      continue;
    }
    auto fields = ChatPayloadCodec::DecodeAttachmentJson(message.payload_json);
    if (!fields || fields->content_hash.size() != kAttachmentContentHashSize) {
      continue;
    }
    hashes.push_back(fields->content_hash);
  }

  if (suppression_ && !hashes.empty()) {
    if (auto suppressed = suppression_->SuppressAll(thread_id, hashes); !suppressed) {
      return suppressed.error();
    }
  }

  CancelledJobs dropped;
  {
    std::lock_guard lock(mutex_);
    const std::string prefix = thread_id + "|";
    dropped = CancelJobsLocked([&prefix](const std::string& key) { return key.rfind(prefix, 0) == 0; });
  }
  AfterCancelJobs(dropped);
  // Views only: the CAS bytes stay (messages keep them through "clear downloaded media"; clear history
  // deletes them itself once its rows are gone).
  return WipeThreadAttachmentBlobs(profile_dir_, thread_id);
}

bool AttachmentFetchWorkflow::SuppressedIn(const std::string& thread_id,
                                           const std::vector<uint8_t>& content_hash) const {
  return suppression_ != nullptr && suppression_->IsSuppressed(thread_id, content_hash);
}

std::vector<StoredAttachmentItem> AttachmentFetchWorkflow::ListStoredAttachments(IThreadStore& store) {
  std::vector<StoredAttachmentItem> items;
  const std::shared_ptr<CasStore> content = Content();
  if (profile_dir_.empty() || !content) {
    return items;
  }
  auto threads = store.ListThreads();
  if (!threads) {
    return items;
  }
  std::unordered_map<std::string, uint64_t> stored_bytes; // hex → size on disk (0: not stored), looked up once
  for (const Thread& thread : *threads) {
    std::unordered_set<std::string> seen; // per chat: the newest message of a hash stands for it
    (void)ForEachMessageNewestFirst(store, thread.id, [&](const ThreadMessage& message) {
      for (MessageContentRef& ref : MessageContentRefs(message)) {
        if (ref.content_hash.size() != kAttachmentContentHashSize) {
          continue;
        }
        const std::string hex = AttachmentHashHex(ref.content_hash);
        if (!seen.insert(hex).second) {
          continue;
        }
        auto found = stored_bytes.find(hex);
        if (found == stored_bytes.end()) {
          found = stored_bytes.emplace(hex, AttachmentLocalBytes(*content, ref.content_hash)).first;
        }
        if (found->second == 0 || SuppressedIn(thread.id, ref.content_hash)) {
          continue; // not on this device, or deleted from this chat
        }
        items.push_back(StoredAttachmentItem{.thread_id = thread.id,
                                             .message_id = message.id,
                                             .content_hash = std::move(ref.content_hash),
                                             .mime = std::move(ref.mime),
                                             .filename = std::move(ref.filename),
                                             .bytes = found->second,
                                             .timestamp_ms = message.timestamp,
                                             .has_server_copy = ref.has_url});
      }
    });
  }
  return items;
}

std::unordered_set<std::string> AttachmentFetchWorkflow::HashesUsedElsewhere(
    IThreadStore& store, const std::unordered_set<std::string>& items, const std::unordered_set<std::string>& targets) {
  std::unordered_set<std::string> used;
  {
    // First the sends in flight: one that ends after this look has written its message, which the scan below sees.
    std::lock_guard lock(mutex_);
    for (const std::string& hex : targets) {
      if (bytes_in_use_.contains(hex)) {
        used.insert(hex);
      }
    }
  }
  auto threads = store.ListThreads();
  if (!threads) {
    return targets; // not known: nothing is freed
  }
  for (const Thread& thread : *threads) {
    const bool read = ForEachMessageNewestFirst(store, thread.id, [&](const ThreadMessage& message) {
      for (const MessageContentRef& ref : MessageContentRefs(message)) {
        const std::string hex = AttachmentHashHex(ref.content_hash);
        if (!targets.contains(hex) || used.contains(hex) || items.contains(JobKey(thread.id, ref.content_hash))) {
          continue;
        }
        if (SuppressedIn(thread.id, ref.content_hash)) {
          continue; // deleted from that chat earlier: it does not keep the bytes
        }
        used.insert(hex);
      }
    });
    if (!read) {
      return targets;
    }
  }
  return used;
}

uint64_t AttachmentFetchWorkflow::ReleasableBytes(IThreadStore& store, const std::vector<StoredAttachmentRef>& items) {
  const std::shared_ptr<CasStore> content = Content();
  if (profile_dir_.empty() || !content) {
    return 0;
  }
  std::unordered_set<std::string> keys;
  std::unordered_map<std::string, std::vector<uint8_t>> targets; // hex → hash
  for (const auto& [thread_id, hash] : items) {
    if (thread_id.empty() || hash.size() != kAttachmentContentHashSize) {
      continue;
    }
    keys.insert(JobKey(thread_id, hash));
    targets.emplace(AttachmentHashHex(hash), hash);
  }
  std::unordered_set<std::string> target_hex;
  for (const auto& [hex, hash] : targets) {
    target_hex.insert(hex);
  }
  const std::unordered_set<std::string> used = HashesUsedElsewhere(store, keys, target_hex);
  uint64_t total = 0;
  for (const auto& [hex, hash] : targets) {
    if (!used.contains(hex)) {
      total += AttachmentLocalBytes(*content, hash);
    }
  }
  return total;
}

void AttachmentFetchWorkflow::DeleteLocalAttachments(IThreadStore& store, std::vector<StoredAttachmentRef> items,
                                                     std::function<void(StoredAttachmentDeleteResult)> done) {
  StoredAttachmentDeleteResult result;
  const auto finish = [&]() {
    if (done) {
      done(result);
    }
  };
  const std::shared_ptr<CasStore> content = Content();
  if (profile_dir_.empty() || !content) {
    finish();
    return;
  }
  std::lock_guard serial(delete_serial_);

  std::unordered_set<std::string> keys;                          // "thread|hex"
  std::unordered_map<std::string, std::vector<uint8_t>> targets; // hex → hash
  std::unordered_map<std::string, std::vector<std::vector<uint8_t>>> by_thread;
  for (auto& [thread_id, hash] : items) {
    if (thread_id.empty() || hash.size() != kAttachmentContentHashSize ||
        !keys.insert(JobKey(thread_id, hash)).second) {
      continue;
    }
    targets.emplace(AttachmentHashHex(hash), hash);
    by_thread[thread_id].push_back(std::move(hash));
  }
  if (keys.empty()) {
    finish();
    return;
  }
  std::unordered_set<std::string> target_hex;
  for (const auto& [hex, hash] : targets) {
    target_hex.insert(hex);
  }

  // 1. Mark: downloads and sends of these bytes wait from here; their downloads and not-started thumbnails go, and a
  //    thumbnail being made is waited for (it sees the mark and takes its file back).
  CancelledJobs dropped;
  {
    std::unique_lock lock(mutex_);
    deleting_.insert(target_hex.begin(), target_hex.end());
    dropped = CancelJobsLocked([&keys](const std::string& key) { return keys.contains(key); });
    std::erase_if(grid_queue_, [&](const GridThumbnailJob& job) {
      return target_hex.contains(AttachmentHashHex(job.content_hash));
    });
    std::erase_if(chat_queue_, [&](const GridThumbnailJob& job) {
      if (!target_hex.contains(AttachmentHashHex(job.content_hash))) {
        return false;
      }
      chat_preview_keys_.erase(JobKey(job.thread_id, job.content_hash));
      return true;
    });
    std::erase_if(grid_failed_, [&keys](const std::string& key) { return keys.contains(key); });
    std::erase_if(audio_tags_, [&keys](const auto& entry) { return keys.contains(entry.first); });
    std::erase_if(audio_tags_requested_, [&keys](const std::string& key) { return keys.contains(key); });
    delete_cv_.wait(lock, [&] {
      return std::none_of(target_hex.begin(), target_hex.end(),
                          [&](const std::string& hex) { return thumbnails_in_progress_.contains(hex); });
    });
  }
  AfterCancelJobs(dropped);

  // 2. Who else uses them: every chat's messages (AI images too) and the sends in flight; the items themselves not.
  //    A message with the same bytes arriving in another chat after this scan is not seen (accepted: rare; it is
  //    downloaded again by the usual rules).
  std::unordered_set<std::string> kept = HashesUsedElsewhere(store, keys, target_hex);

  // 3. The bytes of a hash nothing else uses deleted. Checked and deleted under the lock: a send or an AI image
  //    storing the same bytes (AcquireBytesForSend, which never waits) either came first and keeps them, or comes
  //    after and writes them again.
  for (const auto& [hex, hash] : targets) {
    if (kept.contains(hex)) {
      continue;
    }
    const uint64_t bytes = AttachmentLocalBytes(*content, hash);
    {
      std::lock_guard lock(mutex_);
      const bool sent_meanwhile =
          bytes_in_use_.contains(hex) ||
          std::any_of(sent_during_delete_.begin(), sent_during_delete_.end(),
                      [&](const StoredAttachmentRef& sent) { return AttachmentHashHex(sent.second) == hex; });
      if (sent_meanwhile) {
        kept.insert(hex);
        continue;
      }
      (void)content->Delete(CasRealm::Private, ByteVector(hash.begin(), hash.end())); // the object id is the hash
      AttachmentPlaintextMemoryCache::Instance().Erase(hex);
      AttachmentPlaintextMemoryCache::Instance().Erase(hex + ".poster.jpg");
    }
    if (!AttachmentBlobExists(*content, hash)) {
      result.freed_bytes += bytes;
    }
  }
  //    Off each chat for good (on disk: no automatic download brings it back), its views gone.
  for (const auto& [thread_id, hashes] : by_thread) {
    if (suppression_) {
      (void)suppression_->SuppressAll(thread_id, hashes);
    }
    for (const std::vector<uint8_t>& hash : hashes) {
      RemoveThreadViewsOf(profile_dir_, thread_id, AttachmentHashHex(hash));
      ++result.deleted;
      if (kept.contains(AttachmentHashHex(hash))) {
        ++result.kept_shared;
      }
    }
  }

  // 4. Unmark; what waited goes on (judged now, by the usual rules).
  std::vector<std::pair<Job, bool>> jobs;
  std::vector<DeferredRequest> requests;
  std::vector<StoredAttachmentRef> sent;
  {
    std::lock_guard lock(mutex_);
    for (const std::string& hex : target_hex) {
      deleting_.erase(hex);
    }
    jobs.swap(deferred_jobs_);
    requests.swap(deferred_requests_);
    sent.swap(sent_during_delete_);
  }
  // Sent (or stored) into a chat while the delete ran: shown there again, though step 3 suppressed it.
  for (const auto& [thread_id, hash] : sent) {
    if (suppression_ && !thread_id.empty()) {
      (void)suppression_->ClearSuppression(thread_id, hash);
    }
  }
  for (const DeferredRequest& request : requests) {
    RequestDownload(request.thread_id, request.message_id, request.store != nullptr ? *request.store : store);
  }
  for (auto& [job, force] : jobs) {
    EnqueueJob(std::move(job), force);
  }
  NotifyChanged();
  finish();
}

void AttachmentFetchWorkflow::AcquireBytesForSend(const std::string& thread_id,
                                                  const std::vector<uint8_t>& content_hash) {
  if (content_hash.size() != kAttachmentContentHashSize) {
    return;
  }
  const std::string hex = AttachmentHashHex(content_hash);
  {
    // Never waits (an AI image is stored from whatever thread asks): a delete of these bytes running now sees
    // this under the same lock and keeps them, also after the release.
    std::lock_guard lock(mutex_);
    ++bytes_in_use_[hex];
    if (const auto writing = fetch_writes_.find(hex); writing != fetch_writes_.end()) {
      writing->second = true; // a download creating these bytes and cancelled meanwhile leaves them for this send
    }
    if (deleting_.contains(hex)) {
      sent_during_delete_.emplace_back(thread_id, content_hash);
    }
  }
  if (suppression_ && !thread_id.empty()) {
    (void)suppression_->ClearSuppression(thread_id, content_hash); // sent here again: shown here again
  }
}

void AttachmentFetchWorkflow::ReleaseBytesForSend(const std::vector<uint8_t>& content_hash) {
  if (content_hash.size() != kAttachmentContentHashSize) {
    return;
  }
  const std::string hex = AttachmentHashHex(content_hash);
  std::lock_guard lock(mutex_);
  const auto found = bytes_in_use_.find(hex);
  if (found != bytes_in_use_.end() && --found->second <= 0) {
    bytes_in_use_.erase(found);
  }
}

void AttachmentFetchWorkflow::RequestGridThumbnail(const std::string& thread_id,
                                                   const std::vector<uint8_t>& content_hash, const std::string& mime,
                                                   const uint64_t page_generation) {
  if (!IsAttachmentImageMime(mime) || profile_dir_.empty() || thread_id.empty() ||
      content_hash.size() != kAttachmentContentHashSize || !AppRuntime::IsRunning()) {
    return; // a video shows its poster when the chat made one, else a plain cell: never decrypted for the grid
  }
  if (AttachmentPosterExists(profile_dir_, thread_id, content_hash) || SuppressedIn(thread_id, content_hash)) {
    return;
  }
  const std::string key = JobKey(thread_id, content_hash);
  size_t workers = 0;
  {
    std::lock_guard lock(mutex_);
    if (!content_ || deleting_.contains(AttachmentHashHex(content_hash)) || grid_failed_.contains(key)) {
      return;
    }
    const bool queued = std::any_of(grid_queue_.begin(), grid_queue_.end(), [&](const GridThumbnailJob& job) {
      return job.generation == page_generation && JobKey(job.thread_id, job.content_hash) == key;
    });
    if (queued) {
      return;
    }
    grid_queue_.push_back(GridThumbnailJob{
        .thread_id = thread_id, .content_hash = content_hash, .mime = mime, .generation = page_generation});
    workers = ClaimGridWorkersLocked(); // none while locked: the job waits for SetDek
  }
  PostGridWorkers(workers);
}

size_t AttachmentFetchWorkflow::ClaimGridWorkersLocked() {
  if (previews_stopped_ || dek_.empty() || !AppRuntime::IsRunning()) {
    return 0;
  }
  const size_t free = grid_running_ < kMaxGridThumbnailJobs ? kMaxGridThumbnailJobs - grid_running_ : 0;
  const size_t claimed = std::min(free, grid_queue_.size() + chat_queue_.size());
  if (claimed > 0 && !preview_pool_) {
    preview_pool_ = std::make_unique<WorkerPool>(kMaxGridThumbnailJobs);
  }
  grid_running_ += claimed;
  return claimed;
}

void AttachmentFetchWorkflow::PostGridWorkers(const size_t count) {
  // preview_pool_ was set under mutex_ by the claim this follows and is only taken away by the destructor.
  for (size_t i = 0; i < count; ++i) {
    preview_pool_->Post(WorkerLane::Normal, [this]() { RunGridThumbnails(); });
  }
}

void AttachmentFetchWorkflow::CancelGridThumbnails(const uint64_t page_generation) {
  std::lock_guard lock(mutex_);
  std::erase_if(grid_queue_, [&](const GridThumbnailJob& job) { return job.generation == page_generation; });
}

std::string AttachmentFetchWorkflow::GridThumbnailPath(const std::string& thread_id,
                                                       const std::vector<uint8_t>& content_hash) const {
  if (profile_dir_.empty() || !AttachmentPosterExists(profile_dir_, thread_id, content_hash)) {
    return {};
  }
  return AttachmentPosterPath(profile_dir_, thread_id, content_hash);
}

void AttachmentFetchWorkflow::RunGridThumbnails() {
  for (;;) {
    GridThumbnailJob job;
    bool chat = false;
    std::string hex;
    ByteVector dek;
    uint64_t dek_generation = 0;
    {
      std::lock_guard lock(mutex_);
      if ((grid_queue_.empty() && chat_queue_.empty()) || dek_.empty() || previews_stopped_ ||
          !AppRuntime::IsRunning()) {
        --grid_running_;         // locked or quitting: the jobs left wait in the queues for SetDek
        delete_cv_.notify_all(); // under the lock: the destructor waits for this, then goes on to free the workflow
        return;
      }
      if (!chat_queue_.empty()) {
        // The chat first, its newest request first: those are the pictures on screen.
        job = std::move(chat_queue_.back());
        chat_queue_.pop_back();
        chat = true;
      } else {
        job = std::move(grid_queue_.front());
        grid_queue_.pop_front();
      }
      hex = AttachmentHashHex(job.content_hash);
      if (deleting_.contains(hex)) {
        if (chat) {
          chat_preview_keys_.erase(JobKey(job.thread_id, job.content_hash));
        }
        continue;
      }
      ++thumbnails_in_progress_[hex]; // started: a delete of these bytes waits for it
      dek = CopyDekUnlocked();
      dek_generation = dek_generation_;
    }
    const std::string key = JobKey(job.thread_id, job.content_hash);
    const std::shared_ptr<CasStore> content = Content();
    const bool exists_already = AttachmentPosterExists(profile_dir_, job.thread_id, job.content_hash);
    const bool attempt = content && AttachmentBlobExists(*content, job.content_hash) &&
                         !SuppressedIn(job.thread_id, job.content_hash) && !exists_already;
    // No lock held: decrypted once into memory (not through the plaintext memory cache: a large picture is not worth
    // keeping there), only the small JPEG is written (the preview's path).
    bool decrypted = false;
    Roe<std::string> made = Error("Nothing to thumbnail");
    if (attempt) {
      if (auto plain = LoadPrivateContent(*content, job.content_hash, dek)) {
        decrypted = true;
        made = EnsureAttachmentImageThumbnail(profile_dir_, job.thread_id, job.content_hash, job.mime, *plain);
      }
    }
    sodium_memzero(dek.data(), dek.size());
    bool notify = false;
    bool failed = false;
    {
      std::lock_guard lock(mutex_);
      const bool deleting = deleting_.contains(hex);
      // Locked (or unlocked with another key) while it ran: nothing made from it stays, and it is made again at the
      // next unlock; a decrypt that failed then says nothing about the picture.
      const bool key_changed = dek_generation_ != dek_generation;
      if (made) {
        if (key_changed || deleting || !AttachmentBlobExists(*content, job.content_hash)) {
          std::error_code ec;
          std::filesystem::remove(*made, ec);
        } else {
          notify = true;
        }
      } else if (decrypted && !key_changed && !deleting) {
        // The hook could not thumbnail valid bytes: not tried again (the grid's until the next unlock, the chat's this
        // run: its row becomes a file card).
        failed = true;
        (chat ? chat_preview_failed_ : grid_failed_).insert(key);
      } else if (chat && exists_already && !deleting && !key_changed) {
        notify = true; // made meanwhile (the download, the grid): the placeholder can take it
      }
      // A missing blob, a failed decrypt or a delete: not remembered, asked again when the row or cell shows again.
      const bool again = key_changed && !deleting && attempt && !notify;
      if (again) {
        if (chat) {
          chat_queue_.push_back(job);
        } else {
          grid_queue_.push_front(job);
        }
      } else if (chat) {
        chat_preview_keys_.erase(key);
      }
      if (--thumbnails_in_progress_[hex] <= 0) {
        thumbnails_in_progress_.erase(hex);
      }
    }
    delete_cv_.notify_all();
    if (chat && (notify || failed)) {
      NotifyChatPreviewDone(job.thread_id, job.content_hash, notify);
    } else if (notify) {
      NotifyGridThumbnailReady(job.thread_id, job.content_hash);
    }
  }
}

} // namespace pbr
