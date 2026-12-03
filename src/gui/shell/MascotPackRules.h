#pragma once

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
 *   keywords or 0–100%; animation names `pack-<look_id>-…`.
 */
std::string CheckLookRcss(std::string_view rcss, std::string_view look_id);

/**
 * An SVG picture: one well-formed `<svg>` element (an XML declaration and comments may come first), no DOCTYPE or
 * entities, no script, style, image, foreignObject or link elements, no event attributes, and no reference that leaves
 * the picture: `href` / `xlink:href` and `url(` only to `#id` inside it.
 */
std::string CheckMascotSvg(std::string_view svg);

} // namespace pbr
