#include "gui/chat/AttachCardMenu.h"

#include "foundation/i18n/LocalizationService.h"

#include <utility>

namespace pbr {

ContextMenuAction ContactCardAttachAction(std::function<void()> run) {
  return {"chat_attach_contact_card", Tr("chat.attach.contact_card"), nullptr, std::move(run), "../icons/v2/user.svg"};
}

std::vector<ContextMenuAction> ComputerAttachActions(std::function<void()> file, std::function<void()> contact_card) {
  std::vector<ContextMenuAction> actions;
  actions.push_back({"attach_file", Tr("chat.attach.file"), nullptr, std::move(file), "../icons/v2/file.svg"});
  actions.push_back(ContactCardAttachAction(std::move(contact_card)));
  return actions;
}

} // namespace pbr
