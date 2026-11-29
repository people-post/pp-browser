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

namespace {

bool UnquotableKey(const std::string& key) {
  return key.empty() || key.find_first_of("\"\\") != std::string::npos;
}

bool ShownByANotReadyCard(const AttachmentFetchWorkflow::DownloadState state) {
  return state == AttachmentFetchWorkflow::DownloadState::Downloading ||
         state == AttachmentFetchWorkflow::DownloadState::Pending ||
         state == AttachmentFetchWorkflow::DownloadState::Failed;
}

/** Every `dl-card` element of `key` shows `face`; returns how many had to change. */
int DrawCards(ui::Element* root, const std::string& key, const DownloadRings::CardState& face) {
  ui::ElementList cards;
  root->QuerySelectorAll(cards, "[dl-card=\"" + key + "\"]");
  int changed = 0;
  for (ui::Element* card : cards) {
    const std::string message_id = card->GetAttribute<ui::String>("dl-msg", "");
    const bool in_disc = card->GetAttribute<ui::String>("dl-disc", "0") == "1";
    const std::string rml = DownloadStateInnerRml(message_id, face.state, key, face.percent, in_disc);
    std::string now;
    card->GetInnerRML(now);
    if (now != rml) {
      card->SetInnerRML(rml);
      ++changed;
    }
  }
  return changed;
}

/** The key of the card of `message_id`, "" when the chat shows none. */
std::string CardKeyOf(ui::Element* root, const std::string& message_id) {
  if (UnquotableKey(message_id)) {
    return {};
  }
  ui::ElementList cards;
  root->QuerySelectorAll(cards, "[dl-msg=\"" + message_id + "\"]");
  return cards.empty() ? std::string() : std::string(cards.front()->GetAttribute<ui::String>("dl-card", ""));
}

} // namespace

int DownloadRings::ShowTapped(ui::Element* root, const std::string& message_id,
                              const std::function<std::optional<CardState>()>& state_of) {
  if (!root) {
    return 0;
  }
  const std::string key = CardKeyOf(root, message_id);
  if (UnquotableKey(key)) {
    return 0; // not in this chat's rows (not loaded): nothing to draw
  }
  const std::optional<CardState> face = state_of();
  if (!face || !ShownByANotReadyCard(face->state)) {
    return 0;
  }
  touched_cards_[key] = message_id;
  return DrawCards(root, key, *face);
}

bool DownloadRings::NoteTapped(const std::string& message_id) {
  const bool first = noted_.empty();
  if (std::find(noted_.begin(), noted_.end(), message_id) == noted_.end()) {
    noted_.push_back(message_id);
  }
  return first;
}

int DownloadRings::ShowNoted(ui::Element* root,
                             const std::function<std::optional<CardState>(const std::string&)>& state_of) {
  std::vector<std::string> noted;
  noted.swap(noted_);
  int changed = 0;
  for (const std::string& message_id : noted) {
    changed += ShowTapped(root, message_id, [&]() { return state_of(message_id); });
  }
  return changed;
}

void DownloadRings::RedrawCards(ui::Element* root,
                                const std::function<std::optional<CardState>(const std::string&)>& state_of) {
  std::map<std::string, std::string> cards;
  cards.swap(touched_cards_);
  for (const auto& [key, message_id] : cards) {
    if (const auto face = state_of(message_id); face && ShownByANotReadyCard(face->state) && !UnquotableKey(key)) {
      (void)DrawCards(root, key, *face);
    }
  }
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
  redraw_due_ = !touched_.empty() || !touched_cards_.empty();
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
