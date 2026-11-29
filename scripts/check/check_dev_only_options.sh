#!/usr/bin/env bash
# Options for local developer builds only must never be set by what builds a package other people install. Today: the
# CMake option below makes Screen protection start off (P012, projects/privacy/DECISIONS.md). A package that sets it
# would ship with the protection off for every new profile. Only a developer's own install script may pass it, and
# those scripts are not in this repository.
#
# Fails when the name appears in the CI workflows, in scripts/platform/ (the iOS / macOS release scripts) or in the
# Android Gradle file. Plain grep; no CMake run.
#
#   check_dev_only_options.sh [--root <dir>]   check the tree (or the tree rooted at <dir>; the self-test uses it)
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
if [[ "${1:-}" == "--root" ]]; then
  root="$(cd "${2:?--root needs a directory}" && pwd)"
fi

OPTIONS=(PP_BROWSER_DEV_SCREEN_PROTECTION_OFF)
PLACES=(.github/workflows scripts/platform android/app/build.gradle)

fail=0
for option in "${OPTIONS[@]}"; do
  for place in "${PLACES[@]}"; do
    [[ -e "${root}/${place}" ]] || continue
    if hits="$(grep -rn -F -- "${option}" "${root}/${place}" 2>/dev/null)"; then
      echo "FAIL: ${option} is a local-developer-only option but appears in ${place}:"
      echo "${hits}"
      fail=1
    fi
  done
done

if [[ "${fail}" -eq 0 ]]; then
  echo "ok: no developer-only option in the CI workflows, scripts/platform or android/app/build.gradle"
fi
exit "${fail}"
