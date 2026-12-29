#!/usr/bin/env bash
# LightDM owns X/PAM, Openbox supplies only window management, systemd owns GUI recovery.
set -euo pipefail
export QT_QPA_PLATFORM=xcb
if [ -x /usr/bin/pitunes-boot-splash ]; then
  /usr/bin/pitunes-boot-splash --quit 2>/dev/null || true
fi
if [[ -r /proc/cmdline ]] && grep -Fqw 'pitunes.safe-graphics=1' /proc/cmdline; then
  export PITUNES_SOFTWARE_RENDER=1
fi
xsetroot -solid '#000000' 2>/dev/null || true
xset s off s 0 0 dpms 0 0 0 -dpms s noblank 2>/dev/null || true
cursor_pid=""
if command -v unclutter-xfixes >/dev/null 2>&1; then
  unclutter-xfixes --timeout 2 --jitter 4 --start-hidden --hide-on-touch >/dev/null 2>&1 &
  cursor_pid=$!
elif command -v unclutter >/dev/null 2>&1; then
  unclutter -idle 2 -jitter 4 -root >/dev/null 2>&1 &
  cursor_pid=$!
fi
if [[ -n "${PITUNES_SOFTWARE_RENDER:-}" ]]; then
  systemctl --user import-environment DISPLAY XAUTHORITY PITUNES_SOFTWARE_RENDER
  dbus-update-activation-environment --systemd DISPLAY XAUTHORITY PITUNES_SOFTWARE_RENDER >/dev/null 2>&1 &
else
  systemctl --user import-environment DISPLAY XAUTHORITY
  dbus-update-activation-environment --systemd DISPLAY XAUTHORITY >/dev/null 2>&1 &
fi
openbox &
wm_pid=$!
trap 'systemctl --user stop pitunes-native.service; kill "${cursor_pid}" "${wm_pid}" 2>/dev/null || true' EXIT
systemctl --user start pitunes-native.service
wait "${wm_pid}"
