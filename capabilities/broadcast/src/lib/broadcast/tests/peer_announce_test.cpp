#include "lib/broadcast/PeerAnnounceCodec.h"
#include "lib/broadcast/PeerAnnounceFeed.h"
#include "lib/broadcast/AnnounceOverlayReply.h"
#include "lib/broadcast/AnnounceNotificationInbox.h"
#include "lib/broadcast/PeerAnnounceKeyResolve.h"
#include "lib/broadcast/PeerAnnouncePublisher.h"
#include "lib/broadcast/PeerAnnounceRpcCodec.h"

#include "core/crypto/CryptoUtil.h"
#include "core/crypto/MlDsa.h"
#include "crypto/PeerId.h"

#include "core/people/types/DirectoryJson.h"
#include "common/chat/ThreadChannel.h"

#include <gtest/gtest.h>
#include <map>
#include <variant>

#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {
namespace {

PeerAnnounceTip SampleTip(const std::string& topic_id) {
  PeerAnnounceTip tip;
  tip.peer_id = "12D3KooWPublisherTest";
  tip.topic_id = topic_id;
  tip.program_id = "show-1";
  tip.state = PeerAnnounceState::Live;
  tip.seq = 1;
  tip.epoch = 0;
  tip.created_at_ms = 1'700'000'000'000;
  tip.join_handle = "session-abc";
  tip.body = "live";
  return tip;
}

} // namespace

TEST(PeerAnnounceTest, TopicIdIsStableAndPeerScoped) {
  auto a = MakePeerAnnounceTopicId("peer-a", "live");
  auto b = MakePeerAnnounceTopicId("peer-a", "live");
  auto c = MakePeerAnnounceTopicId("peer-b", "live");
  auto d = MakePeerAnnounceTopicId("peer-a", "other");
  ASSERT_TRUE(a);
  ASSERT_TRUE(b);
  ASSERT_TRUE(c);
  ASSERT_TRUE(d);
  EXPECT_EQ(*a, *b);
  EXPECT_NE(*a, *c);
  EXPECT_NE(*a, *d);
  EXPECT_EQ(a->size(), 64u);
}

TEST(PeerAnnounceTest, SignVerifyAndJsonRoundTrip) {
  auto keys = MlDsa::GenerateKeyPair();
  ASSERT_TRUE(keys);
  auto topic = MakePeerAnnounceTopicId("12D3KooWPublisherTest", "live");
  ASSERT_TRUE(topic);
  auto tip = SampleTip(*topic);
  auto signed_tip = SignPeerAnnounceTip(tip, keys->secret_key);
  ASSERT_TRUE(signed_tip) << signed_tip.error().message;
  ASSERT_TRUE(VerifyPeerAnnounceTip(*signed_tip, keys->public_key));

  auto json = EncodePeerAnnounceTipJson(*signed_tip);
  ASSERT_TRUE(json);
  auto decoded = DecodePeerAnnounceTipJson(*json);
  ASSERT_TRUE(decoded) << decoded.error().message;
  EXPECT_EQ(decoded->peer_id, signed_tip->peer_id);
  EXPECT_EQ(decoded->signature_b64, signed_tip->signature_b64);
  ASSERT_TRUE(VerifyPeerAnnounceTip(*decoded, keys->public_key));
}

TEST(PeerAnnounceTest, FeedRejectsStaleAndBadSignature) {
  auto keys = MlDsa::GenerateKeyPair();
  ASSERT_TRUE(keys);
  auto topic = MakePeerAnnounceTopicId("12D3KooWPublisherTest", "live");
  ASSERT_TRUE(topic);

  PeerAnnounceFeed feed(keys->public_key);
  auto tip1 = SampleTip(*topic);
  tip1.seq = 1;
  auto signed1 = SignPeerAnnounceTip(tip1, keys->secret_key);
  ASSERT_TRUE(signed1);
  ASSERT_TRUE(feed.Ingest(*signed1));

  auto tip0 = SampleTip(*topic);
  tip0.seq = 0;
  auto signed0 = SignPeerAnnounceTip(tip0, keys->secret_key);
  ASSERT_TRUE(signed0);
  EXPECT_FALSE(feed.Ingest(*signed0));

  auto other = MlDsa::GenerateKeyPair();
  ASSERT_TRUE(other);
  auto tip2 = SampleTip(*topic);
  tip2.seq = 2;
  auto forged = SignPeerAnnounceTip(tip2, other->secret_key);
  ASSERT_TRUE(forged);
  EXPECT_FALSE(feed.Ingest(*forged));

  auto signed2 = SignPeerAnnounceTip(tip2, keys->secret_key);
  ASSERT_TRUE(signed2);
  ASSERT_TRUE(feed.Ingest(*signed2));
  auto latest = feed.Latest("12D3KooWPublisherTest", *topic, "show-1");
  ASSERT_TRUE(latest);
  EXPECT_EQ(latest->seq, 2u);
}

TEST(PeerAnnounceTest, HeartbeatMinInterval) {
  EXPECT_TRUE(PeerAnnounceHeartbeatDue(0, 100));
  EXPECT_FALSE(PeerAnnounceHeartbeatDue(1'000, 1'000 + kPeerAnnounceLiveHeartbeatMinIntervalMs - 1));
  EXPECT_TRUE(PeerAnnounceHeartbeatDue(1'000, 1'000 + kPeerAnnounceLiveHeartbeatMinIntervalMs));
  EXPECT_EQ(PeerAnnounceNextHeartbeatAtMs(1'000, 0.0), 1'000 + kPeerAnnounceLiveHeartbeatMinIntervalMs);
  EXPECT_EQ(PeerAnnounceNextHeartbeatAtMs(1'000, 1.0), 1'000 + kPeerAnnounceLiveHeartbeatMaxIntervalMs);
}

TEST(PeerAnnounceTest, PublisherLocalFeedAndHeartbeat) {
  auto keys = MlDsa::GenerateKeyPair();
  ASSERT_TRUE(keys);
  auto topic = MakePeerAnnounceTopicId("12D3KooWPublisherTest", "live");
  ASSERT_TRUE(topic);

  PeerAnnounceFeed feed(keys->public_key);
  PeerAnnouncePublisher publisher("12D3KooWPublisherTest", keys->secret_key, &feed);

  PeerAnnouncePublisher::Draft go_live;
  go_live.topic_id = *topic;
  go_live.program_id = "show-1";
  go_live.state = PeerAnnounceState::Live;
  go_live.join_handle = "session-abc";
  go_live.body = "Now live";
  auto tip = publisher.Publish(go_live, 1'000);
  ASSERT_TRUE(tip) << tip.error().message;
  EXPECT_EQ(tip->seq, 1u);
  EXPECT_EQ(tip->body, "Now live");
  ASSERT_TRUE(feed.Latest("12D3KooWPublisherTest", *topic, "show-1"));

  auto too_soon = publisher.MaybeEmitHeartbeat(1'000 + 1'000);
  ASSERT_TRUE(too_soon);
  EXPECT_FALSE(too_soon->has_value());

  auto hb = publisher.MaybeEmitHeartbeat(1'000 + kPeerAnnounceLiveHeartbeatMinIntervalMs);
  ASSERT_TRUE(hb) << hb.error().message;
  ASSERT_TRUE(hb->has_value());
  EXPECT_EQ((*hb)->seq, 2u);
  EXPECT_TRUE((*hb)->body.empty());
  EXPECT_EQ((*hb)->state, PeerAnnounceState::Live);

  PeerAnnouncePublisher::Draft end;
  end.topic_id = *topic;
  end.program_id = "show-1";
  end.state = PeerAnnounceState::Ended;
  end.content_id_hex = "abcd";
  auto ended = publisher.Publish(end, 1'000 + 2 * kPeerAnnounceLiveHeartbeatMinIntervalMs);
  ASSERT_TRUE(ended);
  EXPECT_EQ(ended->state, PeerAnnounceState::Ended);

  auto no_hb = publisher.MaybeEmitHeartbeat(1'000 + 10 * kPeerAnnounceLiveHeartbeatMinIntervalMs);
  ASSERT_TRUE(no_hb);
  EXPECT_FALSE(no_hb->has_value());
}

TEST(PeerAnnounceTest, RpcTipPushAckRoundTrip) {
  auto keys = MlDsa::GenerateKeyPair();
  ASSERT_TRUE(keys);
  auto topic = MakePeerAnnounceTopicId("12D3KooWPublisherTest", "live");
  ASSERT_TRUE(topic);
  auto tip = SampleTip(*topic);
  auto signed_tip = SignPeerAnnounceTip(tip, keys->secret_key);
  ASSERT_TRUE(signed_tip);

  auto push_json = EncodePeerAnnounceTipPush(*signed_tip);
  ASSERT_TRUE(push_json);
  auto decoded = DecodePeerAnnounceRpcJson(*push_json);
  ASSERT_TRUE(decoded) << decoded.error().message;
  ASSERT_TRUE(std::holds_alternative<PeerAnnounceTipPush>(*decoded));
  EXPECT_EQ(std::get<PeerAnnounceTipPush>(*decoded).tip.signature_b64, signed_tip->signature_b64);

  PeerAnnounceTipAck ack;
  ack.ok = true;
  ack.seq = signed_tip->seq;
  ack.epoch = signed_tip->epoch;
  auto ack_json = EncodePeerAnnounceTipAck(ack);
  ASSERT_TRUE(ack_json);
  auto decoded_ack = DecodePeerAnnounceRpcJson(*ack_json);
  ASSERT_TRUE(decoded_ack);
  ASSERT_TRUE(std::holds_alternative<PeerAnnounceTipAck>(*decoded_ack));
  EXPECT_TRUE(std::get<PeerAnnounceTipAck>(*decoded_ack).ok);
  EXPECT_STREQ(kRpcPeerAnnounceProtocolId, "/pp/rpc/peer-announce/1.0.0");
}

/** Stored signing keys (base64) by identity kind and value. */
using StoredKeys = std::map<std::pair<std::string, std::string>, std::string>;

StoredSigningKeyLookup Lookup(const StoredKeys& keys) {
  return [&keys](const std::string& kind, const std::string& value) -> std::optional<std::string> {
    const auto it = keys.find({kind, value});
    if (it == keys.end()) {
      return std::nullopt;
    }
    return it->second;
  };
}

const std::string kPeerIdKind = ContactIdKindToString(mesh::ContactIdKind::PeerId);

TEST(PeerAnnounceKeyResolveTest, PrefersLocalDeviceKey) {
  auto keys = MlDsa::GenerateKeyPair();
  ASSERT_TRUE(keys);
  auto peer_id = pp::crypto::PeerIdFromMlDsaPublicKey(keys->public_key);
  ASSERT_TRUE(peer_id);

  const StoredKeys stored;
  auto resolved = ResolvePeerAnnouncePublisherKey(*peer_id, *peer_id, keys->public_key, Lookup(stored));
  ASSERT_TRUE(resolved);
  EXPECT_EQ(*resolved, keys->public_key);
}

TEST(PeerAnnounceKeyResolveTest, ResolvesPeerIdStoreAndRejectsAccountKind) {
  auto keys = MlDsa::GenerateKeyPair();
  ASSERT_TRUE(keys);
  auto peer_id = pp::crypto::PeerIdFromMlDsaPublicKey(keys->public_key);
  ASSERT_TRUE(peer_id);

  const StoredKeys stored{{{kPeerIdKind, *peer_id}, Base64Encode(keys->public_key)}};
  auto resolved = ResolvePeerAnnouncePublisherKey(*peer_id, "other-local", {}, Lookup(stored));
  ASSERT_TRUE(resolved);
  EXPECT_EQ(*resolved, keys->public_key);

  const StoredKeys account_only{
      {{ContactIdKindToString(mesh::ContactIdKind::Account), *peer_id}, Base64Encode(keys->public_key)}};
  EXPECT_FALSE(ResolvePeerAnnouncePublisherKey(*peer_id, "other-local", {}, Lookup(account_only)));
  EXPECT_FALSE(ResolvePeerAnnouncePublisherKey(*peer_id, "other-local", {}, nullptr));
}

TEST(PeerAnnounceKeyResolveTest, RejectsPeerIdBindMismatch) {
  auto keys = MlDsa::GenerateKeyPair();
  ASSERT_TRUE(keys);
  auto peer_id = pp::crypto::PeerIdFromMlDsaPublicKey(keys->public_key);
  ASSERT_TRUE(peer_id);

  const StoredKeys stored{{{kPeerIdKind, "not-the-derived-peer-id"}, Base64Encode(keys->public_key)}};
  EXPECT_FALSE(ResolvePeerAnnouncePublisherKey("not-the-derived-peer-id", "other-local", {}, Lookup(stored)));
  EXPECT_FALSE(ResolvePeerAnnouncePublisherKey(*peer_id, "other-local", {}, Lookup(stored)));
}

TEST(AnnounceDmReplyTest, PrefersAccountThreadWhenContactKnown) {
  auto plan = PlanAnnounceDmReply("12D3KooWPublisher", "c1", "account:alice", "Alice");
  ASSERT_TRUE(plan) << plan.error().message;
  EXPECT_EQ(plan->target.peer_identity_kind, ContactIdKindToString(mesh::ContactIdKind::Account));
  EXPECT_EQ(plan->target.peer_identity_value, "account:alice");
  EXPECT_EQ(plan->target.channel, ThreadChannel::E2ePublic);
  EXPECT_EQ(plan->contact_id, "c1");
  EXPECT_EQ(plan->thread_title, "Alice");
}

TEST(AnnounceDmReplyTest, FallsBackToPeerIdThread) {
  auto plan = PlanAnnounceDmReply("12D3KooWPublisher", "", "", "");
  ASSERT_TRUE(plan) << plan.error().message;
  EXPECT_EQ(plan->target.peer_identity_kind, ContactIdKindToString(mesh::ContactIdKind::PeerId));
  EXPECT_EQ(plan->target.peer_identity_value, "12D3KooWPublisher");
  EXPECT_EQ(plan->thread_title, "12D3KooWPublisher");
}

TEST(AnnounceDmReplyTest, RejectsEmptyPeerId) {
  auto plan = PlanAnnounceDmReply("", "c1", "account:alice", "Alice");
  EXPECT_FALSE(plan);
}

TEST(PeerAnnounceHopPeerIdTest, JsonAndSignRoundTripWithHop) {
  auto keys = MlDsa::GenerateKeyPair();
  ASSERT_TRUE(keys);
  auto tip = SampleTip("topic-hop");
  tip.hop_peer_id = "12D3KooWMediaHop";
  auto signed_tip = SignPeerAnnounceTip(tip, keys->secret_key);
  ASSERT_TRUE(signed_tip) << signed_tip.error().message;
  ASSERT_TRUE(VerifyPeerAnnounceTip(*signed_tip, keys->public_key));

  auto json = EncodePeerAnnounceTipJson(*signed_tip);
  ASSERT_TRUE(json);
  auto decoded = DecodePeerAnnounceTipJson(*json);
  ASSERT_TRUE(decoded) << decoded.error().message;
  EXPECT_EQ(decoded->hop_peer_id, "12D3KooWMediaHop");
  ASSERT_TRUE(VerifyPeerAnnounceTip(*decoded, keys->public_key));
}

// Every field is signed, an empty one as empty (SIGNED_FORMATS § 2.9): a hop added to a tip signed without one does
// not verify.
TEST(PeerAnnounceHopPeerIdTest, AnEmptyHopIsSignedAsEmpty) {
  auto keys = MlDsa::GenerateKeyPair();
  ASSERT_TRUE(keys);
  auto tip = SampleTip("topic-hop");
  tip.hop_peer_id.clear();
  auto signed_tip = SignPeerAnnounceTip(tip, keys->secret_key);
  ASSERT_TRUE(signed_tip) << signed_tip.error().message;
  ASSERT_TRUE(VerifyPeerAnnounceTip(*signed_tip, keys->public_key));
  signed_tip->hop_peer_id = "12D3KooWInserted";
  EXPECT_EQ(ReceivePeerAnnounceTip(*signed_tip, keys->public_key).verdict, SignedVerdict::Forged);
}

TEST(PeerAnnounceKindTest, LiveChatJsonAndSignRoundTripAdditive) {
  auto keys = MlDsa::GenerateKeyPair();
  ASSERT_TRUE(keys);
  auto topic = MakePeerAnnounceTopicId("12D3KooWPublisherTest", "live");
  ASSERT_TRUE(topic);
  auto tip = SampleTip(*topic);
  tip.kind = kPeerAnnounceKindLiveChat;
  tip.viewer_peer_id = "12D3KooWViewer";
  tip.viewer_msg_id = "msg-1";
  tip.body = "hello overlay";
  auto signed_tip = SignPeerAnnounceTip(tip, keys->secret_key);
  ASSERT_TRUE(signed_tip) << signed_tip.error().message;
  ASSERT_TRUE(VerifyPeerAnnounceTip(*signed_tip, keys->public_key));
  auto json = EncodePeerAnnounceTipJson(*signed_tip);
  ASSERT_TRUE(json);
  auto decoded = DecodePeerAnnounceTipJson(*json);
  ASSERT_TRUE(decoded) << decoded.error().message;
  EXPECT_EQ(decoded->kind, kPeerAnnounceKindLiveChat);
  EXPECT_EQ(decoded->viewer_peer_id, "12D3KooWViewer");
  EXPECT_EQ(decoded->viewer_msg_id, "msg-1");
  ASSERT_TRUE(VerifyPeerAnnounceTip(*decoded, keys->public_key));
}

TEST(PeerAnnounceKindTest, AnEmptyKindIsSignedAsEmpty) {
  auto keys = MlDsa::GenerateKeyPair();
  ASSERT_TRUE(keys);
  auto tip = SampleTip("topic");
  tip.kind.clear();
  tip.viewer_peer_id.clear();
  tip.viewer_msg_id.clear();
  auto signed_tip = SignPeerAnnounceTip(tip, keys->secret_key);
  ASSERT_TRUE(signed_tip) << signed_tip.error().message;
  for (std::string PeerAnnounceTip::* field :
       {&PeerAnnounceTip::kind, &PeerAnnounceTip::viewer_peer_id, &PeerAnnounceTip::viewer_msg_id}) {
    PeerAnnounceTip changed = *signed_tip;
    changed.*field = "x";
    EXPECT_EQ(ReceivePeerAnnounceTip(changed, keys->public_key).verdict, SignedVerdict::Forged);
  }
}

TEST(PeerAnnounceFeedKindTest, LiveChatDoesNotClobberProgramLatest) {
  auto keys = MlDsa::GenerateKeyPair();
  ASSERT_TRUE(keys);
  auto topic = MakePeerAnnounceTopicId("12D3KooWPublisherTest", "live");
  ASSERT_TRUE(topic);
  PeerAnnounceFeed feed(keys->public_key);

  auto program = SampleTip(*topic);
  program.seq = 1;
  program.state = PeerAnnounceState::Live;
  program.join_handle = "session-1";
  auto signed_program = SignPeerAnnounceTip(program, keys->secret_key);
  ASSERT_TRUE(signed_program);
  ASSERT_TRUE(feed.Ingest(*signed_program));

  auto chat = SampleTip(*topic);
  chat.seq = 2;
  chat.kind = kPeerAnnounceKindLiveChat;
  chat.viewer_peer_id = "viewer";
  chat.viewer_msg_id = "m1";
  chat.body = "hi";
  auto signed_chat = SignPeerAnnounceTip(chat, keys->secret_key);
  ASSERT_TRUE(signed_chat);
  ASSERT_TRUE(feed.Ingest(*signed_chat));

  auto latest = feed.Latest(program.peer_id, *topic, program.program_id);
  ASSERT_TRUE(latest);
  EXPECT_TRUE(TipIsProgramKind(*latest));
  EXPECT_EQ(latest->join_handle, "session-1");
  EXPECT_EQ(feed.ListLiveChat(program.peer_id, *topic, program.program_id).size(), 1u);
}

TEST(AnnounceOverlayReplyTest, PlansEncodesAndBuildsLiveChatDraft) {
  auto plan =
      PlanAnnounceOverlayReply("12D3KooWPublisher", "c1", "account:alice", "Alice", "session-1", "hello", "vm-1");
  ASSERT_TRUE(plan) << plan.error().message;
  EXPECT_EQ(plan->join_handle, "session-1");
  auto decoded = DecodeAnnounceOverlayReplyBody(plan->message_body);
  ASSERT_TRUE(decoded) << decoded.error().message;
  EXPECT_EQ(decoded->text, "hello");

  EXPECT_TRUE(AnnounceOverlayViewerAllowed(0, 1000));
  EXPECT_FALSE(AnnounceOverlayViewerAllowed(1000, 1000 + kAnnounceOverlayViewerMinIntervalMs - 1));
  EXPECT_TRUE(AnnounceOverlayPublisherAllowed(0, 0, 1000));
  EXPECT_FALSE(
      AnnounceOverlayPublisherAllowed(static_cast<int>(kAnnounceOverlayPublisherMaxPerMinute), 1000, 1000 + 10));

  auto draft = MakeLiveChatAnnounceDraft("topic", "show", "session-1", "viewer-peer", *decoded);
  ASSERT_TRUE(draft) << draft.error().message;
  EXPECT_EQ(draft->kind, kPeerAnnounceKindLiveChat);
  EXPECT_EQ(draft->viewer_msg_id, "vm-1");
  EXPECT_EQ(draft->body, "hello");
}

TEST(AnnounceNotificationInboxTest, UpsertsProgramTipsAndLiveBanner) {
  AnnounceNotificationInbox inbox;
  PeerAnnounceTip tip;
  tip.peer_id = "pub";
  tip.topic_id = "topic";
  tip.program_id = "show";
  tip.state = PeerAnnounceState::Live;
  tip.seq = 1;
  tip.join_handle = "s1";
  EXPECT_TRUE(inbox.UpsertFromTip(tip, 10));
  EXPECT_EQ(inbox.ListActive().size(), 1u);
  EXPECT_EQ(inbox.ListLiveBanners().size(), 1u);

  tip.kind = kPeerAnnounceKindLiveChat;
  tip.viewer_msg_id = "m";
  tip.seq = 2;
  EXPECT_FALSE(inbox.UpsertFromTip(tip, 20));

  tip.kind.clear();
  tip.viewer_msg_id.clear();
  tip.seq = 3;
  tip.body = "still live";
  EXPECT_TRUE(inbox.UpsertFromTip(tip, 30));
  const auto key = AnnounceNotificationInbox::MakeKey(tip);
  EXPECT_TRUE(inbox.DismissBanner(key));
  EXPECT_TRUE(inbox.ListLiveBanners().empty());
  EXPECT_FALSE(inbox.ListActive().empty());
}

TEST(PeerAnnounceL1HopPeerIdsTest, JsonAndSignRoundTripAdditive) {
  auto keys = MlDsa::GenerateKeyPair();
  ASSERT_TRUE(keys);
  auto tip = SampleTip("topic-l1");
  tip.hop_peer_id = "12D3KooWL1a";
  tip.l1_hop_peer_ids = {"12D3KooWL1a", "12D3KooWL1b"};
  auto signed_tip = SignPeerAnnounceTip(tip, keys->secret_key);
  ASSERT_TRUE(signed_tip) << signed_tip.error().message;
  ASSERT_TRUE(VerifyPeerAnnounceTip(*signed_tip, keys->public_key));

  auto json = EncodePeerAnnounceTipJson(*signed_tip);
  ASSERT_TRUE(json);
  auto decoded = DecodePeerAnnounceTipJson(*json);
  ASSERT_TRUE(decoded) << decoded.error().message;
  EXPECT_EQ(decoded->hop_peer_id, "12D3KooWL1a");
  ASSERT_EQ(decoded->l1_hop_peer_ids.size(), 2u);
  EXPECT_EQ(decoded->l1_hop_peer_ids[0], "12D3KooWL1a");
  EXPECT_EQ(decoded->l1_hop_peer_ids[1], "12D3KooWL1b");
  ASSERT_TRUE(VerifyPeerAnnounceTip(*decoded, keys->public_key));

  decoded->l1_hop_peer_ids.pop_back();
  EXPECT_EQ(ReceivePeerAnnounceTip(*decoded, keys->public_key).verdict, SignedVerdict::Forged)
      << "the list is signed as listed";
}

// B009: the levels a program publishes travel in the tip and are signed — a viewer trusts them.
TEST(PeerAnnounceVideoLevelsTest, JsonRoundTripAndSigned) {
  auto keys = MlDsa::GenerateKeyPair();
  ASSERT_TRUE(keys);
  auto tip = SampleTip("topic-levels");
  tip.video_levels = {1, 2};
  auto signed_tip = SignPeerAnnounceTip(tip, keys->secret_key);
  ASSERT_TRUE(signed_tip) << signed_tip.error().message;

  auto json = EncodePeerAnnounceTipJson(*signed_tip);
  ASSERT_TRUE(json);
  auto decoded = DecodePeerAnnounceTipJson(*json);
  ASSERT_TRUE(decoded) << decoded.error().message;
  EXPECT_EQ(decoded->video_levels, (std::vector<int>{1, 2}));
  ASSERT_TRUE(VerifyPeerAnnounceTip(*decoded, keys->public_key));

  decoded->video_levels = {2};
  EXPECT_FALSE(VerifyPeerAnnounceTip(*decoded, keys->public_key)) << "levels are covered by the signature";
}

// A tip's levels feed VideoChannel(level): values outside 1..15 would wrap into unannounced channels. Every level is
// signed, so a decoder cannot drop one: a tip with any other value is malformed.
TEST(PeerAnnounceVideoLevelsTest, DecodeRefusesALevelOutsideOneToFifteen) {
  auto tip = SampleTip("topic-levels");
  tip.video_levels = {1, 2};
  auto json = EncodePeerAnnounceTipJson(tip);
  ASSERT_TRUE(json);
  const auto at = json->find("[1,2]");
  ASSERT_NE(at, std::string::npos) << *json;
  for (const char* bad : {"[1,300]", "[-1]", "[0]", "[16]", "[4294967297]", "[\"1\"]", "7"}) {
    std::string text = *json;
    text.replace(at, 5, bad);
    EXPECT_FALSE(DecodePeerAnnounceTipJson(text)) << bad;
  }
  tip.video_levels = {16};
  EXPECT_FALSE(PeerAnnounceTipSignBytes(tip)) << "nor is one signed";
}

} // namespace pbr
