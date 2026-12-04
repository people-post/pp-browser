// Adding and removing our node relays (node-relay NR4 step 5): by the relay's link, checked over Amp first, our own
// relays only for now, and the services follow the list or the change is undone.

#include "feature/delivery/NodeRelaysWorkflow.h"

#include "core/crypto/CryptoUtil.h"
#include "core/crypto/MlDsa.h"
#include "core/error/AppError.h"
#include "core/net/certificate/RelayOwnership.h"
#include "core/crypto/TypedBlob.h"
#include "crypto/PeerId.h"

#include <gtest/gtest.h>
#include <sodium.h>

#include <filesystem>
#include <random>
#include <string>
#include <vector>

#include "common/PbrCompat.h"

namespace pbr {
namespace {

namespace fs = std::filesystem;

constexpr int64_t kNow = 1'800'000'000'000;
constexpr const char kMe[] = "account:me";

MlDsaKeyPair KeysOf(const uint8_t seed) {
  return MlDsa::GenerateKeyPairFromSeed(ByteVector(pp::crypto::kMlDsa65SeedBytes, seed)).value();
}

/** A relay at home: a 1-of-1 operator set, version 2 with the Amp binding only, `owner` its owner (or none). */
struct HomeRelay {
  uint8_t seed = 0x31;
  std::string owner = kMe;

  OperatorSet Set() const {
    return MakeOperatorSet(1, {TypedSigningPublicKey(KeysOf(seed).public_key).value()}).value();
  }
  std::string PeerId() const {
    return pp::crypto::PeerIdFromMlDsaPublicKey(KeysOf(static_cast<uint8_t>(seed + 1)).public_key).value();
  }
  RelayCertificate Certificate() const {
    RelayCertificateBody body{
        .founding = Set(),
        .changes = {},
        .sequence = 1,
        .issued_at = kNow - 1000,
        .expires_at = 0,
        .origins = {},
        .transport_key = TypedSigningPublicKey(KeysOf(static_cast<uint8_t>(seed + 1)).public_key).value(),
        .signing_key = TypedSigningPublicKey(KeysOf(0x7E).public_key).value(),
        .ext = {}};
    body.version = kRelayCertificateVersion2;
    body.bindings = kRelayBindingAmp;
    if (!owner.empty()) {
      body.ext = WithRelayOwner({}, owner).value();
    }
    const ByteVector blob =
        SignRelayCertificate(body, {{.signer_index = 0, .secret_key = KeysOf(seed).secret_key}}).value();
    return *ReceiveRelayCertificate(blob, RelayId{}, kNow, kRelayCertificateVersion2).certificate;
  }
  std::string Link() const {
    return EncodeRelayLink(
               NodeRelayLink{.peer_id = PeerId(), .relay_id = Set().Id(), .addrs = {"/ip4/10.0.0.2/udp/443/adp/2"}})
        .value();
  }
};

class NodeRelaysWorkflowTest : public ::testing::Test {
protected:
  void SetUp() override {
    ASSERT_GE(sodium_init(), 0);
    fs::remove_all(dir_);
    store_.Load();
  }
  void TearDown() override { fs::remove_all(dir_); }

  NodeRelaysWorkflow::Ports Ports() {
    NodeRelaysWorkflow::Ports ports;
    ports.main_device = [this] { return main_; };
    ports.account_id = [] { return std::string(kMe); };
    ports.identity = [this](const NodeRelayLink& link) -> Roe<RelayCertificate> {
      asked_.push_back(link);
      if (!identity_error_.message.empty()) {
        return identity_error_;
      }
      return relay_.Certificate();
    };
    ports.apply = [this]() -> Roe<void> {
      ++applied_;
      return apply_ok_ ? Roe<void>() : Roe<void>(Error("the services did not follow"));
    };
    ports.leave = [this](const OurNodeRelay& relay) { left_.push_back(relay.relay_id); };
    ports.changed = [this] { ++changed_; };
    return ports;
  }

  fs::path dir_ = fs::temp_directory_path() / ("node_relays_wf_" + std::to_string(std::random_device{}()));
  OurNodeRelaysStore store_{dir_.string()};
  HomeRelay relay_;
  bool main_ = true;
  bool apply_ok_ = true;
  Error identity_error_{""};
  std::vector<NodeRelayLink> asked_;
  std::vector<RelayId> left_;
  int applied_ = 0;
  int changed_ = 0;
};

TEST_F(NodeRelaysWorkflowTest, OurRelaysLinkAddsItCheckedAndTheServicesFollow) {
  NodeRelaysWorkflow workflow(store_, Ports());
  ASSERT_TRUE(workflow.Add("My relay at home: " + relay_.Link())) << "found inside a line";
  ASSERT_EQ(asked_.size(), 1u);
  EXPECT_EQ(asked_[0].peer_id, relay_.PeerId());
  const OurNodeRelaysList list = store_.List();
  ASSERT_EQ(list.relays.size(), 1u);
  EXPECT_EQ(list.relays[0].relay_id, relay_.Set().Id());
  EXPECT_EQ(list.relays[0].owner, kMe);
  EXPECT_EQ(list.relays[0].addrs, std::vector<std::string>{"/ip4/10.0.0.2/udp/443/adp/2/p2p/" + relay_.PeerId()});
  EXPECT_FALSE(list.relays[0].certificate_b64.empty());
  EXPECT_EQ(applied_, 1);
  EXPECT_EQ(changed_, 1);

  const auto status = workflow.Status();
  ASSERT_EQ(status.size(), 1u);
  EXPECT_TRUE(status[0].ours);
  EXPECT_EQ(status[0].owner, kMe);
  EXPECT_FALSE(status[0].polled);
  EXPECT_FALSE(status[0].reachable) << "not polled yet";
  workflow.NotePolled(status[0].key, false);
  EXPECT_TRUE(workflow.Status()[0].polled);
  EXPECT_FALSE(workflow.Status()[0].reachable) << "its poll failed";
  workflow.NotePolled(status[0].key, true);
  EXPECT_TRUE(workflow.Status()[0].reachable);

  EXPECT_EQ(workflow.Add(relay_.Link()).error().message, RelayListProblemCode(RelayListProblem::AlreadyListed));
  EXPECT_EQ(asked_.size(), 1u) << "the list's refusal before asking the relay";
}

TEST_F(NodeRelaysWorkflowTest, WhatIsNotOursOrNotProvenIsRefusedWithItsCode) {
  NodeRelaysWorkflow workflow(store_, Ports());
  EXPECT_EQ(workflow.Add("no link here").error().message, NodeRelaysWorkflow::kLinkUnreadable);

  relay_.owner = "account:friend";
  EXPECT_EQ(workflow.Add(relay_.Link()).error().message, NodeRelaysWorkflow::kNotOurs) << "a friend's: an invite";
  relay_.owner = "";
  EXPECT_EQ(workflow.Add(relay_.Link()).error().message, NodeRelaysWorkflow::kNotOurs) << "no owner";

  relay_.owner = kMe;
  identity_error_ = AppError::Network(Err::Network::Timeout, "no answer in time");
  EXPECT_EQ(workflow.Add(relay_.Link()).error().message, NodeRelaysWorkflow::kUnreachable);
  identity_error_ = AppError::Network(Err::Network::RelayIdentityUnavailable, "another PeerId");
  EXPECT_EQ(workflow.Add(relay_.Link()).error().message, NodeRelaysWorkflow::kIdentityUnavailable);
  EXPECT_TRUE(store_.List().relays.empty());
  EXPECT_EQ(applied_, 0);

  main_ = false;
  identity_error_ = Error("");
  EXPECT_EQ(workflow.Add(relay_.Link()).error().message, RelayListProblemCode(RelayListProblem::NotMainDevice));
}

TEST_F(NodeRelaysWorkflowTest, AFriendsRelayIsAddedFromItsOwnersInvite) {
  relay_.owner = "account:friend";
  NodeRelaysWorkflow workflow(store_, Ports());
  EXPECT_EQ(workflow.AcceptInvite(relay_.Set().Id()).error().message, NodeRelaysWorkflow::kNoInvite);
  EXPECT_EQ(workflow.Add(relay_.Link()).error().message, NodeRelaysWorkflow::kNotOurs) << "no invite held";

  OurNodeRelaysList list = store_.List();
  list.received.push_back(ReceivedInvite{
      .invite =
          RelayInvite{.relay_id = relay_.Set().Id(), .provider = "account:someone-else", .invitee_account_id = kMe},
      .link = FindRelayLink(relay_.Link()).value()});
  ASSERT_TRUE(store_.Replace(list));
  EXPECT_EQ(workflow.AcceptInvite(relay_.Set().Id()).error().message, NodeRelaysWorkflow::kNotOurs)
      << "an invite not from its owner admits nothing";

  list.received[0].invite.provider = "account:friend";
  ASSERT_TRUE(store_.Replace(list));
  ASSERT_TRUE(workflow.AcceptInvite(relay_.Set().Id())) << "by the link the invite came with";
  ASSERT_EQ(store_.List().relays.size(), 1u);
  EXPECT_EQ(store_.List().relays[0].owner, "account:friend");
  EXPECT_FALSE(workflow.Status()[0].ours);
}

TEST_F(NodeRelaysWorkflowTest, AChangeTheServicesDoNotFollowIsUndone) {
  apply_ok_ = false;
  NodeRelaysWorkflow workflow(store_, Ports());
  EXPECT_EQ(workflow.Add(relay_.Link()).error().message, NodeRelaysWorkflow::kNotApplied);
  EXPECT_TRUE(store_.List().relays.empty());
}

TEST_F(NodeRelaysWorkflowTest, TheDeliveryIsThePersonsChoiceOnTheMainDevice) {
  NodeRelaysWorkflow workflow(store_, Ports());
  EXPECT_EQ(workflow.Delivery(), DeliveryMode::First);
  ASSERT_TRUE(workflow.SetDelivery(DeliveryMode::All));
  EXPECT_EQ(workflow.Delivery(), DeliveryMode::All);
  EXPECT_EQ(applied_, 1) << "the card follows";
  ASSERT_TRUE(workflow.SetDelivery(DeliveryMode::All));
  EXPECT_EQ(applied_, 1) << "the same: nothing to follow";
  main_ = false;
  EXPECT_EQ(workflow.SetDelivery(DeliveryMode::First).error().message,
            RelayListProblemCode(RelayListProblem::NotMainDevice));
  OurNodeRelaysStore again(dir_.string());
  EXPECT_EQ(again.Load().delivery, DeliveryMode::All) << "kept";
}

TEST_F(NodeRelaysWorkflowTest, RemovingLeavesTheRelayFirstAndClosingRefusesChanges) {
  NodeRelaysWorkflow workflow(store_, Ports());
  ASSERT_TRUE(workflow.Add(relay_.Link()));
  ASSERT_TRUE(workflow.Remove(relay_.Set().Id()));
  EXPECT_EQ(left_, std::vector<RelayId>{relay_.Set().Id()}) << "our registration there is revoked";
  EXPECT_TRUE(store_.List().relays.empty());
  EXPECT_EQ(workflow.Remove(relay_.Set().Id()).error().message, RelayListProblemCode(RelayListProblem::NotListed));

  workflow.Close();
  EXPECT_EQ(workflow.Add(relay_.Link()).error().message, NodeRelaysWorkflow::kClosed);
  EXPECT_TRUE(workflow.Status().empty());
}

} // namespace
} // namespace pbr
