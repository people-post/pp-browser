// The path signals' wire, pinned byte for byte (live-sessions S2, LS004): the `detail` JSON calls' codec puts out for
// each `call_*` signal the hop and direct paths send, for fixed inputs, and that it decodes back to those inputs.
// Live speaks neutral signals and calls maps them onto this wire unchanged (live-sessions DESIGN § Wire; LS003): a
// change here is a wire change, which needs the release-compatibility rule (RC001), not a refactor.
#include "lib/calls/CallControlCodec.h"
#include "lib/calls/CallMediaFrameContext.h"
#include "lib/calls/CallTypes.h"

#include <gtest/gtest.h>

#include <string>
#include <utility>
#include <vector>

namespace pbr {
namespace {

// --- The hop's seal context (calls' wire; live seals a relay seat's frames under what calls passes in) ---------------

TEST(CallPathSignalPinsTest, TheHopSealContextIsPinned) {
  EXPECT_EQ(CallMediaSfuContext("call:1"), "call-media-sfu|call:1");
  EXPECT_EQ(CallMediaSfuContext(""), "call-media-sfu|");
}

// The pair's (a 1:1 call's bundle): calls' since live-sessions S5c, passed in the connect params and the doorway's
// answer; the same bytes live's pair bundle spelled before.
TEST(CallPathSignalPinsTest, ThePairSealContextIsPinned) {
  EXPECT_EQ(CallMediaPairContext("call:1"), "call-media|call:1");
  EXPECT_EQ(CallMediaPairContext(""), "call-media|");
}

// --- The type names on the wire -------------------------------------------------------------------------------------

TEST(CallPathSignalPinsTest, TheTypeNamesArePinned) {
  const std::vector<std::pair<CallControlType, std::string>> pins = {
      {CallControlType::CallSfuAttach, "call_sfu_attach"},
      {CallControlType::CallSfuAttachFailed, "call_sfu_attach_failed"},
      {CallControlType::CallHopRefuse, "call_hop_refuse"},
      {CallControlType::CallMediaKey, "call_media_key"},
      {CallControlType::CallCapsUpdate, "call_caps_update"},
      {CallControlType::CallPunchOffer, "call_punch_offer"},
      {CallControlType::CallPunchAnswer, "call_punch_answer"},
      {CallControlType::CallConnectGiveUp, "call_connect_give_up"},
      {CallControlType::CallVideoRefresh, "call_video_refresh"},
  };
  for (const auto& [type, wire] : pins) {
    EXPECT_EQ(CallControlTypeToWire(type), wire);
    EXPECT_EQ(CallControlTypeFromWire(wire), type) << wire;
    EXPECT_TRUE(CallControlCodec::TravelsOnLane(type)) << wire << ": signalling rides the control lane";
  }
}

// --- LiveSeatNotice: call_sfu_attach (V021) -------------------------------------------------------------------------

TEST(CallPathSignalPinsTest, SfuAttachIsPinned) {
  CallSfuAttachDetail in;
  in.call_id = "call:pin";
  in.hop_peer_id = "12D3KooWHop";
  in.hop_multiaddr = "/ip4/203.0.113.7/udp/4001/quic-v1/p2p/12D3KooWHop";
  in.quote_id = "q-42";
  in.publisher_stream_id = 2267157479u; // PublisherStreamIdForIdentity("alice"): above 2^31, an unsigned on the wire
  const std::string json = CallControlCodec::EncodeSfuAttach(in).value();
  EXPECT_EQ(json, R"({"call_id":"call:pin","hop_peer_id":"12D3KooWHop",)"
                  R"("hop_multiaddr":"/ip4/203.0.113.7/udp/4001/quic-v1/p2p/12D3KooWHop","quote_id":"q-42",)"
                  R"("publisher_stream_id":2267157479})");

  const CallSfuAttachDetail out = CallControlCodec::DecodeSfuAttach(json).value();
  EXPECT_EQ(out.call_id, in.call_id);
  EXPECT_EQ(out.hop_peer_id, in.hop_peer_id);
  EXPECT_EQ(out.hop_multiaddr, in.hop_multiaddr);
  EXPECT_EQ(out.quote_id, in.quote_id);
  EXPECT_EQ(out.publisher_stream_id, in.publisher_stream_id);
}

// --- LiveSeatTrouble: call_sfu_attach_failed (V029) -----------------------------------------------------------------

TEST(CallPathSignalPinsTest, SfuAttachFailedIsPinned) {
  CallSfuAttachFailedDetail in;
  in.call_id = "call:pin";
  in.identity = "account:bob";
  in.failed_hop_peer_id = "12D3KooWHopA";
  in.error = "attach timed out";
  in.preferred_hop_peer_ids = {"12D3KooWHopB", "12D3KooWHopC"};
  const std::string json = CallControlCodec::EncodeSfuAttachFailed(in).value();
  EXPECT_EQ(json, R"({"call_id":"call:pin","identity":"account:bob","failed_hop_peer_id":"12D3KooWHopA",)"
                  R"("error":"attach timed out","preferred_hop_peer_ids":["12D3KooWHopB","12D3KooWHopC"]})");

  const CallSfuAttachFailedDetail out = CallControlCodec::DecodeSfuAttachFailed(json).value();
  EXPECT_EQ(out.call_id, in.call_id);
  EXPECT_EQ(out.identity, in.identity);
  EXPECT_EQ(out.failed_hop_peer_id, in.failed_hop_peer_id);
  EXPECT_EQ(out.error, in.error);
  EXPECT_EQ(out.preferred_hop_peer_ids, in.preferred_hop_peer_ids);

  // No hop the guest can dial: the list is still there, empty.
  in.preferred_hop_peer_ids.clear();
  const std::string none = CallControlCodec::EncodeSfuAttachFailed(in).value();
  EXPECT_EQ(none, R"({"call_id":"call:pin","identity":"account:bob","failed_hop_peer_id":"12D3KooWHopA",)"
                  R"("error":"attach timed out","preferred_hop_peer_ids":[]})");
  EXPECT_TRUE(CallControlCodec::DecodeSfuAttachFailed(none).value().preferred_hop_peer_ids.empty());
}

// --- LiveSeatRefused: call_hop_refuse (V029) ------------------------------------------------------------------------

TEST(CallPathSignalPinsTest, HopRefuseIsPinned) {
  CallHopRefuseDetail in;
  in.call_id = "call:pin";
  in.identity = "account:guest";
  in.reason = "no_shared_hop";
  // The sender's own words, as localized: a quote and non-ASCII text pin the escaping too.
  in.message = "\xE6\x97\xA0\xE6\xB3\x95\xE8\xBF\x9E\xE6\x8E\xA5 \"hop\""; // 无法连接 "hop"
  const std::string json = CallControlCodec::EncodeHopRefuse(in).value();
  // Plain literals: MSVC mis-reads a raw string holding \" inside a macro's arguments.
  const std::string expected =
      "{\"call_id\":\"call:pin\",\"identity\":\"account:guest\",\"reason\":\"no_shared_hop\","
      "\"message\":\""
      "\xE6\x97\xA0\xE6\xB3\x95\xE8\xBF\x9E\xE6\x8E\xA5"
      " \\\"hop\\\"\"}";
  EXPECT_EQ(json, expected);

  const CallHopRefuseDetail out = CallControlCodec::DecodeHopRefuse(json).value();
  EXPECT_EQ(out.call_id, in.call_id);
  EXPECT_EQ(out.identity, in.identity);
  EXPECT_EQ(out.reason, in.reason);
  EXPECT_EQ(out.message, in.message);
}

// --- The epoch key: call_media_key (V003, M024) ---------------------------------------------------------------------

TEST(CallPathSignalPinsTest, MediaKeyIsPinned) {
  CallMediaKeyDetail in;
  in.call_id = "call:pin";
  in.media_epoch = 3;
  in.media_key_id = "k3";
  in.media_key_b64 = "QkJCQkJCQkJCQkJCQkJCQkJCQkJCQkJCQkJCQkJCQkI="; // 32 bytes of 0x42
  const std::string json = CallControlCodec::EncodeMediaKey(in).value();
  EXPECT_EQ(json, R"({"call_id":"call:pin","media_epoch":3,"media_key_id":"k3",)"
                  R"("media_key_b64":"QkJCQkJCQkJCQkJCQkJCQkJCQkJCQkJCQkJCQkJCQkI="})");

  const CallMediaKeyDetail out = CallControlCodec::DecodeMediaKey(json).value();
  EXPECT_EQ(out.call_id, in.call_id);
  EXPECT_EQ(out.media_epoch, in.media_epoch);
  EXPECT_EQ(out.media_key_id, in.media_key_id);
  EXPECT_EQ(out.media_key_b64, in.media_key_b64);

  // The largest epoch stays an unsigned 32-bit number; without the key the field is left out.
  in.media_epoch = 4294967295u;
  in.media_key_b64.clear();
  const std::string bare = CallControlCodec::EncodeMediaKey(in).value();
  EXPECT_EQ(bare, R"({"call_id":"call:pin","media_epoch":4294967295,"media_key_id":"k3"})");
  const CallMediaKeyDetail bare_out = CallControlCodec::DecodeMediaKey(bare).value();
  EXPECT_EQ(bare_out.media_epoch, 4294967295u);
  EXPECT_TRUE(bare_out.media_key_b64.empty());
}

// --- LiveCaps: call_caps_update (V030, K005) ------------------------------------------------------------------------

TEST(CallPathSignalPinsTest, CapsUpdateIsPinned) {
  CallCapsUpdateDetail in;
  in.call_id = "call:pin";
  in.identity = "account:alice";
  in.caps.media_relay = true;
  in.caps.mobility = MobilityClass::Mobile;
  const std::string json = CallControlCodec::EncodeCapsUpdate(in).value();
  EXPECT_EQ(json, R"({"call_id":"call:pin","identity":"account:alice",)"
                  R"("caps":{"v":1,"media_relay":true,"mobility":"mobile"}})");

  const CallCapsUpdateDetail out = CallControlCodec::DecodeCapsUpdate(json).value();
  EXPECT_EQ(out.call_id, in.call_id);
  EXPECT_EQ(out.identity, in.identity);
  EXPECT_TRUE(out.caps.present);
  EXPECT_EQ(out.caps.v, kCallPeerCapsVersion);
  EXPECT_EQ(out.caps.media_relay, in.caps.media_relay);
  EXPECT_EQ(out.caps.mobility, in.caps.mobility);

  // A device with nothing to offer still sends the caps object (an update is about caps), the defaults spelled out.
  CallCapsUpdateDetail plain;
  plain.call_id = "call:pin";
  plain.identity = "account:bob";
  plain.caps.mobility = MobilityClass::Stationary;
  const std::string stationary = CallControlCodec::EncodeCapsUpdate(plain).value();
  EXPECT_EQ(stationary, R"({"call_id":"call:pin","identity":"account:bob",)"
                        R"("caps":{"v":1,"media_relay":false,"mobility":"stationary"}})");
  const CallCapsUpdateDetail stationary_out = CallControlCodec::DecodeCapsUpdate(stationary).value();
  EXPECT_FALSE(stationary_out.caps.media_relay);
  EXPECT_EQ(stationary_out.caps.mobility, MobilityClass::Stationary);

  plain.caps.mobility = MobilityClass::Unknown;
  const std::string unknown = CallControlCodec::EncodeCapsUpdate(plain).value();
  EXPECT_EQ(unknown, R"({"call_id":"call:pin","identity":"account:bob",)"
                     R"("caps":{"v":1,"media_relay":false,"mobility":"unknown"}})");
  EXPECT_EQ(CallControlCodec::DecodeCapsUpdate(unknown).value().caps.mobility, MobilityClass::Unknown);
}

// --- LivePunch: call_punch_offer / call_punch_answer (H012): one detail, the type tells them apart ------------------

CallPunchDetail Punch(const std::string& peer_id, std::vector<std::string> addrs) {
  CallPunchDetail detail;
  detail.call_id = "call:pin";
  detail.epoch_id = "ep-7";
  detail.window_ms = 2000;
  detail.peer_id = peer_id;
  detail.addrs = std::move(addrs);
  return detail;
}

void ExpectPunchRoundTrips(const CallPunchDetail& in, const std::string& json) {
  const CallPunchDetail out = CallControlCodec::DecodePunch(json).value();
  EXPECT_EQ(out.call_id, in.call_id);
  EXPECT_EQ(out.epoch_id, in.epoch_id);
  EXPECT_EQ(out.window_ms, in.window_ms);
  EXPECT_EQ(out.peer_id, in.peer_id);
  EXPECT_EQ(out.addrs, in.addrs);
}

TEST(CallPathSignalPinsTest, PunchOfferIsPinned) {
  const CallPunchDetail in = Punch("12D3KooWCaller", {"/ip4/198.51.100.4/udp/41000/quic-v1/p2p/12D3KooWCaller",
                                                      "/ip4/192.168.1.10/udp/41000/quic-v1/p2p/12D3KooWCaller"});
  const std::string json = CallControlCodec::EncodePunch(in).value();
  EXPECT_EQ(json, R"({"call_id":"call:pin","epoch_id":"ep-7","window_ms":2000,"peer_id":"12D3KooWCaller",)"
                  R"("addrs":["/ip4/198.51.100.4/udp/41000/quic-v1/p2p/12D3KooWCaller",)"
                  R"("/ip4/192.168.1.10/udp/41000/quic-v1/p2p/12D3KooWCaller"]})");
  ExpectPunchRoundTrips(in, json);
}

TEST(CallPathSignalPinsTest, PunchAnswerIsPinned) {
  CallPunchDetail in = Punch("12D3KooWAnswerer", {"/ip4/203.0.113.9/udp/52000/quic-v1/p2p/12D3KooWAnswerer"});
  in.window_ms = 1500;
  const std::string json = CallControlCodec::EncodePunch(in).value();
  EXPECT_EQ(json, R"({"call_id":"call:pin","epoch_id":"ep-7","window_ms":1500,"peer_id":"12D3KooWAnswerer",)"
                  R"("addrs":["/ip4/203.0.113.9/udp/52000/quic-v1/p2p/12D3KooWAnswerer"]})");
  ExpectPunchRoundTrips(in, json);
}

// --- LiveGaveUpReaching: call_connect_give_up (H013) ----------------------------------------------------------------

TEST(CallPathSignalPinsTest, ConnectGiveUpIsPinned) {
  CallConnectGiveUpDetail in;
  in.call_id = "call:pin";
  in.identity = "account:caller";
  const std::string json = CallControlCodec::EncodeConnectGiveUp(in).value();
  EXPECT_EQ(json, R"({"call_id":"call:pin","identity":"account:caller"})");

  const CallConnectGiveUpDetail out = CallControlCodec::DecodeConnectGiveUp(json).value();
  EXPECT_EQ(out.call_id, in.call_id);
  EXPECT_EQ(out.identity, in.identity);
}

// --- LiveKeyframeWanted: call_video_refresh (V034) ------------------------------------------------------------------

TEST(CallPathSignalPinsTest, VideoRefreshIsPinned) {
  CallVideoRefreshDetail in;
  in.call_id = "call:pin";
  in.identity = "account:publisher";
  const std::string json = CallControlCodec::EncodeVideoRefresh(in).value();
  EXPECT_EQ(json, R"({"call_id":"call:pin","identity":"account:publisher"})");

  const CallVideoRefreshDetail out = CallControlCodec::DecodeVideoRefresh(json).value();
  EXPECT_EQ(out.call_id, in.call_id);
  EXPECT_EQ(out.identity, in.identity);

  // Empty identity: the local publisher (the field is still sent).
  in.identity.clear();
  const std::string local = CallControlCodec::EncodeVideoRefresh(in).value();
  EXPECT_EQ(local, R"({"call_id":"call:pin","identity":""})");
  EXPECT_TRUE(CallControlCodec::DecodeVideoRefresh(local).value().identity.empty());
}

} // namespace
} // namespace pbr
