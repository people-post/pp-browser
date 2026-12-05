#pragma once

#include <ui/dom/Element.h>

namespace pbr {

/**
 * Shell call video tile — paints persistent GL textures from CallVideoTileRenderer
 * during Element::OnRender so stacking matches in-call chrome (V018 path B).
 *
 * RML: <call-video-tile tile="remote|local|peer" stream="123" fit="fit|fill|auto" ...> (fit: the whole frame,
 * letterboxed; fill: cover the tile, cropped; auto: decided from each frame's shape, CallVideoFitFills).
 */
class ElementCallVideoTile : public ui::Element {
public:
  UI_RTTI_DefineWithParent(ElementCallVideoTile, ui::Element)

      explicit ElementCallVideoTile(const ui::String& tag);

  /** The frame now covers this tile (cropped) rather than shows whole: what a toggle from "auto" turns away from. */
  bool ShowsFill();

protected:
  void OnRender() override;
};

/** Register the `call-video-tile` instancer (call after ui::Initialise). */
void RegisterCallVideoTileElement();

} // namespace pbr
