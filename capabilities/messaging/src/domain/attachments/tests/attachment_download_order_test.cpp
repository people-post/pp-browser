// B248: which queued download starts next. A tapped file first; then files from other people, first come first
// served; files the account's other devices sent come after them, but one of theirs after every three of the others'
// so they are never starved, and back to back when nothing else waits. Over the minute's automatic limits, files from
// anyone wait queued and start when the minute allows (Kenneth 2026-11-29: "慢慢下着呗"); a full store still makes them
// Download rows. A tap on a download's ring cancels it.
#include "lib/content/testing/InMemoryObjectIndex.h"
#include "domain/attachments/AttachmentFetchWorkflow.h"

#include "common/Utilities.h"
#include "common/chat/MessagingLimits.h"
#include "common/runtime/AppRuntime.h"
#include "common/thread/ThreadRecordTypes.h"
#include "foundation/crypto/CryptoConstants.h"
#include "foundation/sockets/testing/ScriptedHttpServer.h"
#include "domain/content/LargeTransferLane.h"
#include "lib/delivery/ChatPayloadCodec.h"
#include "lib/messaging/AttachmentSuppressionStore.h"
#include "lib/messaging/ChatAttachmentPrepare.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <future>
#include <gtest/gtest.h>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

namespace pbr {
namespace {

using State = AttachmentFetchWorkflow::DownloadState;
using pbr::test::ScriptedHttpServer;

bool WaitFor(const std::function<bool()>& done, const std::chrono::milliseconds budget = std::chrono::seconds(20)) {
  const auto deadline = std::chrono::steady_clock::now() + budget;
  while (!done()) {
    if (std::chrono::steady_clock::now() > deadline) {
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return true;
}

constexpr const char* kOwn = kLocalSelfContactId;

class DownloadOrderTest : public ::testing::Test {
protected:
  void SetUp() override {
    AppRuntime::Initialize();
    dir_ = std::filesystem::temp_directory_path() / ("pp_download_order_" + util::GenerateUuid());
    std::filesystem::create_directories(dir_);
    workflow_.SetProfileDataDir(dir_.string());
    workflow_.SetContent(MakeInMemoryIndexedCasStore(dir_.string(), "test"));
    workflow_.SetAllowLocalCdnForTest(true);
    ASSERT_TRUE(workflow_.SetDek(ByteVector(kDataEncryptionKeySize, 0x41)));
    workflow_.SetDiskUsageProvider([this] { return disk_bytes_.load(); });
    workflow_.SetClockForTest([this] { return now_ms_.load(); });
    workflow_.SetBudgetWakeForTest([this](const int64_t delay_ms, std::function<void()> wake) {
      std::lock_guard lock(mutex_);
      wakes_.push_back({delay_ms, std::move(wake)});
    });
    server_.SetHandler([this](const ScriptedHttpServer::Request& request) {
      std::shared_future<void> hold;
      std::string body;
      bool fail = false;
      {
        std::lock_guard lock(mutex_);
        hold = holds_[request.target];
        body = bodies_[request.target];
        if (int& left = fail_next_[request.target]; left > 0) {
          --left;
          fail = true;
        }
      }
      if (hold.valid()) {
        hold.wait();
      }
      if (fail) {
        return ScriptedHttpServer::Reply{.status = 404, .headers = {}, .body = "gone"};
      }
      return ScriptedHttpServer::Reply{.status = 200, .headers = {}, .body = body};
    });
  }
  void TearDown() override {
    EXPECT_TRUE(workflow_.QueueIndexConsistentForTest()) << "the queue's indexes follow the queue";
    if (lane_) {
      lane_->Shutdown();
    }
    AppRuntime::ResumeWorkers();
    AppRuntime::Shutdown();
    // The UI mailbox outlives the runtime and the test: run what this fixture's workflow posted while it is alive.
    for (int i = 0; i < 100 && AppRuntime::HasPendingUITasks(); ++i) {
      AppRuntime::RunUITasks();
    }
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }

  /** A file in t1 from `sender`, served by the loopback server at `/name`. */
  ThreadMessage File(const std::string& name, const std::string& sender, const size_t bytes = 2'000) {
    std::vector<uint8_t> plain(bytes, static_cast<uint8_t>(name.size()));
    for (size_t i = 0; i < name.size() && i < plain.size(); ++i) {
      plain[i] = static_cast<uint8_t>(name[i]); // a different hash per name
    }
    auto prepared = PrepareChatAttachmentFromBytes(plain, name + ".bin", "", 200'000'000);
    EXPECT_TRUE(prepared);
    ContentRef fields = prepared->fields;
    fields.url = server_.Origin() + "/" + name;
    {
      std::lock_guard lock(mutex_);
      bodies_["/" + name] = std::string(prepared->ciphertext.begin(), prepared->ciphertext.end());
      fields_[name] = fields;
    }
    ThreadMessage message;
    message.id = name;
    message.thread_id = "t1";
    message.sender_contact_id = sender;
    message.content_type = ChatContentType::Attachment;
    message.payload_json = ChatPayloadCodec::AttachmentFieldsToJson(fields);
    return message;
  }
  /** `count` files named `<prefix><i>` from `sender`, each queued as it arrives; the messages are kept for Backfill. */
  std::vector<std::string> Burst(const std::string& prefix, const std::string& sender, const int count,
                                 const size_t bytes = 2'000) {
    std::vector<std::string> names;
    for (int i = 0; i < count; ++i) {
      names.push_back(prefix + std::to_string(i));
      const ThreadMessage message = File(names.back(), sender, bytes);
      {
        std::lock_guard lock(mutex_);
        messages_[names.back()] = message;
      }
      workflow_.EnqueueFromMessage("t1", message);
    }
    return names;
  }
  /** What the open chat's look every minute (EnsureThreadQueued) does: every message of the chat queued again. */
  void Backfill() {
    std::map<std::string, ThreadMessage> messages;
    {
      std::lock_guard lock(mutex_);
      messages = messages_;
    }
    for (const auto& [name, message] : messages) {
      workflow_.EnqueueFromMessage("t1", message);
    }
  }
  std::string Key(const std::string& name) {
    std::lock_guard lock(mutex_);
    return workflow_.JobKeyFor("t1", fields_[name].content_hash);
  }
  size_t Gets(const std::string& name) const {
    size_t count = 0;
    for (const auto& request : server_.Requests()) {
      count += request.target == "/" + name ? 1 : 0;
    }
    return count;
  }
  /** The server holds its answer for `name` until the returned promise is set. */
  std::promise<void> HoldAnswer(const std::string& name) {
    std::promise<void> release;
    std::lock_guard lock(mutex_);
    holds_["/" + name] = release.get_future().share();
    return release;
  }
  /** The next `count` answers for `name` are a 404 (the relay was reached: one of its downloads spent). */
  void FailNext(const std::string& name, const int count) {
    std::lock_guard lock(mutex_);
    fail_next_["/" + name] = count;
  }
  /** Downloads above the direct size run on their own lane, as in the app. */
  void UseLane() {
    lane_ = std::make_unique<LargeTransferLane>();
    workflow_.SetTransferLane(lane_.get());
  }
  /** A spent download is suppressed on disk, as in the app (a suppressed file is never Ready). */
  void UseSuppression() {
    suppression_ = std::make_unique<AttachmentSuppressionStore>(dir_.string());
    workflow_.SetSuppressionStore(suppression_.get());
  }
  /** Waits until the drain has stopped with jobs waiting for the minute (its wake set). */
  bool WakeSet() {
    return WaitFor([&] { return Wakes() == 1u; });
  }
  State StateOf(const std::string& name) {
    ContentRef fields;
    {
      std::lock_guard lock(mutex_);
      fields = fields_[name];
    }
    return workflow_.StateFor("t1", fields);
  }
  size_t CountIn(const std::vector<std::string>& names, const State state) {
    size_t count = 0;
    for (const std::string& name : names) {
      count += StateOf(name) == state ? 1 : 0;
    }
    return count;
  }
  /** The files in the order their downloads started (downloads run one at a time). */
  std::vector<std::string> StartOrder() const {
    std::vector<std::string> order;
    for (const auto& request : server_.Requests()) {
      order.push_back(request.target.substr(1));
    }
    return order;
  }
  bool AllReady(const std::vector<std::string>& names) {
    return WaitFor([&] { return CountIn(names, State::Ready) == names.size(); });
  }
  size_t Wakes() {
    std::lock_guard lock(mutex_);
    return wakes_.size();
  }
  /** Runs the oldest budget wake the workflow set. */
  void RunWake() {
    std::function<void()> wake;
    {
      std::lock_guard lock(mutex_);
      ASSERT_FALSE(wakes_.empty());
      EXPECT_EQ(wakes_.front().first, 60'000) << "set for when the minute's window has moved on";
      wake = std::move(wakes_.front().second);
      wakes_.erase(wakes_.begin());
    }
    wake();
  }

  std::mutex mutex_;
  std::map<std::string, std::string> bodies_;
  std::map<std::string, ContentRef> fields_;
  std::map<std::string, ThreadMessage> messages_;
  std::map<std::string, std::shared_future<void>> holds_;
  std::map<std::string, int> fail_next_;
  std::vector<std::pair<int64_t, std::function<void()>>> wakes_;
  ScriptedHttpServer server_; // after what its handler reads: stopped before those go
  std::filesystem::path dir_;
  std::atomic<int64_t> now_ms_{100'000};
  std::atomic<uint64_t> disk_bytes_{0};
  std::unique_ptr<LargeTransferLane> lane_;
  std::unique_ptr<AttachmentSuppressionStore> suppression_;
  AttachmentFetchWorkflow workflow_;
};

constexpr size_t kLarge = static_cast<size_t>(kMaxDirectAttachmentBytes) + 1'000;

TEST_F(DownloadOrderTest, TappedFirstThenOthersThenTheOwnDevices) {
  AppRuntime::PauseWorkers(); // all queued before the drain picks
  workflow_.EnqueueFromMessage("t1", File("own", kOwn));
  workflow_.EnqueueFromMessage("t1", File("other", "alice"));
  workflow_.EnqueueFromMessage("t1", File("tapped", "bob"), /*force=*/true);
  AppRuntime::ResumeWorkers();
  ASSERT_TRUE(AllReady({"own", "other", "tapped"}));
  EXPECT_EQ(StartOrder(), (std::vector<std::string>{"tapped", "other", "own"}));
}

// Kenneth 2026-11-28 (B248): own devices' files come last but are never starved: one after every three of the others'.
TEST_F(DownloadOrderTest, OneOwnDeviceFileStartsAfterEveryThreeOfTheOthers) {
  AppRuntime::PauseWorkers();
  workflow_.EnqueueFromMessage("t1", File("s1", kOwn));
  workflow_.EnqueueFromMessage("t1", File("s2", kOwn));
  for (int i = 1; i <= 6; ++i) {
    workflow_.EnqueueFromMessage("t1", File("o" + std::to_string(i), i % 2 == 0 ? "alice" : "bob"));
  }
  AppRuntime::ResumeWorkers();
  ASSERT_TRUE(AllReady({"s1", "s2", "o1", "o2", "o3", "o4", "o5", "o6"}));
  EXPECT_EQ(StartOrder(), (std::vector<std::string>{"o1", "o2", "o3", "s1", "o4", "o5", "o6", "s2"}));
}

TEST_F(DownloadOrderTest, WithNothingElseQueuedOwnDeviceFilesRunBackToBackInOrder) {
  AppRuntime::PauseWorkers();
  for (int i = 1; i <= 4; ++i) {
    workflow_.EnqueueFromMessage("t1", File("s" + std::to_string(i), kOwn));
  }
  AppRuntime::ResumeWorkers();
  ASSERT_TRUE(AllReady({"s1", "s2", "s3", "s4"}));
  EXPECT_EQ(StartOrder(), (std::vector<std::string>{"s1", "s2", "s3", "s4"}));
}

TEST_F(DownloadOrderTest, ATapJumpsTheLineAndDoesNotCountTowardsTheFloor) {
  AppRuntime::PauseWorkers();
  workflow_.EnqueueFromMessage("t1", File("o1", "alice"));
  workflow_.EnqueueFromMessage("t1", File("o2", "alice"));
  workflow_.EnqueueFromMessage("t1", File("s1", kOwn));
  workflow_.EnqueueFromMessage("t1", File("o3", "alice"));
  workflow_.EnqueueFromMessage("t1", File("o4", "alice"));
  workflow_.EnqueueFromMessage("t1", File("tap", "alice"), /*force=*/true);
  AppRuntime::ResumeWorkers();
  ASSERT_TRUE(AllReady({"o1", "o2", "s1", "o3", "o4", "tap"}));
  EXPECT_EQ(StartOrder(), (std::vector<std::string>{"tap", "o1", "o2", "o3", "s1", "o4"}));
}

// Thirty files from the account's other devices at once, the default limit of 10 a minute: none becomes a Download row;
// ten start each minute, woken when the window has moved on.
TEST_F(DownloadOrderTest, ThirtyOwnDeviceFilesAllStartAMinuteAtATimeAndNoneIsThrottled) {
  std::vector<std::string> names;
  for (int i = 0; i < 30; ++i) {
    names.push_back("s" + std::to_string(i));
    workflow_.EnqueueFromMessage("t1", File(names.back(), kOwn));
  }
  EXPECT_EQ(CountIn(names, State::Pending), 0u) << "queued, not Download rows";
  for (size_t minute = 1; minute <= 3; ++minute) {
    ASSERT_TRUE(WaitFor([&] { return CountIn(names, State::Ready) == minute * 10; })) << "minute " << minute;
    if (minute < 3) {
      ASSERT_TRUE(WaitFor([&] { return Wakes() == 1u; })) << "a wake is set for the next minute";
      EXPECT_EQ(CountIn(names, State::Downloading), 30 - minute * 10) << "the rest wait queued";
      EXPECT_EQ(CountIn(names, State::Pending), 0u);
      EXPECT_EQ(CountIn(names, State::Failed), 0u);
      now_ms_ += 60'000;
      RunWake();
    }
  }
  EXPECT_EQ(server_.Requests().size(), 30u);
  EXPECT_EQ(Wakes(), 0u) << "nothing waits any more";
}

// The budget wake is a gated one-shot timer: a reset during its minute drops it unseen (it is of an older teardown
// epoch). A kick in the same epoch sets none more, however late it is; the next kick after a reset sets another at once.
TEST_F(DownloadOrderTest, ABudgetWakeLostToAResetIsSetAgainByTheNextKick) {
  std::vector<std::string> names;
  for (int i = 0; i < 30; ++i) {
    names.push_back("s" + std::to_string(i));
    workflow_.EnqueueFromMessage("t1", File(names.back(), kOwn));
  }
  ASSERT_TRUE(WaitFor([&] { return CountIn(names, State::Ready) == 10u; }));
  ASSERT_TRUE(WaitFor([&] { return Wakes() == 1u; })) << "the first wake (never run: lost to the reset below)";

  now_ms_ += 90'000; // later than the wake was due: it is only late (the app in the background), not lost
  workflow_.SetDownloadPolicy(AttachmentDownloadPolicy::Smart); // a kick in the same epoch
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5)));
  EXPECT_GE(CountIn(names, State::Ready), 10u);
  ASSERT_TRUE(WaitFor([&] { return CountIn(names, State::Ready) == 20u; })) << "the kick drains what the minute allows";
  EXPECT_EQ(Wakes(), 1u) << "the wake may still come: none more";

  ASSERT_TRUE(AppRuntime::QuiesceForTeardown(std::chrono::seconds(5))); // a reset: the wake is of the epoch before
  AppRuntime::ReopenAfterTeardown();
  workflow_.SetDownloadPolicy(AttachmentDownloadPolicy::Smart); // what a rewire does; no time passed
  ASSERT_TRUE(WaitFor([&] { return Wakes() == 2u; })) << "a new wake for the last ten, at once";
  {
    std::lock_guard lock(mutex_);
    wakes_.erase(wakes_.begin()); // the lost one
  }
  now_ms_ += 60'000;
  RunWake();
  ASSERT_TRUE(AllReady(names));
  EXPECT_EQ(CountIn(names, State::Pending), 0u);
}

// The same burst from another person (Kenneth 2026-11-29): no Download rows either; ten a minute, never more.
TEST_F(DownloadOrderTest, ThirtyFilesFromAnotherPersonAlsoStartAMinuteAtATimeAndNoneIsADownloadRow) {
  const std::vector<std::string> names = Burst("a", "alice", 30);
  EXPECT_EQ(CountIn(names, State::Pending), 0u) << "queued, not Download rows";
  size_t requests_before = 0;
  for (size_t minute = 1; minute <= 3; ++minute) {
    ASSERT_TRUE(WaitFor([&] { return CountIn(names, State::Ready) == minute * 10; })) << "minute " << minute;
    if (minute < 3) {
      ASSERT_TRUE(WakeSet()) << "a wake is set for the next minute";
      EXPECT_EQ(server_.Requests().size() - requests_before, 10u) << "no more than ten in a minute";
      requests_before = server_.Requests().size();
      EXPECT_EQ(CountIn(names, State::Downloading), 30 - minute * 10) << "the rest wait queued";
      EXPECT_EQ(CountIn(names, State::Pending), 0u);
      now_ms_ += 60'000;
      RunWake();
    }
  }
  EXPECT_EQ(server_.Requests().size(), 30u);
  EXPECT_EQ(Wakes(), 0u) << "nothing waits any more";
}

// 500 from one person: at most 200 wait queued for the minute; the others are not recorded at all (still the empty
// ring, not a Download row) and the open chat's look every minute queues them as room frees up, until all are in.
TEST_F(DownloadOrderTest, FiveHundredFromOnePersonWaitTwoHundredAtMostAndAllComeWithTheChatsLook) {
  const std::vector<std::string> names = Burst("a", "alice", 500);
  EXPECT_LE(workflow_.AwaitingBudgetForTest("alice"), 200u);
  EXPECT_GE(workflow_.AwaitingBudgetForTest("alice"), 190u) << "the queue is filled up to the cap";
  EXPECT_EQ(CountIn(names, State::Pending), 0u) << "none is a Download row";
  size_t requests_before = 0;
  for (int minute = 1; minute <= 60 && CountIn(names, State::Ready) < names.size(); ++minute) {
    ASSERT_TRUE(WaitFor([&] { return Wakes() == 1u || CountIn(names, State::Ready) == names.size(); }))
        << "minute " << minute;
    EXPECT_LE(server_.Requests().size() - requests_before, 10u) << "minute " << minute;
    requests_before = server_.Requests().size();
    EXPECT_LE(workflow_.AwaitingBudgetForTest("alice"), 200u) << "minute " << minute;
    EXPECT_EQ(CountIn(names, State::Pending), 0u) << "minute " << minute;
    if (Wakes() == 0u) {
      break;
    }
    now_ms_ += 60'000;
    Backfill();
    RunWake();
  }
  ASSERT_TRUE(AllReady(names));
  EXPECT_EQ(server_.Requests().size(), 500u) << "each once";
}

// Someone over the minute does not hold back someone else: their queued files are skipped for the pass, the other
// sender's start at once.
TEST_F(DownloadOrderTest, APersonOverTheMinuteDoesNotHoldBackAnother) {
  const std::vector<std::string> alice = Burst("a", "alice", 15);
  ASSERT_TRUE(WaitFor([&] { return CountIn(alice, State::Ready) == 10u; }));
  ASSERT_TRUE(WakeSet());
  EXPECT_EQ(CountIn(alice, State::Downloading), 5u) << "waiting, not Download rows";
  const std::vector<std::string> bob = Burst("b", "bob", 1);
  ASSERT_TRUE(AllReady(bob)) << "started without waiting for the wake";
  EXPECT_EQ(Wakes(), 1u);
  EXPECT_EQ(CountIn(alice, State::Ready), 10u);
}

TEST_F(DownloadOrderTest, AFloodFromOnePersonDoesNotHoldBackAnothersOverflow) {
  const std::vector<std::string> alice = Burst("a", "alice", 500);
  const std::vector<std::string> bob = Burst("b", "bob", 15);
  ASSERT_TRUE(WaitFor([&] { return CountIn(bob, State::Ready) == 10u && CountIn(alice, State::Ready) == 10u; }));
  ASSERT_TRUE(WakeSet());
  EXPECT_EQ(server_.Requests().size(), 20u);
  now_ms_ += 60'000;
  RunWake();
  ASSERT_TRUE(AllReady(bob)) << "bob's last five in the next minute, behind none of alice's 200";
  ASSERT_TRUE(WaitFor([&] { return CountIn(alice, State::Ready) == 20u; }));
  ASSERT_TRUE(WakeSet());
  EXPECT_EQ(server_.Requests().size(), 35u);
}

// The floor still holds while someone's files wait for the minute: one of the own devices' after every three others'.
TEST_F(DownloadOrderTest, TheOwnDevicesFloorHoldsWhileSomeoneWaitsForTheMinute) {
  AppRuntime::PauseWorkers();
  const std::vector<std::string> alice = Burst("a", "alice", 12); // a10, a11 over the minute
  const std::vector<std::string> bob = Burst("b", "bob", 6);
  const std::vector<std::string> own = Burst("s", kOwn, 4);
  AppRuntime::ResumeWorkers();
  ASSERT_TRUE(WaitFor([&] { return server_.Requests().size() == 20u; }));
  ASSERT_TRUE(WakeSet());
  EXPECT_EQ(StartOrder(), (std::vector<std::string>{"a0", "a1", "a2", "s0", "a3", "a4", "a5", "s1", "a6", "a7",
                                                    "a8", "s2", "a9", "b0", "b1", "s3", "b2", "b3", "b4", "b5"}));
  EXPECT_EQ(StateOf("a10"), State::Downloading);
  EXPECT_EQ(StateOf("a11"), State::Downloading);
  now_ms_ += 60'000;
  RunWake();
  ASSERT_TRUE(AllReady(alice));
}

// The budget wake lost to a reset while someone else's files wait: the next kick sets another, which brings them.
TEST_F(DownloadOrderTest, AWakeLostToAResetForSomeoneElsesFilesIsSetAgainByTheNextKick) {
  const std::vector<std::string> names = Burst("a", "alice", 20);
  ASSERT_TRUE(WaitFor([&] { return CountIn(names, State::Ready) == 10u; }));
  ASSERT_TRUE(WakeSet()) << "never run: lost to the reset below";
  ASSERT_TRUE(AppRuntime::QuiesceForTeardown(std::chrono::seconds(5)));
  AppRuntime::ReopenAfterTeardown();
  workflow_.SetDownloadPolicy(AttachmentDownloadPolicy::Smart); // what a rewire does
  ASSERT_TRUE(WaitFor([&] { return Wakes() == 2u; }));
  {
    std::lock_guard lock(mutex_);
    wakes_.erase(wakes_.begin()); // the lost one
  }
  now_ms_ += 60'000;
  RunWake();
  ASSERT_TRUE(AllReady(names));
}

// "Download nothing" chosen while files wait: those no one tapped become Download rows; the wake brings nothing.
TEST_F(DownloadOrderTest, SwitchingToDownloadNothingTurnsTheWaitingFilesIntoDownloadRows) {
  const std::vector<std::string> names = Burst("a", "alice", 30);
  ASSERT_TRUE(WaitFor([&] { return CountIn(names, State::Ready) == 10u; }));
  ASSERT_TRUE(WakeSet());
  workflow_.SetDownloadPolicy(AttachmentDownloadPolicy::OnDemand);
  EXPECT_EQ(CountIn(names, State::Pending), 20u);
  EXPECT_EQ(workflow_.AwaitingBudgetForTest(""), 0u);
  now_ms_ += 60'000;
  RunWake();
  Backfill();
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5)));
  EXPECT_EQ(server_.Requests().size(), 10u);
  EXPECT_EQ(CountIn(names, State::Pending), 20u);
}

// "Download everything" on an allowed network: large files keep to the same ten a minute and wait for the next.
TEST_F(DownloadOrderTest, UnderDownloadEverythingTwelveLargeFilesComeTenAMinute) {
  workflow_.SetDownloadPolicy(AttachmentDownloadPolicy::AlwaysAuto);
  workflow_.SetAutoAllowedOnNetwork(true);
  const std::vector<std::string> names =
      Burst("big", "alice", 12, static_cast<size_t>(kMaxDirectAttachmentBytes) + 1'000);
  ASSERT_TRUE(WaitFor([&] { return CountIn(names, State::Ready) == 10u; }));
  ASSERT_TRUE(WakeSet());
  EXPECT_EQ(CountIn(names, State::Downloading), 2u);
  now_ms_ += 60'000;
  RunWake();
  ASSERT_TRUE(AllReady(names));
  EXPECT_EQ(server_.Requests().size(), 12u);
}

// A contact removed or blocked: their queued files go (Download rows), a tapped one stays, others' are untouched.
TEST_F(DownloadOrderTest, CancellingASendersQueueLeavesTheirTappedFileAndEveryoneElses) {
  AppRuntime::PauseWorkers();
  const std::vector<std::string> alice = Burst("a", "alice", 15); // ten charged, five waiting
  const std::vector<std::string> bob = Burst("b", "bob", 3);
  workflow_.EnqueueFromMessage("t1", File("tap", "alice"), /*force=*/true);
  workflow_.CancelQueuedFromSender("alice");
  EXPECT_EQ(CountIn(alice, State::Pending), 15u) << "Download rows";
  EXPECT_EQ(StateOf("tap"), State::Downloading);
  EXPECT_EQ(workflow_.AwaitingBudgetForTest("alice"), 0u);
  AppRuntime::ResumeWorkers();
  ASSERT_TRUE(AllReady(bob));
  ASSERT_TRUE(AllReady({"tap"}));
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5)));
  EXPECT_EQ(server_.Requests().size(), 4u);
  EXPECT_EQ(Wakes(), 0u) << "nothing waits";
  EXPECT_TRUE(workflow_.TryAutoDownloadBudget("alice", 100)) << "the ten charged were given back";
  Backfill();
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5)));
  EXPECT_EQ(CountIn(alice, State::Pending), 15u) << "the chat's look does not queue them again";
}

// Deleting the chat drops its waiting files too (CancelJobsLocked): the wake brings nothing.
TEST_F(DownloadOrderTest, ForgettingTheChatDropsItsWaitingFiles) {
  const std::vector<std::string> names = Burst("a", "alice", 30);
  ASSERT_TRUE(WaitFor([&] { return CountIn(names, State::Ready) == 10u; }));
  ASSERT_TRUE(WakeSet());
  workflow_.ForgetThread("t1");
  EXPECT_EQ(workflow_.AwaitingBudgetForTest(""), 0u);
  now_ms_ += 60'000;
  RunWake();
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5)));
  EXPECT_EQ(server_.Requests().size(), 10u);
}

// Waiting files dropped by deleting their messages (or the chat, or its history) give their minute back, as a tap on
// their ring does: files that come next in the same minute start at once, not a minute later.
TEST_F(DownloadOrderTest, DeletingWaitingFilesGivesTheirMinuteBack) {
  AppRuntime::PauseWorkers(); // nothing starts: all ten stay queued, charged
  const std::vector<std::string> first = Burst("a", "alice", 10);
  ASSERT_EQ(workflow_.AwaitingBudgetForTest("alice"), 0u) << "the minute's ten are charged";
  std::vector<ThreadMessage> deleted;
  {
    std::lock_guard lock(mutex_);
    for (const std::string& name : first) {
      deleted.push_back(messages_[name]);
    }
  }
  workflow_.DeleteMessagesMedia("t1", deleted, {});
  const std::vector<std::string> second = Burst("b", "alice", 10);
  EXPECT_EQ(workflow_.AwaitingBudgetForTest("alice"), 0u) << "the next ten wait for the minute the deleted ones held";
  AppRuntime::ResumeWorkers();
  ASSERT_TRUE(AllReady(second));
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5)));
  EXPECT_EQ(Wakes(), 0u) << "nothing waited";
  EXPECT_EQ(server_.Requests().size(), 10u) << "none of the deleted ones was fetched";
}

// A lock drops the waiting files (not marked: they still show the empty ring) and its wake sends nothing; after the
// unlock the chat's look queues them again.
TEST_F(DownloadOrderTest, ALockDropsTheWaitingFilesAndItsWakeSendsNothing) {
  const std::vector<std::string> names = Burst("a", "alice", 30);
  ASSERT_TRUE(WaitFor([&] { return CountIn(names, State::Ready) == 10u; }));
  ASSERT_TRUE(WakeSet());
  workflow_.ClearDek();
  EXPECT_EQ(workflow_.AwaitingBudgetForTest(""), 0u);
  EXPECT_EQ(CountIn(names, State::Pending), 0u) << "not Download rows";
  now_ms_ += 60'000;
  RunWake();
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5)));
  EXPECT_EQ(server_.Requests().size(), 10u);
  EXPECT_EQ(Wakes(), 0u);

  ASSERT_TRUE(workflow_.SetDek(ByteVector(kDataEncryptionKeySize, 0x41)));
  Backfill();
  ASSERT_TRUE(WaitFor([&] { return CountIn(names, State::Ready) == 20u; }));
}

// Sign-out or an account switch: the waiting files go and the wake is stopped (one already set does nothing); the
// workflow can then go with its real coordinator timer stopped.
TEST_F(DownloadOrderTest, SignOutDropsTheWaitingFilesStopsTheWakeAndTheWorkflowCanGo) {
  const std::vector<std::string> names = Burst("a", "alice", 30);
  ASSERT_TRUE(WaitFor([&] { return CountIn(names, State::Ready) == 10u; }));
  ASSERT_TRUE(WakeSet());
  workflow_.CancelAutomaticDownloads();
  EXPECT_EQ(workflow_.AwaitingBudgetForTest(""), 0u);
  now_ms_ += 60'000;
  workflow_.EnqueueFromMessage("t1", File("tap", "bob"), /*force=*/true); // a kick with something to run
  ASSERT_TRUE(AllReady({"tap"}));
  RunWake(); // the stopped wake: nothing
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5)));
  EXPECT_EQ(server_.Requests().size(), 11u);
  EXPECT_EQ(Wakes(), 0u);

  auto other = std::make_unique<AttachmentFetchWorkflow>(); // the app's coordinator timer, not the test's
  other->SetProfileDataDir(dir_.string());
  other->SetContent(MakeInMemoryIndexedCasStore(dir_.string(), "other"));
  other->SetAllowLocalCdnForTest(true);
  ASSERT_TRUE(other->SetDek(ByteVector(kDataEncryptionKeySize, 0x41)));
  other->SetDiskUsageProvider([] { return uint64_t{0}; });
  other->SetClockForTest([this] { return now_ms_.load(); });
  for (int i = 0; i < 12; ++i) {
    other->EnqueueFromMessage("t1", File("o" + std::to_string(i), "carol"));
  }
  ASSERT_TRUE(WaitFor([&] { return server_.Requests().size() == 21u; }));
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5)));
  EXPECT_EQ(other->AwaitingBudgetForTest("carol"), 2u);
  other->CancelAutomaticDownloads();
  EXPECT_EQ(other->AwaitingBudgetForTest(""), 0u);
  other.reset();
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5)));
}

// A tap on a queued file's ring: out of the queue, its minute given back (the next waiting one starts in its place),
// a Download row that neither the wake nor the chat's look queues again; a tap on Download then starts it at once.
TEST_F(DownloadOrderTest, CancellingAQueuedDownloadMakesItADownloadRowUntilTapped) {
  AppRuntime::PauseWorkers();
  const std::vector<std::string> names = Burst("a", "alice", 12); // a0..a9 charged, a10, a11 waiting
  workflow_.CancelDownload(Key("a3"));
  workflow_.CancelDownload(Key("a10"));
  EXPECT_EQ(StateOf("a3"), State::Pending);
  EXPECT_EQ(StateOf("a10"), State::Pending);
  AppRuntime::ResumeWorkers();
  ASSERT_TRUE(WaitFor([&] { return CountIn(names, State::Ready) == 10u; }));
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5)));
  EXPECT_EQ(StateOf("a11"), State::Ready) << "a3's minute was given back: a11 took it";
  EXPECT_EQ(Wakes(), 0u) << "nothing waits";
  EXPECT_EQ(Gets("a3"), 0u);
  EXPECT_EQ(Gets("a10"), 0u);

  now_ms_ += 60'000;
  Backfill();
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5)));
  EXPECT_EQ(StateOf("a3"), State::Pending) << "the chat's look leaves it";
  EXPECT_EQ(StateOf("a10"), State::Pending);
  EXPECT_EQ(server_.Requests().size(), 10u);

  std::map<std::string, ThreadMessage> messages;
  {
    std::lock_guard lock(mutex_);
    messages = messages_;
  }
  workflow_.EnqueueFromMessage("t1", messages["a3"], /*force=*/true); // the Download button
  ASSERT_TRUE(AllReady({"a3"}));
  EXPECT_EQ(Gets("a3"), 1u);
}

// A tap on the ring of the file being downloaded: the server download is stopped (at its next progress step, or its
// answer dropped), nothing is stored, and it is a Download row.
TEST_F(DownloadOrderTest, CancellingTheRunningDownloadStopsItAndLeavesADownloadRow) {
  const ThreadMessage message = File("run", "alice", 200'000);
  std::promise<void> answer = HoldAnswer("run");
  workflow_.EnqueueFromMessage("t1", message);
  ASSERT_TRUE(WaitFor([&] { return Gets("run") == 1u; })) << "the download has started";
  workflow_.CancelDownload(Key("run"));
  EXPECT_EQ(StateOf("run"), State::Pending);
  answer.set_value();
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5)));
  EXPECT_EQ(StateOf("run"), State::Pending) << "not stored, not failed";
  workflow_.EnqueueFromMessage("t1", message); // the chat's look
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5)));
  EXPECT_EQ(Gets("run"), 1u);
}

TEST_F(DownloadOrderTest, AFullStoreStillStopsOwnDeviceFiles) {
  disk_bytes_ = 2'000'000'000;
  workflow_.EnqueueFromMessage("t1", File("s1", kOwn));
  EXPECT_EQ(StateOf("s1"), State::Pending) << "a Download row, as from anyone";
  // The drain and its downloads run on the Normal lane (no lane in this fixture): wait for them, not a time.
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5)));
  EXPECT_EQ(server_.Requests().size(), 0u);
  EXPECT_EQ(Wakes(), 0u) << "a full store does not empty itself in a minute";
}

TEST_F(DownloadOrderTest, TheNetworkStillGatesALargeOwnDeviceFile) {
  workflow_.SetDownloadPolicy(AttachmentDownloadPolicy::AlwaysAuto);
  workflow_.SetAutoAllowedOnNetwork(false); // cellular, not ticked
  const size_t large = static_cast<size_t>(kMaxDirectAttachmentBytes) + 1'000;
  workflow_.EnqueueFromMessage("t1", File("big", kOwn, large));
  EXPECT_EQ(StateOf("big"), State::Pending);
  // The drain and its downloads run on the Normal lane (no lane in this fixture): wait for them, not a time.
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5)));
  EXPECT_EQ(server_.Requests().size(), 0u);
}

// --- A cancelled transfer and the download that replaces it (review of 8716fdb68, item 1). ---

/**
 * A tap on the ring of the file being downloaded, then on Download before the cancelled transfer has ended: the new
 * download asks the relay only once the old transfer has ended (not two requests at once), and the old one's end
 * (its bytes, success or failure) touches nothing of the new: it is Ready from the new one, never Failed or suppressed.
 */
class ReplacedTransferTest : public DownloadOrderTest {
protected:
  /** `by_delete`: cancelled by deleting the message ("delete for me"), and the same file then asked for again. */
  void Run(const std::string& name, const size_t bytes, const bool old_fails, const bool by_delete = false) {
    UseSuppression();
    const ThreadMessage message = File(name, "alice", bytes);
    std::promise<void> answer = HoldAnswer(name);
    if (old_fails) {
      FailNext(name, 1);
    }
    workflow_.EnqueueFromMessage("t1", message, /*force=*/true);
    ASSERT_TRUE(WaitFor([&] { return Gets(name) == 1u; })) << "the first transfer has started";
    if (by_delete) {
      workflow_.DeleteMessagesMedia("t1", {message}, {});
    } else {
      workflow_.CancelDownload(Key(name));
      EXPECT_EQ(StateOf(name), State::Pending);
    }
    workflow_.EnqueueFromMessage("t1", message, /*force=*/true); // Download, while the old transfer still runs
    EXPECT_EQ(StateOf(name), State::Downloading);
    EXPECT_TRUE(workflow_.ForcedForTest(Key(name)));
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT_EQ(Gets(name), 1u) << "no second request while the cancelled one runs";
    answer.set_value(); // the old transfer ends (aborted at its next step, or its answer dropped)
    ASSERT_TRUE(WaitFor([&] { return StateOf(name) == State::Ready || StateOf(name) == State::Failed; }))
        << "state " << static_cast<int>(StateOf(name));
    ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(10)));
    EXPECT_EQ(StateOf(name), State::Ready) << "stored by the new download, not failed or suppressed by the old";
    EXPECT_EQ(Gets(name), 2u) << "the old request and exactly one for the new download";
    EXPECT_FALSE(workflow_.ForcedForTest(Key(name))) << "the tap is done";
    EXPECT_EQ(workflow_.ProgressPercentForKey(Key(name)), -1) << "no stale percent";
  }
};

TEST_F(ReplacedTransferTest, ASmallFileTappedAgainWhileItsCancelledTransferRunsIsFetchedOnceMore) {
  Run("small", 200'000, /*old_fails=*/false);
}

TEST_F(ReplacedTransferTest, ASmallFileWhoseCancelledTransferFailsIsStillReadyFromTheNewOne) {
  Run("small", 200'000, /*old_fails=*/true);
}

TEST_F(ReplacedTransferTest, ALargeFileTappedAgainWhileItsCancelledTransferRunsIsFetchedOnceMore) {
  UseLane();
  Run("large", kLarge, /*old_fails=*/false);
}

TEST_F(ReplacedTransferTest, ALargeFileWhoseCancelledTransferFailsIsStillReadyFromTheNewOne) {
  UseLane();
  Run("large", kLarge, /*old_fails=*/true);
}

// The same when the message was deleted during the download and the same file is asked for again.
TEST_F(ReplacedTransferTest, ALargeFileAskedForAgainAfterItsMessageWasDeletedMidDownloadIsFetchedOnceMore) {
  UseLane();
  Run("large", kLarge, /*old_fails=*/false, /*by_delete=*/true);
}

// Cancelled on the lane and not tapped again: when the transfer ends nothing is stored, and it is a Download row.
TEST_F(DownloadOrderTest, CancellingARunningLargeDownloadStoresNothingAndLeavesADownloadRow) {
  UseLane();
  UseSuppression();
  const ThreadMessage message = File("large", "alice", kLarge);
  std::promise<void> answer = HoldAnswer("large");
  workflow_.EnqueueFromMessage("t1", message, /*force=*/true);
  ASSERT_TRUE(WaitFor([&] { return Gets("large") == 1u; }));
  workflow_.CancelDownload(Key("large"));
  answer.set_value();
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(10)));
  EXPECT_EQ(StateOf("large"), State::Pending) << "not stored, not failed";
  EXPECT_EQ(Gets("large"), 1u);
  EXPECT_FALSE(workflow_.ForcedForTest(Key("large")));
}

// A large file cancelled while it waits on the lane behind another, then tapped again; the hub shuts down (its lane
// drops the jobs not run). The dropped job lets go of the file: neither its cancelled transfer nor the job tapped again
// is left "running", and once a lane runs again (a new run) a tap downloads it, once (review item 3).
TEST_F(DownloadOrderTest, ALargeFileDroppedByTheLaneAtShutdownCanBeDownloadedInTheNextRun) {
  UseLane();
  std::promise<void> first_answer = HoldAnswer("first");
  workflow_.EnqueueFromMessage("t1", File("first", "alice", kLarge), /*force=*/true);
  ASSERT_TRUE(WaitFor([&] { return Gets("first") == 1u; }));
  const ThreadMessage second = File("second", "alice", kLarge);
  workflow_.EnqueueFromMessage("t1", second, /*force=*/true);
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5))); // posted to the lane behind the first
  workflow_.CancelDownload(Key("second"));
  workflow_.EnqueueFromMessage("t1", second, /*force=*/true); // tapped again: waits for the cancelled one's end
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5)));
  EXPECT_EQ(StateOf("second"), State::Downloading);

  lane_->Shutdown(); // the hub's shutdown: the first is aborted, the second's job dropped without running
  first_answer.set_value();
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5)));
  EXPECT_EQ(Gets("second"), 0u);
  EXPECT_EQ(StateOf("second"), State::Pending) << "a Download row, not a download that never ends";
  EXPECT_FALSE(workflow_.ForcedForTest(Key("second")));

  UseLane(); // a lane that runs again
  workflow_.EnqueueFromMessage("t1", second, /*force=*/true);
  ASSERT_TRUE(AllReady({"second"}));
  EXPECT_EQ(Gets("second"), 1u);
}

// --- Files waiting for a network, and the lock (item 2). ---

// A contact removed or blocked while their large file waits for a network that allows "download everything": it
// is a Download row, and neither the network allowing it nor the chat's look starts it.
TEST_F(DownloadOrderTest, ARemovedContactsFileWaitingForTheNetworkDoesNotComeWhenItAllows) {
  workflow_.SetDownloadPolicy(AttachmentDownloadPolicy::AlwaysAuto);
  workflow_.SetAutoAllowedOnNetwork(false);
  Burst("big", "alice", 1, kLarge);
  ASSERT_EQ(StateOf("big0"), State::Pending) << "waits for the network";
  workflow_.CancelQueuedFromSender("alice");
  workflow_.SetAutoAllowedOnNetwork(true);
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5)));
  EXPECT_EQ(Gets("big0"), 0u);
  EXPECT_EQ(StateOf("big0"), State::Pending);
  Backfill();
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5)));
  EXPECT_EQ(Gets("big0"), 0u) << "the chat's look does not queue it again";
  EXPECT_EQ(StateOf("big0"), State::Pending);
}

// "Download nothing" chosen while a file waits for the network: a Download row that never starts by itself.
TEST_F(DownloadOrderTest, DownloadNothingChosenWhileAFileWaitsForTheNetworkMakesItADownloadRow) {
  workflow_.SetDownloadPolicy(AttachmentDownloadPolicy::AlwaysAuto);
  workflow_.SetAutoAllowedOnNetwork(false);
  Burst("big", "alice", 1, kLarge);
  ASSERT_EQ(StateOf("big0"), State::Pending);
  workflow_.SetDownloadPolicy(AttachmentDownloadPolicy::OnDemand);
  EXPECT_EQ(StateOf("big0"), State::Pending);
  workflow_.SetAutoAllowedOnNetwork(true);
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5)));
  Backfill();
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5)));
  EXPECT_EQ(Gets("big0"), 0u);
  EXPECT_EQ(StateOf("big0"), State::Pending);
}

// Locked: no transfer starts (its bytes could not be stored and the relay download would be spent). A file tapped
// while locked waits and starts once at the unlock; one waiting for the network is dropped and comes back with the
// chat's look after the unlock.
TEST_F(DownloadOrderTest, NothingStartsWhileLockedATappedFileStartsOnceAtTheUnlock) {
  workflow_.SetDownloadPolicy(AttachmentDownloadPolicy::AlwaysAuto);
  workflow_.SetAutoAllowedOnNetwork(false);
  Burst("big", "alice", 1, kLarge);
  ASSERT_EQ(StateOf("big0"), State::Pending);
  workflow_.ClearDek();
  workflow_.EnqueueFromMessage("t1", File("tap", "bob"), /*force=*/true);
  EXPECT_EQ(StateOf("tap"), State::Downloading) << "it waits for the unlock";
  workflow_.SetAutoAllowedOnNetwork(true);
  Backfill();
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5)));
  if (Wakes() > 0) {
    now_ms_ += 60'000;
    RunWake();
    ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5)));
  }
  EXPECT_EQ(server_.Requests().size(), 0u) << "no request while locked";
  EXPECT_EQ(StateOf("tap"), State::Downloading);

  ASSERT_TRUE(workflow_.SetDek(ByteVector(kDataEncryptionKeySize, 0x41)));
  ASSERT_TRUE(AllReady({"tap"}));
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5)));
  EXPECT_EQ(Gets("tap"), 1u);
  EXPECT_EQ(Gets("big0"), 0u) << "an automatic one only after the chat's look";
  Backfill();
  ASSERT_TRUE(AllReady({"big0"}));
  EXPECT_EQ(Gets("big0"), 1u);
}

// A large tapped file waiting on the lane behind another when the app locks: it does not start locked; it starts once
// at the unlock.
TEST_F(DownloadOrderTest, ALargeTappedFileWaitingOnTheLaneAtALockStartsOnceAtTheUnlock) {
  UseLane();
  std::promise<void> answer = HoldAnswer("first");
  workflow_.EnqueueFromMessage("t1", File("first", "alice", kLarge), /*force=*/true);
  ASSERT_TRUE(WaitFor([&] { return Gets("first") == 1u; }));
  workflow_.EnqueueFromMessage("t1", File("second", "alice", kLarge), /*force=*/true);
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5))); // posted to the lane behind the first
  workflow_.ClearDek();
  answer.set_value(); // the first ends while locked (it started unlocked: not stored)
  ASSERT_TRUE(WaitFor([&] { return StateOf("first") != State::Downloading; }));
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5)));
  EXPECT_EQ(Gets("second"), 0u) << "not started while locked";
  EXPECT_EQ(StateOf("second"), State::Downloading) << "it waits for the unlock";
  ASSERT_TRUE(workflow_.SetDek(ByteVector(kDataEncryptionKeySize, 0x41)));
  ASSERT_TRUE(AllReady({"second"}));
  EXPECT_EQ(Gets("second"), 1u);
}

// A full store found by the drain: the waiting files its cap stops become Download rows in one go; a large file's
// (lower) cap leaves the small ones waiting, a small file's stops everything.
TEST_F(DownloadOrderTest, AFullStoreTurnsTheWaitingFilesItsCapStopsIntoDownloadRowsAtOnce) {
  workflow_.SetDownloadPolicy(AttachmentDownloadPolicy::AlwaysAuto);
  workflow_.SetAutoAllowedOnNetwork(true);
  AttachmentLimits limits = workflow_.Limits();
  limits.auto_download_max_count_per_minute = 0; // every automatic file waits for the minute
  workflow_.SetLimits(limits);
  AppRuntime::PauseWorkers();
  const std::vector<std::string> small = Burst("s", "alice", 3);
  const std::vector<std::string> large = Burst("l", "bob", 2, kLarge);
  ASSERT_EQ(workflow_.AwaitingBudgetForTest(""), 5u);
  disk_bytes_ = (limits.auto_download_disk_cap_bytes + limits.auto_download_small_disk_cap_bytes) / 2;
  AppRuntime::ResumeWorkers();
  ASSERT_TRUE(WaitFor([&] { return CountIn(large, State::Pending) == 2u; }));
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5)));
  EXPECT_EQ(workflow_.AwaitingBudgetForTest("alice"), 3u) << "the small ones still wait for the minute";
  EXPECT_EQ(CountIn(small, State::Downloading), 3u);

  disk_bytes_ = limits.auto_download_small_disk_cap_bytes;
  now_ms_ += 60'000;
  workflow_.SetDownloadPolicy(AttachmentDownloadPolicy::AlwaysAuto); // a kick
  ASSERT_TRUE(WaitFor([&] { return CountIn(small, State::Pending) == 3u; }));
  EXPECT_EQ(workflow_.AwaitingBudgetForTest(""), 0u);
  Backfill();
  ASSERT_TRUE(AppRuntime::DrainWorkersThenUI(std::chrono::seconds(5)));
  EXPECT_EQ(CountIn(small, State::Pending) + CountIn(large, State::Pending), 5u) << "the chat's look leaves them";
  EXPECT_EQ(server_.Requests().size(), 0u);
}

// --- Cost with a full backlog (review item 4). Prints the numbers, asserts no time; run by hand:
// --gtest_also_run_disabled_tests --gtest_filter='DownloadOrderTest.DISABLED_BacklogCost' (Release build). ---

TEST_F(DownloadOrderTest, DISABLED_BacklogCost) {
  AttachmentLimits limits = workflow_.Limits();
  limits.auto_download_max_count_per_minute = 0; // every automatic file waits for the minute
  workflow_.SetLimits(limits);
  constexpr int kMessages = 10'000;
  constexpr int kSenders = 50;
  std::vector<ThreadMessage> messages;
  messages.reserve(kMessages);
  for (int i = 0; i < kMessages; ++i) {
    messages.push_back(File("m" + std::to_string(i), "s" + std::to_string(i % kSenders), 200));
  }
  AppRuntime::PauseWorkers(); // the drain waits: the passes below are the UI thread's work alone
  const auto ms_since = [](const std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
  };
  auto start = std::chrono::steady_clock::now();
  for (const ThreadMessage& message : messages) {
    workflow_.EnqueueFromMessage("t1", message);
  }
  const double first_ms = ms_since(start);
  ASSERT_EQ(workflow_.AwaitingBudgetForTest(""), 2'000u) << "the cap";
  start = std::chrono::steady_clock::now();
  for (const ThreadMessage& message : messages) { // the chat's look (EnsureThreadQueued) with the queue full
    workflow_.EnqueueFromMessage("t1", message);
  }
  const double backfill_ms = ms_since(start);
  ASSERT_EQ(workflow_.AwaitingBudgetForTest(""), 2'000u);
  start = std::chrono::steady_clock::now();
  size_t decoded = 0;
  for (const ThreadMessage& message : messages) { // the part of a look that is the message's own payload
    decoded += ChatPayloadCodec::DecodeAttachmentJson(message.payload_json) ? 1 : 0;
  }
  const double decode_ms = ms_since(start);
  ASSERT_EQ(decoded, messages.size());

  disk_bytes_ = 2'000'000'000; // the store is full: every waiting file becomes a Download row
  start = std::chrono::steady_clock::now();
  AppRuntime::ResumeWorkers();
  ASSERT_TRUE(WaitFor([&] { return workflow_.AwaitingBudgetForTest("") == 0u; }, std::chrono::seconds(120)));
  const double disk_full_ms = ms_since(start);
  std::printf(
      "[ backlog ] %d messages, 2000 waiting: first pass %.1f ms, backfill pass %.1f ms (decoding the payloads "
      "alone %.1f ms), disk-full drain %.1f ms\n",
      kMessages, first_ms, backfill_ms, decode_ms, disk_full_ms);
  EXPECT_EQ(server_.Requests().size(), 0u);
}

// B248: a tap on Download must change the card to the ring at once. The workflow's state is Downloading as soon as the
// tap queues the job, but the chat redraws only when told: each tap is exactly one state change (not progress only),
// whether the cancelled file never started or its cancelled transfer is still winding down.
class TapNotifiesTest : public DownloadOrderTest {
protected:
  void SetUp() override {
    DownloadOrderTest::SetUp();
    workflow_.SetOnChanged([this](const AttachmentFetchWorkflow::Change& change) {
      (change.progress_only ? progress_told_ : state_told_)++;
    });
  }
  static void RunUI() {
    for (int i = 0; i < 100 && AppRuntime::HasPendingUITasks(); ++i) {
      AppRuntime::RunUITasks();
    }
  }
  int state_told_ = 0; // UI thread only: the test thread runs the UI tasks
  int progress_told_ = 0;
};

TEST_F(TapNotifiesTest, ATapOnDownloadAfterCancellingAQueuedFileTellsTheChatOnceAndAtOnce) {
  AppRuntime::PauseWorkers(); // the file never starts
  const ThreadMessage message = File("q", "alice");
  workflow_.EnqueueFromMessage("t1", message);
  ASSERT_EQ(StateOf("q"), State::Downloading);
  workflow_.CancelDownload(Key("q"));
  RunUI();
  EXPECT_EQ(StateOf("q"), State::Pending);
  EXPECT_GE(state_told_, 1) << "the tap on the ring tells the chat";
  state_told_ = 0;
  progress_told_ = 0;

  workflow_.EnqueueFromMessage("t1", message, /*force=*/true); // the Download button
  EXPECT_EQ(StateOf("q"), State::Downloading);
  RunUI();
  EXPECT_EQ(state_told_, 1) << "the card changes to the ring in the same turn";
  EXPECT_EQ(progress_told_, 0);
  AppRuntime::ResumeWorkers();
  ASSERT_TRUE(AllReady({"q"}));
  EXPECT_EQ(Gets("q"), 1u);
}

TEST_F(TapNotifiesTest, ATapOnDownloadWhileTheCancelledTransferWindsDownTellsTheChatOnceAndAtOnce) {
  const ThreadMessage message = File("run", "alice", 200'000);
  std::promise<void> answer = HoldAnswer("run");
  workflow_.EnqueueFromMessage("t1", message, /*force=*/true);
  ASSERT_TRUE(WaitFor([&] { return Gets("run") == 1u; })) << "the first transfer has started";
  workflow_.CancelDownload(Key("run"));
  RunUI();
  EXPECT_EQ(StateOf("run"), State::Pending);
  state_told_ = 0;
  progress_told_ = 0;

  workflow_.EnqueueFromMessage("t1", message, /*force=*/true); // the Download button
  EXPECT_EQ(StateOf("run"), State::Downloading) << "the ring, though the old transfer has not ended";
  RunUI();
  EXPECT_EQ(state_told_, 1) << "the card changes to the ring in the same turn";
  EXPECT_EQ(progress_told_, 0);
  EXPECT_EQ(Gets("run"), 1u) << "no second request while the cancelled one runs";
  answer.set_value();
  ASSERT_TRUE(WaitFor([&] { return StateOf("run") == State::Ready; }));
  RunUI();
  EXPECT_EQ(Gets("run"), 2u);
}

} // namespace
} // namespace pbr
