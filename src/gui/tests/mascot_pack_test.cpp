// Downloaded looks for the mascot (docs/contracts/MASCOT_PACKS.md): a signed pack
// file, checked whole before anything in it is used; kept on disk; joined with the built-in looks; guarded against a
// pack that crashes. No test here reaches the network: fetches go to a fake port.
#include "gui/MascotPackController.h"
#include "gui/SettingsController.h"
#include "gui/shell/MascotFigure.h"
#include "gui/shell/MascotPack.h"
#include "gui/shell/MascotPackCache.h"
#include "gui/shell/MascotPackFile.h"
#include "gui/shell/MascotPackRules.h"
#include "gui/shell/ShellHomeMascot.h"
#include "gui/shell/ShellHost.h"

#include "common/runtime/AppRuntime.h"
#include "core/crypto/CryptoUtil.h"
#include "core/crypto/MlDsa.h"
#include "core/crypto/TypedBlob.h"
#include "foundation/data/ConfigJson.h"
#include "foundation/i18n/LocalizationService.h"

#include "common/ValueJson.h"

#include <ui/base/SystemInterface.h>
#include <ui/core/Core.h>
#include <ui/dom/Context.h>
#include <ui/dom/Element.h>
#include <ui/dom/ElementDocument.h>
#include <ui/paint/RenderInterface.h>
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <set>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace pbr {
namespace {

namespace fs = std::filesystem;

/** A key made for the tests (never the app's: those are not in this repository). */
struct TestKey {
  ByteVector secret;
  std::string public_b64;
};

TestKey MakeKey() {
  TestKey made;
  auto pair = MlDsa::GenerateKeyPair();
  EXPECT_TRUE(pair);
  made.secret = pair->secret_key;
  made.public_b64 = *WriteTypedBlobB64(pp::crypto::BlobKind::kSignaturePublicKey, pair->public_key);
  return made;
}

/** The two roots of the tests, a stranger (no root), and two signing keys. */
const TestKey& Root() {
  static const TestKey key = MakeKey();
  return key;
}
const TestKey& BackupRoot() {
  static const TestKey key = MakeKey();
  return key;
}
const TestKey& Stranger() {
  static const TestKey key = MakeKey();
  return key;
}
const TestKey& Signer() {
  static const TestKey key = MakeKey();
  return key;
}
const TestKey& OtherSigner() {
  static const TestKey key = MakeKey();
  return key;
}

std::vector<std::string> Roots() {
  return {Root().public_b64, BackupRoot().public_b64};
}

constexpr int64_t kNow = 1'800'000'000;
constexpr int64_t kForever = 4'000'000'000;

std::string Quote(const std::string& text) {
  return pp::common::DumpJson(pp::common::Value(text));
}

/** One key of a key list. */
struct ListedKey {
  std::string id = "sign-a";
  const TestKey* key = &Signer();
  int64_t not_before = 0;
  int64_t not_after = kForever;
};

/** A key list file of `version` naming `keys`, signed by `root`. */
std::string KeyListFile(const int64_t version, const std::vector<ListedKey>& keys = {{}},
                        const TestKey& root = Root()) {
  std::string payload = "{\"list_version\":" + std::to_string(version) + ",\"keys\":[";
  for (size_t i = 0; i < keys.size(); ++i) {
    payload += (i ? "," : "") + std::string("{\"key_id\":") + Quote(keys[i].id) +
               ",\"public_key_b64\":" + Quote(keys[i].key->public_b64) +
               ",\"not_before\":" + std::to_string(keys[i].not_before) +
               ",\"not_after\":" + std::to_string(keys[i].not_after) + "}";
  }
  payload += "]}";
  const ByteVector bytes(payload.begin(), payload.end());
  const auto signature = SignTyped(root.secret, MascotKeysSignedBytes(bytes));
  EXPECT_TRUE(signature);
  return "{\"format_version\":1,\"payload_b64\":" + Quote(Base64Encode(bytes)) +
         ",\"sig_b64\":" + Quote(Base64Encode(*signature)) + "}";
}

/** The key list the checks use by default: `sign-a` (Signer) valid always. */
MascotKeyList DefaultKeys() {
  const MascotKeyListRead read = ReadMascotKeyList(KeyListFile(1), Roots(), 0);
  EXPECT_TRUE(read.list) << read.detail;
  return read.list.value_or(MascotKeyList{});
}

/** The signed pack file for `payload` (its exact bytes), signed with `key` under `key_id`. */
std::string SignedFile(const std::string& payload, const TestKey& key = Signer(),
                       const std::string& key_id = "sign-a") {
  const ByteVector bytes(payload.begin(), payload.end());
  const auto signature = SignTyped(key.secret, MascotPackSignedBytes(key_id, bytes));
  EXPECT_TRUE(signature);
  return "{\"format_version\":1,\"key_id\":" + Quote(key_id) + ",\"payload_b64\":" + Quote(Base64Encode(bytes)) +
         ",\"sig_b64\":" + Quote(Base64Encode(*signature)) + "}";
}

const char* const kSvg =
    R"~(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64"><defs><linearGradient id="g">)~"
    R"~(<stop offset="0" stop-color="#fff"/></linearGradient></defs>)~"
    R"~(<circle cx="32" cy="32" r="20" fill="url(#g)"/><use href="#g"/></svg>)~";

/** One look of a payload. */
struct LookSpec {
  std::string id = "snow";
  std::string rcss;
  std::string svg = kSvg;
  std::string classes = "ai-dot-eyes-front ai-dot-open";
  std::string extra; ///< More JSON members (",\"act\":\"…\"").
  std::string idle = "[\"blink\",\"sway\",\"dance\"]";
  std::string names = "{\"en\":\"Snowy\",\"zh-Hans\":\"雪\"}";
};

std::string LookJson(const LookSpec& look) {
  return "{\"id\":" + Quote(look.id) + ",\"names\":" + look.names + ",\"layers\":[" +
         "{\"part\":0,\"classes\":\"\",\"svg\":" + Quote(look.svg) + "}," +
         "{\"part\":1,\"classes\":" + Quote(look.classes) + ",\"svg\":" + Quote(kSvg) +
         "}],\"rcss\":" + Quote(look.rcss) + ",\"motion\":{\"tempo\":\"calm\",\"idle\":" + look.idle + "}" +
         look.extra + "}";
}

std::string Payload(const int64_t version, const std::vector<LookSpec>& looks, const std::string& tables = {}) {
  std::string json = "{\"version\":" + std::to_string(version) + ",\"looks\":[";
  for (size_t i = 0; i < looks.size(); ++i) {
    json += (i ? "," : "") + LookJson(looks[i]);
  }
  return json + "]" + tables + "}";
}

MascotPackCheck CheckWith(const std::optional<MascotKeyList>& keys = DefaultKeys()) {
  MascotPackCheck check;
  check.keys = keys;
  check.now_unix = kNow;
  return check;
}

MascotPackRead Read(const std::string& payload, const MascotPackCheck& check = CheckWith()) {
  return ReadMascotPackFile(SignedFile(payload), check);
}

std::string ReadWhole(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

/** Makes the built-in looks the ones in use again when a test ends. */
struct ActivePackReset {
  ~ActivePackReset() { SetActiveMascotPack(nullptr); }
};

// --- The files and their signatures -------------------------------------------------------------------------------

TEST(MascotPackFileTest, TheSignedBytesAreFrozen) {
  // domain ‖ 0x00 ‖ format 1 ‖ LenUtf8(key id) ‖ LenBytes(payload) ‖ u64 0 (no extension entries): a change is a new
  // format.
  const std::string payload = "{}";
  const ByteVector bytes(payload.begin(), payload.end());
  EXPECT_EQ(BytesToHex(MascotPackSignedBytes("k", bytes)),
            "70702d62726f777365723a6d6173636f742d7061636b000100000000000000016b0000000000000002"
            "7b7d0000000000000000");
  EXPECT_EQ(BytesToHex(MascotKeysSignedBytes(bytes)),
            "70702d62726f777365723a6d6173636f742d6b657973000100000000000000027b7d0000000000000000");
}

TEST(MascotPackFileTest, AGoodPackIsReadWithItsLooksFilesAndTables) {
  const MascotPackRead read =
      Read(Payload(3,
                   {{.rcss = "/* bob */ .ai-dot--pack-snow .ai-dot-eyes-front { opacity: 0.5; }",
                     .extra = ",\"act\":\"xmas-sleigh\""}},
                   R"~(,"schedule":[{"look":"snow","from":"2026-12-27","to":"2026-12-31"}],"replace":{"c":"snow"})~"));
  ASSERT_TRUE(read.content) << read.detail;
  EXPECT_EQ(read.refusal, MascotPackRefusal::None);
  EXPECT_EQ(read.version, 3);
  const DownloadedMascotPack& pack = read.content->pack;
  ASSERT_EQ(pack.looks.size(), 1u);
  const MascotPackLook& look = pack.looks[0];
  EXPECT_EQ(look.id, "snow");
  EXPECT_EQ(look.classes, "ai-dot--pack ai-dot--pack-snow");
  EXPECT_EQ(look.names.at("zh-Hans"), "雪");
  ASSERT_EQ(look.layers.size(), 2u);
  EXPECT_EQ(look.layers[0].src, "0-0.svg") << "file names are the app's, never the pack's";
  EXPECT_EQ(look.layers[1].src, "0-1.svg");
  EXPECT_EQ(look.act, "xmas-sleigh");
  EXPECT_EQ(look.motion.tempo, AiDotTempo::Calm);
  EXPECT_EQ(look.motion.idle, (std::vector<AiDotIdle>{AiDotIdle::Blink, AiDotIdle::Sway})) << "unknown names left out";
  EXPECT_EQ(look.rcss.find("/*"), std::string::npos) << "the text kept (and injected) is the text checked";
  ASSERT_EQ(read.content->files.size(), 2u);
  EXPECT_EQ(read.content->files[0].first, "0-0.svg");
  ASSERT_EQ(pack.schedule.size(), 1u);
  EXPECT_EQ(pack.schedule[0].days.from.day, 27);
  EXPECT_EQ(pack.replace.at("c"), "snow");
}

TEST(MascotPackFileTest, ASignatureThatDoesNotVerifyRefusesTheWholeFile) {
  const std::string payload = Payload(3, {{}});
  // Signed by another key under the listed id.
  EXPECT_EQ(ReadMascotPackFile(SignedFile(payload, OtherSigner()), CheckWith()).refusal, MascotPackRefusal::Unsigned);
  // The payload changed after signing.
  std::string file = SignedFile(payload);
  const std::string tampered_payload = Payload(4, {{}});
  const auto at = file.find("\"payload_b64\":");
  const auto end = file.find("\",", at);
  file.replace(at, end - at + 1,
               "\"payload_b64\":" + Quote(Base64Encode(ByteVector(tampered_payload.begin(), tampered_payload.end()))));
  EXPECT_EQ(ReadMascotPackFile(file, CheckWith()).refusal, MascotPackRefusal::Unsigned);
  // The key id changed after signing (it is in the signed bytes).
  std::string renamed = SignedFile(payload);
  renamed.replace(renamed.find("\"sign-a\""), 8, "\"sign-b\"");
  MascotPackCheck both = CheckWith(ReadMascotKeyList(KeyListFile(1, {{}, {.id = "sign-b"}}), Roots(), 0).list);
  EXPECT_EQ(ReadMascotPackFile(renamed, both).refusal, MascotPackRefusal::Unsigned);
  // No signature at all, or not one; no key id.
  const ByteVector bytes(payload.begin(), payload.end());
  EXPECT_EQ(ReadMascotPackFile(
                "{\"format_version\":1,\"key_id\":\"sign-a\",\"payload_b64\":" + Quote(Base64Encode(bytes)) + "}",
                CheckWith())
                .refusal,
            MascotPackRefusal::Malformed);
  EXPECT_EQ(ReadMascotPackFile("{\"format_version\":1,\"key_id\":\"sign-a\",\"payload_b64\":" +
                                   Quote(Base64Encode(bytes)) + ",\"sig_b64\":\"AQID\"}",
                               CheckWith())
                .refusal,
            MascotPackRefusal::Unsigned);
  std::string no_id = SignedFile(payload);
  no_id.replace(no_id.find("\"key_id\":\"sign-a\","), 18, "");
  EXPECT_EQ(ReadMascotPackFile(no_id, CheckWith()).refusal, MascotPackRefusal::Malformed);
  // No verified key list (the build's roots are placeholders): nothing is ever taken.
  EXPECT_EQ(ReadMascotPackFile(SignedFile(payload), CheckWith(std::nullopt)).refusal, MascotPackRefusal::Unsigned);
  EXPECT_TRUE(MascotRootKeys().empty()) << "no real root in this build yet (MASCOT_PACKS.md § Open items)";
  // Another format.
  std::string format2 = SignedFile(payload);
  format2.replace(format2.find("\"format_version\":1"), 18, "\"format_version\":2");
  EXPECT_EQ(ReadMascotPackFile(format2, CheckWith()).refusal, MascotPackRefusal::Malformed);
  EXPECT_EQ(ReadMascotPackFile("not json", CheckWith()).refusal, MascotPackRefusal::Malformed);
}

TEST(MascotPackKeysTest, AKeyListSignedByEitherRootIsTakenAndByAnyOtherKeyIsNot) {
  const MascotKeyListRead primary = ReadMascotKeyList(KeyListFile(4), Roots(), 0);
  ASSERT_TRUE(primary.list) << primary.detail;
  EXPECT_EQ(primary.list->list_version, 4);
  ASSERT_EQ(primary.list->keys.size(), 1u);
  EXPECT_EQ(primary.list->keys[0].key_id, "sign-a");
  EXPECT_TRUE(ReadMascotKeyList(KeyListFile(4, {{}}, BackupRoot()), Roots(), 0).list) << "the backup root";
  EXPECT_EQ(ReadMascotKeyList(KeyListFile(4, {{}}, Stranger()), Roots(), 0).refusal, MascotPackRefusal::Unsigned);
  EXPECT_EQ(ReadMascotKeyList(KeyListFile(4, {{}}, Signer()), Roots(), 0).refusal, MascotPackRefusal::Unsigned)
      << "a signing key cannot sign a key list";
  EXPECT_EQ(ReadMascotKeyList(KeyListFile(4), {}, 0).refusal, MascotPackRefusal::Unsigned) << "no roots";
  // Its version only rises.
  EXPECT_EQ(ReadMascotKeyList(KeyListFile(3), Roots(), 4).refusal, MascotPackRefusal::Older);
  EXPECT_TRUE(ReadMascotKeyList(KeyListFile(4), Roots(), 4).list);
  EXPECT_EQ(ReadMascotKeyList(KeyListFile(kMascotPackMaxVersion + 1), Roots(), 0).refusal, MascotPackRefusal::Invalid);
  // Malformed keys.
  EXPECT_EQ(ReadMascotKeyList(KeyListFile(4, {{.id = "Bad Id"}}), Roots(), 0).refusal, MascotPackRefusal::Invalid);
  EXPECT_EQ(ReadMascotKeyList(KeyListFile(4, {{}, {}}), Roots(), 0).refusal, MascotPackRefusal::Invalid)
      << "one id twice";
  EXPECT_EQ(ReadMascotKeyList(KeyListFile(4, {{.not_before = 10, .not_after = 5}}), Roots(), 0).refusal,
            MascotPackRefusal::Invalid);
}

TEST(MascotPackKeysTest, APackNeedsItsKeyInTheListAndValidNow) {
  const std::string payload = Payload(3, {{}});
  // A key id the list does not name (unknown, or revoked: taken out of a newer list).
  EXPECT_EQ(ReadMascotPackFile(SignedFile(payload, OtherSigner(), "sign-b"), CheckWith()).refusal,
            MascotPackRefusal::Unsigned);
  const auto list_with = [](const ListedKey& key) { return ReadMascotKeyList(KeyListFile(2, {key}), Roots(), 0).list; };
  // Expired, or not valid yet.
  EXPECT_EQ(ReadMascotPackFile(SignedFile(payload), CheckWith(list_with({.not_after = kNow - 1}))).refusal,
            MascotPackRefusal::Unsigned);
  EXPECT_EQ(ReadMascotPackFile(SignedFile(payload), CheckWith(list_with({.not_before = kNow + 1}))).refusal,
            MascotPackRefusal::Unsigned);
  EXPECT_TRUE(
      ReadMascotPackFile(SignedFile(payload), CheckWith(list_with({.not_before = kNow, .not_after = kNow}))).content)
      << "both ends included";
  // A rotated signing key: the new one listed under its own id.
  EXPECT_TRUE(ReadMascotPackFile(SignedFile(payload, OtherSigner(), "sign-b"),
                                 CheckWith(list_with({.id = "sign-b", .key = &OtherSigner()})))
                  .content);
}

TEST(MascotPackFileTest, BelowTheMinimumAboveTheCeilingOrBlacklistedIsRefused) {
  MascotPackCheck check = CheckWith();
  check.min_version = 5;
  EXPECT_EQ(Read(Payload(4, {{}}), check).refusal, MascotPackRefusal::Older);
  EXPECT_TRUE(Read(Payload(5, {{}}), check).content);
  check.blacklist = {6};
  EXPECT_EQ(Read(Payload(6, {{}}), check).refusal, MascotPackRefusal::Blacklisted);
  EXPECT_EQ(Read(Payload(kMascotPackMaxVersion + 1, {{}})).refusal, MascotPackRefusal::Invalid)
      << "a huge version cannot lock out every pack after it";
  EXPECT_TRUE(Read(Payload(kMascotPackMaxVersion, {{}})).content);
  EXPECT_EQ(kMascotPackMinVersion, 1) << "raise it to the published version at each release (MASCOT_PACKS.md)";
}

TEST(MascotPackFileTest, IdsThatAreNotPlainOrAreReservedAreRefused) {
  for (const char* id : {"..", "../a", "a/b", "a\\\\b", "Snow", "", "snow.svg", "x y",
                         "abcdefghijklmnopqrstuvwxyz0123456", "c" /* a built-in id */, "auto", "none", "default"}) {
    const MascotPackRead read = Read(Payload(2, {{.id = id}}));
    EXPECT_EQ(read.refusal, MascotPackRefusal::Invalid) << "'" << id << "'";
  }
  EXPECT_EQ(Read(Payload(2, {{.id = "snow"}, {.id = "snow"}})).refusal, MascotPackRefusal::Invalid)
      << "two looks with one id";
  EXPECT_TRUE(Read(Payload(2, {{.id = "xmas-2026"}})).content);
}

TEST(MascotPackFileTest, NamesMustBeWellFormedUtf8WithoutBidiControls) {
  EXPECT_TRUE(Read(Payload(2, {{.names = "{\"en\":\"Snowy\",\"zh-Hans\":\"\xe9\x9b\xaa\xe4\xba\xba\"}"}})).content);
  for (const std::string& bad : std::vector<std::string>{
           "\xc3\x28",     // a broken sequence
           "\xc0\xaf",     // overlong '/'
           "\xed\xa0\x80", // a surrogate
           "abc\xe2\x80\xae"
           "def", // U+202E right-to-left override
           "abc\xe2\x81\xa6"
           "def", // U+2066 left-to-right isolate
           "a<b",
           "a&b",
           "a{b",
           std::string(65, 'x'),
           "",
       }) {
    // Raw bytes, not through Quote (DumpJson would escape them): the payload text carries them as they are.
    const MascotPackRead read = Read(Payload(2, {{.names = "{\"en\":\"" + bad + "\"}"}}));
    EXPECT_EQ(read.refusal, MascotPackRefusal::Invalid) << bad;
  }
}

TEST(MascotPackFileTest, AnIdleListWithNothingKnownKeepsTheDefaultRotation) {
  const std::vector<AiDotIdle>& fallback = LookOrDefault(kDefaultLook, BuiltInMascotPack()).motion.idle;
  ASSERT_FALSE(fallback.empty());
  for (const char* idle : {"[]", "[\"dance\",\"fly\"]", "[1,2]"}) {
    const MascotPackRead read = Read(Payload(2, {{.idle = idle}}));
    ASSERT_TRUE(read.content) << idle << ": " << read.detail;
    EXPECT_EQ(read.content->pack.looks[0].motion.idle, fallback) << idle;
  }
}

TEST(MascotPackFileTest, TablesNamingWhatIsNotThereAreRefused) {
  EXPECT_EQ(Read(Payload(2, {{}}, R"~(,"schedule":[{"look":"nope","from":"2026-12-27","to":"2026-12-31"}])~")).refusal,
            MascotPackRefusal::Invalid);
  EXPECT_EQ(Read(Payload(2, {{}}, R"~(,"schedule":[{"look":"snow","from":"2026-12-31","to":"2026-12-27"}])~")).refusal,
            MascotPackRefusal::Invalid);
  EXPECT_EQ(Read(Payload(2, {{}}, R"~(,"schedule":[{"look":"snow","from":"12-27","to":"2026-12-31"}])~")).refusal,
            MascotPackRefusal::Invalid);
  EXPECT_EQ(Read(Payload(2, {{}}, R"~(,"replace":{"h":"snow"})~")).refusal, MascotPackRefusal::Invalid)
      << "the holiday look is not an everyday look";
  EXPECT_EQ(Read(Payload(2, {{}}, R"~(,"replace":{"c":"nope"})~")).refusal, MascotPackRefusal::Invalid);
}

// --- The style rules ----------------------------------------------------------------------------------------------

TEST(MascotPackRulesTest, ScopedRulesAndKeyframesPass) {
  const char* const good =
      "/* a note */ .ai-dot--pack-snow .ai-dot-eyes-front, .ai-dot--pack-snow.ai-dot--blink > .ai-dot-figure "
      ".ai-dot-mouth { transform: rotate(10deg) scale(1.2) translate(10%, -50%); transform-origin: 50% 100%; "
      "opacity: 0.4; visibility: hidden; animation: 1.2s 0.1s cubic-in-out infinite alternate pack-snow-bob; "
      "transition: opacity 0.3s linear; }\n"
      "@keyframes pack-snow-bob { from { transform: translateY(0%); } 50% { transform: translateY(-8%) scaleX(0.9); } "
      "to { opacity: 1; } }";
  EXPECT_EQ(CheckLookRcss(good, "snow"), "");
  EXPECT_EQ(CheckLookRcss("", "snow"), "");
}

TEST(MascotPackRulesTest, EachKindOfStyleRuleThatReachesBeyondTheMascotIsRefused) {
  const auto refused = [](const std::string& rcss) { return !CheckLookRcss(rcss, "snow").empty(); };
  // A comma group that reaches past the pack's scope.
  EXPECT_TRUE(refused(".ai-dot--pack-snow .ai-dot-mouth, #window_shell .btn { visibility: hidden; }"));
  EXPECT_TRUE(refused(".ai-dot--pack-snow .ai-dot-mouth, .ai-dot { opacity: 0; }"));
  EXPECT_TRUE(refused(".ai-dot--pack-other .ai-dot-mouth { opacity: 0; }")) << "another look's scope";
  // Sibling combinators.
  EXPECT_TRUE(refused(".ai-dot--pack-snow ~ .prompt-composer { visibility: hidden; }"));
  EXPECT_TRUE(refused(".ai-dot--pack-snow + .home-logo { visibility: hidden; }"));
  // Ids, tags, attributes, pseudo-classes, the universal selector.
  EXPECT_TRUE(refused(".ai-dot--pack-snow #shell { opacity: 0; }"));
  EXPECT_TRUE(refused(".ai-dot--pack-snow div { opacity: 0; }"));
  EXPECT_TRUE(refused(".ai-dot--pack-snow .ai-dot-mouth:hover { opacity: 0; }"));
  EXPECT_TRUE(refused(".ai-dot--pack-snow * { opacity: 0; }"));
  // The host element itself (it carries the dot's placement), and a non-state class on it.
  EXPECT_TRUE(refused(".ai-dot--pack-snow { transform: scale(1.5); }"));
  EXPECT_TRUE(refused(".ai-dot--pack-snow.home-logo .ai-dot-mouth { opacity: 0; }"));
  // A built-in class borrowed for a step (another component's styles).
  EXPECT_TRUE(refused(".ai-dot--pack-snow .modal-overlay { opacity: 0; }"));
  EXPECT_TRUE(refused(".ai-dot--pack-snow .prompt-composer { opacity: 0; }"));
  // At-rules other than @keyframes.
  EXPECT_TRUE(refused("@import \"x.rcss\";"));
  EXPECT_TRUE(refused("@import x.rcss;"));
  EXPECT_TRUE(refused("@media (min-width: 1px) { .ai-dot--pack-snow .ai-dot-mouth { opacity: 0; } }"));
  EXPECT_TRUE(refused("@decorator d : image { image-src: x.png; }"));
  EXPECT_TRUE(refused("@spritesheet s { src: x.png; }"));
  EXPECT_TRUE(refused("@font-face { font-family: x; src: x.ttf; }"));
  EXPECT_TRUE(refused("@keyframes bob { from { opacity: 0; } }")) << "keyframes without the pack's prefix";
  EXPECT_TRUE(refused("@keyframes pack-other-bob { from { opacity: 0; } }"));
  // url() and files.
  EXPECT_TRUE(refused(".ai-dot--pack-snow .ai-dot-mouth { decorator: image(x.png); }"));
  EXPECT_TRUE(refused(".ai-dot--pack-snow .ai-dot-mouth { animation: 1s url(x); }"));
  // Geometry that could spread the mascot over the screen.
  for (const char* property :
       {"position: fixed", "z-index: 99", "width: 100%", "height: 100%", "left: 0", "margin: -100dp", "padding: 50dp",
        "display: block", "overflow: visible", "pointer-events: auto", "clip: none"}) {
    EXPECT_TRUE(refused(std::string(".ai-dot--pack-snow .ai-dot-mouth { ") + property + "; }")) << property;
  }
  // Transforms beyond the box, here and inside keyframes.
  EXPECT_TRUE(refused(".ai-dot--pack-snow .ai-dot-mouth { transform: scale(40); }"));
  EXPECT_TRUE(refused(".ai-dot--pack-snow .ai-dot-mouth { transform: scale(0.2); }"));
  EXPECT_TRUE(refused(".ai-dot--pack-snow .ai-dot-mouth { transform: translate(51%, 0%); }"));
  EXPECT_TRUE(refused(".ai-dot--pack-snow .ai-dot-mouth { transform: translateX(400dp); }"));
  EXPECT_TRUE(refused(".ai-dot--pack-snow .ai-dot-mouth { transform: matrix(9, 0, 0, 9, 0, 0); }"));
  EXPECT_TRUE(refused(".ai-dot--pack-snow .ai-dot-mouth { transform: perspective(1dp); }"));
  EXPECT_TRUE(refused(".ai-dot--pack-snow .ai-dot-mouth { transform-origin: 5000dp 0; }"));
  EXPECT_TRUE(refused("@keyframes pack-snow-big { to { transform: scale(60); } }"));
  EXPECT_TRUE(refused("@keyframes pack-snow-far { 50% { transform: translateY(-300%); } }"));
  EXPECT_TRUE(refused("@keyframes pack-snow-pos { to { width: 900dp; } }"));
  // Animation names outside the pack's own.
  EXPECT_TRUE(refused(".ai-dot--pack-snow .ai-dot-mouth { animation: 1s ai-dot-wave; }"));
  // Strings, escapes, !important, broken text.
  EXPECT_TRUE(refused(".ai-dot--pack-snow .ai-dot-mouth { opacity: 0 !important; }"));
  EXPECT_TRUE(refused(".ai-dot--pack-snow .ai-dot-mouth { opacity: 0; } /* open"));
  EXPECT_TRUE(refused(".ai-dot--pack-snow .ai-dot-mouth { opacity: 0;"));
  EXPECT_TRUE(refused(".ai-dot--pack-snow .ai-dot-mouth { .x { opacity: 0; } }"));
}

TEST(MascotPackRulesTest, LayerClassesMustBeTheBuiltInLooksOwn) {
  EXPECT_EQ(CheckLayerClasses("ai-dot-eyes-front ai-dot-open"), "");
  EXPECT_EQ(CheckLayerClasses(""), "");
  EXPECT_NE(CheckLayerClasses("modal-overlay"), "");
  EXPECT_NE(CheckLayerClasses("ai-dot-eyes-front home-logo"), "");
  EXPECT_NE(CheckLayerClasses("ai-dot-made-up"), "") << "ai-dot- alone is not enough";
  EXPECT_EQ(Read(Payload(2, {{.classes = "shell-overlay"}})).refusal, MascotPackRefusal::Invalid);
  for (const std::string& name : MascotLayerClassWhitelist()) {
    EXPECT_EQ(name.rfind("ai-dot-", 0), 0u) << name;
  }
}

TEST(MascotPackRulesTest, PicturesThatReferenceAnythingOutsideThemselvesOrAreBrokenAreRefused) {
  EXPECT_EQ(CheckMascotSvg(kSvg), "");
  EXPECT_EQ(CheckMascotSvg("<?xml version=\"1.0\"?><!-- art --><svg><g><path d=\"M0 0\"/></g></svg>\n"), "");
  for (const char* bad : {
           R"~(<svg><image href="https://example.com/a.png"/></svg>)~",
           R"~(<svg><use xlink:href="https://example.com/a.svg#x"/></svg>)~",
           R"~(<svg><use href="other.svg#x"/></svg>)~",
           R"~(<svg><rect fill="url(https://example.com/p)"/></svg>)~",
           R"~(<svg><rect fill="url('file:///etc/passwd')"/></svg>)~",
           R"~(<svg><script>alert(1)</script></svg>)~",
           R"~(<svg onload="x()"><rect/></svg>)~",
           R"~(<svg><rect onclick = "x()"/></svg>)~",
           R"~(<svg><style>@import url(x.css);</style></svg>)~",
           R"~(<!DOCTYPE svg [<!ENTITY x "y">]><svg>&x;</svg>)~",
           R"~(<svg><foreignObject><div/></foreignObject></svg>)~",
           R"~(<svg><a href="https://example.com"><rect/></a></svg>)~",
           R"~(<svg><rect fill="url(data:image/png;base64,AA)"/></svg>)~",
           // Broken pictures.
           R"~(<svg><g></svg>)~",
           R"~(<svg><rect></svg>)~",
           R"~(<svg>)~",
           R"~(<svg><rect/></svg><svg/>)~",
           R"~(text<svg/>)~",
           R"~(<html/>)~",
           R"~(<svg/>)~",
           R"~(<svg><rect x="<"/></svg>)~",
           R"~()~",
           "\x89PNG\r\n\x1a\n",
       }) {
    EXPECT_NE(CheckMascotSvg(bad), "") << bad;
  }
}

TEST(MascotPackRulesTest, AnimationsAreAtLeastATenthOfASecondAndTheirNumberIsBounded) {
  const auto refused = [](const std::string& rcss) { return !CheckLookRcss(rcss, "snow").empty(); };
  EXPECT_TRUE(refused(".ai-dot--pack-snow .ai-dot-mouth { animation: 0s pack-snow-bob; }"));
  EXPECT_TRUE(refused(".ai-dot--pack-snow .ai-dot-mouth { animation: 1ms infinite pack-snow-bob; }"));
  EXPECT_TRUE(refused(".ai-dot--pack-snow .ai-dot-mouth { animation-duration: 0.05s; }"));
  EXPECT_TRUE(refused(".ai-dot--pack-snow .ai-dot-mouth { transition: opacity 10ms; }"));
  EXPECT_TRUE(refused(".ai-dot--pack-snow .ai-dot-mouth { transition-duration: 0s; }"));
  EXPECT_FALSE(refused(".ai-dot--pack-snow .ai-dot-mouth { animation: 100ms 0s infinite pack-snow-bob; }"))
      << "100 ms, a zero delay";
  EXPECT_FALSE(refused(".ai-dot--pack-snow .ai-dot-mouth { transition: opacity 0.2s 0s linear; }"));
  // Bounded counts.
  std::string rules;
  for (int i = 0; i < 65; ++i) {
    rules += ".ai-dot--pack-snow .ai-dot-mouth { opacity: 0.5; }\n";
  }
  EXPECT_TRUE(refused(rules)) << "65 rules";
  std::string keyframes;
  for (int i = 0; i < 17; ++i) {
    keyframes += "@keyframes pack-snow-k" + std::to_string(i) + " { from { opacity: 0; } }\n";
  }
  EXPECT_TRUE(refused(keyframes)) << "17 @keyframes";
  std::string stops = "@keyframes pack-snow-many {";
  for (int i = 0; i <= 32; ++i) {
    stops += " " + std::to_string(i * 3) + "% { opacity: 1; }";
  }
  EXPECT_TRUE(refused(stops + " }")) << "33 stops";
  std::string animations;
  for (int i = 0; i < 33; ++i) {
    animations += ".ai-dot--pack-snow .ai-dot-mouth { animation: 1s pack-snow-bob; }\n";
  }
  EXPECT_TRUE(refused(animations)) << "33 animation declarations";
}

TEST(MascotPackRulesTest, StyleRulesRefuseControlCharactersButTabAndNewline) {
  EXPECT_EQ(CheckLookRcss(".ai-dot--pack-snow\t.ai-dot-mouth {\r\n opacity: 0.5;\n}", "snow"), "");
  for (const char c : {'\x01', '\x0b', '\x0c', '\x1b', '\x7f'}) {
    EXPECT_NE(CheckLookRcss(std::string(".ai-dot--pack-snow .ai-dot-mouth { opacity: 0.5; }") + c, "snow"), "")
        << static_cast<int>(c);
  }
  // What is kept for the document is the text checked: comments become spaces, nothing else changes.
  const std::optional<std::string> stripped = StripRcssComments("a/* x */b");
  ASSERT_TRUE(stripped);
  EXPECT_EQ(*stripped, "a b");
  EXPECT_FALSE(StripRcssComments("a /* open"));
}

TEST(MascotPackRulesTest, PicturesAreBoundedInSizeDepthAndUse) {
  // Every built-in picture passes: the rules allow what our own art uses (the reindeer's <use> and <clipPath>).
  for (const fs::directory_entry& entry :
       fs::directory_iterator(std::string(PP_BROWSER_ASSETS_DIR) + "/icons/mascot")) {
    if (entry.path().extension() == ".svg") {
      EXPECT_EQ(CheckMascotSvg(ReadWhole(entry.path())), "") << entry.path().filename();
    }
  }
  std::string many = "<svg>";
  for (int i = 0; i < 2000; ++i) {
    many += "<rect/>";
  }
  EXPECT_NE(CheckMascotSvg(many + "</svg>"), "") << "over 2000 elements";
  std::string deep = "<svg>";
  for (int i = 0; i < 32; ++i) {
    deep += "<g>";
  }
  for (int i = 0; i < 32; ++i) {
    deep += "</g>";
  }
  EXPECT_NE(CheckMascotSvg(deep + "</svg>"), "") << "nested 33 deep";
  for (const char* bad : {
           R"~(<svg><filter id="f"><feGaussianBlur stdDeviation="9"/></filter><rect filter="url(#f)"/></svg>)~",
           R"~(<svg><mask id="m"><rect/></mask><rect mask="url(#m)"/></svg>)~",
           R"~(<svg><pattern id="p"><rect/></pattern><rect fill="url(#p)"/></svg>)~",
           // A chain of <use> (each repeating one that repeats): exponential drawing.
           R"~(<svg><g id="a"><rect/></g><g id="b"><use href="#a"/><use href="#a"/></g><use href="#b"/></svg>)~",
           R"~(<svg><use href="#nothing"/></svg>)~",
           R"~(<svg><use/></svg>)~",
       }) {
    EXPECT_NE(CheckMascotSvg(bad), "") << bad;
  }
  std::string uses = "<svg><g id=\"a\"><rect/></g>";
  for (int i = 0; i < 17; ++i) {
    uses += "<use href=\"#a\"/>";
  }
  EXPECT_NE(CheckMascotSvg(uses + "</svg>"), "") << "17 <use>";
  EXPECT_EQ(CheckMascotSvg(R"~(<svg><g id="a"><rect/></g><use href="#a"/><use xlink:href="#a"/></svg>)~"), "");
}

// --- Joining the built-in looks -----------------------------------------------------------------------------------

DownloadedMascotPack Downloaded(const std::string& payload, const std::string& dir = "/data/mascot/7") {
  MascotPackRead read = Read(payload);
  EXPECT_TRUE(read.content) << read.detail;
  DownloadedMascotPack pack = read.content ? read.content->pack : DownloadedMascotPack{};
  for (MascotPackLook& look : pack.looks) {
    look.files_dir = dir;
  }
  return pack;
}

TEST(MascotPackMergeTest, AScheduledDayBeatsAReplacementAndThePackBeatsTheBuiltInChristmas) {
  // 2026-12-23 is a Wednesday (c's weekday); the pack replaces c with "plain" and schedules "party" on the 22nd-23rd.
  const MascotPack merged = MergeMascotPack(
      BuiltInMascotPack(),
      Downloaded(Payload(
          7, {{.id = "plain", .rcss = ".ai-dot--pack-plain .ai-dot-mouth { opacity: 0.5; }"}, {.id = "party"}},
          R"~(,"schedule":[{"look":"party","from":"2026-12-22","to":"2026-12-23"}],"replace":{"c":"plain"})~")));
  EXPECT_EQ(LookForDate(2026, 12, 23, merged), "party") << "the date table first, then the weekday's (replaced) look";
  EXPECT_EQ(LookForDate(2026, 12, 22, merged), "party") << "and over the built-in Christmas days too (pack wins)";
  EXPECT_EQ(LookForDate(2026, 12, 24, merged), "h") << "the built-in Christmas stays for days the pack leaves";
  EXPECT_EQ(LookForDate(2026, 12, 30, merged), "c") << "a Wednesday not in the table: the replaced c";
  const MascotPackLook& c = LookOrDefault("c", merged);
  EXPECT_EQ(c.classes, "ai-dot--pack ai-dot--pack-plain");
  EXPECT_EQ(c.files_dir, "/data/mascot/7");
  EXPECT_EQ(c.weekday, 3);
  EXPECT_NE(MascotFigureRml("c").find("../icons/mascot/c-eyes-front.svg"), std::string::npos)
      << "the built-in pack is still the one in use";
  // Settings: the everyday looks (c replaced), no extra button for the replacing look, none for the scheduled one.
  std::vector<std::string> pickable;
  for (const MascotPackLook& look : merged.looks) {
    if (IsPickable(look)) {
      pickable.push_back(look.id);
    }
  }
  EXPECT_EQ(pickable, (std::vector<std::string>{"a", "b", "c", "d", "e", "f", "g"}));
  EXPECT_FALSE(IsLookPref("party", merged)) << "a holiday look is never picked";
  EXPECT_NE(merged.rcss.find(".ai-dot--pack-plain"), std::string::npos);
}

TEST(MascotPackMergeTest, AnUnscheduledPackLookIsOfferedAfterTheBuiltInOnes) {
  const MascotPack merged = MergeMascotPack(BuiltInMascotPack(), Downloaded(Payload(7, {{.id = "blue"}})));
  ASSERT_GE(merged.looks.size(), 8u);
  EXPECT_EQ(merged.looks[7].id, "blue");
  EXPECT_TRUE(IsLookPref("blue", merged));
  EXPECT_EQ(ResolveLook("blue", 2026, 11, 10, merged), "blue");
  EXPECT_EQ(LookForDate(2026, 11, 10, merged), "b") << "auto keeps the weekday's look";
}

TEST(MascotPackMergeTest, TheDateTableSwitchesOnItsFirstDayAndBackAfterItsLast) {
  const MascotPack merged = MergeMascotPack(
      BuiltInMascotPack(),
      Downloaded(Payload(7, {{.id = "spring"}},
                         R"~(,"schedule":[{"look":"spring","from":"2027-02-05","to":"2027-02-07"}])~")));
  EXPECT_EQ(LookForDate(2027, 2, 4, merged), LookForDate(2027, 2, 4, BuiltInMascotPack()));
  EXPECT_EQ(LookForDate(2027, 2, 5, merged), "spring");
  EXPECT_EQ(LookForDate(2027, 2, 7, merged), "spring");
  EXPECT_EQ(LookForDate(2027, 2, 8, merged), LookForDate(2027, 2, 8, BuiltInMascotPack()));
  EXPECT_EQ(LookForDate(2028, 2, 5, merged), LookForDate(2028, 2, 5, BuiltInMascotPack()))
      << "dates carry their year: not every year";
  EXPECT_EQ(ResolveLook("a", 2027, 2, 5, merged), "a") << "a fixed look is not replaced by a holiday";
}

TEST(MascotPackMergeTest, ThePackInUseDrawsFromItsOwnFolder) {
  ActivePackReset reset;
  SetActiveMascotPack(std::make_shared<MascotPack>(
      MergeMascotPack(BuiltInMascotPack(), Downloaded(Payload(7, {{.id = "blue"}}), "/data dir & co/mascot/7"))));
  const std::string figure = MascotFigureRml("blue");
  EXPECT_NE(figure.find("src=\"/data dir &amp; co/mascot/7/0-0.svg\""), std::string::npos) << figure;
  EXPECT_EQ(figure.find("../icons/mascot/"), std::string::npos);
  SetActiveMascotPack(nullptr);
  EXPECT_EQ(&ActiveMascotPack(), &BuiltInMascotPack());
  EXPECT_EQ(MascotFigureRml("blue"), MascotFigureRml("b")) << "without the pack: the default look";
}

// --- The look pref ------------------------------------------------------------------------------------------------

TEST(MascotPackPrefTest, TheStoredPrefKeepsAnIdNoPackKnowsAndDrawsAutoUntilOneDoes) {
  ActivePackReset reset;
  const auto stored_as = [](const std::string& pref) {
    pp::common::Object object;
    object.set("ai_dot_look", pref);
    ProfilePreferences prefs;
    ProfilePrefsFromObject(object, prefs);
    return prefs.ai_dot_look;
  };
  EXPECT_EQ(stored_as("blue"), "blue");
  EXPECT_EQ(stored_as("xmas-2026"), "xmas-2026");
  EXPECT_EQ(stored_as("c"), "c");
  EXPECT_EQ(stored_as("auto"), "auto");
  EXPECT_EQ(stored_as("Blue"), "auto");
  EXPECT_EQ(stored_as("../x"), "auto");
  EXPECT_EQ(stored_as(""), "auto");
  EXPECT_EQ(stored_as(std::string(33, 'a')), "auto");
  for (const std::string& pref :
       std::vector<std::string>{"blue", "Blue", "auto", "", "../x", "c", std::string(33, 'a')}) {
    EXPECT_EQ(stored_as(pref) == pref, IsStorableLookPref(pref)) << "ConfigJson and MascotPack agree: '" << pref << "'";
  }
  // No pack: auto's look is drawn, Settings lights Auto, the pref stays.
  EXPECT_EQ(ResolveLook("blue", 2026, 11, 10), "b");
  const auto options = SettingsController::AiLookOptions();
  EXPECT_EQ(SettingsController::AiLookShown("blue", options), "auto");
  EXPECT_EQ(SettingsController::AiLookShown("c", options), "c");
  // With the pack: the look itself, and its button.
  SetActiveMascotPack(
      std::make_shared<MascotPack>(MergeMascotPack(BuiltInMascotPack(), Downloaded(Payload(7, {{.id = "blue"}})))));
  EXPECT_EQ(ResolveLook("blue", 2026, 11, 10), "blue");
  const auto with_pack = SettingsController::AiLookOptions();
  ASSERT_EQ(with_pack.size(), 8u);
  EXPECT_EQ(std::string(with_pack.back().id.c_str()), "blue");
  EXPECT_EQ(std::string(with_pack.back().name.c_str()), "Snowy");
  EXPECT_EQ(SettingsController::AiLookShown("blue", with_pack), "blue");
}

// --- On disk ------------------------------------------------------------------------------------------------------

class MascotPackDiskTest : public testing::Test {
protected:
  void SetUp() override {
    dir_ = fs::temp_directory_path() / ("pp_mascot_pack_" + std::to_string(reinterpret_cast<uintptr_t>(this)) + "_" +
                                        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir_);
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(dir_, ec); // the folder this test made
  }
  MascotPackCache Cache() const { return MascotPackCache(dir_.string(), "prod"); }
  fs::path CacheDir() const { return dir_ / "mascot" / "prod"; }
  /** Stores a key list naming `sign-a`, and `payload` signed by it, as a fetch would. */
  void StoreSigned(const std::string& payload, const int64_t keep = 0) {
    ASSERT_TRUE(Cache().StoreKeys(KeyListFile(1)));
    const std::string file = SignedFile(payload);
    MascotPackRead read = ReadMascotPackFile(file, CheckWith());
    ASSERT_TRUE(read.content) << read.detail;
    ASSERT_TRUE(Cache().Store(file, *read.content, keep));
  }
  MascotPackRead Load() const { return Cache().Load(CheckWith(std::nullopt), Roots()); }
  fs::path dir_;
};

TEST_F(MascotPackDiskTest, EachBackendHasItsOwnCacheAndAnOddBackendKeyHasNone) {
  StoreSigned(Payload(3, {{}}));
  EXPECT_TRUE(fs::exists(CacheDir() / "3" / "pack.json"));
  EXPECT_EQ(MascotPackCache(dir_.string(), "staging").CurrentVersion(), 0) << "packs differ by environment";
  EXPECT_FALSE(MascotPackCache(dir_.string(), "staging").Load(CheckWith(std::nullopt), Roots()).content);
  EXPECT_TRUE(MascotPackCache(dir_.string(), "../prod").Root().empty());
  EXPECT_TRUE(MascotPackCache(dir_.string(), "").Root().empty());
  EXPECT_TRUE(MascotPackCache("", "prod").Root().empty());
}

TEST_F(MascotPackDiskTest, APackIsStoredWholeAndLoadedThroughTheStoredKeyList) {
  StoreSigned(Payload(3, {{}}));
  StoreSigned(Payload(4, {{}}), /*keep=*/3);
  StoreSigned(Payload(5, {{}}), /*keep=*/3);
  EXPECT_EQ(Cache().CurrentVersion(), 5);
  EXPECT_TRUE(fs::exists(CacheDir() / "3")) << "the version in use is never removed (its pictures are on screen)";
  EXPECT_FALSE(fs::exists(CacheDir() / "4"));
  EXPECT_TRUE(fs::exists(CacheDir() / "5" / "0-1.svg"));
  for (const fs::directory_entry& entry : fs::directory_iterator(CacheDir())) {
    EXPECT_NE(entry.path().filename().string().rfind("tmp-", 0), 0u) << "no staging folder left";
  }
  const MascotPackRead loaded = Load();
  ASSERT_TRUE(loaded.content) << loaded.detail;
  EXPECT_EQ(loaded.version, 5);
  EXPECT_EQ(loaded.content->pack.looks[0].files_dir, (CacheDir() / "5").generic_string());
  EXPECT_EQ(ReadWhole(fs::path(loaded.content->pack.looks[0].files_dir) / "0-0.svg"), kSvg);
  StoreSigned(Payload(6, {{}}), /*keep=*/5);
  EXPECT_FALSE(fs::exists(CacheDir() / "3"));
  EXPECT_TRUE(fs::exists(CacheDir() / "5"));
}

TEST_F(MascotPackDiskTest, AMissingOrChangedFileOrAKeyListThatNoLongerVerifiesRefusesTheWholePack) {
  StoreSigned(Payload(3, {{}}));
  {
    std::ofstream damaged(CacheDir() / "3" / "0-1.svg", std::ios::trunc);
    damaged << "<svg><g></svg>";
  }
  const MascotPackRead changed = Load();
  EXPECT_FALSE(changed.content);
  EXPECT_EQ(changed.refusal, MascotPackRefusal::Invalid);
  fs::remove(CacheDir() / "3" / "0-1.svg");
  EXPECT_FALSE(Load().content) << "missing";
  StoreSigned(Payload(4, {{}}));
  EXPECT_TRUE(Load().content);
  // Roots that changed with an app update (the stored list is checked against the roots again).
  EXPECT_EQ(Cache().Load(CheckWith(std::nullopt), {Stranger().public_b64}).refusal, MascotPackRefusal::Unsigned);
  // A key list that no longer names the pack's key (revoked) refuses the pack that loaded before.
  ASSERT_TRUE(Cache().StoreKeys(KeyListFile(2, {{.id = "sign-b", .key = &OtherSigner()}})));
  EXPECT_EQ(Load().refusal, MascotPackRefusal::Unsigned);
  fs::remove(CacheDir() / "keys.json");
  EXPECT_EQ(Load().refusal, MascotPackRefusal::Unsigned) << "no key list: nothing verifies";
}

// --- The controller -----------------------------------------------------------------------------------------------

class MascotPackControllerTest : public MascotPackDiskTest {
protected:
  void SetUp() override {
    MascotPackDiskTest::SetUp();
    AppRuntime::Initialize(AppRuntimeConfig{});
    keys_.status = 200;
    keys_.body = KeyListFile(1);
  }
  void TearDown() override {
    controller_.reset();
    SetActiveMascotPack(nullptr);
    AppRuntime::Shutdown();
    MascotPackDiskTest::TearDown();
  }
  /** A controller over the test folder, its fetches answered from keys_ and served_ by path (no network). */
  void StartController() {
    controller_ = std::make_unique<MascotPackController>();
    controller_->SetClock([this]() { return now_; });
    controller_->SetJitterForTest(0);
    MascotPackController::Ports ports;
    ports.data_dir = dir_.string();
    ports.backend = "prod";
    ports.api_base = "https://api.example.test/api/relay/";
    ports.root_keys = Roots();
    ports.act_playing = [this]() { return act_playing_; };
    ports.fetch = [this](const MascotPackRequest& request) {
      std::lock_guard lock(mutex_);
      requests_.push_back(request);
      return request.url.ends_with(kMascotKeysPath) ? keys_ : served_;
    };
    controller_->Start(std::move(ports));
    Settle();
  }
  void Settle() {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (controller_->Busy() && std::chrono::steady_clock::now() < deadline) {
      AppRuntime::RunUITasks();
    }
    ASSERT_FALSE(controller_->Busy());
  }
  void Serve(const std::string& payload, const TestKey& key = Signer(), const std::string& key_id = "sign-a") {
    served_.status = 200;
    served_.body = SignedFile(payload, key, key_id);
  }
  /** Fetches now and waits for it. */
  void Fetch() {
    ASSERT_TRUE(controller_->FetchAsync());
    Settle();
  }
  /** Back in front and the load that follows. */
  void Foreground() {
    controller_->OnForeground();
    Settle();
  }
  /** The app ends with the guard as it is (a crash or a kill in front), and starts again. */
  void Restart() {
    controller_.reset();
    SetActiveMascotPack(nullptr);
    StartController();
  }

  std::unique_ptr<MascotPackController> controller_;
  MascotPackFetch keys_;
  MascotPackFetch served_;
  std::vector<MascotPackRequest> requests_;
  std::mutex mutex_;
  int64_t now_ = kNow;
  bool act_playing_ = false;
};

TEST_F(MascotPackControllerTest, WithNoPackTheBuiltInLooksStay) {
  StartController();
  EXPECT_EQ(controller_->AppliedVersion(), 0);
  EXPECT_EQ(&ActiveMascotPack(), &BuiltInMascotPack());
  EXPECT_FALSE(controller_->GuardArmed());
}

TEST_F(MascotPackControllerTest, TheRequestsGoToTheSelectedBackendAndCarryOnlyAnAcceptHeader) {
  const MascotPackRequest keys = MascotPackController::KeysRequest("https://api.example.test/api/relay/");
  const MascotPackRequest pack = MascotPackController::PackRequest("https://api.example.test/api/relay");
  EXPECT_EQ(keys.url, "https://api.example.test/api/relay/v1/mascot/keys");
  EXPECT_EQ(pack.url, "https://api.example.test/api/relay/v1/mascot/packs");
  const std::map<std::string, std::string> only_accept{{"Accept", "application/json"}};
  EXPECT_EQ(keys.headers, only_accept) << "no token, cookie, account or device id, X-PP-Client or User-Agent";
  EXPECT_EQ(pack.headers, only_accept);
  EXPECT_EQ(pack.max_bytes, 512u * 1024u);
  // What the controller really hands the HTTP port: the key list first, then the pack.
  served_.status = 404;
  StartController();
  Fetch();
  ASSERT_EQ(requests_.size(), 2u);
  EXPECT_EQ(requests_[0].url, keys.url);
  EXPECT_EQ(requests_[1].url, pack.url);
  for (const MascotPackRequest& request : requests_) {
    EXPECT_EQ(request.headers, only_accept);
  }
  EXPECT_TRUE(fs::exists(CacheDir() / "keys.json")) << "the verified key list is stored";
}

TEST_F(MascotPackControllerTest, NoRootsOrNoBackendMeansNoFetchAtAll) {
  controller_ = std::make_unique<MascotPackController>();
  MascotPackController::Ports ports;
  ports.data_dir = dir_.string();
  ports.backend = "prod";
  ports.api_base = "https://api.example.test";
  ports.root_keys = {}; // the build's placeholders
  ports.fetch = [](const MascotPackRequest&) {
    ADD_FAILURE() << "nothing is fetched without a root";
    return MascotPackFetch{};
  };
  controller_->Start(ports);
  Settle();
  EXPECT_FALSE(controller_->FetchAsync());
  controller_.reset();
  controller_ = std::make_unique<MascotPackController>();
  ports.root_keys = Roots();
  ports.api_base.clear(); // a backend without the service (the UI demo has no backend at all)
  controller_->Start(ports);
  Settle();
  EXPECT_FALSE(controller_->FetchAsync());
}

TEST_F(MascotPackControllerTest, AFetchedPackIsStoredNotAppliedUntilTheAppComesBackWithNoActPlaying) {
  StartController();
  Serve(Payload(2, {{.id = "blue"}}));
  Fetch();
  EXPECT_TRUE(controller_->PendingLoad());
  EXPECT_EQ(controller_->AppliedVersion(), 0) << "stored only";
  EXPECT_EQ(&ActiveMascotPack(), &BuiltInMascotPack());
  act_playing_ = true;
  now_ += 60;
  Foreground();
  EXPECT_EQ(controller_->AppliedVersion(), 0) << "an act plays: it waits";
  act_playing_ = false;
  Foreground();
  EXPECT_EQ(controller_->AppliedVersion(), 2);
  EXPECT_NE(FindLook("blue"), nullptr);
  EXPECT_TRUE(controller_->GuardArmed());
  EXPECT_EQ(Cache().ReadGuard().armed, std::optional<int64_t>(2));
  controller_->OnFramePresented();
  EXPECT_FALSE(controller_->GuardArmed());
  EXPECT_FALSE(Cache().ReadGuard().armed.has_value());
  EXPECT_EQ(requests_.size(), 2u) << "no second fetch within the day";
}

TEST_F(MascotPackControllerTest, TheDailyFetchHasARandomDelayAndAFailedFetchCountsAsTheDaysTry) {
  served_.status = 0; // blocked network
  keys_.status = 0;
  StartController();
  controller_->SetJitterForTest(2 * 3600);
  EXPECT_TRUE(controller_->FetchDue());
  Fetch();
  EXPECT_FALSE(controller_->FetchDue());
  now_ += 24 * 3600;
  Foreground();
  EXPECT_EQ(requests_.size(), 1u) << "a day passed, the jitter not yet: not again";
  now_ += 2 * 3600;
  Foreground();
  EXPECT_EQ(requests_.size(), 2u);
  // The try is on disk: a new start the same day does not fetch either.
  controller_.reset();
  StartController();
  EXPECT_FALSE(controller_->FetchDue());
  EXPECT_LE(MascotPackController::kFetchJitterSeconds, 3 * 3600) << "a real run picks its own 0..3 h";
}

TEST_F(MascotPackControllerTest, AnOlderOrBadOrWronglySignedPackIsNotStored) {
  StoreSigned(Payload(5, {{.id = "blue"}}));
  StartController();
  EXPECT_EQ(controller_->AppliedVersion(), 5) << "the cached pack is applied at start";
  for (const std::string& payload :
       {Payload(4, {{.id = "blue"}}), Payload(6, {{.id = "blue", .svg = "<svg><g></svg>"}}),
        Payload(6, {{.id = "blue", .rcss = ".ai-dot--pack-blue ~ .x { opacity: 0; }"}})}) {
    Serve(payload);
    Fetch();
    EXPECT_EQ(Cache().CurrentVersion(), 5);
  }
  Serve(Payload(6, {{.id = "blue"}}), OtherSigner());
  Fetch();
  EXPECT_EQ(Cache().CurrentVersion(), 5) << "another key under the listed id";
  Serve(Payload(6, {{.id = "blue"}}), OtherSigner(), "sign-b");
  Fetch();
  EXPECT_EQ(Cache().CurrentVersion(), 5) << "a key id the list does not name";
  EXPECT_EQ(controller_->AppliedVersion(), 5);
}

TEST_F(MascotPackControllerTest, ASameVersionDownloadRepairsADamagedCacheAndIsSkippedOtherwise) {
  StoreSigned(Payload(3, {{.id = "blue"}}));
  StartController();
  Serve(Payload(3, {{.id = "blue"}}));
  const auto stamp = fs::last_write_time(CacheDir() / "3" / "pack.json");
  Fetch();
  EXPECT_EQ(fs::last_write_time(CacheDir() / "3" / "pack.json"), stamp) << "a whole copy: not written again";
  EXPECT_FALSE(controller_->PendingLoad());
  {
    std::ofstream damaged(CacheDir() / "3" / "0-0.svg", std::ios::trunc);
    damaged << "x";
  }
  ASSERT_FALSE(Load().content);
  Fetch();
  EXPECT_TRUE(Load().content) << "the damaged copy was replaced by the same version";
  EXPECT_TRUE(controller_->PendingLoad());
}

TEST_F(MascotPackControllerTest, AKeyListOnlyRisesAndANewerOneRevokesThePackInUse) {
  StoreSigned(Payload(3, {{.id = "blue"}}));
  StartController();
  ASSERT_EQ(controller_->AppliedVersion(), 3);
  controller_->OnFramePresented();
  // An older list is refused (the stored one stays).
  ASSERT_TRUE(Cache().StoreKeys(KeyListFile(5)));
  keys_.body = KeyListFile(4, {{.id = "sign-b", .key = &OtherSigner()}});
  served_.status = 404;
  Fetch();
  EXPECT_EQ(Cache().LoadKeys(Roots())->list_version, 5);
  // A list signed by no root is refused.
  keys_.body = KeyListFile(9, {{.id = "sign-b", .key = &OtherSigner()}}, Stranger());
  Fetch();
  EXPECT_EQ(Cache().LoadKeys(Roots())->list_version, 5);
  // A newer list (by the backup root) without sign-a: the pack that loaded before is refused at the next chance.
  keys_.body = KeyListFile(6, {{.id = "sign-b", .key = &OtherSigner()}}, BackupRoot());
  Fetch();
  EXPECT_EQ(Cache().LoadKeys(Roots())->list_version, 6);
  EXPECT_TRUE(controller_->PendingLoad());
  EXPECT_EQ(controller_->AppliedVersion(), 3) << "nothing changes on screen mid-use";
  Foreground();
  EXPECT_EQ(controller_->AppliedVersion(), 0) << "revoked: the built-in looks";
  EXPECT_EQ(&ActiveMascotPack(), &BuiltInMascotPack());
}

TEST_F(MascotPackControllerTest, AnExpiredSigningKeyStopsThePackAtTheNextLoad) {
  ASSERT_TRUE(Cache().StoreKeys(KeyListFile(1, {{.not_after = kNow + 60}})));
  const std::string file = SignedFile(Payload(3, {{.id = "blue"}}));
  MascotPackRead read = ReadMascotPackFile(file, CheckWith());
  ASSERT_TRUE(read.content);
  ASSERT_TRUE(Cache().Store(file, *read.content, 0));
  StartController();
  EXPECT_EQ(controller_->AppliedVersion(), 3);
  controller_->OnFramePresented();
  now_ += 120;
  Restart();
  EXPECT_EQ(controller_->AppliedVersion(), 0) << "the key expired";
}

TEST_F(MascotPackControllerTest, TwoUncleanRunsInARowBlacklistAVersionAndOneDoesNot) {
  StoreSigned(Payload(3, {{.id = "blue"}}));
  // Run 1: applied; the app dies before a frame is drawn.
  StartController();
  EXPECT_EQ(controller_->AppliedVersion(), 3);
  EXPECT_EQ(Cache().ReadGuard().armed, std::optional<int64_t>(3));
  // Run 2: one unclean run: still applied (an unrelated crash or a kill must not cost a good pack)... and dies again.
  Restart();
  EXPECT_EQ(controller_->AppliedVersion(), 3);
  EXPECT_EQ(Cache().ReadGuard().unclean_runs, 1);
  EXPECT_TRUE(Cache().Blacklist().empty());
  // Run 3: the second unclean run in a row: blacklisted, the built-in looks.
  Restart();
  EXPECT_EQ(controller_->AppliedVersion(), 0);
  EXPECT_EQ(Cache().Blacklist(), (std::set<int64_t>{3}));
  controller_->OnFramePresented();
  // Run 4: not applied, and not taken again from the network either.
  Restart();
  EXPECT_EQ(controller_->AppliedVersion(), 0);
  Serve(Payload(3, {{.id = "blue"}}));
  Fetch();
  Foreground();
  EXPECT_EQ(controller_->AppliedVersion(), 0);
  // A newer pack is fine again.
  Serve(Payload(4, {{.id = "blue"}}));
  Fetch();
  Foreground();
  EXPECT_EQ(controller_->AppliedVersion(), 4);
}

TEST_F(MascotPackControllerTest, ACleanRunBetweenTwoUncleanOnesStartsTheCountAgain) {
  StoreSigned(Payload(3, {{.id = "blue"}}));
  StartController(); // run 1 dies armed
  Restart();         // run 2: one unclean run, applied, and this time a frame is drawn
  controller_->OnFramePresented();
  EXPECT_EQ(Cache().ReadGuard().unclean_runs, 0);
  Restart(); // run 3 dies armed again
  Restart(); // run 4: one unclean run only
  EXPECT_EQ(controller_->AppliedVersion(), 3);
  EXPECT_TRUE(Cache().Blacklist().empty());
}

TEST_F(MascotPackControllerTest, AMoveToTheBackgroundOrAQuitIsACleanEnd) {
  StoreSigned(Payload(3, {{.id = "blue"}}));
  StartController();
  ASSERT_TRUE(controller_->GuardArmed());
  controller_->OnBackground(); // swiped away while the pack was being applied: the OS sent it to the background first
  EXPECT_FALSE(Cache().ReadGuard().armed.has_value());
  Restart();
  Restart();
  EXPECT_TRUE(Cache().Blacklist().empty());
}

TEST_F(MascotPackControllerTest, AFirstDrawingArmsTheGuardUntilTheNextFrameAndActsDoNotHoldIt) {
  StoreSigned(Payload(3, {{.id = "blue", .extra = ",\"act\":\"xmas-sleigh\""}}));
  StartController();
  controller_->OnFramePresented();
  ASSERT_FALSE(controller_->GuardArmed());
  NoteMascotLookDrawn(LookOrDefault("blue"));
  EXPECT_TRUE(controller_->GuardArmed());
  controller_->OnFramePresented();
  EXPECT_FALSE(controller_->GuardArmed());
  NoteMascotLookDrawn(LookOrDefault("blue"));
  EXPECT_FALSE(controller_->GuardArmed()) << "once a run";
  NoteMascotLookDrawn(LookOrDefault("b"));
  EXPECT_FALSE(controller_->GuardArmed()) << "a built-in look never arms it";
}

TEST_F(MascotPackControllerTest, StyleRulesTheEngineRefusesBlacklistTheVersionAtOnce) {
  StoreSigned(Payload(3, {{.id = "blue"}}));
  StartController();
  ASSERT_EQ(controller_->AppliedVersion(), 3);
  SetActiveMascotPack(nullptr); // what ShellHost does
  controller_->OnEngineRefused();
  EXPECT_EQ(controller_->AppliedVersion(), 0);
  EXPECT_EQ(Cache().Blacklist(), (std::set<int64_t>{3}));
  EXPECT_FALSE(Cache().ReadGuard().armed.has_value());
  Restart();
  EXPECT_EQ(controller_->AppliedVersion(), 0) << "not dropped silently at every launch: not applied again";
}

// --- On screen ----------------------------------------------------------------------------------------------------

class NullRender : public ui::RenderInterface {
public:
  ui::CompiledGeometryHandle CompileGeometry(ui::Span<const ui::Vertex>, ui::Span<const int>) override { return 1; }
  void RenderGeometry(ui::CompiledGeometryHandle, ui::Vector2f, ui::TextureHandle) override {}
  void ReleaseGeometry(ui::CompiledGeometryHandle) override {}
  ui::TextureHandle LoadTexture(ui::Vector2i& dimensions, const ui::String&) override {
    dimensions = {64, 64};
    return 2;
  }
  ui::TextureHandle GenerateTexture(ui::Span<const ui::byte>, ui::Vector2i) override { return 1; }
  void ReleaseTexture(ui::TextureHandle) override {}
  void EnableScissorRegion(bool) override {}
  void SetScissorRegion(ui::Rectanglei) override {}
};

class FakeClock : public ui::SystemInterface {
public:
  double GetElapsedTime() override { return now; }
  double now = 100.0;
};

TEST(MascotPackScreenTest, APackLookWithAnActIsStillUntilTappedAndNeverPlaysByItself) {
  ActivePackReset reset;
  NullRender render;
  FakeClock clock;
  ui::SetRenderInterface(&render);
  ui::SetSystemInterface(&clock);
  ASSERT_TRUE(ui::Initialise());
  ui::Context* context = ui::CreateContext("mascot-pack-test", {400, 800});
  ASSERT_NE(context, nullptr);
  const std::string rml =
      "<rml><head><link type=\"text/rcss\" href=\"components.rcss\"/></head><body>"
      "<div id=\"outer\" class=\"shell-layer-compact\"><div class=\"home-landing--minimal\">"
      "<div class=\"home-logo\" id=\"home-logo\">" +
      std::string(ShellHomeMascot::StaticRml()) +
      "</div><div class=\"home-composer-mount\" id=\"home-composer-mount\"></div></div></div></body></rml>";
  ui::ElementDocument* document =
      context->LoadDocumentFromMemory(rml, std::string(PP_BROWSER_ASSETS_DIR) + "/themes/mascot_pack_test.rml");
  ASSERT_NE(document, nullptr);
  document->Show();
  {
    // The pack's holiday look has the sleigh act and an "autoplay" field this build does not know (ignored).
    SetActiveMascotPack(std::make_shared<MascotPack>(MergeMascotPack(
        BuiltInMascotPack(),
        Downloaded(
            Payload(7, {{.id = "party", .extra = ",\"act\":\"xmas-sleigh\",\"autoplay\":true"}},
                    R"~(,"schedule":[{"look":"party","from":"2026-12-01","to":"2026-12-31"}],"autoplay":true)~")))));
    std::vector<std::string> drawn;
    SetMascotDrawObserver([&drawn](const MascotPackLook& look) { drawn.push_back(look.id); });
    ShellHomeMascot mascot;
    mascot.SetDateForTest(2026, 12, 10); // the day's first visit to the AI Home
    mascot.SetActive(true);
    mascot.SetOnScreen(true);
    for (int frame = 0; frame < 30; ++frame) {
      mascot.SetNowForTest(1000 + frame * 500);
      mascot.Update(context);
      context->Update();
    }
    ui::Element* figure = document->GetElementById("home-mascot");
    ASSERT_NE(figure, nullptr);
    EXPECT_TRUE(figure->IsClassSet("ai-dot--pack-party"));
    EXPECT_TRUE(figure->IsClassSet("ai-dot--pack"));
    EXPECT_NE(document->GetElementById("home-logo")->GetInnerRML().find("/data/mascot/7/0-0.svg"), std::string::npos);
    EXPECT_FALSE(mascot.ActPlaying()) << "never by itself";
    EXPECT_FALSE(document->GetElementById("home-logo")->IsClassSet("home-logo--act"));
    ASSERT_FALSE(drawn.empty());
    EXPECT_EQ(drawn.front(), "party") << "drawing a pack look is reported (the crash guard)";
    SetMascotDrawObserver({});
  }
  ui::RemoveContext("mascot-pack-test");
  ui::Shutdown();
  ui::SetSystemInterface(nullptr);
  ui::SetRenderInterface(nullptr);
}

// --- Settings and the shell follow the looks in use ---------------------------------------------------------------

TEST(MascotPackSettingsTest, TheLookButtonsAndTheLitOneFollowAPackAppliedWhileSettingsIsOpen) {
  ActivePackReset reset;
  SettingsController settings;
  settings.RefreshAiLooksIfChanged();
  const size_t built_in = settings.AiLookOptionsShown().size();
  SetActiveMascotPack(
      std::make_shared<MascotPack>(MergeMascotPack(BuiltInMascotPack(), Downloaded(Payload(7, {{.id = "blue"}})))));
  EXPECT_TRUE(settings.RefreshAiLooksIfChanged());
  ASSERT_EQ(settings.AiLookOptionsShown().size(), built_in + 1);
  EXPECT_EQ(std::string(settings.AiLookOptionsShown().back().id.c_str()), "blue");
  EXPECT_FALSE(settings.RefreshAiLooksIfChanged()) << "only when the looks changed";
  SetActiveMascotPack(nullptr);
  EXPECT_TRUE(settings.RefreshAiLooksIfChanged());
  EXPECT_EQ(settings.AiLookOptionsShown().size(), built_in);
}

TEST(MascotPackShellTest, EveryPictureOfAPackIsDrawnOnceInTheProbeIconsIncluded) {
  const std::string icon = R"~(<svg viewBox="0 0 8 8"><rect width="8" height="8"/></svg>)~";
  const MascotPack merged = MergeMascotPack(
      BuiltInMascotPack(),
      Downloaded(Payload(7, {{.id = "blue", .extra = ",\"icon\":" + Quote(icon)}}), "/data dir & co/mascot/prod/7"));
  const std::string probe = ShellHost::MascotPackProbeRml(merged);
  EXPECT_NE(probe.find("/data dir &amp; co/mascot/prod/7/0-0.svg"), std::string::npos) << probe;
  EXPECT_NE(probe.find("/7/0-1.svg"), std::string::npos);
  EXPECT_NE(probe.find("/7/0-icon.svg"), std::string::npos) << "the Settings icon too, under the guard";
  EXPECT_EQ(probe.find("../icons/mascot/"), std::string::npos) << "no built-in picture";
  EXPECT_EQ(ShellHost::MascotPackProbeRml(BuiltInMascotPack()), "");
}

// --- The packing tool (scripts/mascot/pack_mascot.py) -------------------------------------------------------------

int RunCommand(const std::string& command) {
  const int status = std::system(command.c_str());
#ifdef _WIN32
  return status; // the exit code itself
#else
  return status == -1 ? -1 : (status >> 8) & 0xff; // the exit code out of the POSIX wait status
#endif
}

#ifdef _WIN32
constexpr const char* kNullDevice = "NUL"; // cmd.exe has no /dev/null
#else
constexpr const char* kNullDevice = "/dev/null";
#endif

/** The python that runs here ("python3", or "python" where Windows has only that), empty when there is none. */
const std::string& PythonCommand() {
  static const std::string found = [] {
    for (const char* name : {"python3", "python"}) {
      if (RunCommand(std::string(name) + " --version > " + kNullDevice + " 2>&1") == 0) {
        return std::string(name);
      }
    }
    return std::string();
  }();
  return found;
}

#ifndef PP_MASCOT_PACK_CHECK
#define PP_MASCOT_PACK_CHECK ""
#endif

/** The tool with the app's checker (built beside this test). */
std::string Tool(const std::string& arguments) {
  return PythonCommand() + " \"" + std::string(PP_SOURCE_DIR) + "/scripts/mascot/pack_mascot.py\" " + arguments +
         " --checker \"" + PP_MASCOT_PACK_CHECK + "\"";
}

std::string ToolNoChecker(const std::string& arguments) {
  return PythonCommand() + " \"" + std::string(PP_SOURCE_DIR) + "/scripts/mascot/pack_mascot.py\" " + arguments;
}

std::string Line(const fs::path& path) {
  std::string text = ReadWhole(path);
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
    text.pop_back();
  }
  return text;
}

TEST_F(MascotPackDiskTest, ThePackingToolsKeyListsAndPacksVerifyWithTheAppsOwnChecks) {
  // Keys made for this test only (in this test's folder, removed with it): a root, a backup root, two signing keys.
  if (std::string(PP_MASCOT_PACK_CHECK).empty() || PythonCommand().empty()) {
    GTEST_SKIP() << "no python3 or no pp_mascot_pack_check on this platform";
  }
  const std::string sample = std::string(PP_SOURCE_DIR) + "/src/gui/tests/data/mascot_pack_sample";
  const auto key = [this](const std::string& name) { return (dir_ / name).string(); };
  const int keygen = RunCommand(
      ToolNoChecker("keygen --private-out \"" + key("root.pem") + "\" --public-out \"" + key("root.pub") + "\""));
  if (keygen == 3) {
    GTEST_SKIP() << "no OpenSSL with ML-DSA-65 here (set PP_OPENSSL to an OpenSSL 3.5+)";
  }
  ASSERT_EQ(keygen, 0);
  for (const char* name : {"backup", "sign-a", "sign-b"}) {
    ASSERT_EQ(RunCommand(ToolNoChecker("keygen --private-out \"" + key(std::string(name) + ".pem") +
                                       "\" --public-out \"" + key(std::string(name) + ".pub") + "\"")),
              0);
  }
  const std::vector<std::string> roots = {Line(dir_ / "root.pub"), Line(dir_ / "backup.pub")};
  {
    std::ofstream keys(dir_ / "keys-a.json");
    keys
        << R"~({"keys":[{"key_id":"sign-a","public_key_file":"sign-a.pub","not_before":"2026-01-01","not_after":"2030-12-31"}]})~";
    std::ofstream rotated(dir_ / "keys-b.json");
    rotated
        << R"~({"keys":[{"key_id":"sign-b","public_key_file":"sign-b.pub","not_before":"2026-01-01","not_after":"2030-12-31"}]})~";
  }
  // Key list 1 by the root; packs 1 and 2 by sign-a.
  ASSERT_EQ(RunCommand(Tool("keylist --root-key \"" + key("root.pem") + "\" --keys \"" + key("keys-a.json") +
                            "\" --first --out \"" + key("keys1.json") + "\"") +
                       " > " + std::string(kNullDevice)),
            0);
  ASSERT_EQ(RunCommand(Tool("build --src \"" + sample + "\" --key \"" + key("sign-a.pem") +
                            "\" --key-id sign-a --first --out \"" + key("pack1.json") + "\"") +
                       " > " + std::string(kNullDevice)),
            0);
  ASSERT_EQ(RunCommand(Tool("build --src \"" + sample + "\" --key \"" + key("sign-a.pem") +
                            "\" --key-id sign-a --previous \"" + key("pack1.json") + "\" --out \"" + key("pack2.json") +
                            "\"") +
                       " > " + std::string(kNullDevice)),
            0);
  const MascotKeyListRead list1 = ReadMascotKeyList(ReadWhole(dir_ / "keys1.json"), roots, 0);
  ASSERT_TRUE(list1.list) << list1.detail;
  EXPECT_EQ(list1.list->list_version, 1);
  MascotPackCheck check = CheckWith(list1.list);
  const MascotPackRead first = ReadMascotPackFile(ReadWhole(dir_ / "pack1.json"), check);
  ASSERT_TRUE(first.content) << MascotPackRefusalName(first.refusal) << ": " << first.detail;
  EXPECT_EQ(first.version, 1);
  const MascotPackRead second = ReadMascotPackFile(ReadWhole(dir_ / "pack2.json"), check);
  ASSERT_TRUE(second.content) << second.detail;
  EXPECT_EQ(second.version, 2) << "the published version + 1";
  const DownloadedMascotPack& pack = second.content->pack;
  ASSERT_EQ(pack.looks.size(), 2u);
  EXPECT_EQ(pack.looks[0].id, "snow-2026");
  EXPECT_FALSE(pack.looks[0].icon.empty());
  EXPECT_EQ(pack.replace.at("d"), "plain-blue");
  // Rotation: key list 2 (by the backup root) names sign-b only; pack 3 is signed by sign-b. Pack 2 is revoked.
  ASSERT_EQ(RunCommand(Tool("keylist --root-key \"" + key("backup.pem") + "\" --keys \"" + key("keys-b.json") +
                            "\" --previous \"" + key("keys1.json") + "\" --previous-root-public \"" + key("root.pub") +
                            "\" --out \"" + key("keys2.json") + "\"") +
                       " > " + std::string(kNullDevice)),
            0);
  ASSERT_EQ(RunCommand(Tool("build --src \"" + sample + "\" --key \"" + key("sign-b.pem") +
                            "\" --key-id sign-b --previous \"" + key("pack2.json") + "\" --previous-public-key \"" +
                            key("sign-a.pub") + "\" --out \"" + key("pack3.json") + "\"") +
                       " > " + std::string(kNullDevice)),
            0);
  const MascotKeyListRead list2 = ReadMascotKeyList(ReadWhole(dir_ / "keys2.json"), roots, 1);
  ASSERT_TRUE(list2.list) << list2.detail;
  EXPECT_EQ(list2.list->list_version, 2);
  EXPECT_EQ(ReadMascotKeyList(ReadWhole(dir_ / "keys1.json"), roots, 2).refusal, MascotPackRefusal::Older);
  check = CheckWith(list2.list);
  const MascotPackRead third = ReadMascotPackFile(ReadWhole(dir_ / "pack3.json"), check);
  ASSERT_TRUE(third.content) << third.detail;
  EXPECT_EQ(third.version, 3);
  EXPECT_EQ(ReadMascotPackFile(ReadWhole(dir_ / "pack2.json"), check).refusal, MascotPackRefusal::Unsigned)
      << "sign-a is out of the newer list: revoked";
  EXPECT_EQ(ReadMascotKeyList(ReadWhole(dir_ / "keys2.json"), {Root().public_b64}, 0).refusal,
            MascotPackRefusal::Unsigned)
      << "roots this test did not make refuse it";
  // A manifest breaking a rule is never signed, and the message names the look and the file to fix.
  fs::create_directories(dir_ / "bad");
  for (const char* name : {"body.svg", "eyes.svg", "icon.svg", "manifest.json"}) {
    fs::copy_file(fs::path(sample) / name, dir_ / "bad" / name);
  }
  {
    std::ofstream rcss(dir_ / "bad" / "look.rcss");
    rcss << ".ai-dot--pack-snow-2026 .ai-dot-eyes-front { transform: scale(40); }";
  }
  const std::string errors = key("errors.txt");
  EXPECT_EQ(RunCommand(Tool("build --src \"" + (dir_ / "bad").string() + "\" --key \"" + key("sign-a.pem") +
                            "\" --key-id sign-a --first --out \"" + key("bad.json") + "\"") +
                       " 2> \"" + errors + "\""),
            1);
  EXPECT_FALSE(fs::exists(dir_ / "bad.json"));
  const std::string message = ReadWhole(errors);
  EXPECT_NE(message.find("look 'snow-2026', look.rcss: a scale outside 0.5-1.5"), std::string::npos) << message;
  {
    std::ofstream eyes(dir_ / "bad" / "eyes.svg", std::ios::trunc);
    eyes << R"~(<svg><image href="https://example.com/x.png"/></svg>)~";
    std::ofstream rcss(dir_ / "bad" / "look.rcss", std::ios::trunc);
  }
  EXPECT_EQ(RunCommand(Tool("preview --src \"" + (dir_ / "bad").string() + "\" --out \"" + key("p.json") + "\"") +
                       " 2> \"" + errors + "\""),
            1);
  EXPECT_NE(ReadWhole(errors).find("look 'snow-2026', layer 1 (eyes.svg): a picture with <image"), std::string::npos)
      << ReadWhole(errors);
}

TEST_F(MascotPackDiskTest, ThePackingToolsPreviewFileNeedsNoKeyAndIsWhatThePreviewReads) {
  if (std::string(PP_MASCOT_PACK_CHECK).empty() || PythonCommand().empty()) {
    GTEST_SKIP() << "no python3 or no pp_mascot_pack_check on this platform";
  }
  const std::string sample = std::string(PP_SOURCE_DIR) + "/src/gui/tests/data/mascot_pack_sample";
  const std::string out = (dir_ / "preview.json").string();
  ASSERT_EQ(
      RunCommand(Tool("preview --src \"" + sample + "\" --out \"" + out + "\"") + " > " + std::string(kNullDevice)), 0);
  EXPECT_EQ(ReadMascotPackFile(ReadWhole(out), CheckWith()).refusal, MascotPackRefusal::Malformed)
      << "never a pack the app would take from the network: no key id, no signature";
  MascotPackCheck check;
  const MascotPackRead read = ReadMascotPackPayload(MascotPackPreviewPayload(ReadWhole(out)), check);
  ASSERT_TRUE(read.content) << read.detail;
  EXPECT_EQ(read.content->pack.looks.size(), 2u);
}

// --- The local preview (test builds only) -------------------------------------------------------------------------

TEST(MascotPackPreviewTest, OnlyBuildsThatHonourTheDateOverrideHonourThePreview) {
  EXPECT_EQ(MascotPackPreviewPath("/x/p.json", /*dev_build=*/false, "", ""), "") << "a release build: never";
  EXPECT_EQ(MascotPackPreviewPath("/x/p.json", true, "", ""), "/x/p.json");
  EXPECT_EQ(MascotPackPreviewPath("/x/p.json", false, "2026-12-21", ""), "/x/p.json") << "a test build";
  EXPECT_EQ(MascotPackPreviewPath("", false, "", "/baked.json"), "/baked.json");
  EXPECT_EQ(MascotPackPreviewPath("/x/p.json", false, "", "/baked.json"), "/x/p.json") << "the config key wins";
  EXPECT_EQ(MascotPackPreviewPath("", true, "", ""), "");
}

class MascotPackPreviewDiskTest : public MascotPackDiskTest {
protected:
  void TearDown() override {
    SetActiveMascotPack(nullptr);
    MascotPackDiskTest::TearDown();
  }
};

TEST_F(MascotPackPreviewDiskTest, APreviewFileIsAppliedAtOnceWithoutAKeyAndWithEveryOtherRule) {
  const std::string payload =
      Payload(1, {{.id = "blue"}}, R"~(,"schedule":[{"look":"blue","from":"2026-12-27","to":"2026-12-31"}])~");
  {
    std::ofstream file(dir_ / "preview.json");
    file << "{\"format_version\":1,\"payload_b64\":" << Quote(Base64Encode(ByteVector(payload.begin(), payload.end())))
         << ",\"preview\":true}";
  }
  MascotPackController controller;
  MascotPackController::Ports ports;
  ports.data_dir = dir_.string();
  ports.fetch = [](const MascotPackRequest&) {
    ADD_FAILURE() << "a preview never fetches";
    return MascotPackFetch{};
  };
  ASSERT_TRUE(controller.StartPreview(ports, (dir_ / "preview.json").string()));
  EXPECT_EQ(LookForDate(2026, 12, 28), "blue") << "with the date override, the new look shows on its days";
  EXPECT_EQ(LookOrDefault("blue").files_dir, (dir_ / "mascot-preview").generic_string());
  EXPECT_TRUE(fs::exists(dir_ / "mascot-preview" / "0-0.svg"));
  EXPECT_FALSE(fs::exists(dir_ / "mascot")) << "the real cache is not touched";
  EXPECT_FALSE(controller.FetchAsync());
  // A preview breaking a rule is refused like any pack.
  SetActiveMascotPack(nullptr);
  {
    const std::string bad = Payload(1, {{.id = "blue", .rcss = ".ai-dot--pack-blue ~ .x { opacity: 0; }"}});
    std::ofstream file(dir_ / "bad.json");
    file << bad;
  }
  MascotPackController refusing;
  EXPECT_FALSE(refusing.StartPreview(ports, (dir_ / "bad.json").string()));
  EXPECT_EQ(&ActiveMascotPack(), &BuiltInMascotPack());
  // No data folder: refused (nothing is written to a relative path).
  ports.data_dir.clear();
  MascotPackController no_folder;
  EXPECT_FALSE(no_folder.StartPreview(ports, (dir_ / "preview.json").string()));
  ports.data_dir = "relative/dir";
  MascotPackController relative;
  EXPECT_FALSE(relative.StartPreview(ports, (dir_ / "preview.json").string()));
  EXPECT_FALSE(fs::exists("relative"));
}

} // namespace
} // namespace pbr
