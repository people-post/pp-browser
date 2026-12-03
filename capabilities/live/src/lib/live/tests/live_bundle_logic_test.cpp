#include "lib/live/LiveBundleLogic.h"
#include "lib/live/LivePairSessionLogic.h"

#include <gtest/gtest.h>

#include <utility>

namespace pbr {
namespace {

TEST(LiveBundleLogicTest, InboundHelloYieldsWhenOutboundLosesGlare) {
  LiveInboundHelloContext ctx;
  ctx.phase = LiveBundlePhase::OutboundHello;
  ctx.has_outbound_control = true;
  ctx.offerer = true;
  ctx.local_wins_glare = false;
  EXPECT_EQ(DecideLiveInboundHello(ctx), LiveInboundHelloDecision::AcceptAndYield);
}

TEST(LiveBundleLogicTest, InboundHelloYieldsWhenLoserOutboundNotBoundYet) {
  LiveInboundHelloContext ctx;
  ctx.phase = LiveBundlePhase::OutboundHello;
  ctx.has_outbound_control = false;
  ctx.offerer = true;
  ctx.local_wins_glare = false;
  EXPECT_EQ(DecideLiveInboundHello(ctx), LiveInboundHelloDecision::AcceptAndYield);
}

TEST(LiveBundleLogicTest, InboundHelloRejectsGlareWhenOutboundWins) {
  LiveInboundHelloContext ctx;
  ctx.phase = LiveBundlePhase::OutboundHello;
  ctx.has_outbound_control = true;
  ctx.offerer = true;
  ctx.local_wins_glare = true;
  EXPECT_EQ(DecideLiveInboundHello(ctx), LiveInboundHelloDecision::RejectGlare);
}

// Simultaneous open over one link: both sides are in OutboundHello and receive the other's
// hello. Exactly one must RejectGlare and the other AcceptAndYield — for every role pairing and
// PeerId order. Dogfood / hard-lab COLD-DIRTY: offerer with the lower PeerId + answerer both
// yielded, both bundles closed "peer_close", both sides ConnectFailed.
TEST(LiveBundleLogicTest, SimultaneousOpenHasExactlyOneWinner) {
  const std::pair<const char*, const char*> ids[] = {{"QmA", "QmB"}, {"QmB", "QmA"}};
  for (const auto& [a_id, b_id] : ids) {
    for (const bool a_offerer : {true, false}) {
      for (const bool b_offerer : {true, false}) {
        auto decide = [](bool local_offerer, bool remote_offerer, const char* local, const char* remote) {
          LiveInboundHelloContext ctx;
          ctx.phase = LiveBundlePhase::OutboundHello;
          ctx.has_outbound_control = true;
          ctx.offerer = local_offerer;
          ctx.local_wins_glare = LocalWinsPairGlareForRoles(local_offerer, remote_offerer, local, remote);
          return DecideLiveInboundHello(ctx);
        };
        const auto a = decide(a_offerer, b_offerer, a_id, b_id);
        const auto b = decide(b_offerer, a_offerer, b_id, a_id);
        const int rejects = (a == LiveInboundHelloDecision::RejectGlare) + (b == LiveInboundHelloDecision::RejectGlare);
        const int yields =
            (a == LiveInboundHelloDecision::AcceptAndYield) + (b == LiveInboundHelloDecision::AcceptAndYield);
        EXPECT_EQ(rejects, 1) << "a=" << a_id << (a_offerer ? "/offerer" : "/answerer") << " b=" << b_id
                              << (b_offerer ? "/offerer" : "/answerer");
        EXPECT_EQ(yields, 1);
      }
    }
  }
}

TEST(LiveBundleLogicTest, OffererBeatsAnswererRegardlessOfPeerId) {
  EXPECT_TRUE(LocalWinsPairGlareForRoles(true, false, "QmA", "QmB"));
  EXPECT_FALSE(LocalWinsPairGlareForRoles(false, true, "QmB", "QmA"));
  // Same role (e.g. both retried as offerer): PeerId order.
  EXPECT_TRUE(LocalWinsPairGlareForRoles(true, true, "QmB", "QmA"));
  EXPECT_FALSE(LocalWinsPairGlareForRoles(true, true, "QmA", "QmB"));
}

TEST(LiveBundleLogicTest, InboundHelloBusyWhenMediaReadyOrOtherBundle) {
  LiveInboundHelloContext ctx;
  ctx.phase = LiveBundlePhase::MediaReady;
  EXPECT_EQ(DecideLiveInboundHello(ctx), LiveInboundHelloDecision::RejectBusy);

  ctx.phase = LiveBundlePhase::Idle;
  ctx.other_bundle_busy = true;
  EXPECT_EQ(DecideLiveInboundHello(ctx), LiveInboundHelloDecision::RejectBusy);
}

TEST(LiveBundleLogicTest, HelloAckIgnoresStaleAfterYield) {
  LiveHelloAckContext ctx;
  ctx.phase = LiveBundlePhase::InboundHello;
  ctx.ack_ok = false;
  ctx.from_outbound_control = true;
  ctx.offerer = true;
  ctx.local_wins_glare = false;
  EXPECT_EQ(DecideLiveHelloAck(ctx), LiveHelloAckDecision::IgnoreStale);
}

TEST(LiveBundleLogicTest, HelloAckProceedsOnOutboundOk) {
  LiveHelloAckContext ctx;
  ctx.phase = LiveBundlePhase::OutboundHello;
  ctx.ack_ok = true;
  ctx.from_outbound_control = true;
  EXPECT_EQ(DecideLiveHelloAck(ctx), LiveHelloAckDecision::ProceedToMedia);
}

TEST(LiveBundleLogicTest, HelloAckYieldsOutboundOnOffererNack) {
  LiveHelloAckContext ctx;
  ctx.phase = LiveBundlePhase::OutboundHello;
  ctx.ack_ok = false;
  ctx.from_outbound_control = true;
  ctx.offerer = true;
  ctx.local_wins_glare = true; // even if local thought it won, yield for dual-dial recovery
  EXPECT_EQ(DecideLiveHelloAck(ctx), LiveHelloAckDecision::YieldOutbound);
}

// A closed channel is routed by the path that held it first: a placeholder's carries no call, a
// candidate's abandons the migration, a retiring one's is expected, a standby's loses the standby only.
TEST(LiveChannelCloseTest, TheClosedChannelsPathDecidesFirst) {
  LiveChannelCloseInput in;
  in.phase = LiveBundlePhase::MediaReady;
  in.remote_terminal = true;
  in.slot = LivePathSlot::Candidate;
  EXPECT_EQ(RouteLiveChannelClose(in), LiveChannelCloseAction::AbandonCandidate);
  in.slot = LivePathSlot::Retiring;
  EXPECT_EQ(RouteLiveChannelClose(in), LiveChannelCloseAction::DropRetiring);
  in.slot = LivePathSlot::Standby;
  EXPECT_EQ(RouteLiveChannelClose(in), LiveChannelCloseAction::DropStandby);
  in.placeholder = true;
  in.phase = LiveBundlePhase::Idle;
  for (const auto slot : {LivePathSlot::Active, LivePathSlot::Candidate}) {
    in.slot = slot;
    EXPECT_EQ(RouteLiveChannelClose(in), LiveChannelCloseAction::DropPlaceholder)
        << "a placeholder's channel ended before hello / migrate";
  }
}

// K014: a live call's active path closing under it goes to the active-close rules (a lost path),
// whoever closed it and whichever channel — unless this end is ending the leg.
TEST(LiveChannelCloseTest, ALiveSessionsActivePathClosingIsItsOwnCase) {
  LiveChannelCloseInput in;
  in.phase = LiveBundlePhase::MediaReady;
  for (const auto role : {LiveChannelRole::OutboundControl, LiveChannelRole::InboundControl, LiveChannelRole::Media}) {
    for (const bool remote : {true, false}) {
      in.role = role;
      in.remote_terminal = remote;
      EXPECT_EQ(RouteLiveChannelClose(in), LiveChannelCloseAction::ActivePathClosed);
    }
  }
  in.local_cancel = true;
  EXPECT_EQ(RouteLiveChannelClose(in), LiveChannelCloseAction::TearDownQuietly);
}

// A connecting leg: any channel closing fails it — reported only when the peer closed it; a dual-dial
// inbound that goes while our outbound wins glare drops that slot only.
TEST(LiveChannelCloseTest, AConnectingLinkFailsOnAnyCloseAndReportsThePeers) {
  LiveChannelCloseInput in;
  in.phase = LiveBundlePhase::OutboundHello;
  in.role = LiveChannelRole::InboundControl;
  in.remote_terminal = true;
  EXPECT_EQ(RouteLiveChannelClose(in), LiveChannelCloseAction::DropInboundControl);
  for (const auto phase :
       {LiveBundlePhase::OutboundHello, LiveBundlePhase::InboundHello, LiveBundlePhase::AwaitingMedia}) {
    for (const auto role : {LiveChannelRole::OutboundControl, LiveChannelRole::Media}) {
      in.phase = phase;
      in.role = role;
      in.remote_terminal = true;
      EXPECT_EQ(RouteLiveChannelClose(in), LiveChannelCloseAction::TearDownReported);
      in.remote_terminal = false;
      EXPECT_EQ(RouteLiveChannelClose(in), LiveChannelCloseAction::TearDownQuietly);
    }
  }
  in.remote_terminal = true;
  in.local_cancel = true;
  EXPECT_EQ(RouteLiveChannelClose(in), LiveChannelCloseAction::TearDownQuietly) << "this end cancelled";
  in.local_cancel = false;
  in.phase = LiveBundlePhase::Closing;
  EXPECT_EQ(RouteLiveChannelClose(in), LiveChannelCloseAction::TearDownQuietly);
  in.phase = LiveBundlePhase::Idle;
  EXPECT_EQ(RouteLiveChannelClose(in), LiveChannelCloseAction::Ignore);
}

TEST(LiveBundleLogicTest, PhaseMapsMatchSessionVocabulary) {
  EXPECT_EQ(LiveBundlePhaseToSessionPhase(LiveBundlePhase::OutboundHello), LivePairSessionPhase::HelloOutbound);
  EXPECT_EQ(LiveBundlePhaseToSessionPhase(LiveBundlePhase::MediaReady), LivePairSessionPhase::MediaReady);
  EXPECT_EQ(LiveBundlePhaseToLinkPhase(LiveBundlePhase::AwaitingMedia), LiveLinkPhase::AwaitingMedia);
  EXPECT_TRUE(LocalWinsPairGlare("b", "a"));
}

// k3: overlapping paths can deliver a frame twice; the receiver keeps the first copy only.
TEST(LiveSeqWindowTest, DropsDuplicatesAcrossReorderingAndRestarts) {
  LiveSeqWindow window;
  EXPECT_TRUE(window.Accept(10));
  EXPECT_FALSE(window.Accept(10)) << "same frame on the other path";
  EXPECT_TRUE(window.Accept(12));
  EXPECT_TRUE(window.Accept(11)) << "late but new";
  EXPECT_FALSE(window.Accept(11));
  EXPECT_TRUE(window.Accept(12 + LiveSeqWindow::kWindow - 1));
  EXPECT_FALSE(window.Accept(12)) << "still inside the window";
  EXPECT_TRUE(window.Accept(5000));
  EXPECT_TRUE(window.Accept(1)) << "far behind: the sender restarted its seq";
  EXPECT_FALSE(window.Accept(1));
  EXPECT_TRUE(window.Accept(2));
}

// k4: with nothing to fail over to, a lost link or 3 s of silence from a heartbeating peer is a
// lost path (Reconnecting…). The peer's app died: its link can stay "connected" for most of a minute.
TEST(LiveFailoverTest, ASilentPathWithNoStandbyIsLost) {
  LiveFailoverInput in;
  in.peer_heartbeats = true;
  EXPECT_FALSE(ShouldEnterPathLost(in)) << "healthy active";
  in.active_silence_ms = kLiveActiveSilenceLostMs - 1;
  EXPECT_FALSE(ShouldEnterPathLost(in));
  in.active_silence_ms = kLiveActiveSilenceLostMs;
  EXPECT_TRUE(ShouldEnterPathLost(in)) << "silent, no standby";
  in.peer_heartbeats = false;
  EXPECT_FALSE(ShouldEnterPathLost(in)) << "a peer that never heartbeats may just be quiet";
  in.active_link_lost = true;
  EXPECT_TRUE(ShouldEnterPathLost(in)) << "lost link";
  in.active_link_lost = false;
  in.peer_heartbeats = true;
  in.have_standby = true;
  in.standby_link_alive = true;
  EXPECT_FALSE(ShouldEnterPathLost(in)) << "fails over to the standby instead";
  in.standby_link_alive = false;
  EXPECT_TRUE(ShouldEnterPathLost(in)) << "the standby is gone too";
}

// k4: fail over only onto a live standby, on a lost active link or 1.5 s of silence from a peer that
// heartbeats (silence before its first heartbeat decides nothing).
TEST(LiveFailoverTest, SwitchesOnlyToALiveStandbyForALostOrSilentActive) {
  LiveFailoverInput in;
  in.have_standby = true;
  in.standby_link_alive = true;
  in.peer_heartbeats = true;
  EXPECT_FALSE(ShouldFailOverToStandby(in)) << "healthy active";
  in.active_silence_ms = kLiveActiveSilenceFailoverMs - 1;
  EXPECT_FALSE(ShouldFailOverToStandby(in));
  in.active_silence_ms = kLiveActiveSilenceFailoverMs;
  EXPECT_TRUE(ShouldFailOverToStandby(in)) << "silent active";
  in.since_failover_ms = kLiveFailoverHoldDownMs - 1;
  EXPECT_FALSE(ShouldFailOverToStandby(in)) << "just failed over: the peer may still be moving";
  in.since_failover_ms = INT64_MAX;
  in.active_silence_ms = 0;
  in.active_link_lost = true;
  in.since_failover_ms = 0;
  EXPECT_TRUE(ShouldFailOverToStandby(in)) << "lost active (no hold-down for a lost link)";
  in.since_failover_ms = INT64_MAX;
  in.standby_silence_ms = kLiveStandbyStaleMs;
  EXPECT_FALSE(ShouldFailOverToStandby(in)) << "stale standby";
  in.standby_silence_ms = 0;
  in.standby_link_alive = false;
  EXPECT_FALSE(ShouldFailOverToStandby(in)) << "standby gone";
  in.standby_link_alive = true;
  in.have_standby = false;
  EXPECT_FALSE(ShouldFailOverToStandby(in)) << "nothing to switch to";

  LiveFailoverInput older_peer;
  older_peer.have_standby = true;
  older_peer.standby_link_alive = true;
  older_peer.active_silence_ms = 60000;
  EXPECT_FALSE(ShouldFailOverToStandby(older_peer)) << "no heartbeats: silence proves nothing";
  older_peer.active_link_lost = true;
  EXPECT_TRUE(ShouldFailOverToStandby(older_peer));
}

// K014: while the active path waits for a `bye` (the peer closed its media channel first), silence
// switches nothing — the wait's end decides; a lost link still does at once.
TEST(LiveFailoverTest, AnAwaitedByeHoldsOffTheSilenceRules) {
  LiveFailoverInput in;
  in.peer_heartbeats = true;
  in.have_standby = true;
  in.standby_link_alive = true;
  in.active_silence_ms = kLiveActiveSilenceLostMs;
  in.awaiting_bye = true;
  EXPECT_FALSE(ShouldFailOverToStandby(in));
  in.have_standby = false;
  EXPECT_FALSE(ShouldEnterPathLost(in));
  in.active_link_lost = true;
  EXPECT_TRUE(ShouldEnterPathLost(in)) << "a lost link carries no bye";
  in.have_standby = true;
  EXPECT_TRUE(ShouldFailOverToStandby(in));
}

// K014: a close of a live call's active path that the peer did not announce with `bye` is a lost
// path (fall back, fail over, or reconnect) — never the call's end. Only a media channel closing
// under a still-open control channel waits for that channel's word: its best-effort CLOSE can
// overtake the reliable `bye`.
TEST(LiveActiveCloseTest, AnUnannouncedCloseIsALostPathNeverAHangUp) {
  LiveActiveCloseInput in;
  in.remote_close = true;
  in.role = LiveChannelRole::OutboundControl;
  in.control_open = true;
  EXPECT_EQ(DecideLiveActiveClose(in), LiveActiveCloseAction::PathLost) << "a bare peer_close";
  in.role = LiveChannelRole::InboundControl;
  EXPECT_EQ(DecideLiveActiveClose(in), LiveActiveCloseAction::PathLost);
  in.role = LiveChannelRole::Media;
  EXPECT_EQ(DecideLiveActiveClose(in), LiveActiveCloseAction::AwaitControl)
      << "the bye may still be on its way on the control channel";
  in.control_open = false;
  EXPECT_EQ(DecideLiveActiveClose(in), LiveActiveCloseAction::PathLost);
  in.control_open = true;
  in.remote_close = false;
  EXPECT_EQ(DecideLiveActiveClose(in), LiveActiveCloseAction::PathLost) << "the link went: nothing to wait for";

  in.role = LiveChannelRole::OutboundControl;
  in.remote_close = true;
  in.standby_alive = true;
  EXPECT_EQ(DecideLiveActiveClose(in), LiveActiveCloseAction::FailOverToStandby)
      << "a peer_close fails over like a dead link";
  in.retiring_alive = true;
  EXPECT_EQ(DecideLiveActiveClose(in), LiveActiveCloseAction::FallBackToRetiring);
}

} // namespace
} // namespace pbr

// PB-018: a hello from a PeerId other than the one the call's bundle is bound to is refused in every
// phase — above all when we dial and lose glare, where a stranger's hello would pass for the answer.
TEST(LiveBundleLogicTest, AHelloFromAnotherPeerIsRefusedInEveryPhase) {
  using namespace pbr;
  for (const LiveBundlePhase phase :
       {LiveBundlePhase::Idle, LiveBundlePhase::OutboundHello, LiveBundlePhase::InboundHello,
        LiveBundlePhase::AwaitingMedia, LiveBundlePhase::MediaReady}) {
    for (const bool local_wins : {true, false}) {
      LiveInboundHelloContext ctx;
      ctx.phase = phase;
      ctx.has_outbound_control = phase == LiveBundlePhase::OutboundHello;
      ctx.local_wins_glare = local_wins;
      ctx.from_another_peer = true;
      EXPECT_EQ(DecideLiveInboundHello(ctx), LiveInboundHelloDecision::RejectPeer)
          << static_cast<int>(phase) << " wins=" << local_wins;
    }
  }
  LiveInboundHelloContext same_peer;
  same_peer.phase = LiveBundlePhase::OutboundHello;
  same_peer.has_outbound_control = true;
  same_peer.local_wins_glare = false;
  EXPECT_EQ(DecideLiveInboundHello(same_peer), LiveInboundHelloDecision::AcceptAndYield)
      << "the peer itself still wins glare as before";
}
