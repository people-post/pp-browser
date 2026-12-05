#pragma once

#include <ui/dom/EventListener.h>

#include <chrono>
#include <functional>
#include <optional>
#include <string>

namespace ui {
class Element;
class ElementDocument;
class Event;
} // namespace ui

namespace pbr {

/**
 * Review F5 (no click on a call key is lost): the wide call cards live in the main panes, so a full SyncLayout (a layer
 * opening or closing, the side panel, a page change) rebuilds them, and a press that spans one used to lose its click -
 * the engine forgets a pressed element that is destroyed, so the release clicks nothing (the old "never full SyncLayout"
 * Accept bug). This listener on the shell document remembers which call key (a `button` whose id starts with "call-"
 * and that has a click action) took the press, and notices when that element is destroyed before the release. A
 * release on the rebuilt key with the same id, within kSlopDp and kMaxPress of the press, clicks it once (Element::Click:
 * its own handler runs, so the ring's tap guard still holds). A key that was not rebuilt is left to the engine; a
 * release elsewhere is no click, as without a rebuild. The engine cannot click a destroyed press, so there is no
 * second click; one that came anyway for the same key right after, in the same release, is dropped (EndRelease).
 *
 * Review items 3 and 4: it also remembers when the press began and on which card (`card_of`: the ring or the call the
 * key belongs to, ShellHost::CallKeyCard). A release - re-delivered or the engine's own click - on a key whose card is
 * no longer the one pressed (ring A pressed, ring B in its place) clicks nothing, and the tap guards compare the press's
 * start (PressedAt), not the click's time, whichever way the click comes.
 */
class CallKeyPress : public ui::EventListener {
public:
  using Clock = std::chrono::steady_clock;
  /** How far the release may be from the press (dp), and how long the press may last. */
  static constexpr float kSlopDp = 8.f;
  static constexpr std::chrono::milliseconds kMaxPress{2000};

  /** `card_of(key id)`: which card that key is on now ("" none); a release on another card than the press's is no click. */
  CallKeyPress(std::function<Clock::time_point()> now, std::function<std::string(const std::string&)> card_of);
  ~CallKeyPress() override;

  /** Listens on `document` (once; a new document moves the listeners). */
  void Attach(ui::ElementDocument* document);
  void Detach();

  /** The frame tick: the release that synthesised a click is over, so a later Click is its own, not a duplicate; and a
   *  released press is no longer the one behind a click. */
  void EndRelease();

  /** When the press behind the click being delivered now began (the button or the finger down on a call key); none for
   *  a click with no press of a call key behind it (the keyboard, a programmatic click). */
  std::optional<Clock::time_point> PressedAt() const;

  void ProcessEvent(ui::Event& event) override;
  void OnDetach(ui::Element* element) override;

private:
  void Forget();
  /** The press of `key_id` was on another card than the one that key is on now. */
  bool CardChanged(const std::string& key_id) const;

  std::function<Clock::time_point()> now_;
  std::function<std::string(const std::string&)> card_of_;
  ui::ElementDocument* document_ = nullptr;
  /** The pressed key while it is alive (this listener rides on it to hear it destroyed). */
  ui::Element* pressed_ = nullptr;
  bool pressed_gone_ = false;
  bool removing_ = false;
  bool clicking_ = false;
  std::string pressed_id_;
  float pressed_x_ = 0.f;
  float pressed_y_ = 0.f;
  Clock::time_point pressed_at_{};
  /** The key just clicked for a rebuilt press: an engine click for it right after is a duplicate. */
  std::string clicked_id_;
  /** The last press of a call key, kept through its release's click (until EndRelease after the release): its key, its
   *  start and its card. Empty key: none. */
  std::string press_key_;
  Clock::time_point press_began_{};
  std::string press_card_;
  bool press_released_ = false;
};

} // namespace pbr
