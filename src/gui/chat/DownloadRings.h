#pragma once

#include <functional>
#include <map>
#include <set>
#include <string>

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

  /** Draws each key's percent; a key that has a ring is remembered for Redraw. Returns the rings drawn. */
  int Apply(ui::Element* root, const std::map<std::string, int>& percents);
  /** A full sync built the rows: the remembered keys are drawn again once the rows are laid out (RedrawDue). */
  void FullSyncDone();
  bool RedrawDue() const { return redraw_due_; }
  /** Draws each remembered key at `percent_of(key)` and forgets them all. */
  void Redraw(ui::Element* root, const std::function<int(const std::string& key)>& percent_of);

private:
  std::set<std::string> touched_;
  bool redraw_due_ = false;
};

} // namespace pbr
