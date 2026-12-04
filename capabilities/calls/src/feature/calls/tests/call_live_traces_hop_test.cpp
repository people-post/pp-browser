// live-sessions S2: golden traces of today's group path (CallHopPath) on the deterministic simulator — what the path
// reports up and the frames each participant got, per scenario (PHASES S2), in live_traces/hop_*.trace. Each later
// step keeps them equal or changes them in a named commit with the reason (LS004); PP_UPDATE_LIVE_TRACES=1 rewrites
// them.
//
// C is the device under test (a guest on the call's hop: CallHopPath through the simulated relay's client); A and B
// are scripted members seated on the same relay, each sealing a frame every 40 ms with the key epoch it holds and
// opening what the relay forwards them with every key it holds. A trace counts per window what reached C's relay
// client (`frames A:25 B:25`) and what each member opened by sender and epoch (`opened C@1:25`), not each frame.
#include "feature/calls/tests/call_live_sim_fixtures.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace pbr {
namespace {

using live_sim::FrameTally;
using live_sim::MatchesGoldenTrace;
using live_testing::SimLinkSpec;
using live_testing::SimRelay;
using live_testing::SimRelayClient;
using live_testing::SimRelaySpec;
using live_testing::SimSender;

ByteVector EpochKey(uint32_t epoch) {
  ByteVector key(32);
  for (size_t i = 0; i < key.size(); ++i) {
    key[i] = static_cast<uint8_t>(0x40 * epoch + i);
  }
  return key;
}

class HopTraceTest : public live_sim::HopOnTheSimulatorTest {
protected:
  void SetUp() override {
    HopOnTheSimulatorTest::SetUp();
    for (const std::string name : {"A", "B", "C"}) {
      tally_.NameStream(PublisherStreamIdForIdentity("account:" + name), name);
    }
  }

  std::string Golden() { return sim_.Trace().GoldenText(live_sim::PerFrameLines()); }

  /**
   * What reached C's relay client, what each member opened (by sender and epoch), since the last tally; and C's people
   * as its screen's sources give them (S5c's pin).
   */
  void Tally() {
    tally_.Note({"C"});
    live_sim::NotePeople(sim_, "C", sessions_, kCall, "account:C", topo_->QuietParticipants(),
                         &live_session_.Participants());
    for (auto& [name, member] : members_) {
      std::string what = "opened";
      for (const auto& [sender, by_epoch] : member.opened) {
        for (const auto& [epoch, n] : by_epoch) {
          const size_t before = opened_tallied_[name][sender][epoch];
          if (n > before) {
            what += " " + sender + "@" + std::to_string(epoch) + ":" + std::to_string(n - before);
          }
          opened_tallied_[name][sender][epoch] = n;
        }
      }
      if (what == "opened") {
        what += " none";
      }
      const uint64_t unopened = member.got->Unopened();
      if (unopened > unopened_tallied_[name]) {
        what += " unopened:" + std::to_string(unopened - unopened_tallied_[name]);
        unopened_tallied_[name] = unopened;
      }
      sim_.Note(name, what);
    }
    const uint64_t c_unopened = topo_->MediaChannelForTest()->UnopenedFrames();
    if (c_unopened > c_unopened_tallied_) {
      sim_.Note("C", "channel unopened:" + std::to_string(c_unopened - c_unopened_tallied_));
      c_unopened_tallied_ = c_unopened;
    }
  }

  /** C attaches; everyone talks. */
  void JoinAndTalk() {
    ASSERT_TRUE(AttachC());
    sim_.Advance(100); // C's subscriptions reach the relay
    StartC();
    for (auto& [name, member] : members_) {
      (void)name;
      member.sender->Start();
    }
  }

  /** The members hold `epoch`'s key (and seal with it when `seal`). */
  void MembersTake(uint32_t epoch, bool seal) {
    for (auto& [name, member] : members_) {
      (void)name;
      member.keys[epoch] = EpochKey(epoch);
      if (seal) {
        member.seal_epoch = epoch;
      }
    }
  }

  /** C's store takes `epoch`'s key as the call's (minted here, or taken from the others), and its path hears it. */
  void CTakes(uint32_t epoch, CallMediaKeyOrigin origin) {
    ASSERT_TRUE(keys_.PutEpochKey(kCall, epoch, EpochKey(epoch)));
    auto session = sessions_.LoadSession(kCall);
    ASSERT_TRUE(session && session->has_value());
    CallSession updated = **session;
    updated.media_epoch = epoch;
    updated.media_key_id = "mk:" + std::to_string(epoch);
    ASSERT_TRUE(sessions_.UpsertSession(updated));
    OnCallsOwner([&] { topo_->OnMediaKeyInstalled(kCall, origin); });
    sim_.Note("C",
              "key epoch " + std::to_string(epoch) + (origin == CallMediaKeyOrigin::Minted ? " minted" : " taken"));
  }

  /** Ends the scenario; checks its golden trace when it has one (`name`), else only stops the senders. */
  void Finish(const std::string& name) {
    Tally();
    for (auto& [member_name, member] : members_) {
      (void)member_name;
      member.sender->Stop();
    }
    if (c_send_) {
      c_send_->Stop();
    }
    if (!name.empty()) {
      EXPECT_TRUE(MatchesGoldenTrace(name, Golden()));
    }
  }

  FrameTally tally_{sim_};
  std::map<std::string, std::map<std::string, std::map<uint32_t, size_t>>> opened_tallied_;
  std::map<std::string, uint64_t> unopened_tallied_;
  uint64_t c_unopened_tallied_ = 0;
};

TEST_F(HopTraceTest, AGuestAttaches) {
  JoinAndTalk();
  sim_.Advance(1'000);
  Tally();
  sim_.Advance(5'000);
  Finish("hop_guest_attach");
}

TEST_F(HopTraceTest, GuestReattachWithARotationInBetween) {
  // Bug 1 (fixed in #890): C's relay path goes, the others rotate the key while C is away, C reattaches: its frames
  // open under the new epoch (the send function reads the live ring, not the first attach's).
  JoinAndTalk();
  sim_.Advance(1'000);
  Tally();
  net_.SetLinkUp("C", "relay", false);
  sim_.Advance(300);
  MembersTake(2, /*seal=*/true);
  CTakes(2, CallMediaKeyOrigin::Taken);
  sim_.Advance(1'200);
  net_.SetLinkUp("C", "relay", true);
  Tally();
  ASSERT_TRUE(sim_.AdvanceUntil([&] { return c_client_->IsAttached(); }, 10'000)) << sim_.Trace().Text();
  sim_.Advance(200);
  Tally();
  sim_.Advance(2'000);
  Finish("hop_guest_reattach_rotation");
}

TEST_F(HopTraceTest, MeshRewireWhileSending) {
  // Bug 2 (fixed in #890): the mesh stops and starts under a call on its hop while C's engine sends — the deps change in
  // the device's order (unwatch, rewire, watch); the old client goes in between. Sends meet no client or a client not
  // attached: drops, counted where the send function counts them, never a crash. The new client has no session for the
  // call: C reattaches through it at once, as for a lost session.
  JoinAndTalk();
  sim_.Advance(1'000);
  Tally();
  const uint64_t drops_before = media_.HealthSnapshot().outbound_drops;
  OnCallsOwner([&] {
    topo_->UnwatchRelay();
    hops_->SetMediaRelayDeps({});
    topo_->OnRelayDepsChanged();
  });
  sim_.Note("C", "mesh stopped");
  c_client_.reset();
  sim_.Advance(500);
  c_client_ = std::make_unique<SimRelayClient>(net_, relays_, "C");
  OnCallsOwner([&] {
    topo_->UnwatchRelay();
    CallHopMediaRelayDeps deps;
    deps.relay = c_client_.get();
    deps.dial = &c_dial_;
    hops_->SetMediaRelayDeps(std::move(deps));
    topo_->OnRelayDepsChanged();
  });
  sim_.Note("C", "mesh started");
  sim_.Advance(500);
  sim_.Note("C", "outbound drops " + std::to_string(media_.HealthSnapshot().outbound_drops - drops_before));
  Tally();
  sim_.Advance(10'000);
  sim_.Note("C", "outbound drops " + std::to_string(media_.HealthSnapshot().outbound_drops - drops_before));
  Tally();
  sim_.Advance(35'000); // past V067's windows: the call goes on
  sim_.Note("C", "outbound drops " + std::to_string(media_.HealthSnapshot().outbound_drops - drops_before));
  Finish("hop_mesh_rewire");
}

// --- V067: who is alive ------------------------------------------------------------------------------------------

TEST_F(HopTraceTest, AQuietParticipantComesBack) {
  JoinAndTalk();
  sim_.Advance(1'000);
  members_["A"].sender->Stop();
  sim_.Advance(5'000); // quiet after 3 s
  Tally();
  members_["A"].sender->Start();
  sim_.Advance(3'000);
  Finish("hop_v067_quiet");
}

TEST_F(HopTraceTest, AParticipantSilentForTheWindowIsGone) {
  JoinAndTalk();
  sim_.Advance(1'000);
  members_["A"].sender->Stop();
  sim_.Advance(35'000); // gone after 30 s
  Finish("hop_v067_gone");
}

TEST_F(HopTraceTest, EveryoneQuietAtOnceIsTheCallGoneQuietForUs) {
  // V067 8: the others stop together — it is this device's network, not each of them: nobody is dimmed, the call reads
  // Reconnecting; then they come back.
  JoinAndTalk();
  sim_.Advance(1'000);
  members_["A"].sender->Stop();
  members_["B"].sender->Stop();
  sim_.Advance(10'000);
  Tally();
  members_["A"].sender->Start();
  members_["B"].sender->Start();
  sim_.Advance(3'000);
  Finish("hop_v067_cut_off");
}

TEST_F(HopTraceTest, ShutOutWhenTheKeyMovedOnWithoutUs) {
  // V067: the others rotate to a key C never gets (they took it as gone): frames come and none opens; C asks to rejoin,
  // twice, unanswered, and leaves.
  JoinAndTalk();
  sim_.Advance(1'000);
  MembersTake(3, /*seal=*/true);
  sim_.Note("A", "key epoch 3 without C");
  sim_.Advance(10'000);
  Tally();
  sim_.Advance(35'000);
  Finish("hop_v067_shut_out");
}

TEST_F(HopTraceTest, AsleepPastTheWindowLeaves) {
  // V067 6: the device ran nothing for a whole gone window (asleep): the others took it as gone; it leaves.
  JoinAndTalk();
  sim_.Advance(1'000);
  Tally();
  sim_.Note("C", "asleep 31 s");
  sim_.Jump(31'000);
  sim_.Advance(2'000);
  Finish("hop_v067_asleep");
}

// --- V068: a key minted here --------------------------------------------------------------------------------------

TEST_F(HopTraceTest, AMintedKeySealsOnceTheOthersHoldIt) {
  JoinAndTalk();
  sim_.Advance(1'000);
  Tally();
  MembersTake(2, /*seal=*/false); // they hold it, still sealing with epoch 1
  CTakes(2, CallMediaKeyOrigin::Minted);
  sim_.Advance(1'000);
  Tally();
  MembersTake(2, /*seal=*/true);
  sim_.Note("A", "seals epoch 2");
  sim_.Advance(1'000);
  Tally();
  sim_.Advance(2'000);
  Finish("hop_v068_hold_until_held");
}

TEST_F(HopTraceTest, AMintedKeySealsAtTheBoundIfTheOthersNeverShowIt) {
  JoinAndTalk();
  sim_.Advance(1'000);
  Tally();
  MembersTake(2, /*seal=*/false); // they hold it and never seal with it
  CTakes(2, CallMediaKeyOrigin::Minted);
  sim_.Advance(2'000);
  Tally();
  sim_.Advance(3'000);
  Finish("hop_v068_hold_bound");
}

// --- LS002 rule 3: the key ring is the call's, not an attach's ----------------------------------------------------

TEST_F(HopTraceTest, AReattachKeepsThePreviousEpochOpenForItsGrace) {
  // C takes epoch 2 and seals with it; A and B hold it but switch later, on their own receipt (V068: the previous
  // epoch opens for kPreviousEpochGraceMs). The relay drops C's session and C reattaches at once: its frames from A and B,
  // still sealed with epoch 1, keep opening — a reattach changes the seat, not the ring.
  JoinAndTalk();
  sim_.Advance(1'000);
  MembersTake(2, /*seal=*/false);
  CTakes(2, CallMediaKeyOrigin::Taken);
  Tally();
  relay_.DropSession(net_.PeerIdOf("C"));
  sim_.Advance(1);
  ASSERT_TRUE(sim_.AdvanceUntil([&] { return c_client_->IsAttached(); }, 2'000)) << sim_.Trace().Text();
  const uint64_t unopened_before = topo_->MediaChannelForTest()->UnopenedFrames();
  sim_.Advance(400); // still inside epoch 1's grace (3 s from the switch)
  Tally();
  EXPECT_EQ(topo_->MediaChannelForTest()->UnopenedFrames(), unopened_before)
      << sim_.Trace().GoldenText(live_sim::PerFrameLines());
  Finish("");
}

TEST_F(HopTraceTest, AReattachKeepsAMintedKeysHold) {
  // C mints epoch 2 (V068: it seals on with epoch 1 until the others are seen with 2, at most kSealHoldMaxMs); A and B
  // hold it and do not seal with it yet. The relay drops C's session and C reattaches inside the hold: C still seals with
  // epoch 1 — the hold is the ring's, and the reattach keeps the ring.
  JoinAndTalk();
  sim_.Advance(1'000);
  Tally();
  MembersTake(2, /*seal=*/false);
  CTakes(2, CallMediaKeyOrigin::Minted);
  relay_.DropSession(net_.PeerIdOf("C"));
  sim_.Advance(1);
  ASSERT_TRUE(sim_.AdvanceUntil([&] { return c_client_->IsAttached(); }, 2'000)) << sim_.Trace().Text();
  const size_t c2_before = members_["A"].opened["C"][2];
  sim_.Advance(400);
  EXPECT_EQ(members_["A"].opened["C"][2], c2_before) << "C sealed with the held epoch before the others showed it";
  EXPECT_GT(members_["A"].opened["C"][1], 0u);
  Finish("");
}

// --- V050: the owner moves the group onto a hop ----------------------------------------------------------------------

/**
 * C is the call's owner (it joined first) and picks the group's hop; A and B are scripted members who follow its
 * call_sfu_attach fan-out (seated on the hop it names, as a guest's path would). Two relays: the seed `relay` and
 * `relay2`, both in C's hop ranking (bootstrap seeds).
 */
class OwnerTraceTest : public HopTraceTest {
protected:
  static constexpr char kHop2[] = "12D3KooW9xCm2jWjNVrwh51SWCQBMYdMyeU3NpT85QhLVkF6PcNM";

  OwnerTraceTest() { seat_members_at_setup_ = false; }

  void SetUp() override {
    net_.AddEndpoint("relay2", kHop2, "5.6.7.8");
    relays_.Add(relay2_);
    hop_names_[kHop2] = "relay2";
    HopTraceTest::SetUp();
    for (const std::string name : {"A", "B", "C"}) {
      net_.Connect(name, "relay2", SimLinkSpec{25, 0, 0});
    }
    // C joined first: the owner (V050).
    for (const auto& [identity, joined_at] :
         std::vector<std::pair<std::string, int64_t>>{{"account:C", 900}, {"account:A", 1000}, {"account:B", 1001}}) {
      CallParticipant participant;
      participant.call_id = kCall;
      participant.identity = identity;
      participant.state = CallParticipantState::Joined;
      participant.joined_at = joined_at;
      ASSERT_TRUE(sessions_.UpsertParticipant(participant));
    }
    TellSessionWhoIsIn();
    for (const std::string name : {"A", "B"}) {
      MakeMember(name);
    }
    OnCallsOwner([&] {
      topo_->UnwatchRelay();
      CallHopMediaRelayDeps deps;
      deps.relay = c_client_.get();
      deps.dial = &c_dial_;
      deps.bootstrap_peers = {HopMultiaddr(kHop), HopMultiaddr(kHop2)};
      hops_->SetMediaRelayDeps(std::move(deps));
      topo_->OnRelayDepsChanged();
    });
    // The members follow the owner's call_sfu_attach onto the hop it names, and talk once seated.
    on_fan_out_ = [this](CallControlType type, const std::string& detail_json) {
      if (type != CallControlType::CallSfuAttach) {
        return;
      }
      for (const auto& [peer_id, endpoint] : hop_names_) {
        if (detail_json.find(peer_id) == std::string::npos) {
          continue;
        }
        for (auto& [name, member] : members_) {
          if (member.client->AttachedRelay() == peer_id || seating_[name] == peer_id) {
            continue; // there already, or on its way (a re-announce)
          }
          seating_[name] = peer_id;
          SimSender* sender = member.sender.get();
          SeatMember(name, peer_id, [this, name = name, peer_id = peer_id, sender](bool ok) {
            seating_[name].clear();
            if (ok && !sender->Running()) {
              sender->Start();
            }
            if (!ok && on_seat_failed_) {
              on_seat_failed_(name, peer_id);
            }
          });
        }
      }
    };
  }

  void TearDown() override {
    on_fan_out_ = nullptr;
    HopTraceTest::TearDown();
    relays_.Remove(relay2_);
  }

  /** B accepts: the third joined (A and C were in a 1:1), and C's path moves the group onto a hop. */
  void ThirdJoins() {
    OnCallsOwner([&] { (void)topo_->OnRemoteAcceptJoined(kCall, 3, "account:B"); });
    sim_.Note("C", "B accepted (3 joined)");
  }

  /** Once C is on a hop: its engine port sends through the hop channel. */
  void TalkOnceAttached() {
    ASSERT_TRUE(sim_.AdvanceUntil([&] { return topo_->IsSfuAttached(); }, 20'000)) << sim_.Trace().Text();
    StartC();
  }

  SimRelay relay2_{net_, SimRelaySpec{"relay2"}};
  /** The hop each member is attaching to now. */
  std::map<std::string, std::string> seating_;
  /** A member could not take its seat on `hop_peer_id` (it would tell the owner). */
  std::function<void(const std::string& name, const std::string& hop_peer_id)> on_seat_failed_;
};

TEST_F(OwnerTraceTest, PairToHopAtTheThirdJoin) {
  ThirdJoins();
  TalkOnceAttached();
  sim_.Advance(2'000);
  Tally();
  sim_.Advance(3'000);
  Finish("hop_v050_third_join");
}

TEST_F(OwnerTraceTest, AFullRelayIsPassedOverForTheNext) {
  relay_.SetFull(true); // the first in C's ranking refuses the seat busy
  ThirdJoins();
  TalkOnceAttached();
  sim_.Advance(2'000);
  Finish("hop_v050_relay_full_next");
}

TEST_F(OwnerTraceTest, EveryRelayFullAndTheOwnerGivesUp) {
  relay_.SetFull(true);
  relay2_.SetFull(true);
  ThirdJoins();
  sim_.Advance(10'000);
  Finish("hop_v050_relays_full");
}

TEST_F(OwnerTraceTest, AJoinerThatCannotReachTheHopMovesTheGroupOnceThenIsRefused) {
  // V050 / V029: B cannot take a seat on the group's hop and tells the owner which hops it can reach; the owner moves
  // everyone there once. When B fails on that hop too, the owner refuses B (one hop change per joiner).
  net_.SetLinkUp("B", "relay", false);
  int failures = 0;
  on_seat_failed_ = [this, &failures](const std::string& name, const std::string& hop_peer_id) {
    if (name != "B") {
      return;
    }
    ++failures;
    CallSfuAttachFailedDetail detail;
    detail.call_id = kCall;
    detail.identity = "account:B";
    detail.failed_hop_peer_id = hop_peer_id;
    detail.error = "sim: no seat";
    detail.preferred_hop_peer_ids = {kHop2};
    sim_.Note("B", "attach failed: tells the owner");
    if (failures == 1) {
      net_.SetLinkUp("B", "relay2", false); // B's luck does not change: relay2 fails it too
    }
    OnCallsOwner([&] { topo_->OnInboundSfuAttachFailed(detail); });
  };
  ThirdJoins();
  TalkOnceAttached();
  sim_.Advance(15'000);
  Tally();
  sim_.Advance(5'000);
  Finish("hop_v050_one_repick");
}

} // namespace
} // namespace pbr
