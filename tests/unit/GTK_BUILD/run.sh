#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
home=$(mktemp -d)
trap 'rm -rf -- "$home"' EXIT
export HOME="$home" XDG_RUNTIME_DIR="$home/run" TMPDIR="$home/tmp"
export XDG_CONFIG_HOME="$home/config" XDG_CACHE_HOME="$home/cache"
export XDG_DATA_HOME="$home/data" XDG_STATE_HOME="$home/state"
mkdir -m 700 "$XDG_RUNTIME_DIR" "$TMPDIR"
export GDK_DEBUG=no-portals GDK_DISABLE=gl,vulkan GDK_BACKEND=x11 GSK_RENDERER=cairo
export G_DEBUG=fatal-warnings GTK_A11Y=test
export GSETTINGS_BACKEND=memory
export DBUS_SYSTEM_BUS_ADDRESS="unix:path=$home/none"

# let Xvfb allocate the display atomically when CTest runs in parallel
dbus-run-session -- xvfb-run -d -w 0 -s "-screen 0 ${DT_TEST_SCREEN:-1280x960}x24" "$@"
