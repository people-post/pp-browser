#include "lib/messaging/MessageRowSteps.h"

#include "lib/messaging/EditMessage.h"

#include "lib/delivery/ChatPayloadCodec.h"
#include "lib/delivery/OutboundMessage.h"
#include "lib/delivery/ReactionTypes.h"

#include "common/Logger.h"
#include "common/PbrCompat.h"

namespace pbr {

namespace {

Roe<void> RejectIfAnnotationCapExceeded(IThreadStore& store, const ThreadMessage& persisted) {
  if (persisted.content_type != ChatContentType::Annotation) {
    return {};
  }
  const std::string target_id = persisted.target_message_id.value_or("");
  if (target_id.empty()) {
    return {};
  }
  if (auto fields = ChatPayloadCodec::DecodeAnnotationJson(persisted.payload_json);
      fields && (fields->annotation_type == kAnnotationTypeRetract || fields->annotation_type == kAnnotationTypeEdit)) {
    return {}; // the cap guards against reaction floods; it must never stop a delete or an edit (only one is kept)
  }
  auto reached = AnnotationCapReached(store, persisted.thread_id, target_id); // deletes and edits do not count
  if (!reached) {
    return reached.error();
  }
  if (*reached) {
    return Error("Annotation cap exceeded for target");
  }
  return {};
}

/** `annotation` withdraws `target`: a retract, aimed at it, from the target's own sender. */
bool IsRetractOf(const ThreadMessage& annotation, const ThreadMessage& target) {
  if (annotation.content_type != ChatContentType::Annotation || annotation.target_message_id != target.id ||
      annotation.sender_contact_id != target.sender_contact_id) {
    return false;
  }
  auto fields = ChatPayloadCodec::DecodeAnnotationJson(annotation.payload_json);
  return fields && fields->annotation_type == kAnnotationTypeRetract;
}

} // namespace

MessageRowSteps::MessageRowSteps(IThreadStore& store) : store_(store) {
  redirectLogger("MessageRowSteps");
}

Roe<void> MessageRowSteps::BeforeAppend(ThreadMessage& row, Pass& pass) {
  TombstoneIfRetractedBeforeArrival(row, pass);
  pass.found = PrepareEdits(row, pass);
  return RejectIfAnnotationCapExceeded(store_, row);
}

void MessageRowSteps::AfterAppend(const ThreadMessage& stored, Pass& pass) {
  SettleEdits(stored.thread_id, dynamic_cast<const WaitingEdits*>(pass.found.get()));
  ApplyInboundRetract(stored, pass);
  ApplyInboundEdit(stored, pass);
}

void MessageRowSteps::ApplyInboundRetract(const ThreadMessage& persisted, Pass& pass) {
  if (persisted.content_type != ChatContentType::Annotation || !persisted.target_message_id) {
    return;
  }
  auto fields = ChatPayloadCodec::DecodeAnnotationJson(persisted.payload_json);
  if (!fields || fields->annotation_type != kAnnotationTypeRetract) {
    return;
  }
  pass.deleted_by_sender = true;
  pass.quiet = true;
  if (*persisted.target_message_id == persisted.id) {
    // History placeholder for a message its sender deleted (ChatHistoryResponder): it fills the seq, and
    // shows as "This message was deleted".
    (void)store_.DeleteMessageContent(persisted.thread_id, persisted.id);
    (void)BlankEditRowsFor(store_, persisted.thread_id, persisted.id, {}, cancel_pending_send_);
    return;
  }
  auto found = store_.GetMessage(persisted.thread_id, *persisted.target_message_id);
  if (!found || !found->has_value()) {
    return; // target not here yet: the stored retract tombstones it on arrival
  }
  const ThreadMessage target = **found;
  if (target.content_type == ChatContentType::Deleted || target.content_type == ChatContentType::Annotation ||
      target.content_type == ChatContentType::System) {
    return; // only a message can be withdrawn, not a reaction or a system line
  }
  if (!IsRetractOf(persisted, target)) {
    log().warning << "retract ignored: not from the message's sender";
    return;
  }
  auto deleted = store_.DeleteMessageContent(persisted.thread_id, target.id);
  if (deleted && *deleted) {
    // No edited words outlive the message; an edit of ours still queued is not sent (our delete, from another device).
    (void)BlankEditRowsFor(store_, persisted.thread_id, target.id, {}, cancel_pending_send_);
  }
  if (deleted && *deleted && on_message_retracted_) {
    on_message_retracted_(persisted.thread_id, target);
  }
}

std::unique_ptr<MessageRowSteps::WaitingEdits> MessageRowSteps::PrepareEdits(ThreadMessage& persisted, Pass& pass) {
  if (persisted.content_type == ChatContentType::Annotation) {
    if (!IsEditAnnotation(persisted) || !persisted.target_message_id) {
      return nullptr;
    }
    pass.quiet = true; // an edit is no news: no unread count, preview or notice
    if (EditTextOf(persisted).value_or("").empty()) {
      return nullptr; // blanked already (a superseded edit served by history)
    }
    auto found = store_.GetMessage(persisted.thread_id, *persisted.target_message_id);
    if (!found || !found->has_value()) {
      return nullptr; // its message is not here yet: judged when it arrives
    }
    if (const EditRefusal refusal = CheckEdit(persisted, **found); refusal != EditRefusal::None) {
      log().info << "edit ignored: " << EditRefusalName(refusal);
      persisted = BlankedEdit(std::move(persisted)); // kept for its id and seq; the words are not stored
    }
    return nullptr;
  }
  if (persisted.content_type == ChatContentType::System) {
    return nullptr; // never a target; checked often (calls), so not even counted
  }
  auto count = store_.CountAnnotationsForTarget(persisted.thread_id, persisted.id); // cheap, no decrypt
  if (!count || *count == 0) {
    return nullptr;
  }
  auto annotations = store_.GetAnnotationsForTarget(persisted.thread_id, persisted.id);
  if (!annotations) {
    return nullptr;
  }
  // An edit can overtake its message: judged now against it, each one; the newest that passes is applied.
  const std::optional<ThreadMessage> newest =
      persisted.content_type == ChatContentType::Deleted ? std::nullopt : NewestPassingEdit(*annotations, persisted);
  if (newest) {
    persisted = WithEdit(std::move(persisted), *newest);
  }
  auto waiting = std::make_unique<WaitingEdits>();
  waiting->rows = std::move(*annotations);
  waiting->applied_id = newest ? newest->id : std::string();
  return waiting;
}

void MessageRowSteps::SettleEdits(const std::string& thread_id, const WaitingEdits* waiting) {
  if (waiting) {
    // Every other edit row read by PrepareEdits goes blank (the one full read of them, once per message).
    (void)BlankEditRows(store_, thread_id, waiting->rows, waiting->applied_id, cancel_pending_send_);
  }
}

void MessageRowSteps::ApplyInboundEdit(const ThreadMessage& persisted, Pass& pass) {
  if (!IsEditAnnotation(persisted) || !persisted.target_message_id) {
    return;
  }
  pass.quiet = true;
  if (EditTextOf(persisted).value_or("").empty()) {
    return;
  }
  auto found = store_.GetMessage(persisted.thread_id, *persisted.target_message_id);
  if (!found || !found->has_value()) {
    return; // waits for its message (PrepareEdits applies it then)
  }
  const ThreadMessage target = **found;
  if (const EditRefusal refusal = CheckEdit(persisted, target); refusal != EditRefusal::None) {
    log().info << "edit ignored: " << EditRefusalName(refusal);
    ThreadMessage blank = BlankedEdit(persisted);
    (void)store_.UpdateMessage(blank);
    return;
  }
  ThreadMessage edited = WithEdit(target, persisted);
  edited.thread_id = persisted.thread_id;
  auto updated = store_.UpdateMessage(edited);
  if (!updated || !*updated) {
    log().warning << "edit not applied: the message row was not updated";
    (void)store_.UpdateMessage(BlankedEdit(persisted)); // only the applied edit row keeps its words
    return;
  }
  // Only the edit the message carried had words left: blanking it is all (no read of every edit row).
  (void)BlankReplacedEdit(store_, persisted.thread_id, target, persisted.id, cancel_pending_send_);
  if (on_message_edited_) {
    on_message_edited_(persisted.thread_id, target, edited);
  }
}

void MessageRowSteps::TombstoneIfRetractedBeforeArrival(ThreadMessage& persisted, Pass& pass) {
  if (persisted.content_type == ChatContentType::Annotation || persisted.content_type == ChatContentType::System ||
      persisted.content_type == ChatContentType::Deleted) {
    return;
  }
  auto count = store_.CountAnnotationsForTarget(persisted.thread_id, persisted.id); // cheap, no decrypt
  if (!count || *count == 0) {
    return;
  }
  auto annotations = store_.GetAnnotationsForTarget(persisted.thread_id, persisted.id);
  if (!annotations) {
    return;
  }
  for (const ThreadMessage& annotation : *annotations) {
    if (IsRetractOf(annotation, persisted)) {
      persisted.content_type = ChatContentType::Deleted;
      persisted.text.clear();
      persisted.payload_json.clear();
      persisted.content_rml.reset();
      pass.deleted_by_sender = true;
      pass.quiet = true;
      return;
    }
  }
}

} // namespace pbr
