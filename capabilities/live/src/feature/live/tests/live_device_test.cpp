// live-sessions S3: this device's live side (LiveDevice, LS006) — the media seat, the pair doorway, the mesh's relay
// client as a published view with its send port; reset as new when the product that held it lets go.
#include "feature/live/LiveDevice.h"
#include "feature/live/testing/PairLegFakes.h"
#include "feature/live/testing/SimNet.h"
#include "feature/live/testing/SimRelay.h"

#include "domain/call_media/MonotonicClock.h"

#include <gtest/gtest.h>

#include <memory>
#include "common/MeshAlias.h"

namespace pbr::live_testing {
namespace {

class LiveDeviceTest : public ::testing::Test {
protected:
  void SetUp() override {
    net_.AddEndpoint("relay", "peerRelay", "1.2.3.4");
    net_.AddEndpoint("A", "peerA", "10.0.0.1");
    net_.Connect("A", "relay", SimLinkSpec{25, 0, 0});
    relays_.Add(relay_);
  }
  void TearDown() override { relays_.Remove(relay_); }

  mesh::MediaRelayAttachPorts PortsOnto(SimRelayClient& client) {
    mesh::MediaRelayAttachPorts ports;
    ports.relay = &client;
    return ports;
  }

  LiveSim sim_{23};
  SimNet net_{sim_};
  SimRelays relays_;
  SimRelay relay_{net_, SimRelaySpec{"relay", 4}};
  LiveDevice device_;
};

TEST_F(LiveDeviceTest, ARewiredRelayClosesTheOldPortFirstAndPublishesTheNew) {
  EXPECT_EQ(device_.Relay()->ports.relay, nullptr) << "no relay client yet";
  EXPECT_EQ(device_.Relay()->send, nullptr);
  SimRelayClient first(net_, relays_, "A");
  device_.SetRelay(PortsOnto(first));
  const std::shared_ptr<const LiveRelayView> view = device_.Relay();
  ASSERT_NE(view->send, nullptr);
  EXPECT_TRUE(view->send->IsOpen());
  EXPECT_EQ(view->ports.relay, &first);

  SimRelayClient second(net_, relays_, "A");
  device_.SetRelay(PortsOnto(second));
  EXPECT_FALSE(view->send->IsOpen()) << "a view loaded before the rewire holds a closed port: nothing reaches the old";
  EXPECT_FALSE(view->send->Send(mesh::MediaDataFrame{}));
  EXPECT_EQ(device_.Relay()->ports.relay, &second);
  EXPECT_TRUE(device_.Relay()->send->IsOpen());

  device_.SetRelay({}); // the mesh stops
  EXPECT_EQ(device_.Relay()->send, nullptr);
}

TEST_F(LiveDeviceTest, ItsDoorwayIsReplacedWithThePairTransportAndDropped) {
  FakePairTransport transport;
  CallMediaDoorway& first = device_.BuildDoorway(transport, MonotonicClock::Process());
  EXPECT_EQ(device_.Doorway(), &first);
  CallMediaDoorway& second = device_.BuildDoorway(transport, MonotonicClock::Process());
  EXPECT_EQ(device_.Doorway(), &second);
  device_.DropDoorway();
  EXPECT_EQ(device_.Doorway(), nullptr);
}

TEST_F(LiveDeviceTest, AResetIsANewDevice) {
  const uint64_t epoch_before = device_.Seat().Epoch();
  (void)device_.Seat().Acquire("session:1");
  EXPECT_TRUE(device_.Seat().IsBound("session:1"));
  FakePairTransport transport;
  (void)device_.BuildDoorway(transport, MonotonicClock::Process());
  SimRelayClient client(net_, relays_, "A");
  device_.SetRelay(PortsOnto(client));
  const std::shared_ptr<const LiveRelayView> view = device_.Relay();

  device_.Reset();
  EXPECT_FALSE(device_.Seat().IsBound("session:1")) << "a fresh seat";
  EXPECT_EQ(device_.Seat().Epoch(), epoch_before);
  EXPECT_EQ(device_.Doorway(), nullptr);
  EXPECT_EQ(device_.Relay()->ports.relay, nullptr);
  EXPECT_FALSE(view->send->IsOpen()) << "the relay's port closed";
}

} // namespace
} // namespace pbr::live_testing
