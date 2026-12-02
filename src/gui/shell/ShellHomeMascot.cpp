#include "gui/shell/ShellHomeMascot.h"

#include "gui/shell/MascotFigure.h"

#include <ui/dom/Context.h>
#include <ui/dom/Element.h>
#include <ui/dom/ElementDocument.h>
#include <ui/dom/Event.h>

#include <chrono>
#include <random>
#include <string>

namespace pbr {

namespace {

constexpr const char* kLogoId = "home-logo";
constexpr const char* kMascotClass = "home-logo--mascot";
constexpr const char* kSceneClass = "home-logo--xmas";
constexpr const char* kMascotId = "home-mascot";
/** The Christmas look (MascotLook.h HolidayLooks). */
constexpr char kChristmas = 'h';
/** Falling flakes round the Christmas mascot (components.rcss .home-xmas-flake-1 ... -9). */
constexpr int kFlakes = 9;
/** The look is read from the clock at most this often (a midnight passes while the app is open). */
constexpr int64_t kLookRecheckMs = 60000;

int64_t SteadyMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

} // namespace

const char* ShellHomeMascot::StaticRml() {
  return "<img src=\"../branding/app-icon.png\" alt=\"\"/>";
}

std::string ShellHomeMascot::MascotRml(const char look, const bool scene) {
  const char parts = PartsFor(look);
  const bool christmas_scene = scene && parts == kChristmas;
  std::string classes = "ai-dot ai-dot--shown home-mascot";
  if (AiDotModel::Calm(DotLookOf(parts))) {
    classes += " ai-dot--calm";
  }
  if (parts == 'd') {
    classes += " ai-dot--plain";
  }
  if (parts == 'e' || parts == 'f' || parts == 'g' || parts == kChristmas) {
    classes += std::string(" ai-dot--look-") + parts; // the weekend and holiday looks' own motions (components.rcss)
  }
  if (christmas_scene) {
    classes += " home-mascot--live";
  }
  std::string rml = "<div id=\"home-mascot\" class=\"" + classes + "\">" + MascotFigureRml(parts) + "</div>";
  if (christmas_scene) {
    // The glow before the mascot (behind it), the snow and the cap after it (in front).
    std::string snow = "<div class=\"home-xmas-snow\">";
    for (int i = 1; i <= kFlakes; ++i) {
      snow += "<svg class=\"home-xmas-flake home-xmas-flake-" + std::to_string(i) +
              "\" src=\"../icons/mascot/h-flake.svg\"></svg>";
    }
    snow += "</div>";
    rml = "<div class=\"home-xmas-glow\"></div>" + rml + snow +
          "<svg class=\"home-xmas-cap\" src=\"../icons/mascot/h-snowcap.svg\"></svg>";
  }
  return rml;
}

void ShellHomeMascot::SetLookPref(const std::string& pref) {
  look_pref_ = IsLookPref(pref) ? pref : "auto";
  look_checked_ms_ = -1;
}

void ShellHomeMascot::SetDateForTest(const int year, const int month, const int day) {
  test_date_ = Date{year, month, day};
  look_checked_ms_ = -1;
}

char ShellHomeMascot::TodayLook() {
  const int64_t now = SteadyMs();
  if (look_checked_ms_ < 0 || test_date_ || now - look_checked_ms_ >= kLookRecheckMs) {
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
    mounted_look_ = 0;
    mounted_scene_ = false;
    applied_class_.clear();
    model_ = HomeMascotModel{};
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
  if (logo_) {
    removing_ = true; // RemoveEventListener calls OnDetach back
    logo_->RemoveEventListener(ui::EventId::Click, this);
    removing_ = false;
  }
  logo_ = nullptr;
  mounted_look_ = 0;
  mounted_scene_ = false;
  applied_class_.clear();
  model_ = HomeMascotModel{};
}

void ShellHomeMascot::Sync(const bool force_classes) {
  if (!logo_) {
    return;
  }
  const char want = animated_ ? TodayLook() : static_cast<char>(0);
  // The Christmas scene only while the Home is the page on screen (the logo is display: none on the phone's widget
  // Home and on other pages; its box is gone with a hidden ancestor too).
  const bool scene = want != 0 && PartsFor(want) == kChristmas && on_screen_ && logo_->IsVisible(true);
  if (want != mounted_look_ || scene != mounted_scene_) {
    // The icon in home.rml is what a view starts with; the mascot replaces it, and the icon comes back when off.
    logo_->SetInnerRML(want != 0 ? MascotRml(want, scene).c_str() : StaticRml());
    logo_->SetClass(kMascotClass, want != 0);
    logo_->SetClass(kSceneClass, scene);
    mounted_look_ = want;
    mounted_scene_ = scene;
    applied_class_.clear();
    model_ = HomeMascotModel{};
  }
  if (mounted_look_ == 0 || PartsFor(mounted_look_) == kChristmas) {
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
  Sync(false); // mounts the mascot (or the static icon) first
  const int64_t now = SteadyMs();
  seed_ = seed_ * 1664525u + 1013904223u;
  const uint32_t roll = seed_ >> 8;
  const bool movable = active_ && mounted_look_ != 0 && PartsFor(mounted_look_) != kChristmas && logo_->IsVisible();
  model_.SetActive(now, movable, roll);
  model_.Advance(now, DotLookOf(PartsFor(mounted_look_ != 0 ? mounted_look_ : 'b')), roll);
  Sync(false);
}

std::optional<int64_t> ShellHomeMascot::MsUntilNext() const {
  return model_.MsUntilNext(SteadyMs());
}

void ShellHomeMascot::ProcessEvent(ui::Event& event) {
  if (event.GetId() != ui::EventId::Click || !logo_) {
    return;
  }
  // A tap on the logo only animates it: nothing under it (the drawer's edge swipe, the field) sees it.
  event.StopPropagation();
  if (mounted_look_ == 0 || PartsFor(mounted_look_) == kChristmas) {
    return; // the Christmas look's tap act is phase 2 (DEV/PLAN-mascot-look-packs.md P0)
  }
  seed_ = seed_ * 1664525u + 1013904223u + static_cast<uint32_t>(SteadyMs());
  model_.Tap(SteadyMs(), DotLookOf(PartsFor(mounted_look_)), seed_ >> 8);
  Sync(false);
}

} // namespace pbr
