#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
set -eux
kind=$1
output=$2
# Minimal container images can filter translations while installing packages.
# This validation exercises every catalog shipped by the project.
if [ "$kind" = rpm ]; then
  mkdir -p /etc/rpm
  printf '%%_install_langs all\n' > /etc/rpm/macros.zz-cwc-languages
fi
if [ "$kind" = arch ]; then
  sed -i '/^[[:space:]]*NoExtract[[:space:]]*=/d' /etc/pacman.conf
fi
case "$kind" in
  deb) apt-get -o "Dpkg::Options::=--path-include=/usr/share/locale/*/LC_MESSAGES/clock-with-caldav.mo" install -y "$output"/*.deb ;;
  rpm) dnf install -y "$output"/clock-with-caldav-[0-9]*."$(rpm --eval '%{_arch}')".rpm ;;
  arch) pacman -U --noconfirm "$output"/*.pkg.tar.zst ;;
  *) exit 2 ;;
esac
command -v clock-with-caldav
clock-with-caldav --help >/dev/null
desktop-file-validate /usr/share/applications/org.xfce.ClockWithCalDAV.desktop
desktop-file-validate /usr/share/applications/org.xfce.ClockWithCalDAV.OAuth2.desktop
plugin=$(find /usr/lib /usr/lib64 -name libclock-with-caldav.so -print -quit 2>/dev/null || true)
test -n "$plugin"
if ldd "$plugin" | grep 'not found'; then exit 1; fi
if ldd /usr/bin/clock-with-caldav | grep 'not found'; then exit 1; fi
for language in ar de fr ja ko ru sw th vi zh_CN; do
  test -s "/usr/share/locale/$language/LC_MESSAGES/clock-with-caldav.mo"
done
test -s /usr/share/xfce4/panel/plugins/clock-with-caldav.desktop
# Exercise startup and clean shutdown with a private profile and D-Bus session.
xvfb-run -a tests/run-isolated.sh sh -eu -c '
  clock-with-caldav --background >"$XDG_RUNTIME_DIR/application.log" 2>&1 &
  calendar_pid=$!
  trap "kill $calendar_pid 2>/dev/null || true" EXIT
  sleep 3
  kill -0 "$calendar_pid"
  clock-with-caldav --quit
  wait "$calendar_pid"
  trap - EXIT
'
# Reinstallation also exercises the package manager upgrade path.
case "$kind" in
  deb) dpkg -i "$output"/*.deb; dpkg --remove clock-with-caldav ;;
  rpm) dnf reinstall -y "$output"/clock-with-caldav-[0-9]*."$(rpm --eval '%{_arch}')".rpm; rpm -e clock-with-caldav ;;
  arch) pacman -U --noconfirm "$output"/*.pkg.tar.zst; pacman -R --noconfirm clock-with-caldav ;;
esac
