#!/bin/bash
# Start (or cleanly restart) the sophon-weston DRM session. Run as root.
# Kills any existing weston first, stops the SophUI HDMI demo if it holds the
# DRM card, then starts a fresh detached session logging to /var/log/weston.log.
if [ "$(id -u)" != 0 ]; then
    echo "run with: sudo $(basename "$0")" >&2
    exit 1
fi

# SophUI demo service grabs /dev/dri/card0 at boot; weston cannot be DRM
# master while it runs. Stop it (it stays stopped until next boot).
if systemctl is-active --quiet SophonHDMI.service 2>/dev/null; then
    systemctl stop SophonHDMI.service
    sleep 1
fi

pkill -9 -x weston 2>/dev/null
sleep 1

WESTON_HOME=$(dirname "$(dirname "$(readlink -f "$0")")")
export XDG_RUNTIME_DIR=/run/user/0
export XDG_CONFIG_DIRS="$WESTON_HOME/share:${XDG_CONFIG_DIRS:-}"
mkdir -p "$XDG_RUNTIME_DIR" && chmod 700 "$XDG_RUNTIME_DIR"
# remove stale wayland sockets/locks left by the previous session
rm -f "$XDG_RUNTIME_DIR"/wayland-* 2>/dev/null

nohup env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET \
    "$WESTON_HOME/bin/weston" --backend=drm-backend.so --idle-time=0 \
    > /var/log/weston.log 2>&1 &
echo "WESTON_PID=$!"
disown
