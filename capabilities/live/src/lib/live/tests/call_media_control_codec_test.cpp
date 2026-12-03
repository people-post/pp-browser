// The 1:1 call-media control channel's wire messages, and what happens to a path a call left.
#include "lib/live/CallMediaBundleLogic.h"
#include "lib/live/CallMediaControlCodec.h"

#include <gtest/gtest.h>

#include <string>
#include <tuple>

namespace pbr {
namespace {

TEST(CallMediaControlCodecTest, EachMessageRoundTrips) {
  auto hello = DecodeCallMediaControl(EncodeCallMediaHello("call:1", 3, /*offerer=*/true));
  ASSERT_TRUE(hello);
  EXPECT_EQ(hello->type, CallMediaControlType::Hello);
  EXPECT_EQ(hello->call_id, "call:1");
  EXPECT_EQ(hello->media_epoch, 3u);
  EXPECT_TRUE(hello->sender_offerer);
  EXPECT_FALSE(DecodeCallMediaControl(EncodeCallMediaHello("call:1", 3, false))->sender_offerer);

  auto nack = DecodeCallMediaControl(EncodeCallMediaHelloAck(false, "busy"));
  EXPECT_EQ(nack->type, CallMediaControlType::HelloAck);
  EXPECT_FALSE(nack->ok);
  EXPECT_EQ(nack->error, "busy");
  EXPECT_TRUE(DecodeCallMediaControl(EncodeCallMediaHelloAck(true))->ok);

  EXPECT_TRUE(DecodeCallMediaControl(EncodeCallMediaHeartbeat(true))->active);
  EXPECT_EQ(DecodeCallMediaControl(EncodeCallMediaHeartbeat(false))->type, CallMediaControlType::Heartbeat);

  auto migrate = DecodeCallMediaControl(EncodeCallMediaMigrate("call:1", 2, 7, /*standby_only=*/false));
  EXPECT_EQ(migrate->type, CallMediaControlType::Migrate);
  EXPECT_EQ(migrate->path_gen, 7u);
  EXPECT_EQ(migrate->media_epoch, 2u);
  EXPECT_EQ(DecodeCallMediaControl(EncodeCallMediaMigrate("call:1", 2, 7, true))->type, CallMediaControlType::PathAdd);
  auto ack = DecodeCallMediaControl(EncodeCallMediaMigrateAck(false, 7, "no link"));
  EXPECT_EQ(ack->type, CallMediaControlType::MigrateAck);
  EXPECT_EQ(ack->error, "no link");
  EXPECT_EQ(DecodeCallMediaControl(EncodeCallMediaPathRelease(false, 4))->type, CallMediaControlType::PathRelease);
  EXPECT_EQ(DecodeCallMediaControl(EncodeCallMediaPathRelease(true, 4))->type, CallMediaControlType::PathReleaseAck);
  EXPECT_EQ(DecodeCallMediaControl(EncodeCallMediaBye())->type, CallMediaControlType::Bye);
}

// Each message byte for byte (live-sessions S2, LS004): the leg's control channel is a wire both ends of a 1:1 call
// read, so a change here is a wire change (DESIGN § Wire), not a refactor. And each decodes back to what was sent.
TEST(CallMediaControlCodecTest, EachMessageIsPinned) {
  const std::string hello = EncodeCallMediaHello("call:pin", 3, /*offerer=*/true);
  EXPECT_EQ(hello, R"({"v":1,"type":"hello","call_id":"call:pin","media_epoch":3,"role":"offerer"})");
  EXPECT_EQ(EncodeCallMediaHello("call:pin", 4294967295u, /*offerer=*/false),
            R"({"v":1,"type":"hello","call_id":"call:pin","media_epoch":4294967295,"role":"answerer"})");
  const auto hello_in = DecodeCallMediaControl(hello);
  ASSERT_TRUE(hello_in);
  EXPECT_EQ(hello_in->type, CallMediaControlType::Hello);
  EXPECT_EQ(hello_in->call_id, "call:pin");
  EXPECT_EQ(hello_in->media_epoch, 3u);
  EXPECT_TRUE(hello_in->sender_offerer);
  EXPECT_EQ(DecodeCallMediaControl(EncodeCallMediaHello("call:pin", 4294967295u, false))->media_epoch, 4294967295u);

  EXPECT_EQ(EncodeCallMediaHelloAck(true), R"({"v":1,"type":"hello_ack","ok":true})");
  EXPECT_EQ(EncodeCallMediaHelloAck(true, "ignored when ok"), R"({"v":1,"type":"hello_ack","ok":true})");
  EXPECT_EQ(EncodeCallMediaHelloAck(false), R"({"v":1,"type":"hello_ack","ok":false})");
  const std::string nack = EncodeCallMediaHelloAck(false, "busy");
  EXPECT_EQ(nack, R"({"v":1,"type":"hello_ack","ok":false,"error":"busy"})");
  const auto nack_in = DecodeCallMediaControl(nack);
  ASSERT_TRUE(nack_in);
  EXPECT_EQ(nack_in->type, CallMediaControlType::HelloAck);
  EXPECT_FALSE(nack_in->ok);
  EXPECT_EQ(nack_in->error, "busy");

  EXPECT_EQ(EncodeCallMediaHeartbeat(true), R"({"v":1,"type":"hb","active":true})");
  EXPECT_EQ(EncodeCallMediaHeartbeat(false), R"({"v":1,"type":"hb"})");
  EXPECT_TRUE(DecodeCallMediaControl(EncodeCallMediaHeartbeat(true))->active);
  EXPECT_FALSE(DecodeCallMediaControl(EncodeCallMediaHeartbeat(false))->active);

  const std::string migrate = EncodeCallMediaMigrate("call:pin", 3, 7, /*standby_only=*/false);
  EXPECT_EQ(migrate, R"({"v":1,"type":"migrate","call_id":"call:pin","media_epoch":3,"path_gen":7})");
  EXPECT_EQ(EncodeCallMediaMigrate("call:pin", 4294967295u, 4294967295u, false),
            R"({"v":1,"type":"migrate","call_id":"call:pin","media_epoch":4294967295,"path_gen":4294967295})");
  const std::string path_add = EncodeCallMediaMigrate("call:pin", 3, 8, /*standby_only=*/true);
  EXPECT_EQ(path_add, R"({"v":1,"type":"path_add","call_id":"call:pin","media_epoch":3,"path_gen":8})");
  for (const auto& [json, type, gen] : {std::tuple{migrate, CallMediaControlType::Migrate, 7u},
                                        std::tuple{path_add, CallMediaControlType::PathAdd, 8u}}) {
    const auto in = DecodeCallMediaControl(json);
    ASSERT_TRUE(in);
    EXPECT_EQ(in->type, type);
    EXPECT_EQ(in->call_id, "call:pin");
    EXPECT_EQ(in->media_epoch, 3u);
    EXPECT_EQ(in->path_gen, gen);
  }

  EXPECT_EQ(EncodeCallMediaMigrateAck(true, 7), R"({"v":1,"type":"migrate_ack","ok":true,"path_gen":7})");
  const std::string refused = EncodeCallMediaMigrateAck(false, 7, "no link");
  EXPECT_EQ(refused, R"({"v":1,"type":"migrate_ack","ok":false,"path_gen":7,"error":"no link"})");
  const auto refused_in = DecodeCallMediaControl(refused);
  ASSERT_TRUE(refused_in);
  EXPECT_EQ(refused_in->type, CallMediaControlType::MigrateAck);
  EXPECT_FALSE(refused_in->ok);
  EXPECT_EQ(refused_in->path_gen, 7u);
  EXPECT_EQ(refused_in->error, "no link");
  EXPECT_TRUE(DecodeCallMediaControl(EncodeCallMediaMigrateAck(true, 7))->ok);

  EXPECT_EQ(EncodeCallMediaPathRelease(false, 4), R"({"v":1,"type":"path_release","path_gen":4})");
  EXPECT_EQ(EncodeCallMediaPathRelease(true, 4), R"({"v":1,"type":"path_release_ack","path_gen":4})");
  EXPECT_EQ(DecodeCallMediaControl(EncodeCallMediaPathRelease(false, 4))->path_gen, 4u);
  EXPECT_EQ(DecodeCallMediaControl(EncodeCallMediaPathRelease(true, 4))->path_gen, 4u);

  EXPECT_EQ(EncodeCallMediaBye(), R"({"v":1,"type":"bye"})");
}

TEST(CallMediaControlCodecTest, DefaultsAndJunk) {
  EXPECT_FALSE(DecodeCallMediaControl("not json"));
  EXPECT_EQ(DecodeCallMediaControl(R"({"type":"later"})")->type, CallMediaControlType::Unknown);
  EXPECT_EQ(DecodeCallMediaControl(R"({"type":"hello","call_id":"c"})")->media_epoch, 1u) << "hello: epoch 1";
  EXPECT_EQ(DecodeCallMediaControl(R"({"type":"migrate","call_id":"c"})")->media_epoch, 0u);
}

TEST(CallMediaRetiringTest, ThePathACallLeft) {
  CallMediaRetiringInput in;
  in.drove_switch = true;
  in.can_send = true;
  EXPECT_EQ(DecideCallMediaRetiring(in), CallMediaRetiringAction::Keep) << "just switched";
  in.since_switch_ms = kCallMediaRetireAfterSwitchMs;
  EXPECT_EQ(DecideCallMediaRetiring(in), CallMediaRetiringAction::Keep) << "no media on the new path yet";
  in.rx_since_switch = true;
  EXPECT_EQ(DecideCallMediaRetiring(in), CallMediaRetiringAction::SendRelease);
  in.rx_since_switch = false;
  in.since_switch_ms = kCallMediaRetireAtMostMs;
  EXPECT_EQ(DecideCallMediaRetiring(in), CallMediaRetiringAction::SendRelease) << "a silent peer";
  in.release_sent = true;
  EXPECT_EQ(DecideCallMediaRetiring(in), CallMediaRetiringAction::Keep) << "once";
  in.drove_switch = false;
  in.release_sent = false;
  EXPECT_EQ(DecideCallMediaRetiring(in), CallMediaRetiringAction::Keep) << "the driver releases";
  in.since_switch_ms = kCallMediaRetireAbandonMs;
  EXPECT_EQ(DecideCallMediaRetiring(in), CallMediaRetiringAction::Drop) << "never acknowledged";
  in.since_switch_ms = 0;
  in.link_lost = true;
  EXPECT_EQ(DecideCallMediaRetiring(in), CallMediaRetiringAction::Drop);
}

} // namespace
} // namespace pbr
