#include "lib/delivery/RelayInviteNotice.h"

#include "core/error/AppError.h"

#include "common/Utilities.h"
#include "common/ValueJson.h"

namespace pbr {
namespace relay_invite {

namespace {

Roe<ThreadMessage> BuildNotice(const char* control_type, const Object& detail, const char* text) {
  Object payload;
  payload.set("control_type", control_type);
  payload.set("detail", DumpJson(detail)); // a system payload keeps only its type and one detail string
  ThreadMessage notice;
  notice.id = util::GenerateUuid();
  notice.content_type = ChatContentType::System;
  notice.text = text;
  notice.payload_json = DumpJson(payload);
  notice.timestamp = util::NowUnixMs();
  return notice;
}

Roe<RelayId> RelayIdIn(const Object& detail) {
  const auto relay_id = RelayId::Parse(detail.getString("relay_id").value_or(""));
  if (!relay_id || relay_id->empty()) {
    return Error("relay invite notice: no relay id");
  }
  return *relay_id;
}

} // namespace

Roe<ThreadMessage> BuildInvite(const RelayInvite& invite, const NodeRelayLink& link) {
  if (link.relay_id != invite.relay_id) {
    return Error("relay invite: the link is another relay's");
  }
  auto text = EncodeRelayLink(link);
  if (!text) {
    return text.error();
  }
  Object detail;
  detail.set("invite", RelayInviteToJson(invite));
  detail.set("link", *text);
  return BuildNotice(kInviteControlType, detail, "Relay invite");
}

Roe<ThreadMessage> BuildAck(const RelayId& relay_id, const int64_t issued_at) {
  if (relay_id.empty() || issued_at <= 0) {
    return Error("relay invite ack: no invite");
  }
  Object detail;
  detail.set("relay_id", relay_id.ToString());
  detail.set("issued_at", issued_at);
  return BuildNotice(kAckControlType, detail, "Relay invite kept");
}

Roe<ThreadMessage> BuildEnd(const RelayId& relay_id) {
  if (relay_id.empty()) {
    return Error("relay invite end: no relay");
  }
  Object detail;
  detail.set("relay_id", relay_id.ToString());
  return BuildNotice(kEndControlType, detail, "Relay invite ended");
}

Roe<std::optional<Notice>> Parse(const ThreadMessage& message) {
  if (message.content_type != ChatContentType::System) {
    return std::optional<Notice>{};
  }
  auto payload = TryParseObject(message.payload_json);
  if (!payload) {
    return std::optional<Notice>{};
  }
  const std::string type = payload->getString("control_type").value_or("");
  if (type != kInviteControlType && type != kAckControlType && type != kEndControlType) {
    return std::optional<Notice>{};
  }
  auto detail = TryParseObject(payload->getString("detail").value_or(""));
  if (!detail) {
    return Error("relay invite notice: malformed");
  }
  Notice notice;
  if (type == kInviteControlType) {
    notice.kind = NoticeKind::Invite;
    const Object* invite_json = detail->getObject("invite");
    if (invite_json == nullptr) {
      return Error("relay invite: no invite");
    }
    auto invite = RelayInviteFromJson(*invite_json);
    if (!invite) {
      if (!AppError::IsNewerFormat(invite.error())) {
        return invite.error();
      }
      notice.newer_format = true; // a newer app's invite: a notice still, read as none
      return std::optional<Notice>(std::move(notice));
    }
    auto link = FindRelayLink(detail->getString("link").value_or(""));
    if (!link || link->relay_id != invite->relay_id) {
      return Error("relay invite: no link to its relay");
    }
    notice.relay_id = invite->relay_id;
    notice.issued_at = invite->issued_at;
    notice.invite = std::move(*invite);
    notice.link = std::move(*link);
  } else {
    auto relay_id = RelayIdIn(*detail);
    if (!relay_id) {
      return relay_id.error();
    }
    notice.relay_id = *relay_id;
    if (type == kAckControlType) {
      notice.kind = NoticeKind::Ack;
      notice.issued_at = detail->getIf<int64_t>("issued_at").value_or(0);
      if (notice.issued_at <= 0) {
        return Error("relay invite ack: malformed");
      }
    } else {
      notice.kind = NoticeKind::End;
    }
  }
  return std::optional<Notice>(std::move(notice));
}

SystemControlFamily MakeFamily(std::function<Roe<void>(const Notice& notice, const std::string& sender)> on_notice) {
  const auto is_notice = [](const ThreadMessage& message) {
    auto parsed = Parse(message);
    return parsed && parsed->has_value();
  };
  SystemControlFamily family;
  family.name = kFamily;
  family.owns = is_notice;
  family.on_lane = is_notice;
  family.lane_max_age_ms = kNoticeMaxAgeMs;
  family.apply = [on_notice = std::move(on_notice)](ThreadMessage& message,
                                                    const SystemControlContext& context) -> Roe<void> {
    auto parsed = Parse(message);
    if (!parsed) {
      return parsed.error();
    }
    if (!*parsed || !on_notice || context.sender_identity.empty()) {
      return {};
    }
    return on_notice(**parsed, context.sender_identity);
  };
  return family;
}

} // namespace relay_invite
} // namespace pbr
