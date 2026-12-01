#include "lib/messaging/AttachmentCache.h"
#include "common/AtomicFileWrite.h"
#include "common/ImageMetadata.h"
#include "common/PlatformLimits.h"
#include "common/BoundedRead.h"
#include "common/PathUtf8.h"

#include "lib/messaging/AttachmentPlaintextMemoryCache.h"

#include "foundation/crypto/CryptoConstants.h"

#include "foundation/crypto/AttachmentContentHash.h"
#include "lib/messaging/AttachmentPlatform.h"
#include "common/Logger.h"
#include "foundation/crypto/CryptoUtil.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <unordered_map>
#include <unordered_set>
#include <fstream>
#include "common/PbrCompat.h"

namespace pbr {

namespace {

/** The poster's size bound (the extractor's default before the hook). */
constexpr int kVideoPosterMaxDimension = 480;
/** A picture's preview (chat bubble, storage grid cell). */
constexpr int kImageThumbnailMaxDimension = kImagePreviewMaxSide;
/** A sound file's cover: shown 48dp square on its card (three times that for a dense screen). */
constexpr int kAudioCoverMaxDimension = 144;

Roe<void> MarkDownloaded(const std::string& path) {
  const AttachmentPlatform platform = CurrentAttachmentPlatform();
  return platform.mark_downloaded ? platform.mark_downloaded(path) : Roe<void>{};
}

Roe<std::vector<uint8_t>> VideoPoster(const std::string& video_path) {
  const AttachmentPlatform platform = CurrentAttachmentPlatform();
  if (!platform.video_poster_jpeg) {
    return Error("No video poster on this platform");
  }
  return platform.video_poster_jpeg(video_path, kVideoPosterMaxDimension);
}

Roe<std::vector<uint8_t>> ImageThumbnail(const ByteVector& image_bytes,
                                         const int max_dimension = kImageThumbnailMaxDimension) {
  const AttachmentPlatform platform = CurrentAttachmentPlatform();
  if (!platform.image_thumbnail_jpeg) {
    return Error("No image thumbnail on this platform");
  }
  return platform.image_thumbnail_jpeg(image_bytes, max_dimension);
}

Roe<std::vector<uint8_t>> SoftPoster() {
  const AttachmentPlatform platform = CurrentAttachmentPlatform();
  if (!platform.soft_poster_jpeg) {
    return Error("No video poster on this platform");
  }
  return platform.soft_poster_jpeg(kVideoPosterMaxDimension);
}

std::string ThreadsRoot(const std::string& profile_dir) {
  return (std::filesystem::path(profile_dir) / "threads").string();
}

std::string AttachmentFilename(const std::vector<uint8_t>& content_hash, const std::string& mime,
                               const std::string& filename) {
  const std::string ext = AttachmentExtensionFromMime(mime, filename);
  if (ext.empty()) {
    return AttachmentHashHex(content_hash);
  }
  return AttachmentHashHex(content_hash) + "." + ext;
}

std::atomic<uint64_t> g_file_lookups{0};

std::filesystem::path FindBlobFile(const std::filesystem::path& root, const std::vector<uint8_t>& content_hash,
                                   const std::string& mime, const std::string& filename) {
  g_file_lookups.fetch_add(1, std::memory_order_relaxed);
  if (!std::filesystem::exists(root)) {
    return {};
  }
  const std::string hash_name = AttachmentHashHex(content_hash);
  const std::string ext = AttachmentExtensionFromMime(mime, filename);

  const auto with_ext = root / AttachmentFilename(content_hash, mime, filename);
  if (std::filesystem::exists(with_ext) && std::filesystem::is_regular_file(with_ext)) {
    return with_ext;
  }
  const auto bare = root / hash_name;
  if (std::filesystem::exists(bare) && std::filesystem::is_regular_file(bare)) {
    return bare;
  }
  if (!ext.empty()) {
    const auto alt = root / (hash_name + "." + ext);
    if (std::filesystem::exists(alt) && std::filesystem::is_regular_file(alt)) {
      return alt;
    }
  }

  // Any file whose stem starts with hash (extension may differ from mime).
  std::error_code ec;
  for (const auto& entry : std::filesystem::directory_iterator(root, ec)) {
    if (ec || !entry.is_regular_file(ec)) {
      ec.clear();
      continue;
    }
    const std::string name = entry.path().filename().string();
    // Skip session poster sidecars (`{hash}.poster.jpg`) — not attachment payloads.
    if (name.size() > 11 && name.compare(name.size() - 11, 11, ".poster.jpg") == 0) {
      continue;
    }
    if (name == hash_name || name.rfind(hash_name + ".", 0) == 0) {
      return entry.path();
    }
  }
  return {};
}

Roe<void> WriteBytesAtomic(const std::filesystem::path& path, const ByteVector& bytes) {
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  if (ec) {
    return Error("Failed to create attachment cache directory");
  }
  // A view is made again from the attachment's block: replaced whole, not synced. Two makers of one view at once
  // (a preview and a thumbnail) each have a temp file of their own (AtomicFileWrite).
  const std::string_view data(reinterpret_cast<const char*>(bytes.data()), bytes.size());
  if (auto written = AtomicFileWrite::Write(path.string(), data, AtomicFileWrite::Sync::None); !written) {
    return Error("Failed to write attachment cache file: " + written.error().message);
  }
  return {};
}

} // namespace

std::string AttachmentBlobRoot(const std::string& profile_dir, const std::string& thread_id) {
  return (std::filesystem::path(ThreadsRoot(profile_dir)) / thread_id / "blobs").string();
}

std::string AttachmentViewRoot(const std::string& profile_dir, const std::string& thread_id) {
  return (std::filesystem::path(ThreadsRoot(profile_dir)) / thread_id / "blobs_view").string();
}

std::string AttachmentHashHex(const std::vector<uint8_t>& content_hash) {
  return BytesToHex(ByteVector(content_hash.begin(), content_hash.end()));
}

namespace {

/**
 * Filename extensions a non-image/video attachment may keep on disk. These open only after the
 * confirm dialog; the OS still dispatches on the extension, so only inert document / archive /
 * audio types are accepted — never an executable or script (exe, bat, cmd, com, scr, msi, ps1,
 * vbs, js, jar, app, sh, desktop, lnk, html, svg …), which would run or render active content.
 */
bool IsInertAttachmentExtension(const std::string& ext) {
  static const std::unordered_set<std::string> kInert = {
      "pdf", "txt",  "md",   "csv",  "rtf", "doc",  "docx", "xls",  "xlsx", "ppt", "pptx", "odt", "ods",
      "odp", "epub", "zip",  "7z",   "tar", "gz",   "tgz",  "bz2",  "xz",   "rar", "mp3",  "m4a", "wav",
      "ogg", "oga",  "opus", "flac", "aac", "heic", "heif", "avif", "bmp",  "tif", "tiff", "mov", "mkv",
  };
  return kInert.count(ext) != 0;
}

std::string LowerFilenameExtension(const std::string& filename) {
  // By hand, not std::filesystem::path: on Windows a narrow UTF-8 name is read as the ANSI code page and a CJK name throws.
  const size_t slash = filename.find_last_of("/\\");
  const size_t base = slash == std::string::npos ? 0 : slash + 1;
  const size_t dot = filename.rfind('.');
  std::string ext = dot == std::string::npos || dot <= base ? std::string() : filename.substr(dot);
  if (ext.size() < 2 || ext.size() > 8 || ext[0] != '.') {
    return {};
  }
  ext.erase(0, 1);
  std::transform(ext.begin(), ext.end(), ext.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return ext;
}

} // namespace

std::string AttachmentMimeFromFilename(const std::string& filename) {
  static const std::unordered_map<std::string, std::string> kMimeByExtension = {
      {"png", "image/png"},   {"jpg", "image/jpeg"},      {"jpeg", "image/jpeg"}, {"webp", "image/webp"},
      {"gif", "image/gif"},   {"pdf", "application/pdf"}, {"txt", "text/plain"},  {"mp4", "video/mp4"},
      {"webm", "video/webm"}, {"mov", "video/quicktime"}, {"mp3", "audio/mpeg"},  {"m4a", "audio/mp4"},
      {"wav", "audio/wav"},   {"ogg", "audio/ogg"},
  };
  const auto found = kMimeByExtension.find(LowerFilenameExtension(filename));
  return found == kMimeByExtension.end() ? std::string("application/octet-stream") : found->second;
}

std::string AttachmentExtensionFromContent(const std::vector<uint8_t>& head) {
  const auto starts = [&](const size_t at, const char* text) {
    const size_t n = std::strlen(text);
    return head.size() >= at + n && std::memcmp(head.data() + at, text, n) == 0;
  };
  if (head.size() >= 3 && head[0] == 0xFF && head[1] == 0xD8 && head[2] == 0xFF) {
    return "jpg";
  }
  if (starts(0, "\x89PNG\r\n\x1a\n")) {
    return "png";
  }
  if (starts(0, "GIF87a") || starts(0, "GIF89a")) {
    return "gif";
  }
  if (starts(0, "RIFF") && starts(8, "WEBP")) {
    return "webp";
  }
  if (starts(0, "RIFF") && starts(8, "WAVE")) {
    return "wav";
  }
  if (starts(4, "ftyp")) {
    if (starts(8, "qt  ")) {
      return "mov";
    }
    if (starts(8, "M4A ")) {
      return "m4a";
    }
    return "mp4";
  }
  if (starts(0, "\x1a\x45\xdf\xa3")) {
    return "webm";
  }
  if (starts(0, "OggS")) {
    return "ogg";
  }
  if (starts(0, "ID3") || (head.size() >= 2 && head[0] == 0xFF && (head[1] & 0xE0) == 0xE0)) {
    return "mp3";
  }
  if (starts(0, "%PDF-")) {
    return "pdf";
  }
  return {};
}

std::string AttachmentExtensionFromMime(const std::string& mime, const std::string& filename) {
  // Known mimes map to a fixed extension. Beyond them the peer-supplied filename is trusted only
  // for mimes that open after a confirm (AttachmentOpenNeedsConfirm) and only for an inert
  // extension: an attacker could otherwise pair an auto-opened mime (image / video) or any mime
  // with an executable extension and have it run on open (extension-based handler dispatch).
  if (mime == "image/png") {
    return "png";
  }
  if (mime == "image/jpeg" || mime == "image/jpg") {
    return "jpg";
  }
  if (mime == "image/webp") {
    return "webp";
  }
  if (mime == "image/gif") {
    return "gif";
  }
  if (mime == "video/mp4") {
    return "mp4";
  }
  if (mime == "video/webm") {
    return "webm";
  }
  if (mime == "video/quicktime") {
    return "mov";
  }
  if (mime == "application/pdf") {
    return "pdf";
  }
  if (mime == "text/plain") {
    return "txt";
  }
  // Sound: the system viewer types it by the extension (iOS QuickLook shows no player without one).
  if (mime == "audio/mpeg") {
    return "mp3";
  }
  if (mime == "audio/mp4") {
    return "m4a";
  }
  if (mime == "audio/wav") {
    return "wav";
  }
  if (AttachmentOpenNeedsConfirm(mime)) {
    const std::string ext = LowerFilenameExtension(filename);
    if (IsInertAttachmentExtension(ext)) {
      return ext;
    }
  }
  return {};
}

namespace {

std::string TopLevelType(const std::string& mime) {
  return mime.substr(0, mime.find('/'));
}

} // namespace

bool AttachmentExtensionMatchesType(const std::string& own, const std::string& ext, const std::string& mime) {
  if (own.empty()) {
    return false;
  }
  if (own == ext) {
    return true;
  }
  // Other spellings of the same format.
  static const std::unordered_map<std::string, std::string> kAlias = {
      {"jpeg", "jpg"}, {"jpe", "jpg"}, {"mpga", "mp3"}, {"text", "txt"}, {"qt", "mov"},
  };
  if (const auto alias = kAlias.find(own); alias != kAlias.end() && alias->second == ext) {
    return true;
  }
  if (own == "mp4" && ext == "m4a") {
    return true; // an MPEG-4 sound file
  }
  // A sound, picture or video named for another format of the same kind (song.mp3 sent as audio/mp4): the viewer
  // reads its content; only types the table knows count (never an unknown or active extension).
  const std::string top = TopLevelType(mime);
  return (top == "audio" || top == "image" || top == "video") &&
         TopLevelType(AttachmentMimeFromFilename("x." + own)) == top;
}

namespace {

// The name's own extension already names the sniffed container (m4a / mp4 / m4b are one container, as are ogg / oga /
// opus and aif / aiff).
bool ExtensionNamesContainer(const std::string& own, const std::string& content_ext) {
  if (own == content_ext) {
    return true;
  }
  const auto in = [&](std::initializer_list<const char*> group) {
    bool has_own = false;
    bool has_content = false;
    for (const char* g : group) {
      has_own = has_own || own == g;
      has_content = has_content || content_ext == g;
    }
    return has_own && has_content;
  };
  return in({"m4a", "mp4", "m4b"}) || in({"ogg", "oga", "opus"}) || in({"aif", "aiff", "aifc"}) ||
         in({"mp3", "mpga"}) || in({"wav", "wave"});
}

} // namespace

std::string AttachmentOpenFilename(const std::string& filename, const std::string& mime,
                                   const std::string& fallback_stem, const std::string& content_ext) {
  const std::string ext = AttachmentExtensionFromMime(mime, filename);
  if (ext.empty()) {
    return {};
  }
  constexpr size_t kMaxNameBytes = 100;
  const size_t slash = filename.find_last_of("/\\");
  std::string name;
  for (const char ch : filename.substr(slash == std::string::npos ? 0 : slash + 1)) {
    const auto c = static_cast<unsigned char>(ch);
    if (c >= 0x20 && c != 0x7F && std::strchr("<>:\"|?*", ch) == nullptr) {
      name.push_back(ch);
    }
  }
  const auto trim = [&name]() {
    const size_t first = name.find_first_not_of(". ");
    name = first == std::string::npos ? std::string() : name.substr(first, name.find_last_not_of(". ") - first + 1);
  };
  trim();
  if (name.size() > kMaxNameBytes) {
    size_t cut = kMaxNameBytes;
    while (cut > 0 && (static_cast<unsigned char>(name[cut]) & 0xC0) == 0x80) {
      --cut; // not inside a UTF-8 character
    }
    name.resize(cut);
    trim();
  }
  if (name.empty()) {
    name = fallback_stem;
  }
  if (!AttachmentExtensionMatchesType(LowerFilenameExtension(name), ext, mime)) {
    name += "." + ext;
  }
  if (!content_ext.empty() && TopLevelType(mime) == "audio" &&
      !ExtensionNamesContainer(LowerFilenameExtension(name), content_ext)) {
    name += "." + content_ext; // the content is another container than the name says
  }
  return name;
}

std::string AttachmentOpenLinkDir(const std::string& profile_dir, const std::string& thread_id,
                                  const std::vector<uint8_t>& content_hash) {
  return (std::filesystem::path(AttachmentViewRoot(profile_dir, thread_id)) /
          (AttachmentHashHex(content_hash) + ".open"))
      .string();
}

std::string AttachmentNamedOpenPath(const std::string& profile_dir, const std::string& thread_id,
                                    const std::vector<uint8_t>& content_hash, const std::string& mime,
                                    const std::string& filename, const std::string& view_path,
                                    const std::string& content_ext) {
  const std::string name = AttachmentOpenFilename(filename, mime, AttachmentHashHex(content_hash), content_ext);
  if (name.empty() || profile_dir.empty() || thread_id.empty() || content_hash.size() != kAttachmentContentHashSize) {
    return view_path;
  }
  const std::filesystem::path dir = PathFromUtf8(AttachmentOpenLinkDir(profile_dir, thread_id, content_hash));
  const std::filesystem::path link = dir / PathFromUtf8(name); // the sender's name may be CJK
  std::error_code ec;
  if (std::filesystem::is_regular_file(link, ec) && std::filesystem::equivalent(link, PathFromUtf8(view_path), ec)) {
    return PathToUtf8(link); // made by an earlier open of the same view
  }
  // Only this name is replaced: a viewer may still be reading another link here. The folder goes with the view
  // cache (each start, a lock) and with the attachment's local delete.
  std::filesystem::remove(link, ec);
  ec.clear();
  std::filesystem::create_directories(dir, ec);
  if (!ec) {
    std::filesystem::create_hard_link(PathFromUtf8(view_path), link, ec);
    if (ec) {
      ec.clear();
      std::filesystem::copy_file(PathFromUtf8(view_path), link, ec); // a file system without hard links
    }
  }
  if (ec) {
    std::filesystem::remove(link, ec);
    return view_path;
  }
  return PathToUtf8(link);
}

bool IsAttachmentImageMime(const std::string& mime) {
  return mime.rfind("image/", 0) == 0;
}

bool IsAttachmentVideoMime(const std::string& mime) {
  return mime.rfind("video/", 0) == 0;
}

bool AttachmentOpenNeedsConfirm(const std::string& mime) {
  return !IsAttachmentImageMime(mime) && !IsAttachmentVideoMime(mime);
}

bool AttachmentContentMatchesMime(const std::string& path, const std::string& mime) {
  static constexpr size_t kSniffLen = 16;
  std::ifstream in(PathFromUtf8(path), std::ios::binary);
  if (!in) {
    return true; // Can't read it; nothing to flag here (open will fail on its own).
  }
  unsigned char buf[kSniffLen] = {};
  in.read(reinterpret_cast<char*>(buf), static_cast<std::streamsize>(kSniffLen));
  const auto got = static_cast<size_t>(in.gcount());

  const auto has_prefix = [&](std::initializer_list<unsigned char> bytes) {
    if (got < bytes.size()) {
      return false;
    }
    return std::equal(bytes.begin(), bytes.end(), buf);
  };

  // A Windows/DOS executable (MZ) or bare PE header never matches any attachment mime this
  // function knows about, including one crafted to also satisfy a later signature check at a
  // different offset (e.g. "MZ??ftyp..." would otherwise pass the video/mp4 check below).
  if (got >= 2 && buf[0] == 'M' && buf[1] == 'Z') {
    return false;
  }
  if (has_prefix({'P', 'E', 0x00, 0x00})) {
    return false;
  }

  if (mime == "image/png") {
    return has_prefix({0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A});
  }
  if (mime == "image/jpeg" || mime == "image/jpg") {
    return has_prefix({0xFF, 0xD8, 0xFF});
  }
  if (mime == "image/gif") {
    return has_prefix({'G', 'I', 'F', '8', '7', 'a'}) || has_prefix({'G', 'I', 'F', '8', '9', 'a'});
  }
  if (mime == "image/webp") {
    return got >= 12 && std::memcmp(buf, "RIFF", 4) == 0 && std::memcmp(buf + 8, "WEBP", 4) == 0;
  }
  if (mime == "video/mp4") {
    if (got < 8 || std::memcmp(buf + 4, "ftyp", 4) != 0) {
      return false;
    }
    // Box size sanity: big-endian u32 at offset 0. 1 means "read the 64-bit size that follows"
    // (legitimate for a huge mp4); otherwise it must be at least the 8-byte box header itself
    // and not implausibly large for what is nominally the first box of the file.
    const uint32_t box_size = (static_cast<uint32_t>(buf[0]) << 24) | (static_cast<uint32_t>(buf[1]) << 16) |
                              (static_cast<uint32_t>(buf[2]) << 8) | static_cast<uint32_t>(buf[3]);
    return box_size == 1 || (box_size >= 8 && box_size <= 0x10000000u);
  }
  if (mime == "video/webm") {
    return has_prefix({0x1A, 0x45, 0xDF, 0xA3});
  }
  if (mime == "video/quicktime") {
    // A QuickTime file starts with a box: ftyp (newer files) or one of the classic atoms.
    if (got < 8) {
      return false;
    }
    return std::memcmp(buf + 4, "ftyp", 4) == 0 || std::memcmp(buf + 4, "moov", 4) == 0 ||
           std::memcmp(buf + 4, "mdat", 4) == 0 || std::memcmp(buf + 4, "wide", 4) == 0 ||
           std::memcmp(buf + 4, "free", 4) == 0 || std::memcmp(buf + 4, "skip", 4) == 0;
  }
  if (mime == "application/pdf") {
    return has_prefix({'%', 'P', 'D', 'F', '-'});
  }
  return true; // No known signature for this mime (e.g. text/plain); nothing to check.
}

bool AttachmentSafeToAutoOpen(const std::string& path, const std::string& mime) {
  if (path.empty() || (!IsAttachmentImageMime(mime) && !IsAttachmentVideoMime(mime))) {
    return false;
  }
  const std::string expected_ext = AttachmentExtensionFromMime(mime);
  if (expected_ext.empty()) {
    return false; // Not one of the whitelisted mimes (e.g. image/svg+xml, video/quicktime).
  }
  std::string actual_ext = PathToUtf8(PathFromUtf8(path).extension());
  if (!actual_ext.empty() && actual_ext[0] == '.') {
    actual_ext = actual_ext.substr(1);
  }
  if (actual_ext != expected_ext) {
    return false;
  }
  return AttachmentContentMatchesMime(path, mime);
}

bool AttachmentAllowsInlinePrivateView(const std::string& mime, const uint64_t byte_length,
                                       const uint64_t max_receive_bytes) {
  if (!IsAttachmentVideoMime(mime)) {
    return true;
  }
  if (byte_length == 0) {
    return true;
  }
  return byte_length <= max_receive_bytes;
}

std::string FormatAttachmentByteSize(const uint64_t byte_length) {
  if (byte_length < 1024) {
    return std::to_string(byte_length) + " B";
  }
  if (byte_length < 1024 * 1024) {
    return std::to_string(byte_length / 1024) + " KB";
  }
  if (byte_length < 1024ULL * 1024ULL * 1024ULL) {
    return std::to_string(byte_length / (1024 * 1024)) + " MB";
  }
  const uint64_t tenths = byte_length * 10 / (1024ULL * 1024ULL * 1024ULL);
  return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10) + " GB";
}

std::string AttachmentLocalPath(const std::string& profile_dir, const std::string& thread_id,
                                const std::vector<uint8_t>& content_hash, const std::string& mime,
                                const std::string& filename) {
  if (profile_dir.empty() || thread_id.empty() || content_hash.size() != kAttachmentContentHashSize) {
    return {};
  }
  const auto view_root = std::filesystem::path(AttachmentViewRoot(profile_dir, thread_id));
  if (const auto view = FindBlobFile(view_root, content_hash, mime, filename); !view.empty()) {
    return view.string();
  }
  return {};
}

Roe<std::string> StoreAttachmentViewBytes(const std::string& profile_dir, const std::string& thread_id,
                                          const std::vector<uint8_t>& content_hash, const std::string& mime,
                                          const std::string& filename, const ByteVector& plaintext) {
  if (profile_dir.empty() || thread_id.empty() || content_hash.size() != kAttachmentContentHashSize) {
    return Error("Invalid attachment view lookup");
  }
  const auto view_root = std::filesystem::path(AttachmentViewRoot(profile_dir, thread_id));
  if (const auto existing_view = FindBlobFile(view_root, content_hash, mime, filename); !existing_view.empty()) {
    return existing_view.string();
  }
  const auto view_path = view_root / AttachmentFilename(content_hash, mime, filename);
  if (auto written = WriteBytesAtomic(view_path, plaintext); !written) {
    return written.error();
  }
  if (auto marked = MarkDownloaded(view_path.string()); !marked) {
    logging::getLogger("AttachmentCache").warning << marked.error().message << ": " << view_path.filename().string();
  }
  return view_path.string();
}

Roe<std::string> EnsureAttachmentViewPath(const std::string& profile_dir, const std::string& thread_id,
                                          const std::vector<uint8_t>& content_hash, const std::string& mime,
                                          const std::string& filename,
                                          const std::function<Roe<ByteVector>()>& load_plaintext) {
  if (profile_dir.empty() || thread_id.empty() || content_hash.size() != kAttachmentContentHashSize) {
    return Error("Invalid attachment view lookup");
  }

  const auto view_root = std::filesystem::path(AttachmentViewRoot(profile_dir, thread_id));
  if (const auto existing_view = FindBlobFile(view_root, content_hash, mime, filename); !existing_view.empty()) {
    return existing_view.string();
  }

  if (!load_plaintext) {
    return Error("No source for the attachment's plaintext");
  }
  auto plain = load_plaintext();
  if (!plain) {
    return plain.error();
  }

  const auto view_path = view_root / AttachmentFilename(content_hash, mime, filename);
  if (auto written = WriteBytesAtomic(view_path, *plain); !written) {
    return written.error();
  }
  // Best effort: a failed mark must not lose the file the user is waiting for.
  if (auto marked = MarkDownloaded(view_path.string()); !marked) {
    logging::getLogger("AttachmentCache").warning << marked.error().message << ": " << view_path.filename().string();
  }
  return view_path.string();
}

std::string AttachmentPosterPath(const std::string& profile_dir, const std::string& thread_id,
                                 const std::vector<uint8_t>& content_hash) {
  if (profile_dir.empty() || thread_id.empty() || content_hash.size() != kAttachmentContentHashSize) {
    return {};
  }
  return (std::filesystem::path(AttachmentViewRoot(profile_dir, thread_id)) /
          (AttachmentHashHex(content_hash) + ".poster.jpg"))
      .string();
}

uint64_t AttachmentFileLookupCount() {
  return g_file_lookups.load(std::memory_order_relaxed);
}

bool AttachmentPosterExists(const std::string& profile_dir, const std::string& thread_id,
                            const std::vector<uint8_t>& content_hash) {
  g_file_lookups.fetch_add(1, std::memory_order_relaxed);
  const std::string path = AttachmentPosterPath(profile_dir, thread_id, content_hash);
  if (path.empty()) {
    return false;
  }
  std::error_code ec;
  return std::filesystem::is_regular_file(path, ec) && !ec;
}

Roe<std::string> EnsureAttachmentPoster(const std::string& profile_dir, const std::string& thread_id,
                                        const std::vector<uint8_t>& content_hash, const std::string& mime,
                                        const std::string& filename,
                                        const std::function<Roe<ByteVector>()>& load_plaintext,
                                        const uint64_t known_byte_length, const uint64_t max_receive_bytes) {
  if (profile_dir.empty() || thread_id.empty() || content_hash.size() != kAttachmentContentHashSize) {
    return Error("Invalid attachment poster lookup");
  }
  const std::string poster_path = AttachmentPosterPath(profile_dir, thread_id, content_hash);
  if (poster_path.empty()) {
    return Error("Invalid attachment poster path");
  }
  std::error_code ec;
  if (std::filesystem::is_regular_file(poster_path, ec) && !ec) {
    return poster_path;
  }
  if (!IsAttachmentVideoMime(mime)) {
    return Error("Attachment is not video; no poster");
  }

  Roe<std::vector<uint8_t>> jpeg = [&]() -> Roe<std::vector<uint8_t>> {
    if (!AttachmentAllowsInlinePrivateView(mime, known_byte_length, max_receive_bytes)) {
      return SoftPoster();
    }
    auto view = EnsureAttachmentViewPath(profile_dir, thread_id, content_hash, mime, filename, load_plaintext);
    if (!view) {
      return view.error();
    }
    return VideoPoster(*view);
  }();
  if (!jpeg) {
    return jpeg.error();
  }
  if (jpeg->empty()) {
    return Error("Video poster JPEG empty");
  }

  const auto view_root = std::filesystem::path(AttachmentViewRoot(profile_dir, thread_id));
  std::filesystem::create_directories(view_root, ec);
  if (ec) {
    return Error("Failed to create attachment view directory for poster");
  }

  const ByteVector bytes(jpeg->begin(), jpeg->end());
  if (auto written = WriteBytesAtomic(std::filesystem::path(poster_path), bytes); !written) {
    return written.error();
  }
  AttachmentPlaintextMemoryCache::Instance().Put(AttachmentHashHex(content_hash) + ".poster.jpg", bytes);
  return poster_path;
}

Roe<std::string> EnsureAttachmentImageThumbnail(const std::string& profile_dir, const std::string& thread_id,
                                                const std::vector<uint8_t>& content_hash, const std::string& mime,
                                                const ByteVector& image_bytes) {
  if (profile_dir.empty() || thread_id.empty() || content_hash.size() != kAttachmentContentHashSize) {
    return Error("Invalid attachment thumbnail lookup");
  }
  if (!IsAttachmentImageMime(mime)) {
    return Error("Attachment is not an image; no thumbnail");
  }
  const std::string thumb_path = AttachmentPosterPath(profile_dir, thread_id, content_hash);
  std::error_code ec;
  if (std::filesystem::is_regular_file(thumb_path, ec) && !ec) {
    return thumb_path;
  }
  // One line per picture made, to size the previews' cost: the source's bytes, the time, whether it worked.
  const auto started = std::chrono::steady_clock::now();
  const auto made = [&]() -> Roe<std::string> {
    auto jpeg = ImageThumbnail(image_bytes); // from memory: the plaintext is never written out for it
    if (!jpeg) {
      return jpeg.error();
    }
    if (jpeg->empty()) {
      return Error("Image thumbnail JPEG empty");
    }
    const ByteVector bytes(jpeg->begin(), jpeg->end());
    if (auto written = WriteBytesAtomic(std::filesystem::path(thumb_path), bytes); !written) {
      return written.error();
    }
    return thumb_path;
  }();
  const auto source = ReadImageHeaderBytes(image_bytes);
  logging::getLogger("AttachmentCache").info
      << "image thumbnail source_bytes=" << image_bytes.size()
      << " source_px=" << (source ? static_cast<int64_t>(source->width) * source->height : 0) << " ms="
      << std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count()
      << " ok=" << (made ? 1 : 0);
  return made;
}

Roe<std::string> EnsureAttachmentAudioCover(const std::string& profile_dir, const std::string& thread_id,
                                            const std::vector<uint8_t>& content_hash, const ByteVector& picture) {
  if (profile_dir.empty() || thread_id.empty() || content_hash.size() != kAttachmentContentHashSize) {
    return Error("Invalid attachment cover lookup");
  }
  const std::string cover_path = AttachmentPosterPath(profile_dir, thread_id, content_hash);
  std::error_code ec;
  if (std::filesystem::is_regular_file(cover_path, ec) && !ec) {
    return cover_path;
  }
  auto jpeg = ImageThumbnail(picture, kAudioCoverMaxDimension); // from memory: only the small JPEG is written
  if (!jpeg) {
    return jpeg.error();
  }
  if (jpeg->empty()) {
    return Error("Audio cover JPEG empty");
  }
  const ByteVector bytes(jpeg->begin(), jpeg->end());
  if (auto written = WriteBytesAtomic(std::filesystem::path(cover_path), bytes); !written) {
    return written.error();
  }
  return cover_path;
}

Roe<void> WipeThreadAttachmentBlobs(const std::string& profile_dir, const std::string& thread_id) {
  if (profile_dir.empty() || thread_id.empty()) {
    return Error("Attachment cache profile directory and thread_id are required");
  }
  if (const AttachmentPlatform platform = CurrentAttachmentPlatform(); platform.forget_opened_copies) {
    platform.forget_opened_copies(); // the handed-out copies are not kept per chat: all of them go
  }
  const auto root = std::filesystem::path(AttachmentBlobRoot(profile_dir, thread_id));
  std::error_code ec;
  if (std::filesystem::exists(root, ec)) {
    std::filesystem::remove_all(root, ec);
    if (ec) {
      return Error("Failed to wipe thread attachment blobs");
    }
  }
  const auto view = std::filesystem::path(AttachmentViewRoot(profile_dir, thread_id));
  if (std::filesystem::exists(view, ec)) {
    std::filesystem::remove_all(view, ec);
    if (ec) {
      return Error("Failed to wipe thread attachment view cache");
    }
  }
  const auto pending = std::filesystem::path(AttachmentPendingCiphertextRoot(profile_dir, thread_id));
  if (std::filesystem::exists(pending, ec)) {
    std::filesystem::remove_all(pending, ec);
    if (ec) {
      return Error("Failed to wipe pending attachment ciphertext");
    }
  }
  return Roe<void>{};
}

Roe<void> WipeAllAttachmentViewCaches(const std::string& profile_dir) {
  AttachmentPlaintextMemoryCache::Instance().Clear();
  if (const AttachmentPlatform platform = CurrentAttachmentPlatform(); platform.forget_opened_copies) {
    platform.forget_opened_copies(); // the copies handed to other apps go with the views they were made from
  }
  if (profile_dir.empty()) {
    return Error("Attachment cache profile directory is required");
  }
  const auto threads_root = std::filesystem::path(ThreadsRoot(profile_dir));
  std::error_code ec;
  if (!std::filesystem::exists(threads_root, ec)) {
    return Roe<void>{};
  }
  for (const auto& entry : std::filesystem::directory_iterator(threads_root, ec)) {
    if (ec) {
      return Error("Failed to enumerate thread attachment view caches");
    }
    if (!entry.is_directory(ec) || ec) {
      ec.clear();
      continue;
    }
    const auto view = entry.path() / "blobs_view";
    if (std::filesystem::exists(view, ec)) {
      std::filesystem::remove_all(view, ec);
      if (ec) {
        return Error("Failed to wipe attachment view cache");
      }
    }
  }
  return Roe<void>{};
}

std::string AttachmentPendingCiphertextRoot(const std::string& profile_dir, const std::string& thread_id) {
  return (std::filesystem::path(ThreadsRoot(profile_dir)) / thread_id / "blob_cipher").string();
}

uint64_t PendingAttachmentCiphertextBytes(const std::string& profile_dir) {
  uint64_t total = 0;
  std::error_code ec;
  for (std::filesystem::directory_iterator threads(ThreadsRoot(profile_dir), ec), end; !ec && threads != end;
       threads.increment(ec)) {
    const auto pending = threads->path() / "blob_cipher";
    std::error_code walk_ec;
    for (std::filesystem::directory_iterator it(pending, walk_ec), pend; !walk_ec && it != pend;
         it.increment(walk_ec)) {
      std::error_code size_ec;
      if (it->is_regular_file(size_ec) && !size_ec) {
        total += it->file_size(size_ec);
      }
    }
  }
  return total;
}

namespace {
/**
 * A peer can push before the matching message arrives, so orphan pushes are bounded instead:
 * they expire and a thread holds only so many. Blobs the thread's messages reference are exempt.
 */
constexpr size_t kMaxOrphanPendingBlobsPerThread = 64;
constexpr std::chrono::hours kOrphanPendingBlobTtl{24};

/** Drop expired orphan blobs; returns how many orphans remain. */
size_t PruneOrphanPendingCiphertext(const std::filesystem::path& root,
                                    const std::unordered_set<std::string>& referenced_hex) {
  std::error_code ec;
  size_t orphans = 0;
  if (!std::filesystem::exists(root, ec) || ec) {
    return orphans;
  }
  const auto now = std::filesystem::file_time_type::clock::now();
  for (const auto& entry : std::filesystem::directory_iterator(root, ec)) {
    if (ec) {
      break;
    }
    if (!entry.is_regular_file(ec) || ec) {
      ec.clear();
      continue;
    }
    if (referenced_hex.count(entry.path().filename().string()) != 0) {
      continue; // a real attachment, maybe left unopened: kept until it is opened
    }
    const auto mtime = entry.last_write_time(ec);
    if (ec) {
      ec.clear();
      ++orphans;
      continue;
    }
    if (now - mtime > kOrphanPendingBlobTtl) {
      std::filesystem::remove(entry.path(), ec);
      ec.clear();
      continue;
    }
    ++orphans;
  }
  return orphans;
}
} // namespace

Roe<void> SavePendingAttachmentCiphertext(const std::string& profile_dir, const std::string& thread_id,
                                          const std::vector<uint8_t>& content_hash,
                                          const std::vector<uint8_t>& ciphertext,
                                          const std::unordered_set<std::string>& referenced_hex) {
  if (profile_dir.empty() || thread_id.empty()) {
    return Error("Attachment cache profile directory and thread_id are required");
  }
  if (content_hash.size() != kAttachmentContentHashSize || ciphertext.empty()) {
    return Error("Invalid pending attachment ciphertext");
  }
  const auto root = std::filesystem::path(AttachmentPendingCiphertextRoot(profile_dir, thread_id));
  std::error_code ec;
  std::filesystem::create_directories(root, ec);
  if (ec) {
    return Error("Failed to create pending attachment directory");
  }
  const std::string hex = AttachmentHashHex(content_hash);
  const auto path = root / hex;
  const size_t orphans = PruneOrphanPendingCiphertext(root, referenced_hex);
  const bool referenced = referenced_hex.count(hex) != 0;
  if (!referenced && !std::filesystem::exists(path) && orphans >= kMaxOrphanPendingBlobsPerThread) {
    return Error("Too many pending attachment blobs for this thread");
  }
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) {
    return Error("Failed to write pending attachment ciphertext");
  }
  output.write(reinterpret_cast<const char*>(ciphertext.data()), static_cast<std::streamsize>(ciphertext.size()));
  if (!output) {
    return Error("Failed to write pending attachment ciphertext");
  }
  return Roe<void>{};
}

bool AttachmentPendingCiphertextExists(const std::string& profile_dir, const std::string& thread_id,
                                       const std::vector<uint8_t>& content_hash) {
  if (profile_dir.empty() || thread_id.empty() || content_hash.size() != kAttachmentContentHashSize) {
    return false;
  }
  const auto path =
      std::filesystem::path(AttachmentPendingCiphertextRoot(profile_dir, thread_id)) / AttachmentHashHex(content_hash);
  std::error_code ec;
  return std::filesystem::is_regular_file(path, ec) && !ec;
}

Roe<ByteVector> LoadPendingAttachmentCiphertext(const std::string& profile_dir, const std::string& thread_id,
                                                const std::vector<uint8_t>& content_hash) {
  if (profile_dir.empty() || thread_id.empty() || content_hash.size() != kAttachmentContentHashSize) {
    return Error("Invalid pending attachment lookup");
  }
  const auto path =
      std::filesystem::path(AttachmentPendingCiphertextRoot(profile_dir, thread_id)) / AttachmentHashHex(content_hash);
  if (!std::filesystem::exists(path)) {
    return Error("Pending attachment ciphertext not found");
  }
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    return Error("Failed to read pending attachment ciphertext");
  }
  return ReadBoundedBytes(input, kMaxCasBlockFileBytes);
}

void RemovePendingAttachmentCiphertext(const std::string& profile_dir, const std::string& thread_id,
                                       const std::vector<uint8_t>& content_hash) {
  if (profile_dir.empty() || thread_id.empty() || content_hash.size() != kAttachmentContentHashSize) {
    return;
  }
  const auto path =
      std::filesystem::path(AttachmentPendingCiphertextRoot(profile_dir, thread_id)) / AttachmentHashHex(content_hash);
  std::error_code ec;
  std::filesystem::remove(path, ec);
}

Roe<void> WipeAllAttachmentCaches(const std::string& profile_dir) {
  AttachmentPlaintextMemoryCache::Instance().Clear();
  if (profile_dir.empty()) {
    return Error("Attachment cache profile directory is required");
  }
  const auto threads_root = std::filesystem::path(ThreadsRoot(profile_dir));
  std::error_code ec;
  if (std::filesystem::exists(threads_root, ec)) {
    for (const auto& entry : std::filesystem::directory_iterator(threads_root, ec)) {
      if (ec) {
        return Error("Failed to enumerate thread attachment caches");
      }
      if (!entry.is_directory(ec) || ec) {
        ec.clear();
        continue;
      }
      if (auto wiped = WipeThreadAttachmentBlobs(profile_dir, entry.path().filename().string()); !wiped) {
        return wiped.error();
      }
    }
  }
  const auto private_cas = std::filesystem::path(profile_dir) / "cas" / "private";
  if (std::filesystem::exists(private_cas, ec)) {
    std::filesystem::remove_all(private_cas, ec);
    if (ec) {
      return Error("Failed to wipe private CAS blocks");
    }
  }
  // P2: only private CAS objects exist from attachments; drop the index file.
  for (const char* name : {"object_index.db", "object_index.db-wal", "object_index.db-shm"}) {
    std::filesystem::remove(std::filesystem::path(profile_dir) / name, ec);
  }
  return {};
}

} // namespace pbr
