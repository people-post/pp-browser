#include "gui/shell/ShellHomeMascot.h"

#include "gui/shell/MascotFigure.h"

#include <ui/dom/Context.h>
#include <ui/dom/Element.h>
#include <ui/dom/ElementDocument.h>
#include <ui/dom/Event.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <random>
#include <string>

namespace pbr {

namespace {

constexpr const char* kLogoId = "home-logo";
constexpr const char* kMascotClass = "home-logo--mascot";
constexpr const char* kSceneClass = "home-logo--xmas";
constexpr const char* kMascotId = "home-mascot";
/** The composer's mount on the AI Home (home.rml); the snow cap sits on its composer (components.rcss). */
constexpr const char* kComposerMountId = "home-composer-mount";
constexpr const char* kComposerMountClass = "home-composer-mount--xmas";
constexpr const char* kCapClass = "home-xmas-cap";
/** Falling flakes round the Christmas mascot (components.rcss .home-xmas-flake-1 ... -9). */
constexpr int kFlakes = 9;
/** The look is read from the clock at most this often (a midnight passes while the app is open). */
constexpr int64_t kLookRecheckMs = 60000;
/** The sleigh act is on (components.rcss: the mascot's own act keyframes run under it). */
constexpr const char* kActClass = "home-logo--act";
/** The hooves throw snow only under this class on the back stage (the reindeer leap all through the act). */
constexpr const char* kActRunClass = "home-xmas-act--run";
/** Frames come every few milliseconds while the act plays (its keyframes run); a gap this long means the app was away
 *  (long enough that a main-thread hitch, e.g. decoding the snow PNG, does not cut the act short). */
constexpr int64_t kActGapMs = 3000;
/** Gifts tossed during the hops, sparkles round the flash, snow puffs behind the hooves (components.rcss). */
constexpr int kGifts = 7; // four boxes, a teddy bear, a little tree, a bell (mockup v20)
constexpr int kSparks = 10;
constexpr int kPuffs = 5;

int64_t SteadyMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

std::string Svg(const std::string& classes, const char* file) {
  return "<svg class=\"" + classes + "\" src=\"../icons/mascot/h-act-" + file + ".svg\"></svg>";
}

/** A painted reindeer (gen_xmas_act.py): four images of the same deer, each clipped to its part, drawn head, hind legs,
 * front legs, body (the body has the others' holes); the head and the legs each swing about their joint. */
std::string Reindeer(const int n) {
  std::string parts;
  for (const char* part : {"head", "hind", "front", "body"}) {
    parts += Svg(std::string("xmas-reindeer-part xmas-reindeer-") + part, (std::string("reindeer-") + part).c_str());
  }
  return "<div class=\"xmas-reindeer xmas-reindeer-" + std::to_string(n) + "\"><div class=\"xmas-reindeer-bob\">" +
         parts + "</div></div>";
}

/** Whether `look` (an id; "" the static icon) is drawn as the sleigh act's still scene. */
bool HasSleighAct(const std::string_view look) {
  return !look.empty() && LookOrDefault(look).act == kSleighAct;
}

/** `base` and the look's own classes after it (its motions and styles, components.rcss). */
std::string WithLookClasses(std::string base, const MascotPackLook& look) {
  if (!look.classes.empty()) {
    base += ' ';
    base += look.classes;
  }
  return base;
}

} // namespace

const char* ShellHomeMascot::StaticRml() {
  return "<img src=\"../branding/app-icon.png\" alt=\"\"/>";
}

std::string ShellHomeMascot::MascotRml(const std::string_view look, const bool scene, const bool squeezed) {
  const MascotPackLook& drawn = LookOrDefault(look);
  const bool christmas_scene = scene && drawn.act == kSleighAct;
  std::string classes = WithLookClasses("ai-dot ai-dot--shown home-mascot", drawn);
  if (christmas_scene) {
    classes += squeezed ? " home-mascot--hidden" : " home-mascot--live";
  }
  std::string rml = "<div id=\"home-mascot\" class=\"" + classes + "\">" + MascotFigureRml(drawn.id) + "</div>";
  if (christmas_scene && !squeezed) {
    // The glow before the mascot (behind it), the snow after it (in front). Squeezed by the keyboard, the mascot is
    // hidden and these go too. The snow cap is the composer's (CapRml, SyncCap).
    std::string snow = "<div class=\"home-xmas-snow\">";
    for (int i = 1; i <= kFlakes; ++i) {
      snow += "<svg class=\"home-xmas-flake home-xmas-flake-" + std::to_string(i) +
              "\" src=\"../icons/mascot/h-flake.svg\"></svg>";
    }
    snow += "</div>";
    rml = "<div class=\"home-xmas-glow\"></div>" + rml + snow;
  }
  return rml;
}

std::string ShellHomeMascot::CapRml() {
  // One whole picture per width, sized and placed on the composer by PlaceCap; the stylesheet shows the phone's or the
  // desktop's by width (the hidden one is never laid out or drawn, so its file is not decoded).
  std::string rml;
  for (const SnowCapPicture* picture : {&kCapPhone, &kCapWide}) {
    rml += std::string("<img class=\"") + picture->css_class + "\" src=\"../icons/mascot/" + picture->file + "\"/>";
  }
  return rml;
}

std::string ShellHomeMascot::ActBackRml(const std::string_view look) {
  std::string puffs;
  for (int i = 1; i <= kPuffs; ++i) {
    puffs += Svg("xmas-puff xmas-puff-" + std::to_string(i), "puff");
  }
  // The rider is the logo's own figure, dressed the same; it is never the element a tap or the tests look up by id.
  return "<div class=\"xmas-centre\">" + Svg("xmas-trail xmas-trail-1", "star") +
         Svg("xmas-trail xmas-trail-2", "star") +
         "</div><div class=\"xmas-team-x\"><div class=\"xmas-team-y\"><div class=\"xmas-team\">"
         "<div class=\"xmas-team-back\">" +
         puffs + Svg("xmas-harness", "harness") + Reindeer(1) + Reindeer(2) + Svg("xmas-sleigh-back", "sleigh-back") +
         "</div><div class=\"" + WithLookClasses("ai-dot ai-dot--shown", LookOrDefault(look)) + " xmas-rider\">" +
         MascotFigureRml(look) + "</div><div class=\"xmas-team-front\">" + Svg("xmas-sleigh-front", "sleigh-front") +
         Svg("xmas-spray", "spray") + "</div></div></div></div>";
}

std::string ShellHomeMascot::ActFrontRml() {
  std::string rml = "<div class=\"xmas-centre\">" + Svg("xmas-flash", "flash");
  for (int i = 1; i <= kSparks; ++i) {
    rml += Svg("xmas-spark xmas-spark-" + std::to_string(i), i % 3 == 1 ? "spark-pale" : "spark-gold");
  }
  for (int i = 1; i <= kGifts; ++i) {
    rml += Svg("xmas-gift xmas-gift-" + std::to_string(i), ("gift-" + std::to_string(i)).c_str());
  }
  return rml + "</div>";
}

void ShellHomeMascot::SetLookPref(const std::string& pref) {
  // Kept as stored: a downloaded look's id is not known until its pack is loaded (ResolveLook draws auto's look for an
  // id no pack in use names).
  look_pref_ = pref;
  look_checked_ms_ = -1;
}

void ShellHomeMascot::SetDateForTest(const int year, const int month, const int day) {
  test_date_ = Date{year, month, day};
  look_checked_ms_ = -1;
}

const std::string& ShellHomeMascot::TodayLook() {
  const int64_t now = SteadyMs();
  if (look_checked_ms_ < 0 || test_date_ || now - look_checked_ms_ >= kLookRecheckMs ||
      look_generation_ != ActiveMascotPackGeneration()) {
    look_generation_ = ActiveMascotPackGeneration();
    look_checked_ms_ = now;
    Date date{};
    if (test_date_) {
      date = *test_date_;
    } else {
      const MascotDate today = MascotToday();
      date = {today.year, today.month, today.day};
    }
    look_ = ResolveLook(look_pref_, date.year, date.month, date.day);
  }
  return look_;
}

void ShellHomeMascot::OnDetach(ui::Element* element) {
  if (!removing_ && element != nullptr && element == logo_) {
    // The Home view is being unloaded: forget the element without touching it.
    logo_ = nullptr;
    mounted_look_.clear();
    mounted_scene_ = false;
    mounted_squeezed_ = false;
    applied_class_.clear();
    model_ = HomeMascotModel{};
    if (act_playing_) {
      NoteMascotDraw(MascotDrawEvent::ActEnded, LookOrDefault(mounted_look_));
    }
    act_playing_ = false; // its elements went with the view
    act_back_ = nullptr;
    act_front_ = nullptr;
  }
}

void ShellHomeMascot::Attach(ui::Element* logo) {
  Detach();
  if (!logo) {
    return;
  }
  logo_ = logo;
  logo_->AddEventListener(ui::EventId::Click, this);
}

void ShellHomeMascot::Detach() {
  StopAct();
  if (logo_) {
    mounted_scene_ = false;
    SyncCap(); // the composer's cap goes with the scene
  }
  if (logo_) {
    removing_ = true; // RemoveEventListener calls OnDetach back
    logo_->RemoveEventListener(ui::EventId::Click, this);
    removing_ = false;
  }
  logo_ = nullptr;
  mounted_look_.clear();
  mounted_scene_ = false;
  mounted_squeezed_ = false;
  applied_class_.clear();
  model_ = HomeMascotModel{};
}

ui::Element* ShellHomeMascot::Mount() const {
  ui::ElementDocument* document = logo_ ? logo_->GetOwnerDocument() : nullptr;
  return document ? document->GetElementById(kComposerMountId) : nullptr;
}

ui::Element* ShellHomeMascot::Cap() const {
  ui::Element* mount = Mount();
  for (int i = 0; mount && i < mount->GetNumChildren(); ++i) {
    if (mount->GetChild(i)->IsClassSet(kCapClass)) {
      return mount->GetChild(i);
    }
  }
  return nullptr;
}

void ShellHomeMascot::SyncCap() {
  ui::Element* mount = Mount();
  if (!mount) {
    return;
  }
  ui::Element* cap = Cap();
  if (mounted_scene_ && !cap) {
    // (Again after the composer is mounted anew: that replaces the mount's children.)
    if (ui::ElementDocument* document = mount->GetOwnerDocument()) {
      ui::ElementPtr fresh = document->CreateElement("div");
      fresh->SetClass(kCapClass, true);
      fresh->SetInnerRML(CapRml().c_str());
      mount->AppendChild(std::move(fresh));
    }
  } else if (!mounted_scene_ && cap) {
    mount->RemoveChild(cap);
  }
  mount->SetClass(kComposerMountClass, mounted_scene_);
}

bool ShellHomeMascot::Squeezed() {
  if (!mounted_scene_) {
    return false; // decided once the scene is in and laid out
  }
  ui::Element* mascot = logo_->GetElementById(kMascotId);
  ui::Element* cap = Cap();
  if (!mascot || !cap || mascot->GetOffsetHeight() <= 0.f || cap->GetOffsetHeight() <= 0.f) {
    return mounted_squeezed_; // not laid out yet: keep what is mounted
  }
  // Layout boxes (no transforms): the cap's box is the strip round the composer's top edge (20dp over it, 14dp under,
  // components.rcss; its picture spills out of it); past three quarters down the strip the mascot would stand in the
  // field.
  const float mascot_bottom = mascot->GetAbsoluteTop() + mascot->GetOffsetHeight();
  const float field_line = cap->GetAbsoluteTop() + cap->GetOffsetHeight() * 0.75f;
  return mascot_bottom > field_line;
}

void ShellHomeMascot::StartAct(const int64_t now) {
  ui::Element* mascot = logo_->GetElementById(kMascotId);
  ui::ElementDocument* document = logo_->GetOwnerDocument();
  if (!mascot || !document) {
    return;
  }
  ui::ElementPtr back = document->CreateElement("div");
  back->SetClass("home-xmas-act", true);
  back->SetClass("home-xmas-act--back", true);
  back->SetClass(kActRunClass, true);
  back->SetInnerRML(ActBackRml(mounted_look_).c_str());
  ui::ElementPtr front = document->CreateElement("div");
  front->SetClass("home-xmas-act", true);
  front->SetClass("home-xmas-act--front", true);
  front->SetInnerRML(ActFrontRml().c_str());
  act_back_ = logo_->InsertBefore(std::move(back), mascot); // behind the mascot
  act_front_ = logo_->AppendChild(std::move(front));        // in front of the snow and the cap
  logo_->SetClass(kActClass, true);
  act_playing_ = true;
  NoteMascotDraw(MascotDrawEvent::ActStarted, LookOrDefault(mounted_look_));
  PlaceScene();
  act_start_ms_ = now;
  act_seen_ms_ = now;
  act_run_ = true;
}

void ShellHomeMascot::StopAct() {
  if (act_playing_) {
    NoteMascotDraw(MascotDrawEvent::ActEnded, LookOrDefault(mounted_look_));
  }
  if (logo_) {
    if (act_back_) {
      logo_->RemoveChild(act_back_);
    }
    if (act_front_) {
      logo_->RemoveChild(act_front_);
    }
    logo_->SetClass(kActClass, false);
  }
  act_back_ = nullptr;
  act_front_ = nullptr;
  act_playing_ = false;
  act_run_ = false;
}

namespace {
/** Sets an inline length in px, only when it moved (a change re-lays the element out); true when it did. */
bool SetPx(ui::Element* element, const char* name, const float px) {
  const ui::Property* now = element->GetLocalProperty(name);
  if (!now || now->unit != ui::Unit::PX || std::abs(now->Get<float>() - px) > 0.25f) {
    element->SetProperty(name, std::to_string(px) + "px");
    return true;
  }
  return false;
}
/** Sets `auto`, only when it is not already (the stylesheet gives a length). */
void SetAuto(ui::Element* element, const char* name) {
  const ui::Property* now = element->GetLocalProperty(name);
  if (!now || now->ToString() != "auto") {
    element->SetProperty(name, "auto");
  }
}
} // namespace

void ShellHomeMascot::PlaceScene() {
  // From the layout (no transforms): the composer (the cap spans it exactly) and where the mascot really stands. The
  // act's stages span the composer column, 230dp over the mascot's top down to the cap's bottom, with their centre on
  // the mascot's middle (the defaults in components.rcss assume the phone).
  if (!act_playing_) {
    return;
  }
  ui::Element* mascot = logo_ ? logo_->GetElementById(kMascotId) : nullptr;
  ui::Element* cap = Cap();
  if (!mascot || !cap || mascot->GetOffsetWidth() <= 0.f || cap->GetOffsetWidth() <= 0.f) {
    return;
  }
  const float dp = logo_->GetContext() ? logo_->GetContext()->GetDensityIndependentPixelRatio() : 1.f;
  const ui::Vector2f m = mascot->GetAbsoluteOffset(ui::BoxArea::Border);
  const float mascot_x = m.x + mascot->GetOffsetWidth() / 2.f;
  const ui::Vector2f c = cap->GetAbsoluteOffset(ui::BoxArea::Border);
  const ui::Vector2f l = logo_->GetAbsoluteOffset(ui::BoxArea::Padding);
  const float top = m.y - 230.f * dp;
  for (ui::Element* stage : {act_back_, act_front_}) {
    if (!stage) {
      continue;
    }
    SetAuto(stage, "right");
    SetAuto(stage, "bottom");
    SetPx(stage, "left", c.x - l.x);
    SetPx(stage, "width", cap->GetOffsetWidth());
    SetPx(stage, "top", top - l.y);
    SetPx(stage, "height", c.y + cap->GetOffsetHeight() - top);
    ui::ElementList anchors;
    stage->GetElementsByClassName(anchors, "xmas-centre");
    stage->GetElementsByClassName(anchors, "xmas-team");
    for (ui::Element* anchor : anchors) {
      SetPx(anchor, "left", mascot_x - c.x);
    }
  }
}

bool ShellHomeMascot::PlaceCap() {
  // From the layout: the composer box drawn into each picture lies on the real composer (its border box), the picture
  // scaled uniformly to the composer's width. Relative to the cap, which holds the pictures (absolute, components.rcss).
  ui::Element* cap = Cap();
  ui::Element* mount = Mount();
  ui::Element* composer = mount ? mount->QuerySelector(".prompt-composer") : nullptr;
  if (!cap || !composer || composer->GetOffsetWidth() <= 0.f) {
    return false;
  }
  if (cap->GetOffsetWidth() <= 0.f) {
    return true; // just put in, not laid out yet: the next frame places the pictures
  }
  const ui::Vector2f c = composer->GetAbsoluteOffset(ui::BoxArea::Border);
  const ui::Vector2f k = cap->GetAbsoluteOffset(ui::BoxArea::Padding);
  const float width = composer->GetOffsetWidth();
  bool moved = false;
  for (const SnowCapPicture* picture : {&kCapPhone, &kCapWide}) {
    ui::Element* image = cap->QuerySelector(std::string(".") + picture->css_class);
    if (!image) {
      continue;
    }
    const float scale = width / (picture->box_right - picture->box_left);
    moved |= SetPx(image, "left", c.x - k.x - picture->box_left * scale);
    moved |= SetPx(image, "top", c.y - k.y - picture->box_top * scale);
    moved |= SetPx(image, "width", picture->width * scale);
    moved |= SetPx(image, "height", picture->height * scale);
  }
  return moved;
}

void ShellHomeMascot::SyncActRun(const int64_t now) {
  const int64_t t = now - act_start_ms_;
  const bool run = t < kRunUntilMs || (t >= kRunAgainMs && t < kRunEndMs);
  if (run != act_run_ && act_back_) {
    act_back_->SetClass(kActRunClass, run);
  }
  act_run_ = run;
}

void ShellHomeMascot::Sync(const bool force_classes) {
  if (!logo_) {
    return;
  }
  const std::string want = animated_ ? TodayLook() : std::string();
  // The Christmas scene only while the Home is the page on screen (the logo is display: none on the phone's widget
  // Home and on other pages; its box is gone with a hidden ancestor too).
  const bool scene = HasSleighAct(want) && on_screen_ && logo_->IsVisible(true);
  const bool squeezed = scene && Squeezed();
  if (want != mounted_look_ || scene != mounted_scene_ || squeezed != mounted_squeezed_ ||
      mounted_generation_ != ActiveMascotPackGeneration()) {
    // Off screen, squeezed or another look: a playing act stops and its elements and class go first.
    StopAct();
    // The icon in home.rml is what a view starts with; the mascot replaces it, and the icon comes back when off.
    logo_->SetInnerRML(!want.empty() ? MascotRml(want, scene, squeezed).c_str() : StaticRml());
    logo_->SetClass(kMascotClass, !want.empty());
    logo_->SetClass(kSceneClass, scene);
    mounted_look_ = want;
    mounted_scene_ = scene;
    mounted_squeezed_ = squeezed;
    mounted_generation_ = ActiveMascotPackGeneration();
    applied_class_.clear();
    model_ = HomeMascotModel{};
    if (!want.empty()) {
      NoteMascotDraw(MascotDrawEvent::LookDrawn, LookOrDefault(want));
    }
  }
  SyncCap();
  if (mounted_look_.empty() || HasSleighAct(mounted_look_)) {
    return; // the static icon, or the Christmas look, whose only motion is its scene's
  }
  const std::string name = AiDotModel::IdleName(model_.Idle());
  if (force_classes || name != applied_class_) {
    if (ui::Element* mascot = logo_->GetElementById(kMascotId)) {
      if (!applied_class_.empty()) {
        mascot->SetClass("ai-dot--" + applied_class_, false);
      }
      if (!name.empty()) {
        mascot->SetClass("ai-dot--" + name, true);
      }
    }
    applied_class_ = name;
  }
}

void ShellHomeMascot::Update(ui::Context* context) {
  ui::Element* logo = nullptr;
  if (context && context->GetNumDocuments() > 0) {
    logo = context->GetDocument(0)->GetElementById(kLogoId);
  }
  if (logo != logo_) {
    Attach(logo);
  }
  if (!logo_) {
    return;
  }
  const int64_t now = NowMs();
  if (act_playing_ && (now - act_start_ms_ >= kActMs || now - act_seen_ms_ > kActGapMs)) {
    StopAct(); // it ended, or the app was away (suspended in the background): back to the still scene
  }
  Sync(false); // mounts the mascot (or the static icon) first
  if (debug_act_delay_ms_ >= 0 && mounted_scene_ && !mounted_squeezed_) {
    if (debug_act_from_ms_ < 0) {
      debug_act_from_ms_ = now;
    }
    if (!act_playing_ && now - debug_act_from_ms_ >= debug_act_delay_ms_) {
      debug_act_delay_ms_ = -1; // once
      StartAct(now);
    }
  }
  if (act_playing_) {
    act_seen_ms_ = now;
    SyncActRun(now);
  }
  cap_moved_ = false;
  if (mounted_scene_) {
    PlaceScene();
    cap_moved_ = PlaceCap();
  }
  seed_ = seed_ * 1664525u + 1013904223u;
  const uint32_t roll = seed_ >> 8;
  const bool movable = active_ && !mounted_look_.empty() && !HasSleighAct(mounted_look_) && logo_->IsVisible();
  model_.SetActive(now, movable, roll);
  model_.Advance(now, LookOrDefault(mounted_look_).motion, roll);
  Sync(false);
}

int64_t ShellHomeMascot::NowMs() const {
  return test_now_ms_ ? *test_now_ms_ : SteadyMs();
}

std::optional<int64_t> ShellHomeMascot::MsUntilNext() const {
  if (cap_moved_) {
    return 0; // lay the cap's pictures out where PlaceCap put them, and check once more
  }
  if (act_playing_) {
    // The next change of the team's run (the snow puffs), or the act's end (its keyframes ask for every frame anyway).
    const int64_t t = NowMs() - act_start_ms_;
    int64_t next = kActMs;
    for (const int64_t edge : {kRunUntilMs, kRunAgainMs, kRunEndMs}) {
      if (t < edge) {
        next = std::min(next, edge);
      }
    }
    return std::max<int64_t>(0, next - t);
  }
  if (debug_act_delay_ms_ >= 0 && debug_act_from_ms_ >= 0) {
    return std::max<int64_t>(0, debug_act_from_ms_ + debug_act_delay_ms_ - NowMs());
  }
  return model_.MsUntilNext(NowMs());
}

void ShellHomeMascot::ProcessEvent(ui::Event& event) {
  if (event.GetId() != ui::EventId::Click || !logo_) {
    return;
  }
  // A tap on the logo only animates it: nothing under it (the drawer's edge swipe, the field) sees it.
  event.StopPropagation();
  if (HasSleighAct(mounted_look_)) {
    // The sleigh act, once per tap, only on the still scene with the mascot in sight; taps while it plays do nothing.
    if (mounted_scene_ && !mounted_squeezed_ && !act_playing_) {
      StartAct(NowMs());
    }
    return;
  }
  if (mounted_look_.empty()) {
    return;
  }
  seed_ = seed_ * 1664525u + 1013904223u + static_cast<uint32_t>(NowMs());
  model_.Tap(NowMs(), LookOrDefault(mounted_look_).motion, seed_ >> 8);
  Sync(false);
}

} // namespace pbr
