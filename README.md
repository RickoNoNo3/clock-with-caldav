# Clock with CalDAV

## Clock Panel Item + Calendar Popup Application

**Clock with CalDAV** pairs the familiar Xfce panel clock and an instant click-to-open monthly calendar and daily agenda with a full four-view native GTK 3 CalDAV calendar application.

![Main calendar window in Week view](docs/screenshots/calendar-week.png)
*Main calendar window in Week view with a single-row toolbar, color-coded calendars, and timeline layout.*

![Panel clock popup showing the monthly calendar and daily agenda](docs/screenshots/panel-agenda.png)
*Clicking the Xfce panel clock opens a compact monthly calendar with event indicator dots, the selected day's agenda, and direct access to the main calendar.*

<details>
<summary><strong>More Screenshots (Month View & Date-Time Picker)</strong></summary>

![Main calendar window in Month view](docs/screenshots/calendar-month.png)
*Month view displaying multi-day and timed events across color-coded calendars.*

![Date and time picker in the event editor](docs/screenshots/event-picker.png)
*Popover date and time picker in the event editor with calendar selection and hour/minute/second controls.*

</details>

---

## Highlights

- **Familiar Xfce Panel Clock + Daily Agenda**: Supports all classic Xfce Clock modes (**Analog**, **Binary**, **Digital**, **Fuzzy**, and **LCD**) with custom formats, fonts, time zone override, week numbers, and optional external command. When no external command is set, clicking the clock opens a monthly calendar with event dots, the selected day's schedule, **Today** and **New event** buttons, and an **Open Calendar** button.
- **Four-View Desktop Calendar**: Switch seamlessly between **Day**, **Three days**, **Week**, and **Month** views from a single-row toolbar. Date navigation reads from the local cache for immediate grid rendering and smooth horizontal page transitions, while the **Today** highlight updates automatically across midnight, clock changes, or system wake-up without shifting your current view range or scroll position.
- **Standard `VEVENT` Event Editing**: Create, edit, and delete timed, all-day, and multi-day events with independent start and end time zones, recurrence rules and exceptions, scoped edits (**This occurrence**, **Entire series**, or **This and future occurrences**), desktop notification reminders, inline or server-managed attachments, `.ics` import/export, cross-calendar copy/move, and a raw **iCalendar** tab.
- **CalDAV Sync & Offline Reliability**: Connect **Google**, **iCloud**, **CalDAV**, and read-only **iCal URL** subscriptions via Evolution Data Server (EDS). Enable or disable accounts independently from showing, hiding, or recoloring individual calendars. Changes made offline are queued in **Pending changes** and replayed automatically, with interactive conflict review if a remote event changes before your edit is synced.
- **Desktop Integration & Localization**: Built in C with GTK 3, `libxfce4panel-2.0`, `libsecret`, and `libnotify`. Includes English (`en`) and Simplified Chinese (`简体中文`) translations that can be switched live in **Preferences** without restarting or losing unsaved editor text.

---

## Direct Installation — Coming Soon

**We're working on bringing Clock with CalDAV to package repositories.** Native packages are the primary distribution route for the complete panel clock and calendar application. Public download links and repository setup commands will appear here as each channel becomes available; progress is tracked in [TODO](#todo).

| System | Planned channel | Priority |
| --- | --- | --- |
| Arch Linux | AUR stable package | First wave |
| Ubuntu / Xubuntu | Launchpad PPA | First wave |
| Fedora | Copr RPM repository | Next |
| Debian | Signed APT repository with Debian-specific builds | As needed |

### Install a Package File

If you already have a `.deb` built for your distribution release and CPU architecture, install it directly from the directory containing the file. For example, using the current amd64 package filename:

```sh
sudo apt install ./clock-with-caldav_0.1.0-1_amd64.deb
clock-with-caldav
```

Add **Clock with CalDAV** through **Panel Preferences → Items → Add**. If the panel needs to rescan newly installed items, restart it with `xfce4-panel -r`.

## Build from Source

### 1. Install Dependencies

Clock with CalDAV requires Meson (`>= 0.59`), Ninja, a C11 compiler, Python 3, GTK 3 (`>= 3.24`), GLib/GIO (`>= 2.66`), Xfce Panel & UI libraries (`>= 4.16`, `libxfconf-0 >= 4.14`), Evolution Data Server (`>= 3.40`), `libical-glib` (`>= 3.0.8`), `libnotify` (`>= 0.7`), `libsecret-1`, `libxml-2.0`, and `json-glib-1.0`.

<details>
<summary><strong>Debian / Ubuntu dependency installation command</strong></summary>

```sh
sudo apt install \
  build-essential python3 meson ninja-build pkg-config gettext \
  libgtk-3-dev libglib2.0-dev libgtk-layer-shell-dev \
  libxfce4panel-2.0-dev libxfce4ui-2-dev libxfce4util-dev libxfconf-0-dev \
  libecal2.0-dev libedataserver1.2-dev libedataserverui1.2-dev \
  libical-dev libxml2-dev libnotify-dev libsecret-1-dev libjson-glib-dev \
  evolution-data-server xfce4-panel glib-networking ca-certificates
```

</details>

### 2. Build and Install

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

<details>
<summary><strong>Adding the Plugin to Xfce Panel & User-Prefix Discovery Notes</strong></summary>

Right-click the Xfce panel → **Panel** → **Panel Preferences…** → **Items** → **Add**, and select **Clock with CalDAV** (`时钟与日历`).

If you installed to `$HOME/.local` rather than `/usr`, note how `xfce4-panel` locates plugins:

1. **Matching `libdir`**: `xfce4-panel` loads plugin modules from the same relative `libdir` (`lib`, `lib64`, or `lib/<multiarch-triplet>`) that `libxfce4panel-2.0` was built with. `python3 tools/dev.py setup` configures this automatically; if invoking `meson setup` directly, pass `--libdir`:
   ```sh
   panel_prefix="$(pkg-config --variable=prefix libxfce4panel-2.0)"
   panel_libdir="$(pkg-config --variable=libdir libxfce4panel-2.0)"
   meson setup build --prefix="$HOME/.local" --libdir="${panel_libdir#"${panel_prefix}"/}"
   ```
2. **Session `XDG_DATA_DIRS`**: The standard default `XDG_DATA_DIRS` (`/usr/local/share:/usr/share`) does not include `$HOME/.local/share`. For a running `xfce4-panel` process to discover `$HOME/.local/share/xfce4/panel/plugins/clock-with-caldav.desktop` and D-Bus services in `$HOME/.local`, export `XDG_DATA_DIRS="$HOME/.local/share:${XDG_DATA_DIRS:-/usr/local/share:/usr/share}"` in your desktop session startup file (such as `~/.xsessionrc` or `~/.profile`), then **log out and log back in** (or install system-wide with `--prefix=/usr`).

</details>

---

## Connecting Accounts

Open the calendar menu (`F10` or the top-right menu button) → **Accounts**, then click **Add account**:

| Entry | Required Input | Notes |
| --- | --- | --- |
| **Google** | Account email address, optional name | Signs in via browser OAuth 2.0 and discovers calendars automatically. Requires an Evolution Data Server build configured with Google OAuth client credentials. |
| **iCloud** | Apple Account email, app-specific password, optional name | Connects to `https://caldav.icloud.com/` and discovers your iCloud calendars. |
| **CalDAV** | Server URL (`https://...`), username, password, optional name | Automatically discovers calendars on Nextcloud, Radicale, Baïkal, or other CalDAV servers. |
| **iCal URL** | `http://`, `https://`, or `webcal://` URL, optional name | Creates an automatically refreshed, read-only calendar subscription. |

Each account form includes expandable proxy settings (System, PAC URL, or manual HTTP/HTTPS/SOCKS5) and interactive TLS certificate verification when needed.

---

## Everyday Usage

| Action | Shortcut / Gesture |
| --- | --- |
| Switch views (**Day** / **Three days** / **Week** / **Month**) | `Ctrl+1` / `Ctrl+2` / `Ctrl+3` / `Ctrl+4` |
| Previous / next period, or jump to **Today** | `Alt+Left` / `Alt+Right`, `Ctrl+T`, or click the toolbar date button |
| Filter visible range / search across dates | `Ctrl+F` (in-view filter) or **Calendar menu → Search dates…** |
| Create a timed or all-day event | `Ctrl+N`, click an empty time slot or Month cell, or click any day header for **All day** |
| Open the date & time picker in the editor | Click the calendar icon on the right of **Start** / **End** or press `Alt+Down`; choose the date and **Hours** / **Minutes** / **Seconds**, then click **Apply** (or **Cancel** to keep the original value; **All day** hides time fields) |
| Preview event details | Hover over an event in any calendar view or the panel popup |
| Reschedule or resize an event | Drag the event or its top/bottom edges (drag to the left/right view edge to turn pages across periods) |
| Save changes in the event editor | `Ctrl+S` or click **Save** |
| Configure language, background sync & reminders | **Calendar menu → Preferences** (or `clock-with-caldav --preferences`) |

Adjusting **Start** automatically shifts **End** by the same offset to preserve the event's duration until you manually edit **End** in that dialog.

<details>
<summary><strong>Command-Line Options, Repository Structure & Local Packaging</strong></summary>

### Command-Line Options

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

### Repository Layout

- `src/panel/` — Xfce Panel clock plugin and five clock mode renderers
- `src/app/` — Main window, panel agenda, event editor, date-time picker, accounts, search, import/export, and preferences
- `src/calendar/` — Recurrence, time zones, layout, cached snapshot queries, and iCalendar field preservation
- `src/backends/` — EDS integration, CalDAV discovery & delta sync, OAuth setup, proxy/TLS, local cache, and offline outbox
- `src/service/` — Background sync monitor, authentication handler, and desktop notification reminders
- `data/`, `po/`, `packaging/`, `tests/`, `tools/` — Desktop/panel descriptors, translations (`en`, `zh_CN`), packaging metadata, tests, and build utilities

### Local Source Archive & Package Generation

```sh
# Deterministic source archive (.tar.xz + .sha256)
python3 tools/package.py source --output dist

# Local Debian binary package (.deb) via direct dpkg-deb backend or debhelper
python3 tools/package.py deb --output dist --deb-backend direct
python3 tools/package.py deb --output dist --deb-backend debhelper

# Local RPM package (requires rpmbuild)
python3 tools/package.py rpm --output dist
```

</details>

---

## License

Original code in **Clock with CalDAV** is licensed under the **GNU General Public License v3.0 or later (`GPL-3.0-or-later`)**; see [`LICENSE`](LICENSE).

Code derived from the Xfce Panel Clock plugin and panel utilities (`src/panel/`, `common/`) and OAuth/WebDAV helpers referenced from Evolution Data Server and GNOME Online Accounts retain their upstream copyright notices and license terms; see [`COPYING.GPL-2`](COPYING.GPL-2), [`COPYING.LGPL-2.1`](COPYING.LGPL-2.1), [`AUTHORS`](AUTHORS), and [`docs/OAUTH_REFERENCES.json`](docs/OAUTH_REFERENCES.json).

---

## TODO

### Distribution Roadmap

**Priority: AUR + Ubuntu PPA → Fedora Copr → Debian APT repository as needed → official distribution repositories.** Native channels deliver the complete panel plugin and calendar application together. Maintainer-run repositories and official distribution inclusion have separate publication and review processes.

#### Release Foundation

- [x] Maintain Debian packaging metadata, an RPM spec, and local source / `.deb` build tooling in this repository.
- [x] Include the README, screenshots, license notices, and SHA-256 checksums in local release artifacts.
- [ ] Publish a tagged GitHub release with immutable source archives and checksums; declare the distribution-release and CPU-architecture build matrix against the GTK, Xfce, and EDS requirements.
- [ ] Set publishable maintainer contacts and signing identities, and automate clean target builds with install, upgrade, removal, panel discovery, and calendar-startup checks. Preserve user accounts and calendar data across package upgrades and removal.

#### First Wave: AUR + Ubuntu PPA

- [ ] **AUR:** add a stable `PKGBUILD` and generated `.SRCINFO`, pinned release sources and checksums, dependencies, maintainer metadata, and recipe licensing; check existing package names, validate in a clean Arch build environment, and submit the package. See the [AUR submission guidelines](https://wiki.archlinux.org/title/AUR_submission_guidelines).
- [ ] **Ubuntu / Xubuntu PPA:** prepare signed Debian source packages for the selected Ubuntu releases, build them in Launchpad, and publish the actual PPA address and APT installation instructions. See [Launchpad package uploads](https://ubuntu.com/docs/launchpad/user/how-to/packaging/ppa-package-upload/).
- [ ] Add the live channel links and verified installation commands to **Direct Installation**, together with supported releases, architectures, and update instructions.

#### Next: Fedora Copr

- [ ] Adapt the RPM spec to the selected Fedora targets, confirm native plugin paths and dependencies, produce an SRPM, and configure Copr builds from tagged releases. Publish the project address and repository-enable instructions after successful target builds. See the [Copr user documentation](https://docs.copr.fedorainfracloud.org/user_documentation.html).

#### Expansion and Maintenance

- [ ] **Debian APT repository, as needed:** build separately for supported Debian releases, publish signed repository metadata, distribute the signing key with `Signed-By` configuration, and document installation and upgrades.
- [ ] **Official repositories:** pursue distribution-specific review once releases and maintenance are established. For Debian, prepare an ITP, policy-compliant source package, and sponsorship review; follow the respective Arch and Fedora inclusion processes. See the [Debian maintainer introduction](https://mentors.debian.net/intro-maintainers/).
- [ ] Maintain version and checksum updates, signing-key rotation, dependency transitions, and retirement of obsolete build targets across published channels.

#### Optional Channels

- [ ] **Flatpak:** evaluate a standalone calendar release, including EDS accounts and background reminders; define any host-panel integration separately.
- [ ] **Snap:** assess standalone-calendar demand and the confinement / host-integration work before committing to publication.
- [ ] **Homebrew on Linux:** consider a tap when there is user demand, with explicit checks for host Xfce plugin discovery and EDS compatibility.
