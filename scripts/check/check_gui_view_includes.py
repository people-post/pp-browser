#!/usr/bin/env python3
"""pp_gui_view stays free of the feature layer (docs/architecture/SRC_LAYOUT.md, "The view library").

Reads the sources of `pp_gui_view` (PP_GUI_VIEW_SOURCES in src/gui/CMakeLists.txt) and the tests in
src/gui/tests/view/, follows their `#include` closure through src/gui/ and src/lib/ui/ (quotes and angle
brackets), and fails when the closure reaches lib/ (other than lib/ui/), domain/, feature/, mesh/ or amp/
(crypto and sqlite headers count too), printing the include chain.

A view file that now needs the lower layers does not belong in pp_gui_view: move it from PP_GUI_VIEW_SOURCES
back to pp_gui in src/gui/CMakeLists.txt, and move the view tests that need it back from src/gui/tests/view/
to src/gui/tests/ (git mv).
"""
import glob
import os
import re
import sys

ROOT = os.path.realpath(os.path.join(os.path.dirname(__file__), "..", ".."))
SRC_ROOTS = [os.path.join(ROOT, "src")] + sorted(glob.glob(os.path.join(ROOT, "capabilities", "*", "src")))
GUI = os.path.join(ROOT, "src", "gui") + os.sep
UI = os.path.join(ROOT, "src", "lib", "ui") + os.sep
INCLUDE = re.compile(r'^\s*#\s*include\s+["<]([^">]+)[">]', re.M)
HEAVY_PREFIXES = ("lib/", "domain/", "feature/", "mesh/", "amp/")


def resolve(inc, frm):
    cand = os.path.join(os.path.dirname(frm), inc)
    if os.path.exists(cand):
        return os.path.realpath(cand)
    for r in SRC_ROOTS:
        cand = os.path.join(r, inc)
        if os.path.exists(cand):
            return os.path.realpath(cand)
    return None


def rel(path):
    for r in SRC_ROOTS:
        if path.startswith(r + os.sep):
            return path[len(r) + 1:]
    return os.path.relpath(path, ROOT)


def in_tree(path):
    return path.startswith(GUI) or path.startswith(UI)


def is_heavy(name):
    if name.startswith("lib/ui/"):
        return False
    return name.startswith(HEAVY_PREFIXES) or re.match(r"(crypto|sqlite)", name, re.I) is not None


def view_sources():
    text = open(os.path.join(ROOT, "src", "gui", "CMakeLists.txt")).read()
    m = re.search(r"set\(PP_GUI_VIEW_SOURCES\s*(.*?)\)", text, re.S)
    if not m:
        sys.exit("check_gui_view_includes: PP_GUI_VIEW_SOURCES not found in src/gui/CMakeLists.txt")
    names = [ln.split("#")[0].strip() for ln in m.group(1).splitlines()]
    return [os.path.join(ROOT, "src", "gui", n) for n in names if n]


def main():
    roots = view_sources() + sorted(glob.glob(os.path.join(ROOT, "src", "gui", "tests", "view", "*_test.cpp")))
    bad = []
    done = {}  # file -> first chain to reach it
    for start in roots:
        if not os.path.exists(start):
            bad.append(f"{rel(start)}: listed but not on disk")
            continue
        stack = [(os.path.realpath(start), [rel(os.path.realpath(start))])]
        while stack:
            f, chain = stack.pop()
            if f in done:
                continue
            done[f] = chain
            for inc in INCLUDE.findall(open(f, errors="ignore").read()):
                res = resolve(inc, f)
                name = rel(res) if res else inc
                if is_heavy(name):
                    bad.append(" -> ".join(chain + [name]))
                elif res and in_tree(res):
                    stack.append((res, chain + [rel(res)]))
    if bad:
        print("gui_view_includes: the pp_gui_view closure reaches a lower layer:")
        for b in sorted(set(bad)):
            print("  " + b)
        print("Fix: move the first file of each chain from PP_GUI_VIEW_SOURCES (src/gui/CMakeLists.txt) back to "
              "pp_gui, and `git mv` the view tests that need it from src/gui/tests/view/ to src/gui/tests/.")
        return 1
    print(f"gui_view_includes: ok ({len(roots)} roots, {len(done)} files in the closure)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
