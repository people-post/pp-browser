#pragma once

#include <ui/dom/EventListener.h>

#include <chrono>
#include <functional>
#include <optional>

namespace ui {
class Context;
class Element;
class ElementDocument;
class Event;
} // namespace ui

namespace pbr {

/**
 * The wide call picture's keys and toggles fade when the pointer has been still (owner 2026-12-02; mockup
 * call-desktop-2026-12-02: "半透明按键条几秒不动会淡出"), in the picture's two-thirds, fill-column and fill-window forms.
 * After kCallPictureKeysIdle with no pointer movement over the picture and no key pressed, the picture on screen
 * (#call-picture / #call-window-picture) gets the class `call-picture--idle` (the RCSS fades the keys and the toggles;
 * hang-up stays) - a class, never a remount. A move over the picture or any key press brings them back; they never
 * fade while the pointer is over a key or a toggle, or while something needs attention (a ring, reconnecting, our
 * video paused, a hint to act on). A press on a faded key - or one shown by a move less than kCallPictureKeysWakeGuard
 * ago, a touch tap - only brings the keys back. One deadline, checked by Tick (the shell's frame loop wakes for it,
 * SecondsUntilDue): no work per frame while idle.
 */
class CallPictureKeys : public ui::EventListener {
public:
  using Clock = std::chrono::steady_clock;

  CallPictureKeys(std::function<Clock::time_point()> now, std::function<ui::Context*()> context);
  ~CallPictureKeys() override;

  /** Listens on `document` (once; a new document moves the listeners). */
  void Attach(ui::ElementDocument* document);
  void Detach();
  /** The call chrome was mounted again: `on_screen` - the wide picture is showing. The keys show and the delay starts. */
  void Remounted(bool on_screen);
  /** Something needs attention: the keys come back (when it begins) and stay while it lasts. */
  void SetAttention(bool attention);
  /** The delay has run out: fade (unless the pointer is over a key or attention holds them, then wait again). */
  void Tick();
  /** Seconds until Tick has something to do; nullopt when nothing is pending. */
  std::optional<double> SecondsUntilDue() const;
  bool Idle() const { return idle_; }

  void ProcessEvent(ui::Event& event) override;
  void OnDetach(ui::Element* element) override;

private:
  void Wake(bool from_event);
  /** The one writer of `idle_`: the state and the pictures' `call-picture--idle` class change together. */
  void SetIdle(bool idle);
  bool PointerOverKeys() const;

  std::function<Clock::time_point()> now_;
  std::function<ui::Context*()> context_;
  ui::ElementDocument* document_ = nullptr;
  bool on_screen_ = false;
  bool idle_ = false;
  bool attention_ = false;
  bool swallow_click_ = false;
  Clock::time_point due_{};
  /** When a move or a key last brought faded keys back (the wake guard runs from it). */
  // A flag and a plain time point, not an optional: gcc 13 reports -Wdangling-pointer on storing a local time point
  // into an optional member here (the Linux build stops on it).
  bool woke_ = false;
  Clock::time_point woke_at_{};
};

} // namespace pbr
