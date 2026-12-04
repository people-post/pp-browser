// Our node relays (node-relay NR4 step 5): a list beside My relays', keyed by relay id, at most four (the card's
// amp_relays bound), kept in our_node_relays.json.

#include "lib/delivery/OurNodeRelays.h"

#include "core/net/certificate/RelayOrigins.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <random>
#include <fstream>
#include <string>

#include "common/PbrCompat.h"

namespace pbr {
namespace {

namespace fs = std::filesystem;

RelayId IdOf(const uint8_t fill) {
  return RelayId::FromRaw(ByteVector(kRelayIdBytes, fill)).value();
}

OurNodeRelay RelayOf(const uint8_t fill) {
  return OurNodeRelay{
      .relay_id = IdOf(fill),
      .peer_id = "QmPeer" + std::to_string(fill),
      .addrs = {"/ip4/10.0.0." + std::to_string(fill) + "/udp/443/adp/2/p2p/QmPeer" + std::to_string(fill)},
      .owner = "account:me",
      .certificate_b64 = "Y2VydA=="};
}

TEST(OurNodeRelaysTest, TheKeyIsLowerCaseHexAnOriginKeyLeavesAlone) {
  const std::string key = NodeRelayKey(IdOf(0xAB));
  std::string hex;
  for (int i = 0; i < 32; ++i) {
    hex += "ab";
  }
  EXPECT_EQ(key, "node-relay:" + hex);
  EXPECT_TRUE(IsNodeRelayKey(key));
  EXPECT_FALSE(IsNodeRelayKey("https://relay.example.org/api/relay"));
  EXPECT_EQ(RelayOriginKey(key), key) << "inboxes and registrations key it as they key an origin";
  EXPECT_FALSE(SameRelay(key, NodeRelayKey(IdOf(0xAC))));
}

TEST(OurNodeRelaysTest, FourAtMostOnceEach) {
  OurNodeRelaysList list;
  for (uint8_t i = 1; i <= 4; ++i) {
    list = WithNodeRelayAdded(list, RelayOf(i)).value();
  }
  EXPECT_EQ(WithNodeRelayAdded(list, RelayOf(5)).error().message, RelayListProblemCode(RelayListProblem::Full));
  EXPECT_FALSE(WithNodeRelayAdded(OurNodeRelaysList{}, OurNodeRelay{.relay_id = IdOf(1)})) << "no PeerId";
  const OurNodeRelaysList one = WithNodeRelayAdded({}, RelayOf(1)).value();
  EXPECT_EQ(WithNodeRelayAdded(one, RelayOf(1)).error().message, RelayListProblemCode(RelayListProblem::AlreadyListed));
  EXPECT_TRUE(WithNodeRelayRemoved(one, IdOf(1)).value().relays.empty());
  EXPECT_EQ(WithNodeRelayRemoved(one, IdOf(2)).error().message, RelayListProblemCode(RelayListProblem::NotListed));
}

TEST(OurNodeRelaysTest, TheCardEntriesAndTheOnesWeOwn) {
  OurNodeRelaysList list = WithNodeRelayAdded({}, RelayOf(1)).value();
  OurNodeRelay friends = RelayOf(2);
  friends.owner = "account:friend";
  list = WithNodeRelayAdded(list, friends).value();
  const auto entries = list.CardEntries();
  ASSERT_EQ(entries.size(), 2u);
  EXPECT_EQ(entries[0].relay_id, IdOf(1));
  EXPECT_EQ(entries[0].hints, RelayOf(1).addrs);
  EXPECT_EQ(list.OwnedBy("account:me"), std::vector<RelayId>{IdOf(1)});
  EXPECT_TRUE(list.OwnedBy("").empty());
  EXPECT_EQ(list.FindKey(NodeRelayKey(IdOf(2)))->owner, "account:friend");
  EXPECT_EQ(list.FindKey("https://relay.example.org/api/relay"), nullptr);
}

TEST(OurNodeRelaysTest, TheFileReadsBackAndANewerAppsFileIsLeftAlone) {
  OurNodeRelaysList list = WithNodeRelayAdded({}, RelayOf(1)).value();
  list.relays[0].registration = RelayRegistrationRecord{.state = RelayRegistrationRecord::State::Registered,
                                                        .expires_at = "2027-03-01T00:00:00Z",
                                                        .registration_id = "r1",
                                                        .at_ms = 5};
  EXPECT_EQ(OurNodeRelaysFromJson(OurNodeRelaysToJson(list)), list);
  list.delivery = DeliveryMode::All;
  EXPECT_EQ(OurNodeRelaysFromJson(OurNodeRelaysToJson(list))->delivery, DeliveryMode::All)
      << "the person's choice kept";
  EXPECT_EQ(OurNodeRelaysFromJson(R"({"schema_version":1,"relays":[]})")->delivery, DeliveryMode::First)
      << "none written: first";
  list.delivery = DeliveryMode::First;

  const fs::path dir = fs::temp_directory_path() / ("node_relays_" + std::to_string(std::random_device{}()));
  fs::remove_all(dir);
  {
    OurNodeRelaysStore store(dir.string());
    EXPECT_TRUE(store.Load().relays.empty()) << "none kept: none";
    ASSERT_TRUE(store.Replace(list));
    store.Record(
        NodeRelayKey(IdOf(1)),
        RelayRegistrationRecord{.state = RelayRegistrationRecord::State::Failed, .reason = "unreachable", .at_ms = 9});
    store.Record("https://relay.example.org/api/relay", {}); // not ours: nothing
    ASSERT_TRUE(store.Replace(list)) << "a list taken before the record";
    EXPECT_EQ(store.List().relays[0].registration.reason, "unreachable") << "the newer record stays";
    store.KeepCertificate(IdOf(1), "bmV3ZXI=");
  }
  OurNodeRelaysStore again(dir.string());
  const OurNodeRelaysList read = again.Load();
  ASSERT_EQ(read.relays.size(), 1u);
  EXPECT_EQ(read.relays[0].certificate_b64, "bmV3ZXI=");
  EXPECT_EQ(read.relays[0].registration.state, RelayRegistrationRecord::State::Failed);

  {
    std::ofstream out(dir / "our_node_relays.json", std::ios::trunc);
    out << R"({"schema_version":2,"relays":[]})";
  }
  OurNodeRelaysStore newer(dir.string());
  EXPECT_TRUE(newer.Load().relays.empty());
  EXPECT_FALSE(newer.Replace(list)) << "a newer app's file is never written";
  fs::remove_all(dir);
}

} // namespace
} // namespace pbr
