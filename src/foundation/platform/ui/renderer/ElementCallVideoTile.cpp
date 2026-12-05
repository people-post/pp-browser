#include "ElementCallVideoTile.h"

#include "CallVideoTileRenderer.h"

#include <ui/dom/ElementInstancer.h>
#include <ui/dom/Factory.h>

#include <cstdlib>

namespace pbr {

ElementCallVideoTile::ElementCallVideoTile(const ui::String& tag) : ui::Element(tag) {}

namespace {

CallVideoTileKind KindOf(const ui::Element& element, uint32_t& stream_id) {
  const ui::String tile = element.GetAttribute<ui::String>("tile", "remote");
  stream_id = 0;
  if (tile == "local") {
    return CallVideoTileKind::Local;
  }
  if (tile == "peer") {
    const ui::String stream_attr = element.GetAttribute<ui::String>("stream", "0");
    stream_id = static_cast<uint32_t>(std::strtoul(stream_attr.c_str(), nullptr, 10));
    return CallVideoTileKind::Peer;
  }
  return CallVideoTileKind::Remote;
}

} // namespace

void ElementCallVideoTile::OnRender() {
  uint32_t stream_id = 0;
  const CallVideoTileKind kind = KindOf(*this, stream_id);
  CallVideoTileRenderer::Instance().RenderTile(kind, this, stream_id,
                                               ParseCallVideoFit(GetAttribute<ui::String>("fit", "fit")));
}

bool ElementCallVideoTile::ShowsFill() {
  uint32_t stream_id = 0;
  const CallVideoTileKind kind = KindOf(*this, stream_id);
  return CallVideoTileRenderer::Instance().TileFills(kind, stream_id,
                                                     ParseCallVideoFit(GetAttribute<ui::String>("fit", "fit")),
                                                     GetBox().GetSize(ui::BoxArea::Border));
}

void RegisterCallVideoTileElement() {
  static ui::ElementInstancerGeneric<ElementCallVideoTile> instancer;
  ui::Factory::RegisterElementInstancer("call-video-tile", &instancer);
}

} // namespace pbr
