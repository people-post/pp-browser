#pragma once

// The receive pipeline's timeline step (D013, D020, D046; INVENTORY T2, T5): a received copy's place in its thread's
// numbering — the thread's sync state for the sender's numbering loaded, the ingest classifier run over the sender's
// replay window, and the outcome committed (the message stored with the state it leaves, the thread's epoch adopted, a
// refused message's seq consumed, a private chat latched compromised, a newer app's seq closed).

#include "common/thread/IThreadStore.h"
#include "common/thread/ThreadTypes.h"
#include "lib/conversation/E2eIngestClassifier.h"
#include "common/chat/SyncStateTypes.h"
#include "common/Module.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include "common/PbrCompat.h"

namespace pbr {

/** A received copy in its thread: the thread, the pair's epoch it was sent at, its seq and whose numbering. */
struct TimelineCopy {
  std::string thread_id;
  uint32_t session_epoch = 0;
  uint64_t sender_seq = 0;
  std::string message_id;
  /** The account that sent it: with `numbering`, whose replay window it is checked in. */
  std::string sender;
  /** Whose seqs the thread counts: a direct thread's participant, a group copy's sender. */
  std::string seq_owner;
  /** The sending device's numbering (M021, delivery's CopyNumbering): empty for the account's. */
  std::string numbering;
};

namespace thread_timeline {

/**
 * The seq of a refused message closed as empty: a resend is then a late fill (refused or applied again), never a
 * stall, a repair loop or, in a private chat, a compromise.
 */
void CloseRefusedSeq(PeerSyncState& state, uint64_t seq);

/**
 * Extend the contiguous run through sequences stored since (`stored(seq)`) or closed as empty (a refused
 * message's, `empty_closed_seqs`), and leave Gap once it reaches the newest loaded message. True when the state
 * changed.
 */
bool AdvanceContiguous(PeerSyncState& state, const std::function<bool(uint64_t)>& stored);

} // namespace thread_timeline

/**
 * The timeline step of the receive pipeline, over the thread store: the replay windows it keeps per thread, pair
 * epoch and sending device, and the sync state and rows it reads and writes. The pipeline owns one and runs a chat
 * copy (direct or group) through it in one Turn: the sync state, Classify, then one commit or refusal.
 */
class ThreadTimelineIngest : public Module {
public:
  explicit ThreadTimelineIngest(IThreadStore& store);

  /**
   * A copy's turn, held from its sync state to its commit or refusal; every call below runs inside one. Ingest runs on
   * more than one worker at once (relay batches, peer links, history sync), so copies take turns: none reads a sync
   * state another is about to replace, or a replay window another is changing, and a second copy of one message finds
   * the first stored. Nothing under a turn may wait for another copy's.
   */
  [[nodiscard]] std::unique_lock<std::mutex> Turn() { return std::unique_lock(turn_mutex_); }

  /** A direct copy's sync state, and the epoch the pair stood at before it. */
  struct DirectStart {
    PeerSyncState sync_state;
    uint32_t chat_target_epoch = 0;
  };
  /**
   * A direct copy's start: a chat opened for it (`new_thread`) or a device pair's numbering (`device_copy`, M021)
   * starts from scratch when nothing is held; the account pair's needs its state unless the copy is a sending
   * device's account copy or at an epoch the peer moved to. `epoch_before`: the pair's epoch as read before the copy
   * was opened. None: refused (logged).
   */
  std::optional<DirectStart> DirectSyncState(const TimelineCopy& copy, bool new_thread, bool device_copy,
                                             std::optional<uint32_t> epoch_before) const;
  /** A group copy's sync state: from scratch when nothing is held. */
  PeerSyncState GroupSyncState(const TimelineCopy& copy) const;

  /**
   * The copy's place in its numbering (E2eIngestClassifier), checked in its sender's replay window: `strict` for a
   * private chat, `authorized_older_backfill` for history asked for below the tail. A copy whose message is stored by
   * now (another copy's turn came first) is a duplicate.
   */
  IngestClassifierResult Classify(const TimelineCopy& copy, const PeerSyncState& sync_state, uint32_t chat_target_epoch,
                                  bool strict, bool authorized_older_backfill);

  /** D038: a private chat's numbering latches compromised (until a rotate or the pause). */
  void LatchCompromised(const TimelineCopy& copy, const IngestClassifierResult& classified);
  /**
   * A message refused after its sender verified (a membership or control that did not apply, the annotation cap, a
   * psk_rotate refused): its seq is consumed — closed as empty in its numbering's sync state — so sync never stalls
   * on it (INVENTORY T5). Not at an epoch advance: the epoch moves with a stored message only.
   */
  void ConsumeRefusedSeq(const TimelineCopy& copy, const IngestClassifierResult& classified);
  /**
   * The message stored as the account pair's first at a new epoch: the thread adopts the epoch with the state, and
   * the window at `old_epoch` goes. False when it was not stored: the copy's window goes instead (it took the seq).
   */
  bool CommitEpochAdopt(const TimelineCopy& copy, const ThreadMessage& persisted, uint32_t old_epoch,
                        const IngestClassifierResult& classified);
  /**
   * The message stored, then the sync state it leaves. At an epoch advance, the window at `advanced_from` (when
   * given) goes. False when it was not stored: the state is left as it was and the copy's window goes (it took the
   * seq, which would refuse the copy when it comes again — in a private chat, as a compromise).
   */
  bool Commit(const TimelineCopy& copy, const ThreadMessage& persisted, const IngestClassifierResult& classified,
              std::optional<uint32_t> advanced_from);
  /**
   * A newer app's copy (T2) at the epoch the pair is at: unless a row holds its seq, the seq is closed as empty (a
   * genuine message there would still be taken as a late fill) and the tail moves through it and whatever was held
   * after it, so the thread leaves Gap and no repair asks for it again.
   */
  void CloseNewerSeq(const TimelineCopy& copy);

  /**
   * A sync state changed outside a copy's ingest (history sync closing an empty gap, or moving the tail through rows
   * stored): read, changed by `update` (false: nothing to write) and written in one turn, so it neither drops a copy's
   * commit nor is dropped by one. Takes the turn itself: never call it inside one; `update` may read the store but
   * never ingests or waits for another worker. An error: the state was not read or not kept.
   */
  Roe<void> UpdateSyncState(const std::string& thread_id, uint32_t session_epoch,
                            const std::function<bool(PeerSyncState&)>& update);

private:
  /** A sender's numbering in a thread: a group thread holds one per member (and per pair epoch). */
  struct ReplayKey {
    std::string thread_id;
    uint32_t session_epoch = 0;
    std::string sender;

    bool operator==(const ReplayKey& other) const {
      return thread_id == other.thread_id && session_epoch == other.session_epoch && sender == other.sender;
    }
  };

  struct ReplayKeyHash {
    size_t operator()(const ReplayKey& key) const {
      return std::hash<std::string>{}(key.thread_id) ^ (static_cast<size_t>(key.session_epoch) << 1) ^
             (std::hash<std::string>{}(key.sender) << 2);
    }
  };

  /** The replay window's owner: the sender and its device's numbering. */
  static std::string ReplayOwner(const TimelineCopy& copy) { return copy.sender + "/" + copy.numbering; }
  std::optional<std::string> FindMessageIdAtSeq(const std::string& thread_id, uint32_t session_epoch,
                                                const std::string& seq_owner_contact_id, uint64_t sender_seq,
                                                const std::string& sender_device) const;
  ReplayWindow& ReplayWindowFor(const std::string& thread_id, uint32_t session_epoch, const std::string& sender);
  /** A copy not stored: its window goes (rebuilt from the stored tail on the next copy). */
  void ForgetWindow(const TimelineCopy& copy);

  IThreadStore& store_;
  /** Held by a copy's Turn: the windows below, and each numbering's sync state from read to write. */
  std::mutex turn_mutex_;
  std::unordered_map<ReplayKey, ReplayWindow, ReplayKeyHash> replay_windows_;
};

} // namespace pbr
