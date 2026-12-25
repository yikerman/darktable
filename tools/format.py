#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Format C++ with the repository's .clang-format.

  tools/format.py                   the lines changed since HEAD, staged or not
  tools/format.py --diff master     the lines changed since that revision
  tools/format.py src tests         whole files
  tools/format.py --check ...       change nothing, exit status 1 if something would change
"""

import argparse
import subprocess
import sys
from pathlib import Path

from tidy import HEADERS, ROOT, SOURCES, changed_lines


def formatted(path, text, ranges):
    lines = [f"--lines={first}:{last}" for first, last in ranges or ()]
    for _ in range(4):
        before, text = text, subprocess.run(["clang-format", f"--assume-filename={path}", *lines], input=text,
                                            check=True, capture_output=True).stdout
        # a long comment behind a macro settles only in the second pass
        if lines or text == before:
            break
    return text


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("paths", nargs="*", type=Path, help="files or directories to format as a whole")
    parser.add_argument("--diff", metavar="REVISION", default="HEAD", help="without paths, the lines changed since it")
    parser.add_argument("--check", action="store_true", help="only report")
    args = parser.parse_args()

    if args.paths:
        places = [p.resolve() for p in args.paths]
        for place in places:
            if not place.exists():
                parser.error(f"no such file or directory: {place}")
        known = subprocess.run(["git", "ls-files", "-z", "--cached", "--others", "--exclude-standard"], cwd=ROOT,
                               check=True, capture_output=True, text=True).stdout
        files = {ROOT / f: None for f in known.split("\0") if f and any((ROOT / f).is_relative_to(p) for p in places)}
    else:
        files = changed_lines(args.diff)
    files = {p: r for p, r in files.items() if p.suffix in SOURCES + HEADERS and p.is_file()
             and not p.is_relative_to(ROOT / "src/external")}

    wrong = 0
    for path, ranges in sorted(files.items()):
        before = path.read_bytes()
        after = formatted(path, before, ranges)
        if after != before:
            wrong += 1
            print(path.relative_to(ROOT))
            if not args.check:
                path.write_bytes(after)
    print(f"{len(files)} files, {wrong} {'to format' if args.check else 'formatted'}", file=sys.stderr)
    return int(args.check and wrong > 0)


if __name__ == "__main__":
    sys.exit(main())
