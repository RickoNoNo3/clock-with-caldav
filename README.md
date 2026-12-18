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

**Clock with CalDAV is not yet available in the official Ubuntu, Debian, Fedora or Arch Linux repositories.** Download the [v0.2.0 release](https://github.com/RickoNoNo3/clock-with-caldav/releases/tag/v0.2.0) package for your system and CPU.

| System | Intel / AMD 64-bit | ARM 64-bit |
| --- | --- | --- |
| Ubuntu / Xubuntu 22.04 | [amd64 .deb](https://github.com/RickoNoNo3/clock-with-caldav/releases/download/v0.2.0/clock-with-caldav_0.2.0-1%2Bubuntu22.04_amd64.deb) | [arm64 .deb](https://github.com/RickoNoNo3/clock-with-caldav/releases/download/v0.2.0/clock-with-caldav_0.2.0-1%2Bubuntu22.04_arm64.deb) |
| Ubuntu / Xubuntu 24.04 | [amd64 .deb](https://github.com/RickoNoNo3/clock-with-caldav/releases/download/v0.2.0/clock-with-caldav_0.2.0-1%2Bubuntu24.04_amd64.deb) | [arm64 .deb](https://github.com/RickoNoNo3/clock-with-caldav/releases/download/v0.2.0/clock-with-caldav_0.2.0-1%2Bubuntu24.04_arm64.deb) |
| Ubuntu / Xubuntu 26.04 | [amd64 .deb](https://github.com/RickoNoNo3/clock-with-caldav/releases/download/v0.2.0/clock-with-caldav_0.2.0-1%2Bubuntu26.04_amd64.deb) | [arm64 .deb](https://github.com/RickoNoNo3/clock-with-caldav/releases/download/v0.2.0/clock-with-caldav_0.2.0-1%2Bubuntu26.04_arm64.deb) |
| Debian 12 | [amd64 .deb](https://github.com/RickoNoNo3/clock-with-caldav/releases/download/v0.2.0/clock-with-caldav_0.2.0-1%2Bdebian12_amd64.deb) | [arm64 .deb](https://github.com/RickoNoNo3/clock-with-caldav/releases/download/v0.2.0/clock-with-caldav_0.2.0-1%2Bdebian12_arm64.deb) |
| Debian 13 | [amd64 .deb](https://github.com/RickoNoNo3/clock-with-caldav/releases/download/v0.2.0/clock-with-caldav_0.2.0-1%2Bdebian13_amd64.deb) | [arm64 .deb](https://github.com/RickoNoNo3/clock-with-caldav/releases/download/v0.2.0/clock-with-caldav_0.2.0-1%2Bdebian13_arm64.deb) |
| Fedora 44 | [x86_64 .rpm](https://github.com/RickoNoNo3/clock-with-caldav/releases/download/v0.2.0/clock-with-caldav-0.2.0-1.fc44.x86_64.rpm) | [aarch64 .rpm](https://github.com/RickoNoNo3/clock-with-caldav/releases/download/v0.2.0/clock-with-caldav-0.2.0-1.fc44.aarch64.rpm) |
| Arch Linux | [x86_64 .pkg.tar.zst](https://github.com/RickoNoNo3/clock-with-caldav/releases/download/v0.2.0/clock-with-caldav-0.2.0-1-x86_64.pkg.tar.zst) | — |

Open the downloaded file with your system’s package installer. For a terminal install, see the [package instructions](doc/DEV_GUIDE.md#install-a-package-file). Verify downloads with [SHA256SUMS](https://github.com/RickoNoNo3/clock-with-caldav/releases/download/v0.2.0/SHA256SUMS).

Right-click the Xfce panel and choose **Panel → Add New Items → Clock with CalDAV**. You can also open the calendar from the application menu.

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

- [ ] Official Debian archive inclusion
- [ ] Official Ubuntu archive inclusion
- [ ] Official Fedora repository inclusion
- [ ] Official Arch Linux repository inclusion

See the [Developer Guide](doc/DEV_GUIDE.md) for build and packaging instructions.
