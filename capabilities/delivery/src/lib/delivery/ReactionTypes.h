#pragma once

#include "core/types/EmojiKey.h"

#include <string>

namespace pbr {

inline constexpr const char* kAnnotationTypeReaction = "reaction";
inline constexpr const char* kAnnotationTypeReactionClear = "reaction_clear";
/** "Delete for everyone": the sender withdraws their own message (target); receivers tombstone it. */
inline constexpr const char* kAnnotationTypeRetract = "retract";
/**
 * Edit: the sender replaces the text of their own message (target) with `value`, the whole new text. Receivers check it
 * (lib/messaging/EditMessage.h) and rewrite the target row in place; the edit row itself is never shown.
 */
inline constexpr const char* kAnnotationTypeEdit = "edit";

inline std::string BuildReactionPayloadJson(const std::string& annotation_type, const std::string& target_message_id,
                                            const std::string& emoji) {
  // Keep JSON minimal and stable for ChatPayloadCodec::DecodeAnnotationJson.
  std::string escaped;
  escaped.reserve(emoji.size());
  for (char ch : emoji) {
    if (ch == '\\' || ch == '"') {
      escaped.push_back('\\');
    }
    escaped.push_back(ch);
  }
  return std::string("{\"annotation_type\":\"") + annotation_type + "\",\"target_message_id\":\"" + target_message_id +
         "\",\"value\":\"" + escaped + "\"}";
}

inline bool IsReactionAnnotationType(const std::string& annotation_type) {
  return annotation_type == kAnnotationTypeReaction || annotation_type == kAnnotationTypeReactionClear;
}

} // namespace pbr
