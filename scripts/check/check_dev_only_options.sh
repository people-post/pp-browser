#!/usr/bin/env bash
# Options for local developer builds only must never be set by what builds a package other people install. Today: the
# CMake option below makes Screen protection start off (P012, projects/privacy/DECISIONS.md). A package that sets it
# would ship with the protection off for every new profile. Only a developer's own install script may pass it, and
# those scripts are not in this repository.
#
# Fails when the name appears in a build entry point: .github/, the whole scripts/ tree (except this script),
# android/ (*.gradle, *.kts, *.properties), CMakePresets.json / CMakeUserPresets.json, packaging/ and ios/ (whichever
# of them exist). The option's own definition (CMakeLists.txt, src/) and the docs may name it. Plain grep; no CMake run.
#
# This is NOT run by CI yet (nothing under .github/ calls it); run it by hand before a release. It has a self-test.
#
#   check_dev_only_options.sh [--root <dir>]   check the tree (or the tree rooted at <dir>, e.g. a scratch tree)
#   check_dev_only_options.sh --self-test      plant the name in each kind of place in a fresh scratch tree under
#                                              <repo>/build/ and check that the check fails there and passes when clean
#                                              (the scratch trees are left behind: delete them by hand)
set -euo pipefail

self="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/$(basename "${BASH_SOURCE[0]}")"
repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"

OPTIONS=(PP_BROWSER_DEV_SCREEN_PROTECTION_OFF)
# place|grep --include globs (empty: every file)
PLACES=(
  ".github|"
  "scripts|"
  "android|*.gradle *.kts *.properties"
  "CMakePresets.json|"
  "CMakeUserPresets.json|"
  "packaging|"
  "ios|"
)

if [[ "${1:-}" == "--self-test" ]]; then
  mkdir -p "${repo}/build"
  scratch="$(mktemp -d "${repo}/build/dev-only-options-selftest.XXXXXX")"
  option="${OPTIONS[0]}"
  bad=0
  expect() { # expect <fail|ok> <label> <dir>
    local want="$1" label="$2" dir="$3" got="ok"
    "${self}" --root "${dir}" >/dev/null 2>&1 || got="fail"
    if [[ "${got}" == "${want}" ]]; then
      echo "pass: ${label} -> ${got}"
    else
      echo "SELF-TEST FAILED: ${label}: wanted ${want}, got ${got}"
      bad=1
    fi
  }
  clean="${scratch}/clean"
  mkdir -p "${clean}/scripts/platform" "${clean}/docs" "${clean}/android/app"
  echo "# nothing here" >"${clean}/scripts/platform/release.sh"
  echo "option(${option} \"developer only\" OFF)" >"${clean}/CMakeLists.txt"
  echo "mentions ${option}" >"${clean}/docs/BUILD.md"
  echo "android { }" >"${clean}/android/app/build.gradle"
  expect ok "clean tree (definition and docs name it)" "${clean}"
  for planted in .github/workflows/ci.yml scripts/platform/release.sh scripts/dev/install.sh android/app/build.gradle \
    android/gradle.properties CMakePresets.json CMakeUserPresets.json packaging/ios/build.sh packaging/macos/pkg.sh ios/build.sh; do
    tree="${scratch}/${planted//\//_}"
    mkdir -p "${tree}/$(dirname "${planted}")"
    echo "cmake -D${option}=ON" >"${tree}/${planted}"
    expect fail "name in ${planted}" "${tree}"
  done
  exit "${bad}"
fi

root="${repo}"
if [[ "${1:-}" == "--root" ]]; then
  root="$(cd "${2:?--root needs a directory}" && pwd)"
fi

fail=0
for option in "${OPTIONS[@]}"; do
  for entry in "${PLACES[@]}"; do
    place="${entry%%|*}"
    globs="${entry#*|}"
    [[ -e "${root}/${place}" ]] || continue
    args=(-rn -F --exclude="$(basename "${self}")")
    for glob in ${globs}; do
      args+=("--include=${glob}")
    done
    if hits="$(grep "${args[@]}" -- "${option}" "${root}/${place}" 2>/dev/null)"; then
      echo "FAIL: ${option} is a local-developer-only option but appears in ${place}:"
      echo "${hits}"
      fail=1
    fi
  done
done

if [[ "${fail}" -eq 0 ]]; then
  echo "ok: no developer-only option in .github, scripts, android, the CMake presets, packaging or ios"
fi
exit "${fail}"
