# Developer Guide

[Project overview and everyday usage](../README.md) · [Functional requirements and UX contracts](../PLAN.md)

This guide covers manual installation, source builds, command-line operation, project structure, diagnostics, validation, and package publication. Run build, check, and packaging commands from the repository root. Package-file installation is performed from the directory containing the downloaded package.

## Manual Installation

### Install a Package File

If you already have a `.deb` built for your distribution release and CPU architecture, install it directly from the directory containing the file. For example, using the current amd64 package filename:

```sh
sudo apt install ./clock-with-caldav_0.1.1-1_amd64.deb
clock-with-caldav
```

Add **Clock with CalDAV** through **Panel Preferences → Items → Add**. If the panel needs to rescan newly installed items, restart it with `xfce4-panel -r`.

### Build from Source

#### 1. Install Dependencies

Clock with CalDAV requires Meson (`>= 0.59`), Ninja, a C11 compiler, Python 3, GTK 3 (`>= 3.24`), GLib/GIO (`>= 2.66`), Xfce Panel & UI libraries (`>= 4.16`, `libxfconf-0 >= 4.14`), Evolution Data Server (`>= 3.40`), `libical-glib` (`>= 3.0.8`), `libnotify` (`>= 0.7`), `libsecret-1`, `libxml-2.0`, and `json-glib-1.0`.

On Debian / Ubuntu:

```sh
sudo apt install \
  build-essential python3 meson ninja-build pkg-config gettext \
  libgtk-3-dev libglib2.0-dev libgtk-layer-shell-dev \
  libxfce4panel-2.0-dev libxfce4ui-2-dev libxfce4util-dev libxfconf-0-dev \
  libecal2.0-dev libedataserver1.2-dev libedataserverui1.2-dev \
  libical-dev libxml2-dev libnotify-dev libsecret-1-dev libjson-glib-dev \
  evolution-data-server xfce4-panel glib-networking ca-certificates
```

#### 2. Build and Install

Using `tools/dev.py` automatically matches `libxfce4panel-2.0`'s library directory layout and installs to `~/.local` by default:

```sh
python3 tools/dev.py setup --build-dir build --prefix="$HOME/.local"
python3 tools/dev.py build --build-dir build
python3 tools/dev.py install --build-dir build
```

Launch the calendar application:

```sh
~/.local/bin/clock-with-caldav
```

#### Panel Plugin Discovery

Right-click the Xfce panel → **Panel** → **Panel Preferences…** → **Items** → **Add**, and select **Clock with CalDAV** (`时钟与日历`).

If you installed to `$HOME/.local` rather than `/usr`, note how `xfce4-panel` locates plugins:

1. **Matching `libdir`**: `xfce4-panel` loads plugin modules from the same relative `libdir` (`lib`, `lib64`, or `lib/<multiarch-triplet>`) that `libxfce4panel-2.0` was built with. `python3 tools/dev.py setup` configures this automatically; if invoking `meson setup` directly, pass `--libdir`:
   ```sh
   panel_prefix="$(pkg-config --variable=prefix libxfce4panel-2.0)"
   panel_libdir="$(pkg-config --variable=libdir libxfce4panel-2.0)"
   meson setup build --prefix="$HOME/.local" --libdir="${panel_libdir#"${panel_prefix}"/}"
   ```
2. **Session `XDG_DATA_DIRS`**: The standard default `XDG_DATA_DIRS` (`/usr/local/share:/usr/share`) does not include `$HOME/.local/share`. For a running `xfce4-panel` process to discover `$HOME/.local/share/xfce4/panel/plugins/clock-with-caldav.desktop` and D-Bus services in `$HOME/.local`, export `XDG_DATA_DIRS="$HOME/.local/share:${XDG_DATA_DIRS:-/usr/local/share:/usr/share}"` in your desktop session startup file (such as `~/.xsessionrc` or `~/.profile`), then **log out and log back in** (or install system-wide with `--prefix=/usr`).

#### User-Local Dependency SDK

On Debian / Ubuntu, `tools/dev.py prepare` prepares dependencies in `.deps`. The build helper uses this tree when present:

```sh
python3 tools/dev.py prepare
python3 tools/dev.py setup --build-dir build-current --prefix="$HOME/.local"
python3 tools/dev.py build --build-dir build-current
python3 tools/dev.py install --build-dir build-current
```

## OAuth Prerequisites

Google browser sign-in uses the OAuth service and client configuration supplied by Evolution Data Server. Use an EDS build configured with Google OAuth client credentials. The application checks that a client identifier is available before starting authorization.

The application installs an `eds-oauth2` URI handler alongside its desktop entry and D-Bus service. Keep these entries and their executable paths consistent with the installation prefix.

## Command-Line Options

```sh
clock-with-caldav [OPTION…]
```

- `--date YYYY-MM-DD` — Open the calendar window at the given date
- `--new-event` — Open the new-event editor (optionally with `--date YYYY-MM-DD` and `--timezone TZID`)
- `--timezone TZID` — Time zone identifier for `--new-event`
- `--calendar UID --event UID [--rid RID]` — Open a specific event or recurring occurrence
- `--pending ID` — Open a queued offline draft or conflict review item
- `--preferences` — Open the language, background service, and reminder preferences dialog
- `--background` — Run background synchronization and reminders without opening a window
- `--quit` — Stop the running calendar and reminder service

## Repository Layout

- `src/panel/` — Xfce Panel clock plugin and five clock mode renderers
- `src/app/` — Main window, panel agenda, event editor, date-time picker, accounts, search, import/export, and preferences
- `src/calendar/` — Recurrence, time zones, layout, cached snapshot queries, and iCalendar field preservation
- `src/backends/` — EDS integration, CalDAV discovery & delta sync, OAuth setup, proxy/TLS, local cache, and offline outbox
- `src/service/` — Background sync monitor, authentication handler, and desktop notification reminders
- `data/`, `po/`, `packaging/`, `tests/`, `tools/` — Desktop/panel descriptors, translations for eleven languages, packaging metadata, tests, and build utilities
- `doc/DEV_GUIDE.md` — Manual installation, development, diagnostics, and release engineering
- `docs/` — Product screenshots and upstream OAuth reference material

## Development Checks

Run the checks appropriate to the change after building:

```sh
meson test -C build --print-errorlogs
python3 tools/check-licenses.py
python3 tests/test-package.py
python3 tools/check-install.py --build build
```

The installation check stages files in a temporary directory and verifies removal there. Integration tests use isolated calendar profiles; GTK checks use Xvfb when available. Target test dependencies are listed in `packaging/debian/control` and `packaging/rpm/clock-with-caldav.spec` in the source tree.

## Calendar Diagnostics

`build/debug-calendar` inspects configured calendars in the current user's EDS session. Its default mode inspects remote calendar properties and event queries; `--sync` also verifies synchronization state and updates local synchronization/cache data. A source UID can restrict the selected calendar:

```sh
./build/debug-calendar
./build/debug-calendar --sync
./build/debug-calendar --sync SOURCE_UID
```

## Local Source Archive and Package Generation

```sh
# Deterministic source archive (.tar.xz + .sha256)
python3 tools/package.py source --output dist

# Local Debian binary package (.deb) via direct dpkg-deb backend or debhelper
python3 tools/package.py deb --output dist --deb-backend direct
python3 tools/package.py deb --output dist --deb-backend debhelper

# Local RPM package (requires rpmbuild)
python3 tools/package.py rpm --output dist
```

The direct Debian backend uses a Meson release build, staged installation, dynamic dependency discovery, stripping, control metadata, checksums, and consistent timestamps. It requires `dpkg-deb`, `dpkg-shlibdeps`, `dpkg-architecture`, and `strip`. For a prepared dependency SDK, add `--sdk .deps` to the Debian package command.

Source archives and installed documentation contain `README.md`, `PLAN.md`, and `doc/DEV_GUIDE.md`, together with the referenced screenshots and license files.

## Localization

The message language choices are English (`en`), Simplified Chinese (`zh_CN`), Japanese (`ja`), Korean (`ko`), Russian (`ru`), Arabic (`ar`), Vietnamese (`vi`), Thai (`th`), German (`de`), French (`fr`), and Swahili (`sw`). English is the source language. The catalogs cover the main calendar, account, event, reminder, search, and preferences interfaces; untranslated technical diagnostics fall back to English.

With no saved language selection, the application checks `LANGUAGE` priorities, then `LC_ALL`, `LC_MESSAGES`, and `LANG`. Matching ignores encoding and locale modifiers and accepts regional variants. Chinese regional variants use the Simplified Chinese catalog. Unsupported languages fall back to English. The system-language choice remains automatic; selecting a language explicitly persists that choice. Date formats follow the system region settings. The first day of the week is initialized from the system region, with Sunday as the fallback, and saved as an explicit preference. Users can choose any weekday in Preferences; the selection applies to the panel popup, date pickers, and calendar views.

New events receive one display reminder. Preferences controls the lead time for timed events (15 minutes by default) and the local clock time for all-day events (09:00 by default). Changing an event between timed and all-day adjusts its untouched default reminder; manual reminder edits take precedence. All-day clock reminders follow the local civil time across daylight-saving transitions. Notification delivery uses current cached event validation, persistent deduplication, and recovery after sleep or notification-service outages.

Arabic window controls and the panel agenda use right-to-left layout. The main chronological grid keeps its left-to-right coordinate system so event positions, selection, and drag operations agree. URI values, iCalendar fields, and date-time input retain their data formats.

Update and check the catalogs with:

```sh
python3 tools/update-translations.py
python3 tools/update-translations.py --check-only
```

`po/UPSTREAM_TRANSLATORS` preserves credits for reused Xfce translations. Gettext message translation requires a generated regional UTF-8 locale, such as `en_US.UTF-8`; `C` and `C.UTF-8` environments use an available regional locale for messages while retaining the system date formats.

## Release Automation

`.github/workflows/native-packages.yml` builds native packages on pushes to `main`, pull requests, version tags, and manual dispatch. Each target uses its distribution libraries in a matching native CPU runner. The package installation check validates shared libraries, desktop entries, the panel module, all language catalogs, isolated background startup, reinstallation, and removal.

| Build environment | Architectures | Binary format |
| --- | --- | --- |
| Ubuntu 22.04, 24.04, 26.04 | amd64, arm64 | `.deb` |
| Debian 12, 13 | amd64, arm64 | `.deb` |
| Fedora 44 | x86_64, aarch64 | `.rpm` |
| Arch Linux | x86_64 | `.pkg.tar.zst` |

DEB package versions include the distribution target, for example `0.1.1-1+ubuntu24.04`. RPM releases use the Fedora distribution suffix. Arch packages use the target distribution's current dependencies. Install the build matching the target system's distribution version and architecture.

Local native builds use the same entry point:

```sh
python3 tools/release.py build deb --target ubuntu24.04 --output dist
python3 tools/release.py build rpm --target fedora44 --output dist
python3 tools/release.py build arch --target arch --output dist
```

Run each command in the named target environment with its build dependencies installed. `tools/ci-native-deps.sh` installs the dependencies in a disposable build environment. An Arch build uses `makepkg` as an unprivileged user. RPM builds include a source RPM.

The source archive is generated separately from rendered AUR recipes, so its checksum is independent of the recipe containing that checksum:

```sh
python3 tools/package.py source --output dist
python3 tools/release.py recipes dist/clock-with-caldav-0.1.1.tar.xz --output dist/aur
python3 tools/release.py checksums dist
```

The recipe directory contains `PKGBUILD`, `.SRCINFO`, and its 0BSD license; the application retains its own licenses. `makepkg --printsrcinfo` generates `.SRCINFO` when available. The recipe pins the release source archive and SHA-256 checksum. The source and recipe versions must match `meson.build`, the Debian changelog, and the RPM spec.

A `vVERSION` tag must match the project version. After all build jobs pass, the workflow collects source archives, AUR recipes, native binary packages, source RPMs, and `SHA256SUMS` into a GitHub Release draft. Build jobs use read-only repository access; only the draft-release job receives permission to write release assets. Public repository installation links belong in the [README](../README.md) once their channels are available.

## Distribution Metadata

`tools/prepare-ppa.py` prepares source-only Debian uploads from a published upstream archive and the current Debian metadata overlay. Version-specific quilt patches in `packaging/ppa-patches/VERSION/` are included in the overlay. The packaging name and email are command-line inputs; the upstream archive bytes remain fixed. The tool emits an original archive, Debian overlay, `.dsc`, `.buildinfo`, `.changes`, and checksums for each selected Ubuntu suite. Sign upload files with `debsign` and regenerate checksums after signing.

`tools/apt-repository.py` verifies the four published Debian 12/13 packages against their release checksum manifest and internal package identities. It generates per-suite and architecture indexes, By-Hash files, and signed Release metadata. Supply an input directory containing those four DEBs and `SHA256SUMS`, a fresh output directory, and a full local signing-key fingerprint. Explicit unsigned mode creates a marked staging directory. Deployment uses signed output containing `InRelease`, `Release.gpg`, and the exported public key.

The APT repository check accepts the real release packages:

```sh
python3 tests/test-apt-repository.py --input-dir RELEASE_DIRECTORY
```
