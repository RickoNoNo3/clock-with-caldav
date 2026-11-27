# Developer Guide

[Project overview and everyday usage](../README.md) · [Functional requirements and UX contracts](../PLAN.md)

This guide covers manual installation, source builds, command-line operation, project structure, diagnostics, validation, and package publication. Run build, check, and packaging commands from the repository root. Package-file installation is performed from the directory containing the downloaded package.

## Manual Installation

### Install a Package File

If you already have a `.deb` built for your distribution release and CPU architecture, install it directly from the directory containing the file. For example, using the current amd64 package filename:

```sh
sudo apt install ./clock-with-caldav_0.1.0-1_amd64.deb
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
- `data/`, `po/`, `packaging/`, `tests/`, `tools/` — Desktop/panel descriptors, translations (`en`, `zh_CN`), packaging metadata, tests, and build utilities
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

## Distribution Roadmap

**Priority: AUR + Ubuntu PPA → Fedora Copr → Debian APT repository as needed → official distribution repositories.** Native channels deliver the complete panel plugin and calendar application together. Maintainer-run repositories and official distribution inclusion have separate publication and review processes.

### Release Foundation

- [x] Maintain Debian packaging metadata, an RPM spec, and local source / `.deb` build tooling in this repository.
- [x] Include the README, developer guide, screenshots, license notices, and SHA-256 checksums in local release artifacts.
- [ ] Publish a tagged GitHub release with immutable source archives and checksums; declare the distribution-release and CPU-architecture build matrix against the GTK, Xfce, and EDS requirements.
- [ ] Set publishable maintainer contacts and signing identities, and automate clean target builds with install, upgrade, removal, panel discovery, and calendar-startup checks. Preserve user accounts and calendar data across package upgrades and removal.

### First Wave: AUR + Ubuntu PPA

- [ ] **AUR:** add a stable `PKGBUILD` and generated `.SRCINFO`, pinned release sources and checksums, dependencies, maintainer metadata, and recipe licensing; check existing package names, validate in a clean Arch build environment, and submit the package. See the [AUR submission guidelines](https://wiki.archlinux.org/title/AUR_submission_guidelines).
- [ ] **Ubuntu / Xubuntu PPA:** prepare signed Debian source packages for the selected Ubuntu releases, build them in Launchpad, and publish the actual PPA address and APT installation instructions. See [Launchpad package uploads](https://ubuntu.com/docs/launchpad/user/how-to/packaging/ppa-package-upload/).
- [ ] Add the live channel links and verified package-manager installation commands to the [README installation section](../README.md), together with supported releases, architectures, and update instructions.

### Next: Fedora Copr

- [ ] Adapt the RPM spec to the selected Fedora targets, confirm native plugin paths and dependencies, produce an SRPM, and configure Copr builds from tagged releases. Publish the project address and repository-enable instructions after successful target builds. See the [Copr user documentation](https://docs.copr.fedorainfracloud.org/user_documentation.html).

### Expansion and Maintenance

- [ ] **Debian APT repository, as needed:** build separately for supported Debian releases, publish signed repository metadata, distribute the signing key with `Signed-By` configuration, and document installation and upgrades.
- [ ] **Official repositories:** pursue distribution-specific review once releases and maintenance are established. For Debian, prepare an ITP, policy-compliant source package, and sponsorship review; follow the respective Arch and Fedora inclusion processes. See the [Debian maintainer introduction](https://mentors.debian.net/intro-maintainers/).
- [ ] Maintain version and checksum updates, signing-key rotation, dependency transitions, and retirement of obsolete build targets across published channels.
