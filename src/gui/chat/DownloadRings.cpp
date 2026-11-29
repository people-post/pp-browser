#include "gui/chat/DownloadRings.h"

#include "gui/chat/TranscriptRml.h"

#include <ui/dom/Element.h>

#include <algorithm>

namespace pbr {

namespace {

ui::Element* FirstOfClass(ui::Element* root, const char* name) {
  ui::ElementList found;
  root->GetElementsByClassName(found, name);
  return found.empty() ? nullptr : found.front();
}

} // namespace

int DownloadRings::Draw(ui::Element* root, const std::string& key, const int percent) {
  if (!root || key.empty() || key.find_first_of("\"\\") != std::string::npos) {
    // Never made: a key is a thread id (util::GenerateUuid) and a hash's hex (AttachmentHashHex), neither of which has
    // a quote or a backslash (download_ring_test: DownloadRingKey). Such a key could not go into the selector
    // unescaped, and nothing would draw its ring before the row's next rebuild.
    return 0;
  }
  ui::ElementList rings;
  root->QuerySelectorAll(rings, "[dl-key=\"" + key + "\"]");
  const int shown = std::max(percent, 0); // waiting (-1) is drawn as 0%
  for (ui::Element* outer : rings) {
    if (ui::Element* ring = FirstOfClass(outer, "chat-pending-ring")) {
      ring->SetProperty("decorator", PendingRingDecorator(shown));
    }
    ui::Element* text = FirstOfClass(outer, "chat-pending-percent");
    if (!text) {
      text = FirstOfClass(outer, "chat-file-percent");
    }
    if (text) {
      text->SetInnerRML(PendingPercentText(shown));
    }
  }
  return static_cast<int>(rings.size());
}

int DownloadRings::Apply(ui::Element* root, const std::map<std::string, int>& percents) {
  int drawn = 0;
  for (const auto& [key, percent] : percents) {
    if (const int rings = Draw(root, key, percent); rings > 0) {
      touched_.insert(key);
      drawn += rings;
    }
  }
  return drawn;
}

void DownloadRings::FullSyncDone() {
  redraw_due_ = !touched_.empty();
}

void DownloadRings::Redraw(ui::Element* root, const std::function<int(const std::string&)>& percent_of) {
  redraw_due_ = false;
  std::set<std::string> keys;
  keys.swap(touched_);
  for (const std::string& key : keys) {
    (void)Draw(root, key, percent_of(key));
  }
}

} // namespace pbr
