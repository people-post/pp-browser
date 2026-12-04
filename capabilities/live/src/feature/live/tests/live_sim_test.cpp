// live-sessions S2: the simulator's own parts on its manual clock — the queue and its timers, the network's delay,
// loss, reorder, down and roaming, the relay (quote, refuse, full, forward, drop, gone) under the mesh's own attach,
// the pair transport over the mesh fakes (dial, punch, circuit), and the engine port's 40 ms sender. No thread, no
// sleep: each test is the same every run (same seed, same trace).
#include "feature/live/testing/LiveSim.h"
#include "feature/live/testing/SimEngine.h"
#include "feature/live/testing/SimNet.h"
#include "feature/live/testing/SimPair.h"
#include "feature/live/testing/SimRelay.h"
#include "mesh/media_plane/MediaRelayAttach.h"

#include <gtest/gtest.h>

#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "common/MeshAlias.h"

namespace pbr::live_testing {
namespace {

// --- The clock and the queue ---------------------------------------------------------------------------------------

TEST(LiveSimTest, TimersFireAtTheirTimeInDueOrder) {
  LiveSim sim(1);
  std::vector<std::string> ran;
  const auto at = [&](const std::string& what) { ran.push_back(what + "@" + std::to_string(sim.ElapsedMs())); };
  sim.Owner().After(std::chrono::milliseconds(100), [&] { at("owner"); });
  sim.Lane()->PostAfter(std::chrono::milliseconds(50), [&] { at("lane"); });
  sim.Step(50, [&] { at("step"); });
  sim.Owner().Post([&] { at("post"); });
  const auto cancelled = sim.Owner().After(std::chrono::milliseconds(60), [&] { at("cancelled"); });
  sim.Owner().Cancel(cancelled);

  sim.Advance(99);
  EXPECT_EQ(ran, (std::vector<std::string>{"post@0", "lane@50", "step@50"})) << "ties in the order they were queued";
  sim.Advance(1);
  EXPECT_EQ(ran.back(), "owner@100") << "a timer fires at exactly its time";
  EXPECT_EQ(sim.ElapsedMs(), 100);
  EXPECT_EQ(sim.Pending(), 0u);
}

TEST(LiveSimTest, WorkQueuedForNowRunsInTheSameDrain) {
  LiveSim sim(1);
  int depth = 0;
  std::function<void()> again = [&] {
    if (++depth < 5) {
      sim.Owner().Post(again);
    }
  };
  sim.Owner().Post(again);
  sim.Owner().PostFront([&] { EXPECT_EQ(depth, 0) << "a front post runs first"; });
  EXPECT_EQ(sim.RunUntilIdle(), 6u);
  EXPECT_EQ(depth, 5);
  EXPECT_EQ(sim.ElapsedMs(), 0) << "no time passed";
}

TEST(LiveSimTest, AdvanceUntilStopsWhenDoneOrAtItsBudget) {
  LiveSim sim(1);
  bool fired = false;
  sim.Step(230, [&] { fired = true; });
  EXPECT_TRUE(sim.AdvanceUntil([&] { return fired; }, 1000, 100));
  EXPECT_EQ(sim.ElapsedMs(), 300) << "checked after each step";
  EXPECT_FALSE(sim.AdvanceUntil([] { return false; }, 250, 100));
  EXPECT_EQ(sim.ElapsedMs(), 550);
}

TEST(LiveSimTest, TheSameSeedDrawsTheSameNumbers) {
  SimRandom a(42);
  SimRandom b(42);
  SimRandom c(43);
  bool differs = false;
  for (int i = 0; i < 100; ++i) {
    const uint64_t x = a.Next();
    EXPECT_EQ(x, b.Next());
    differs = differs || x != c.Next();
  }
  EXPECT_TRUE(differs);
  EXPECT_EQ(SimRandom(42).Next(), 0xbdd732262feb6e95ULL) << "splitmix64: the same on every platform";
}

// --- The network ---------------------------------------------------------------------------------------------------

/** 200 datagrams A → B on a lossy, jittery path; the seqs B got, in arrival order. */
std::vector<int> LossyRun(uint64_t seed) {
  LiveSim sim(seed);
  SimNet net(sim);
  net.AddEndpoint("A", "peerA", "10.0.0.1");
  net.AddEndpoint("B", "peerB", "10.0.0.2");
  net.Connect("A", "B", SimLinkSpec{30, 100, 20});
  std::vector<int> got;
  for (int i = 0; i < 200; ++i) {
    sim.Step(i * 5,
             [&net, &got, i] { net.Send("A", "B", SimPathKind::Direct, false, [&got, i] { got.push_back(i); }); });
  }
  sim.Advance(2000);
  return got;
}

TEST(SimNetTest, LossAndReorderAreTheSeedsAlone) {
  const std::vector<int> first = LossyRun(7);
  EXPECT_EQ(first, LossyRun(7)) << "same seed, same arrivals";
  EXPECT_NE(first, LossyRun(8));
  EXPECT_GT(first.size(), 150u);
  EXPECT_LT(first.size(), 200u) << "about one in ten lost";
  EXPECT_FALSE(std::is_sorted(first.begin(), first.end())) << "the jitter reorders";
}

TEST(SimNetTest, ADatagramArrivesAfterItsDelayUnlessThePathWentOrAnEndMoved) {
  LiveSim sim(1);
  SimNet net(sim);
  net.AddEndpoint("A", "peerA", "10.0.0.1");
  net.AddEndpoint("B", "peerB", "10.0.0.2");
  net.Connect("A", "B", SimLinkSpec{40, 0, 0});
  int64_t arrived_at = -1;
  ASSERT_TRUE(net.Send("A", "B", SimPathKind::Direct, false, [&] { arrived_at = sim.ElapsedMs(); }));
  sim.Advance(100);
  EXPECT_EQ(arrived_at, 40);

  bool arrived = false;
  net.Send("A", "B", SimPathKind::Direct, true, [&] { arrived = true; });
  sim.Advance(10);
  net.SetLinkUp("A", "B", false);
  net.SetLinkUp("A", "B", true);
  sim.Advance(100);
  EXPECT_FALSE(arrived) << "in flight when the path went: lost, even reliable";
  EXPECT_EQ(net.CountsOf("A", "B").down, 1u);

  net.Send("A", "B", SimPathKind::Direct, false, [&] { arrived = true; });
  net.MoveEndpoint("B", "192.168.1.9");
  sim.Advance(100);
  EXPECT_FALSE(arrived) << "sent to the old address";
  EXPECT_EQ(net.CountsOf("A", "B").moved, 1u);
  EXPECT_FALSE(net.Send("A", "C", SimPathKind::Direct, false, [] {}));
  EXPECT_EQ(net.CountsOf("A", "C").no_path, 1u);
}

TEST(SimNetTest, WatchersHearAPathGoAndComeBackAfterTheChange) {
  LiveSim sim(1);
  SimNet net(sim);
  net.AddEndpoint("A", "peerA", "10.0.0.1");
  net.AddEndpoint("B", "peerB", "10.0.0.2");
  net.Connect("A", "B", SimLinkSpec{});
  net.SetAssociated("A", "B", SimPathKind::Direct, true);
  std::vector<std::string> heard;
  const uint64_t watch = net.Watch("B", "A", [&](SimPathKind kind, SimPathChange change) {
    heard.push_back(std::string(SimPathKindName(kind)) + " " + SimPathChangeName(change));
  });
  net.SetLinkUp("A", "B", false);
  EXPECT_TRUE(heard.empty()) << "a step, not a call";
  EXPECT_FALSE(net.Associated("A", "B", SimPathKind::Direct)) << "the association went with the path";
  sim.RunUntilIdle();
  net.SetLinkUp("A", "B", true);
  net.SetAssociated("A", "B", SimPathKind::Direct, true); // a reach landed on it
  net.SetAssociated("A", "B", SimPathKind::Direct, true); // already: no change
  net.MoveEndpoint("A", "10.0.0.7");
  sim.RunUntilIdle();
  net.Unwatch(watch);
  net.SetLinkUp("A", "B", false);
  sim.RunUntilIdle();
  EXPECT_EQ(heard, (std::vector<std::string>{"direct down", "direct up", "direct associated", "direct moved"}));
  EXPECT_EQ(sim.Trace().Text(),
            "+0 net A-B direct down\n"
            "+0 net A-B direct up\n"
            "+0 net A moved to 10.0.0.7\n"
            "+0 net A-B direct down\n");
}

// --- The relay -----------------------------------------------------------------------------------------------------

/** Three devices and a relay on one network: each device's client, dial registry and engine port. */
class SimRelayTest : public ::testing::Test {
protected:
  struct Device {
    std::unique_ptr<SimRelayClient> client;
    std::unique_ptr<SimDial> dial;
    std::unique_ptr<SimReceiver> got;
    std::unique_ptr<SimSender> sender;
    uint32_t stream = 0;
  };

  void SetUp() override {
    net_.AddEndpoint("relay", "peerRelay", "1.2.3.4");
    for (const std::string name : {"A", "B", "C"}) {
      net_.AddEndpoint(name, "peer" + name, "10.0.0." + std::to_string(devices_.size() + 1));
      net_.Connect(name, "relay", SimLinkSpec{25, 0, 0});
      Device& device = devices_[name];
      device.client = std::make_unique<SimRelayClient>(net_, relays_, name);
      device.dial = std::make_unique<SimDial>(net_, name);
      device.got = std::make_unique<SimReceiver>(sim_, name);
      device.stream = static_cast<uint32_t>(100 + devices_.size());
      device.client->SetFrameTap(
          [got = device.got.get()](const mesh::MediaDataFrame& frame) { got->Deliver(frame.payload); });
      device.sender = std::make_unique<SimSender>(
          sim_, name, [client = device.client.get(), stream = device.stream](const SimPacket& p) {
            mesh::MediaDataFrame frame;
            frame.stream_id = stream;
            frame.channel_id = p.channel;
            frame.seq = p.seq;
            frame.payload = p.payload;
            (void)client->SendFrame(frame);
          });
    }
    relays_.Add(relay_);
  }
  void TearDown() override { relays_.Remove(relay_); }

  /** `name` attaches through the mesh's own attach (register the hint, quote, accept), as the paths do. */
  std::optional<mesh::MediaRelayRoe<mesh::MediaRelayAttached>> Attach(const std::string& name) {
    Device& device = devices_[name];
    mesh::MediaRelayAttachPorts ports;
    ports.relay = device.client.get();
    ports.dial = device.dial.get();
    mesh::MediaRelayAttachRequest request;
    request.hop_peer_id = "peerRelay";
    request.hop_multiaddr = "/ip4/1.2.3.4/udp/443/p2p/peerRelay";
    request.session_id = "call:sim";
    request.auth = "call:sim";
    request.quote.session_id = "call:sim";
    std::optional<mesh::MediaRelayRoe<mesh::MediaRelayAttached>> result;
    mesh::AttachToMediaRelayAsync(ports, request, {},
                                  [&](mesh::MediaRelayRoe<mesh::MediaRelayAttached> r) { result = std::move(r); });
    sim_.AdvanceUntil([&] { return result.has_value(); }, 20'000);
    if (result && *result) {
      device.client->StartClientFrameReader();
    }
    return result;
  }

  LiveSim sim_{11};
  SimNet net_{sim_};
  SimRelays relays_;
  SimRelay relay_{net_, SimRelaySpec{"relay", 2}};
  std::map<std::string, Device> devices_;
};

TEST_F(SimRelayTest, AnAttachIsAQuoteAndASeatOneRoundTripEach) {
  auto attached = Attach("A");
  ASSERT_TRUE(attached && *attached) << (attached ? attached->error().message : "no answer");
  EXPECT_EQ(sim_.ElapsedMs(), 100) << "two round trips of 50 ms";
  EXPECT_EQ(relay_.SeatsOf("call:sim"), std::vector<std::string>{"peerA"});
  EXPECT_TRUE(devices_["A"].client->IsAttached());
  EXPECT_EQ(sim_.Trace().Text(),
            "+25 relay quote q1 A\n"
            "+75 relay seat A call:sim\n"
            "+100 A attached relay call:sim\n");
}

TEST_F(SimRelayTest, TheRelayForwardsAStreamToWhoSubscribedOnly) {
  ASSERT_TRUE(Attach("A").value());
  ASSERT_TRUE(Attach("B").value());
  ASSERT_TRUE(devices_["B"].client->Subscribe(devices_["A"].stream, 0));
  sim_.Advance(100);
  devices_["A"].sender->Start();
  devices_["B"].sender->Start(); // nobody subscribed to B's
  sim_.Advance(1000);
  devices_["A"].sender->Stop();
  devices_["B"].sender->Stop();
  sim_.Advance(200);
  EXPECT_EQ(devices_["A"].sender->Sent(), 26u) << "one each 40 ms, the first at once";
  EXPECT_EQ(devices_["B"].got->From("A"), 26u);
  EXPECT_EQ(devices_["A"].got->Total(), 0u);
  EXPECT_EQ(relay_.FramesForwarded(), 26u);
  EXPECT_EQ(relay_.FramesDropped(), 26u) << "B's frames: wanted by nobody";
  const std::vector<uint32_t> seqs = devices_["B"].got->SeqsFrom("A");
  EXPECT_EQ(seqs.front(), 1u);
  EXPECT_EQ(seqs.back(), 26u);
}

TEST_F(SimRelayTest, AFullRelayRefusesTheSeatBusy) {
  ASSERT_TRUE(Attach("A").value());
  ASSERT_TRUE(Attach("B").value());
  auto third = Attach("C");
  ASSERT_TRUE(third.has_value());
  ASSERT_FALSE(*third);
  EXPECT_EQ(third->error().GetCode(), mesh::MediaRelayErr::HopBusy);
  relay_.SetFull(true);
  relay_.SetMaxSeats(8);
  third = Attach("C");
  EXPECT_EQ(third->error().GetCode(), mesh::MediaRelayErr::HopBusy) << "full, whatever its seats";
  relay_.SetFull(false);
  EXPECT_TRUE(Attach("C").value());
}

TEST_F(SimRelayTest, ARefusedQuoteFailsTheAttach) {
  relay_.RefuseQuotes(mesh::MediaRelayErr::HopRefused, "scope");
  auto attached = Attach("A");
  ASSERT_TRUE(attached.has_value());
  EXPECT_EQ(attached->error().GetCode(), mesh::MediaRelayErr::HopRefused);
  EXPECT_FALSE(devices_["A"].client->IsAttached());
}

TEST_F(SimRelayTest, ADroppedSessionAndAGoneRelayAreTransportLosses) {
  ASSERT_TRUE(Attach("A").value());
  ASSERT_TRUE(Attach("B").value());
  std::vector<mesh::MediaRelayClientLoss> a_heard;
  std::vector<mesh::MediaRelayClientLoss> b_heard;
  devices_["A"].client->AddClientTransportLostObserver([&](mesh::MediaRelayClientLoss l) { a_heard.push_back(l); });
  devices_["B"].client->AddClientTransportLostObserver([&](mesh::MediaRelayClientLoss l) { b_heard.push_back(l); });

  relay_.DropSession("peerA");
  sim_.Advance(25);
  EXPECT_EQ(a_heard, std::vector<mesh::MediaRelayClientLoss>{mesh::MediaRelayClientLoss::TransportLost});
  EXPECT_FALSE(devices_["A"].client->IsAttached());
  EXPECT_TRUE(b_heard.empty());

  relay_.Gone();
  sim_.RunUntilIdle();
  EXPECT_EQ(b_heard, std::vector<mesh::MediaRelayClientLoss>{mesh::MediaRelayClientLoss::TransportLost});
  auto again = Attach("A");
  ASSERT_TRUE(again.has_value());
  EXPECT_EQ(again->error().GetCode(), mesh::MediaRelayErr::Timeout) << "a gone relay answers nothing";
  relay_.Back();
  EXPECT_TRUE(Attach("A").value());
}

TEST_F(SimRelayTest, ThePathToTheRelayGoingIsTheSessionsLoss) {
  ASSERT_TRUE(Attach("A").value());
  std::vector<mesh::MediaRelayClientLoss> heard;
  devices_["A"].client->AddClientTransportLostObserver([&](mesh::MediaRelayClientLoss l) { heard.push_back(l); });
  net_.SetLinkUp("A", "relay", false);
  sim_.RunUntilIdle();
  EXPECT_EQ(heard, std::vector<mesh::MediaRelayClientLoss>{mesh::MediaRelayClientLoss::TransportLost});
  EXPECT_TRUE(relay_.SeatsOf("call:sim").empty());
}

// --- The pair --------------------------------------------------------------------------------------------------

/** Two devices, each with a pair transport, a dial registry and a circuit reach; B answers every hello with a key. */
class SimPairTest : public ::testing::Test {
protected:
  void SetUp() override {
    net_.AddEndpoint("A", "peerA", "10.0.0.1");
    net_.AddEndpoint("B", "peerB", "10.0.0.2");
    net_.Connect("A", "B", SimLinkSpec{20, 0, 0});
    net_.Connect("A", "B", SimLinkSpec{60, 0, 0}, SimPathKind::Relayed);
    b_.SetInboundHandler(AnswerInline([this](LivePairConnectParams& params, LivePairCallbacks& cbs) {
      params.media_key = ByteVector(32, 0x42);
      params.frame_context = "frames|pair"; // the product's seal context (calls: CallMediaPairContext)
      cbs = Callbacks("B", b_got_);
    }));
  }

  LivePairCallbacks Callbacks(const std::string& who, SimReceiver& got) {
    LivePairCallbacks cbs;
    cbs.on_connected = [this, who] { sim_.Note(who, "connected"); };
    cbs.on_media = [&got](uint8_t, const LiveFrameInfo&, const std::vector<uint8_t>& payload) { got.Deliver(payload); };
    cbs.on_path_lost = [this, who] { sim_.Note(who, "path lost (up)"); };
    cbs.on_path_changed = [this, who](LiveLinkKind kind) {
      sim_.Note(who, kind == LiveLinkKind::Direct ? "path direct (up)" : "path relayed (up)");
    };
    cbs.on_failed = [this, who](const LiveTransportFailure& f) { sim_.Note(who, "failed (up) " + f.message); };
    return cbs;
  }

  /** A reaches B (dial, else circuit then punch), then connects the call (as its offerer when `offerer`). */
  std::optional<LiveTransportRoe> Connect(bool offerer = false) {
    std::optional<mesh::IChatPeerLinks::LinkRoe> dialed;
    dial_a_.EnsureAssociation("peerB", [&](mesh::IChatPeerLinks::LinkRoe r) { dialed = std::move(r); });
    sim_.AdvanceUntil([&] { return dialed.has_value(); }, 10'000);
    if (!*dialed) {
      std::optional<mesh::CircuitReachRoe> reached;
      reach_a_.TryEnsurePeerReachableAsync("peerB", [&](mesh::CircuitReachRoe r) { reached = std::move(r); }, true);
      sim_.AdvanceUntil([&] { return reached.has_value(); }, 10'000);
    }
    LivePairConnectParams params;
    params.peer_key = "peerB";
    params.session_id = "call:pair";
    params.media_key = ByteVector(32, 0x42);
    params.frame_context = "frames|pair"; // the product's seal context (calls: CallMediaPairContext)
    params.offerer = offerer;
    std::optional<LiveTransportRoe> done;
    a_.ConnectAsync(params, Callbacks("A", a_got_), [&](LiveTransportRoe r) { done = std::move(r); }, 15'000);
    sim_.AdvanceUntil([&] { return done.has_value(); }, 20'000);
    return done;
  }

  LiveSim sim_{3};
  SimNet net_{sim_};
  SimPairs pairs_;
  SimPairTransport a_{net_, pairs_, "A", 30'000};
  SimPairTransport b_{net_, pairs_, "B", 30'000};
  SimDial dial_a_{net_, "A"};
  SimCircuitReach reach_a_{net_, "A"};
  SimReceiver a_got_{sim_, "A"};
  SimReceiver b_got_{sim_, "B"};
  SimSender a_send_{
      sim_, "A", [this](const SimPacket& p) { (void)a_.SendMedia(0, p.payload, p.seq, 0, p.instance, p.capture_ts); }};
  SimSender b_send_{
      sim_, "B", [this](const SimPacket& p) { (void)b_.SendMedia(0, p.payload, p.seq, 0, p.instance, p.capture_ts); }};
};

TEST_F(SimPairTest, AnOpenPairConnectsDirectAndFramesFlowBothWays) {
  auto connected = Connect();
  ASSERT_TRUE(connected && *connected);
  EXPECT_EQ(a_.ActiveLinkKind(), LiveLinkKind::Direct);
  EXPECT_EQ(b_.ActiveRemotePeerId(), "peerA");
  EXPECT_EQ(sim_.Trace().Text(),
            "+40 A dialed B\n"
            "+40 A hello call:pair to B direct\n"
            "+60 B hello-in call:pair from A\n"
            "+60 B pair live call:pair direct\n"
            "+60 B connected\n"
            "+80 A pair live call:pair direct\n"
            "+80 A connected\n");
  a_send_.Start();
  b_send_.Start();
  sim_.Advance(400);
  EXPECT_EQ(b_got_.From("A"), 10u) << "sent at 0, 40, ... 360; 20 ms each";
  EXPECT_EQ(a_got_.From("B"), 10u);
}

TEST_F(SimPairTest, PunchNeededDialsInVainThenPunches) {
  net_.SetNat("A", "B", SimNat::PunchNeeded);
  net_.SetLinkUp("A", "B", false, SimPathKind::Relayed); // no circuit either: the punch is what is left
  auto connected = Connect();
  ASSERT_TRUE(connected && *connected);
  EXPECT_EQ(a_.ActiveLinkKind(), LiveLinkKind::Direct);
  EXPECT_EQ(sim_.Trace().Count("A", "reached B direct"), 1u);
  EXPECT_EQ(sim_.ElapsedMs(), 3000 + 80 + 40) << "the dial's timeout, the punch, the hello";
}

TEST_F(SimPairTest, CircuitOnlyRidesTheRelayedPath) {
  net_.SetNat("A", "B", SimNat::CircuitOnly);
  auto connected = Connect();
  ASSERT_TRUE(connected && *connected);
  EXPECT_EQ(a_.ActiveLinkKind(), LiveLinkKind::Relayed);
  b_send_.Start();
  sim_.Advance(200);
  EXPECT_EQ(a_got_.From("B"), 4u) << "60 ms each way: sent at 0..120, the one at 160 still on its way";
}

TEST_F(SimPairTest, AHelloWithoutAKeyIsRefused) {
  b_.SetInboundHandler(
      AnswerInline([](LivePairConnectParams& params, LivePairCallbacks&) { params.media_key.clear(); }));
  auto connected = Connect();
  ASSERT_TRUE(connected.has_value());
  EXPECT_EQ(connected->error().GetCode(), LiveTransportErr::HelloRejected);
  EXPECT_FALSE(a_.IsActive());
}

TEST_F(SimPairTest, ALostPathComesBackByAMigrateWithinTheWindow) {
  ASSERT_TRUE(Connect().value());
  a_send_.Start();
  sim_.Advance(200);
  const size_t before = b_got_.From("A");
  net_.SetLinkUp("A", "B", false);
  sim_.Advance(1000);
  EXPECT_EQ(sim_.Trace().Count("A", "path lost (up)"), 1u);
  EXPECT_EQ(sim_.Trace().Count("B", "path lost (up)"), 1u);
  EXPECT_EQ(b_got_.From("A"), before) << "nothing gets through";

  net_.SetLinkUp("A", "B", true);
  std::optional<mesh::IChatPeerLinks::LinkRoe> dialed;
  dial_a_.EnsureAssociation("peerB", [&](mesh::IChatPeerLinks::LinkRoe r) { dialed = std::move(r); });
  ASSERT_TRUE(sim_.AdvanceUntil([&] { return dialed.has_value(); }, 1000));
  std::optional<Roe<void>> moved;
  a_.MigrateTo(LiveLinkKind::Direct, [&](Roe<void> r) { moved = std::move(r); });
  ASSERT_TRUE(sim_.AdvanceUntil([&] { return moved.has_value(); }, 1000));
  EXPECT_TRUE(*moved);
  EXPECT_EQ(sim_.Trace().Count("A", "path direct (up)"), 1u);
  EXPECT_EQ(sim_.Trace().Count("B", "path direct (up)"), 1u);
  sim_.Advance(400);
  EXPECT_GT(b_got_.From("A"), before + 5) << "frames flow again";
  sim_.Advance(40'000);
  EXPECT_EQ(sim_.Trace().Count("", "failed (up)"), 0u) << "no window runs out on a restored call";
}

TEST_F(SimPairTest, NoPathWithinTheWindowDropsTheSessionAtBothEnds) {
  ASSERT_TRUE(Connect().value());
  net_.SetLinkUp("A", "B", false);
  sim_.Advance(29'999);
  EXPECT_EQ(sim_.Trace().Count("", "failed (up)"), 0u);
  sim_.Advance(1);
  EXPECT_EQ(sim_.Trace().Count("A", "failed (up) sim: no path within the reconnect window"), 1u);
  EXPECT_EQ(sim_.Trace().Count("B", "failed (up) sim: no path within the reconnect window"), 1u);
  EXPECT_FALSE(a_.IsActive());
}

TEST_F(SimPairTest, AStandbyTakesOverWhenThePathGoes) {
  ASSERT_TRUE(Connect().value());
  std::optional<mesh::CircuitReachRoe> relayed;
  reach_a_.TryEnsureRelayedAsync(
      "peerB", [&](mesh::CircuitReachRoe r) { relayed = std::move(r); }, mesh::CircuitStandbyPriority::None);
  ASSERT_TRUE(sim_.AdvanceUntil([&] { return relayed.has_value(); }, 1000));
  std::optional<Roe<void>> added;
  a_.AddStandby(LiveLinkKind::Relayed, [&](Roe<void> r) { added = std::move(r); });
  ASSERT_TRUE(sim_.AdvanceUntil([&] { return added.has_value(); }, 1000));
  ASSERT_TRUE(*added);
  net_.SetLinkUp("A", "B", false);
  sim_.RunUntilIdle();
  EXPECT_EQ(a_.ActiveLinkKind(), LiveLinkKind::Relayed);
  EXPECT_EQ(sim_.Trace().Count("A", "path relayed (up)"), 1u);
  EXPECT_EQ(sim_.Trace().Count("", "path lost (up)"), 0u);
}

TEST_F(SimPairTest, ADirectLinkThatComesUpUnderARelayedSessionTakesTheOfferersSession) {
  net_.SetNat("A", "B", SimNat::CircuitOnly);
  ASSERT_TRUE(Connect(/*offerer=*/true).value());
  ASSERT_EQ(a_.ActiveLinkKind(), LiveLinkKind::Relayed);
  net_.SetNat("A", "B", SimNat::PunchNeeded); // a punch gets through now
  std::optional<mesh::CircuitReachRoe> punched;
  reach_a_.TryUpgradeToDirectAsync("peerB", [&](mesh::CircuitReachRoe r) { punched = std::move(r); });
  ASSERT_TRUE(sim_.AdvanceUntil([&] { return a_.ActiveLinkKind() == LiveLinkKind::Direct; }, 1000))
      << sim_.Trace().Text();
  EXPECT_TRUE(punched && *punched);
  EXPECT_EQ(sim_.Trace().Count("A", "migrate call:pair direct"), 1u) << "the offerer moved the call onto it";
  EXPECT_EQ(sim_.Trace().Count("A", "path direct (up)"), 1u);
  EXPECT_EQ(sim_.Trace().Count("B", "path direct (up)"), 1u);
}

TEST_F(SimPairTest, ADirectLinkUnderARelayedSessionIsLeftAloneWhenThePolicySaysSo) {
  net_.SetNat("A", "B", SimNat::CircuitOnly);
  ASSERT_TRUE(Connect(/*offerer=*/true).value());
  a_.SetAutoMigrateToDirect(false); // a pair whose relay anchors the call (K013)
  net_.SetNat("A", "B", SimNat::PunchNeeded);
  std::optional<mesh::CircuitReachRoe> punched;
  reach_a_.TryUpgradeToDirectAsync("peerB", [&](mesh::CircuitReachRoe r) { punched = std::move(r); });
  sim_.Advance(1000);
  ASSERT_TRUE(punched && *punched);
  EXPECT_EQ(a_.ActiveLinkKind(), LiveLinkKind::Relayed);
  EXPECT_EQ(sim_.Trace().Count("A", "migrate"), 0u);
}

TEST_F(SimPairTest, RoamingLosesThePathAtBothEnds) {
  ASSERT_TRUE(Connect().value());
  net_.MoveEndpoint("A", "172.16.0.5");
  sim_.RunUntilIdle();
  EXPECT_EQ(sim_.Trace().Count("A", "path lost (up)"), 1u);
  EXPECT_EQ(sim_.Trace().Count("B", "path lost (up)"), 1u);
  EXPECT_FALSE(dial_a_.IsConnected("peerB")) << "the association went with the address";
}

TEST(SimEngineTest, TheSenderSendsEvery40MsOfManualTimeAndItsPayloadNamesIt) {
  LiveSim sim(1);
  SimReceiver got(sim, "B");
  std::vector<uint32_t> stamps;
  SimSender sender(sim, "A", [&](const SimPacket& p) {
    stamps.push_back(p.capture_ts);
    got.Deliver(p.payload);
  });
  sender.Start();
  sim.Advance(119);
  EXPECT_EQ(stamps, (std::vector<uint32_t>{0, 40, 80}));
  sender.Stop();
  sim.Advance(1000);
  EXPECT_EQ(sender.Sent(), 3u);
  EXPECT_EQ(got.SeqsFrom("A"), (std::vector<uint32_t>{1, 2, 3}));
  std::string who;
  uint32_t seq = 0;
  EXPECT_FALSE(SimSender::ParsePayload({1, 2, 3}, who, seq));
  EXPECT_EQ(sim.Trace().Text(),
            "+0 A sending\n+0 B got A #1\n+40 B got A #2\n+80 B got A #3\n+119 A stopped sending\n");
}

} // namespace
} // namespace pbr::live_testing
