#!/usr/bin/env bash
# pp_node_root <this tree's root> [build dir]: the pp-node checkout this tree builds pp-node from (cmake/PpNode.cmake;
# people-post/pp-node, capability-repos CR027). The labs take pp-node's packaging, compose files and node scripts
# from there, so they run the node this tree compiled. PP_NODE_ROOT wins; else the build tree's (its
# PP_NODE_SOURCE_DIR, its sibling mode's ../pp-node, or the pin fetched into _deps); else a pp-node beside this
# checkout. Source it; it prints the folder, or fails saying where it looked.
pp_node_root() {
  local root="$1" build="${2:-$1/build}" dir="" siblings=""
  if [[ -n "${PP_NODE_ROOT:-}" ]]; then
    dir="${PP_NODE_ROOT}"
  elif [[ -f "${build}/CMakeCache.txt" ]]; then
    dir="$(sed -n 's/^PP_NODE_SOURCE_DIR:PATH=\(..*\)$/\1/p' "${build}/CMakeCache.txt" | head -1)"
    siblings="$(sed -n 's/^PP_SIBLINGS_DIR:PATH=\(..*\)$/\1/p' "${build}/CMakeCache.txt" | head -1)"
    if [[ -z "${dir}" && -n "${siblings}" && -d "${root}/${siblings}/pp-node" ]]; then
      dir="$(cd "${root}/${siblings}/pp-node" && pwd)"
    fi
    if [[ -z "${dir}" && -d "${build}/_deps/pp_node-src" ]]; then
      dir="${build}/_deps/pp_node-src"
    fi
  fi
  if [[ -z "${dir}" && -d "${root}/../pp-node/packaging/pp-node" ]]; then
    dir="$(cd "${root}/../pp-node" && pwd)"
  fi
  if [[ -z "${dir}" || ! -d "${dir}/packaging/pp-node" ]]; then
    echo "error: no pp-node checkout: set PP_NODE_ROOT, or configure ${build} (it fetches pp-node's pin)" >&2
    return 1
  fi
  echo "${dir}"
}
