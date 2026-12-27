# SPDX-License-Identifier: GPL-3.0-or-later
"""Compile the shipped profile database into immutable ISO-ordered ranges."""

import json
import sys


def triple(values):
    return "{" + ",".join(f"{x:.9e}f" for x in values) + "}"


with open(sys.argv[1], encoding="utf-8") as data:
    makers = json.load(data)["noiseprofiles"]

with open(sys.argv[2], "w", encoding="utf-8") as out:
    cameras = []
    start = 0
    print("static constexpr noise_measurement measurements[]{", file=out)
    for maker in makers:
        for model in maker["models"]:
            profiles = [p for p in model["profiles"] if not p.get("skip")]
            if not profiles:
                continue
            cameras.append((maker["maker"], model["model"], start, len(profiles)))
            start += len(profiles)
            # the reference prepends before sorting by ISO, including ties
            for p in sorted(reversed(profiles), key=lambda entry: entry["iso"]):
                if not p["a"][1] > 0:
                    raise ValueError(p["name"])
                print("{%s,%d,{%s,%s}}," % (json.dumps(p["name"]), p["iso"],
                                             triple(p["a"]), triple(p["b"])), file=out)
    print("};\nstatic constexpr camera cameras[]{", file=out)
    for maker, model, start, count in cameras:
        print("{%s,%s,{measurements+%d,%d}}," %
              (json.dumps(maker), json.dumps(model), start, count), file=out)
    print("};", file=out)
