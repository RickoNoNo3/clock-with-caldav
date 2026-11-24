#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
test_home=$(mktemp -d)
trap 'rm -rf "$test_home"' EXIT HUP INT TERM
mkdir -p "$test_home/config" "$test_home/data" "$test_home/cache" "$test_home/runtime"
chmod 700 "$test_home/runtime"
mkdir -p "$test_home/services"
for service in /usr/share/dbus-1/services/org.gnome.evolution.dataserver.*.service; do
  ln -s "$service" "$test_home/services/"
done
ln -s /usr/share/dbus-1/services/org.xfce.Xfconf.service "$test_home/services/"
if [ "${CWC_TEST_A11Y:-}" = "1" ]; then
  if [ ! -f /usr/share/dbus-1/services/org.a11y.Bus.service ]; then
    printf "%s\n" "Install the AT-SPI bus service (at-spi2-core) for accessibility tests." >&2
    exit 77
  fi
  ln -s /usr/share/dbus-1/services/org.a11y.Bus.service "$test_home/services/"
  unset NO_AT_BRIDGE
else
  export NO_AT_BRIDGE=1
fi
if [ "${CWC_TEST_PAC:-}" = "1" ]; then
  ln -s /usr/share/dbus-1/services/org.gtk.GLib.PACRunner.service "$test_home/services/"
fi
if [ -n "${CWC_TEST_SERVICE_DIR:-}" ]; then
  for service in "$CWC_TEST_SERVICE_DIR"/*.service; do
    [ ! -f "$service" ] || ln -sf "$service" "$test_home/services/"
  done
fi
cat > "$test_home/bus.conf" <<EOF
<busconfig>
  <type>session</type>
  <listen>unix:tmpdir=$test_home/runtime</listen>
  <auth>EXTERNAL</auth>
  <servicedir>$test_home/services</servicedir>
  <policy context="default">
    <allow send_destination="*" eavesdrop="true"/>
    <allow eavesdrop="true"/>
    <allow own="*"/>
  </policy>
</busconfig>
EOF
HOME="$test_home" XDG_CONFIG_HOME="$test_home/config" XDG_DATA_HOME="$test_home/data" \
XDG_CACHE_HOME="$test_home/cache" XDG_RUNTIME_DIR="$test_home/runtime" GIO_USE_VFS=local GSETTINGS_BACKEND=memory \
GTK_USE_PORTAL=0 \
CWC_TEST_ISOLATED=1 \
  /usr/bin/dbus-run-session --config-file="$test_home/bus.conf" -- "$@"
