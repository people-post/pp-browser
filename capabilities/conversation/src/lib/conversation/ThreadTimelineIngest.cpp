#include "lib/conversation/ThreadTimelineIngest.h"

#include <algorithm>

namespace pbr {

namespace thread_timeline {

void CloseRefusedSeq(PeerSyncState& state, const uint64_t seq) {
  if (std::find(state.empty_closed_seqs.begin(), state.empty_closed_seqs.end(), seq) == state.empty_closed_seqs.end()) {
    state.empty_closed_seqs.push_back(seq);
  }
}

bool AdvanceContiguous(PeerSyncState& state, const std::function<bool(uint64_t)>& stored) {
  bool changed = false;
  const auto closed = [&state](const uint64_t seq) {
    return std::find(state.empty_closed_seqs.begin(), state.empty_closed_seqs.end(), seq) !=
           state.empty_closed_seqs.end();
  };
  // A seq closed as empty (a refused message's, T5) counts as held: the tail moves past it.
  while (state.contiguous_peer_seq < state.loaded_max_seq &&
         (stored(state.contiguous_peer_seq + 1) || closed(state.contiguous_peer_seq + 1))) {
    ++state.contiguous_peer_seq;
    changed = true;
  }
  if (state.phase == PeerSyncPhase::Gap && state.contiguous_peer_seq == state.loaded_max_seq) {
    state.phase = PeerSyncPhase::Ok;
    changed = true;
  }
  return changed;
}

} // namespace thread_timeline

ThreadTimelineIngest::ThreadTimelineIngest(IThreadStore& store) : store_(store) {
  redirectLogger("ThreadTimelineIngest");
}

std::optional<ThreadTimelineIngest::DirectStart> ThreadTimelineIngest::DirectSyncState(
    const TimelineCopy& copy, const bool new_thread, const bool device_copy,
    const std::optional<uint32_t> epoch_before) const {
  DirectStart start;
  start.chat_target_epoch = copy.session_epoch;
  if (new_thread) {
    start.sync_state = DefaultPeerSyncState();
  } else if (device_copy) {
    // The device pair's numbering (M021): its own receive state, from scratch for a pair new to us.
    start.chat_target_epoch = epoch_before.value_or(copy.session_epoch);
    auto loaded_sync_state = store_.GetPeerSyncState(copy.thread_id, copy.session_epoch, copy.numbering);
    start.sync_state = loaded_sync_state ? *loaded_sync_state : DefaultPeerSyncState();
  } else {
    auto loaded_epoch = store_.GetChatTargetSessionEpoch(copy.thread_id);
    if (!loaded_epoch) {
      log().info << "refuse message_id=" << copy.message_id << ": chat target epoch unreadable";
      return std::nullopt;
    }
    start.chat_target_epoch = epoch_before.value_or(*loaded_epoch);

    auto loaded_sync_state = store_.GetPeerSyncState(copy.thread_id, copy.session_epoch, copy.numbering);
    if (loaded_sync_state) {
      start.sync_state = *loaded_sync_state;
    } else if (!copy.numbering.empty()) {
      start.sync_state = DefaultPeerSyncState(); // a sending device's account copies, new to us (M021)
    } else if (copy.session_epoch > start.chat_target_epoch) {
      start.sync_state = DefaultPeerSyncState(); // the peer moved the pair to an epoch nothing is held in yet
    } else {
      log().info << "refuse message_id=" << copy.message_id << " epoch=" << copy.session_epoch << ": no sync state ("
                 << loaded_sync_state.error().message << ")";
      return std::nullopt;
    }
  }
  return start;
}

PeerSyncState ThreadTimelineIngest::GroupSyncState(const TimelineCopy& copy) const {
  PeerSyncState sync_state = DefaultPeerSyncState();
  if (auto loaded = store_.GetPeerSyncState(copy.thread_id, copy.session_epoch, copy.numbering)) {
    sync_state = *loaded;
  }
  return sync_state;
}

IngestClassifierResult ThreadTimelineIngest::Classify(const TimelineCopy& copy, const PeerSyncState& sync_state,
                                                      const uint32_t chat_target_epoch, const bool strict,
                                                      const bool authorized_older_backfill) {
  IngestClassifierInput classifier_input;
  classifier_input.sender_seq = copy.sender_seq;
  classifier_input.session_epoch = copy.session_epoch;
  classifier_input.message_id = copy.message_id;
  classifier_input.sync_state = sync_state;
  classifier_input.chat_target_epoch = chat_target_epoch;
  classifier_input.strict_mode = strict;
  classifier_input.authorized_older_backfill = authorized_older_backfill;
  auto stored = store_.HasMessageId(copy.thread_id, copy.message_id); // the caller's check came before this turn
  classifier_input.has_message_id = stored && *stored;
  classifier_input.existing_message_id_at_seq =
      FindMessageIdAtSeq(copy.thread_id, copy.session_epoch, copy.seq_owner, copy.sender_seq, copy.numbering);

  auto& replay_window = ReplayWindowFor(copy.thread_id, copy.session_epoch, ReplayOwner(copy));
  return E2eIngestClassifier::Classify(classifier_input, replay_window);
}

void ThreadTimelineIngest::LatchCompromised(const TimelineCopy& copy, const IngestClassifierResult& classified) {
  PeerSyncState compromised_state = classified.sync_state;
  compromised_state.phase = PeerSyncPhase::Compromised;
  (void)store_.SetPeerSyncState(copy.thread_id, copy.session_epoch, compromised_state, copy.numbering);
}

void ThreadTimelineIngest::ConsumeRefusedSeq(const TimelineCopy& copy, const IngestClassifierResult& classified) {
  if (copy.thread_id.empty() || classified.decision == IngestDecision::AcceptEpochAdvance) {
    return; // the next message at the new epoch advances it; nothing waits on this seq
  }
  PeerSyncState state = classified.sync_state;
  thread_timeline::CloseRefusedSeq(state, copy.sender_seq);
  if (auto kept = store_.SetPeerSyncState(copy.thread_id, copy.session_epoch, state, copy.numbering); !kept) {
    log().warning << "refused message_id=" << copy.message_id << ": seq not consumed: " << kept.error().message;
    return;
  }
  log().info << "refused message_id=" << copy.message_id << " seq=" << copy.sender_seq << " consumed";
}

bool ThreadTimelineIngest::CommitEpochAdopt(const TimelineCopy& copy, const ThreadMessage& persisted,
                                            const uint32_t old_epoch, const IngestClassifierResult& classified) {
  if (!store_.AppendMessageWithPassiveEpochAdopt(persisted, old_epoch, copy.session_epoch, classified.sync_state)) {
    ForgetWindow(copy);
    return false;
  }
  replay_windows_.erase(ReplayKey{copy.thread_id, old_epoch, ReplayOwner(copy)});
  return true;
}

bool ThreadTimelineIngest::Commit(const TimelineCopy& copy, const ThreadMessage& persisted,
                                  const IngestClassifierResult& classified,
                                  const std::optional<uint32_t> advanced_from) {
  if (!store_.AppendMessage(persisted)) {
    ForgetWindow(copy);
    return false;
  }
  (void)store_.SetPeerSyncState(copy.thread_id, copy.session_epoch, classified.sync_state, copy.numbering);
  if (advanced_from && classified.decision == IngestDecision::AcceptEpochAdvance) {
    replay_windows_.erase(ReplayKey{copy.thread_id, *advanced_from, ReplayOwner(copy)});
  }
  return true;
}

void ThreadTimelineIngest::CloseNewerSeq(const TimelineCopy& copy) {
  if (FindMessageIdAtSeq(copy.thread_id, copy.session_epoch, copy.seq_owner, copy.sender_seq, copy.numbering)) {
    return;
  }
  PeerSyncState state = DefaultPeerSyncState();
  if (auto loaded = store_.GetPeerSyncState(copy.thread_id, copy.session_epoch, copy.numbering)) {
    state = *loaded;
  }
  if (copy.sender_seq <= state.history_floor_seq) {
    return;
  }
  const bool fresh = state.contiguous_peer_seq == 0 && state.loaded_max_seq == 0;
  thread_timeline::CloseRefusedSeq(state, copy.sender_seq);
  if (copy.sender_seq > state.loaded_max_seq) {
    state.loaded_max_seq = copy.sender_seq;
  }
  if (state.loaded_min_seq == 0 || copy.sender_seq < state.loaded_min_seq) {
    state.loaded_min_seq = copy.sender_seq;
  }
  if (fresh) {
    state.contiguous_peer_seq = copy.sender_seq; // the first seen starts the numbering, as a bootstrap does
  } else if (copy.sender_seq > state.contiguous_peer_seq + 1) {
    state.phase = PeerSyncPhase::Gap; // the seqs before it are real messages still to come
  }
  // The tail moves through it and whatever was held after it: the thread leaves Gap, no repair asks again.
  (void)thread_timeline::AdvanceContiguous(state, [&](const uint64_t seq) {
    return FindMessageIdAtSeq(copy.thread_id, copy.session_epoch, copy.seq_owner, seq, copy.numbering).has_value();
  });
  if (auto kept = store_.SetPeerSyncState(copy.thread_id, copy.session_epoch, state, copy.numbering); !kept) {
    log().warning << "newer envelope message_id=" << copy.message_id << ": seq not closed: " << kept.error().message;
  }
}

Roe<void> ThreadTimelineIngest::UpdateSyncState(const std::string& thread_id, const uint32_t session_epoch,
                                                const std::function<bool(PeerSyncState&)>& update) {
  const std::unique_lock<std::mutex> turn = Turn();
  auto state = store_.GetPeerSyncState(thread_id, session_epoch);
  if (!state) {
    return state.error();
  }
  if (!update(*state)) {
    return {};
  }
  return store_.SetPeerSyncState(thread_id, session_epoch, *state);
}

std::optional<std::string> ThreadTimelineIngest::FindMessageIdAtSeq(const std::string& thread_id,
                                                                    const uint32_t session_epoch,
                                                                    const std::string& seq_owner_contact_id,
                                                                    const uint64_t sender_seq,
                                                                    const std::string& sender_device) const {
  SeqRangeQuery query;
  query.session_epoch = session_epoch;
  query.seq_owner_contact_id = seq_owner_contact_id;
  query.sender_device = sender_device;
  query.min_sender_seq = sender_seq;
  query.max_sender_seq = sender_seq;
  query.limit = 1;
  auto rows = store_.GetMessagesBySeqRange(thread_id, query);
  if (!rows || rows->empty()) {
    return std::nullopt;
  }
  return rows->front().id;
}

void ThreadTimelineIngest::ForgetWindow(const TimelineCopy& copy) {
  // The window took the copy's seq when it was classified and cannot give one back: it goes, and the next copy's
  // starts again from the stored tail (CatchUpTo), as after a restart, so the copy is taken when it comes again.
  replay_windows_.erase(ReplayKey{copy.thread_id, copy.session_epoch, ReplayOwner(copy)});
}

ReplayWindow& ThreadTimelineIngest::ReplayWindowFor(const std::string& thread_id, const uint32_t session_epoch,
                                                    const std::string& sender) {
  const ReplayKey key{thread_id, session_epoch, sender};
  return replay_windows_[key];
}

} // namespace pbr
