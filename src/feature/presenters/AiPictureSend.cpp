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

} // namespace pbr
