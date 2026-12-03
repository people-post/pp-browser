#pragma once

#include <optional>
#include <set>
#include <string>
#include <string_view>

#include "common/PbrCompat.h"

namespace pbr {

/**
 * The checks a downloaded look pack's drawing and styles pass before the app uses it (docs/contracts/MASCOT_PACKS.md §
 * Validation): whatever a pack holds, at worst the mascot itself draws wrong. It
 * cannot cover, hide or take taps from the rest of the screen, and makes the app load nothing from elsewhere. Each
 * returns "" when the text passes, else why not (a rule's name and where, never the pack's own text). Pure.
 */

/** Layer classes and their groups a pack may use: the built-in looks' own (MascotPack.cpp), all `ai-dot-…`. */
const std::set<std::string>& MascotLayerClassWhitelist();

/** A layer's `classes`: space-separated, each in MascotLayerClassWhitelist. Empty passes. */
std::string CheckLayerClasses(std::string_view classes);

/**
 * A look's style rules, scoped to `.ai-dot--pack-<look_id>`:
 * - Rules and `@keyframes` only (any other at-rule refused); no strings, escapes, `!important`, `url(`.
 * - Every selector of a comma group starts `.ai-dot--pack-<look_id>` (state classes `ai-dot--<action>`,
 *   `ai-dot--shown` and `ai-dot--pack` may follow on that element), then at least one descendant (` `) or child (`>`)
 *   step made of whitelisted layer classes; no other combinator, no ids, tags, attributes or pseudo-classes.
 * - `@keyframes` names start `pack-<look_id>-`; keyframe selectors are `from`, `to` or a percentage.
 * - Properties: transform, transform-origin, opacity, visibility, animation*, transition*. Values checked: transform
 *   only rotate / scale (0.5–1.5) / translate (percent, at most 50), the same inside keyframes; transform-origin
 *   keywords or 0–100%; animation names `pack-<look_id>-…`; animations and transitions at least 100 ms long.
 * - At most 64 rules, 16 @keyframes (32 stops each) and 32 animation / transition declarations per look.
 * - No control characters but tab, line feed and carriage return.
 */
std::string CheckLookRcss(std::string_view rcss, std::string_view look_id);

/** `rcss` with each comment replaced by a space (nullopt: one is not closed): the text CheckLookRcss checks, and the
 * text a pack's rules are kept and injected as. */
std::optional<std::string> StripRcssComments(std::string_view rcss);

/**
 * An SVG picture: one well-formed `<svg>` element (an XML declaration and comments may come first), no DOCTYPE or
 * entities, no script, style, image, foreignObject, link, filter, mask or pattern elements, no event attributes, and no
 * reference that leaves the picture: `href` / `xlink:href` and `url(` only to `#id` inside it. At most 2000 elements,
 * nested at most 32 deep; at most 16 `<use>`, each of an element of the picture that holds no `<use>` (the built-in
 * reindeer use `<use href="#…">` this way).
 */
std::string CheckMascotSvg(std::string_view svg);

} // namespace pbr
