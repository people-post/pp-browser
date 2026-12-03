#include "CallVideoTileRenderer.h"

#include <ui/render/GlBackend.h>
#include "foundation/platform/ui/RmlUi_Backend.h"
#include <ui/render/Renderer_GL3.h>

#if defined(UI_GL_ES3)
#if defined(__APPLE__) && TARGET_OS_IPHONE
#include <OpenGLES/ES3/gl.h>
#else
#include <GLES3/gl3.h>
#endif
#else
#include "Include_GL3.h"
#endif

#include <ui/dom/Element.h>
#include <ui/paint/Mesh.h>
#include <ui/paint/MeshUtilities.h>

namespace pbr {

CallVideoTileRenderer& CallVideoTileRenderer::Instance() {
  static CallVideoTileRenderer instance;
  return instance;
}

void CallVideoTileRenderer::SubmitRemoteFrame(Frame frame) {
  remote_.pending = std::move(frame);
}

void CallVideoTileRenderer::SubmitLocalFrame(Frame frame) {
  local_.pending = std::move(frame);
}

void CallVideoTileRenderer::SubmitPeerFrame(uint32_t stream_id, Frame frame) {
  if (stream_id == 0) {
    return;
  }
  peers_[stream_id].pending = std::move(frame);
}

void CallVideoTileRenderer::Clear() {
  ReleaseGpuResources();
  remote_.pending = {};
  local_.pending = {};
  peers_.clear();
}

void CallVideoTileRenderer::ReleaseTile(GpuTile& tile) {
  if (tile.gl_tex) {
    glDeleteTextures(1, &tile.gl_tex);
  }
  tile.gl_tex = 0;
  tile.tex_width = 0;
  tile.tex_height = 0;
  tile.uploaded_seq = 0;
  tile.pending = {};
}

void CallVideoTileRenderer::ClearRemote() {
  ReleaseTile(remote_);
}

void CallVideoTileRenderer::ClearPeer(uint32_t stream_id) {
  auto it = peers_.find(stream_id);
  if (it == peers_.end()) {
    return;
  }
  ReleaseTile(it->second);
  peers_.erase(it);
}

void CallVideoTileRenderer::RetainPeers(const std::vector<uint32_t>& keep) {
  std::unordered_map<uint32_t, char> want;
  want.reserve(keep.size());
  for (uint32_t id : keep) {
    want[id] = 1;
  }
  for (auto it = peers_.begin(); it != peers_.end();) {
    if (want.find(it->first) == want.end()) {
      ReleaseTile(it->second);
      it = peers_.erase(it);
    } else {
      ++it;
    }
  }
}

uint64_t CallVideoTileRenderer::HeldSeq(const CallVideoTileKind kind, const uint32_t stream_id) const {
  switch (kind) {
    case CallVideoTileKind::Remote:
      return remote_.pending.seq;
    case CallVideoTileKind::Local:
      return local_.pending.seq;
    case CallVideoTileKind::Peer: {
      auto it = peers_.find(stream_id);
      return it == peers_.end() ? 0 : it->second.pending.seq;
    }
  }
  return 0;
}

void CallVideoTileRenderer::ReleaseGpuResources() {
  ReleaseTile(remote_);
  ReleaseTile(local_);
  for (auto& [_, tile] : peers_) {
    ReleaseTile(tile);
  }
  peers_.clear();
}

void CallVideoTileRenderer::UploadIfNeeded(GpuTile& tile) {
  const Frame& frame = tile.pending;
  if (frame.seq == 0 || frame.width <= 0 || frame.height <= 0 ||
      frame.rgba.size() < static_cast<size_t>(frame.width) * static_cast<size_t>(frame.height) * 4) {
    return;
  }
  if (tile.uploaded_seq == frame.seq) {
    return;
  }

  if (tile.gl_tex == 0) {
    glGenTextures(1, &tile.gl_tex);
    glBindTexture(GL_TEXTURE_2D, tile.gl_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  } else {
    glBindTexture(GL_TEXTURE_2D, tile.gl_tex);
  }

  const int w = frame.width;
  const int h = frame.height;
  if (w != tile.tex_width || h != tile.tex_height) {
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, frame.rgba.data());
    tile.tex_width = w;
    tile.tex_height = h;
  } else {
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, frame.rgba.data());
  }
  glBindTexture(GL_TEXTURE_2D, 0);
  tile.uploaded_seq = frame.seq;
}

CallVideoFit ParseCallVideoFit(const ui::String& attribute) {
  if (attribute == "fill") {
    return CallVideoFit::Fill;
  }
  if (attribute == "auto") {
    return CallVideoFit::Auto;
  }
  return CallVideoFit::Fit;
}

bool CallVideoFitFills(const CallVideoFit fit, const int frame_w, const int frame_h, const float box_w,
                       const float box_h) {
  if (fit != CallVideoFit::Auto) {
    return fit == CallVideoFit::Fill;
  }
  // Auto: a portrait frame is always shown whole (an upright phone: covering a wide tile kept only the middle of the
  // face, 2026-12-02); otherwise it covers the tile when that crops little of it.
  if (frame_w <= 0 || frame_h <= 0 || box_w <= 0.f || box_h <= 0.f || frame_h > frame_w) {
    return false;
  }
  const float frame_aspect = static_cast<float>(frame_w) / static_cast<float>(frame_h);
  const float box_aspect = box_w / box_h;
  const float shown = frame_aspect > box_aspect ? box_aspect / frame_aspect : frame_aspect / box_aspect;
  return 1.f - shown <= kCallVideoAutoMaxCrop;
}

CallVideoTileQuad CallVideoTileQuadFor(const bool fill, const ui::Vector2f box_offset, const ui::Vector2f box_size,
                                       const int tex_w, const int tex_h) {
  CallVideoTileQuad quad;
  quad.offset = box_offset;
  quad.size = box_size;
  if (tex_w <= 0 || tex_h <= 0 || box_size.x <= 0.f || box_size.y <= 0.f) {
    return quad;
  }
  const float tex_aspect = static_cast<float>(tex_w) / static_cast<float>(tex_h);
  const float box_aspect = box_size.x / box_size.y;
  if (fill) {
    // Cover: the frame fills the tile, its overflow cropped evenly from both sides.
    if (tex_aspect > box_aspect) {
      const float shown = box_aspect / tex_aspect;
      quad.uv_top_left.x = (1.f - shown) * 0.5f;
      quad.uv_bottom_right.x = 1.f - quad.uv_top_left.x;
    } else if (tex_aspect < box_aspect) {
      const float shown = tex_aspect / box_aspect;
      quad.uv_top_left.y = (1.f - shown) * 0.5f;
      quad.uv_bottom_right.y = 1.f - quad.uv_top_left.y;
    }
    return quad;
  }
  // Letterbox / pillarbox into the tile so frames keep their native aspect ratio.
  if (tex_aspect > box_aspect) {
    quad.size.y = box_size.x / tex_aspect;
    quad.offset.y = box_offset.y + (box_size.y - quad.size.y) * 0.5f;
  } else if (tex_aspect < box_aspect) {
    quad.size.x = box_size.y * tex_aspect;
    quad.offset.x = box_offset.x + (box_size.x - quad.size.x) * 0.5f;
  }
  return quad;
}

void CallVideoTileRenderer::DrawTile(ui::Element* element, GpuTile& tile, const CallVideoFit fit) {
  if (!element || tile.gl_tex == 0 || tile.uploaded_seq == 0) {
    return;
  }

  ui::RenderInterface* render_interface = Backend::GetRenderInterface();
  auto* renderer = dynamic_cast<RenderInterface_GL3*>(render_interface);
  if (!renderer) {
    return;
  }

  const ui::Vector2f offset = element->GetAbsoluteOffset(ui::BoxArea::Border);
  const ui::Vector2f size = element->GetBox().GetSize(ui::BoxArea::Border);
  if (size.x <= 0.f || size.y <= 0.f) {
    return;
  }
  const bool fill = CallVideoFitFills(fit, tile.tex_width, tile.tex_height, size.x, size.y);
  const CallVideoTileQuad quad = CallVideoTileQuadFor(fill, offset, size, tile.tex_width, tile.tex_height);

  ui::Mesh mesh;
  ui::MeshUtilities::GenerateQuad(mesh, quad.offset, quad.size, ui::ColourbPremultiplied(255, 255, 255, 255),
                                  quad.uv_top_left, quad.uv_bottom_right);
  const ui::CompiledGeometryHandle handle = renderer->CompileGeometry(mesh.vertices, mesh.indices);
  renderer->RenderGeometry(handle, ui::Vector2f(0.f, 0.f),
                           static_cast<ui::TextureHandle>(static_cast<uintptr_t>(tile.gl_tex)));
  renderer->ReleaseGeometry(handle);
}

const CallVideoTileRenderer::GpuTile* CallVideoTileRenderer::Find(const CallVideoTileKind kind,
                                                                  const uint32_t stream_id) const {
  if (kind == CallVideoTileKind::Local) {
    return &local_;
  }
  if (kind == CallVideoTileKind::Peer) {
    const auto it = peers_.find(stream_id);
    return it == peers_.end() ? nullptr : &it->second;
  }
  return &remote_;
}

bool CallVideoTileRenderer::TileFills(const CallVideoTileKind kind, const uint32_t stream_id, const CallVideoFit fit,
                                      const ui::Vector2f box_size) const {
  const GpuTile* tile = Find(kind, stream_id);
  if (!tile) {
    return fit == CallVideoFit::Fill;
  }
  // The size of the frame drawn (or the one about to be uploaded, before the first draw).
  const int w = tile->tex_width > 0 ? tile->tex_width : tile->pending.width;
  const int h = tile->tex_height > 0 ? tile->tex_height : tile->pending.height;
  return CallVideoFitFills(fit, w, h, box_size.x, box_size.y);
}

void CallVideoTileRenderer::RenderTile(CallVideoTileKind kind, ui::Element* element, uint32_t stream_id,
                                       const CallVideoFit fit) {
  GpuTile* tile = nullptr;
  if (kind == CallVideoTileKind::Local) {
    tile = &local_;
  } else if (kind == CallVideoTileKind::Peer) {
    auto it = peers_.find(stream_id);
    if (it == peers_.end()) {
      return;
    }
    tile = &it->second;
  } else {
    tile = &remote_;
  }
  UploadIfNeeded(*tile);
  DrawTile(element, *tile, fit);
}

} // namespace pbr
