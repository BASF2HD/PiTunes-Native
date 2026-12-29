#!/usr/bin/env bash
# Install a minimal X11 session, never a browser or desktop environment.
set -euo pipefail
[[ "$(uname -s)" = Linux && "$(id -u)" = 0 ]] || { echo 'Run on the Linux image target as root.' >&2; exit 1; }
KIOSK_USER="${KIOSK_USER:-pi}"
id "${KIOSK_USER}" >/dev/null
apt-get update
DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
  xserver-xorg x11-xserver-utils xinit openbox lightdm lightdm-gtk-greeter \
  dbus-user-session fonts-dejavu-core fonts-noto-core unclutter-xfixes
for group in video input render; do
  getent group "${group}" >/dev/null && usermod -aG "${group}" "${KIOSK_USER}"
done
install -d /usr/share/xsessions /etc/lightdm/lightdm.conf.d /etc/systemd/user
user_home="$(getent passwd "${KIOSK_USER}" | cut -d: -f6)"
install -d -m 0700 -o "${KIOSK_USER}" -g "$(id -gn "${KIOSK_USER}")" "${user_home}/.config" "${user_home}/.cache"
cat >/usr/share/xsessions/pitunes-native.desktop <<'EOF'
[Desktop Entry]
Name=PiTunes Native
Type=Application
Exec=/opt/pitunes/scripts/pitunes-native-session.sh
EOF
cat >/etc/lightdm/lightdm.conf.d/50-pitunes-kiosk.conf <<EOF
[Seat:*]
autologin-user=${KIOSK_USER}
autologin-user-timeout=0
autologin-session=pitunes-native
user-session=pitunes-native
greeter-hide-users=true
xserver-command=X -s 0 -dpms
EOF
install -m 0644 /opt/pitunes/systemd/pitunes-native.service /etc/systemd/user/pitunes-native.service
test "$(readlink /etc/systemd/system/pitunes-display.service)" = /dev/null

# Install lightweight Mac-style framebuffer boot splash driven by real startup milestones.
if [ -x /usr/bin/pitunes-boot-splash ] && [ -f /opt/pitunes/systemd/pitunes-boot-splash.service ]; then
  install -m 0644 /opt/pitunes/systemd/pitunes-boot-splash.service /etc/systemd/system/pitunes-boot-splash.service
  systemctl enable pitunes-boot-splash.service
  install -d /etc/systemd/system/mpd.service.d /etc/systemd/system/pitunes-api.service.d /etc/systemd/system/lightdm.service.d
  cat >/etc/systemd/system/mpd.service.d/99-pitunes-splash.conf <<'EOF'
[Service]
ExecStartPost=-/usr/bin/pitunes-boot-splash --milestone 35
EOF
  cat >/etc/systemd/system/pitunes-api.service.d/99-pitunes-splash.conf <<'EOF'
[Service]
ExecStartPost=-/usr/bin/pitunes-boot-splash --milestone 55
EOF
  cat >/etc/systemd/system/lightdm.service.d/99-pitunes-splash.conf <<'EOF'
[Service]
ExecStartPre=-/usr/bin/pitunes-boot-splash --milestone 75
ExecStartPre=-/usr/bin/pitunes-boot-splash --quit
EOF
fi

# Precompile Python backend bytecode so first boot doesn't spend CPU compiling modules.
if [ -d /opt/pitunes/backend ] && command -v python3 >/dev/null 2>&1; then
  python3 -m compileall -q /opt/pitunes/backend 2>/dev/null || true
fi

# Defer non-display wireless/discovery daemons (Bluetooth UART/BlueALSA, AirPlay, mDNS)
# by 8 s so LightDM, Xorg, MPD, pitunes-api, and pitunes-native get full CPU & SD I/O at boot.
for unit in \
  hciuart.service \
  bluetooth.service \
  bluealsa.service \
  pitunes-bluetooth-discoverable.service \
  pitunes-bt-agent.service \
  pitunes-bluealsa-aplay.service \
  nqptp.service \
  shairport-sync.service \
  avahi-daemon.socket \
  avahi-daemon.service \
  systemd-timesyncd.service \
  pitunes-startup-scan.service; do
  systemctl disable "${unit}" 2>/dev/null || true
done
cat >/etc/systemd/system/pitunes-late-services.service <<'EOF'
[Unit]
Description=Start deferred PiTunes wireless and discovery services after UI boot
After=local-fs.target

[Service]
Type=oneshot
RemainAfterExit=yes
ExecStart=/bin/sh -c 'for u in avahi-daemon.socket avahi-daemon.service hciuart.service bluetooth.service bluealsa.service pitunes-bt-agent.service pitunes-bluealsa-aplay.service pitunes-bluetooth-discoverable.service nqptp.service shairport-sync.service systemd-timesyncd.service pitunes-startup-scan.service; do systemctl cat "$u" >/dev/null 2>&1 && systemctl start --no-block "$u" || true; done'
EOF
cat >/etc/systemd/system/pitunes-late-services.timer <<'EOF'
[Unit]
Description=Defer non-display PiTunes background services until after UI startup

[Timer]
OnBootSec=8s
AccuracySec=1s
Unit=pitunes-late-services.service

[Install]
WantedBy=timers.target
EOF
systemctl enable pitunes-late-services.timer
systemctl enable lightdm
systemctl set-default graphical.target
"/opt/pitunes/scripts/verify-native-install.sh"
echo 'Native session installed; MPD and API remain independent.'
