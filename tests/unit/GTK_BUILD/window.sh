#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
"$1" --conf ui/welcomed=1 &
pid=$!
window=$(timeout 5 xdotool search --sync --onlyvisible --name "^darktable$")
xdotool windowfocus --sync "$window" key ctrl+q
wait "$pid"
