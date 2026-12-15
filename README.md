# Clock with CalDAV

## Clock Panel Item + Calendar Popup Application

**Clock with CalDAV** pairs the familiar Xfce panel clock and an instant click-to-open monthly calendar and daily agenda with a full four-view native GTK 3 CalDAV calendar application.

![Xfce panel with desktop, volume and notification controls beside Clock with CalDAV and its open calendar popup](docs/screenshots/panel-agenda.png)

*Clock with CalDAV in the Xfce panel, beside the desktop, volume and notification controls. Clicking the clock opens the monthly calendar, daily agenda and an Open Calendar button.*

![Main calendar window in Week view](docs/screenshots/calendar-week.png)

*Main calendar window in Week view with a single-row toolbar, color-coded calendars, and timeline layout.*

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
- **Reminder & Week Preferences**: New timed events receive one reminder 15 minutes before start; new all-day events receive one at 09:00 local time. Configure both defaults and explicitly choose the first weekday in **Preferences**. The first weekday is initialized from your system region.
- **Desktop Integration & Localization**: Uses your desktop theme, credential store, and notification service. Supports English, Simplified Chinese, Japanese, Korean, Russian, Arabic, Vietnamese, Thai, German, French, and Swahili. Switch language live in **Preferences** while preserving unsaved editor text. First launch matches the system language, with English as the fallback. Arabic uses right-to-left window controls.

---

## Direct Installation

Install the native package for your system, then right-click the Xfce panel → **Panel → Add New Items… → Clock with CalDAV**. The calendar is also available from the application menu. The current release is [v0.2.0](https://github.com/RickoNoNo3/clock-with-caldav/releases/tag/v0.2.0).

| System | Architectures | Installation channel |
| --- | --- | --- |
| Ubuntu / Xubuntu 22.04, 24.04, 26.04 | amd64, arm64 | [Launchpad PPA](https://launchpad.net/~rickonono3/+archive/ubuntu/clock-with-caldav) |
| Debian 12, 13 | amd64, arm64 | [Signed APT repository](https://rickonono3.github.io/clock-with-caldav/) |
| Fedora 44 | x86_64, aarch64 | [Copr RPM repository](https://copr.fedorainfracloud.org/coprs/rickonono3/clock-with-caldav/) |
| Arch Linux | x86_64 | GitHub Release package; AUR publication pending |

### Ubuntu / Xubuntu

Run once to add the PPA and install:

```sh
sudo apt update
sudo apt install -y software-properties-common
sudo add-apt-repository -y ppa:rickonono3/clock-with-caldav
sudo apt update
sudo apt install clock-with-caldav
```

To update later:

```sh
sudo apt update
sudo apt install clock-with-caldav
```

### Debian

The following block detects Debian 12 (`bookworm`) or Debian 13 (`trixie`) from your system, adds the signing key and repository, and installs the package:

```sh
sudo apt update
sudo apt install -y ca-certificates curl
sudo install -d -m 0755 /etc/apt/keyrings
curl -fsSL https://rickonono3.github.io/clock-with-caldav/apt/key.asc | sudo tee /etc/apt/keyrings/clock-with-caldav.asc > /dev/null
sudo chmod 0644 /etc/apt/keyrings/clock-with-caldav.asc
. /etc/os-release
echo "deb [arch=$(dpkg --print-architecture) signed-by=/etc/apt/keyrings/clock-with-caldav.asc] https://rickonono3.github.io/clock-with-caldav/apt/ ${VERSION_CODENAME} main" | sudo tee /etc/apt/sources.list.d/clock-with-caldav.list
sudo apt update
sudo apt install clock-with-caldav
```

Signing-key fingerprint: `38A1B98615D2C1807C734179AA6635B68428DCE7`.

To update later:

```sh
sudo apt update
sudo apt install clock-with-caldav
```

### Fedora

On Fedora 44, install the Copr command, enable the repository, and install:

```sh
sudo dnf install -y dnf5-plugins
sudo dnf copr enable -y rickonono3/clock-with-caldav
sudo dnf install clock-with-caldav
```

To update later:

```sh
sudo dnf upgrade --refresh clock-with-caldav
```

### Arch Linux

Download and install the released x86_64 package:

```sh
sudo pacman -Syu --needed curl
curl -fLO https://github.com/RickoNoNo3/clock-with-caldav/releases/download/v0.2.0/clock-with-caldav-0.2.0-1-x86_64.pkg.tar.zst
curl -fLO https://github.com/RickoNoNo3/clock-with-caldav/releases/download/v0.2.0/SHA256SUMS
sha256sum --check --ignore-missing SHA256SUMS && sudo pacman -U ./clock-with-caldav-0.2.0-1-x86_64.pkg.tar.zst
```

To update, repeat the download, checksum, and installation steps using the filenames from the latest [GitHub Release](https://github.com/RickoNoNo3/clock-with-caldav/releases). AUR publication is tracked in [TODO](#todo).

The Releases page also provides `.deb`, `.rpm`, source archives, and checksums. Manual package installation, source builds, and development instructions are in the [Developer Guide](doc/DEV_GUIDE.md).

---

## Connecting Accounts

Open the calendar menu (`F10` or the top-right menu button) → **Accounts**, then click **Add account**:

| Entry | Required Input | Notes |
| --- | --- | --- |
| **Google** | Account email address, optional name | Signs in via browser OAuth 2.0 and discovers calendars automatically. See the [setup requirements](doc/DEV_GUIDE.md#oauth-prerequisites). |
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
| Duplicate an event | Right-click → **Duplicate** to keep the time, or hold `Ctrl` and drag to a new slot. Review the copy and click **Save**. For recurring events, this copies only the selected occurrence. |
| Change a recurring series | Choose **Entire series** or **This and future occurrences** under **Apply to** beside **Recurrence rule**, then click **Configure…**. |
| Reschedule or resize an event | Drag the event or its top/bottom edges (drag to the left/right view edge to turn pages across periods) |
| Save changes in the event editor | `Ctrl+S` or click **Save** |
| Configure language, background sync & reminders | **Calendar menu → Preferences** |

Month view shows four to six full weeks, based on your first day of the week. Each week gets an equal share of the available height. On busy days, click the remaining event count to see the full agenda.

Adjusting **Start** automatically shifts **End** by the same offset to preserve the event's duration until you manually edit **End** in that dialog.

---

## License

Original code in **Clock with CalDAV** is licensed under the **GNU General Public License v3.0 or later (`GPL-3.0-or-later`)**; see [`LICENSE`](LICENSE).

Code derived from the Xfce Panel Clock plugin and panel utilities (`src/panel/`, `common/`) and OAuth/WebDAV helpers referenced from Evolution Data Server and GNOME Online Accounts retain their upstream copyright notices and license terms; see [`COPYING.GPL-2`](COPYING.GPL-2), [`COPYING.LGPL-2.1`](COPYING.LGPL-2.1), [`AUTHORS`](AUTHORS), and [`docs/OAUTH_REFERENCES.json`](docs/OAUTH_REFERENCES.json).

---

## TODO

**Native repositories: AUR, Ubuntu PPA, Fedora Copr, and Debian APT. Official distribution inclusion follows distribution review.**

- [x] Publish GitHub release downloads for supported systems and architectures.
- [ ] Publish the stable Arch Linux AUR package.
- [x] Publish Ubuntu / Xubuntu packages through the PPA.
- [x] Publish Fedora packages through Copr.
- [x] Provide a signed Debian 12 / 13 APT repository for amd64 and arm64.
- [ ] Pursue official distribution repository inclusion.

Build targets, package generation, and release automation are described in the [Developer Guide](doc/DEV_GUIDE.md#release-automation).
