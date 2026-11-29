#include "domain/delivery/AmpAccountCardTransport.h"

#include "mesh/testing/mesh_test_harness.h"
#include "common/MeshAlias.h"

#include <gtest/gtest.h>
#include <sodium.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <functional>
#include <string>
#include <vector>

namespace pbr {
namespace {

TEST(AmpAccountCardTransportTest, OneRequestOneAnswerNamingTheAskingDevice) {
  ASSERT_GE(sodium_init(), 0);
  auto created = mesh::test::AmpMeshHarness::Create();
  ASSERT_TRUE(static_cast<bool>(created));
  auto harness = std::move(*created);
  ASSERT_TRUE(static_cast<bool>(harness->chat_a().RegisterEndpoint("b", harness->ma_b)));
  ASSERT_TRUE(static_cast<bool>(harness->chat_b().RegisterEndpoint("a", harness->ma_a)));
  AmpAccountCardTransport a(
      harness->chat_a(), [&] { harness->PumpBoth(); }, {}, harness->MakePostIoA(), harness->MakePostAfterA());
  AmpAccountCardTransport b(
      harness->chat_b(), [&] { harness->PumpBoth(); }, {}, harness->MakePostIoB(), harness->MakePostAfterB());
  a.Start();
  b.Start();

  std::string asked_by;
  b.SetAnswer([&](const AccountCardRequest& request, const std::string& remote_peer_id) {
    asked_by = remote_peer_id;
    return AccountCardReply{.key_card = KeyCard{.account_id = request.account_id,
                                                .signing_public_key_b64 = "s",
                                                .kem_public_key_b64 = "k",
                                                .kem_binding_b64 = "b"}};
  });

  std::mutex mu;
  std::condition_variable cv;
  std::optional<Roe<AccountCardReply>> got;
  a.FetchAsync("b", AccountCardRequest{.account_id = "account:bob"}, [&](Roe<AccountCardReply> reply) {
    std::lock_guard lock(mu);
    got = std::move(reply);
    cv.notify_one();
  });
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
  while (std::chrono::steady_clock::now() < deadline) {
    harness->PumpBoth();
    std::unique_lock lock(mu);
    if (cv.wait_for(lock, std::chrono::milliseconds(10), [&] { return got.has_value(); })) {
      break;
    }
  }
  ASSERT_TRUE(got.has_value());
  ASSERT_TRUE(*got) << got->error().message;
  ASSERT_TRUE((*got)->key_card.has_value());
  EXPECT_EQ((*got)->key_card->account_id, "account:bob");
  EXPECT_EQ(asked_by, harness->peer_id_a) << "the server sees the link's authenticated PeerId";
  a.Stop();
  b.Stop();
}

// #816: a reply arrives on the io lane; what the caller does with it (verify the card, write the card store and
// contacts.json) runs on the worker, never inside the lane's turn.
TEST(AmpAccountCardTransportTest, TheCallersContinuationRunsOnTheWorkerNotTheLane) {
  ASSERT_GE(sodium_init(), 0);
  auto created = mesh::test::AmpMeshHarness::Create();
  ASSERT_TRUE(static_cast<bool>(created));
  auto harness = std::move(*created);
  ASSERT_TRUE(static_cast<bool>(harness->chat_a().RegisterEndpoint("b", harness->ma_b)));
  ASSERT_TRUE(static_cast<bool>(harness->chat_b().RegisterEndpoint("a", harness->ma_a)));
  std::mutex queue_mu;
  std::vector<std::function<void()>> worker_queue; // the test is the worker: it runs these after pumping
  AmpAccountCardTransport a(
      harness->chat_a(), [&] { harness->PumpBoth(); },
      [&](std::function<void()> task) {
        std::lock_guard lock(queue_mu);
        worker_queue.push_back(std::move(task));
      },
      harness->MakePostIoA(), harness->MakePostAfterA());
  AmpAccountCardTransport b(
      harness->chat_b(), [&] { harness->PumpBoth(); }, {}, harness->MakePostIoB(), harness->MakePostAfterB());
  a.Start();
  b.Start();
  b.SetAnswer([](const AccountCardRequest& request, const std::string&) {
    return AccountCardReply{.key_card = KeyCard{.account_id = request.account_id,
                                                .signing_public_key_b64 = "s",
                                                .kem_public_key_b64 = "k",
                                                .kem_binding_b64 = "b"}};
  });

  bool on_worker = false;
  std::optional<bool> answered_on_worker;
  a.FetchAsync("b", AccountCardRequest{.account_id = "account:bob"},
               [&](Roe<AccountCardReply> reply) { answered_on_worker = on_worker && static_cast<bool>(reply); });
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
  bool queued = false;
  while (!queued && std::chrono::steady_clock::now() < deadline) {
    harness->PumpBoth();
    std::lock_guard lock(queue_mu);
    queued = !worker_queue.empty();
  }
  ASSERT_TRUE(queued) << "the reply never came";
  EXPECT_FALSE(answered_on_worker.has_value()) << "the continuation ran inside the lane's turn";
  std::vector<std::function<void()>> tasks;
  {
    std::lock_guard lock(queue_mu);
    tasks.swap(worker_queue);
  }
  on_worker = true;
  for (auto& task : tasks) {
    task();
  }
  on_worker = false;
  ASSERT_TRUE(answered_on_worker.has_value());
  EXPECT_TRUE(*answered_on_worker);
  a.Stop();
  b.Stop();
}

} // namespace
} // namespace pbr
