#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
case "$1" in
  deb)
    export DEBIAN_FRONTEND=noninteractive
    apt-get update
    # apt resolves the canonical Debian Build-Depends in the target release.
    dependencies=$(python3 - <<'PY'
import re
from pathlib import Path
text=Path('packaging/debian/control').read_text().split('\n\n',1)[0]
value=re.search(r'Build-Depends: (.*?)(?=\n[^ \t]|$)',text,re.S)[1]
print(re.sub(r'\s*<![^>]+>', '', value).replace('\n',' '))
PY
)
    apt-get satisfy -y "$dependencies"
    apt-get install -y build-essential dpkg-dev binutils locales
    localedef -i en_US -f UTF-8 en_US.UTF-8
    ;;
  rpm)
    dnf install -y rpm-build rpmdevtools dnf-plugins-core glibc-langpack-en
    dnf builddep -y packaging/rpm/clock-with-caldav.spec
    ;;
  arch)
    pacman -Syu --noconfirm --needed base-devel meson ninja pkgconf gettext json-glib gtk3 libxfce4ui libxfce4util xfconf xfce4-panel gtk-layer-shell evolution-data-server libical libxml2 libnotify libsecret glib-networking librsvg desktop-file-utils ca-certificates tzdata xorg-server-xvfb xorg-xauth dbus git python
    sed -i 's/^#en_US.UTF-8 UTF-8/en_US.UTF-8 UTF-8/' /etc/locale.gen
    locale-gen
    ;;
  *) exit 2 ;;
esac
