#pragma once

#include "feature/presenters/PictureSendQueue.h"

#include <functional>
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
  /** The end of item `id`'s send, reported to the queue (later, on the UI thread, only if the queue is still current). */
  std::function<void(uint64_t id, AttachmentSendOutcome outcome)> finished;
};

/**
 * Replaces `send_item` and `send_text` of `ports`: an item goes as an AI turn with the page's line as its question;
 * the line is not sent again after it (`send_text` answers "went" when the turn started, so the queue puts the line
 * back into the composer only when no turn started). Everything else in `ports` (release, files, clock, done) stays.
 */
void ApplyAiPictureSend(PictureSendPorts& ports, const std::string& thread_id, AiPictureSendDeps deps);

} // namespace pbr
