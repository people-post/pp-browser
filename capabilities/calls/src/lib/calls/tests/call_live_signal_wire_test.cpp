// live-sessions S5: calls' wire for live's signals (DESIGN § Wire) is today's `call_*` wire, byte for byte — the same
// JSON call_path_signal_pins_test pins for each message, the type, and the envelope's display text each sender passed.
#include "lib/calls/CallLiveSignalWire.h"

#include "lib/calls/CallControlCodec.h"
#include "lib/calls/CallHopAttachLogic.h"
#include "core/types/Localized.h"

#include <gtest/gtest.h>

#include <map>
#include <string>
#include <string_view>

namespace pbr {
namespace {

CallLiveSignalWire Encode(const LiveSignal& signal, const std::string& recipient = {}) {
  return EncodeCallLiveSignal("call:pin", "account:me", recipient, signal).value();
}

TEST(CallLiveSignalWireTest, ASeatNoticeIsTheFannedOutSfuAttach) {
  const CallLiveSignalWire wire =
      Encode(LiveSeatNotice{"12D3KooWHop", "/ip4/203.0.113.7/udp/4001/quic-v1/p2p/12D3KooWHop", 2267157479u});
  EXPECT_EQ(wire.type, CallControlType::CallSfuAttach);
  EXPECT_EQ(wire.display, "Call SFU attach");
  EXPECT_EQ(wire.detail_json, R"({"call_id":"call:pin","hop_peer_id":"12D3KooWHop",)"
                              R"("hop_multiaddr":"/ip4/203.0.113.7/udp/4001/quic-v1/p2p/12D3KooWHop","quote_id":"",)"
                              R"("publisher_stream_id":2267157479})");
  // What the hop path fanned out before: an attach with its quote id cleared (BuildSfuAttachFanout).
  CallSfuAttachDetail attach;
  attach.call_id = "call:pin";
  attach.hop_peer_id = "12D3KooWHop";
  attach.hop_multiaddr = "/ip4/203.0.113.7/udp/4001/quic-v1/p2p/12D3KooWHop";
  attach.quote_id = "q-42";
  attach.publisher_stream_id = 2267157479u;
  EXPECT_EQ(wire.detail_json, CallControlCodec::EncodeSfuAttach(BuildSfuAttachFanout(attach)).value());
  // A circuit-reached relay has no address: the field stays, empty.
  EXPECT_EQ(Encode(LiveSeatNotice{"12D3KooWHop", "", 7}).detail_json,
            R"({"call_id":"call:pin","hop_peer_id":"12D3KooWHop","hop_multiaddr":"","quote_id":"",)"
            R"("publisher_stream_id":7})");
}

TEST(CallLiveSignalWireTest, ASeatsTroubleIsTheSfuAttachFailedFromThisDevice) {
  const CallLiveSignalWire wire =
      EncodeCallLiveSignal("call:pin", "account:bob", "account:owner",
                           LiveSeatTrouble{"12D3KooWHopA", "attach timed out", {"12D3KooWHopB", "12D3KooWHopC"}})
          .value();
  EXPECT_EQ(wire.type, CallControlType::CallSfuAttachFailed);
  EXPECT_EQ(wire.display, "Call hop attach failed");
  EXPECT_EQ(wire.detail_json,
            R"({"call_id":"call:pin","identity":"account:bob","failed_hop_peer_id":"12D3KooWHopA",)"
            R"("error":"attach timed out","preferred_hop_peer_ids":["12D3KooWHopB","12D3KooWHopC"]})");
  EXPECT_EQ(EncodeCallLiveSignal("call:pin", "account:bob", {}, LiveSeatTrouble{"12D3KooWHopA", "attach timed out", {}})
                .value()
                .detail_json,
            R"({"call_id":"call:pin","identity":"account:bob","failed_hop_peer_id":"12D3KooWHopA",)"
            R"("error":"attach timed out","preferred_hop_peer_ids":[]})");
}

TEST(CallLiveSignalWireTest, ARefusedSeatIsTheHopRefuseInCallsOwnWords) {
  const std::map<std::string, std::string> zh = {
      {"call.error.hop_unreachable_guest",
       "\xE6\x97\xA0\xE6\xB3\x95\xE8\xBF\x9E\xE6\x8E\xA5 \"hop\""}}; // 无法连接 "hop"
  SetTranslator([&zh](std::string_view key, const TextArgs&) {
    const auto it = zh.find(std::string(key));
    return it == zh.end() ? std::string(key) : it->second;
  });
  const CallLiveSignalWire wire =
      Encode(LiveSeatRefused{"account:guest", LiveSeatRefusal::NoSharedRelay}, "account:guest");
  SetTranslator(nullptr);
  EXPECT_EQ(wire.type, CallControlType::CallHopRefuse);
  const std::string expected =
      "{\"call_id\":\"call:pin\",\"identity\":\"account:guest\",\"reason\":\"no_shared_hop\","
      "\"message\":\""
      "\xE6\x97\xA0\xE6\xB3\x95\xE8\xBF\x9E\xE6\x8E\xA5"
      " \\\"hop\\\"\"}";
  EXPECT_EQ(wire.detail_json, expected);
  EXPECT_EQ(wire.display, zh.at("call.error.hop_unreachable_guest")) << "the envelope carries the same sentence";
}

TEST(CallLiveSignalWireTest, APunchIsTheOfferOrTheAnswer) {
  LivePunch offer;
  offer.offer = true;
  offer.epoch_id = "ep-7";
  offer.window_ms = 2000;
  offer.peer_id = "12D3KooWCaller";
  offer.addrs = {"/ip4/198.51.100.4/udp/41000/quic-v1/p2p/12D3KooWCaller",
                 "/ip4/192.168.1.10/udp/41000/quic-v1/p2p/12D3KooWCaller"};
  const CallLiveSignalWire out = Encode(offer, "account:answerer");
  EXPECT_EQ(out.type, CallControlType::CallPunchOffer);
  EXPECT_EQ(out.display, "");
  EXPECT_EQ(out.detail_json, R"({"call_id":"call:pin","epoch_id":"ep-7","window_ms":2000,"peer_id":"12D3KooWCaller",)"
                             R"("addrs":["/ip4/198.51.100.4/udp/41000/quic-v1/p2p/12D3KooWCaller",)"
                             R"("/ip4/192.168.1.10/udp/41000/quic-v1/p2p/12D3KooWCaller"]})");
  LivePunch answer;
  answer.offer = false;
  answer.epoch_id = "ep-7";
  answer.window_ms = 1500;
  answer.peer_id = "12D3KooWAnswerer";
  answer.addrs = {"/ip4/203.0.113.9/udp/52000/quic-v1/p2p/12D3KooWAnswerer"};
  const CallLiveSignalWire back = Encode(answer, "account:caller");
  EXPECT_EQ(back.type, CallControlType::CallPunchAnswer);
  EXPECT_EQ(back.detail_json,
            R"({"call_id":"call:pin","epoch_id":"ep-7","window_ms":1500,"peer_id":"12D3KooWAnswerer",)"
            R"("addrs":["/ip4/203.0.113.9/udp/52000/quic-v1/p2p/12D3KooWAnswerer"]})");
}

TEST(CallLiveSignalWireTest, GivingUpIsTheConnectGiveUpFromThisDevice) {
  const CallLiveSignalWire wire =
      EncodeCallLiveSignal("call:pin", "account:caller", "account:answerer", LiveGaveUpReaching{}).value();
  EXPECT_EQ(wire.type, CallControlType::CallConnectGiveUp);
  EXPECT_EQ(wire.display, "");
  EXPECT_EQ(wire.detail_json, R"({"call_id":"call:pin","identity":"account:caller"})");
  // No account read: the identity goes empty, as the device sent it.
  EXPECT_EQ(EncodeCallLiveSignal("call:pin", "", "account:answerer", LiveGaveUpReaching{}).value().detail_json,
            R"({"call_id":"call:pin","identity":""})");
}

TEST(CallLiveSignalWireTest, AKeyframeWantedIsTheVideoRefreshNamingItsPublisher) {
  const CallLiveSignalWire wire = Encode(LiveKeyframeWanted{2267157479u}, "account:publisher");
  EXPECT_EQ(wire.type, CallControlType::CallVideoRefresh);
  EXPECT_EQ(wire.display, "");
  EXPECT_EQ(wire.detail_json, R"({"call_id":"call:pin","identity":"account:publisher"})");
}

TEST(CallLiveSignalWireTest, CapsAreTheCapsUpdateFromThisDevice) {
  const CallLiveSignalWire wire =
      EncodeCallLiveSignal("call:pin", "account:alice", "account:bob", LiveCaps{true, MobilityClass::Mobile}).value();
  EXPECT_EQ(wire.type, CallControlType::CallCapsUpdate);
  EXPECT_EQ(wire.detail_json, R"({"call_id":"call:pin","identity":"account:alice",)"
                              R"("caps":{"v":1,"media_relay":true,"mobility":"mobile"}})");
  EXPECT_EQ(
      EncodeCallLiveSignal("call:pin", "account:bob", {}, LiveCaps{false, MobilityClass::Stationary})
          .value()
          .detail_json,
      R"({"call_id":"call:pin","identity":"account:bob","caps":{"v":1,"media_relay":false,"mobility":"stationary"}})");
}

} // namespace
} // namespace pbr
