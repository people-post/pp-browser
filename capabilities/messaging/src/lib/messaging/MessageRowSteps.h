#pragma once

// What messaging does to a received row around its append (the conversation's IInboundRowSteps, CR029 move 3 step
// 3d-5): a delete for everyone (retract) and an edit (DEV/PLAN-message-edit.md) applied to the rows they aim at, in
// either order of arrival, and the cap on a message's reactions.

#include "common/thread/IInboundRowSteps.h"
#include "common/thread/IThreadStore.h"
#include "common/thread/ThreadTypes.h"
#include "common/Error.h"
#include "common/Module.h"

#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * Messaging's row steps, over the thread store. The receive pipeline owns one: its chat paths call it inside a copy's
 * turn, and the filing of a sibling's sent copy outside one. Its hooks are called inside the turn too (see
 * IInboundRowSteps): the inbox's retract and edit notices and the outbox's cancel keep state, write stores or post —
 * none ingests, takes the relay ingest lock or waits for another worker. They may be set at any time (an unset one is
 * not called).
 */
class MessageRowSteps final : public IInboundRowSteps, public Module {
public:
  explicit MessageRowSteps(IThreadStore& store);

  /** Called after a sender's retract wiped one of their messages here (`original` = the row before). */
  void SetOnMessageRetracted(
      std::function<void(const std::string& thread_id, const ThreadMessage& original)> callback) {
    on_message_retracted_ = std::move(callback);
  }
  /**
   * Called after a sender's edit rewrote one of their messages here (`before` / `after` = the row before and after).
   * Not called for a message that arrives with its edit already applied.
   */
  void SetOnMessageEdited(
      std::function<void(const std::string& thread_id, const ThreadMessage& before, const ThreadMessage& after)>
          callback) {
    on_message_edited_ = std::move(callback);
  }
  /** Drops a message's queued send: an edit of ours not sent yet, voided by something received here. */
  void SetCancelPendingSend(std::function<void(const std::string& message_id)> cancel) {
    cancel_pending_send_ = std::move(cancel);
  }

  /** A message withdrawn before it came is stored withdrawn; its waiting edits read; the reaction cap. */
  Roe<void> BeforeAppend(ThreadMessage& row, Pass& pass) override;
  /** The waiting edits settled; a retract or an edit applied to the message it aims at. */
  void AfterAppend(const ThreadMessage& stored, Pass& pass) override;

private:
  /** The edit rows a message found waiting when it arrived, and the one applied to it ("" none). */
  struct WaitingEdits final : public Found {
    std::vector<ThreadMessage> rows;
    std::string applied_id;
  };

  /** A retract from the target's own sender tombstones the target (when it is here already). */
  void ApplyInboundRetract(const ThreadMessage& persisted, Pass& pass);
  /** A message whose retract arrived first is stored as a tombstone straight away. */
  void TombstoneIfRetractedBeforeArrival(ThreadMessage& persisted, Pass& pass);
  /**
   * Before a row is stored (EditMessage.h). An edit: quiet (no unread, preview or notice); refused at once when its
   * message is here and it does not pass — stored blanked, its text never written. A message: the newest stored edit
   * of it that passes is applied to it as it is stored; the rows it found are returned, for SettleEdits once it is
   * stored (none changes before: a message not stored leaves its edits waiting as they were).
   */
  std::unique_ptr<WaitingEdits> PrepareEdits(ThreadMessage& persisted, Pass& pass);
  /** After the message PrepareEdits saw was stored: every edit row it found but the applied one is blanked. */
  void SettleEdits(const std::string& thread_id, const WaitingEdits* waiting);
  /** After an edit is stored: applied to its message when that is here and it passes; refused ones are blanked. */
  void ApplyInboundEdit(const ThreadMessage& persisted, Pass& pass);

  IThreadStore& store_;
  std::function<void(const std::string&, const ThreadMessage&)> on_message_retracted_;
  std::function<void(const std::string&, const ThreadMessage&, const ThreadMessage&)> on_message_edited_;
  std::function<void(const std::string&)> cancel_pending_send_;
};

} // namespace pbr
