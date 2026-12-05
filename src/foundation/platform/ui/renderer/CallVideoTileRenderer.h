#pragma once

#include <ui/base/Types.h>

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace ui {
class Element;
} // namespace ui

namespace pbr {

enum class CallVideoTileKind { Remote, Local, Peer };

/**
 * How a frame sits in its tile (`fit` on <call-video-tile>): Fit, the whole frame letterboxed; Fill, the tile covered and
 * the frame's overflow cropped; Auto, decided from the frame's own shape each time it is drawn (CallVideoFitFills), so a
 * phone turned mid-call switches with nothing rebuilt.
 */
enum class CallVideoFit { Fit, Fill, Auto };

/** "fill" / "auto" / anything else (as before: the whole frame). */
CallVideoFit ParseCallVideoFit(const ui::String& attribute);

/** Auto covers the tile only when that crops at most this share of the frame (and never a portrait frame). */
inline constexpr float kCallVideoAutoMaxCrop = 0.15f;

/** Whether a `frame_w` x `frame_h` frame covers a `box_w` x `box_h` tile (cropped) rather than shows whole. */
bool CallVideoFitFills(CallVideoFit fit, int frame_w, int frame_h, float box_w, float box_h);

/** Where a frame is drawn in its tile and which part of it: the quad and its texture coordinates. */
struct CallVideoTileQuad {
  ui::Vector2f offset;
  ui::Vector2f size;
  ui::Vector2f uv_top_left{0.f, 0.f};
  ui::Vector2f uv_bottom_right{1.f, 1.f};
};

/** `fill`: cover the box, the overflow cropped evenly; else the whole frame, centred, letterboxed / pillarboxed. */
CallVideoTileQuad CallVideoTileQuadFor(bool fill, ui::Vector2f box_offset, ui::Vector2f box_size, int tex_w, int tex_h);

/**
 * V018/V034: persistent GL textures for call tiles. Ownership stays here; paint happens
 * from ElementCallVideoTile::OnRender (in-document stacking, no post-Context blit).
 */
class CallVideoTileRenderer {
public:
  struct Frame {
    int width = 0;
    int height = 0;
    uint64_t seq = 0;
    /** Premultiplied RGBA8 (matches MediaEngine::VideoTileFrame). */
    std::vector<uint8_t> rgba;
  };

  static CallVideoTileRenderer& Instance();

  void SubmitRemoteFrame(Frame frame);
  void SubmitLocalFrame(Frame frame);
  void SubmitPeerFrame(uint32_t stream_id, Frame frame);
  void Clear();
  /** Drop remote tile pixels (peer leave / camera off / stall) without touching local PiP. */
  void ClearRemote();
  void ClearPeer(uint32_t stream_id);
  /** Drop peer GPU tiles whose stream_id is not in `keep`. */
  void RetainPeers(const std::vector<uint32_t>& keep);
  /**
   * The seq of the frame a tile holds (0: none — never submitted, or let go by a Clear*, RetainPeers or a GPU reset).
   * The UI copies a frame out of the engine only when it differs from this one.
   */
  uint64_t HeldSeq(CallVideoTileKind kind, uint32_t stream_id = 0) const;

  /** Upload if needed and letterbox-draw into `element`. UI thread, GL context current. */
  /**
   * fill: cover the tile, cropping the frame's overflow (the spotlight, V059); else fit the whole frame in,
   * letterboxed.
   */
  void RenderTile(CallVideoTileKind kind, ui::Element* element, uint32_t stream_id = 0,
                  CallVideoFit fit = CallVideoFit::Fit);
  /** Whether the tile's frame now covers a box of `box_size` (an Auto tile's current answer; false with no frame). */
  bool TileFills(CallVideoTileKind kind, uint32_t stream_id, CallVideoFit fit, ui::Vector2f box_size) const;

  void ReleaseGpuResources();

private:
  CallVideoTileRenderer() = default;

  struct GpuTile {
    Frame pending;
    uint64_t uploaded_seq = 0;
    unsigned gl_tex = 0;
    int tex_width = 0;
    int tex_height = 0;
  };

  void UploadIfNeeded(GpuTile& tile);
  void DrawTile(ui::Element* element, GpuTile& tile, CallVideoFit fit);
  const GpuTile* Find(CallVideoTileKind kind, uint32_t stream_id) const;
  void ReleaseTile(GpuTile& tile);

  GpuTile remote_;
  GpuTile local_;
  std::unordered_map<uint32_t, GpuTile> peers_;
};

} // namespace pbr
