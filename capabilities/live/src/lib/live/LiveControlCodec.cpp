#include "lib/live/LiveControlCodec.h"

#include "common/ValueJson.h"

#include "common/PbrCompat.h"

namespace pbr {
namespace {

LiveControlType TypeFromWire(const std::string& type) {
  if (type == "hello") {
    return LiveControlType::Hello;
  }
  if (type == "hello_ack") {
    return LiveControlType::HelloAck;
  }
  if (type == "hb") {
    return LiveControlType::Heartbeat;
  }
  if (type == "migrate") {
    return LiveControlType::Migrate;
  }
  if (type == "path_add") {
    return LiveControlType::PathAdd;
  }
  if (type == "migrate_ack") {
    return LiveControlType::MigrateAck;
  }
  if (type == "path_release") {
    return LiveControlType::PathRelease;
  }
  if (type == "path_release_ack") {
    return LiveControlType::PathReleaseAck;
  }
  if (type == "bye") {
    return LiveControlType::Bye;
  }
  return LiveControlType::Unknown;
}

} // namespace

std::optional<LiveControl> DecodeLiveControl(const std::string& json) {
  auto root = TryParseObject(json);
  if (!root) {
    return std::nullopt;
  }
  LiveControl control;
  control.type = TypeFromWire(root->getString("type").value_or(""));
  control.session_id = root->getString("call_id").value_or("");
  const uint32_t epoch_default = control.type == LiveControlType::Hello ? 1 : 0;
  control.media_epoch = static_cast<uint32_t>(root->getNonNegInt("media_epoch").value_or(epoch_default));
  control.path_gen = static_cast<uint32_t>(root->getNonNegInt("path_gen").value_or(0));
  control.sender_offerer = root->getString("role").value_or("") == "offerer";
  control.ok = root->getIf<bool>("ok").value_or(false);
  control.error = root->getString("error").value_or("");
  control.active = root->getIf<bool>("active").value_or(false);
  return control;
}

std::string EncodeLiveHello(const std::string& session_id, const uint32_t media_epoch, const bool offerer) {
  Object hello;
  hello.set("v", int64_t{1});
  hello.set("type", "hello");
  hello.set("call_id", session_id);
  hello.setJsonUInt("media_epoch", media_epoch);
  hello.set("role", offerer ? "offerer" : "answerer");
  return DumpJson(hello);
}

std::string EncodeLiveHelloAck(const bool ok, const char* error) {
  Object ack;
  ack.set("v", int64_t{1});
  ack.set("type", "hello_ack");
  ack.set("ok", ok);
  if (!ok && error) {
    ack.set("error", error);
  }
  return DumpJson(ack);
}

const std::string& EncodeLiveHeartbeat(const bool active) {
  static const std::string on_active = R"({"v":1,"type":"hb","active":true})";
  static const std::string on_standby = R"({"v":1,"type":"hb"})";
  return active ? on_active : on_standby;
}

std::string EncodeLiveMigrate(const std::string& session_id, const uint32_t media_epoch, const uint32_t path_gen,
                              const bool standby_only) {
  Object o;
  o.set("v", static_cast<int64_t>(1));
  o.set("type", standby_only ? "path_add" : "migrate");
  o.set("call_id", session_id);
  o.set("media_epoch", static_cast<int64_t>(media_epoch));
  o.set("path_gen", static_cast<int64_t>(path_gen));
  return DumpJson(o);
}

std::string EncodeLiveMigrateAck(const bool ok, const uint32_t path_gen, const std::string& error) {
  Object o;
  o.set("v", static_cast<int64_t>(1));
  o.set("type", "migrate_ack");
  o.set("ok", ok);
  o.set("path_gen", static_cast<int64_t>(path_gen));
  if (!error.empty()) {
    o.set("error", error);
  }
  return DumpJson(o);
}

std::string EncodeLivePathRelease(const bool ack, const uint32_t path_gen) {
  Object o;
  o.set("v", static_cast<int64_t>(1));
  o.set("type", ack ? "path_release_ack" : "path_release");
  o.set("path_gen", static_cast<int64_t>(path_gen));
  return DumpJson(o);
}

const std::string& EncodeLiveBye() {
  static const std::string bye = R"({"v":1,"type":"bye"})";
  return bye;
}

} // namespace pbr
