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
    const std::string caption = shared->caption ? shared->caption() : std::string();
    shared->send(thread_id, item.path, caption, [started, shared, id](const bool ok) {
      *started = ok;
      if (shared->finished) {
        shared->finished(id, ok ? AttachmentSendOutcome::Sent : AttachmentSendOutcome::FailedNotStaged);
      }
    });
  };
  ports.send_text = [started](const std::string& /*thread_id*/, const std::string& text) {
    return text.empty() || *started;
  };
}

} // namespace pbr
