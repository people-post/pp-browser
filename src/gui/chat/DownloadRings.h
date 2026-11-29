#pragma once

#include "feature/conversations/InboxController.h"

#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace ui {
class Element;
}

namespace pbr {

/**
 * The download rings of the not-ready attachment cards (TranscriptRml: `<div class="chat-download-ring" dl-key="…">`).
 * A progress report redraws the ring and the percent of the rings of its key in place (the upload ring's way,
 * PendingUploadRows::DrawProgress): no store read, no rows built, no data model dirtied.
 *
 * The row's markup (`content_rml`) is not changed by a direct drawing. So a key drawn here is drawn again with its true
 * value after the next full sync: a row rebuilt to the very string it had before (the task went back to waiting) would
 * otherwise keep the number drawn over it.
 */
class DownloadRings {
public:
  /** Draws `percent` (-1: waiting, drawn as 0%) on every ring of `key` under `root`. Returns how many rings there are. */
  static int Draw(ui::Element* root, const std::string& key, int percent);

  /** What a not-ready card shows: its state and, while downloading, the percent (-1: waiting, drawn as 0%). */
  struct CardState {
    AttachmentFetchWorkflow::DownloadState state = AttachmentFetchWorkflow::DownloadState::Pending;
    int percent = -1;
  };
  /**
   * A tap on a card's ring, Download or Retry: the cards of the tapped message's file (`dl-card`, TranscriptRml::
   * DownloadStateRml; every message of the chat that shows the same file) show the state now, by replacing the inner
   * markup of that one element: no row is built, no store read, no data model dirtied. `state_of` is asked once, for
   * the tapped message (the state is the file's, the same in every card of it). Not drawn (the card stays as it is,
   * the next full sync draws it): the message has no card here, `state_of` has no answer, or the state is not one a
   * not-ready card shows (Ready, TooLarge). A card already showing it is not touched. The file is remembered for
   * RedrawCards. Returns the cards changed.
   */
  int ShowTapped(ui::Element* root, const std::string& message_id,
                 const std::function<std::optional<CardState>()>& state_of);
  /**
   * The tap handlers run inside the click's dispatch, and the tapped button (with the controller of its data-event-click)
   * is inside the card's markup: replacing that markup there frees the controller while it is still running. So a
   * handler only NoteTapped (true: the caller must schedule ShowNoted for after the dispatch, once per batch), and
   * ShowNoted, run after the dispatch has unwound, draws each noted message's card(s) with ShowTapped. `root` null:
   * the chat is not showing, the notes are dropped. Returns the cards changed.
   */
  bool NoteTapped(const std::string& message_id);
  int ShowNoted(ui::Element* root, const std::function<std::optional<CardState>(const std::string&)>& state_of);
  /** After a full sync's layout: the cards drawn by ShowTapped show the true state again (see the class comment). */
  void RedrawCards(ui::Element* root,
                   const std::function<std::optional<CardState>(const std::string& message_id)>& state_of);

  /** Draws each key's percent; a key that has a ring is remembered for Redraw. Returns the rings drawn. */
  int Apply(ui::Element* root, const std::map<std::string, int>& percents);
  /** A full sync built the rows: the remembered keys are drawn again once the rows are laid out (RedrawDue). */
  void FullSyncDone();
  bool RedrawDue() const { return redraw_due_; }
  /** Draws each remembered key at `percent_of(key)` and forgets them all. */
  void Redraw(ui::Element* root, const std::function<int(const std::string& key)>& percent_of);

private:
  std::set<std::string> touched_;
  /** The files whose cards ShowTapped drew, each with the message that was tapped. */
  std::map<std::string, std::string> touched_cards_;
  /** The messages tapped inside the current dispatch, drawn by ShowNoted afterwards (in tap order, none twice). */
  std::vector<std::string> noted_;
  bool redraw_due_ = false;
};

} // namespace pbr
