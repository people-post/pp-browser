// The 1:1 call-media control channel's wire messages, and what happens to a path a call left.
#include "lib/live/LiveBundleLogic.h"
#include "lib/live/LiveControlCodec.h"

#include <gtest/gtest.h>

#include <string>
#include <tuple>

namespace pbr {
namespace {

TEST(LiveControlCodecTest, EachMessageRoundTrips) {
  auto hello = DecodeLiveControl(EncodeLiveHello("call:1", 3, /*offerer=*/true));
  ASSERT_TRUE(hello);
  EXPECT_EQ(hello->type, LiveControlType::Hello);
  EXPECT_EQ(hello->session_id, "call:1");
  EXPECT_EQ(hello->media_epoch, 3u);
  EXPECT_TRUE(hello->sender_offerer);
  EXPECT_FALSE(DecodeLiveControl(EncodeLiveHello("call:1", 3, false))->sender_offerer);

  auto nack = DecodeLiveControl(EncodeLiveHelloAck(false, "busy"));
  EXPECT_EQ(nack->type, LiveControlType::HelloAck);
  EXPECT_FALSE(nack->ok);
  EXPECT_EQ(nack->error, "busy");
  EXPECT_TRUE(DecodeLiveControl(EncodeLiveHelloAck(true))->ok);

  EXPECT_TRUE(DecodeLiveControl(EncodeLiveHeartbeat(true))->active);
  EXPECT_EQ(DecodeLiveControl(EncodeLiveHeartbeat(false))->type, LiveControlType::Heartbeat);

  auto migrate = DecodeLiveControl(EncodeLiveMigrate("call:1", 2, 7, /*standby_only=*/false));
  EXPECT_EQ(migrate->type, LiveControlType::Migrate);
  EXPECT_EQ(migrate->path_gen, 7u);
  EXPECT_EQ(migrate->media_epoch, 2u);
  EXPECT_EQ(DecodeLiveControl(EncodeLiveMigrate("call:1", 2, 7, true))->type, LiveControlType::PathAdd);
  auto ack = DecodeLiveControl(EncodeLiveMigrateAck(false, 7, "no link"));
  EXPECT_EQ(ack->type, LiveControlType::MigrateAck);
  EXPECT_EQ(ack->error, "no link");
  EXPECT_EQ(DecodeLiveControl(EncodeLivePathRelease(false, 4))->type, LiveControlType::PathRelease);
  EXPECT_EQ(DecodeLiveControl(EncodeLivePathRelease(true, 4))->type, LiveControlType::PathReleaseAck);
  EXPECT_EQ(DecodeLiveControl(EncodeLiveBye())->type, LiveControlType::Bye);
}

// Each message byte for byte (live-sessions S2, LS004): the leg's control channel is a wire both ends of a 1:1 call
// read, so a change here is a wire change (DESIGN § Wire), not a refactor. And each decodes back to what was sent.
TEST(LiveControlCodecTest, EachMessageIsPinned) {
  const std::string hello = EncodeLiveHello("call:pin", 3, /*offerer=*/true);
  EXPECT_EQ(hello, R"({"v":1,"type":"hello","call_id":"call:pin","media_epoch":3,"role":"offerer"})");
  EXPECT_EQ(EncodeLiveHello("call:pin", 4294967295u, /*offerer=*/false),
            R"({"v":1,"type":"hello","call_id":"call:pin","media_epoch":4294967295,"role":"answerer"})");
  const auto hello_in = DecodeLiveControl(hello);
  ASSERT_TRUE(hello_in);
  EXPECT_EQ(hello_in->type, LiveControlType::Hello);
  EXPECT_EQ(hello_in->session_id, "call:pin");
  EXPECT_EQ(hello_in->media_epoch, 3u);
  EXPECT_TRUE(hello_in->sender_offerer);
  EXPECT_EQ(DecodeLiveControl(EncodeLiveHello("call:pin", 4294967295u, false))->media_epoch, 4294967295u);

  EXPECT_EQ(EncodeLiveHelloAck(true), R"({"v":1,"type":"hello_ack","ok":true})");
  EXPECT_EQ(EncodeLiveHelloAck(true, "ignored when ok"), R"({"v":1,"type":"hello_ack","ok":true})");
  EXPECT_EQ(EncodeLiveHelloAck(false), R"({"v":1,"type":"hello_ack","ok":false})");
  const std::string nack = EncodeLiveHelloAck(false, "busy");
  EXPECT_EQ(nack, R"({"v":1,"type":"hello_ack","ok":false,"error":"busy"})");
  const auto nack_in = DecodeLiveControl(nack);
  ASSERT_TRUE(nack_in);
  EXPECT_EQ(nack_in->type, LiveControlType::HelloAck);
  EXPECT_FALSE(nack_in->ok);
  EXPECT_EQ(nack_in->error, "busy");

  EXPECT_EQ(EncodeLiveHeartbeat(true), R"({"v":1,"type":"hb","active":true})");
  EXPECT_EQ(EncodeLiveHeartbeat(false), R"({"v":1,"type":"hb"})");
  EXPECT_TRUE(DecodeLiveControl(EncodeLiveHeartbeat(true))->active);
  EXPECT_FALSE(DecodeLiveControl(EncodeLiveHeartbeat(false))->active);

  const std::string migrate = EncodeLiveMigrate("call:pin", 3, 7, /*standby_only=*/false);
  EXPECT_EQ(migrate, R"({"v":1,"type":"migrate","call_id":"call:pin","media_epoch":3,"path_gen":7})");
  EXPECT_EQ(EncodeLiveMigrate("call:pin", 4294967295u, 4294967295u, false),
            R"({"v":1,"type":"migrate","call_id":"call:pin","media_epoch":4294967295,"path_gen":4294967295})");
  const std::string path_add = EncodeLiveMigrate("call:pin", 3, 8, /*standby_only=*/true);
  EXPECT_EQ(path_add, R"({"v":1,"type":"path_add","call_id":"call:pin","media_epoch":3,"path_gen":8})");
  for (const auto& [json, type, gen] :
       {std::tuple{migrate, LiveControlType::Migrate, 7u}, std::tuple{path_add, LiveControlType::PathAdd, 8u}}) {
    const auto in = DecodeLiveControl(json);
    ASSERT_TRUE(in);
    EXPECT_EQ(in->type, type);
    EXPECT_EQ(in->session_id, "call:pin");
    EXPECT_EQ(in->media_epoch, 3u);
    EXPECT_EQ(in->path_gen, gen);
  }

  EXPECT_EQ(EncodeLiveMigrateAck(true, 7), R"({"v":1,"type":"migrate_ack","ok":true,"path_gen":7})");
  const std::string refused = EncodeLiveMigrateAck(false, 7, "no link");
  EXPECT_EQ(refused, R"({"v":1,"type":"migrate_ack","ok":false,"path_gen":7,"error":"no link"})");
  const auto refused_in = DecodeLiveControl(refused);
  ASSERT_TRUE(refused_in);
  EXPECT_EQ(refused_in->type, LiveControlType::MigrateAck);
  EXPECT_FALSE(refused_in->ok);
  EXPECT_EQ(refused_in->path_gen, 7u);
  EXPECT_EQ(refused_in->error, "no link");
  EXPECT_TRUE(DecodeLiveControl(EncodeLiveMigrateAck(true, 7))->ok);

  EXPECT_EQ(EncodeLivePathRelease(false, 4), R"({"v":1,"type":"path_release","path_gen":4})");
  EXPECT_EQ(EncodeLivePathRelease(true, 4), R"({"v":1,"type":"path_release_ack","path_gen":4})");
  EXPECT_EQ(DecodeLiveControl(EncodeLivePathRelease(false, 4))->path_gen, 4u);
  EXPECT_EQ(DecodeLiveControl(EncodeLivePathRelease(true, 4))->path_gen, 4u);

  EXPECT_EQ(EncodeLiveBye(), R"({"v":1,"type":"bye"})");
}

TEST(LiveControlCodecTest, DefaultsAndJunk) {
  EXPECT_FALSE(DecodeLiveControl("not json"));
  EXPECT_EQ(DecodeLiveControl(R"({"type":"later"})")->type, LiveControlType::Unknown);
  EXPECT_EQ(DecodeLiveControl(R"({"type":"hello","call_id":"c"})")->media_epoch, 1u) << "hello: epoch 1";
  EXPECT_EQ(DecodeLiveControl(R"({"type":"migrate","call_id":"c"})")->media_epoch, 0u);
}

TEST(LiveRetiringTest, ThePathASessionLeft) {
  LiveRetiringInput in;
  in.drove_switch = true;
  in.can_send = true;
  EXPECT_EQ(DecideLiveRetiring(in), LiveRetiringAction::Keep) << "just switched";
  in.since_switch_ms = kLiveRetireAfterSwitchMs;
  EXPECT_EQ(DecideLiveRetiring(in), LiveRetiringAction::Keep) << "no media on the new path yet";
  in.rx_since_switch = true;
  EXPECT_EQ(DecideLiveRetiring(in), LiveRetiringAction::SendRelease);
  in.rx_since_switch = false;
  in.since_switch_ms = kLiveRetireAtMostMs;
  EXPECT_EQ(DecideLiveRetiring(in), LiveRetiringAction::SendRelease) << "a silent peer";
  in.release_sent = true;
  EXPECT_EQ(DecideLiveRetiring(in), LiveRetiringAction::Keep) << "once";
  in.drove_switch = false;
  in.release_sent = false;
  EXPECT_EQ(DecideLiveRetiring(in), LiveRetiringAction::Keep) << "the driver releases";
  in.since_switch_ms = kLiveRetireAbandonMs;
  EXPECT_EQ(DecideLiveRetiring(in), LiveRetiringAction::Drop) << "never acknowledged";
  in.since_switch_ms = 0;
  in.link_lost = true;
  EXPECT_EQ(DecideLiveRetiring(in), LiveRetiringAction::Drop);
}

} // namespace
} // namespace pbr
