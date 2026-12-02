#include "gui/shell/CallStatusLine.h"

#include "foundation/i18n/LocalizationService.h"

namespace pbr {

std::string CallStatusLine(const CallStatusInputs& in) {
  if (in.ringing) {
    const char* key = in.ring_conflict ? "shell.statusbar.call_ring_busy"
                      : in.ring_group  ? "shell.statusbar.call_ring_group"
                      : in.ring_video  ? "shell.statusbar.call_ring_video"
                                       : "shell.statusbar.call_ring_voice";
    return Tr(key, {{"name", in.ring_name}});
  }
  if (in.in_call) {
    std::string line = Tr(in.call_video ? "shell.statusbar.call_active_video" : "shell.statusbar.call_active",
                          {{"name", in.call_name}});
    if (!in.call_elapsed.empty()) {
      line += " \xC2\xB7 " + in.call_elapsed;
    }
    return line;
  }
  return {};
}

} // namespace pbr
