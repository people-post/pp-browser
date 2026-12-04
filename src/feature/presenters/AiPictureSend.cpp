#include "feature/presenters/AiPictureSend.h"

#include <memory>
#include <utility>

namespace pbr {

void ApplyAiPictureSend(PictureSendPorts& ports, const std::string& thread_id, AiPictureSendDeps deps) {
  // Shared by the two ports: whether a turn started (the line went with it).
  auto started = std::make_shared<bool>(false);
  auto shared = std::make_shared<AiPictureSendDeps>(std::move(deps));
  ports.send_item = [thread_id, started, shared](const PictureSendItem& item,
                                                 bool /*original: the AI always shrinks*/) {
    const uint64_t id = item.id;
    const std::string path = item.path;
    const bool owned = item.owned;
    const std::string caption = shared->caption ? shared->caption() : std::string();
    shared->send(thread_id, item.path, caption, [started, shared, id, path, owned](const bool ok) {
      *started = ok;
      const auto settle = [shared, id, path, owned, ok]() {
        if (shared->queue_current && !shared->queue_current()) {
          if (shared->release_gone) {
            shared->release_gone(path, owned);
          }
          return;
        }
        if (shared->finished) {
          shared->finished(id, ok ? AttachmentSendOutcome::Sent : AttachmentSendOutcome::FailedNotStaged);
        }
      };
      if (shared->post_ui) {
        shared->post_ui(settle);
      } else {
        settle();
      }
    });
  };
  ports.send_text = [started](const std::string& /*thread_id*/, const std::string& text) {
    return text.empty() || *started;
  };
}

PictureRoute RoutePictureQueue(const std::string& thread_id, const std::string& home_key,
                               const std::optional<ThreadKind>& kind) {
  if (thread_id.empty()) {
    return PictureRoute::Refused;
  }
  if (thread_id == home_key) {
    return PictureRoute::Ai;
  }
  if (!kind) {
    return PictureRoute::Refused;
  }
  return *kind == ThreadKind::Ai ? PictureRoute::Ai : PictureRoute::Peer;
}

bool ApplyPictureRoute(PictureSendPorts& ports, const std::string& thread_id, const std::string& home_key,
                       const std::optional<ThreadKind>& kind, const std::function<AiPictureSendDeps()>& make_ai_deps) {
  switch (RoutePictureQueue(thread_id, home_key, kind)) {
    case PictureRoute::Ai:
      ApplyAiPictureSend(ports, thread_id, make_ai_deps());
      return true;
    case PictureRoute::Peer:
      return true;
    case PictureRoute::Refused:
      break;
  }
  return false;
}

} // namespace pbr
