// Reaching peers directly (PeerAccess): the transports go on the links behind the disclosure gate and come off them,
// where peers listen reaches the dial book (ranked, undialable hosts dropped, ADP lists at once), and warming a link is
// a task on the io lane that does nothing once the links are gone (#816).
#include "feature/delivery/PeerAccess.h"

#include "core/people/ContactTypes.h"
#include "mesh/reachability/Reachability.h"

#include <gtest/gtest.h>

#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr {
namespace {

using Addrs = std::vector<std::string>;

/** Peer links that record what is booked, which handlers are set, and the warm and dial calls. */
class RecordingLinks final : public mesh::IChatPeerLinks {
public:
  std::optional<std::string> PreferredMultiaddr(const std::string& peer_id) const override {
    const auto it = preferred.find(peer_id);
    return it == preferred.end() ? std::nullopt : std::optional<std::string>(it->second);
  }
  Roe<void> RegisterEndpoint(const std::string& peer_key, const std::string& multiaddr) override {
    one_by_one.emplace_back(peer_key, multiaddr);
    return {};
  }
  Roe<void> RegisterEndpoints(const std::string& peer_key, const std::vector<std::string>& multiaddrs) override {
    lists.emplace_back(peer_key, multiaddrs);
    return {};
  }
  void EnsureAssociation(const std::string& peer_key, LinkCb on_complete) override {
    dialled.push_back(peer_key);
    if (on_complete) {
      on_complete({});
    }
  }
  void OpenChannel(const std::string&, const std::string&, pp::amp::ChannelPolicy, ChannelCb) override {}
  void EstablishNestedOverCarrier(const std::string&, std::shared_ptr<pp::amp::ChannelSession>, bool, LinkCb) override {
  }
  void SetProtocolHandler(const std::string& protocol_id, ProtocolHandler) override { handlers.insert(protocol_id); }
  void RemoveProtocolHandler(const std::string& protocol_id) override { handlers.erase(protocol_id); }
  mesh::MeshPeerLinkSnapshot GetLinkSnapshot(const std::string& peer_key) const override {
    mesh::MeshPeerLinkSnapshot snap;
    snap.has_endpoint = with_endpoint.contains(peer_key);
    return snap;
  }
  pp::amp::LinkSnapshotEx SnapshotByPeerId(const std::string&) const override { return {}; }
  bool IsConnected(const std::string& peer_key) const override { return connected.contains(peer_key); }
  bool IsReachable(const std::string& peer_id) const override { return connected.contains(peer_id); }
  void MarkWarm(const std::string& peer_key) override { warmed.push_back(peer_key); }
  void WhenChannelOpen(const std::string&, uint32_t, int64_t, std::function<void(bool)> done) override {
    if (done) {
      done(false);
    }
  }
  std::shared_ptr<pp::amp::ChannelSession> BindChannel(const std::string&, uint32_t, pp::amp::ChannelPolicy,
                                                       pp::amp::ChannelSession::FrameHandler,
                                                       pp::amp::ChannelSession::ClosedCallback) override {
    return nullptr;
  }
  std::shared_ptr<pp::amp::ChannelSession> BindChannelOnLink(pp::amp::LinkHandle, uint32_t, pp::amp::ChannelPolicy,
                                                             pp::amp::ChannelSession::FrameHandler,
                                                             pp::amp::ChannelSession::ClosedCallback) override {
    return nullptr;
  }

  std::map<std::string, std::string> preferred;
  std::set<std::string> with_endpoint;
  std::set<std::string> connected;
  std::set<std::string> handlers;
  std::vector<std::pair<std::string, std::string>> one_by_one;
  std::vector<std::pair<std::string, Addrs>> lists;
  std::vector<std::string> dialled;
  std::vector<std::string> warmed;
};

const std::string kPublic = "/ip4/203.0.113.7/udp/443/adp/2/p2p/12D3KooWBob";
const std::string kPublic2 = "/ip4/203.0.113.8/udp/443/adp/2/p2p/12D3KooWBob";
const std::string kWildcard = "/ip4/0.0.0.0/udp/443/adp/2/p2p/12D3KooWBob";
const std::string kNotAdp = "/ip4/203.0.113.9/tcp/4001/p2p/12D3KooWBob";

Addrs Ranked(const Addrs& addrs) {
  return mesh::RankAmpDialMultiaddrs(addrs, mesh::CollectAmpDialLocalContext());
}

TEST(PeerReachTest, TheTransportsRideTheGatedLinksAndComeOffThem) {
  RecordingLinks links;
  mesh::AddressDisclosureGate gate;
  PeerAccess reach;
  reach.SetAddressDisclosure(&gate);
  EXPECT_FALSE(reach.Attached());
  EXPECT_EQ(reach.PeopleLinks(), nullptr);
  ASSERT_TRUE(reach.Attach(&links));
  EXPECT_TRUE(reach.Attached());
  EXPECT_EQ(reach.Links(), &links);
  ASSERT_NE(reach.PeopleLinks(), nullptr);
  EXPECT_NE(reach.PeopleLinks(), &links) << "people-facing traffic goes through the disclosure gate";
  EXPECT_NE(reach.DirectChat(), nullptr);
  EXPECT_NE(reach.AccountCards(), nullptr);
  EXPECT_EQ(links.handlers.size(), 2u) << "direct chat and the account cards";
  EXPECT_TRUE(reach.Attach(&links)) << "the same links again: kept";
  EXPECT_EQ(links.handlers.size(), 2u);

  reach.Detach();
  EXPECT_FALSE(reach.Attached());
  EXPECT_TRUE(links.handlers.empty()) << "their handlers come off before the mesh goes";
  EXPECT_EQ(reach.DirectChat(), nullptr);
  EXPECT_EQ(reach.AccountCards(), nullptr);
  EXPECT_EQ(reach.PeopleLinks(), nullptr);
}

TEST(PeerReachTest, WithNoGateThePeopleLinksAreThePlainOnesAndNoLinksIsNoAttach) {
  RecordingLinks links; // first: the links outlive what is attached to them, as the mesh does
  PeerAccess reach;
  EXPECT_FALSE(reach.Attach(nullptr));
  EXPECT_FALSE(reach.Attached());
  ASSERT_TRUE(reach.Attach(&links));
  EXPECT_EQ(reach.PeopleLinks(), &links);
}

TEST(PeerReachTest, ReachAndLinkAreTheDirectChatsAndNothingWhileDetached) {
  RecordingLinks links;
  links.connected.insert("12D3KooWBob");
  PeerAccess reach;
  EXPECT_FALSE(reach.Reaches("12D3KooWBob"));
  EXPECT_FALSE(reach.LinkedTo("12D3KooWBob"));
  ASSERT_TRUE(reach.Attach(&links));
  EXPECT_TRUE(reach.LinkedTo("12D3KooWBob"));
  EXPECT_TRUE(reach.Reaches("12D3KooWBob"));
  EXPECT_FALSE(reach.LinkedTo("12D3KooWCarol"));
}

TEST(PeerReachTest, UndialableAdpHostsNeverReachTheDialBook) {
  RecordingLinks links;
  PeerAccess reach;
  ASSERT_TRUE(reach.Attach(&links));
  reach.RegisterEndpoint("bob", kWildcard);
  EXPECT_TRUE(links.one_by_one.empty());
  reach.RegisterEndpoint("bob", kPublic);
  EXPECT_EQ(links.one_by_one, (std::vector<std::pair<std::string, std::string>>{{"bob", kPublic}}));
  reach.RegisterEndpoints("bob", {kWildcard, kPublic, kPublic2, ""});
  ASSERT_EQ(links.lists.size(), 1u) << "an ADP list goes in at once, best first (B28)";
  EXPECT_EQ(links.lists[0].second, (Addrs{kPublic, kPublic2}));
  reach.RegisterEndpoints("bob", {kWildcard});
  reach.RegisterEndpoints("", {kPublic});
  EXPECT_EQ(links.lists.size(), 1u) << "nothing usable, or no key: nothing booked";
}

TEST(PeerReachTest, AListWithAnotherKindOfAddressIsBookedWorstFirst) {
  RecordingLinks links;
  mesh::AddressDisclosureGate gate;
  PeerAccess reach;
  reach.SetAddressDisclosure(&gate);
  ASSERT_TRUE(reach.Attach(&links));
  reach.RegisterEndpoints("bob", {kPublic, kNotAdp});
  EXPECT_TRUE(links.lists.empty());
  // The last one booked is the preferred: the best (first) goes in last. The other kind goes through the gated links,
  // which book it as it is (booking an address discloses nothing).
  EXPECT_EQ(links.one_by_one, (std::vector<std::pair<std::string, std::string>>{{"bob", kNotAdp}, {"bob", kPublic}}));
}

TEST(PeerReachTest, NothingIsBookedWhileDetached) {
  RecordingLinks links;
  PeerAccess reach;
  reach.RegisterEndpoint("bob", kPublic);
  reach.RegisterEndpoints("bob", {kPublic});
  reach.RegisterBootstrapPeers({kPublic});
  ASSERT_TRUE(reach.Attach(&links));
  reach.Detach();
  reach.RegisterEndpoint("bob", kPublic);
  EXPECT_TRUE(links.one_by_one.empty());
  EXPECT_TRUE(links.lists.empty());
}

TEST(PeerReachTest, SeedsAreBookedUnderThePeerIdTheyName) {
  RecordingLinks links;
  PeerAccess reach;
  ASSERT_TRUE(reach.Attach(&links));
  reach.RegisterBootstrapPeers({kPublic, "/ip4/203.0.113.7/udp/443", ""});
  EXPECT_EQ(links.one_by_one, (std::vector<std::pair<std::string, std::string>>{{"12D3KooWBob", kPublic}}));
}

TEST(PeerReachTest, DirectoryNodesAreBookedRankedForThisDevice) {
  RecordingLinks links;
  PeerAccess reach;
  ASSERT_TRUE(reach.Attach(&links));
  mesh::MeshDirectoryNode node;
  node.peer_id = "12D3KooWNode";
  node.multiaddrs = {kPublic2, kPublic};
  mesh::MeshDirectoryNode bare;
  bare.peer_id = "12D3KooWBare";
  mesh::MeshDirectoryNode unnamed;
  unnamed.multiaddrs = {kPublic};
  reach.RegisterNodeEndpoints({node, bare, unnamed});
  const Addrs ranked = Ranked(node.multiaddrs);
  ASSERT_FALSE(ranked.empty());
  ASSERT_EQ(links.lists.size(), 1u) << "a node with no addresses or no PeerId is skipped";
  EXPECT_EQ(links.lists[0], (std::pair<std::string, Addrs>{"12D3KooWNode", ranked}));

  reach.RegisterRankedEndpoints("12D3KooWDht", {kPublic2, kPublic}); // a DHT answer
  ASSERT_EQ(links.lists.size(), 2u);
  EXPECT_EQ(links.lists[1], (std::pair<std::string, Addrs>{"12D3KooWDht", ranked}));
}

TEST(PeerReachTest, AContactsAddressesAreBookedUnderItsAccount) {
  RecordingLinks links;
  PeerAccess reach;
  ASSERT_TRUE(reach.Attach(&links));
  Contact bob;
  bob.ids = {mesh::ContactId{.kind = mesh::ContactIdKind::Account, .value = "acct-bob", .primary = true}};
  bob.multiaddrs = {kPublic2, kPublic};
  reach.RegisterContactEndpoints(bob);
  ASSERT_EQ(links.lists.size(), 1u);
  EXPECT_EQ(links.lists[0], (std::pair<std::string, Addrs>{"acct-bob", Ranked(bob.multiaddrs)}));

  Contact nobody; // no Account ID: no dial key
  nobody.multiaddrs = {kPublic};
  reach.RegisterContactEndpoints(nobody);
  EXPECT_EQ(links.lists.size(), 1u);
}

TEST(PeerReachTest, WarmingIsALaneTaskThatDoesNothingOnceTheLinksAreGone) {
  RecordingLinks links;
  links.with_endpoint.insert("bob");
  std::vector<std::function<void()>> lane;
  PeerAccess reach;
  ASSERT_TRUE(reach.Attach(&links, {}, {}, [&lane](std::function<void()> task) { lane.push_back(std::move(task)); }));
  reach.WarmByKey("bob");
  EXPECT_EQ(links.warmed, (std::vector<std::string>{"bob"})) << "the warm mark goes on at once";
  EXPECT_TRUE(links.dialled.empty()) << "the dial waits for the lane: the caller never takes the io lock";
  ASSERT_EQ(lane.size(), 1u);
  lane[0]();
  EXPECT_EQ(links.dialled, (std::vector<std::string>{"bob"}));

  reach.WarmByKey("bob");
  ASSERT_EQ(lane.size(), 2u);
  reach.Detach();
  lane[1]();
  EXPECT_EQ(links.dialled.size(), 1u) << "queued before the detach, run after it: touches nothing";
  reach.WarmByKey("bob");
  EXPECT_EQ(lane.size(), 2u) << "detached: nothing to warm";
}

TEST(PeerReachTest, WithNoLaneTheWarmUpRunsInPlaceAndOnlyForAPeerWithAnEndpoint) {
  RecordingLinks links;
  links.with_endpoint.insert("bob");
  PeerAccess reach;
  ASSERT_TRUE(reach.Attach(&links));
  EXPECT_FALSE(reach.PostToLinks("a test task", [](mesh::IChatPeerLinks&) {}));
  reach.WarmByKey("bob");
  reach.WarmByKey("carol"); // marked, not dialled: nowhere to dial
  EXPECT_EQ(links.dialled, (std::vector<std::string>{"bob"}));
  EXPECT_EQ(links.warmed, (std::vector<std::string>{"bob", "carol"}));
}

TEST(PeerReachTest, AnAccountIsReachedOverALinkToADeviceItsOwnerNames) {
  RecordingLinks links;
  PeerAccess reach;
  std::vector<std::string> devices_asked;
  reach.SetPorts(PeerAccess::Ports{.inbound = {}, .devices_of = [&devices_asked](const std::string& account) {
                                     devices_asked.push_back(account);
                                     return std::vector<std::string>{"12D3KooWBob"};
                                   }});
  ASSERT_TRUE(reach.Attach(&links));
  EXPECT_FALSE(reach.LinkedTo("acct-bob"));
  links.connected.insert("12D3KooWBob");
  EXPECT_TRUE(reach.LinkedTo("acct-bob")) << "a link to one of the devices its kept card lists";
  EXPECT_TRUE(reach.Reaches("acct-bob"));
  EXPECT_FALSE(devices_asked.empty());
  EXPECT_EQ(devices_asked.front(), "acct-bob");
}

} // namespace
} // namespace pbr
