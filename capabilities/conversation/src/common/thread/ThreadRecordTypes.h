#pragma once

#include "common/chat/MessageRecordTypes.h"
#include "common/chat/ThreadChannel.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace pbr {

inline constexpr const char* kAiAssistantContactId = "ai:assistant";

enum class ThreadKind { Ai, Direct, Group };

struct Thread {
  std::string id;
  ThreadKind kind = ThreadKind::Ai;
  ThreadChannel channel = ThreadChannel::None;
  std::string title;
  /** Per-device group nickname override; wins over shared title at render time. */
  std::string local_title;
  std::vector<std::string> participant_contact_ids;
  std::string peer_identity_kind;
  std::string peer_identity_value;
  /** Wire group scope when kind=Group (D076). */
  std::optional<std::string> group_id;
  int64_t updated_at = 0;
  int unread_count = 0;
  std::string preview;
  bool encrypted = false;
  /**
   * Shown in the chat list. A direct chat made only by a group's membership events (they travel as direct messages)
   * is not listed until something readable is in it or the user opens it; once listed it stays. Every other
   * thread, and every thread from before this existed, is listed.
   */
  bool listed = true;
};

/** The thread's peer and channel, as delivery keys its session by them (a group's and an AI chat's peer is empty). */
inline DirectChatTarget DirectChatTargetOf(const Thread& thread) {
  DirectChatTarget target;
  target.peer_identity_kind = thread.peer_identity_kind;
  target.peer_identity_value = thread.peer_identity_value;
  target.channel = thread.channel;
  return target;
}

/**
 * `ThreadMessage::generation` of a message that belongs to an on-device app action (the user's command, the
 * question asked back, the template answer, the list to pick from). Shown in the chat, but never part of the
 * history or context sent to a model: it may carry contact remarks (DEV/PLAN-local-app-actions.md).
 */
inline constexpr const char* kLocalActionGeneration = "local_action";

inline bool IsLocalActionMessage(const ThreadMessage& message) {
  return message.generation && *message.generation == kLocalActionGeneration;
}

/**
 * `ThreadMessage::generation` of a news item read in an AI conversation (DEV/PLAN-news-inline-digest.md): the request
 * (the item's URL and a fixed sentence), the faithful digest of the article, and the "could not be read" answer. Never
 * shown in the chat (the digest shows in the reader sheet), never a preview, an unread count or the chat's name; they
 * stay in the history sent to the model, so a follow-up knows what was read. A digest brief_AI translated from the
 * article's language (done.translated) is kNewsDigestTranslatedGeneration: the same as a digest everywhere, and the
 * reader says it is an AI translation.
 */
inline constexpr const char* kNewsRequestGeneration = "news_request";
inline constexpr const char* kNewsDigestGeneration = "news_digest";
inline constexpr const char* kNewsDigestTranslatedGeneration = "news_digest_translated";
inline constexpr const char* kNewsFailedGeneration = "news_failed";

/** A news read's digest, translated or not (it counts as read). */
inline bool IsNewsDigestMessage(const ThreadMessage& message) {
  return message.generation &&
         (*message.generation == kNewsDigestGeneration || *message.generation == kNewsDigestTranslatedGeneration);
}

inline bool IsHiddenNewsMessage(const ThreadMessage& message) {
  return IsNewsDigestMessage(message) || (message.generation && (*message.generation == kNewsRequestGeneration ||
                                                                 *message.generation == kNewsFailedGeneration));
}

} // namespace pbr
