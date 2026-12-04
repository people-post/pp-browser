// The AI conversation's picture send: the chat's picture queue with the assistant behind it. Send starts exactly one
// AI turn with that picture and the page's line as its question; Back sends nothing and gives the line back to the
// composer; a turn that did not start gives the line back too. Every port is a fake; nothing waits on a clock.
#include "feature/presenters/AiPictureSend.h"

#include <gtest/gtest.h>

#include <string>
#include <utility>
#include <vector>

namespace pbr {
namespace {

struct Sent {
  std::string thread;
  std::string path;
  std::string caption;
};

struct Fixture {
  std::vector<Sent> turns;
  std::vector<std::function<void(bool)>> pending; // the turn's answer, run by the test
  std::vector<std::pair<std::string, std::string>> text_sent;
  std::vector<std::pair<std::string, std::string>> put_back;
  std::vector<std::string> released;
  std::vector<PictureSendReport> reports;
  std::unique_ptr<PictureSendQueue> queue;
  bool answer_now = false;
  bool answer = true;
  // The host's queue guard: `current` is whether the queue is still the host's; `ui` holds the work posted to the UI.
  bool current = true;
  bool hold_ui = false; // true: the posted work waits in `ui` until the test runs it
  std::vector<std::function<void()>> ui;
  std::vector<std::pair<std::string, bool>> gone;

  void Make() {
    PictureSendPorts ports;
    ports.send_item = [](const PictureSendItem&, bool) { FAIL() << "replaced"; };
    ports.send_text = [this](const std::string& t, const std::string& x) {
      text_sent.emplace_back(t, x);
      return true;
    };
    ports.put_back_text = [this](const std::string& t, const std::string& x) { put_back.emplace_back(t, x); };
    ports.release = [this](const std::string& p) { released.push_back(p); };
    ports.remove_file = [](const std::string&) {};
    ports.now_ms = []() { return int64_t{0}; };
    ports.schedule_tick = [](int64_t) {};
    ports.offline = []() { return false; };
    ports.done = [this](const PictureSendReport& r) { reports.push_back(r); };
    AiPictureSendDeps deps;
    deps.send = [this](const std::string& thread, const std::string& path, const std::string& caption,
                       std::function<void(bool)> done) {
      turns.push_back({thread, path, caption});
      if (answer_now) {
        done(answer);
      } else {
        pending.push_back(std::move(done));
      }
    };
    deps.caption = [this]() { return queue->Text(); };
    deps.finished = [this](uint64_t id, AttachmentSendOutcome outcome) { queue->OnItemFinished(id, outcome); };
    deps.post_ui = [this](std::function<void()> work) {
      if (hold_ui) {
        ui.push_back(std::move(work));
      } else {
        work();
      }
    };
    deps.queue_current = [this]() { return current; };
    deps.release_gone = [this](const std::string& path, bool owned) { gone.emplace_back(path, owned); };
    ApplyAiPictureSend(ports, "ai-1", std::move(deps));
    queue = std::make_unique<PictureSendQueue>("ai-1", AttachmentLimits{}, std::move(ports));
  }
};

TEST(AiPictureSendTest, SendStartsExactlyOneTurnWithThePictureAndTheLineAsTheQuestion) {
  Fixture f;
  f.Make();
  ASSERT_TRUE(f.queue->Add("/p/cat.jpg", PictureSendKind::Picture, 1000, 100).has_value());
  f.queue->SetText("What is this?");
  ASSERT_TRUE(f.queue->Start());
  ASSERT_EQ(f.turns.size(), 1U);
  EXPECT_EQ(f.turns[0].thread, "ai-1");
  EXPECT_EQ(f.turns[0].path, "/p/cat.jpg");
  EXPECT_EQ(f.turns[0].caption, "What is this?");
  ASSERT_EQ(f.pending.size(), 1U);
  f.pending[0](true);
  EXPECT_TRUE(f.queue->Settled());
  EXPECT_EQ(f.turns.size(), 1U) << "still one turn after the queue ended";
  EXPECT_TRUE(f.text_sent.empty()) << "the line went with the turn, not as a message";
  EXPECT_TRUE(f.put_back.empty());
  ASSERT_EQ(f.reports.size(), 1U);
  EXPECT_EQ(f.reports[0].sent, 1);
  EXPECT_EQ(f.reports[0].text, PictureTextFate::Sent);
}

TEST(AiPictureSendTest, NoLineStartsTheTurnWithAnEmptyQuestionAndPutsNothingBack) {
  Fixture f;
  f.Make();
  f.queue->Add("/p/cat.jpg", PictureSendKind::Picture, 1000, 100);
  ASSERT_TRUE(f.queue->Start());
  ASSERT_EQ(f.turns.size(), 1U);
  EXPECT_EQ(f.turns[0].caption, "");
  f.pending[0](true);
  EXPECT_TRUE(f.put_back.empty());
}

TEST(AiPictureSendTest, ATurnThatDidNotStartGivesTheLineBackToTheComposer) {
  Fixture f;
  f.Make();
  f.queue->Add("/p/cat.jpg", PictureSendKind::Picture, 1000, 100);
  f.queue->SetText("What is this?");
  ASSERT_TRUE(f.queue->Start());
  f.pending[0](false);
  EXPECT_TRUE(f.queue->Settled());
  ASSERT_EQ(f.put_back.size(), 1U);
  EXPECT_EQ(f.put_back[0], (std::pair<std::string, std::string>{"ai-1", "What is this?"}));
  EXPECT_TRUE(f.text_sent.empty());
  ASSERT_EQ(f.reports.size(), 1U);
  EXPECT_EQ(f.reports[0].NotSent(), 1);
}

TEST(AiPictureSendTest, AQueueGoneWhileThePictureIsPreparedReleasesAnOwnedPastedFileOnceWhateverTheOutcome) {
  for (const bool started : {true, false}) {
    Fixture f;
    f.hold_ui = true;
    f.Make();
    f.queue->Add("/cache/pasted/run/clip.png", PictureSendKind::Picture, 1000, 100, "clip.png", /*owned=*/true);
    ASSERT_TRUE(f.queue->Start());
    ASSERT_EQ(f.pending.size(), 1U);
    f.pending[0](started); // the turn answers; the UI task that reports it has not run yet
    f.current = false;     // the profile locked in between: the queue is gone
    ASSERT_EQ(f.ui.size(), 1U);
    f.ui[0]();
    ASSERT_EQ(f.gone.size(), 1U) << "started=" << started;
    EXPECT_EQ(f.gone[0], (std::pair<std::string, bool>{"/cache/pasted/run/clip.png", true}));
    EXPECT_TRUE(f.released.empty()) << "the queue is gone: it releases nothing a second time";
  }
}

TEST(AiPictureSendTest, ACurrentQueueGetsTheOutcomeAndThePictureIsNotReleasedByTheGoneRule) {
  Fixture f;
  f.hold_ui = true;
  f.Make();
  f.queue->Add("/p/cat.jpg", PictureSendKind::Picture, 1000, 100);
  ASSERT_TRUE(f.queue->Start());
  f.pending[0](true);
  ASSERT_EQ(f.ui.size(), 1U);
  EXPECT_FALSE(f.queue->Settled()) << "reported through the UI task";
  f.ui[0]();
  EXPECT_TRUE(f.queue->Settled());
  EXPECT_TRUE(f.gone.empty());
}

TEST(AiPictureSendTest, CancelOnThePageSendsNothingAndTheLineGoesBackAndThePictureIsReleased) {
  Fixture f;
  f.Make();
  f.queue->Add("/p/cat.jpg", PictureSendKind::Picture, 1000, 100);
  f.queue->SetText("typed on the page");
  f.queue->Back();
  EXPECT_TRUE(f.turns.empty());
  EXPECT_TRUE(f.text_sent.empty());
  ASSERT_EQ(f.put_back.size(), 1U);
  EXPECT_EQ(f.put_back[0].second, "typed on the page");
  ASSERT_EQ(f.released.size(), 1U);
  EXPECT_EQ(f.released[0], "/p/cat.jpg");
}

// ---- The routing decision: AI thread -> AI ports, chat -> peer upload, anything else refused ------------------------

struct Routed {
  std::vector<std::string> peer_sends;
  std::vector<std::string> ai_sends;
  int ai_deps_built = 0;

  PictureSendPorts Ports() {
    PictureSendPorts ports;
    ports.send_item = [this](const PictureSendItem& item, bool) { peer_sends.push_back(item.path); };
    ports.send_text = [](const std::string&, const std::string&) { return true; };
    return ports;
  }
  std::function<AiPictureSendDeps()> MakeDeps() {
    return [this]() {
      ++ai_deps_built;
      AiPictureSendDeps deps;
      deps.send = [this](const std::string& thread, const std::string& path, const std::string&,
                         std::function<void(bool)>) { ai_sends.push_back(thread + ":" + path); };
      return deps;
    };
  }
  /** What the queue's send does for one item after the route was applied. */
  bool Apply(const std::string& thread, const std::optional<ThreadKind>& kind, PictureSendPorts& ports) {
    return ApplyPictureRoute(ports, thread, "HOME", kind, MakeDeps());
  }
};

TEST(PictureRouteTest, AHumanChatUploadsToItsPeopleAndNeverReachesTheAssistant) {
  for (const ThreadKind kind : {ThreadKind::Direct, ThreadKind::Group}) {
    Routed r;
    PictureSendPorts ports = r.Ports();
    ASSERT_TRUE(r.Apply("chat-1", kind, ports));
    EXPECT_EQ(r.ai_deps_built, 0);
    PictureSendItem item;
    item.path = "/p/cat.jpg";
    ports.send_item(item, false);
    EXPECT_EQ(r.peer_sends, (std::vector<std::string>{"/p/cat.jpg"}));
    EXPECT_TRUE(r.ai_sends.empty());
  }
}

TEST(PictureRouteTest, AnAiThreadSendsToTheAssistantAndNeverUploadsToPeople) {
  Routed r;
  PictureSendPorts ports = r.Ports();
  ASSERT_TRUE(r.Apply("ai-1", ThreadKind::Ai, ports));
  EXPECT_EQ(r.ai_deps_built, 1);
  PictureSendItem item;
  item.path = "/p/cat.jpg";
  ports.send_item(item, false);
  EXPECT_EQ(r.ai_sends, (std::vector<std::string>{"ai-1:/p/cat.jpg"}));
  EXPECT_TRUE(r.peer_sends.empty());
}

TEST(PictureRouteTest, TheAiHomeKeyIsTheAssistantWithNoThreadYet) {
  Routed r;
  PictureSendPorts ports = r.Ports();
  ASSERT_TRUE(r.Apply("HOME", std::nullopt, ports)); // no thread exists under the home key
  PictureSendItem item;
  item.path = "/p/cat.jpg";
  ports.send_item(item, false);
  EXPECT_EQ(r.ai_sends, (std::vector<std::string>{"HOME:/p/cat.jpg"}));
  EXPECT_TRUE(r.peer_sends.empty());
}

TEST(PictureRouteTest, AnIdThatIsNeitherIsRefusedAndTheirPortsAreLeftAlone) {
  for (const std::string& id : {std::string(), std::string("gone-thread")}) {
    Routed r;
    PictureSendPorts ports = r.Ports();
    EXPECT_FALSE(r.Apply(id, std::nullopt, ports)) << "'" << id << "'";
    EXPECT_EQ(r.ai_deps_built, 0);
    PictureSendItem item;
    item.path = "/p/cat.jpg";
    ports.send_item(item, false);
    EXPECT_EQ(r.peer_sends.size(), 1U) << "the ports were not touched";
    EXPECT_TRUE(r.ai_sends.empty());
  }
  EXPECT_EQ(RoutePictureQueue("gone-thread", "HOME", std::nullopt), PictureRoute::Refused);
  EXPECT_EQ(RoutePictureQueue("x", "HOME", ThreadKind::Ai), PictureRoute::Ai);
  EXPECT_EQ(RoutePictureQueue("x", "HOME", ThreadKind::Direct), PictureRoute::Peer);
}

} // namespace
} // namespace pbr
