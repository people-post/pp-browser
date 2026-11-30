#include "common/thread/ThreadJson.h"

#include "common/chat/ThreadChannel.h"
#include "common/ValueJson.h"

#include <cstdint>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {

namespace {

Value StringArrayToJson(const std::vector<std::string>& values) {
  std::vector<Value> out;
  out.reserve(values.size());
  for (const std::string& value : values) {
    out.push_back(Value(value));
  }
  return ArrayValue(std::move(out));
}

} // namespace

std::string ThreadKindToString(const ThreadKind kind) {
  switch (kind) {
    case ThreadKind::Ai:
      return "ai";
    case ThreadKind::Direct:
      return "direct";
    case ThreadKind::Group:
      return "group";
  }
  return "ai";
}

ThreadKind ThreadKindFromString(const std::string& value) {
  if (value == "direct") {
    return ThreadKind::Direct;
  }
  if (value == "group") {
    return ThreadKind::Group;
  }
  return ThreadKind::Ai;
}

Object ThreadToJson(const Thread& thread) {
  Object json;
  json.set("id", thread.id);
  json.set("kind", ThreadKindToString(thread.kind));
  json.set("title", thread.title);
  json.set("participant_contact_ids", StringArrayToJson(thread.participant_contact_ids));
  json.set("updated_at", thread.updated_at);
  json.set("unread_count", static_cast<int64_t>(thread.unread_count));
  json.set("preview", thread.preview);
  json.set("encrypted", thread.encrypted);
  if (!thread.local_title.empty()) {
    json.set("local_title", thread.local_title);
  }
  if (thread.channel != ThreadChannel::None) {
    json.set("channel", ThreadChannelToString(thread.channel));
  }
  if (!thread.peer_identity_kind.empty()) {
    json.set("peer_identity_kind", thread.peer_identity_kind);
  }
  if (!thread.peer_identity_value.empty()) {
    json.set("peer_identity_value", thread.peer_identity_value);
  }
  return json;
}

Thread ThreadFromJson(const Object& json) {
  Thread thread;
  if (auto id = json.getString("id")) {
    thread.id = *id;
  }
  if (auto kind = json.getString("kind")) {
    thread.kind = ThreadKindFromString(*kind);
  }
  if (auto channel = json.getString("channel")) {
    thread.channel = ThreadChannelFromString(*channel);
  }
  if (auto title = json.getString("title")) {
    thread.title = *title;
  }
  if (auto local_title = json.getString("local_title")) {
    thread.local_title = *local_title;
  }
  if (const Array* ids = json.getArray("participant_contact_ids")) {
    for (const Value& id : ids->elements) {
      if (auto s = asString(id)) {
        thread.participant_contact_ids.push_back(*s);
      }
    }
  }
  if (auto kind = json.getString("peer_identity_kind")) {
    thread.peer_identity_kind = *kind;
  }
  if (auto value = json.getString("peer_identity_value")) {
    thread.peer_identity_value = *value;
  }
  if (auto updated_at = json.getIf<int64_t>("updated_at")) {
    thread.updated_at = *updated_at;
  }
  if (auto unread = json.getIf<int64_t>("unread_count")) {
    thread.unread_count = static_cast<int>(*unread);
  } else if (auto unread_u = json.getNonNegInt("unread_count")) {
    thread.unread_count = static_cast<int>(*unread_u);
  }
  if (auto preview = json.getString("preview")) {
    thread.preview = *preview;
  }
  if (auto encrypted = json.getIf<bool>("encrypted")) {
    thread.encrypted = *encrypted;
  } else if (ThreadChannelIsE2e(thread.channel)) {
    thread.encrypted = true;
  }
  return thread;
}

} // namespace pbr
