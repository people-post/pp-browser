#include "feature/presenters/CallCardLine.h"

#include <gtest/gtest.h>

#include <string>

namespace pbr {
namespace {

// The desktop in-call card's one status line and the plain sentence under it (DEV/PLAN-desktop-call-ui.md C-1): before
// connect the current step; connected "Connected · 02:14" and how it got through; on hold / reconnecting the reason, the
// avatar dimmed. Never a technical word: the keys below are the only ones it gives.

using Kind = CallCardLineKind;
using LineKind = CallStatusLine::Kind;

CallCardLineFacts Live(const LineKind line = LineKind::Timer) {
  CallCardLineFacts facts;
  facts.line = line;
  facts.route = CallRoute::Direct;
  return facts;
}

TEST(CallCardLineTest, BeforeConnectTheLineIsTheCurrentStep) {
  CallCardLineFacts facts = Live();
  facts.connecting = true;
  const CallCardLine line = DecideCallCardLine(facts);
  EXPECT_EQ(line.kind, Kind::Step);
  EXPECT_FALSE(line.dim);
  EXPECT_STREQ(line.note_key, "");
}

TEST(CallCardLineTest, ConnectedSaysConnectedWithTheTimeAndHowItGotThrough) {
  const CallCardLine line = DecideCallCardLine(Live());
  EXPECT_EQ(line.kind, Kind::Live);
  EXPECT_STREQ(line.status_key, "call.card.connected");
  EXPECT_STREQ(line.note_key, "call.story.result.direct");
  EXPECT_FALSE(line.dim);
}

TEST(CallCardLineTest, AVideoCallSaysVideoCallWherePeopleCannotSeeThePicture) {
  CallCardLineFacts facts = Live();
  facts.video = true;
  EXPECT_STREQ(DecideCallCardLine(facts).status_key, "call.card.video");
}

TEST(CallCardLineTest, AGroupKeepsItsOwnCountAndTimeAndSaysItIsEncrypted) {
  CallCardLineFacts facts = Live(LineKind::Participants);
  facts.group = true;
  const CallCardLine line = DecideCallCardLine(facts);
  EXPECT_EQ(line.kind, Kind::Live);
  EXPECT_STREQ(line.status_key, "") << "the status line's own words (3 people · 02:14)";
  EXPECT_STREQ(line.note_key, "call.story.event.group_encrypted");
}

TEST(CallCardLineTest, OnHoldTheReasonReplacesTheLineAndTheAvatarDims) {
  CallCardLineFacts facts = Live(LineKind::PeerOnHold);
  facts.on_hold = true;
  const CallCardLine line = DecideCallCardLine(facts);
  EXPECT_EQ(line.kind, Kind::Reason);
  EXPECT_TRUE(line.dim);
  EXPECT_STREQ(line.note_key, "");
}

TEST(CallCardLineTest, ReconnectingSaysSoInPlainWordsAndDims) {
  CallCardLineFacts facts = Live(LineKind::Words);
  facts.reconnecting = true;
  const CallCardLine line = DecideCallCardLine(facts);
  EXPECT_EQ(line.kind, Kind::Reason);
  EXPECT_TRUE(line.dim);
  EXPECT_STREQ(line.note_key, "call.card.reconnecting_note");
}

TEST(CallCardLineTest, OtherWordsOnTheLineAreShownAsTheyAre) {
  const CallCardLine line = DecideCallCardLine(Live(LineKind::Words));
  EXPECT_EQ(line.kind, Kind::Reason);
  EXPECT_FALSE(line.dim);
}

TEST(CallCardLineTest, AHintToActOnWinsTheSecondLine) {
  CallCardLineFacts facts = Live();
  facts.hint = true;
  EXPECT_TRUE(DecideCallCardLine(facts).note_is_hint);
  facts.connecting = true;
  EXPECT_TRUE(DecideCallCardLine(facts).note_is_hint) << "while connecting too";
}

TEST(CallCardLineTest, BeforeTheRouteIsKnownTheSentenceSaysTheLineIsUp) {
  CallCardLineFacts facts = Live();
  facts.route = CallRoute::Unknown;
  EXPECT_STREQ(DecideCallCardLine(facts).note_key, "call.story.result.unknown");
}

// The network paused our video while the camera is on (CallMediaDecision::video_send_paused): the second line says so,
// in a 1:1 call and in a group; a hint to act on still comes first, and a call on hold or reconnecting keeps its reason.
TEST(CallCardLineTest, OurVideoPausedByASlowConnectionTakesTheSecondLine) {
  for (const LineKind kind : {LineKind::Timer, LineKind::Participants}) {
    CallCardLineFacts facts = Live(kind);
    facts.video = true;
    facts.video_paused = true;
    const CallCardLine line = DecideCallCardLine(facts);
    EXPECT_EQ(line.kind, Kind::Live);
    EXPECT_STREQ(line.note_key, "call.card.video_paused");
    EXPECT_FALSE(line.dim);
  }
  CallCardLineFacts facts = Live();
  facts.video_paused = true;
  facts.hint = true;
  EXPECT_TRUE(DecideCallCardLine(facts).note_is_hint);
  facts.hint = false;
  facts.reconnecting = true;
  EXPECT_STREQ(DecideCallCardLine(facts).note_key, "call.card.reconnecting_note");
}

// The tall card before connect (mockup call-desktop-2026-12-02, "接通中"): three rows of the story's steps, the current
// one last once two are behind it, so the two before it read as done.
TEST(CallCardLineTest, TheConnectingCardShowsThreeStepsEndingWithTheCurrentOne) {
  struct Case {
    int count, shown, first, current;
  };
  for (const Case c :
       {Case{5, 0, 0, 0}, Case{5, 1, 0, 1}, Case{5, 2, 0, 2}, Case{5, 3, 1, 2}, Case{5, 4, 2, 2}, Case{5, 5, 2, 3},
        Case{4, 0, 0, 0}, Case{4, 3, 1, 2}, Case{3, 0, 0, 0}, Case{3, 2, 0, 2}, Case{3, 3, 0, 3}}) {
    SCOPED_TRACE(std::to_string(c.count) + " steps, at " + std::to_string(c.shown));
    const CallCardSteps steps = DecideCallCardSteps(c.count, c.shown);
    EXPECT_EQ(steps.first, c.first);
    EXPECT_EQ(steps.current, c.current);
  }
}

TEST(CallCardLineTest, AStoryOutOfRangeStillGivesThreeRowsInsideIt) {
  EXPECT_EQ(DecideCallCardSteps(5, -1).first, 0);
  EXPECT_EQ(DecideCallCardSteps(5, -1).current, 0);
  EXPECT_EQ(DecideCallCardSteps(5, 9).first, 2);
  EXPECT_EQ(DecideCallCardSteps(5, 9).current, 3);
  EXPECT_EQ(DecideCallCardSteps(1, 0).first, 0);
}

} // namespace
} // namespace pbr
