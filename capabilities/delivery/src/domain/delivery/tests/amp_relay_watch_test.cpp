#include "domain/delivery/AmpRelayWatch.h"

#include "domain/delivery/AmpRelayTransport.h"
#include "core/net/RelayAudience.h"

#include "mesh/l4/shared/InboundReply.h"
#include "mesh/testing/mesh_test_harness.h"
#include "amp/L3/ChannelPolicy.h"
#include "amp/L3/ChannelSession.h"

#include <gtest/gtest.h>
#include <sodium.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "common/ValueJson.h"
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

namespace pbr {
namespace {

// A held `watch` (pp-specs contracts/relay/AMP.md § watch; NR4 step 4): B serves a relay that keeps each watch's
// channel and says mail, ping or no when the test tells it to; A watches it.

class AmpRelayWatchTest : public ::testing::Test {
protected:
  void SetUp() override {
    ASSERT_GE(sodium_init(), 0);
    auto created = mesh::test::AmpMeshHarness::Create();
    ASSERT_TRUE(static_cast<bool>(created));
    mesh_ = std::move(*created);
    mesh_->chat_b().SetProtocolHandler(
        kRpcRelayProtocolId, [this](pp::amp::LinkHandle link, const std::string&, const uint32_t channel_id) {
          pp::amp::ChannelPolicy policy = mesh::InboundReplyPolicy(pp::amp::ControlJsonChannelPolicy());
          policy.read_timeout = std::chrono::milliseconds{0};
          auto holder = std::make_shared<std::shared_ptr<pp::amp::ChannelSession>>();
          *holder = mesh_->chat_b().BindChannelOnLink(link, channel_id, policy,
                                                      [this, holder](Roe<std::vector<uint8_t>> frame) {
                                                        if (!frame || !*holder) {
                                                          return false;
                                                        }
                                                        std::lock_guard lock(mu_);
                                                        watches_.push_back(std::string(frame->begin(), frame->end()));
                                                        open_ = mesh::MakeInboundReply(*holder, mesh_->MakePostIoB());
                                                        return true;
                                                      });
        });
  }

  void TearDown() override {
    watch_.reset();
    {
      std::lock_guard lock(mu_);
      open_.reset();
    }
    mesh_->chat_b().RemoveProtocolHandler(kRpcRelayProtocolId);
    mesh_.reset();
  }

  AmpRelayWatch::Options Options() {
    AmpRelayWatch::Options options;
    options.links = &mesh_->chat_a();
    options.relay_peer_id = mesh_->peer_id_b;
    options.hints = {mesh_->ma_b};
    options.signed_body = [this]() -> Roe<Object> {
      Object body;
      body.set("requester_account_id", "account:me");
      body.set("signature", "sig" + std::to_string(++signed_));
      return body;
    };
    options.on_mail = [this] { ++mails_; };
    options.on_refused = [this](const RelayAnswer& answer) {
      std::lock_guard lock(mu_);
      refusals_.push_back(answer);
    };
    options.post_after = mesh_->MakePostAfterA();
    options.now_ms = [this] { return now_.load(); };
    options.first_retry_ms = 50;
    options.max_retry_ms = 400;
    options.silence_ms = 1000;
    return options;
  }

  void Pump(const std::function<bool()>& done) { mesh_->PumpUntil(done, 20000); }
  size_t Watches() {
    std::lock_guard lock(mu_);
    return watches_.size();
  }
  /** The relay says `frame` on the watch it holds. */
  void Say(const std::string& frame) {
    std::lock_guard lock(mu_);
    ASSERT_TRUE(open_);
    open_->Send(std::vector<uint8_t>(frame.begin(), frame.end()));
  }
  /** The relay closes the watch it holds. */
  void Close() {
    std::lock_guard lock(mu_);
    open_.reset();
  }

  std::unique_ptr<mesh::test::AmpMeshHarness> mesh_;
  std::unique_ptr<AmpRelayWatch> watch_;
  std::mutex mu_;
  std::vector<std::string> watches_;
  std::shared_ptr<mesh::InboundReply> open_;
  std::vector<RelayAnswer> refusals_;
  std::atomic<int> signed_{0};
  std::atomic<int> mails_{0};
  std::atomic<int64_t> now_{1'000'000};
};

TEST_F(AmpRelayWatchTest, AWatchIsASignedPollBodyAndMailOrItsOpeningAsksForAPoll) {
  watch_ = std::make_unique<AmpRelayWatch>(Options());
  watch_->Start();
  Pump([&] { return Watches() == 1 && watch_->Watching(); });
  ASSERT_EQ(Watches(), 1u);
  const auto request = TryParseObject(watches_[0]);
  ASSERT_TRUE(request);
  EXPECT_EQ(request->getString("op").value_or(""), "watch");
  ASSERT_NE(request->getObject("body"), nullptr);
  EXPECT_EQ(request->getObject("body")->getString("signature").value_or(""), "sig1");
  EXPECT_EQ(mails_.load(), 1) << "opened: poll, mail may have come meanwhile";

  Say(R"({"op":"ping"})");
  Say(R"({"op":"mail"})");
  Pump([&] { return mails_.load() == 2; });
  EXPECT_EQ(mails_.load(), 2) << "a ping asks for nothing; mail asks for a poll";
  EXPECT_EQ(Watches(), 1u) << "held: one watch";
}

TEST_F(AmpRelayWatchTest, AClosedWatchOpensAgainSignedAgain) {
  watch_ = std::make_unique<AmpRelayWatch>(Options());
  watch_->Start();
  Pump([&] { return Watches() == 1 && watch_->Watching(); });
  Close();
  Pump([&] { return Watches() == 2 && watch_->Watching(); });
  ASSERT_EQ(Watches(), 2u);
  EXPECT_EQ(TryParseObject(watches_[1])->getObject("body")->getString("signature").value_or(""), "sig2");
  EXPECT_EQ(mails_.load(), 2) << "each opening polls";
}

TEST_F(AmpRelayWatchTest, ARefusedWatchIsHeardAndWaitsItsBackOff) {
  watch_ = std::make_unique<AmpRelayWatch>(Options());
  watch_->Start();
  Pump([&] { return Watches() == 1; });
  Say(R"({"status":403,"code":"not_registered","body":{"error":"x"}})");
  Pump([&] {
    std::lock_guard lock(mu_);
    return !refusals_.empty();
  });
  ASSERT_EQ(refusals_.size(), 1u);
  EXPECT_EQ(refusals_[0].status, 403);
  EXPECT_EQ(RelayRefusalCode(refusals_[0].body), "not_registered");
  EXPECT_FALSE(watch_->Watching());
  Pump([&] { return Watches() == 2; });
  EXPECT_EQ(Watches(), 2u) << "opened again after the longest back-off (a 4xx)";
}

TEST_F(AmpRelayWatchTest, ASilentWatchOpensAgain) {
  watch_ = std::make_unique<AmpRelayWatch>(Options());
  watch_->Start();
  Pump([&] { return Watches() == 1 && watch_->Watching(); });
  now_ += 500;
  Say(R"({"op":"ping"})");
  // 20 s of Amp time with nothing more said: the link stays up (the watch keeps it warm; a cold link goes after 5 s),
  // and the silence check finds a frame heard within silence_ms on our clock.
  Pump([&] { return false; });
  EXPECT_EQ(Watches(), 1u);
  EXPECT_TRUE(watch_->Watching());
  now_ += 2000; // then nothing for longer than silence_ms
  Pump([&] { return Watches() == 2; });
  EXPECT_EQ(Watches(), 2u);
}

TEST_F(AmpRelayWatchTest, StoppedItOpensNothingMore) {
  watch_ = std::make_unique<AmpRelayWatch>(Options());
  watch_->Start();
  Pump([&] { return Watches() == 1 && watch_->Watching(); });
  watch_->Stop();
  EXPECT_FALSE(watch_->Watching());
  Close();
  Pump([&] { return false; });
  EXPECT_EQ(Watches(), 1u);
  EXPECT_EQ(mails_.load(), 1);
}

TEST(AmpRelayWatchNoLinksTest, WithoutLinksOrTimersItDoesNotStart) {
  AmpRelayWatch watch(AmpRelayWatch::Options{});
  watch.Start();
  EXPECT_FALSE(watch.Watching());
}

} // namespace
} // namespace pbr
