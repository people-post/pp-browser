#include "lib/calls/CallControlCodec.h"
#include "lib/calls/CallSessionLogic.h"
#include "lib/calls/CallTypes.h"

#include <gtest/gtest.h>

namespace pbr {
namespace {

TEST(CallSessionLogicTest, SelectEpochCoordinatorMinIdentity) {
  EXPECT_FALSE(CallSessionLogic::SelectEpochCoordinator({}).has_value());
  EXPECT_EQ(*CallSessionLogic::SelectEpochCoordinator({"account:bob"}), "account:bob");
  EXPECT_EQ(*CallSessionLogic::SelectEpochCoordinator({"account:bob", "account:alice", "account:carol"}),
            "account:alice");
  EXPECT_EQ(*CallSessionLogic::SelectEpochCoordinator({"account:z", "", "account:a"}), "account:a");
}

TEST(CallSessionLogicTest, TransitionOnRemoteJoined) {
  EXPECT_EQ(CallSessionLogic::TransitionOnRemoteJoined(CallSessionState::Ringing), CallSessionState::Active);
  EXPECT_EQ(CallSessionLogic::TransitionOnRemoteJoined(CallSessionState::Active), CallSessionState::Active);
  EXPECT_EQ(CallSessionLogic::TransitionOnRemoteJoined(CallSessionState::Ended), CallSessionState::Ended);
}

TEST(CallSessionLogicTest, TransitionOnLeaveHostless) {
  EXPECT_EQ(CallSessionLogic::TransitionOnLeave(CallSessionState::Active, 0), CallSessionState::Ended);
  EXPECT_EQ(CallSessionLogic::TransitionOnLeave(CallSessionState::Active, 1), CallSessionState::Ended);
  EXPECT_EQ(CallSessionLogic::TransitionOnLeave(CallSessionState::Active, 2), CallSessionState::Active);
  EXPECT_EQ(CallSessionLogic::TransitionOnLeave(CallSessionState::Ringing, 1), CallSessionState::Ringing);
  EXPECT_EQ(CallSessionLogic::TransitionOnLeave(CallSessionState::Ringing, 0), CallSessionState::Ended);
  EXPECT_EQ(CallSessionLogic::TransitionOnLeave(CallSessionState::Ended, 0), CallSessionState::Ended);
  // V053: a group call goes on with whoever is left, alone too; it ends with the last one.
  EXPECT_EQ(CallSessionLogic::TransitionOnLeave(CallSessionState::Active, 1, /*group=*/true), CallSessionState::Active);
  EXPECT_EQ(CallSessionLogic::TransitionOnLeave(CallSessionState::Active, 0, /*group=*/true), CallSessionState::Ended);
}

TEST(CallSessionLogicTest, ShouldAutoLeaveOutboundUnanswered) {
  constexpr int64_t kCreated = 1'000'000;
  constexpr int64_t kTtl = kDefaultCallInviteTtlMs;
  EXPECT_FALSE(CallSessionLogic::ShouldAutoLeaveOutboundUnanswered(false, false, kCreated, kCreated + kTtl));
  EXPECT_FALSE(CallSessionLogic::ShouldAutoLeaveOutboundUnanswered(true, true, kCreated, kCreated + kTtl));
  EXPECT_FALSE(CallSessionLogic::ShouldAutoLeaveOutboundUnanswered(true, false, 0, kCreated + kTtl));
  EXPECT_FALSE(CallSessionLogic::ShouldAutoLeaveOutboundUnanswered(true, false, kCreated, kCreated + kTtl - 1));
  EXPECT_TRUE(CallSessionLogic::ShouldAutoLeaveOutboundUnanswered(true, false, kCreated, kCreated + kTtl));
  EXPECT_TRUE(CallSessionLogic::ShouldAutoLeaveOutboundUnanswered(true, false, kCreated, kCreated + kTtl + 1));
}

TEST(CallSessionLogicTest, InviteExpiry) {
  PendingCallInvite invite;
  invite.status = "pending";
  invite.expires_at = 1000;
  EXPECT_FALSE(CallSessionLogic::IsInviteExpired(invite, 999));
  EXPECT_TRUE(CallSessionLogic::IsInviteExpired(invite, 1000));
  EXPECT_TRUE(CallSessionLogic::IsInviteExpired(invite, 1001));

  PendingCallInvite open;
  open.status = "pending";
  EXPECT_FALSE(CallSessionLogic::IsInviteExpired(open, 999999));

  auto expired = CallSessionLogic::ExpirePendingInvites({invite, open}, 1000);
  ASSERT_EQ(expired.size(), 2u);
  EXPECT_EQ(expired[0].status, "expired");
  EXPECT_EQ(expired[1].status, "pending");
}

TEST(CallSessionLogicTest, RelayAgeAndStaleDrop) {
  EXPECT_EQ(CallSessionLogic::RelayInviteAgeMs(1000, 1060'000), 1059'000);
  EXPECT_EQ(CallSessionLogic::DeltaRelayReceiverMs(2000, 1500), 500);

  CallInviteDetail invite;
  invite.expires_at = 1000;
  // Relay age beyond TTL + slack → drop.
  EXPECT_TRUE(CallSessionLogic::ShouldDropStaleInvite(invite, 999999, 1000,
                                                      1000 + kDefaultCallInviteTtlMs + kCallInviteRelayAgeSlackMs + 1));
  EXPECT_FALSE(CallSessionLogic::ShouldDropStaleInvite(invite, 999999, 1000, 1000 + kDefaultCallInviteTtlMs));

  // Direct path: within skew slack of wire expiry → keep; far past → drop.
  EXPECT_FALSE(
      CallSessionLogic::ShouldDropStaleInvite(invite, 1000 + kCallInviteWireSkewSlackMs, std::nullopt, std::nullopt));
  EXPECT_TRUE(CallSessionLogic::ShouldDropStaleInvite(invite, 1000 + kCallInviteWireSkewSlackMs + 1, std::nullopt,
                                                      std::nullopt));
}

TEST(CallSessionLogicTest, CanAcceptJoinRespectsCap) {
  EXPECT_TRUE(CallSessionLogic::CanAcceptJoin(0));
  EXPECT_TRUE(CallSessionLogic::CanAcceptJoin(kCallEngineeringMaxJoined - 1));
  EXPECT_FALSE(CallSessionLogic::CanAcceptJoin(kCallEngineeringMaxJoined));
  EXPECT_TRUE(CallSessionLogic::CanAcceptJoin(15, 16));
  EXPECT_FALSE(CallSessionLogic::CanAcceptJoin(16, 16));
}

TEST(CallSessionLogicTest, HonorInboundVideoRefreshOnlyJoinedOnActiveCall) {
  const std::string call = "call:1";
  const std::string local = "account:me";
  const std::string peer = "account:peer";
  EXPECT_TRUE(CallSessionLogic::ShouldHonorInboundVideoRefresh(call, local, peer, local, call, true));
  EXPECT_TRUE(CallSessionLogic::ShouldHonorInboundVideoRefresh(call, "", peer, local, call, true));
  EXPECT_FALSE(CallSessionLogic::ShouldHonorInboundVideoRefresh(call, local, peer, local, call, false));
  EXPECT_FALSE(CallSessionLogic::ShouldHonorInboundVideoRefresh(call, local, peer, local, "call:other", true));
  EXPECT_FALSE(CallSessionLogic::ShouldHonorInboundVideoRefresh(call, "account:other", peer, local, call, true));
  EXPECT_FALSE(CallSessionLogic::ShouldHonorInboundVideoRefresh(call, local, "", local, call, true));
}

TEST(CallControlTypeTest, WireRoundTrip) {
  EXPECT_EQ(CallControlTypeToWire(CallControlType::CallInvite), "call_invite");
  EXPECT_EQ(CallControlTypeFromWire("call_accept"), CallControlType::CallAccept);
  EXPECT_EQ(CallControlTypeFromWire("call_summary"), CallControlType::CallSummary);
  EXPECT_FALSE(CallControlTypeFromWire("call_started").has_value()) << "history is a summary now";
  EXPECT_FALSE(CallControlTypeFromWire("member_joined").has_value());
}

TEST(CallControlTypeTest, WireRoundTripReachAndHop) {
  EXPECT_FALSE(CallControlTypeFromWire("call_join").has_value()) << "an accept is call_accept";
  EXPECT_FALSE(CallControlTypeFromWire("call_sdp").has_value()) << "no SDP / ICE signaling";
  EXPECT_FALSE(CallControlTypeFromWire("call_ice").has_value());
  EXPECT_EQ(CallControlTypeToWire(CallControlType::CallSfuAttach), "call_sfu_attach");
  EXPECT_EQ(CallControlTypeFromWire("call_sfu_attach"), CallControlType::CallSfuAttach);
  EXPECT_EQ(CallControlTypeToWire(CallControlType::CallSfuAttachFailed), "call_sfu_attach_failed");
  EXPECT_EQ(CallControlTypeFromWire("call_sfu_attach_failed"), CallControlType::CallSfuAttachFailed);
  EXPECT_EQ(CallControlTypeToWire(CallControlType::CallHopRefuse), "call_hop_refuse");
  EXPECT_EQ(CallControlTypeFromWire("call_hop_refuse"), CallControlType::CallHopRefuse);
  EXPECT_EQ(CallControlTypeToWire(CallControlType::CallVideoRefresh), "call_video_refresh");
  EXPECT_EQ(CallControlTypeFromWire("call_video_refresh"), CallControlType::CallVideoRefresh);
  EXPECT_EQ(CallControlTypeToWire(CallControlType::CallCircuitR1), "call_circuit_r1");
  EXPECT_EQ(CallControlTypeFromWire("call_circuit_r1"), CallControlType::CallCircuitR1);
  EXPECT_EQ(CallControlTypeToWire(CallControlType::CallConnectGiveUp), "call_connect_give_up");
  EXPECT_EQ(CallControlTypeFromWire("call_connect_give_up"), CallControlType::CallConnectGiveUp);
  EXPECT_EQ(CallControlTypeToWire(CallControlType::CallPunchOffer), "call_punch_offer");
  EXPECT_EQ(CallControlTypeFromWire("call_punch_offer"), CallControlType::CallPunchOffer);
  EXPECT_EQ(CallControlTypeToWire(CallControlType::CallPunchAnswer), "call_punch_answer");
  EXPECT_EQ(CallControlTypeFromWire("call_punch_answer"), CallControlType::CallPunchAnswer);
}

// K005: mobility rides caps without a `v` bump; old caps (no key) and newer values read Unknown.
TEST(CallControlCodecTest, CapsMobilityRoundTripsWithoutAVersionBump) {
  CallInviteDetail invite;
  invite.call_id = "call:mob";
  invite.inviter_identity = "account:alice";
  invite.invitee_identity = "account:bob";
  invite.caps.present = true;
  invite.caps.mobility = MobilityClass::Mobile;
  auto encoded = CallControlCodec::EncodeInvite(invite);
  ASSERT_TRUE(encoded);
  EXPECT_NE(encoded->find("\"mobility\":\"mobile\""), std::string::npos);
  EXPECT_NE(encoded->find("\"v\":1"), std::string::npos) << "no caps.v bump (a newer v zeroes the caps)";
  auto decoded = CallControlCodec::DecodeInvite(*encoded);
  ASSERT_TRUE(decoded);
  EXPECT_EQ(decoded->caps.mobility, MobilityClass::Mobile);

  CallAcceptDetail accept;
  accept.call_id = "call:mob";
  accept.identity = "account:bob";
  accept.caps.present = true;
  accept.caps.mobility = MobilityClass::Stationary;
  auto accept_json = CallControlCodec::EncodeAccept(accept);
  ASSERT_TRUE(accept_json);
  auto accept_back = CallControlCodec::DecodeAccept(*accept_json);
  ASSERT_TRUE(accept_back);
  EXPECT_EQ(accept_back->caps.mobility, MobilityClass::Stationary);

  auto old_caps = CallControlCodec::DecodeInvite(
      R"({"call_id":"call:o","inviter_identity":"a","invitee_identity":"b","media_mode":"voice","caps":{"v":1,"media_relay":true}})");
  ASSERT_TRUE(old_caps);
  EXPECT_TRUE(old_caps->caps.media_relay);
  EXPECT_EQ(old_caps->caps.mobility, MobilityClass::Unknown) << "a peer from before k6";
  auto newer_value = CallControlCodec::DecodeInvite(
      R"({"call_id":"call:n","inviter_identity":"a","invitee_identity":"b","media_mode":"voice","caps":{"v":1,"mobility":"orbital"}})");
  ASSERT_TRUE(newer_value);
  EXPECT_EQ(newer_value->caps.mobility, MobilityClass::Unknown);
}

TEST(CallControlCodecTest, CapsUpdateRoundTrip) {
  CallCapsUpdateDetail update;
  update.call_id = "call:upd";
  update.identity = "account:alice";
  update.caps.mobility = MobilityClass::Mobile;
  auto encoded = CallControlCodec::EncodeCapsUpdate(update);
  ASSERT_TRUE(encoded);
  auto decoded = CallControlCodec::DecodeCapsUpdate(*encoded);
  ASSERT_TRUE(decoded);
  EXPECT_EQ(decoded->call_id, "call:upd");
  EXPECT_EQ(decoded->identity, "account:alice");
  EXPECT_TRUE(decoded->caps.present);
  EXPECT_EQ(decoded->caps.mobility, MobilityClass::Mobile);
  EXPECT_FALSE(CallControlCodec::DecodeCapsUpdate(R"({"call_id":"call:x"})")) << "caps required";
  EXPECT_EQ(CallControlTypeFromWire(CallControlTypeToWire(CallControlType::CallCapsUpdate)),
            CallControlType::CallCapsUpdate);
  EXPECT_TRUE(CallControlCodec::TravelsOnLane(CallControlType::CallCapsUpdate));
}

TEST(CallControlCodecTest, InviteAcceptListenMultiaddrsRoundTrip) {
  CallInviteDetail invite;
  invite.call_id = "call:abc";
  invite.inviter_identity = "account:alice";
  invite.invitee_identity = "account:bob";
  invite.listen_multiaddrs = {"/ip4/192.168.1.10/tcp/18517/p2p/12D3KooWAlice"};
  invite.libp2p_peer_id = "12D3KooWAlice";
  invite.caps.present = true;
  invite.caps.media_relay = true;

  auto encoded_invite = CallControlCodec::EncodeInvite(invite);
  ASSERT_TRUE(encoded_invite);
  EXPECT_NE(encoded_invite->find("\"caps\""), std::string::npos);
  EXPECT_NE(encoded_invite->find("libp2p_peer_id"), std::string::npos);
  auto decoded_invite = CallControlCodec::DecodeInvite(*encoded_invite);
  ASSERT_TRUE(decoded_invite);
  ASSERT_EQ(decoded_invite->listen_multiaddrs.size(), 1u);
  EXPECT_EQ(decoded_invite->listen_multiaddrs[0], invite.listen_multiaddrs[0]);
  EXPECT_EQ(decoded_invite->libp2p_peer_id, "12D3KooWAlice");
  EXPECT_TRUE(decoded_invite->caps.present);
  EXPECT_TRUE(decoded_invite->caps.media_relay);

  CallAcceptDetail accept;
  accept.call_id = "call:abc";
  accept.identity = "account:bob";
  accept.listen_multiaddrs = {"/ip4/192.168.1.20/tcp/18517/p2p/12D3KooWBob"};
  accept.libp2p_peer_id = "12D3KooWBob";
  accept.caps.present = true;
  accept.caps.media_relay = false;
  auto encoded_accept = CallControlCodec::EncodeAccept(accept);
  ASSERT_TRUE(encoded_accept);
  auto decoded_accept = CallControlCodec::DecodeAccept(*encoded_accept);
  ASSERT_TRUE(decoded_accept);
  ASSERT_EQ(decoded_accept->listen_multiaddrs.size(), 1u);
  EXPECT_EQ(decoded_accept->listen_multiaddrs[0], accept.listen_multiaddrs[0]);
  EXPECT_EQ(decoded_accept->libp2p_peer_id, "12D3KooWBob");
  EXPECT_TRUE(decoded_accept->caps.present);
  EXPECT_FALSE(decoded_accept->caps.media_relay);

  // Optional fields absent: no caps, no offer, and video only when the invite says so.
  auto bare_invite = CallControlCodec::DecodeInvite(
      R"({"call_id":"call:x","inviter_identity":"a","invitee_identity":"b","media_mode":"video"})");
  ASSERT_TRUE(bare_invite);
  EXPECT_FALSE(bare_invite->caps.present);
  EXPECT_FALSE(bare_invite->caps.media_relay);
  EXPECT_EQ(bare_invite->offer_amount_minor, 0);
  EXPECT_FALSE(bare_invite->video_allowed) << "media_mode is how the call started, not whether video is allowed";

  CallInviteDetail invite_video;
  invite_video.call_id = "call:z";
  invite_video.inviter_identity = "a";
  invite_video.invitee_identity = "b";
  invite_video.video_allowed = true;
  auto encoded_video = CallControlCodec::EncodeInvite(invite_video);
  ASSERT_TRUE(encoded_video);
  auto decoded_video = CallControlCodec::DecodeInvite(*encoded_video);
  ASSERT_TRUE(decoded_video);
  EXPECT_TRUE(decoded_video->video_allowed);
}

TEST(CallControlCodecTest, AcceptVoiceOnlyRoundTrips) {
  CallAcceptDetail d;
  d.call_id = "call:1";
  d.identity = "account:a";
  d.video_allowed = false;
  auto json = CallControlCodec::EncodeAccept(d);
  ASSERT_TRUE(json);
  EXPECT_NE(json->find("\"video_allowed\":false"), std::string::npos);
  auto back = CallControlCodec::DecodeAccept(*json);
  ASSERT_TRUE(back);
  ASSERT_TRUE(back->video_allowed.has_value());
  EXPECT_FALSE(*back->video_allowed);
}

TEST(CallControlCodecTest, AcceptWithoutVideoAllowedDecodesAsUnset) {
  CallAcceptDetail d;
  d.call_id = "call:1";
  auto json = CallControlCodec::EncodeAccept(d);
  ASSERT_TRUE(json);
  EXPECT_EQ(json->find("video_allowed"), std::string::npos);                            // not written when unset
  auto back = CallControlCodec::DecodeAccept(R"({"call_id":"call:1","identity":"x"})"); // a plain answer
  ASSERT_TRUE(back);
  EXPECT_FALSE(back->video_allowed.has_value());
}

TEST(CallControlCodecTest, InviteOfferAmountRoundTrip) {
  CallInviteDetail invite;
  invite.call_id = "call:pay";
  invite.inviter_identity = "account:a";
  invite.invitee_identity = "account:b";
  invite.offer_amount_minor = 25;
  invite.floor_minor = 20;
  invite.currency = "pp_credit";
  auto encoded = CallControlCodec::EncodeInvite(invite);
  ASSERT_TRUE(encoded);
  auto decoded = CallControlCodec::DecodeInvite(*encoded);
  ASSERT_TRUE(decoded);
  EXPECT_EQ(decoded->offer_amount_minor, 25);
  EXPECT_EQ(decoded->floor_minor, 20);
  EXPECT_EQ(decoded->currency, "pp_credit");

  CallAcceptDetail accept;
  accept.call_id = "call:pay";
  accept.identity = "account:b";
  accept.charge_decision = InitiationChargeDecision::TakeAll;
  accept.offer_amount_minor = 25;
  auto encoded_accept = CallControlCodec::EncodeAccept(accept);
  ASSERT_TRUE(encoded_accept);
  auto decoded_accept = CallControlCodec::DecodeAccept(*encoded_accept);
  ASSERT_TRUE(decoded_accept);
  EXPECT_EQ(decoded_accept->charge_decision, InitiationChargeDecision::TakeAll);
  EXPECT_EQ(decoded_accept->offer_amount_minor, 25);
}

// V050: planned_hop is additive — round-trips with its multiaddr, absent stays absent,
// and never aliases sfu_hint (the hop the call is on).
TEST(CallControlCodecTest, InvitePlannedHopRoundTrip) {
  CallInviteDetail invite;
  invite.call_id = "call:group";
  invite.inviter_identity = "account:a";
  invite.invitee_identity = "account:b";
  invite.planned_hop = CallPlannedHop{"12D3KooWHop", "/ip4/198.18.117.2/udp/443/adp/2/p2p/12D3KooWHop"};
  auto encoded = CallControlCodec::EncodeInvite(invite);
  ASSERT_TRUE(encoded);
  auto decoded = CallControlCodec::DecodeInvite(*encoded);
  ASSERT_TRUE(decoded);
  ASSERT_TRUE(decoded->planned_hop);
  EXPECT_EQ(decoded->planned_hop->peer_id, "12D3KooWHop");
  EXPECT_EQ(decoded->planned_hop->multiaddr, "/ip4/198.18.117.2/udp/443/adp/2/p2p/12D3KooWHop");
  EXPECT_FALSE(decoded->sfu_hint);

  invite.planned_hop.reset();
  auto plain = CallControlCodec::DecodeInvite(*CallControlCodec::EncodeInvite(invite));
  ASSERT_TRUE(plain);
  EXPECT_FALSE(plain->planned_hop);
}

// V050 gt4: the accept's hop report is optional — absent stays unknown.
TEST(CallControlCodecTest, AcceptHopReportRoundTrip) {
  CallAcceptDetail accept;
  accept.call_id = "call:group";
  accept.identity = "account:c";
  accept.hop_report.planned_hop_ok = false;
  accept.hop_report.reachable_hops = {"12D3KooWOther"};
  accept.hop_report.unreachable_hops = {"12D3KooWPlanned"};
  auto decoded = CallControlCodec::DecodeAccept(*CallControlCodec::EncodeAccept(accept));
  ASSERT_TRUE(decoded);
  ASSERT_TRUE(decoded->hop_report.planned_hop_ok);
  EXPECT_FALSE(*decoded->hop_report.planned_hop_ok);
  EXPECT_EQ(decoded->hop_report.reachable_hops, std::vector<std::string>{"12D3KooWOther"});
  EXPECT_EQ(decoded->hop_report.unreachable_hops, std::vector<std::string>{"12D3KooWPlanned"});

  accept.hop_report = {};
  auto plain = CallControlCodec::DecodeAccept(*CallControlCodec::EncodeAccept(accept));
  ASSERT_TRUE(plain);
  EXPECT_FALSE(plain->hop_report.planned_hop_ok);
  EXPECT_TRUE(plain->hop_report.reachable_hops.empty());
}

TEST(CallControlCodecTest, VideoRefreshRoundTrip) {
  CallVideoRefreshDetail detail;
  detail.call_id = "call:vid";
  detail.identity = "account:pub";
  auto encoded = CallControlCodec::EncodeVideoRefresh(detail);
  ASSERT_TRUE(encoded);
  auto decoded = CallControlCodec::DecodeVideoRefresh(*encoded);
  ASSERT_TRUE(decoded);
  EXPECT_EQ(decoded->call_id, detail.call_id);
  EXPECT_EQ(decoded->identity, detail.identity);
  EXPECT_FALSE(CallControlCodec::DecodeVideoRefresh(R"({"identity":"account:pub"})"));
}

TEST(CallControlCodecTest, CircuitR1RoundTrip) {
  CallCircuitR1Detail detail;
  detail.call_id = "call:r1";
  detail.circuit_r1 = "QmRelayPeerIdExample";
  auto encoded = CallControlCodec::EncodeCircuitR1(detail);
  ASSERT_TRUE(encoded);
  auto decoded = CallControlCodec::DecodeCircuitR1(*encoded);
  ASSERT_TRUE(decoded);
  EXPECT_EQ(decoded->call_id, detail.call_id);
  EXPECT_EQ(decoded->circuit_r1, detail.circuit_r1);
  EXPECT_FALSE(CallControlCodec::DecodeCircuitR1(R"({"call_id":"call:r1"})"));
  EXPECT_FALSE(CallControlCodec::DecodeCircuitR1(R"({"call_id":"call:r1","circuit_r1":""})"));
  EXPECT_TRUE(CallControlCodec::TravelsOnLane(CallControlType::CallCircuitR1));
}

// H013: the answerer says where it is parked — relay PeerIds only, at most the caller's bridge cap.
TEST(CallControlCodecTest, AcceptCarriesTheParkedRelays) {
  CallAcceptDetail accept;
  accept.call_id = "call:parked";
  accept.circuit_parked = {"QmRelayA", "QmRelayB", "QmRelayA", std::string(200, 'x'),
                           "QmRelayC", "QmRelayD", "QmRelayE"};
  auto encoded = CallControlCodec::EncodeAccept(accept);
  ASSERT_TRUE(encoded);
  auto decoded = CallControlCodec::DecodeAccept(*encoded);
  ASSERT_TRUE(decoded);
  EXPECT_EQ(decoded->circuit_parked, (std::vector<std::string>{"QmRelayA", "QmRelayB", "QmRelayC", "QmRelayD"}))
      << "distinct, PeerId-sized, at most kCallMaxAdvertisedCircuitRelays";

  CallAcceptDetail plain;
  plain.call_id = "call:plain";
  auto plain_json = CallControlCodec::EncodeAccept(plain);
  ASSERT_TRUE(plain_json);
  EXPECT_EQ(plain_json->find("circuit_parked"), std::string::npos) << "absent when not parked";
  EXPECT_TRUE(CallControlCodec::DecodeAccept(*plain_json)->circuit_parked.empty());
}

TEST(CallControlCodecTest, ConnectGiveUpRoundTrip) {
  CallConnectGiveUpDetail detail;
  detail.call_id = "call:gave-up";
  detail.identity = "account:caller";
  auto encoded = CallControlCodec::EncodeConnectGiveUp(detail);
  ASSERT_TRUE(encoded);
  auto decoded = CallControlCodec::DecodeConnectGiveUp(*encoded);
  ASSERT_TRUE(decoded);
  EXPECT_EQ(decoded->call_id, detail.call_id);
  EXPECT_EQ(decoded->identity, detail.identity);
  EXPECT_FALSE(CallControlCodec::DecodeConnectGiveUp(R"({"identity":"account:caller"})"));
  EXPECT_TRUE(CallControlCodec::TravelsOnLane(CallControlType::CallConnectGiveUp));
}

TEST(CallControlTypeTest, PunchWireRoundTrip) {
  CallPunchDetail detail;
  detail.call_id = "call:punch";
  detail.epoch_id = "ep-1";
  detail.window_ms = 1500;
  detail.peer_id = "QmPunchPeer";
  detail.addrs = {"/ip4/1.2.3.4/udp/1/adp/2/p2p/QmPunchPeer"};
  auto encoded = CallControlCodec::EncodePunch(detail);
  ASSERT_TRUE(static_cast<bool>(encoded));
  auto decoded = CallControlCodec::DecodePunch(*encoded);
  ASSERT_TRUE(static_cast<bool>(decoded));
  EXPECT_EQ(decoded->call_id, detail.call_id);
  EXPECT_EQ(decoded->epoch_id, detail.epoch_id);
  EXPECT_EQ(decoded->window_ms, 1500);
  EXPECT_EQ(decoded->peer_id, detail.peer_id);
  ASSERT_EQ(decoded->addrs.size(), 1u);
  EXPECT_EQ(decoded->addrs.front(), detail.addrs.front());
  EXPECT_FALSE(CallControlCodec::DecodePunch(R"({"call_id":"call:x","epoch_id":"e"})"));
  EXPECT_TRUE(CallControlCodec::TravelsOnLane(CallControlType::CallPunchOffer));
  EXPECT_TRUE(CallControlCodec::TravelsOnLane(CallControlType::CallPunchAnswer));
}

TEST(CallControlCodecTest, SignalingRidesTheLaneTheSummaryTheStream) {
  EXPECT_TRUE(CallControlCodec::TravelsOnLane(CallControlType::CallInvite));
  EXPECT_TRUE(CallControlCodec::TravelsOnLane(CallControlType::CallMediaKey));
  EXPECT_TRUE(CallControlCodec::TravelsOnLane(CallControlType::CallRoster));
  EXPECT_TRUE(CallControlCodec::TravelsOnLane(CallControlType::CallEnded));
  EXPECT_FALSE(CallControlCodec::TravelsOnLane(CallControlType::CallSummary));
}

TEST(CallControlCodecTest, SummaryRoundTrip) {
  CallSummaryDetail summary;
  summary.call_id = "call:s";
  summary.media_mode = CallMediaMode::Video;
  summary.outcome = CallOutcome::Completed;
  summary.duration_ms = 61'000;
  summary.group = true;
  auto encoded = CallControlCodec::EncodeSummary(summary);
  ASSERT_TRUE(encoded);
  auto decoded = CallControlCodec::DecodeSummary(*encoded);
  ASSERT_TRUE(decoded);
  EXPECT_EQ(decoded->call_id, "call:s");
  EXPECT_EQ(decoded->media_mode, CallMediaMode::Video);
  EXPECT_EQ(decoded->outcome, CallOutcome::Completed);
  EXPECT_EQ(decoded->duration_ms, std::optional<int64_t>(61'000));
  EXPECT_TRUE(decoded->group);
  EXPECT_FALSE(CallControlCodec::DecodeSummary(R"({"outcome":"missed"})")) << "call id required";
  for (CallOutcome outcome : {CallOutcome::Completed, CallOutcome::Missed, CallOutcome::Declined,
                              CallOutcome::Cancelled, CallOutcome::Failed}) {
    EXPECT_EQ(CallOutcomeFromString(CallOutcomeToString(outcome)), outcome);
  }
}

TEST(CallControlCodecTest, InviteCarriesNoThreadId) {
  CallInviteDetail invite;
  invite.call_id = "call:i";
  invite.inviter_identity = "account:alice";
  invite.invitee_identity = "account:bob";
  invite.origin_group_id = "group:1";
  auto encoded = CallControlCodec::EncodeInvite(invite);
  ASSERT_TRUE(encoded);
  EXPECT_EQ(encoded->find("thread"), std::string::npos) << "the caller's thread id means nothing to the callee";
  auto decoded = CallControlCodec::DecodeInvite(*encoded);
  ASSERT_TRUE(decoded);
  EXPECT_EQ(decoded->origin_group_id, std::optional<std::string>("group:1"));
}

TEST(CallSessionLogicTest, VoiceAnswerNarrowsOnlyDirectOriginCalls) {
  CallSession direct;
  EXPECT_TRUE(CallSessionLogic::VoiceAnswerNarrowsCall(direct));
  CallSession group;
  group.origin_group_id = "group-1"; // a group-thread call with one invitee still has 2 rows
  EXPECT_FALSE(CallSessionLogic::VoiceAnswerNarrowsCall(group));
  group.origin_group_id = "";
  EXPECT_TRUE(CallSessionLogic::VoiceAnswerNarrowsCall(group));
}

CallParticipant Row(const std::string& identity, const CallParticipantState state) {
  CallParticipant row;
  row.identity = identity;
  row.state = state;
  return row;
}

TEST(CallSessionLogicTest, ACallEndedFromSomeoneNoLongerInItLeavesTheOthersInIt) {
  // V067 8: Dave was cut off, took everyone as gone, waited alone and left — his call_ended goes to everyone offered.
  const std::vector<CallParticipant> rows{Row("account:me", CallParticipantState::Joined),
                                          Row("account:bob", CallParticipantState::Joined),
                                          Row("account:dave", CallParticipantState::Left)};
  EXPECT_FALSE(CallSessionLogic::CallEndedStands(rows, "account:dave", "account:me")) << "Bob and I are still in it";
  EXPECT_TRUE(CallSessionLogic::CallEndedStands(rows, "account:bob", "account:me"))
      << "from someone in it: we missed the others leaving";
}

TEST(CallSessionLogicTest, ACallEndedStandsForWhoeverIsNotInItOrAlone) {
  const std::vector<CallParticipant> out{Row("account:me", CallParticipantState::Left),
                                         Row("account:bob", CallParticipantState::Joined),
                                         Row("account:dave", CallParticipantState::Left)};
  EXPECT_TRUE(CallSessionLogic::CallEndedStands(out, "account:dave", "account:me")) << "no longer joinable (V053)";
  const std::vector<CallParticipant> alone{Row("account:me", CallParticipantState::Joined),
                                           Row("account:dave", CallParticipantState::Left)};
  EXPECT_TRUE(CallSessionLogic::CallEndedStands(alone, "account:dave", "account:me"));
}

TEST(CallSessionLogicTest, FanoutSelectJoinedOnly) {
  std::vector<CallParticipant> rows(3);
  rows[0].identity = "joined";
  rows[0].state = CallParticipantState::Joined;
  rows[1].identity = "ringing";
  rows[1].state = CallParticipantState::Ringing;
  rows[2].identity = "left";
  rows[2].state = CallParticipantState::Left;

  const auto out = SelectCallFanoutIdentities(rows, "", true, false);
  ASSERT_EQ(out.size(), 1u);
  EXPECT_EQ(out[0], "joined");
}

TEST(CallSessionLogicTest, FanoutSelectJoinedAndRingingInvited) {
  std::vector<CallParticipant> rows(4);
  rows[0].identity = "joined";
  rows[0].state = CallParticipantState::Joined;
  rows[1].identity = "ringing";
  rows[1].state = CallParticipantState::Ringing;
  rows[2].identity = "invited";
  rows[2].state = CallParticipantState::Invited;
  rows[3].identity = "skip-me";
  rows[3].state = CallParticipantState::Joined;

  const auto out = SelectCallFanoutIdentities(rows, "skip-me", true, true);
  ASSERT_EQ(out.size(), 3u);
  EXPECT_EQ(out[0], "joined");
  EXPECT_EQ(out[1], "ringing");
  EXPECT_EQ(out[2], "invited");
}

TEST(CallSessionLogicTest, MatchesOriginThreadAndJoinedPeer) {
  CallSession session;
  session.call_id = "call:1";
  session.origin_thread_id = "t-origin";

  Thread origin;
  origin.id = "t-origin";
  origin.kind = ThreadKind::Direct;
  EXPECT_TRUE(ThreadMatchesActiveCall(origin, session, {}));

  Thread peer_dm;
  peer_dm.id = "t-peer";
  peer_dm.kind = ThreadKind::Direct;
  peer_dm.peer_identity_value = "account:bob";
  CallParticipant bob;
  bob.identity = "account:bob";
  bob.state = CallParticipantState::Joined;
  EXPECT_TRUE(ThreadMatchesActiveCall(peer_dm, session, {bob}));

  bob.state = CallParticipantState::Ringing;
  EXPECT_FALSE(ThreadMatchesActiveCall(peer_dm, session, {bob}));

  Thread stranger;
  stranger.id = "t-x";
  stranger.kind = ThreadKind::Direct;
  stranger.peer_identity_value = "account:carol";
  bob.state = CallParticipantState::Joined;
  EXPECT_FALSE(ThreadMatchesActiveCall(stranger, session, {bob}));
}

TEST(CallSessionLogicTest, MatchesGroupOrigin) {
  CallSession session;
  session.call_id = "call:1";
  session.origin_group_id = "group:1";

  Thread group;
  group.id = "t-g";
  group.kind = ThreadKind::Group;
  group.group_id = "group:1";
  EXPECT_TRUE(ThreadMatchesActiveCall(group, session, {}));
}

// V021 / V050: a join is stamped after every join the device holds, so "joined first" is never a tie of one millisecond
// (the inviter's own start and the first accept on a fast device), broken by the lower identity.
TEST(CallSessionLogicTest, AJoinIsStampedAfterEveryJoinHeld) {
  EXPECT_EQ(CallSessionLogic::NextJoinStamp(1000, {}), 1000);
  EXPECT_EQ(CallSessionLogic::NextJoinStamp(1000, {std::nullopt, 400, 900}), 1000) << "the clock is past them all";
  EXPECT_EQ(CallSessionLogic::NextJoinStamp(1000, {1000}), 1001) << "the inviter's own stamp, in the same millisecond";
  EXPECT_EQ(CallSessionLogic::NextJoinStamp(1000, {1000, 1001}), 1002) << "two joins in that millisecond already";
  EXPECT_EQ(CallSessionLogic::NextJoinStamp(1000, {1005}), 1006) << "a stamp ahead of this clock (the roster's)";
}

} // namespace
} // namespace pbr
