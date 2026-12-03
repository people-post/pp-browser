#include "gui/shell/ShellCallChromeRml.h"
#include "gui/CallChromeSync.h"
#include "foundation/i18n/LocalizationService.h"
#include "lib/ui/CallChipDock.h"

#include "feature/presenters/CallStepScroll.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

namespace pbr {
namespace {

bool Has(const std::string& rml, const std::string& part) {
  return rml.find(part) != std::string::npos;
}

size_t Count(const std::string& rml, const std::string& part);
size_t ElementEnd(const std::string& rml, size_t open_tag_start);
ShellState PhoneGroupCall();
ShellState DesktopGroupCall();
std::string ReadAll(const std::string& path);

TEST(ShellCallChromeRmlTest, NothingIsMountedWhileNoCallIsUp) {
  const ShellState idle;
  EXPECT_TRUE(CallRingRml(idle).empty());
  EXPECT_TRUE(CallInProgressRml(idle).empty());
}

TEST(ShellCallChromeRmlTest, ARingingCallOffersItsAnswers) {
  ShellState state;
  state.call_ring.active = true;
  const std::string rml = CallRingRml(state);
  EXPECT_TRUE(Has(rml, "call_accept"));
  EXPECT_TRUE(Has(rml, "call_decline()"));
  EXPECT_TRUE(Has(rml, "data-model=\"window\""));
}

// --- DEV/PLAN-desktop-call-ui.md B: the wide layout's incoming-call card ------------------------------------------------

namespace {

ShellState WideRing(const bool video = false) {
  ShellState state;
  state.layout_mode = LayoutMode::Expanded;
  state.call_ring.active = true;
  state.call_ring.video_allowed = video;
  return state;
}

/** FNV-1a over the markup: the phone's ring page is pinned to the bytes it had before the card existed. */
uint64_t Fnv(const std::string& text) {
  uint64_t hash = 1469598103934665603ull;
  for (const unsigned char c : text) {
    hash = (hash ^ c) * 1099511628211ull;
  }
  return hash;
}

} // namespace

// The wide ring is a card, not the centred dialog with its scrim; the card takes no focus and has no keyboard binding.
TEST(ShellCallChromeRmlTest, TheWideRingIsACardWithNoScrimNoDialogAndNoKeyboardBinding) {
  const std::string rml = CallRingRml(WideRing());
  EXPECT_TRUE(Has(rml, "id=\"call-ring-card\""));
  for (const char* gone : {"shell-scrim", "shell-dialog", "shell-layer", "shell-call-ring", "begin_modal"}) {
    EXPECT_FALSE(Has(rml, gone)) << gone;
  }
  for (const char* key_binding :
       {"data-event-keydown", "data-event-keyup", "data-event-key", "autofocus", "keep-focus"}) {
    EXPECT_FALSE(Has(rml, key_binding)) << key_binding;
  }
  EXPECT_TRUE(Has(rml, "data-model=\"window\""));
  EXPECT_TRUE(CallRingRml(ShellState{}).empty()) << "no ring: nothing";
}

// Voice ring: Decline then Answer; video ring: Decline, Voice answer, Video answer.
TEST(ShellCallChromeRmlTest, TheWideRingsKeysAreInTheOrderDeclineVoiceVideo) {
  const std::string voice = CallRingRml(WideRing(false));
  const size_t decline = voice.find("call_decline()");
  const size_t only_voice = voice.find("call_accept_voice()");
  const size_t accept = voice.find("call_accept()");
  ASSERT_NE(decline, std::string::npos);
  ASSERT_NE(only_voice, std::string::npos);
  ASSERT_NE(accept, std::string::npos);
  EXPECT_LT(decline, only_voice);
  EXPECT_LT(only_voice, accept);
  // The voice-only key is there for a video ring only (a bound switch), the other two always.
  EXPECT_TRUE(Has(voice, "data-if=\"call_ring_video_allowed\"><button id=\"call-ring-voice\""));
  EXPECT_FALSE(Has(voice, "data-if=\"call_ring_video_allowed\"><button id=\"call-ring-decline\""));
  EXPECT_FALSE(Has(voice, "data-if=\"call_ring_video_allowed\"><button id=\"call-ring-accept\""));
}

// A step moving on, the name or the photo arriving, a ring over a call, a group, a stranger: all bound, so the markup is
// one string and ShellHost has no reason to rebuild the keys.
TEST(ShellCallChromeRmlTest, TheWideRingCardIsOneMarkupWhateverTheRingSays) {
  const std::string plain = CallRingRml(WideRing());
  ShellState other = WideRing(true);
  other.call_ring.phone_title = "Bob";
  other.call_ring.step2_current = true;
  other.call_ring.step3_done = true;
  other.call_ring.has_avatar = true;
  other.call_ring.avatar_src = "icons/bob.png";
  other.call_ring.group = true;
  other.call_ring.conflict = true;
  other.call_ring.caller_unknown = true;
  other.call_ring.show_pricing = true;
  other.call_ring.guest_hint = "Joining shows you to the 3 people in this call.";
  other.call_ring.thread_id = "t1";
  EXPECT_EQ(plain, CallRingRml(other));
  EXPECT_TRUE(Has(plain, "{{call_ring_phone_title}}"));
  EXPECT_TRUE(Has(plain, "data-if=\"call_ring_group\""));
  EXPECT_TRUE(Has(plain, "call_ring_caller_unknown"));
  EXPECT_TRUE(Has(plain, "unknown-caller.svg")) << "the existing silhouette";
  EXPECT_TRUE(Has(plain, "{{call_ring_conflict_hint}}"));
  EXPECT_TRUE(Has(plain, "{{call_ring_guest_hint}}"));
  EXPECT_TRUE(Has(plain, "{{call_ring_step1}}"));
  EXPECT_TRUE(Has(plain, "{{call_ring_step3}}"));
}

// The floating form is the same card in a strip along the top that takes no clicks (and has no scrim).
TEST(ShellCallChromeRmlTest, TheFloatingCardIsTheSameCardInAStripWithNoScrim) {
  ShellState state = WideRing(true);
  const std::string card = CallRingRml(state);
  const std::string floating = CallRingFloatRml(state);
  EXPECT_TRUE(Has(floating, "class=\"call-ring-float\""));
  EXPECT_TRUE(Has(floating, card)) << "the same generator, the same keys in the same order";
  EXPECT_FALSE(Has(floating, "shell-scrim"));
  EXPECT_FALSE(Has(floating, "shell-layer"));
  EXPECT_TRUE(CallRingFloatRml(ShellState{}).empty());
  state.layout_mode = LayoutMode::Compact;
  EXPECT_TRUE(CallRingFloatRml(state).empty()) << "the phone has no floating card";
}

// A group's ring card answers with "Join" (mockup "群来电"), unless answering ends a call first ("End & accept").
TEST(ShellCallChromeRmlTest, AGroupsRingCardAnswersWithJoin) {
  ASSERT_TRUE(LocalizationService::Instance().LoadFromAssets(PP_BROWSER_ASSETS_DIR));
  LocalizationService::Instance().SetPreferredLanguage("zh-Hans");
  const std::string rml = CallRingRml(WideRing());
  EXPECT_TRUE(Has(rml, "<span data-if=\"call_ring_group && !call_ring_conflict\">" + Tr("call.join") + "</span>"));
  EXPECT_EQ(Tr("call.join"), "加入");
  EXPECT_TRUE(Has(rml, "<span data-if=\"!call_ring_group || call_ring_conflict\">{{call_ring_accept_short}}</span>"));
  LocalizationService::Instance().SetPreferredLanguage("en");
}

// Wide layout: the main pane's top is covered by a layer, a dialog, the call picture filling the window, or the photo.
TEST(ShellCallChromeRmlTest, ThePaneTopIsCoveredByALayerADialogTheFullWindowCallOrThePhotoViewer) {
  ShellState state = WideRing();
  EXPECT_FALSE(CallRingCardCovered(state, false)) << "nothing over it: the pane's slot";
  EXPECT_TRUE(CallRingCardCovered(state, true)) << "the photo viewer";
  ShellState layer = state;
  layer.overlay_stack.push_back({1, OverlayKind::Generic, "dialog", "views/dialog.rml", {}});
  EXPECT_TRUE(CallRingCardCovered(layer, false));
  ShellState dialog = state;
  dialog.dialog.active = true;
  EXPECT_TRUE(CallRingCardCovered(dialog, false));
  ShellState window = state;
  window.call_in_progress.active = true;
  window.call_picture = CallPicture::FillWindow;
  EXPECT_TRUE(CallRingCardCovered(window, false)) << "the picture fills the window";
  for (const CallPicture picture : {CallPicture::TwoThirds, CallPicture::Collapsed, CallPicture::FillColumn}) {
    ShellState in_pane = window;
    in_pane.call_picture = picture;
    EXPECT_FALSE(CallRingCardCovered(in_pane, false)) << "the card or the picture in the pane covers nothing";
  }
  ShellState phone_mode = window;
  phone_mode.call_picture = CallPicture::TwoThirds;
  phone_mode.call_in_progress.mode = CallChromeMode::Immersive;
  EXPECT_FALSE(CallRingCardCovered(phone_mode, false)) << "a phone layout's mode means nothing here";
  ShellState idle_window = state;
  idle_window.call_picture = CallPicture::FillWindow;
  EXPECT_FALSE(CallRingCardCovered(idle_window, false)) << "no call, no picture";
  ShellState phone = layer;
  phone.layout_mode = LayoutMode::Compact;
  EXPECT_FALSE(CallRingCardCovered(phone, true)) << "the phone has no card";
}

// The phone's ring page, byte for byte as it was before the wide card existed (FNV-1a of its markup).
TEST(ShellCallChromeRmlTest, ThePhoneRingPageMarkupIsUnchangedByteForByte) {
  // The page writes a few words in (Tr): the English ones, whatever an earlier test left loaded.
  ASSERT_TRUE(LocalizationService::Instance().LoadFromAssets(PP_BROWSER_ASSETS_DIR));
  LocalizationService::Instance().SetPreferredLanguage("en");
  ShellState plain;
  plain.layout_mode = LayoutMode::Compact;
  plain.call_ring.active = true;
  ShellState guest = plain;
  guest.call_ring.guest_hint = "Joining shows you to the 3 people in this call.";
  // Taken from the code before the card existed (the phone's markup generator is untouched by it).
  EXPECT_EQ(CallRingRml(plain).size(), 6946u);
  EXPECT_EQ(Fnv(CallRingRml(plain)), 9505136981886875357ull);
  EXPECT_EQ(CallRingRml(guest).size(), 7102u);
  EXPECT_EQ(Fnv(CallRingRml(guest)), 13078472700432453719ull);
}

// The phone's call page and chip, byte for byte as they were before the desktop's card and picture (step C): a 1:1 voice
// page, a group page, a video page and the chip (FNV-1a of the markup; the values were taken from the code before step C,
// which was also compared with today's over 1728 phone states). Changed on purpose once since: the voice and the 1:1
// video pages put the connection pill on the timer's row (device screenshot 2026-12-02); the group page and the chip
// kept theirs.
TEST(ShellCallChromeRmlTest, ThePhoneCallPageAndChipMarkupAreUnchangedByteForByte) {
  ASSERT_TRUE(LocalizationService::Instance().LoadFromAssets(PP_BROWSER_ASSETS_DIR));
  LocalizationService::Instance().SetPreferredLanguage("en");
  ShellState voice;
  voice.layout_mode = LayoutMode::Compact;
  voice.call_in_progress.active = true;
  voice.call_in_progress.show_speaker = true;
  ShellState group = voice;
  group.call_in_progress.show_roster = true;
  group.call_in_progress.roster.resize(2);
  group.call_in_progress.roster[0].is_local = true;
  ShellState video = voice;
  video.call_in_progress.stage_visible = true;
  ShellState chip = voice;
  chip.call_in_progress.mode = CallChromeMode::Minimized;
  const std::string markups[] = {CallInProgressRml(voice), CallInProgressRml(group), CallInProgressRml(video),
                                 CallInProgressRml(chip)};
  EXPECT_EQ(markups[0].size(), 5774u);
  EXPECT_EQ(Fnv(markups[0]), 9664397111521300503ull);
  EXPECT_EQ(markups[1].size(), 8034u);
  EXPECT_EQ(Fnv(markups[1]), 7052968182347411335ull);
  EXPECT_EQ(markups[2].size(), 6314u);
  EXPECT_EQ(Fnv(markups[2]), 2721847762877905593ull);
  EXPECT_EQ(markups[3].size(), 2059u);
  EXPECT_EQ(Fnv(markups[3]), 17107853565059271447ull);
}

// Incoming call, connecting…: the same phone ring page before and after the invite arrives. Everything that differs
// is bound (the dim class, the avatar variants), so the markup is identical in both states and no remount is needed.
TEST(ShellCallChromeRmlTest, TheAwaitingAndTheRealRingShareOneMarkup) {
  ShellState state;
  state.layout_mode = LayoutMode::Compact;
  state.call_ring.active = true;
  state.call_ring.awaiting_invite = true;
  const std::string waiting = CallRingRml(state);
  EXPECT_TRUE(Has(waiting, "call-phone--ring"));
  EXPECT_TRUE(Has(waiting, "{{call_ring_phone_title}}"));
  state.call_ring.awaiting_invite = false;
  state.call_ring.has_avatar = true;
  state.call_ring.avatar_src = "icons/bob.png";
  state.call_ring.avatar_letter = "B";
  // The three lines, our own avatar and the name turning over are all bound values too.
  state.call_ring.phone_title = "Bob";
  state.call_ring.step1 = "Voice call received"; // the first row turns "Call received" into voice / video: bound
  state.call_ring.step2_current = true;
  state.call_ring.step3_done = true;
  state.call_ring.step3 = "Bob";
  state.call_ring.self_has_avatar = true;
  state.call_ring.self_avatar_src = "icons/me.png";
  state.call_ring.self_avatar_letter = "M";
  state.call_ring.self_avatar_tone = 5;
  EXPECT_EQ(waiting, CallRingRml(state));
}

TEST(ShellCallChromeRmlTest, TheRingPageDimsItsAnswersByABoundClassAndKeepsTheirHandlers) {
  ShellState state;
  state.layout_mode = LayoutMode::Compact;
  state.call_ring.active = true;
  const std::string rml = CallRingRml(state);
  EXPECT_TRUE(Has(rml, "data-class-call-phone-answer--waiting=\"call_ring_awaiting_invite\""));
  EXPECT_EQ(rml.find("call-phone-answer-action\" data-class-call-phone-answer--waiting"),
            rml.find("call-phone-answer-action"));
  EXPECT_TRUE(Has(rml, "call_accept()"));
  EXPECT_TRUE(Has(rml, "call_accept_voice()"));
  EXPECT_TRUE(Has(rml, "call_decline()"));
}

// The 1:1 ring page: us on the left, them on the right at the pair's size; their avatar is a silhouette while awaiting
// (or for a stranger), then photo or letter, all by bound switches; a group's big icon is its own block.
TEST(ShellCallChromeRmlTest, TheRingAvatarIsASilhouetteWhileAwaitingThenPhotoOrLetterByBoundSwitches) {
  ShellState state;
  state.layout_mode = LayoutMode::Compact;
  state.call_ring.active = true;
  const std::string rml = CallRingRml(state);
  EXPECT_TRUE(Has(rml,
                  "call-phone-avatar--unknown avatar-tone-0 call-phone-avatar--pair\" "
                  "data-if=\"call_ring_awaiting_invite || call_ring_caller_unknown\""));
  EXPECT_TRUE(Has(rml, "icons/v2/unknown-caller.svg"));
  EXPECT_TRUE(Has(rml, "data-if=\"!call_ring_awaiting_invite && !call_ring_caller_unknown && call_ring_has_avatar\""));
  EXPECT_TRUE(Has(rml, "data-attr-src=\"call_ring_avatar_src\""));
  EXPECT_TRUE(Has(rml,
                  "<div class=\"call-phone-avatar call-phone-avatar--photo call-phone-avatar--pair\" "
                  "data-if=\"!call_ring_awaiting_invite && !call_ring_caller_unknown && call_ring_has_avatar\">"
                  "<img class=\"call-phone-avatar-image\""))
      << "a photo sits in a round clip frame";
  EXPECT_TRUE(Has(rml, "data-if=\"!call_ring_awaiting_invite && !call_ring_caller_unknown && !call_ring_has_avatar\""));
  EXPECT_TRUE(Has(rml, "data-class-avatar-tone-7=\"call_ring_avatar_tone == 7\""));
  EXPECT_TRUE(Has(rml, "{{call_ring_avatar_letter}}"));
  EXPECT_TRUE(Has(rml, "data-if=\"!call_ring_group\"")) << "the 1:1 block";
  EXPECT_TRUE(Has(rml, "call-phone-hero call-phone-hero--ring\" data-if=\"call_ring_group\"")) << "the group block";
  EXPECT_TRUE(Has(rml, "call-phone-avatar--group call-phone-avatar--big"));
}

// A caller nobody knows by name (no contact, no photo) is "Stranger" with the silhouette on the ring page too, by the
// same bound switch as the awaiting page; a photo or a name keeps the usual avatar.
TEST(ShellCallChromeRmlTest, TheRingPageShowsTheSilhouetteForAnUnknownCallerByTheBoundFlag) {
  ShellState state;
  state.layout_mode = LayoutMode::Compact;
  state.call_ring.active = true;
  state.call_ring.caller_unknown = true;
  const std::string rml = CallRingRml(state);
  EXPECT_TRUE(Has(rml, "data-if=\"call_ring_awaiting_invite || call_ring_caller_unknown\""));
  EXPECT_TRUE(Has(rml, "data-if=\"!call_ring_awaiting_invite && !call_ring_caller_unknown && !call_ring_has_avatar\""))
      << "the letter variant steps aside for it";
  state.call_ring.caller_unknown = false;
  EXPECT_EQ(rml, CallRingRml(state)) << "bound: the markup is the same, no remount";
}

// Us on the left (photo or letter, bound: before the unlock there is no profile), them on the right, the spark running
// from them to us; their name is the bold one, "You" the small one.
TEST(ShellCallChromeRmlTest, TheRingPairHasUsFirstThemSecondAndTheSparkComesTowardsUs) {
  ShellState state;
  state.layout_mode = LayoutMode::Compact;
  state.call_ring.active = true;
  const std::string rml = CallRingRml(state);
  const size_t pair = rml.find("class=\"call-phone-pair\"");
  const size_t me = rml.find("data-attr-src=\"call_ring_self_avatar_src\"");
  const size_t path = rml.find("call-phone-pair-path call-phone-pair-path--inbound");
  const size_t them = rml.find("unknown-caller.svg");
  const size_t names = rml.find("class=\"call-phone-pair-names\"");
  ASSERT_NE(pair, std::string::npos);
  ASSERT_NE(me, std::string::npos);
  ASSERT_NE(path, std::string::npos);
  ASSERT_NE(them, std::string::npos);
  ASSERT_NE(names, std::string::npos);
  EXPECT_LT(pair, me);
  EXPECT_LT(me, path);
  EXPECT_LT(path, them);
  EXPECT_LT(them, names);
  EXPECT_TRUE(Has(rml, "{{call_ring_self_avatar_letter}}"));
  EXPECT_TRUE(Has(rml, "data-class-avatar-tone-3=\"call_ring_self_avatar_tone == 3\""));
  const std::string row = rml.substr(names, rml.find("</div>", names) - names);
  EXPECT_LT(row.find(Tr("call.label.you")), row.find("call-phone-pair-name call-phone-pair-name--peer"));
  EXPECT_TRUE(Has(row, "call-phone-pair-name call-phone-pair-name--peer\">{{call_ring_phone_title}}"));
  EXPECT_EQ(Count(row, "call-phone-pair-name--peer"), 1u) << "only the other party's name is the big one";
}

// Three fixed rows, every difference bound: the first is always done; the second turns from current to done; the
// third from plain to done (check by data-if, text by value).
TEST(ShellCallChromeRmlTest, TheRingPageHasThreeBoundStepRowsUnderThePair) {
  ShellState state;
  state.layout_mode = LayoutMode::Compact;
  state.call_ring.active = true;
  const std::string rml = CallRingRml(state);
  EXPECT_EQ(Count(rml, "{{call_ring_step1}}"), 2u) << "the 1:1 block and the group block";
  EXPECT_TRUE(Has(rml, "<div class=\"call-phone-steps\" data-if=\"call_ring_show_steps\">"))
      << "a short page can give the lines' room to the price / conflict text";
  const size_t steps = rml.find("<div class=\"call-phone-steps\" data-if=\"call_ring_show_steps\">");
  ASSERT_NE(steps, std::string::npos);
  const std::string one_to_one = rml.substr(steps, rml.find("{{call_ring_step3}}", steps) - steps);
  EXPECT_EQ(Count(one_to_one, "<div class=\"call-phone-step-dot\">"), 3u);
  EXPECT_TRUE(Has(one_to_one, "call-phone-step call-phone-step--done\"><div class=\"call-phone-step-dot\"><svg"));
  EXPECT_TRUE(Has(one_to_one, "data-class-call-phone-step--current=\"call_ring_step2_current\""));
  EXPECT_TRUE(Has(one_to_one, "data-class-call-phone-step--done=\"!call_ring_step2_current\""));
  EXPECT_TRUE(Has(one_to_one, "data-if=\"!call_ring_step2_current\""));
  EXPECT_TRUE(Has(rml, "data-class-call-phone-step--done=\"call_ring_step3_done\""));
  EXPECT_TRUE(Has(rml, "data-if=\"call_ring_step3_done\""));
  EXPECT_LT(rml.find("{{call_ring_step1}}"), rml.find("{{call_ring_step2}}"));
  EXPECT_LT(rml.find("{{call_ring_step2}}"), rml.find("{{call_ring_step3}}"));
}

// The ring page and the answering page take the pair, the names and the steps from the same classes, and the ring page
// pads for the 44dp bar it does not have: the numbers that put them level are asserted against the rcss.
std::string ReadAll(const std::string& path) {
  std::ifstream in(path);
  std::ostringstream text;
  text << in.rdbuf();
  return text.str();
}

/** The dp value of `property` in the rule `selector { ... }` of the call page rcss (-1: not found). */
int RcssDp(const std::string& rcss, const std::string& selector, const std::string& property) {
  const size_t rule = rcss.find("\n" + selector + " {");
  if (rule == std::string::npos) {
    return -1;
  }
  const size_t end = rcss.find('}', rule);
  const size_t at = rcss.find("\n  " + property + ":", rule);
  if (at == std::string::npos || at > end) {
    return -1;
  }
  return std::atoi(rcss.c_str() + at + property.size() + 4);
}

TEST(ShellCallChromeRmlTest, TheRingAndAnsweringPagesShareTheirPairNamesAndStepsClasses) {
  ShellState ring;
  ring.layout_mode = LayoutMode::Compact;
  ring.call_ring.active = true;
  const std::string ring_rml = CallRingRml(ring);
  ShellState answer = PhoneGroupCall();
  answer.call_in_progress.show_roster = false;
  answer.call_in_progress.story_active = true;
  const std::string answer_rml = CallInProgressRml(answer);
  for (const char* shared : {"class=\"call-phone-pair\"", "call-phone-pair-path", "call-phone-avatar--pair",
                             "class=\"call-phone-pair-names\"", "call-phone-pair-name call-phone-pair-name--peer",
                             "<div class=\"call-phone-steps\"", "call-phone-step-dot", "call-phone-step-text"}) {
    EXPECT_TRUE(Has(ring_rml, shared)) << shared;
    EXPECT_TRUE(Has(answer_rml, shared)) << shared;
  }
  EXPECT_TRUE(Has(ring_rml, "call-phone-story call-phone-story--ring"));
  EXPECT_FALSE(Has(answer_rml, "call-phone-story--ring"));
}

TEST(ShellCallChromeRmlTest, TheRingPagesStoryPaddingIsTheTopBarPlusTheAnsweringPagesStoryPadding) {
  const std::string rcss = ReadAll(std::string(PP_BROWSER_ASSETS_DIR) + "/themes/components.rcss");
  const int bar = RcssDp(rcss, ".call-phone-top", "height");
  const int story = RcssDp(rcss, ".call-phone-story", "padding");
  ASSERT_EQ(bar, 44);
  // `padding: 59dp 24dp 0 24dp;`: the first number is the top.
  ASSERT_EQ(story, 59);
  EXPECT_EQ(RcssDp(rcss, ".call-phone-story--ring", "padding-top"), bar + story);
}

// The scroll arithmetic's numbers (CallStepScroll.h) are the rcss's.
TEST(ShellCallChromeRmlTest, TheStepScrollConstantsAreTheRcssNumbers) {
  using namespace call_page_dp;
  const std::string rcss = ReadAll(std::string(PP_BROWSER_ASSETS_DIR) + "/themes/components.rcss");
  EXPECT_EQ(RcssDp(rcss, ".call-phone-top", "height"), kTopBar);
  EXPECT_EQ(RcssDp(rcss, ".call-phone-story", "padding"), kStoryPaddingTop);
  EXPECT_EQ(RcssDp(rcss, ".call-phone-pair", "height"), kPairRow);
  EXPECT_EQ(RcssDp(rcss, ".call-phone-pair-names", "margin-top"), kNamesMarginTop);
  EXPECT_EQ(RcssDp(rcss, ".call-phone-pair-name--peer", "line-height"), kPeerNameLine);
  EXPECT_EQ(RcssDp(rcss, ".call-phone-steps", "margin-top"), kStepsMarginTop);
  EXPECT_EQ(RcssDp(rcss, ".call-phone-steps-clip", "margin-top"), kStepsMarginTop);
  EXPECT_EQ(RcssDp(rcss, ".call-phone-steps", "gap"), kStepRow - RcssDp(rcss, ".call-phone-step-dot", "height"));
  EXPECT_EQ(RcssDp(rcss, ".call-phone-step-dot", "height"), 22);
  // kControlsReserve = card padding 12 + 52 circle + 4 gap + 13 label + 8, and its 22 bottom margin.
  EXPECT_TRUE(Has(rcss, "margin: 0 12dp 22dp 12dp;\n  padding: 12dp 4dp 8dp 4dp;"));
  // The ring page's own numbers (CallRingShowsSteps): the group hero, the answer bar, the charge block, the hints.
  EXPECT_EQ(RcssDp(rcss, ".call-phone-hero--ring", "padding-top"), 123);
  EXPECT_EQ(RcssDp(rcss, ".call-phone-avatar--big", "height"), 120);
  EXPECT_EQ(RcssDp(rcss, ".call-phone-name", "line-height"), 34);
  EXPECT_TRUE(Has(rcss, "margin: 20dp 0 4dp 0;\n  font-size: 28dp;"));
  EXPECT_EQ(RcssDp(rcss, ".call-phone-status", "line-height"), 22);
  EXPECT_EQ(RcssDp(rcss, ".call-phone-round", "height"), 72);
  EXPECT_EQ(RcssDp(rcss, ".call-phone-answer", "margin-bottom"), 48);
  EXPECT_EQ(RcssDp(rcss, ".call-phone-answer-action", "gap"), 8);
  EXPECT_EQ(RcssDp(rcss, ".call-phone-answer-label", "line-height"), kAnswerLabelLine);
  EXPECT_EQ(RcssDp(rcss, ".call-phone-pill-btn", "height"), 50);
  EXPECT_TRUE(Has(rcss, "gap: 8dp;\n  padding: 0 24dp 40dp 24dp;"));
  EXPECT_EQ(RcssDp(rcss, ".call-phone-hint", "line-height"), 20);
  EXPECT_TRUE(Has(rcss, "margin: 8dp 0 0 0;\n  max-width: 300dp;"));
  EXPECT_EQ(RcssDp(rcss, ".call-phone-control-circle", "height"), 52);
  EXPECT_EQ(RcssDp(rcss, ".call-phone-control", "gap"), 4);
  EXPECT_EQ(RcssDp(rcss, ".call-phone-control-label", "line-height"), 13);
}

// Every step line stays on one line, so a row is always kStepRow tall.
TEST(ShellCallChromeRmlTest, AStepsTextIsOneLineWithAnEllipsis) {
  const std::string rcss = ReadAll(std::string(PP_BROWSER_ASSETS_DIR) + "/themes/components.rcss");
  const size_t rule = rcss.find("\n.call-phone-step-text {");
  ASSERT_NE(rule, std::string::npos);
  const std::string body = rcss.substr(rule, rcss.find('}', rule) - rule);
  EXPECT_TRUE(Has(body, "white-space: nowrap;"));
  EXPECT_TRUE(Has(body, "overflow: hidden;"));
  EXPECT_TRUE(Has(body, "text-overflow: ellipsis;"));
}

TEST(ShellCallChromeRmlTest, ThePhoneCallPageShowsTheSilhouetteOnlyForAnUnknownOneToOnePeerWithNoPhoto) {
  ShellState state;
  state.layout_mode = LayoutMode::Compact;
  state.call_in_progress.active = true;
  state.call_in_progress.mode = CallChromeMode::Expanded;
  state.call_in_progress.peer_avatar_letter = "B";
  const std::string known = CallInProgressRml(state);
  EXPECT_FALSE(Has(known, "unknown-caller.svg"));
  EXPECT_TRUE(Has(known, "avatar-letter"));
  state.call_in_progress.peer_unknown = true;
  const std::string unknown = CallInProgressRml(state);
  EXPECT_TRUE(Has(unknown, "call-phone-avatar--unknown avatar-tone-0 call-phone-avatar--big"));
  EXPECT_TRUE(Has(unknown, "unknown-caller.svg"));
  EXPECT_FALSE(Has(unknown, "avatar-letter\">B"));
  state.call_in_progress.peer_has_avatar = true;
  state.call_in_progress.peer_avatar_src = "icons/bob.png";
  EXPECT_FALSE(Has(CallInProgressRml(state), "unknown-caller.svg")) << "a photo wins";
  EXPECT_TRUE(Has(CallInProgressRml(state), "icons/bob.png"));
}

TEST(ShellCallChromeRmlTest, TheStatusLineHasABoundWarningTriangleOnThePhonePages) {
  const auto expect_icon = [](const std::string& rml, const char* what) {
    EXPECT_TRUE(Has(rml, "data-if=\"call_in_progress_subtitle_warning\"")) << what;
    EXPECT_TRUE(Has(rml, "icons/v2/alert-triangle.svg")) << what;
    EXPECT_LT(rml.find("alert-triangle.svg"), rml.find("{{call_in_progress_subtitle}}"))
        << what << ": before the words";
  };
  ShellState state;
  state.layout_mode = LayoutMode::Compact;
  state.call_in_progress.active = true;
  state.call_in_progress.mode = CallChromeMode::Expanded;
  expect_icon(CallInProgressRml(state), "1:1 phone page");
  state.call_in_progress.show_roster = true;
  expect_icon(CallInProgressRml(state), "group phone page");
}

TEST(ShellCallChromeRmlTest, ARosterTileOfAnUnknownMemberShowsTheSilhouetteByABoundFlag) {
  ShellState state;
  state.layout_mode = LayoutMode::Compact;
  state.call_in_progress.active = true;
  state.call_in_progress.show_roster = true;
  state.call_in_progress.mode = CallChromeMode::Immersive;
  const std::string rml = CallInProgressRml(state);
  EXPECT_TRUE(Has(rml, "data-if=\"p.avatar_unknown && "));
  EXPECT_TRUE(Has(rml, "unknown-caller.svg"));
  EXPECT_TRUE(Has(rml, "data-if=\"!p.has_avatar && !p.avatar_unknown && "));
}

/** A wide-layout 1:1 call in chat "t1" (video or not). */
ShellState WideCall(const bool video = false) {
  ShellState state;
  state.layout_mode = LayoutMode::Expanded;
  state.nav_tab = NavTab::Sessions; // its empty main pane has a call slot
  state.call_in_progress.active = true;
  state.call_in_progress.call_id = "c1";
  state.call_in_progress.thread_id = "t1";
  state.call_in_progress.show_camera = true;
  state.call_in_progress.stage_visible = video;
  state.call_in_progress.remote_video = video;
  return state;
}

// No call screen draws the audio meters any more (they were the desktop bar's), so a level change is pushed nowhere
// (CallChromeSync returns None for it, B146): keep the markup honest.
TEST(ShellCallChromeRmlTest, NoCallScreenDrawsTheMeters) {
  ShellState wide = WideCall(true);
  ShellState window = wide;
  window.call_picture = CallPicture::FillWindow;
  ShellState phone = WideCall(true);
  phone.layout_mode = LayoutMode::Compact;
  for (const std::string& rml : {CallLiveSlotRml(wide, false), CallLiveSlotRml(wide, true), CallInProgressRml(window),
                                 CallInProgressRml(phone)}) {
    ASSERT_FALSE(rml.empty());
    for (const char* name : kCallLevelVariables) {
      EXPECT_FALSE(Has(rml, name)) << name;
    }
  }
}

// The wide card's keys are labelled in the person's language (they were icons only on the old bar).
TEST(ShellCallChromeRmlTest, TheWideCardsKeysAreLabelledInTheUsersLanguage) {
  ASSERT_TRUE(LocalizationService::Instance().LoadFromAssets(PP_BROWSER_ASSETS_DIR));
  LocalizationService::Instance().SetPreferredLanguage("zh-Hans");
  const std::string rml = CallLiveSlotRml(WideCall(), false);
  EXPECT_TRUE(Has(rml, ">" + Tr("call.control.mute") + "<"));
  EXPECT_TRUE(Has(rml, ">" + Tr("call.control.end") + "<"));
  EXPECT_FALSE(Has(rml, ">Mute<"));
  LocalizationService::Instance().SetPreferredLanguage("en");
}

/** The icon files (in order) of the first <svg> after the first `data-event-click="event"` in `rml`; empty if none. */
std::vector<std::string> IconsOfKey(const std::string& rml, const std::string& event) {
  std::vector<std::string> icons;
  const size_t at = rml.find("data-event-click=\"" + event + "\"");
  if (at == std::string::npos) {
    return icons;
  }
  const size_t svg = rml.find("<svg", at);
  const size_t end = rml.find('>', svg);
  const std::string tag = rml.substr(svg, end - svg);
  static const std::regex file("\\.\\./icons/[a-z0-9/_-]+\\.svg");
  for (std::sregex_iterator it(tag.begin(), tag.end(), file), done; it != done; ++it) {
    icons.push_back(it->str());
  }
  return icons;
}

// Owner 2026-12-03: the desktop reuses what the phone has. Every call key that exists on both layouts draws the same icon
// file(s), in the same states, as the phone's key for the same action.
TEST(ShellCallChromeRmlTest, EveryCallKeyTheDesktopSharesWithThePhoneUsesThePhonesIcons) {
  ASSERT_TRUE(LocalizationService::Instance().LoadFromAssets(PP_BROWSER_ASSETS_DIR));
  LocalizationService::Instance().SetPreferredLanguage("en");
  ShellState phone = WideCall(true);
  phone.layout_mode = LayoutMode::Compact;
  phone.call_in_progress.show_speaker = true;
  phone.call_in_progress.show_invite = true;
  phone.call_in_progress.mode = CallChromeMode::Expanded;
  ShellState wide = WideCall(true);
  wide.call_in_progress.show_speaker = true;
  wide.call_in_progress.show_invite = true;
  const std::string phone_page = CallInProgressRml(phone);
  ShellState calling = wide;
  calling.call_in_progress.calling = true;
  ShellState window = wide;
  window.call_picture = CallPicture::FillWindow;
  const std::string desktops[] = {CallLiveSlotRml(wide, false), CallLiveSlotRml(wide, true),
                                  CallLiveSlotRml(calling, false), CallInProgressRml(window)};
  for (const char* event : {"call_leave()", "call_mute()", "call_speaker()", "call_camera()", "call_invite()"}) {
    const std::vector<std::string> expected = IconsOfKey(phone_page, event);
    ASSERT_FALSE(expected.empty()) << event << ": the phone has this key";
    for (const std::string& rml : desktops) {
      if (rml.find(std::string("data-event-click=\"") + event + "\"") == std::string::npos) {
        continue; // the key strip of the fill-window page has no mute / speaker / camera
      }
      EXPECT_EQ(IconsOfKey(rml, event), expected) << event;
    }
  }
  // Ring: Decline, answer with voice, answer (video or voice).
  ShellState phone_ring;
  phone_ring.layout_mode = LayoutMode::Compact;
  phone_ring.call_ring.active = true;
  ShellState wide_ring = phone_ring;
  wide_ring.layout_mode = LayoutMode::Expanded;
  wide_ring.nav_tab = NavTab::Sessions;
  for (const char* event : {"call_decline()", "call_accept_voice()", "call_accept()"}) {
    const std::vector<std::string> expected = IconsOfKey(CallRingRml(phone_ring), event);
    ASSERT_FALSE(expected.empty()) << event;
    EXPECT_EQ(IconsOfKey(CallRingRml(wide_ring), event), expected) << event << ": ring card";
    EXPECT_EQ(IconsOfKey(CallRingFloatRml(wide_ring), event), expected) << event << ": floating ring card";
  }
  // The hang-up key's glyph is drawn in its own square box (a cropped one is stretched by its content).
  const size_t key = desktops[0].find("id=\"call-live-end\"");
  ASSERT_NE(key, std::string::npos);
  EXPECT_FALSE(Has(desktops[0].substr(key, desktops[0].find("</button>", key) - key), "crop-to-content"));
}

// The phone keeps its page and its chip; the wide layout's in-progress mount holds only the picture filling the window,
// the card (and the picture in the call's chat) are the slot's. Every one of them can hang up.
TEST(ShellCallChromeRmlTest, EachPlaceHasItsOwnChromeAndEachCanHangUp) {
  ShellState phone = WideCall();
  phone.layout_mode = LayoutMode::Compact;
  phone.call_in_progress.mode = CallChromeMode::Expanded;
  const std::string page = CallInProgressRml(phone);
  phone.call_in_progress.mode = CallChromeMode::Minimized;
  const std::string chip = CallInProgressRml(phone);
  EXPECT_NE(page, chip);
  EXPECT_TRUE(Has(page, "call_leave()"));
  EXPECT_TRUE(Has(chip, "call_leave()"));

  ShellState wide = WideCall(true);
  for (const CallChromeMode mode : {CallChromeMode::Expanded, CallChromeMode::Minimized, CallChromeMode::Immersive}) {
    wide.call_in_progress.mode = mode;
    EXPECT_TRUE(CallInProgressRml(wide).empty()) << "nothing over the window: the card is in the pane";
  }
  EXPECT_TRUE(Has(CallLiveSlotRml(wide, false), "id=\"call-live-card\""));
  EXPECT_TRUE(Has(CallLiveSlotRml(wide, false), "call_leave()"));
  EXPECT_TRUE(Has(CallLiveSlotRml(wide, true), "id=\"call-picture\""));
  EXPECT_TRUE(Has(CallLiveSlotRml(wide, true), "call_leave()"));
  wide.call_picture = CallPicture::FillWindow;
  const std::string window = CallInProgressRml(wide);
  EXPECT_TRUE(Has(window, "shell-layer-call-immersive"));
  EXPECT_TRUE(Has(window, "id=\"call-window-end\""));
  EXPECT_TRUE(Has(window, "call_picture_restore()"));
}

// The safety net: with no call slot for the current pane the card floats at the window's top in the root mount, with its
// hang-up key.
TEST(ShellCallChromeRmlTest, WithNoCallSlotTheWideCardFloatsAtTheWindowsTop) {
  ShellState wide = WideCall(true);
  wide.primary_pane_key = "not_a_registered_pane";
  const std::string rml = CallInProgressRml(wide);
  EXPECT_TRUE(Has(rml, "call-ring-float"));
  EXPECT_TRUE(Has(rml, "id=\"call-live-card\""));
  EXPECT_TRUE(Has(rml, "call_leave()"));
}

// "More" holds make a group and flip the camera; it is on the card only when one of them is offered. Add people is
// its own key (the phone's person-plus), never inside More. (The overflow key that shows only while a narrow pane folds
// the secondary keys - review F2 - is another key, "call-live-overflow", hidden by the RCSS otherwise.)
TEST(ShellCallChromeRmlTest, TheWideCardsMoreKeyIsThereOnlyWithSomethingInIt) {
  const char* const more_key = "id=\"call-live-more\"";
  ShellState state = WideCall();
  EXPECT_FALSE(Has(CallLiveSlotRml(state, false), more_key));
  for (const int which : {0, 1}) {
    ShellState offered = state;
    offered.call_in_progress.show_make_group = which == 0;
    offered.call_in_progress.show_flip = which == 1;
    const std::string rml = CallLiveSlotRml(offered, false);
    EXPECT_TRUE(Has(rml, more_key)) << which;
    EXPECT_LT(rml.find("call_camera()"), rml.find(more_key)) << "after the camera";
    EXPECT_LT(rml.find(more_key), rml.find("call_leave()")) << "before End";
    // The More key's three dots keep their own square box (cropped to content they are stretched into bars).
    const size_t more = rml.find(more_key);
    const size_t icon = rml.find("<svg", more);
    EXPECT_NE(rml.find("icons/more.svg", icon), std::string::npos);
    EXPECT_EQ(rml.substr(icon, rml.find("</svg>", icon) - icon).find("crop-to-content"), std::string::npos);
  }
  ShellState inviteOnly = state;
  inviteOnly.call_in_progress.show_invite = true;
  EXPECT_FALSE(Has(CallLiveSlotRml(inviteOnly, false), more_key));
  const std::string folding = CallLiveSlotRml(inviteOnly, false);
  EXPECT_TRUE(Has(folding, "id=\"call-live-overflow\"")) << "keys that can fold: the overflow key for them";
  EXPECT_LT(folding.find("call-live-overflow"), folding.find("call_leave()")) << "End stays the last key";
}

TEST(ShellCallChromeRmlTest, TheWideCardAndPictureHaveAnAddPeopleKeyWhenInvitingIsPossible) {
  ShellState state = WideCall();
  for (const bool picture : {false, true}) {
    EXPECT_FALSE(Has(CallLiveSlotRml(state, picture), "call_invite()")) << picture;
    ShellState offered = state;
    offered.call_in_progress.show_invite = true;
    offered.call_in_progress.show_make_group = true;
    const std::string rml = CallLiveSlotRml(offered, picture);
    const size_t key = rml.find("call_invite()");
    ASSERT_NE(key, std::string::npos) << picture;
    const size_t icon = rml.find("<svg", key);
    EXPECT_LT(icon, rml.find("</div>", key));
    EXPECT_EQ(rml.compare(icon, 40, "<svg src=\"../icons/v2/user-plus.svg\" wid"), 0) << picture;
    EXPECT_LT(rml.find("call_camera()"), key) << "after the camera";
    EXPECT_LT(key, rml.find("call_more()")) << "before More";
    EXPECT_LT(rml.find("call_more()"), rml.find("call_leave()"));
  }
}

// Still ringing them: the red key reads Cancel and ends it; once connected, End; in a group, Leave.
TEST(ShellCallChromeRmlTest, TheWideCardsRedKeyReadsCancelEndOrLeave) {
  ASSERT_TRUE(LocalizationService::Instance().LoadFromAssets(PP_BROWSER_ASSETS_DIR));
  LocalizationService::Instance().SetPreferredLanguage("en");
  ShellState state = WideCall();
  const auto end_label = [](const std::string& rml) {
    const size_t key = rml.find("id=\"call-live-end\"");
    const size_t label = rml.find("call-live-key-label\">", key);
    return rml.substr(label + 21, rml.find('<', label) - label - 21);
  };
  EXPECT_EQ(end_label(CallLiveSlotRml(state, false)), Tr("call.control.end"));
  state.call_in_progress.calling = true;
  EXPECT_EQ(end_label(CallLiveSlotRml(state, false)), Tr("call.cancel_calling"));
  state.call_in_progress.calling = false;
  state.call_in_progress.show_roster = true;
  EXPECT_EQ(end_label(CallLiveSlotRml(state, false)), Tr("call.control.leave"));
  EXPECT_TRUE(Has(CallLiveSlotRml(state, false),
                  "class=\"call-live-btn call-live-btn--end\" type=\"button\" "
                  "data-event-click=\"call_leave()\""));
}

// The card's lines are bound (the clock ticking never rebuilds it); its blank area opens the chat.
TEST(ShellCallChromeRmlTest, TheWideCardIsBoundAndItsBlankAreaOpensTheChat) {
  const std::string rml = CallLiveSlotRml(WideCall(), false);
  EXPECT_TRUE(Has(rml, "{{call_in_progress_card_status}}"));
  EXPECT_TRUE(Has(rml, "data-if=\"call_in_progress_card_note != ''\">{{call_in_progress_card_note}}"));
  EXPECT_TRUE(Has(rml, "data-class-call-live-card--dim=\"call_in_progress_card_dim\""));
  EXPECT_TRUE(Has(rml, "data-event-click=\"call_card_open()\""));
  EXPECT_EQ(Count(rml, "data-model=\"window\""), 1u) << "one model scope";
}

// Which of card and picture the slot holds: the picture only in the call's own chat, with video, two thirds or filling
// the column; collapsed, voice, another page or the kept failed page: the card; filling the window, the call's chat is
// its strip and holds nothing (the picture is the call), any other page the card.
TEST(ShellCallChromeRmlTest, ThePictureIsOnlyInTheCallsChatWithVideo) {
  ShellState video = WideCall(true);
  EXPECT_EQ(CallSlotContentFor(video, true), CallSlotContent::Picture);
  EXPECT_EQ(CallSlotContentFor(video, false), CallSlotContent::Card);
  video.call_picture = CallPicture::FillColumn;
  EXPECT_EQ(CallSlotContentFor(video, true), CallSlotContent::Picture);
  video.call_picture = CallPicture::Collapsed;
  EXPECT_EQ(CallSlotContentFor(video, true), CallSlotContent::Card);
  video.call_picture = CallPicture::FillWindow;
  EXPECT_EQ(CallSlotContentFor(video, true), CallSlotContent::None);
  EXPECT_EQ(CallSlotContentFor(video, false), CallSlotContent::Card);
  EXPECT_EQ(CallSlotContentFor(WideCall(false), true), CallSlotContent::Card) << "voice";
  ShellState kept = WideCall(true);
  kept.call_in_progress.failed_kept = true;
  EXPECT_EQ(CallSlotContentFor(kept, true), CallSlotContent::Card);
  ShellState phone = WideCall(true);
  phone.layout_mode = LayoutMode::Compact;
  EXPECT_EQ(CallSlotContentFor(phone, true), CallSlotContent::None);
  EXPECT_EQ(CallSlotContentFor(ShellState{}, true), CallSlotContent::None);
  // A group's first camera (a roster row's) is video too.
  ShellState group = WideCall(false);
  group.call_in_progress.roster.resize(2);
  group.call_in_progress.roster[1].has_remote_video = true;
  EXPECT_EQ(CallSlotContentFor(group, true), CallSlotContent::Picture);
}

// The picture's height: two thirds of the chat column, less where the reserve would not fit.
TEST(ShellCallChromeRmlTest, ThePictureHeightIsTwoThirdsUntilTheReserveIsReached) {
  EXPECT_EQ(kCallPictureReserveDp, 164);
  EXPECT_EQ(CallPictureHeightDp(776), 517);
  EXPECT_EQ(CallPictureHeightDp(1026), 684) << "the mockup's large window";
  EXPECT_EQ(CallPictureHeightDp(600), 372);
  EXPECT_EQ(CallPictureHeightDp(684), 456) << "the last height with two thirds";
  EXPECT_EQ(CallPictureHeightDp(683), 455) << "the reserve from here down";
  EXPECT_EQ(CallPictureHeightDp(100), 0);
}

// Desktop, 1:1 video: their camera is the big picture, cropped or whole as the frame's shape decides ("auto") until a
// double tap chooses (spotlight_fill, V069), and nothing returns to a grid.
TEST(ShellCallChromeRmlTest, TheOneToOnePictureKeepsItsDoubleTap) {
  ShellState state = WideCall(true);
  EXPECT_TRUE(Has(CallLiveSlotRml(state, true), "tile=\"remote\" fit=\"auto\"")) << "no choice yet";
  state.call_in_progress.spotlight_fit_auto = false;
  state.call_in_progress.spotlight_fill = true;
  const std::string rml = CallLiveSlotRml(state, true);
  const size_t tile = rml.find("id=\"call-remote-tile\"");
  ASSERT_NE(tile, std::string::npos);
  const std::string tag = rml.substr(tile, rml.find('>', tile) - tile);
  EXPECT_TRUE(Has(tag, "fit=\"fill\""));
  EXPECT_TRUE(Has(tag, "data-event-dblclick=\"call_spotlight_fit()\""));
  EXPECT_FALSE(Has(rml, "call_spotlight_grid()"));
  EXPECT_FALSE(Has(rml, "shell-call-fit-btn"));
  state.call_in_progress.spotlight_fill = false;
  EXPECT_TRUE(Has(CallLiveSlotRml(state, true), "tile=\"remote\" fit=\"fit\""));
}

/** A desktop group video call, connected, of us ("11") and one other ("22"), in its chat's picture. */
ShellState DesktopGroupCall() {
  ShellState state = WideCall(true);
  state.call_in_progress.show_roster = true;
  state.call_in_progress.roster.resize(2);
  state.call_in_progress.roster[0].is_local = true;
  state.call_in_progress.roster[0].stream_id = "11";
  state.call_in_progress.roster[1].stream_id = "22";
  return state;
}

// Desktop, group: the picture's grid cards carry the speaking highlight (the same bound `p.speaking` as the phone tiles),
// a tap spotlights.
TEST(ShellCallChromeRmlTest, DesktopGroupGridCardsHaveTheSpeakingHighlight) {
  const std::string rml = CallLiveSlotRml(DesktopGroupCall(), true);
  EXPECT_TRUE(Has(rml, "data-for=\"p : call_in_progress_roster\""));
  EXPECT_TRUE(Has(rml, "data-class-shell-call-peer-card--speaking=\"p.speaking\""));
  EXPECT_TRUE(Has(rml, "data-event-click=\"call_spotlight(p.stream_id)\""));
  EXPECT_FALSE(Has(rml, "call_in_progress_spotlight_rows")) << "someone speaking changes no markup: still the grid";
  EXPECT_FALSE(Has(rml, "call_spotlight_grid()")) << "no grid button on the grid";
}

// Desktop, group, spotlit: a tap on the big card returns to the grid, fill / fit is a corner button beside it, the
// strip keeps its taps, every card has the highlight; "Back to grid" is one of the picture's toggles.
TEST(ShellCallChromeRmlTest, DesktopGroupSpotlitCardTapsBackToTheGridAndFitIsACornerButton) {
  ShellState state = DesktopGroupCall();
  state.call_in_progress.spotlight_stream = "22";
  state.call_in_progress.spotlight_fit_auto = false; // the corner button chose
  state.call_in_progress.spotlight_fill = true;
  const std::string rml = CallLiveSlotRml(state, true);
  EXPECT_FALSE(Has(rml, "data-event-dblclick"));
  const size_t card = rml.find("data-for=\"p : call_in_progress_spotlight_rows\"");
  ASSERT_NE(card, std::string::npos);
  EXPECT_TRUE(Has(rml.substr(card, rml.find('>', card) - card), "data-event-click=\"call_spotlight_grid()\""));
  EXPECT_FALSE(Has(rml, "data-for=\"p : call_in_progress_roster\"")) << "the grid is gone";
  const size_t fit_btn = rml.find("call_spotlight_fit()");
  ASSERT_NE(fit_btn, std::string::npos);
  EXPECT_EQ(Count(rml, "call_spotlight_fit()"), 1u);
  EXPECT_GT(fit_btn, ElementEnd(rml, card)) << "the button is not inside the card";
  EXPECT_LT(fit_btn, rml.find("call-picture-strip")) << "but in the spotlight area";
  EXPECT_TRUE(Has(rml.substr(rml.rfind('<', fit_btn), 120), "shell-call-fit-btn"));
  EXPECT_EQ(Count(rml, "data-class-shell-call-peer-card--speaking=\"p.speaking\""), 2u) << "spotlight and strip";
  EXPECT_TRUE(Has(rml,
                  "id=\"call-picture-grid\" class=\"call-picture-toggle\" type=\"button\" "
                  "data-event-click=\"call_spotlight_grid()\""))
      << "the grid button";

  state.call_in_progress.spotlight_fill = false;
  const std::string fit = CallLiveSlotRml(state, true);
  const size_t fit_at = fit.find("call_spotlight_fit()");
  ASSERT_NE(fit_at, std::string::npos);
  EXPECT_NE(rml.substr(fit_btn, rml.find("</button>", fit_btn) - fit_btn),
            fit.substr(fit_at, fit.find("</button>", fit_at) - fit_at))
      << "two states";
  const size_t spot = fit.find("call_in_progress_spotlight_rows");
  const size_t strip = fit.find("call_in_progress_strip_rows");
  EXPECT_NE(fit.substr(spot, strip - spot).find("fit=\"fit\""), std::string::npos) << "the spotlight letterboxed";
}

/** A phone group call, connected, of us ("11") and one other ("22"). */
ShellState PhoneGroupCall() {
  ShellState state;
  state.layout_mode = LayoutMode::Compact;
  state.call_in_progress.active = true;
  state.call_in_progress.mode = CallChromeMode::Immersive;
  state.call_in_progress.show_roster = true;
  state.call_in_progress.show_invite = true;
  state.call_in_progress.roster.resize(2);
  state.call_in_progress.roster[0].is_local = true;
  state.call_in_progress.roster[0].stream_id = "11";
  state.call_in_progress.roster[1].stream_id = "22";
  return state;
}

size_t Count(const std::string& rml, const std::string& part) {
  size_t n = 0;
  for (size_t at = rml.find(part); at != std::string::npos; at = rml.find(part, at + 1)) {
    ++n;
  }
  return n;
}

/** The index just past the </div> that closes the <div> whose open tag starts at `open_tag_start`. */
size_t ElementEnd(const std::string& rml, const size_t open_tag_start) {
  int depth = 0;
  for (size_t at = rml.rfind('<', open_tag_start); at < rml.size();) {
    const size_t open = rml.find("<div", at);
    const size_t close = rml.find("</div>", at);
    if (close == std::string::npos) {
      break;
    }
    if (open != std::string::npos && open < close) {
      ++depth;
      at = open + 4;
    } else {
      at = close + 6;
      if (--depth == 0) {
        return at;
      }
    }
  }
  return std::string::npos;
}

// V059 on the phone: without a spotlight the 2x2 grid, a tap on a tile spotlights that person, and whoever speaks
// has a ring (a bound class per row, not markup: B146).
TEST(ShellCallChromeRmlTest, PhoneGroupGridTapsToSpotlightAndRingsWhoSpeaks) {
  const ShellState state = PhoneGroupCall();
  const std::string rml = CallInProgressRml(state);
  ASSERT_TRUE(Has(rml, "id=\"call-phone-page\""));
  EXPECT_TRUE(Has(rml,
                  "data-for=\"p : call_in_progress_roster\" class=\"call-phone-tile\" "
                  "data-class-call-phone-tile--on-hold=\"p.on_hold\" "
                  "data-class-call-phone-tile--reconnecting=\"p.reconnecting\" "
                  "data-class-call-phone-tile--speaking=\"p.speaking\" "
                  "data-event-click=\"call_spotlight(p.stream_id)\""));
  EXPECT_FALSE(Has(rml, "call_in_progress_spotlight_rows"));
  EXPECT_FALSE(Has(rml, "call_in_progress_strip_rows"));
  EXPECT_FALSE(Has(rml, "call_spotlight_grid()")) << "no grid button on the grid";
}

// With a spotlight the person fills the area (a tap on them returns to the grid; a small corner button toggles fill /
// fit), the others line up in a strip that taps to spotlight them, the grid button sits in the top row, and the rings
// are on both.
TEST(ShellCallChromeRmlTest, PhoneGroupSpotlightFillsTheAreaWithAStripAndAGridButton) {
  ShellState state = PhoneGroupCall();
  state.call_in_progress.spotlight_stream = "22";
  state.call_in_progress.spotlight_fill = true;
  const std::string rml = CallInProgressRml(state);
  EXPECT_FALSE(Has(rml, "data-for=\"p : call_in_progress_roster\"")) << "the grid is gone";
  EXPECT_TRUE(Has(rml,
                  "data-for=\"p : call_in_progress_spotlight_rows\" class=\"call-phone-tile "
                  "call-phone-tile--spotlit\""));
  EXPECT_FALSE(Has(rml, "data-event-dblclick")) << "the double tap is gone: a tap returns to the grid";
  EXPECT_TRUE(Has(rml,
                  "data-for=\"p : call_in_progress_strip_rows\" class=\"call-phone-tile "
                  "call-phone-tile--strip\""));
  EXPECT_EQ(Count(rml, "data-event-click=\"call_spotlight(p.stream_id)\""), 1u) << "the strip's tap";
  EXPECT_EQ(Count(rml, "data-class-call-phone-tile--speaking=\"p.speaking\""), 2u) << "spotlight and strip";
  const size_t grid = rml.find("data-event-click=\"call_spotlight_grid()\"");
  ASSERT_NE(grid, std::string::npos);
  EXPECT_LT(grid, rml.find("call_invite()")) << "the grid button before add-people";
  EXPECT_LT(rml.find("call-phone-strip"), rml.find("call-phone-controls")) << "the strip above the buttons";
  const size_t spot = rml.find("call_in_progress_spotlight_rows");
  EXPECT_NE(rml.substr(spot, rml.find("call-phone-strip") - spot).find("fit=\"fill\""), std::string::npos);

  state.call_in_progress.spotlight_fill = false;
  const std::string fit = CallInProgressRml(state);
  const size_t fit_spot = fit.find("call_in_progress_spotlight_rows");
  EXPECT_NE(fit.substr(fit_spot, fit.find("call-phone-strip") - fit_spot).find("fit=\"fit\""), std::string::npos)
      << "the spotlight letterboxed";
}

// The spotlit tile is tapped back to the grid; fill / fit is a corner button (>= 44dp in the stylesheet) that sits
// BESIDE the tile, not inside it, so a tap on it never reaches the tile's click and never returns to the grid.
TEST(ShellCallChromeRmlTest, PhoneGroupSpotlitTileTapsBackToTheGridAndFitIsACornerButton) {
  ShellState state = PhoneGroupCall();
  state.call_in_progress.spotlight_stream = "22";
  state.call_in_progress.spotlight_fill = true;
  const std::string rml = CallInProgressRml(state);
  const size_t tile = rml.find("data-for=\"p : call_in_progress_spotlight_rows\"");
  ASSERT_NE(tile, std::string::npos);
  const size_t tile_tag_end = rml.find('>', tile);
  EXPECT_TRUE(Has(rml.substr(tile, tile_tag_end - tile), "data-event-click=\"call_spotlight_grid()\""))
      << "a tap on the big tile is back to the grid";
  const size_t fit_btn = rml.find("call_spotlight_fit()");
  ASSERT_NE(fit_btn, std::string::npos);
  EXPECT_EQ(Count(rml, "call_spotlight_fit()"), 1u);
  EXPECT_GT(fit_btn, ElementEnd(rml, tile)) << "the button is not inside the tile";
  EXPECT_LT(fit_btn, rml.find("call-phone-strip")) << "but still in the spotlight area";
  EXPECT_TRUE(Has(rml.substr(rml.rfind('<', fit_btn), 120), "call-phone-fit-btn"));

  // Two states: the icon shows what the next tap does.
  state.call_in_progress.spotlight_fill = false;
  const std::string fit = CallInProgressRml(state);
  const std::string filled_icon = rml.substr(fit_btn, rml.find("</button>", fit_btn) - fit_btn);
  const size_t fit_at = fit.find("call_spotlight_fit()");
  ASSERT_NE(fit_at, std::string::npos);
  EXPECT_NE(filled_icon, fit.substr(fit_at, fit.find("</button>", fit_at) - fit_at))
      << "the icon changes with the state";
}

// Before the group is spotlit there is no corner button; a 1:1 phone page is untouched by all of this.
TEST(ShellCallChromeRmlTest, PhoneGridAndOneToOnePagesHaveNoSpotlightFitButton) {
  ShellState state = PhoneGroupCall();
  EXPECT_FALSE(Has(CallInProgressRml(state), "call_spotlight_fit()"));
  EXPECT_FALSE(Has(CallInProgressRml(state), "call-phone-fit-btn"));
  state.call_in_progress.show_roster = false;
  state.call_in_progress.spotlight_stream = "22";
  const std::string pair = CallInProgressRml(state);
  EXPECT_FALSE(Has(pair, "call_spotlight_fit()"));
  EXPECT_FALSE(Has(pair, "call_spotlight_grid()"));
  EXPECT_FALSE(Has(pair, "data-event-dblclick"));
  EXPECT_FALSE(Has(pair, "call-phone-fit-btn"));
}

// Before connect the group page keeps its dimmed grid under the step card: no spotlight, no taps, no rings.
TEST(ShellCallChromeRmlTest, PhoneGroupBeforeConnectKeepsTheDimmedGrid) {
  ShellState state = PhoneGroupCall();
  state.call_in_progress.story_active = true;
  state.call_in_progress.spotlight_stream = "22";
  const std::string rml = CallInProgressRml(state);
  EXPECT_TRUE(Has(rml, "call-phone-grid call-phone-grid--dim"));
  EXPECT_TRUE(Has(rml, "data-for=\"p : call_in_progress_roster\""));
  EXPECT_FALSE(Has(rml, "call_in_progress_spotlight_rows"));
  EXPECT_FALSE(Has(rml, "call_spotlight"));
  EXPECT_FALSE(Has(rml, "p.speaking"));
}

// #165: the connection story always shows all its steps; which are done (✓), which is current (moving dot) and which are
// plain dots is bound to the story's stage, not written into the markup, so a stage advance dirties and never remounts
// (a remount restarted the pair's spark and the spinner). Same for the 1:1 page and the group card.
std::string StepMarkup(const int i) {
  const std::string stage = "call_in_progress_story_stage";
  return "<div class=\"call-phone-step\" data-class-call-phone-step--done=\"" + stage + " > " + std::to_string(i) +
         "\" data-class-call-phone-step--current=\"" + stage + " == " + std::to_string(i) +
         "\"><div class=\"call-phone-step-dot\"><svg data-if=\"" + stage + " > " + std::to_string(i) +
         "\" src=\"../icons/v2/check.svg\" width=\"12\" height=\"12\"></svg></div><p "
         "class=\"call-phone-step-text\">{{call_in_progress_story_step" +
         std::to_string(i + 1) + "}}</p></div>";
}

TEST(ShellCallChromeRmlTest, PhoneStoryShowsAllStepsAndTheReachedOnesAreBoundToTheStage) {
  for (const bool roster : {false, true}) { // false = 1:1 page, true = group card
    std::string first;
    for (int stage = 0; stage < 4; ++stage) {
      ShellState state = PhoneGroupCall();
      state.call_in_progress.show_roster = roster;
      state.call_in_progress.story_active = true;
      state.call_in_progress.story_stage = stage;
      const std::string rml = CallInProgressRml(state);
      if (stage == 0) {
        first = rml;
      }
      EXPECT_EQ(rml, first) << "a stage advance does not change the markup: roster=" << roster << " stage=" << stage;
      EXPECT_EQ(Count(rml, "<div class=\"call-phone-step-dot\">"), 3u);
      size_t last = 0;
      for (int i = 0; i < 3; ++i) {
        const size_t at = rml.find(StepMarkup(i));
        EXPECT_NE(at, std::string::npos) << "roster=" << roster << " step=" << i + 1;
        EXPECT_GE(at, last); // in order
        last = at;
      }
      EXPECT_EQ(Count(rml, "call-phone-step--current"), 3u) << "only as bound classes";
    }
  }

  // #172: a 1:1 call's five steps: calling, answered, matching, encrypted channel, connected.
  ShellState five = PhoneGroupCall();
  five.call_in_progress.show_roster = false;
  five.call_in_progress.story_active = true;
  five.call_in_progress.story_step_count = 5;
  const std::string rml = CallInProgressRml(five);
  EXPECT_EQ(Count(rml, "<div class=\"call-phone-step-dot\">"), 5u);
  size_t last = 0;
  for (int i = 0; i < 5; ++i) {
    const size_t at = rml.find(StepMarkup(i));
    EXPECT_NE(at, std::string::npos) << "five steps step=" << i + 1;
    EXPECT_GE(at, last);
    last = at;
  }

  // "How this call got through" still lists every line so far.
  ShellState state = PhoneGroupCall();
  state.call_in_progress.show_roster = false;
  state.call_in_progress.story_active = true;
  state.call_in_progress.story_sheet_open = true;
  state.call_in_progress.story_lines = {{.time = "10:02", .text = "You called"},
                                        {.time = "3.0 s", .text = "They answered"},
                                        {.time = "4.8 s", .text = "Connected directly", .secure = true}};
  const std::string sheet = CallInProgressRml(state);
  EXPECT_EQ(Count(sheet, "<div class=\"call-phone-event-dot\">"), 3u);
  EXPECT_TRUE(Has(sheet, "You called"));
  EXPECT_TRUE(Has(sheet, "They answered"));
  EXPECT_TRUE(Has(sheet, "Connected directly"));
}

// The rows of the connecting list per kind of call: a 1:1 answerer's three lead rows (done, their words written in)
// plus its four steps = 7; the caller's own five; a group's three; the video card's four, without the lead rows.
TEST(ShellCallChromeRmlTest, PhoneStoryRowsPerKindOfCall) {
  const auto rows = [](const ShellState& state) {
    return Count(CallInProgressRml(state), "<div class=\"call-phone-step-dot\">");
  };
  ShellState answerer = PhoneGroupCall();
  answerer.call_in_progress.show_roster = false;
  answerer.call_in_progress.story_active = true;
  answerer.call_in_progress.story_step_count = 4;
  answerer.call_in_progress.story_lead = {"Call received", "On the encrypted network", "Wang"};
  EXPECT_EQ(rows(answerer), 7u);
  const std::string answerer_rml = CallInProgressRml(answerer);
  EXPECT_LT(answerer_rml.find("Call received"), answerer_rml.find("On the encrypted network"));
  EXPECT_LT(answerer_rml.find("Wang"), answerer_rml.find("{{call_in_progress_story_step1}}"));
  for (const char* lead : {"Call received", "On the encrypted network", "Wang"}) {
    EXPECT_TRUE(Has(answerer_rml, std::string("<div class=\"call-phone-step call-phone-step--done\"><div "
                                              "class=\"call-phone-step-dot\"><svg src=\"../icons/v2/check.svg\" "
                                              "width=\"12\" height=\"12\"></svg></div><p "
                                              "class=\"call-phone-step-text\">") +
                                      lead + "</p>"))
        << lead << " is a done row";
  }

  ShellState caller = answerer;
  caller.call_in_progress.story_lead.clear();
  caller.call_in_progress.story_step_count = 5;
  EXPECT_EQ(rows(caller), 5u);

  ShellState group = answerer;
  group.call_in_progress.show_roster = true;
  group.call_in_progress.story_lead.clear();
  group.call_in_progress.story_step_count = 3;
  EXPECT_EQ(rows(group), 3u);

  ShellState video = answerer; // the lead rows are not carried into the camera card
  video.call_in_progress.stage_visible = true;
  EXPECT_EQ(rows(video), 4u);
  EXPECT_TRUE(Has(CallInProgressRml(video), "call-phone-story call-phone-story--card"));
}

// The callee's page (the answering page of an answered call, and the video card's pair): us first and them second as
// always, the spark running towards us; the caller's page has no such class.
TEST(ShellCallChromeRmlTest, ThePairKeepsUsFirstAndOnlyTheCalleesSparkRunsTowardsUs) {
  for (const bool video_card : {false, true}) {
    ShellState state = PhoneGroupCall();
    state.call_in_progress.show_roster = false;
    state.call_in_progress.story_active = true;
    state.call_in_progress.stage_visible = video_card;
    state.call_in_progress.self_avatar_letter = "S";
    state.call_in_progress.peer_avatar_letter = "P";
    state.call_in_progress.story_inbound = true;
    const std::string callee = CallInProgressRml(state);
    EXPECT_TRUE(Has(callee, "call-phone-pair-path call-phone-pair-path--inbound")) << video_card;
    EXPECT_LT(callee.find("avatar-letter\">S"), callee.find("avatar-letter\">P")) << "us first, " << video_card;
    state.call_in_progress.story_inbound = false;
    const std::string caller = CallInProgressRml(state);
    EXPECT_FALSE(Has(caller, "call-phone-pair-path--inbound")) << video_card;
    EXPECT_TRUE(Has(caller, "class=\"call-phone-pair-path\"")) << video_card;
    EXPECT_LT(caller.find("avatar-letter\">S"), caller.find("avatar-letter\">P")) << "us first, " << video_card;
    EXPECT_TRUE(Has(caller, "call-phone-pair-name call-phone-pair-name--peer\">{{call_in_progress_phone_title}}"));
  }
}

// A list that does not fit moves up inside a clip of fixed height: the clip's height and the list's negative margin
// are written in; with the height unknown nothing is clipped or moved.
TEST(ShellCallChromeRmlTest, ALongListIsClippedAndMovedUpByBoundStyles) {
  ShellState state = PhoneGroupCall();
  state.call_in_progress.show_roster = false;
  state.call_in_progress.story_active = true;
  state.call_in_progress.story_step_count = 4;
  state.call_in_progress.story_lead = {"a", "b", "c"};
  const std::string rml = CallInProgressRml(state);
  EXPECT_TRUE(Has(rml, "<div class=\"call-phone-steps-clip\" data-style-height=\"call_in_progress_story_clip\">"));
  EXPECT_TRUE(Has(rml, "<div class=\"call-phone-steps\" data-style-margin-top=\"call_in_progress_story_offset\">"));
  // The scroll is bound (a stage advance moves the list without a remount): its values are not in the markup.
  state.call_in_progress.story_clip = "158dp"; // five rows: 5 * 34 - 12
  state.call_in_progress.story_offset = "-68dp";
  EXPECT_EQ(CallInProgressRml(state), rml);
  // Without lead rows (a caller's, a group's list) there is no clip and no bound offset at all.
  state.call_in_progress.story_lead.clear();
  EXPECT_FALSE(Has(CallInProgressRml(state), "call-phone-steps-clip"));
  EXPECT_FALSE(Has(CallInProgressRml(state), "data-style-margin-top"));
}

// V060: a person on hold has "On hold" on their tile (dimmed), and a paused camera says so — per row, bound.
TEST(ShellCallChromeRmlTest, PhoneGroupTilesShowWhoIsOnHoldAndWhoseCameraIsPaused) {
  const std::string rml = CallInProgressRml(PhoneGroupCall());
  EXPECT_TRUE(Has(rml, "<div class=\"call-hold-pill call-hold-pill--tile\" data-if=\"p.on_hold\">"));
  EXPECT_TRUE(Has(rml, "data-class-call-phone-tile--on-hold=\"p.on_hold\""));
  // Our own tile never says "camera paused" (it says "Restoring video…" below, or nothing): never both lines.
  EXPECT_TRUE(Has(rml, "data-if=\"p.video_paused && !p.is_local && !p.on_hold\""));
  EXPECT_FALSE(Has(rml, "data-if=\"p.video_paused && !p.on_hold\""));
  // B225: our own tile says "Restoring video…" while the camera is wanted but not on yet.
  EXPECT_TRUE(Has(rml, "data-if=\"p.is_local && p.camera_resuming\""));
}

// V060: the 1:1 voice page shows "On hold" under the name while the call is on hold on either side.
TEST(ShellCallChromeRmlTest, PhoneVoiceCallShowsOnHoldUnderTheName) {
  ShellState state = PhoneGroupCall();
  state.call_in_progress.show_roster = false;
  const std::string rml = CallInProgressRml(state);
  EXPECT_TRUE(Has(rml, "<div class=\"call-hold-pill call-hold-pill--hero\" data-if=\"call_in_progress_on_hold\">"));
}

// V060: desktop cards and the roster chips show hold too.
TEST(ShellCallChromeRmlTest, DesktopCardsShowWhoIsOnHold) {
  ShellState state = PhoneGroupCall();
  state.layout_mode = LayoutMode::Expanded;
  state.call_in_progress.stage_visible = true;
  const std::string picture = CallLiveSlotRml(state, true);
  EXPECT_TRUE(Has(picture, "data-class-shell-call-peer-card--on-hold=\"p.on_hold\""));
  EXPECT_TRUE(Has(picture, "<div class=\"call-hold-pill\" data-if=\"p.on_hold\">"));
}

// V067: someone nothing has come from for a few seconds reads "Reconnecting…" on their tile and card, dimmed, with no
// "starting video" note over it — per row, bound.
TEST(ShellCallChromeRmlTest, TilesAndCardsShowWhoIsReconnecting) {
  ShellState state = PhoneGroupCall();
  const std::string tiles = CallInProgressRml(state);
  EXPECT_TRUE(Has(tiles,
                  "<div class=\"call-hold-pill call-reconnect-pill call-hold-pill--tile\" "
                  "data-if=\"p.reconnecting && !p.on_hold\">"));
  EXPECT_TRUE(Has(tiles, "data-class-call-phone-tile--reconnecting=\"p.reconnecting\""));
  EXPECT_TRUE(Has(tiles, "data-if=\"!p.is_local && p.video_enabled && !p.has_remote_video && !p.reconnecting\""));
  state.layout_mode = LayoutMode::Expanded;
  state.call_in_progress.stage_visible = true;
  const std::string cards = CallLiveSlotRml(state, true);
  EXPECT_TRUE(Has(cards, "data-class-shell-call-peer-card--reconnecting=\"p.reconnecting\""));
  EXPECT_TRUE(
      Has(cards, "<div class=\"call-hold-pill call-reconnect-pill\" data-if=\"p.reconnecting && !p.on_hold\">"));
}

// 1:1 video: their camera big, ours small; a tap on the small one swaps them (spotlights the one it shows).
TEST(ShellCallChromeRmlTest, PhoneVideoCallSwapsOnATapOnTheSmallPicture) {
  ShellState state = PhoneGroupCall();
  state.call_in_progress.show_roster = false;
  state.call_in_progress.stage_visible = true;
  state.call_in_progress.spotlight_stream = "22";
  const std::string normal = CallInProgressRml(state);
  EXPECT_TRUE(Has(normal,
                  "class=\"call-phone-pip\" id=\"call-local-tile\" tile=\"local\" "
                  "data-if=\"call_in_progress_local_preview\" data-event-click=\"call_spotlight('11')\""));
  EXPECT_TRUE(Has(normal, "class=\"call-phone-remote\" id=\"call-remote-tile\" tile=\"remote\">"));
  EXPECT_TRUE(Has(normal, "<div class=\"call-hold-pill call-hold-pill--who\" data-if=\"call_in_progress_on_hold\">"))
      << "V060: their picture may still run while they are on hold";

  state.call_in_progress.spotlight_stream = "11";
  const std::string swapped = CallInProgressRml(state);
  EXPECT_TRUE(Has(swapped,
                  "<call-video-tile class=\"call-phone-remote\" tile=\"local\" "
                  "data-if=\"call_in_progress_local_preview\">"));
  EXPECT_TRUE(Has(swapped, "tile=\"remote\" data-if=\"!call_in_progress_local_preview\"")) << "camera off: theirs";
  EXPECT_TRUE(Has(swapped,
                  "class=\"call-phone-pip\" tile=\"remote\" "
                  "data-if=\"call_in_progress_local_preview\" data-event-click=\"call_spotlight('22')\""));
  EXPECT_FALSE(Has(swapped, "call_spotlight_grid()"));
}

// B225, 1:1: while our camera is on its way back (no preview yet) the small picture's place is a dark box with the words.
TEST(ShellCallChromeRmlTest, PhoneVideoCallShowsAPlaceholderWhereOurPictureWillBe) {
  ShellState state = PhoneGroupCall();
  state.call_in_progress.show_roster = false;
  state.call_in_progress.stage_visible = true;
  const std::string rml = CallInProgressRml(state);
  EXPECT_TRUE(Has(rml,
                  "<div class=\"call-phone-pip call-phone-pip--resuming\" "
                  "data-if=\"!call_in_progress_local_preview && call_in_progress_camera_resuming\">"
                  "<p class=\"call-phone-tile-note\">" +
                      Tr("call.placeholder.camera_resuming") + "</p></div>"));
}

TEST(ShellCallChromeRmlTest, DesktopCallShowsAPlaceholderWhereOurPictureWillBe) {
  const std::string rml = CallLiveSlotRml(WideCall(true), true);
  EXPECT_TRUE(Has(rml,
                  "<div class=\"call-picture-pip call-picture-pip--resuming\" "
                  "data-if=\"!call_in_progress_local_preview && call_in_progress_camera_resuming\"><p "
                  "class=\"call-picture-pip-note\">" +
                      Tr("call.placeholder.camera_resuming") + "</p></div>"));
}

// #83: the flip button is lit while the front camera is in use and plain on the rear one (a bound class, no animation).
TEST(ShellCallChromeRmlTest, PhoneVideoFlipButtonIsLitOnTheFrontCamera) {
  ShellState state = PhoneGroupCall();
  state.call_in_progress.show_roster = false;
  state.call_in_progress.stage_visible = true;
  state.call_in_progress.show_flip = true;
  const std::string rml = CallInProgressRml(state);
  EXPECT_TRUE(Has(rml,
                  "data-event-click=\"call_flip_camera()\" "
                  "data-class-call-phone-control--on=\"call_in_progress_camera_front\""));
}

// #189: the minimised chip is the full bar (title, timer, quality, mute, hang-up) ...
TEST(ShellCallChromeRmlTest, TheMinimisedFullBarHasTitleTimerQualityAndButtons) {
  ShellState state;
  state.layout_mode = LayoutMode::Compact; // the phone's chip (the wide layout has its card)
  state.call_in_progress.active = true;
  state.call_in_progress.mode = CallChromeMode::Minimized;
  const std::string rml = CallInProgressRml(state);
  EXPECT_TRUE(Has(rml, "call_in_progress_title"));
  EXPECT_TRUE(Has(rml, "call_in_progress_subtitle"));
  EXPECT_TRUE(Has(rml, "shell-call-quality"));
  EXPECT_TRUE(Has(rml, "call_mute()"));
  EXPECT_TRUE(Has(rml, "call_leave()"));
  EXPECT_FALSE(Has(rml, "--handle"));
  // ... also when it sits on a side, until it is tucked.
  state.call_in_progress.minimized_side = CallChipDock::kSideRight;
  state.call_in_progress.minimized_y_permille = 500;
  EXPECT_TRUE(Has(CallInProgressRml(state), "call_leave()"));
}

// ... and, thrown to a side edge, the handle: only the phone, 12dp of it beyond that edge.
TEST(ShellCallChromeRmlTest, TheMinimisedHandleIsOnlyTheIconHangingOnItsEdge) {
  ShellState state;
  state.layout_mode = LayoutMode::Compact; // the phone's chip (the wide layout has its card)
  state.call_in_progress.active = true;
  state.call_in_progress.mode = CallChromeMode::Minimized;
  state.call_in_progress.minimized_side = CallChipDock::kSideRight;
  state.call_in_progress.minimized_y_permille = 500;
  state.call_in_progress.minimized_tucked = true;
  const std::string right = CallInProgressRml(state);
  EXPECT_TRUE(Has(right, "shell-call-minimized-chip--handle"));
  EXPECT_TRUE(Has(right, "shell-call-minimized-icon"));
  EXPECT_TRUE(Has(right, "../icons/v2/phone.svg"));
  EXPECT_TRUE(Has(right, "right:-12dp"));
  EXPECT_FALSE(Has(right, "call_in_progress_title"));
  EXPECT_FALSE(Has(right, "call_in_progress_subtitle"));
  EXPECT_FALSE(Has(right, "<button"));
  state.call_in_progress.minimized_side = CallChipDock::kSideLeft;
  EXPECT_TRUE(Has(CallInProgressRml(state), "left:-12dp"));
  // The default corner has no edge to hang on: always the bar.
  state.call_in_progress.minimized_side = CallChipDock::kSideDefault;
  EXPECT_FALSE(Has(CallInProgressRml(state), "--handle"));
}

// #166: the minimised chip. Never dragged this call: the default top-right corner class, no inline place — as before.
// Dropped on a side: anchored on that side by an inline style, its top from CallChipDock::Place, no corner class.
TEST(ShellCallChromeRmlTest, TheMinimisedChipKeepsItsCornerUntilDraggedThenSitsWhereItWasDropped) {
  {
    ShellState state;
    state.layout_mode = LayoutMode::Compact; // the phone's chip: the wide layout has its card (CallCardTest)
    state.call_in_progress.active = true;
    state.call_in_progress.mode = CallChromeMode::Minimized;
    const std::string corner = CallInProgressRml(state);
    EXPECT_TRUE(Has(corner, "class=\"shell-call-minimized-chip row shell-call-minimized-chip--tr\">"));
    EXPECT_FALSE(Has(corner, "style=")) << "no inline place before a drag";

    // The layer and the chip as last laid out (ShellHost::MeasureCallChip): the band is [12, 780 - 72 - 56 = 652].
    state.call_chip_layout.area_height_dp = 780.f;
    state.call_chip_layout.chip_height_dp = 56.f;
    state.call_in_progress.minimized_side = CallChipDock::kSideRight;
    state.call_in_progress.minimized_y_permille = 500;
    const std::string right = CallInProgressRml(state);
    EXPECT_TRUE(Has(right, "style=\"right:12dp;left:auto;top:332.0dp;bottom:auto;\"")) << right;
    EXPECT_FALSE(Has(right, "shell-call-minimized-chip--"));

    state.call_in_progress.minimized_side = CallChipDock::kSideLeft;
    state.call_in_progress.minimized_y_permille = 1000;
    const std::string left = CallInProgressRml(state);
    EXPECT_TRUE(Has(left, "style=\"left:12dp;right:auto;top:652.0dp;bottom:auto;\"")) << left;
    EXPECT_FALSE(Has(left, "shell-call-minimized-chip--"));

    // The chip grew since (the quality words): re-clamped, its bottom still 72dp above the layer's.
    state.call_chip_layout.chip_height_dp = 80.f;
    EXPECT_TRUE(Has(CallInProgressRml(state), "top:628.0dp;"));
  }
}

// #166 (iPhone, 2026-11-08): a dropped chip showed at the top of its side and then moved down to where it was dropped
// (a rebuild placed it with no height measured: the band's top). The markup now reuses where the gesture put it, and
// never falls back to the band's top.
TEST(ShellCallChromeRmlTest, ARebuiltChipKeepsTheTopTheGesturePutItAtAndNeverFallsBackToTheBandsTop) {
  ShellState state;
  state.layout_mode = LayoutMode::Compact; // the phone's chip (the wide layout has its card)
  state.call_in_progress.active = true;
  state.call_in_progress.mode = CallChromeMode::Minimized;
  state.call_in_progress.minimized_side = CallChipDock::kSideRight;
  state.call_in_progress.minimized_y_permille = 545;

  // Nothing measured at all: no top (never "top:12.0dp", the band's top), the side anchor still there.
  const std::string unknown = CallInProgressRml(state);
  EXPECT_TRUE(Has(unknown, "style=\"right:12dp;left:auto;bottom:auto;\"")) << unknown;
  EXPECT_FALSE(Has(unknown, "top:"));

  // The gesture's top for this place, with no heights in the state: exactly that top.
  state.call_chip_layout.place = {CallChipDock::kSideRight, 545};
  state.call_chip_layout.top_dp = 372.2f;
  EXPECT_TRUE(Has(CallInProgressRml(state), "style=\"right:12dp;left:auto;top:372.2dp;bottom:auto;\""));

  // With the heights it was worked out with: the same top (inside the band).
  state.call_chip_layout.area_height_dp = 800.f;
  state.call_chip_layout.chip_height_dp = 56.f;
  EXPECT_TRUE(Has(CallInProgressRml(state), "top:372.2dp;"));
  // The window got shorter since: kept in the band.
  state.call_chip_layout.area_height_dp = 400.f;
  EXPECT_TRUE(Has(CallInProgressRml(state), "top:272.0dp;")); // 400 - 72 - 56

  // A top for another place (an older drop): the share of the band instead, with the heights known.
  state.call_chip_layout.area_height_dp = 800.f;
  state.call_in_progress.minimized_y_permille = 1000;
  EXPECT_TRUE(Has(CallInProgressRml(state), "top:672.0dp;")); // 800 - 72 - 56
}

// The group video page has the flip button too, lit the same way, next to the camera; none while the camera is off.
TEST(ShellCallChromeRmlTest, PhoneGroupVideoHasTheFlipButtonNextToTheCamera) {
  ShellState state = PhoneGroupCall();
  state.call_in_progress.show_camera = true;
  state.call_in_progress.show_flip = true;
  const std::string rml = CallInProgressRml(state);
  const size_t flip = rml.find(
      "data-event-click=\"call_flip_camera()\" "
      "data-class-call-phone-control--on=\"call_in_progress_camera_front\"");
  ASSERT_NE(flip, std::string::npos);
  EXPECT_LT(rml.find("data-event-click=\"call_camera()\""), flip);
  EXPECT_LT(flip, rml.find("data-event-click=\"call_leave()\""));

  state.call_in_progress.show_flip = false;
  EXPECT_FALSE(Has(CallInProgressRml(state), "call_flip_camera()"));
}

// What CaptureCallChrome (CallController.cpp) puts into the layer from a ring: the fields the classification reads.
CallChromeLayer RingLayer(const CallRingState& r) {
  CallChromeLayer layer;
  layer.phone = true;
  layer.ring_active = r.active;
  layer.ring_awaiting_invite = r.awaiting_invite;
  layer.ring_conflict = r.conflict;
  layer.ring_show_pricing = r.show_pricing;
  layer.ring_accept_charge_enabled = r.accept_charge_enabled;
  layer.ring_call_id = r.call_id.c_str();
  layer.ring_caller_label = r.caller_label.c_str();
  layer.ring_media_label = r.media_label.c_str();
  layer.ring_eyebrow = r.eyebrow.c_str();
  layer.ring_conflict_hint = r.conflict_hint.c_str();
  layer.ring_guest_hint = r.guest_hint.c_str();
  layer.ring_accept_label = r.accept_label.c_str();
  layer.ring_voice_answer_label = r.voice_answer_label.c_str();
  layer.ring_decline_label = r.decline_label.c_str();
  layer.ring_pricing_label = r.pricing_label.c_str();
  layer.ring_accept_charge_label = r.accept_charge_label.c_str();
  layer.ring_accept_charge_hint = r.accept_charge_hint.c_str();
  layer.ring_accept_short = r.accept_short.c_str();
  layer.ring_voice_short = r.voice_short.c_str();
  layer.ring_phone_title = r.phone_title.c_str();
  layer.ring_phone_subtitle = r.phone_subtitle.c_str();
  layer.ring_caller_unknown = r.caller_unknown;
  layer.ring_group = r.group;
  layer.ring_video_allowed = r.video_allowed;
  layer.ring_avatar =
      std::string(r.group ? "g" : "p") + (r.has_avatar ? r.avatar_src.c_str() : r.avatar_letter.c_str());
  layer.ring_steps = std::string(r.step1.c_str()) + "|" + r.step2.c_str() + "|" + r.step3.c_str() +
                     (r.step2_current ? "c" : "-") + (r.step3_done ? "d" : "-") + (r.show_steps ? "s" : "-");
  return layer;
}

CallRingState AwaitingRing() {
  CallRingState r;
  r.active = true;
  r.awaiting_invite = true;
  r.accept_label = "Accept";
  r.decline_label = "Decline";
  r.voice_answer_label = "Voice answer";
  r.accept_short = "Accept";
  r.voice_short = "Voice";
  r.phone_title = "Connecting";
  r.step1 = "Call received";
  r.step2 = "Joining";
  r.step3 = "Verifying";
  r.step2_current = true;
  return r;
}

struct RingCase {
  const char* name;
  /** Structure written into the markup (guest line, price block): the page is mounted again; else it only dirties. */
  bool remounts;
  void (*make)(CallRingState&);
};

// The incoming-call page is not remounted when the invite arrives (a remount flashed it), so whatever differs between
// the awaiting placeholder and the real ring must be either structure (the classification remounts) or a bound value
// (same markup, and a dirty). A case that is neither fails here.
TEST(ShellCallChromeRmlTest, FromTheAwaitingPageEveryKindOfRingEndsUpAsAFreshMountOfIt) {
  const RingCase cases[] = {
      {"plain 1:1", false, [](CallRingState&) {}},
      {"video", false,
       [](CallRingState& r) {
         r.video_allowed = true;
         r.accept_label = "Video answer";
         r.accept_short = "Video";
       }},
      {"group", false,
       [](CallRingState& r) {
         r.group = true;
         r.phone_title = "Family";
         r.phone_subtitle = "Bob started a voice call";
       }},
      {"conflict", false,
       [](CallRingState& r) {
         r.conflict = true;
         r.eyebrow = "You're already in a call";
         r.media_label = "Carol is calling";
         r.conflict_hint = "Accepting ends your call with Bob.";
         r.accept_label = "End & accept";
         r.voice_answer_label = "End & accept (voice)";
         r.decline_label = "Ignore";
       }},
      {"paid, charge enabled", true,
       [](CallRingState& r) {
         r.show_pricing = true;
         r.accept_charge_enabled = true;
         r.pricing_label = "Offer 5";
         r.accept_charge_label = "Take 5";
         r.accept_charge_hint = "Not enough";
         r.accept_label = "Accept free";
       }},
      {"paid, charge disabled", true,
       [](CallRingState& r) {
         r.show_pricing = true;
         r.pricing_label = "Offer 5";
         r.accept_charge_label = "Take 5";
         r.accept_charge_hint = "Not enough";
         r.accept_label = "Accept free";
       }},
      {"guest", true, [](CallRingState& r) { r.guest_hint = "Joining shows you to everyone"; }},
      {"unknown caller", false, [](CallRingState& r) { r.caller_unknown = true; }},
      {"conflict + video + guest + paid", true,
       [](CallRingState& r) {
         r.conflict = true;
         r.video_allowed = true;
         r.guest_hint = "Joining shows you to everyone";
         r.show_pricing = true;
         r.conflict_hint = "Accepting ends your call with Bob.";
         r.pricing_label = "Offer 5";
       }},
  };
  for (const RingCase& c : cases) {
    ShellState awaiting;
    awaiting.layout_mode = LayoutMode::Compact;
    awaiting.call_ring = AwaitingRing();
    ShellState ring = awaiting;
    ring.call_ring.awaiting_invite = false;
    ring.call_ring.call_id = "c1";
    ring.call_ring.caller_label = "Bob";
    ring.call_ring.phone_title = "Bob";
    ring.call_ring.phone_subtitle = "PP voice call";
    ring.call_ring.step1 = "Voice call received";
    ring.call_ring.step2_current = false;
    ring.call_ring.step3_done = true;
    ring.call_ring.step3 = "Bob";
    c.make(ring.call_ring);

    const CallChromeUpdate update = ClassifyCallChromeUpdate(RingLayer(awaiting.call_ring), RingLayer(ring.call_ring));
    if (c.remounts) {
      EXPECT_EQ(update, CallChromeUpdate::Remount) << c.name << ": mounted fresh from the real ring's own state";
      continue;
    }
    EXPECT_EQ(update, CallChromeUpdate::DirtyOnly) << c.name << ": a bound-only change must dirty";
    EXPECT_EQ(CallRingRml(awaiting), CallRingRml(ring))
        << c.name << ": not remounted, so the markup must already be the real ring's";
  }
}

// --- DEV/PLAN-call-failed-redial.md 1: Call again / Try later --------------------------------------------------------

ShellState FailedCallPage(const bool phone, const bool group) {
  ShellState state;
  state.layout_mode = phone ? LayoutMode::Compact : LayoutMode::Expanded;
  state.call_in_progress.active = true;
  state.call_in_progress.phone_failed = true;
  state.call_in_progress.show_retry = true;
  state.call_in_progress.show_roster = group;
  state.call_in_progress.offer_redial = !group; // OffersRedial: 1:1 only
  return state;
}

TEST(ShellCallChromeRmlTest, AOneToOneFailedPageOffersCallAgainAndTryLaterOnly) {
  ASSERT_TRUE(LocalizationService::Instance().LoadFromAssets(PP_BROWSER_ASSETS_DIR));
  LocalizationService::Instance().SetPreferredLanguage("zh-Hans");
  const std::string rml = CallInProgressRml(FailedCallPage(/*phone=*/true, /*group=*/false));
  EXPECT_EQ(Tr("call.failed.redial"), "重新呼叫");
  EXPECT_EQ(Tr("call.failed.later"), "稍后再试");
  EXPECT_TRUE(Has(rml, "data-event-click=\"call_redial()\">" + Tr("call.failed.redial") + "<"));
  EXPECT_TRUE(Has(rml, "data-event-click=\"call_leave()\">" + Tr("call.failed.later") + "<")) << "the old Close's End";
  EXPECT_FALSE(Has(rml, "call_retry()"));
  EXPECT_FALSE(Has(rml, Tr("call.failed.retry")));
  EXPECT_FALSE(Has(rml, Tr("call.failed.close")));
  LocalizationService::Instance().SetPreferredLanguage("en");
  EXPECT_EQ(Tr("call.failed.redial"), "Call again");
  EXPECT_EQ(Tr("call.failed.later"), "Try later");
}

TEST(ShellCallChromeRmlTest, AGroupsFailedPageKeepsTryAgainAndClose) {
  ASSERT_TRUE(LocalizationService::Instance().LoadFromAssets(PP_BROWSER_ASSETS_DIR));
  const std::string rml = CallInProgressRml(FailedCallPage(/*phone=*/true, /*group=*/true));
  EXPECT_TRUE(Has(rml, "data-event-click=\"call_retry()\">" + Tr("call.failed.retry") + "<"));
  EXPECT_TRUE(Has(rml, "data-event-click=\"call_leave()\">" + Tr("call.failed.close") + "<"));
  EXPECT_FALSE(Has(rml, "call_redial()"));
  EXPECT_FALSE(Has(rml, Tr("call.failed.later")));
}

TEST(ShellCallChromeRmlTest, TheWideCardsRetryKeyCallsAgainInAOneToOneCallAndRetriesAGroups) {
  for (const bool group : {false, true}) {
    const ShellState state = FailedCallPage(/*phone=*/false, group);
    const std::string rml = CallLiveSlotRml(state, false);
    EXPECT_EQ(Has(rml,
                  "id=\"call-live-retry\" class=\"call-live-btn \" type=\"button\" "
                  "data-event-click=\"call_redial()\""),
              !group);
    EXPECT_EQ(Has(rml,
                  "id=\"call-live-retry\" class=\"call-live-btn \" type=\"button\" "
                  "data-event-click=\"call_retry()\""),
              group);
    EXPECT_LT(rml.find("call-live-retry"), rml.find("call-live-end")) << "End stays the right-most";
  }
}

// DEV/PLAN-call-failed-redial.md 6: the failed page kept with no call behind it is a page, not a call: it cannot shrink
// to the call chip, and the desktop bar has nothing to mute.
TEST(ShellCallChromeRmlTest, TheKeptFailedPageCannotShrinkToTheCallChip) {
  ShellState live = FailedCallPage(/*phone=*/true, /*group=*/false);
  EXPECT_TRUE(Has(CallInProgressRml(live), "call_minimize()")) << "the live failed call can shrink as before";
  ShellState kept = live;
  kept.call_in_progress.failed_kept = true;
  const std::string rml = CallInProgressRml(kept);
  EXPECT_FALSE(Has(rml, "call_minimize()"));
  EXPECT_TRUE(Has(rml, "call_redial()"));
  EXPECT_TRUE(Has(rml, "call_leave()"));
}

TEST(ShellCallChromeRmlTest, TheKeptFailedPageOnTheDesktopCardOnlyCallsAgainOrCloses) {
  ShellState kept = FailedCallPage(/*phone=*/false, /*group=*/false);
  kept.call_in_progress.failed_kept = true;
  kept.nav_tab = NavTab::Sessions; // a pane with a call slot
  EXPECT_TRUE(CallInProgressRml(kept).empty()) << "on the card, never over the window";
  const std::string rml = CallLiveSlotRml(kept, true);
  EXPECT_FALSE(Has(rml, "call-picture")) << "no picture for it";
  EXPECT_TRUE(Has(rml, "call_redial()"));
  EXPECT_TRUE(Has(rml, "call_leave()"));
  EXPECT_FALSE(Has(rml, "call_mute()"));
  EXPECT_FALSE(Has(rml, "call_details()"));
  EXPECT_FALSE(Has(rml, "call_minimize()"));
  EXPECT_TRUE(Has(CallLiveSlotRml(FailedCallPage(false, false), false), "call_mute()")) << "a live call keeps its keys";
}

TEST(ShellCallChromeRmlTest, OnlyALiveCallOrARingAsksForLiveFrames) {
  ShellState kept = FailedCallPage(true, false);
  EXPECT_TRUE(CallChromeWantsLiveFrames(kept)) << "a live call's meters and pulses";
  kept.call_in_progress.failed_kept = true;
  EXPECT_FALSE(CallChromeWantsLiveFrames(kept)) << "the kept page does not move";
  kept.call_ring.active = true;
  EXPECT_TRUE(CallChromeWantsLiveFrames(kept)) << "a ring over it";
  EXPECT_FALSE(CallChromeWantsLiveFrames(ShellState{}));
}

TEST(ShellCallChromeRmlTest, KeepingTheFailedPageRemountsIt) {
  CallChromeSyncGate gate;
  const auto now = std::chrono::steady_clock::now();
  (void)gate.Decide(CallChromeLayer{.in_call_active = true, .in_call_failed_kept = false}, now);
  EXPECT_EQ(gate.Decide(CallChromeLayer{.in_call_active = true, .in_call_failed_kept = true}, now),
            CallChromeUpdate::Remount);
}

// Whether the page offers Call again is written into the markup: a change mounts it again.
TEST(ShellCallChromeRmlTest, OfferingCallAgainRemountsThePage) {
  ShellState before = FailedCallPage(true, false);
  ShellState after = before;
  after.call_in_progress.offer_redial = false;
  CallChromeSyncGate gate;
  const auto now = std::chrono::steady_clock::now();
  (void)gate.Decide(CallChromeLayer{.in_call_active = true, .in_call_offer_redial = true}, now);
  EXPECT_EQ(gate.Decide(CallChromeLayer{.in_call_active = true, .in_call_offer_redial = false}, now),
            CallChromeUpdate::Remount);
}

} // namespace
} // namespace pbr
