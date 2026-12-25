# SPDX-License-Identifier: GPL-3.0-or-later
"""Check every #include in src/ against the layers in cmake/layers.cmake.

First it plants one violation of each kind in a tree of its own, for the
includes and for the CMake check, and expects both to report it.
"""

import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

INCLUDE = re.compile(r'^\s*#\s*include\s*(["<])([^">]+)[">]', re.M)
GENERATED = re.compile(r"dt_hl_\w+\.h|kernels/\w+\.h")
TOOLKIT = re.compile(r"(gtk|gdk|gsk|gdk-pixbuf|adwaita)(/|\.h)")


class Rules:
    def __init__(self, uses, panel, exceptions):
        self.uses = {layer: set(filter(None, lower.split(","))) for layer, lower in (u.split(":") for u in uses)}
        self.panel = re.compile(panel)
        self.exceptions = {tuple(e.split(":")) for e in exceptions}

    def layer(self, path):
        first = path.split("/")[0]
        return "ui" if self.panel.search(path) else first if first in self.uses else None


def violations(root, rules):
    files = {}
    for path in sorted(root.rglob("*")):
        name = path.relative_to(root).as_posix()
        # the code of others, and a submodule with test images
        if path.suffix in (".cc", ".c", ".h", ".hpp", ".inc") and not name.startswith(("external/", "tests/")):
            files[name] = INCLUDE.findall(path.read_text(errors="replace"))

    found, used, edges, system = [], set(), {}, {}
    for name, includes in files.items():
        layer = rules.layer(name)
        if not layer:
            found.append(f"{name}: in no layer")
            continue
        edges[name], system[name] = [], set()
        for kind, target in includes:
            local = (Path(name).parent / target).as_posix()
            resolved = next((c for c in (local, target) if c in files), None) if kind == '"' else None
            if resolved:
                edges[name].append(resolved)
            elif TOOLKIT.match(target):
                system[name].add("GTK")
            elif target == "sqlite3.h":
                system[name].add("sqlite3.h")
            elif not GENERATED.fullmatch(target):
                continue
            owner = rules.layer(resolved or "kernels") if resolved or GENERATED.fullmatch(target) else layer
            if not owner or owner == layer or owner in rules.uses[layer]:
                continue
            exception = (layer, Path(resolved or target).parent.as_posix())
            if exception in rules.exceptions:
                used.add(exception)
            else:
                found.append(f"{name}: {layer} includes {target} of {owner}")

    for what, allowed in (("GTK", {"ui", "app"}), ("sqlite3.h", {"catalog"})):
        for name in edges:
            queue, seen = [(name,)], {name}
            while queue and rules.layer(name) not in allowed:
                chain = queue.pop(0)
                if what in system.get(chain[-1], ()):
                    found.append(f"{name}: {rules.layer(name)} reaches {what}" + "".join(f" through {f}" for f in chain[1:]))
                    break
                for follow in edges.get(chain[-1], ()):
                    if follow not in seen:
                        seen.add(follow)
                        queue.append((*chain, follow))
    found += [f"the exception {a}:{b} is not needed any more" for a, b in sorted(rules.exceptions - used)]
    return found


CLEAN = {
    "core/value.h": "",
    "ir/edit.h": '#include "core/value.h"\n#include "ops/sensor/settings.h"',
    "runtime/evaluate.cc": '#include "ir/edit.h"\n#include "kernels/blur.h"\n#include "ops/sensor/process.h"',
    "ops/sensor/settings.h": "",
    "ops/sensor/process.h": '#include "settings.h"',
    "ops/other/process.h": "",
    "ops/other/panel.cc": '#include "ui/panel.hpp"\n#include <gtk/gtk.h>',
    "catalog/sql.h": "#include <sqlite3.h>",
    "catalog/store.h": "",
    "session/open.cc": '#include "catalog/store.h"',
    "ui/panel.hpp": "#include <gtk/gtk.h>",
    "external/other.c": "#include <sqlite3.h>",
}
PLANTED = [
    ("core/value.h", '#include "ir/edit.h"', "core includes ir/edit.h of ir"),
    ("runtime/evaluate.cc", '#include "ops/other/process.h"', "runtime includes ops/other/process.h of ops"),
    ("catalog/store.h", '#include "dt_hl_blur_cpu.h"', "catalog includes dt_hl_blur_cpu.h of kernels"),
    ("session/open.cc", "#include <gdk/gdk.h>", "session reaches GTK"),
    ("ops/other/process.h", "#include <gtk/gtk.h>", "ops reaches GTK"),
    ("ops/other/process.h", '#include "ui/panel.hpp"', "ops includes ui/panel.hpp of ui"),
    ("ui/panel.hpp", "#include <sqlite3.h>", "ui reaches sqlite3.h"),
    ("session/open.cc", '#include "catalog/sql.h"', "session reaches sqlite3.h through catalog/sql.h"),
    ("common/old.h", "", "in no layer"),
]


def write(root, files):
    for name, text in files.items():
        (root / name).parent.mkdir(parents=True, exist_ok=True)
        (root / name).write_text(text)


def check_planted(uses, panel):
    rules = Rules(uses, panel, ["ir:ops/sensor", "runtime:ops/sensor"])
    with tempfile.TemporaryDirectory() as where:
        root = Path(where)
        write(root, CLEAN)
        assert not violations(root, rules), violations(root, rules)
        for name, line, reason in PLANTED:
            before = CLEAN.get(name)
            write(root, {name: f"{before or ''}\n{line}\n"})
            found = violations(root, rules)
            assert any(f.startswith(name) and reason in f for f in found), (name, line, found)
            write(root, {name: before}) if before is not None else (root / name).unlink()
        write(root, {"runtime/evaluate.cc": ""})
        assert violations(root, rules) == ["the exception runtime:ops/sensor is not needed any more"]


def check_configure(cmake, table):
    layers = {"core": "low", "catalog": "store", "ops/demosaic": "demosaic", "ops": "code", "runtime": "run", "ui": "top"}
    links = {
        "": None,
        "target_link_libraries(top INTERFACE low store)": None,
        "target_link_libraries(run INTERFACE demosaic)": None,
        "target_link_libraries(low INTERFACE run)": "low is in the layer core and cannot link run of runtime",
        "target_link_libraries(run INTERFACE code)": "run is in the layer runtime and cannot link code of ops",
        "target_link_libraries(store INTERFACE $<TARGET_OBJECTS:top>)": "cannot link top of ui",
        "target_link_libraries(code INTERFACE PkgConfig::GTK4)": "code is in the layer ops and cannot link GTK",
        "target_link_libraries(top INTERFACE PkgConfig::SQLITE3)": "top is in the layer ui and cannot link SQLite",
        "target_sources(low PRIVATE ${DT_SRC}/runtime/x.cc)": "src/runtime/x.cc belongs to runtime",
    }
    for link, reason in links.items():
        with tempfile.TemporaryDirectory() as where:
            root = Path(where)
            write(root, {f"src/{d}/CMakeLists.txt": f"add_library({t} INTERFACE)\n" for d, t in layers.items()})
            write(root, {"src/runtime/x.cc": "", "CMakeLists.txt": "\n".join([
                "cmake_minimum_required(VERSION 3.28)", "project(planted NONE)",
                'set(DT_SRC "${PROJECT_SOURCE_DIR}/src")', f'include("{table}")',
                "add_library(PkgConfig::GTK4 INTERFACE IMPORTED GLOBAL)",
                "add_library(PkgConfig::SQLITE3 INTERFACE IMPORTED GLOBAL)",
                "set_target_properties(PkgConfig::SQLITE3 PROPERTIES INTERFACE_LINK_LIBRARIES /lib/libsqlite3.so)",
                *(f"add_subdirectory(src/{d})" for d in layers), link, 'dt_check_layers("${PROJECT_SOURCE_DIR}")'])})
            run = subprocess.run([cmake, "-S", root, "-B", root / "build"], capture_output=True, text=True)
            said = " ".join(run.stderr.split())
            assert (run.returncode == 0) == (reason is None) and (reason or "") in said, (link, said)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("source", type=Path)
    parser.add_argument("--uses", nargs="+")
    parser.add_argument("--panel")
    parser.add_argument("--exceptions", nargs="*", default=[])
    parser.add_argument("--cmake")
    parser.add_argument("--table")
    args = parser.parse_args()
    check_planted(args.uses, args.panel)
    check_configure(args.cmake, args.table)
    found = violations(args.source, Rules(args.uses, args.panel, args.exceptions))
    print("\n".join(found))
    return bool(found)


sys.exit(main())
