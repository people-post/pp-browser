#include "gui/chat/OutgoingAttachmentPrep.h"

#include "foundation/i18n/LocalizationService.h"
#include "foundation/platform/AiImagePrep.h"
#include "foundation/platform/ImageThumbnail.h"
#include "foundation/platform/VideoPosterExtractor.h"
#include "core/base/ImageMetadata.h"
#include "core/base/PathUtf8.h"
#include "foundation/platform/NativeFileDialog.h"
#include "lib/messaging/AttachmentCache.h"

#include <atomic>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <utility>

namespace pbr {

namespace {

Error PrepError(const OutgoingAttachmentError kind, const std::string& detail, std::string user = {}) {
  Error err(static_cast<int32_t>(kind), detail);
  if (!user.empty()) {
    err.WithUser(user);
  }
  return err;
}

Error TooLarge(const uint64_t max_bytes) {
  return PrepError(OutgoingAttachmentError::TooLarge, "Attachment over the size limit",
                   Tr("chat.attachment.too_large", {{"limit", FormatAttachmentLimit(max_bytes)}}));
}

Error Unprocessable() {
  return PrepError(OutgoingAttachmentError::ImageUnprocessable, "Picture could not be read or cleaned",
                   Tr("chat.attachment.image_unprocessable"));
}

std::string StemOf(const std::string& filename) {
  return PathToUtf8(PathFromUtf8(filename).stem());
}

/** Read a whole file, refusing one over `max_bytes` before it is opened. */
Roe<std::vector<uint8_t>> ReadAll(const std::string& path, const uint64_t max_bytes) {
  std::error_code ec;
  const auto size = std::filesystem::file_size(PathFromUtf8(path), ec);
  if (!ec && size > max_bytes) {
    return TooLarge(max_bytes);
  }
  std::ifstream input(PathFromUtf8(path), std::ios::binary);
  if (!input) {
    return PrepError(OutgoingAttachmentError::Unreadable, "Could not read attachment file",
                     Tr("chat.attachment.read_failed"));
  }
  // One allocation of the file's size (an iterator copy doubles the vector while it grows).
  std::vector<uint8_t> bytes(ec ? 0 : static_cast<size_t>(size));
  if (!ec) {
    input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    bytes.resize(static_cast<size_t>(input.gcount()));
  } else {
    bytes.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
  }
  if (bytes.empty()) {
    return PrepError(OutgoingAttachmentError::Empty, "Attachment file is empty", Tr("chat.attachment.read_failed"));
  }
  if (bytes.size() > max_bytes) {
    return TooLarge(max_bytes);
  }
  return bytes;
}

} // namespace

namespace {

/** The name to send under: the pick's own, else "attachment" with the extension its first bytes imply. */
std::string NameForPick(const std::string& path, const std::string& picked_name) {
  std::string name = picked_name.empty() ? PathToUtf8(PathFromUtf8(path).filename()) : picked_name;
  if (name.empty()) {
    name = "attachment";
  }
  if (PathFromUtf8(name).extension().empty()) {
    std::ifstream in(PathFromUtf8(path), std::ios::binary);
    std::vector<uint8_t> head(32);
    in.read(reinterpret_cast<char*>(head.data()), static_cast<std::streamsize>(head.size()));
    head.resize(static_cast<size_t>(in.gcount()));
    if (const std::string ext = AttachmentExtensionFromContent(head); !ext.empty()) {
      name += "." + ext;
    }
  }
  return name;
}

Roe<OutgoingAttachment> PrepareFromLocalFile(const std::string& path, const std::string& picked_name,
                                             const AttachmentLimits& limits, const OutgoingPickSource source) {
  OutgoingAttachment out;
  out.filename = NameForPick(path, picked_name);
  out.mime = AttachmentMimeFromFilename(out.filename);

  // The content decides what it is; the name only says what the sender called it.
  const ImageKind kind = ImageKindOfFile(path);
  const bool shrinkable = kind == ImageKind::Jpeg || kind == ImageKind::Png || kind == ImageKind::Webp;
  const bool named_as_picture = out.mime == "image/png" || out.mime == "image/jpeg" || out.mime == "image/webp";

  if (shrinkable && source != OutgoingPickSource::Original) {
    ImagePrepOptions options;
    options.max_pixels = limits.max_image_pixels;
    options.apply_exif_orientation = true;
    auto shrunk =
        PrepareAiImageFromFile(path, static_cast<size_t>(limits.max_image_bytes), kShrunkImageLongEdge, options);
    if (shrunk) {
      out.filename = StemOf(out.filename) + (shrunk->mime == "image/png" ? ".png" : ".jpg");
      out.mime = shrunk->mime;
      out.bytes = std::move(shrunk->bytes);
      out.image_is_shrunk = true;
      return out;
    }
    const AiImagePrepError why = AiImagePrepErrorOf(shrunk.error());
    if (why == AiImagePrepError::TooLarge) {
      return PrepError(OutgoingAttachmentError::ImageFailed, shrunk.error().message, Tr("chat.image.too_large"));
    }
    if (source == OutgoingPickSource::Photo) {
      return Unprocessable(); // it would have gone out with its metadata: not as a picture
    }
    // "File": the person chose to send this file, so it goes as the file it is.
    out.mime = "application/octet-stream";
  } else if (shrinkable) {
    // "Original": the picture as it is.
    out.mime = kind == ImageKind::Jpeg ? "image/jpeg" : kind == ImageKind::Png ? "image/png" : "image/webp";
    auto bytes = ReadAll(path, MaxAttachmentSendBytes(limits, out.mime, /*image_is_shrunk=*/false));
    if (!bytes) {
      return bytes.error();
    }
    if (kind == ImageKind::Jpeg) {
      auto cleaned = StripJpegLocation(*bytes);
      if (!cleaned) {
        return Unprocessable();
      }
      out.bytes = std::move(*cleaned);
    } else {
      out.bytes = std::move(*bytes);
    }
    return out;
  } else if (kind == ImageKind::Gif) {
    out.mime = "image/gif";
  } else if (named_as_picture || out.mime == "image/gif") {
    // Named as a picture but not one by content: never claimed to be an image.
    if (source != OutgoingPickSource::File) {
      return Unprocessable();
    }
    out.mime = "application/octet-stream";
  }

  auto bytes = ReadAll(path, MaxAttachmentSendBytes(limits, out.mime, /*image_is_shrunk=*/false));
  if (!bytes) {
    return bytes.error();
  }
  out.bytes = std::move(*bytes);
  return out;
}

} // namespace

Roe<OutgoingAttachment> PrepareOutgoingAttachment(const std::string& path, const AttachmentLimits& limits,
                                                  const OutgoingPickSource source, const std::string& scratch_dir) {
  auto picked = ImportPickedFile(path, scratch_dir);
  if (!picked) {
    return PrepError(OutgoingAttachmentError::Unreadable, "Could not read the picked file",
                     Tr("chat.attachment.read_failed"));
  }
  auto result = PrepareFromLocalFile(picked->path, picked->name, limits, source);
  RemoveImportedPick(*picked); // the private copy of a content:// pick
  return result;
}

namespace {

/** Writes `jpeg` into `scratch_dir` under a fresh name; its size is read back from the JPEG's own head. */
UploadThumbnail WriteThumbnailFile(Roe<std::vector<uint8_t>> jpeg, const std::string& scratch_dir) {
  if (!jpeg || jpeg->empty() || scratch_dir.empty()) {
    return {};
  }
  std::error_code ec;
  std::filesystem::create_directories(PathFromUtf8(scratch_dir), ec);
  static std::atomic<uint64_t> serial{0};
  const auto path = PathFromUtf8(scratch_dir) / ("upload-thumb-" + std::to_string(++serial) + ".jpg");
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(reinterpret_cast<const char*>(jpeg->data()), static_cast<std::streamsize>(jpeg->size()));
  if (!out) {
    out.close();
    std::filesystem::remove(path, ec);
    return {};
  }
  UploadThumbnail thumb;
  thumb.path = PathToUtf8(path);
  if (const auto header = ReadImageHeaderBytes(*jpeg)) {
    thumb.width = header->width;
    thumb.height = header->height;
  }
  return thumb;
}

} // namespace

UploadThumbnail WriteUploadThumbnail(const std::string& picked_path, const OutgoingAttachment& prepared,
                                     const std::string& scratch_dir, const int long_edge_px) {
  Roe<std::vector<uint8_t>> jpeg = Error("No thumbnail for this kind of file");
  if (IsAttachmentImageMime(prepared.mime)) {
    jpeg = MakeImageThumbnailJpeg(prepared.bytes, long_edge_px);
  } else if (IsAttachmentVideoMime(prepared.mime)) {
    jpeg = ExtractVideoPosterJpeg(picked_path, long_edge_px);
  }
  return WriteThumbnailFile(std::move(jpeg), scratch_dir);
}

UploadThumbnail WriteVideoPosterThumbnail(const std::string& picked_path, const std::string& scratch_dir,
                                          const int long_edge_px) {
  Roe<std::vector<uint8_t>> jpeg = ExtractVideoPosterJpeg(picked_path, long_edge_px);
  if (!jpeg) {
    return {};
  }
  if (auto placeholder = SoftVideoPosterJpeg(long_edge_px); placeholder && *placeholder == *jpeg) {
    return {}; // no frame: the extractor's fallback, not this video
  }
  return WriteThumbnailFile(std::move(jpeg), scratch_dir);
}

UploadThumbnail WritePickedPictureThumbnail(const std::string& picked_path, const std::string& scratch_dir,
                                            const uint64_t max_bytes, const int long_edge_px) {
  const std::optional<std::string> bytes = ReadPickedFile(picked_path, static_cast<size_t>(max_bytes));
  if (!bytes || bytes->empty()) {
    return {};
  }
  return WriteThumbnailFile(MakeImageThumbnailJpeg(std::vector<uint8_t>(bytes->begin(), bytes->end()), long_edge_px),
                            scratch_dir);
}

} // namespace pbr
