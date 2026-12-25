#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run clang-tidy with the repository's .clang-tidy on a configured build.

  tools/tidy.py                     everything
  tools/tidy.py src/ops src/ir/edit.h
  tools/tidy.py --diff HEAD         only the lines changed since that revision
  tools/tidy.py src/ui -- --checks=-*,bugprone-unchecked-optional-access

A header is read through one source that includes it. The build has to be made
once, because sources include generated headers. Findings give exit status 1.
"""

import argparse
import json
import os
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SOURCES, HEADERS = (".cc", ".c"), (".h", ".hpp")


def default_jobs():
    memory = int(re.search(r"MemAvailable:\s+(\d+)", Path("/proc/meminfo").read_text())[1]) >> 20
    return max(1, min(os.cpu_count() or 1, memory // 2))  # up to 2 GB for each


def changed_lines(revision):
    """The added or changed line ranges of each file, new files included."""
    subprocess.run(["git", "rev-parse", "--verify", "--quiet", f"{revision}^{{commit}}"], cwd=ROOT, check=True,
                   stdout=subprocess.DEVNULL)
    lines, name = {}, None
    diff = subprocess.run(["git", "diff", "-U0", "--no-color", "--no-ext-diff", "--src-prefix=a/", "--dst-prefix=b/",
                           revision, "--"], cwd=ROOT, check=True, capture_output=True, text=True, errors="replace").stdout
    for line in diff.splitlines():
        if line.startswith("+++ "):
            name = line[6:] if line.startswith("+++ b/") else None
        elif name and (hunk := re.match(r"@@ -\S+ \+(\d+)(?:,(\d+))? @@", line)):
            first, count = int(hunk[1]), int(hunk[2] or 1)
            if count:
                lines.setdefault(ROOT / name, []).append([first, first + count - 1])
    new = subprocess.run(["git", "ls-files", "--others", "--exclude-standard"], cwd=ROOT, check=True,
                         capture_output=True, text=True).stdout
    lines.update({ROOT / name: None for name in new.splitlines()})
    return lines


def included(source):
    """The first-party files that a source includes, directly or not."""
    seen, queue = set(), [source]
    while queue:
        path = queue.pop()
        for name in re.findall(r'^\s*#\s*include\s+"([^"]+)"', path.read_text(errors="replace"), re.M):
            for base in (path.parent, ROOT / "src", ROOT):
                found = Path(os.path.normpath(base / name))
                if found.is_file():
                    if found not in seen:
                        seen.add(found)
                        queue.append(found)
                    break
    return seen


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("paths", nargs="*", type=Path, help="files or directories, by default src and tests")
    parser.add_argument("--diff", metavar="REVISION", help="only lines changed since REVISION, committed or not")
    parser.add_argument("-p", "--build", type=Path, default=ROOT / "build/tidy", help="build directory (build/tidy)")
    parser.add_argument("-j", "--jobs", type=int, default=default_jobs(), help="by default as many as fit in free memory")
    own, extra = sys.argv[1:], []
    if "--" in own:
        own, extra = own[:own.index("--")], own[own.index("--") + 1:]
    args = parser.parse_args(own)

    database = args.build / "compile_commands.json"
    if not database.is_file():
        parser.error(f"{database} is missing, configure with a preset first")
    units = {Path(os.path.normpath(Path(e["directory"]) / e["file"])) for e in json.loads(database.read_text())}
    units = {u for u in units if u.is_relative_to(ROOT) and not u.is_relative_to(ROOT / "src/external")
             and not u.is_relative_to(args.build.resolve()) and u.suffix in SOURCES}

    places = [p.resolve() for p in args.paths] or [ROOT / "src", ROOT / "tests"]
    for place in places:
        if not place.exists():
            parser.error(f"no such file or directory: {place}")
    wanted = lambda path: any(path.is_relative_to(p) for p in places)
    if args.diff:
        lines = {p: r for p, r in changed_lines(args.diff).items() if wanted(p) and p.suffix in SOURCES + HEADERS and p.is_file()}
        files = set(lines)
    else:
        lines = {}
        files = {u for u in units if wanted(u)} | {p for p in places if p.is_file()}
    if args.diff or args.paths:  # a source also reports on headers that were not asked for
        shown = files | {h for p in places if p.is_dir() for h in p.rglob("*") if h.suffix in HEADERS and not args.diff}
        extra.append("--line-filter=" + json.dumps([{"name": str(p), **({"lines": lines[p]} if lines.get(p) else {})}
                                                    for p in sorted(shown)]))

    files = {f for f in files if not f.is_relative_to(ROOT / "src/external")}
    selected, headers = files & units, {f for f in files if f.suffix in HEADERS}
    unknown = files - units - headers
    if headers:
        reach = {u: included(u) & headers for u in units}
        headers -= set().union(*(reach[u] for u in selected))
        # sources that reach most of the remaining headers first
        while headers and (best := max(sorted(units), key=lambda u: len(reach[u] & headers))) and reach[best] & headers:
            selected.add(best)
            headers -= reach[best]
    for path in sorted(unknown | headers):
        print(f"not in this build: {path.relative_to(ROOT)}", file=sys.stderr)

    def check(unit):
        return unit, subprocess.run(["clang-tidy", "-p", args.build, "--quiet", "--warnings-as-errors=*", *extra, unit],
                                    capture_output=True, text=True)

    failed, printed = 0, set()
    with ThreadPoolExecutor(max(1, args.jobs)) as pool:
        for unit, run in pool.map(check, sorted(selected)):
            failed += run.returncode != 0
            if run.returncode and run.stdout not in printed:
                printed.add(run.stdout)
                print(run.stdout.strip() or run.stderr.strip() or f"{unit}: clang-tidy failed", flush=True)
    print(f"{len(selected)} sources, {failed} with findings", file=sys.stderr)
    return 1 if failed or unknown or headers else 0


if __name__ == "__main__":
    sys.exit(main())
