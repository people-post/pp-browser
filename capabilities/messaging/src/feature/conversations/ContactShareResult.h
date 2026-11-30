#pragma once

#include "common/Error.h"
#include "common/PbrCompat.h"
#include "common/thread/ThreadRecordTypes.h"

namespace pbr {

/** Where sharing a contact's card into a chat stopped. */
enum class ContactShareStage {
  /** Getting the contact's card (none kept, lookup failed, contact gone): asking for the card again can mend it. */
  Card,
  /** Sending the card into the chat (messaging not ready, chat gone, not a member): another card changes nothing. */
  Send,
};

/**
 * What ConversationsHub::ShareContactStaged did: the message sent, or the error and the stage it came from (so a caller
 * decides to ask for the card again by where the failure happened, never by the error's words or a made-up code).
 */
struct ContactShareResult {
  Roe<ThreadMessage> message = Error("Nothing to share");
  /** Meaningful only when `message` is an error. */
  ContactShareStage failed_at = ContactShareStage::Send;

  explicit operator bool() const { return static_cast<bool>(message); }
  /** The failure; only when not sent. */
  const Error& error() const { return message.error(); }
};

} // namespace pbr
