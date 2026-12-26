#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# open.sh DARKTABLE IMAGE: opens the image the way a file manager does
set -eu
mkdir "$HOME/a folder"
cp "$2" "$HOME/a folder/50% gray.png"
catalog="$HOME/catalog.db"
"$1" --conf ui/welcomed=1 --catalog "$catalog" "file://$HOME/a%20folder/50%25%20gray.png" &
pid=$!
window=$(timeout 5 xdotool search --sync --onlyvisible --name "^darktable$")
tries=0
until cat "$catalog"* | grep -aq "a folder/50% gray.png"; do
  tries=$((tries + 1))
  test "$tries" -lt 50
  sleep .1
done
xdotool windowfocus --sync "$window" key l keydown Ctrl keydown w sleep .2
xdotool getwindowname "$window" | grep -qx darktable
xdotool keyup w keyup Ctrl key ctrl+q
wait "$pid"
status=0
"$1" --catalog "$catalog" https://example.org/remote.png 2> /dev/null || status=$?
test "$status" = 2
