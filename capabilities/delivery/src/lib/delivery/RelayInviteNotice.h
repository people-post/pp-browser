#pragma once

#include "common/chat/MessageRecordTypes.h"
#include "common/chat/SystemControl.h"

#include "core/net/RelayLink.h"
#include "core/net/certificate/NodeRelayRecords.h"

#include "common/Error.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * Invites to a node relay between two accounts' apps (node-relay NR008, NR4 step 7), on the control lane, peer to peer
 * — as relay grants travel (docs/contracts/ACCOUNT_CARD.md § Relay invites): the relay's owner sends the invite and the
 * relay's link (`relay_invite`); the invitee confirms it kept it (`relay_invite_ack`); the owner says it ended
 * (`relay_invite_end`: revoked, the invitee drops the relay).
 */
namespace relay_invite {

inline constexpr const char kFamily[] = "relay_invite";
inline constexpr const char kInviteControlType[] = "relay_invite";
inline constexpr const char kAckControlType[] = "relay_invite_ack";
inline constexpr const char kEndControlType[] = "relay_invite_end";
/** An invite lasts 90 days and is sent again unconfirmed: a notice a week old is still worth reading. */
inline constexpr int64_t kNoticeMaxAgeMs = 7LL * 24 * 60 * 60 * 1000;

enum class NoticeKind { Invite, Ack, End };

struct Notice {
  NoticeKind kind = NoticeKind::Invite;
  /** Invite: the invite, read (RelayInviteFromJson); its signature is the receiver's to check. */
  std::optional<RelayInvite> invite;
  /** Invite: where the relay is (pp-specs LINK.md); its relay id is the invite's. */
  NodeRelayLink link;
  /** Invite: one this app cannot read (a newer version or algorithm): no `invite`. */
  bool newer_format = false;
  /** Ack, End: the relay. Ack: the `issued_at` of the invite kept. */
  RelayId relay_id;
  int64_t issued_at = 0;
};

/** The invite and its relay's link (the link's relay id must be the invite's). */
Roe<ThreadMessage> BuildInvite(const RelayInvite& invite, const NodeRelayLink& link);
Roe<ThreadMessage> BuildAck(const RelayId& relay_id, int64_t issued_at);
Roe<ThreadMessage> BuildEnd(const RelayId& relay_id);
/** The notice `message` is; nullopt when it is none of these; an error when it is a broken one. */
Roe<std::optional<Notice>> Parse(const ThreadMessage& message);
/** Takes the notices off the control lane: `on_notice(notice, sender_account)` (the envelope's verified sender). */
SystemControlFamily MakeFamily(std::function<Roe<void>(const Notice& notice, const std::string& sender)> on_notice);

} // namespace relay_invite
} // namespace pbr
