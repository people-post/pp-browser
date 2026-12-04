#pragma once

#include "feature/presenters/PictureSendQueue.h"

#include "common/thread/ThreadRecordTypes.h"

#include <functional>
#include <optional>
#include <string>

namespace pbr {

/**
 * The AI conversation sends a picture through the same preview page and queue as a chat does, but the queue's items go
 * to the assistant: one turn per picture, the page's line is that turn's question (not a separate message). Pure
 * apart from the ports.
 */
struct AiPictureSendDeps {
  /**
   * Prepares `path` (downsized, metadata stripped) and starts the AI turn in `thread_id` with `caption` as the
   * question. `done(true)` when the turn started, `done(false)` when it did not (the host said why). UI thread.
   */
  std::function<void(const std::string& thread_id, const std::string& path, const std::string& caption,
                     std::function<void(bool started)> done)>
      send;
  /** The line typed on the page when Send was tapped (the queue's text). */
  std::function<std::string()> caption;
  /** The end of item `id`'s send, reported to the queue (on the UI thread, and only while `queue_current` holds). */
  std::function<void(uint64_t id, AttachmentSendOutcome outcome)> finished;
  /** Runs `work` later on the UI thread (the host's own guard on its lifetime goes here); empty: run it at once. */
  std::function<void(std::function<void()> work)> post_ui;
  /** Whether the queue the item belongs to is still the host's current one; empty: always. */
  std::function<bool()> queue_current;
  /**
   * The item's file when its queue is gone (lock, sign-out) before the send ended: nobody else holds it any more, so
   * it is released here, as the peer path does (`owned`: a file this app made, e.g. a pasted picture). Every exit of an
   * item releases its file exactly once: the queue on success / cancel / failure, this on a vanished queue.
   */
  std::function<void(const std::string& path, bool owned)> release_gone;
};

/**
 * Replaces `send_item` and `send_text` of `ports`: an item goes as an AI turn with the page's line as its question;
 * the line is not sent again after it (`send_text` answers "went" when the turn started, so the queue puts the line
 * back into the composer only when no turn started). Everything else in `ports` (release, files, clock, done) stays.
 */
void ApplyAiPictureSend(PictureSendPorts& ports, const std::string& thread_id, AiPictureSendDeps deps);

/** Where a picture queue's items go. */
enum class PictureRoute {
  Ai,     // the assistant: one turn per picture
  Peer,   // an upload to the chat's people
  Refused // no such conversation: nothing is sent anywhere
};

/**
 * The one decision "is this an AI thread": the AI home key (`home_key`, a thread-to-be) and a thread of kind Ai go to the
 * assistant; a direct or group chat uploads to its people; an empty id, or an id with no thread (`kind` empty), is
 * refused — never guessed to be a chat.
 */
PictureRoute RoutePictureQueue(const std::string& thread_id, const std::string& home_key,
                               const std::optional<ThreadKind>& kind);

/**
 * Applies the route to `ports` (which hold the peer upload): Ai replaces them with the AI ports built by `make_ai_deps`
 * (called only then); Peer leaves them; Refused touches nothing and returns false.
 */
bool ApplyPictureRoute(PictureSendPorts& ports, const std::string& thread_id, const std::string& home_key,
                       const std::optional<ThreadKind>& kind, const std::function<AiPictureSendDeps()>& make_ai_deps);

} // namespace pbr
