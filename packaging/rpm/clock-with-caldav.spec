Name:           clock-with-caldav
Version:        0.1.0
Release:        1%{?dist}
Summary:        GTK calendar and Xfce panel clock with CalDAV
License:        GPL-3.0-or-later AND GPL-2.0-or-later AND LGPL-2.1-or-later
URL:            https://github.com/RickoNoNo3/clock-with-caldav
Source0:        https://github.com/RickoNoNo3/clock-with-caldav/releases/download/v%{version}/%{name}-%{version}.tar.xz
BuildRequires:  gcc
BuildRequires:  gcc-c++
BuildRequires:  python3
BuildRequires:  meson >= 0.59
BuildRequires:  gettext
BuildRequires:  glibc-langpack-en
BuildRequires:  pkgconfig(gtk+-3.0) >= 3.24
BuildRequires:  pkgconfig(gtk-layer-shell-0) >= 0.6
BuildRequires:  pkgconfig(gio-2.0) >= 2.66
BuildRequires:  pkgconfig(libxfce4panel-2.0) >= 4.16
BuildRequires:  pkgconfig(libxfce4ui-2) >= 4.16
BuildRequires:  pkgconfig(libxfce4util-1.0) >= 4.16
BuildRequires:  pkgconfig(libxfconf-0) >= 4.14
BuildRequires:  pkgconfig(libecal-2.0) >= 3.40
BuildRequires:  pkgconfig(libedataserver-1.2) >= 3.40
BuildRequires:  pkgconfig(libedataserverui-1.2) >= 3.40
BuildRequires:  pkgconfig(libical-glib) >= 3.0.8
BuildRequires:  pkgconfig(libxml-2.0) >= 2.9
BuildRequires:  pkgconfig(libnotify) >= 0.7
BuildRequires:  pkgconfig(libsecret-1)
BuildRequires:  pkgconfig(json-glib-1.0)
BuildRequires:  glib-networking
BuildRequires:  evolution-data-server
BuildRequires:  xfce4-panel
BuildRequires:  at-spi2-core
BuildRequires:  dbus-daemon
BuildRequires:  xorg-x11-server-Xvfb
BuildRequires:  xorg-x11-xauth
BuildRequires:  gnome-keyring
BuildRequires:  openssl
BuildRequires:  librsvg2
BuildRequires:  xfwm4
BuildRequires:  /usr/bin/xprop
BuildRequires:  python3-gobject
BuildRequires:  libXtst
Requires:       evolution-data-server >= 3.40
Requires:       xfce4-panel >= 4.16
Requires:       tzdata
Requires:       ca-certificates
Requires:       glib-networking
BuildRequires:  desktop-file-utils
Requires:       desktop-file-utils
Requires:       librsvg2
Recommends:     gnome-keyring
Recommends:     xfce4-notifyd

%description
Native GTK 3 calendar with day, three-day, week and month views,
CalDAV accounts, event management and desktop reminders. Its Xfce panel
clock opens a monthly calendar and daily agenda.

%prep
%autosetup

%build
%meson --wrap-mode=nodownload
python3 tools/build-package.py %{_vpath_builddir} --checks

%install
%meson_install
%find_lang %{name}

%check
%meson_test event preferences

%files -f %{name}.lang
%license LICENSE COPYING.GPL-2 COPYING.LGPL-2.1
%{_bindir}/clock-with-caldav
%{_libdir}/xfce4/panel/plugins/libclock-with-caldav.so
%{_datadir}/xfce4/panel/plugins/clock-with-caldav.desktop
%{_datadir}/applications/org.xfce.ClockWithCalDAV.desktop
%{_datadir}/applications/org.xfce.ClockWithCalDAV.OAuth2.desktop
%{_datadir}/dbus-1/services/org.xfce.ClockWithCalDAV.service
%{_docdir}/clock-with-caldav/
