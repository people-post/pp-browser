#pragma once

#include "lib/conversation/GroupRosterRules.h"
#include "lib/delivery/ControlSend.h"
#include "lib/delivery/SendRelayOptions.h"
#include "domain/peers/OwnCards.h"
#include "common/Error.h"
#include "common/WorkerPool.h"
#include "common/chat/MessageRecordTypes.h"

#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * What the groups' membership workflows (GroupMembershipWorkflow, GroupInviteLinkWorkflow) need of messaging's sends
 * and inbox (CR029 move 3, step 3b): membership is the conversation's, but its direct messages, control-lane sends,
 * the account cards it signs and checks with, and the inbox's notice of a group ended elsewhere are messaging's
 * delivery orchestrator's. The conversations hub fills it (messaging's HubGroupMembershipMessaging).
 */
class IGroupMembershipMessaging {
public:
  virtual ~IGroupMembershipMessaging() = default;

  /** A membership event as a direct message in the thread `thread_id` (an invite, its answer, a rename). */
  virtual Roe<ThreadMessage> SendUserMessage(const std::string& thread_id, const std::string& text,
                                             const SendRelayOptions& options) = 0;
  /** One control-lane message to `peer_identity` (a roster request or reply, a join answer). */
  virtual Roe<void> SendControl(const std::string& peer_identity, const ThreadMessage& control, bool urgent,
                                bool with_card) = 0;
  /** Control-lane messages to many, each sealed for its own pair; `done` with each one's result. */
  virtual void SendControlToMany(std::vector<ControlSend> sends, ControlSendsDone done, WorkerLane lane) = 0;
  /** A notice to the other devices of our own account (a group ended here). */
  virtual Roe<void> NotifyOwnDevices(const ThreadMessage& control) = 0;
  /** This account's own key card and device list (M021): our changes' signer device, our card carried. */
  virtual OwnCards& OwnAccountCards() = 0;
  /** The newest card this device holds per account, for checking group changes (G018 item 9). */
  virtual GroupCardLookup GroupChangeCards() = 0;
  /** G016: a group ended by an answer or another device of ours: its chat's one unread count, preview and notice. */
  virtual void SurfaceGroupDissolved(const std::string& thread_id) = 0;
};

} // namespace pbr
