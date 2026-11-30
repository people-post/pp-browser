#pragma once

#include "common/Error.h"
#include "common/chat/MessageRecordTypes.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * The message rows as delivery uses them (CR029 move 3, step 3a): a send of ours appends its row, the outbox marks a
 * send's outcome on it (DeliveryRowMark), and the reaction cap counts what is aimed at a message (OutboundMessage).
 * The conversation's transcript port is this and more; the app's thread store fills both over the same rows (CR024).
 */
class IMessageRows {
public:
  virtual ~IMessageRows() = default;

  virtual Roe<ThreadMessage> AppendMessage(const ThreadMessage& message) = 0;
  /** One message by id (nullopt when unknown). */
  virtual Roe<std::optional<ThreadMessage>> GetMessage(const std::string& thread_id,
                                                       const std::string& message_id) const = 0;
  /**
   * A send's outcome on one row: its delivery state, and its transport when one is given — nothing else, so a mark
   * that lands after the row was rewritten (an edit of ours blanked) never brings its old words back.
   * `unless_delivered`: left alone when the row already shows delivered. false when nothing changed (unknown id, or
   * delivered under `unless_delivered`).
   */
  virtual Roe<bool> UpdateMessageDelivery(const std::string& thread_id, const std::string& message_id,
                                          MessageDelivery delivery, std::optional<MessageTransport> transport,
                                          bool unless_delivered) = 0;
  /** Every annotation row aimed at `target_message_id` (cheap: no row is read). */
  virtual Roe<int64_t> CountAnnotationsForTarget(const std::string& thread_id,
                                                 const std::string& target_message_id) const = 0;
  /** Annotation rows aimed at `target_message_id`. */
  virtual Roe<std::vector<ThreadMessage>> GetAnnotationsForTarget(const std::string& thread_id,
                                                                  const std::string& target_message_id) const = 0;
};

} // namespace pbr
