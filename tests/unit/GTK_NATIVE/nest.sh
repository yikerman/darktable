#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# nest.sh TEST: runs it in a headless KWin of its own with two monitors, the
# second one at a scale of 1.5. nothing reaches the session it is started from.
set -eu
command -v kwin_wayland kscreen-doctor Xwayland > /dev/null || exit 77
home=$(mktemp -d)
trap 'rm -rf -- "$home"' EXIT
unset DISPLAY WAYLAND_DISPLAY XAUTHORITY DBUS_SESSION_BUS_ADDRESS
export HOME="$home" XDG_RUNTIME_DIR="$home/run" TMPDIR="$home/tmp"
export XDG_CONFIG_HOME="$home/config" XDG_CACHE_HOME="$home/cache"
export XDG_DATA_HOME="$home/data" XDG_STATE_HOME="$home/state"
mkdir -m 700 "$XDG_RUNTIME_DIR" "$TMPDIR"
# no colord, logind or portal either
export DBUS_SYSTEM_BUS_ADDRESS="unix:path=$home/none"
cat > "$home/bus.conf" <<X
<busconfig><type>session</type><listen>unix:dir=$XDG_RUNTIME_DIR</listen><auth>EXTERNAL</auth>
<policy context="default"><allow send_destination="*"/><allow receive_sender="*"/><allow own="*"/></policy></busconfig>
X
export KWIN_SCREENSHOT_NO_PERMISSION_CHECKS=1 QT_LOGGING_RULES="*=false"
# software rendering makes the codes independent of the GPU and its driver
export LIBGL_ALWAYS_SOFTWARE=1 __EGL_VENDOR_LIBRARY_FILENAMES=/usr/share/glvnd/egl_vendor.d/50_mesa.json
export GDK_DEBUG=no-portals GTK_A11Y=test GSETTINGS_BACKEND=memory G_DEBUG=fatal-warnings

cat > "$home/client" <<X
#!/bin/sh
kscreen-doctor output.Virtual-1.scale.1.5 > /dev/null 2>&1
"$1"
echo \$? > "$home/status"
X
chmod +x "$home/client"
timeout 60 dbus-run-session --config-file="$home/bus.conf" -- kwin_wayland --virtual --xwayland --output-count 2 \
  --socket nested --no-lockscreen --no-global-shortcuts --no-kactivities \
  --exit-with-session "$home/client" 2> "$home/log" || true
test -s "$home/status" || { cat "$home/log" >&2; exit 1; }
status=$(cat "$home/status")
test "$status" = 0 || grep -v "^[> ]\|xkbcomp\|XKEYBOARD" "$home/log" >&2 || true
exit "$status"
