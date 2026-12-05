// DEV/PLAN-desktop-call-ui.md step E: ChatController cannot be built in a view test, so the wiring from the shell's call
// chrome to the Chats list is read from the source (as NewsReaderWiringTest does): deleting one of these calls fails
// here. The decisions themselves are SessionCallRowsTest, the rendering is SessionCallListTest, the shell's side is in
// call_card_test.cpp.
#include <gtest/gtest.h>

#include <fstream>
#include <sstream>
#include <string>

namespace pbr {
namespace {

std::string ReadFile(const std::string& relative) {
  std::ifstream in(std::string(PP_SOURCE_DIR) + "/" + relative, std::ios::binary);
  std::ostringstream out;
  out << in.rdbuf();
  std::string text = out.str();
  std::erase(text, '\r'); // a Windows checkout has CRLF line ends: the "\n}\n" cuts below must still match
  return text;
}

TEST(SessionCallRowsWiringTest, TheListIsBuiltAndRefreshedThroughTheSameMarkingFunction) {
  const std::string controller = ReadFile("src/gui/chat/ChatController.cpp");
  ASSERT_FALSE(controller.empty());
  const size_t apply = controller.find("void ChatController::ApplySessionList()");
  ASSERT_NE(apply, std::string::npos);
  const size_t apply_end = controller.find("void ChatController::ApplyHomeToday", apply);
  const std::string body = controller.substr(apply, apply_end - apply);
  EXPECT_NE(body.find("ApplySessionCalls(shell_.sessions"), std::string::npos) << "a rebuilt list marks its fresh rows";
  EXPECT_NE(body.find("/*dirty_list=*/false"), std::string::npos) << "the caller dirties the list it rebuilt";
  const size_t on_change = controller.find("void ChatController::OnCallRowsChanged()");
  ASSERT_NE(on_change, std::string::npos);
  const std::string refresh = controller.substr(on_change, controller.find("\n}\n", on_change) - on_change);
  EXPECT_NE(refresh.find("ApplySessionCalls(shell_.sessions"), std::string::npos);
  EXPECT_NE(refresh.find("/*dirty_list=*/true"), std::string::npos);
  EXPECT_EQ(refresh.find("ApplySessionList"), std::string::npos) << "a call change never rebuilds the list";
}

TEST(SessionCallRowsWiringTest, TheChatLayerReadsTheCallThroughTheChromeSnapshotNotTheShellsState) {
  const std::string controller = ReadFile("src/gui/chat/ChatController.cpp");
  EXPECT_NE(controller.find(".ring_thread = chrome.call_ring_thread"), std::string::npos);
  EXPECT_NE(controller.find(".call_thread = chrome.call_thread"), std::string::npos);
  EXPECT_NE(controller.find(".wide = chrome.layout_mode != LayoutMode::Compact"), std::string::npos);
  EXPECT_EQ(ReadFile("src/gui/chat/SessionCallRows.cpp").find("ShellHost"), std::string::npos);
  const std::string ports = ReadFile("src/gui/shell/ShellNavigationPorts.h");
  EXPECT_NE(ports.find("snap.call_ring_thread = state.call_ring.thread_id.c_str();"), std::string::npos);
  EXPECT_NE(ports.find("snap.call_thread = state.call_in_progress.thread_id.c_str();"), std::string::npos);
}

TEST(SessionCallRowsWiringTest, TheAppBindsTheShellsCallRowsCallbackToTheChatController) {
  const std::string app = ReadFile("src/app/Application.cpp");
  ASSERT_FALSE(app.empty());
  EXPECT_NE(app.find("shell.SetOnCallRowsChanged([&chat]() { chat.OnCallRowsChanged(); });"), std::string::npos);
  // Review F6(e): the clock goes to its own callback, which rewrites one text and walks no row.
  EXPECT_NE(app.find("shell.SetOnCallClockChanged([&chat]() { chat.OnCallClockChanged(); });"), std::string::npos);
  const std::string controller = ReadFile("src/gui/chat/ChatController.cpp");
  const size_t clock = controller.find("void ChatController::OnCallClockChanged()");
  ASSERT_NE(clock, std::string::npos);
  const std::string body = controller.substr(clock, controller.find("\n}\n", clock) - clock);
  EXPECT_NE(body.find("ApplySessionCallClock("), std::string::npos);
  EXPECT_EQ(body.find("ApplySessionCalls("), std::string::npos) << "no walk of the rows for the clock";
}

TEST(SessionCallRowsWiringTest, TheShellFiresItFromTheCallChromeAndFromTheNavTabAndTheLayout) {
  const std::string host = ReadFile("src/gui/shell/ShellHost.cpp");
  const size_t apply = host.find("void ShellHost::ApplyCallChromeSnapshot(");
  ASSERT_NE(apply, std::string::npos);
  EXPECT_NE(host.substr(apply, 900).find("RefreshCallIndicators();"), std::string::npos);
  const size_t select = host.find("void ShellHost::SelectNavTab(");
  ASSERT_NE(select, std::string::npos);
  EXPECT_NE(host.substr(select, 3500).find("RefreshCallIndicators();"), std::string::npos);
  const size_t layout = host.find("void ShellHost::OnLayoutModeChanged()");
  ASSERT_NE(layout, std::string::npos);
  EXPECT_NE(host.substr(layout, 200).find("RefreshCallIndicators();"), std::string::npos);
}

// The dot and the list marks name no one: nothing in step E logs a chat id or a name.
TEST(SessionCallRowsWiringTest, NothingLogsOrCountsAThreadIdOrAName) {
  for (const char* file : {"src/gui/chat/SessionCallRows.cpp"}) {
    const std::string text = ReadFile(file);
    ASSERT_FALSE(text.empty()) << file;
    for (const char* needle : {"LOG_", "logging::", "MetricsLine", "std::cerr", "printf"}) {
      EXPECT_EQ(text.find(needle), std::string::npos) << file << " " << needle;
    }
  }
  const std::string host = ReadFile("src/gui/shell/ShellHost.cpp");
  const size_t begin = host.find("void ShellHost::RefreshCallIndicators()");
  ASSERT_NE(begin, std::string::npos);
  const std::string body = host.substr(begin, host.find("\n}\n", begin) - begin);
  for (const char* needle : {"LOG_", "logging::", "MetricsLine", "Log("}) {
    EXPECT_EQ(body.find(needle), std::string::npos) << needle;
  }
}

} // namespace
} // namespace pbr
