// DEV/PLAN-desktop-call-ui.md step E: the Chats list rows of the wide layout say which chat a ring or a call belongs to
// ("Incoming · voice call" / "In call 02:14"). The marks are decided here, apart from ChatController, from the chat ids
// and the call's chat id only; a clock tick touches one row's text and nothing else.
#include "foundation/i18n/LocalizationService.h"
#include "gui/chat/SessionCallRows.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace pbr {
namespace {

SessionDisplayRow Row(const char* id) {
  SessionDisplayRow row;
  row.id = id;
  row.title = id;
  row.preview = "last message";
  return row;
}

std::vector<SessionDisplayRow> Rows() {
  return {Row("t1"), Row("t2"), Row("g1"), Row("t3")};
}

SessionCallInputs Ring(const char* thread, const bool video = false) {
  SessionCallInputs in;
  in.wide = true;
  in.ring_thread = thread;
  in.ring_video = video;
  return in;
}

SessionCallInputs Call(const char* thread, const char* elapsed = "02:14") {
  SessionCallInputs in;
  in.wide = true;
  in.call_thread = thread;
  in.call_elapsed = elapsed;
  return in;
}

std::string Text(const SessionDisplayRow& row) {
  return row.call_text.c_str();
}

class SessionCallRowsTest : public ::testing::Test {
protected:
  void SetUp() override {
    ASSERT_TRUE(LocalizationService::Instance().LoadFromAssets(PP_BROWSER_ASSETS_DIR));
    LocalizationService::Instance().SetPreferredLanguage("en");
  }
  void TearDown() override { LocalizationService::Instance().SetPreferredLanguage("en"); }
};

TEST_F(SessionCallRowsTest, ARingingVoiceCallMarksItsRowWithTheIncomingVoiceText) {
  auto rows = Rows();
  const SessionCallChange change = UpdateSessionCalls(rows, Ring("t2"));
  EXPECT_EQ(rows[1].call_state, kSessionCallRinging);
  EXPECT_EQ(Text(rows[1]), "Incoming \xC2\xB7 voice call");
  EXPECT_EQ(change.state_rows, std::vector<size_t>{1});
  for (const size_t other : {size_t{0}, size_t{2}, size_t{3}}) {
    EXPECT_EQ(rows[other].call_state, kSessionCallNone) << other;
    EXPECT_TRUE(rows[other].call_text.empty()) << other;
  }
}

TEST_F(SessionCallRowsTest, ARingingVideoCallSaysVideo) {
  auto rows = Rows();
  UpdateSessionCalls(rows, Ring("t1", /*video=*/true));
  EXPECT_EQ(rows[0].call_state, kSessionCallRinging);
  EXPECT_EQ(Text(rows[0]), "Incoming \xC2\xB7 video call");
}

TEST_F(SessionCallRowsTest, ACallMarksItsRowWithTheRunningTime) {
  auto rows = Rows();
  const SessionCallChange change = UpdateSessionCalls(rows, Call("t1", "02:14"));
  EXPECT_EQ(rows[0].call_state, kSessionCallInCall);
  EXPECT_EQ(Text(rows[0]), "In call 02:14");
  EXPECT_EQ(change.in_call_text, "In call 02:14");
  EXPECT_EQ(change.state_rows, std::vector<size_t>{0});
}

TEST_F(SessionCallRowsTest, BeforeTheTimerStartsTheRowSaysJustInCall) {
  auto rows = Rows();
  UpdateSessionCalls(rows, Call("t1", ""));
  EXPECT_EQ(Text(rows[0]), "In call");
}

TEST_F(SessionCallRowsTest, AGroupCallMarksTheGroupsRowOnly) {
  auto rows = Rows();
  UpdateSessionCalls(rows, Call("g1"));
  EXPECT_EQ(rows[2].call_state, kSessionCallInCall);
  EXPECT_EQ(rows[0].call_state, kSessionCallNone);
  EXPECT_EQ(rows[1].call_state, kSessionCallNone);
  EXPECT_EQ(rows[3].call_state, kSessionCallNone);
}

TEST_F(SessionCallRowsTest, ACallWithNoChatMarksNoRow) {
  auto rows = Rows();
  rows.push_back(Row("")); // a row without an id is not "the chat with no id"
  const SessionCallChange ring = UpdateSessionCalls(rows, Ring(""));
  const SessionCallChange call = UpdateSessionCalls(rows, Call(""));
  for (const SessionDisplayRow& row : rows) {
    EXPECT_EQ(row.call_state, kSessionCallNone);
    EXPECT_TRUE(row.call_text.empty());
  }
  EXPECT_TRUE(ring.state_rows.empty());
  EXPECT_TRUE(call.state_rows.empty());
  EXPECT_TRUE(call.in_call_text.empty());
}

TEST_F(SessionCallRowsTest, TheMarkIsClearedWhenTheCallEndsOrTheRingStops) {
  auto rows = Rows();
  UpdateSessionCalls(rows, Ring("t2"));
  SessionCallChange gone = UpdateSessionCalls(rows, SessionCallInputs{.wide = true}); // declined, cancelled, answered
  EXPECT_EQ(rows[1].call_state, kSessionCallNone);
  EXPECT_TRUE(rows[1].call_text.empty());
  EXPECT_EQ(gone.state_rows, std::vector<size_t>{1});

  UpdateSessionCalls(rows, Call("t1"));
  gone = UpdateSessionCalls(rows, SessionCallInputs{.wide = true});
  EXPECT_EQ(rows[0].call_state, kSessionCallNone);
  EXPECT_TRUE(rows[0].call_text.empty());
  EXPECT_EQ(gone.state_rows, std::vector<size_t>{0});
  EXPECT_TRUE(gone.in_call_text.empty());
}

TEST_F(SessionCallRowsTest, TheTimerChangeTouchesOnlyTheCallsRowAndNoStateRow) {
  auto rows = Rows();
  UpdateSessionCalls(rows, Call("t1", "02:14"));
  const auto before = rows;
  const SessionCallChange tick = UpdateSessionCalls(rows, Call("t1", "02:15"));
  EXPECT_TRUE(tick.state_rows.empty()) << "no row's state changed: the list is not dirtied";
  EXPECT_TRUE(tick.clock_changed);
  EXPECT_EQ(tick.in_call_text, "In call 02:15");
  EXPECT_EQ(Text(rows[0]), "In call 02:15");
  for (size_t i = 1; i < rows.size(); ++i) {
    EXPECT_EQ(rows[i].call_state, before[i].call_state) << i;
    EXPECT_EQ(Text(rows[i]), Text(before[i])) << i;
    EXPECT_EQ(std::string(rows[i].preview.c_str()), std::string(before[i].preview.c_str())) << i;
  }
  EXPECT_EQ(std::string(rows[0].preview.c_str()), "last message") << "the last message itself is never rewritten";
  const SessionCallChange same = UpdateSessionCalls(rows, Call("t1", "02:15"));
  EXPECT_FALSE(same.clock_changed);
  EXPECT_TRUE(same.state_rows.empty());
}

// Review F6(e): the clock's own path rewrites the call row's one text and walks no row; the phone, a call with no chat
// and a list with no call row on screen get nothing.
TEST_F(SessionCallRowsTest, TheClocksOwnPathRewritesTheOneTextAndWalksNoRow) {
  ui::String text = "In call 02:14";
  EXPECT_TRUE(ApplySessionCallClock(text, Call("t1", "02:15")));
  EXPECT_EQ(std::string(text.c_str()), "In call 02:15");
  EXPECT_FALSE(ApplySessionCallClock(text, Call("t1", "02:15"))) << "the same time: nothing";
  SessionCallInputs phone = Call("t1", "02:16");
  phone.wide = false;
  EXPECT_FALSE(ApplySessionCallClock(text, phone));
  EXPECT_FALSE(ApplySessionCallClock(text, Call("", "02:16"))) << "no chat for the call";
  ui::String none;
  EXPECT_FALSE(ApplySessionCallClock(none, Call("t1", "02:16"))) << "no call row on screen";
  EXPECT_TRUE(none.empty());
}

TEST_F(SessionCallRowsTest, AMovedCallTouchesTheOldAndTheNewRowOnly) {
  auto rows = Rows();
  UpdateSessionCalls(rows, Call("t1"));
  const SessionCallChange moved = UpdateSessionCalls(rows, Call("g1"));
  EXPECT_EQ(moved.state_rows, (std::vector<size_t>{0, 2}));
  EXPECT_EQ(rows[0].call_state, kSessionCallNone);
  EXPECT_EQ(rows[2].call_state, kSessionCallInCall);
}

TEST_F(SessionCallRowsTest, ARingOverACallMarksBothRowsAndTheRingWinsOnTheSameRow) {
  auto rows = Rows();
  SessionCallInputs in = Call("t1");
  in.ring_thread = "t2";
  UpdateSessionCalls(rows, in);
  EXPECT_EQ(rows[0].call_state, kSessionCallInCall);
  EXPECT_EQ(rows[1].call_state, kSessionCallRinging);
  in.ring_thread = "t1"; // the same person calls again while we talk to them
  UpdateSessionCalls(rows, in);
  EXPECT_EQ(rows[0].call_state, kSessionCallRinging);
  EXPECT_EQ(rows[1].call_state, kSessionCallNone);
}

TEST_F(SessionCallRowsTest, ARingTurningIntoAVideoRingRewritesItsRow) {
  auto rows = Rows();
  UpdateSessionCalls(rows, Ring("t1", false));
  const SessionCallChange change = UpdateSessionCalls(rows, Ring("t1", true));
  EXPECT_EQ(change.state_rows, std::vector<size_t>{0});
  EXPECT_EQ(Text(rows[0]), "Incoming \xC2\xB7 video call");
}

// The phone's list is not changed at all: not in a call, not while ringing (the narrow window, the Compact layout).
TEST_F(SessionCallRowsTest, ThePhoneListIsLeftAlone) {
  auto rows = Rows();
  const auto before = rows;
  SessionCallInputs in = Call("t1");
  in.ring_thread = "t2";
  in.wide = false;
  const SessionCallChange change = UpdateSessionCalls(rows, in);
  EXPECT_TRUE(change.state_rows.empty());
  EXPECT_FALSE(change.clock_changed);
  EXPECT_TRUE(change.in_call_text.empty());
  for (size_t i = 0; i < rows.size(); ++i) {
    EXPECT_EQ(rows[i].call_state, kSessionCallNone) << i;
    EXPECT_TRUE(rows[i].call_text.empty()) << i;
    EXPECT_EQ(std::string(rows[i].preview.c_str()), std::string(before[i].preview.c_str())) << i;
  }
  // Narrowing a window that had marks clears them.
  UpdateSessionCalls(rows, Call("t1"));
  ASSERT_EQ(rows[0].call_state, kSessionCallInCall);
  const SessionCallChange narrowed = UpdateSessionCalls(rows, in);
  EXPECT_EQ(rows[0].call_state, kSessionCallNone);
  EXPECT_EQ(narrowed.state_rows, std::vector<size_t>{0});
}

TEST_F(SessionCallRowsTest, ARowBuiltFreshIsMarkedByTheSameRule) {
  SessionDisplayRow row = Row("t2");
  MarkSessionCall(row, Ring("t2", true));
  EXPECT_EQ(row.call_state, kSessionCallRinging);
  EXPECT_EQ(Text(row), "Incoming \xC2\xB7 video call");
  SessionDisplayRow other = Row("t9");
  MarkSessionCall(other, Ring("t2", true));
  EXPECT_EQ(other.call_state, kSessionCallNone);
}

TEST_F(SessionCallRowsTest, TheChineseTextsAreTheMockupsAndBothLanguagesCarryEveryKey) {
  const char* keys[] = {"sidebar.call.incoming_voice", "sidebar.call.incoming_video", "sidebar.call.in_call_timed",
                        "call.chat.in_call"};
  for (const char* lang : {"en", "zh-Hans"}) {
    LocalizationService::Instance().SetPreferredLanguage(lang);
    for (const char* key : keys) {
      EXPECT_NE(Tr(key), key) << lang << " " << key;
    }
  }
  LocalizationService::Instance().SetPreferredLanguage("zh-Hans");
  auto rows = Rows();
  UpdateSessionCalls(rows, Ring("t1"));
  UpdateSessionCalls(rows, Ring("t1", true));
  EXPECT_EQ(Text(rows[0]), "\xE6\x9D\xA5\xE7\x94\xB5 \xC2\xB7 \xE8\xA7\x86\xE9\xA2\x91\xE9\x80\x9A\xE8\xAF\x9D");
  UpdateSessionCalls(rows, Call("t2"));
  EXPECT_EQ(Text(rows[1]), "\xE9\x80\x9A\xE8\xAF\x9D\xE4\xB8\xAD 02:14");
}

} // namespace
} // namespace pbr
