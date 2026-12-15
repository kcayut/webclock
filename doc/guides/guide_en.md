# WebClock English Guide

See the [installation guide](../installation.md) (Traditional Chinese) for all three installation methods and self/managed activation.

For home-screen shortcuts, fullscreen and keeping the screen awake, see [display device setup](display-devices.md), including [iPad mini 1/iOS 9](display-devices.md#ipad-ios9) (Traditional Chinese).

## Administrator sign-in and device authorization

Existing installations remain in self mode. To enable per-device isolation, stop all writers and make a host backup using the steps below, then run `./venv/bin/python scripts/manage_auth.py --state-dir /path/to/webclock_state setup --username admin --enable-managed` as the service user. Enter a password of at least 12 characters interactively. Use the actual state path, restart, and sign in at `/admin` over HTTPS. The old `--enable-managed-test` flag remains compatible; no mode change occurs without an explicit flag. Existing data and individual enrollments remain. Displays using only self-reported IDs or shared tokens need a new six-character code. For a device-by-device review at first setup, use the host setup code at `/setup`. `reset-password` uses the same state path and revokes all admin sessions. Sessions last at most 8 hours; signing out does not revoke independent device credentials.

Unenrolled managed clocks still display time/date but receive no private events or alarms. An admin session does not grant device access, and an invitation cannot sign in as an administrator. See the [B0–B1 contract](../development/b0-b1-contract.md) for storage and authorization boundaries and the [device API](../api/server-api_en.md) for current endpoints.

Full host backups contain unencrypted credentials. Historical restore rotates session/invitation secrets, clears sessions/attempts, closes invitations and invalidates device credentials while retaining groups/content and observation records. A managed target cannot become anonymous through an old backup. Immediate update rollback preserves current authorization data; unsupported older code stays stopped for host recovery. The management version-1 export remains settings and notes only.

### Switching accounts or changing server mode

Use **My account → Switch account** to sign in as another user. This leaves the server mode and paired clocks unchanged. Administrators can review a server-wide change at `/mode`. Select the shared account for self mode, verify your administrator credentials and choose **Preview impact**. Filter by user, device or group. Keep eligible connections active, pause them with selected read-only copies, or revoke them. Review the confirmation before removing copies. Offline devices can report back later.

A mode change signs out management sessions and invalidates unused invitations. Each account keeps its data. Unexpired mobile and API credentials can resume in their original account and mode. Open **Manage current access** to resume a manually paused link or inspect pending clear confirmations. Revoked links need a new credential. Use the existing memo audience for all screens to include unpaired clocks. Only publish content suitable for everyone who can open the clock.

### Groups and device enrollment

1. Create a group in `/schedules#devices`, or explicitly confirm initialization of the default group to import existing display settings and content selections. New groups select no content.
2. Choose inheritance or an override for each display field, select existing calendars, reminders and alarms, then save. Explicit `false`, brightness `0`, and empty content selections are preserved. Alarm schedules use Taiwan time independently from the group's display timezone.
3. Generate a six-character invitation with a capacity of 1–100 devices (default 5), valid for 10 minutes. The panel shows expiry and remaining slots. Plaintext appears only after generation. Switching groups or reloading does not invalidate it, but you must regenerate to view a code again. Closing or regenerating an invitation leaves existing members unchanged.
4. Open `/` on the same server in the target browser and choose **Join a display group**. After the cookie check succeeds, enter the code. The browser receives its own device identity and applies the group automatically. You can also scan the QR code or copy the join link shown with the invitation; the clock page fills in the code, and you confirm with **Join**. Enrollment is unavailable from public Pages or another origin's clock.

Expand calendars by **source → recurring series → occurrence**. Selecting a whole source or series includes future events; its children appear checked and disabled, so clear the parent before selecting individual items. The catalog covers the next 366 days; saved selections outside that range remain, and read failures do not clear selections. Shift-click another enabled item at the same level to apply its new checked state to the visible, enabled items between the two selections. Reminder and alarm lists support this too.

Periodic refresh, group/language changes, slow saves and read failures preserve drafts and input focus within the current page. A full page reload does not retain unsent drafts or invitation codes. Member authorization and last observations are shown separately; missing reports remain unknown. Choose **Revoke access** for an individual member and confirm. Device cards can move members to an enabled group belonging to the same owner, or disable/resume device access. A group with members cannot be deleted.

An enrolled clock can use **Leave group** in its connection panel. After leaving or administrative revocation succeeds, the device disappears from both member and device lists. Its old credential becomes invalid immediately, and rejoining requires a code. Other devices and local reminders remain unchanged; the original invitation’s used slot is not refunded. Offline devices still follow the lease of at most 300 seconds, so immediate remote clearing is not guaranteed. A save failure does not count as success.

Expand **Display settings for this device** in its card to override brightness, black screen, timezone, 12/24-hour format and display language. Night mode is inherited or overridden as a complete set. Each field shows the server's effective value and source, which is not confirmation that the device applied it. Save **Inherit group** to remove an override and follow later parent updates. Moving groups preserves device overrides and recalculates inherited values. Polling, management language changes and failed saves retain drafts. A changed device or parent revision rejects stale saves; review the values before confirming that reload may discard the draft. This requires individual device identity; legacy self-reported IDs cannot configure overrides.

Expand **Content assignments and preview for this device** in the same card. Calendars, text reminders and alarms each offer **Inherit group** or **Custom**. A custom list replaces that category’s group list; an empty list supplies none. Calendar sources, series, occurrences and exclusions form one inherited or replaced selection. Saving inheritance removes the override. Moving preserves explicitly saved device selections and recalculates inherited categories from the new group without copying the former group’s lists. The preview shows server-effective items and their sources, not proof of display or ringing. Deleted references do not grant other content; selections use existing IDs and do not modify shared calendars or alarm definitions.

Shared display settings, group settings, per-item group assignments and device content saves check their loaded versions. A change elsewhere rejects the stale save and retains the draft. Confirm discarding it before loading the latest settings and editing again. Polling and language changes retain drafts, as do edits made while a reload is pending. Full host backups preserve device overrides, while historical restoration still invalidates old credentials. Admin JSON backups do not include group or device settings.

An enrolled clock receives display settings resolved as device > group > shared defaults; each content category uses its explicit device selection or its group assignment. During a short outage, private data loaded in this session may remain until its authorization lease expires, at most 5 minutes. Confirmed authorization failure or lease expiry clears private events and queued alarms and stops current browser ringing; time/date and browser-local reminders remain available. This does not guarantee offline reopening or background/lock-screen alarms. First-generation iPad mini/iOS 9 and the new identity flow in ESP firmware require separate acceptance.

[README](../../README_en.md) · [繁體中文](guide.md) · [日本語](guide_jp.md) · [Device API](../api/server-api_en.md)

## Public clock

Open the [WebClock public clock](https://kcayut.github.io/webclock/) directly. No account or server is required. Time and timezone follow the device; the date and weekday are displayed in Traditional Chinese. Landscape orientation is recommended. In iPad Safari, use **Share → Add to Home Screen** for quick access.

WebClock was originally designed for the first-generation iPad mini and keeps the clock page simple for old tablets. Adjust Auto-Lock and screen brightness in the device settings when using it as a persistent display.

For a server-free offline copy on a computer, [download and extract the ZIP, then open its top-level `index.html`](../installation.md#offline-download), keeping the adjacent `static` folder. On tablets, wait for “已可離線開啟” at the bottom of the public clock, then test reopening the same URL or home-screen icon without a connection. Cache removal requires online setup again. iPad mini 1/iOS 9 can keep an already loaded foreground page ticking, but cannot use this cache to reopen offline. See [download and offline instructions](../installation.md#no-server) for the full steps and device limits (Traditional Chinese).

## Self-hosting

The self-hosted version provides these routes:

- `/`: clock page.
- `/admin`: display settings, calendars, text reminders, backup, and restore.
- `/schedules`: browser alarms and device sync status.

Docker uses host port `80` by default. The Linux installer and manual run default to port `5000`. See the [installation guide](../installation.md) for commands. Basic `.env` settings are:

```env
PORT=5000
HOST=0.0.0.0
WEBCLOCK_LANGUAGE=en
```

`WEBCLOCK_LANGUAGE` sets the initial display language: `zh-TW`, `en`, or `ja`. The management sidebar changes only the management language for the current browser session, preserving drafts without changing any clock. **Default display language** in `/admin` saves the global display choice to `webclock_state/settings.json`, overriding the deployment default. Each group can inherit it or select its own display language.

The sidebar groups links under **Daily use**, **Clock settings** and **System**. Open **Sound & effects**, **Accounts & security**, **Backup & updates** or **Diagnostics** to switch between related pages above the content. On desktop, the button beside WebClock collapses the sidebar to icons. Your browser remembers this choice. On phones, tap **Menu** to see the labels.

At the bottom of the sidebar, choose the sun for **Light** or the moon for **Dark**. The selected icon is highlighted; light is the default. Navigation and content share the same palette. The choice stays in this browser’s same-origin `localStorage`, shared by `/admin` and `/schedules` and retained on reopening. It does not change the main clock or server display settings. Theme changes do not reload the page, so unsaved form values remain.

Enter calendar URLs in the admin page, not in `.env`. Existing installations may continue using `ICAL_URL` until calendar sources are first saved in the admin page.

<a id="rlcd-voice"></a>

## RLCD voice commands

Pair your device with WebClock over HTTPS and enable transcription on the server. On the device, go to **Voice settings → Voice control → Send when paired**. Say “Hey Jarvis” or your own wake phrase. When **Listening** appears, try one command.

- **Clock** — “Open clock”
- **World clock** — “Open world clock”
- **Alarm** — “Open alarm” shows the list
- **Calendar** — “Open calendar”
- **Timer** — “Open timer” shows the page. “Start a timer for 30 seconds” starts the countdown.
- **Pomodoro** — “Open Pomodoro” or “Start Pomodoro”
- **Stopwatch** — “Open stopwatch” or “Start stopwatch”
- **Device settings** — “Open device settings”
- **Voice settings** — “Open voice settings”, then select **Voice commands** for examples.
- **Muse** — Use the buttons to open Muse. It has its own voice service.

You can also say “Next page”. Opening a hidden page by name leaves it hidden in the page list. Finish any edits, recording or pairing and dismiss ringing alerts before switching pages.

### Using the buttons

- **Calendar** — Tap the left button to open **All memos** and tap again to turn the page. You can read the list while it syncs. Long titles scroll together. The list shows up to 56 reminders and events over 30 days starting today. A **+** beside the page number means more items are available on the server.
- **Timer** — When the timer is ready, select **Choose time**. Press the right button on **04:30** or **12:30** to start. Choose **Add / edit presets** and then **+ Add preset** to save another time. You can save six presets and run three timers at once.
- **Pomodoro** — Before the first round, open **Presets** to save up to six combinations of focus, short break and long break times. Voice commands use the last combination you chose.
- **Stopwatch** — Press the left button to start, pause or resume. To reset while paused, hold the right button, release it and press it again.
- **World clock** — Use **Cities and order** to arrange up to six cities in different time zones. You can show the date and time difference independently.

### Multiple timers and command previews

- Run up to three timers. On the timer page, press the left button and select **+ Add timer**. Use the number alone or pick Noodles, Tea, Laundry, Oven or Nap.
- Try “Start a tea timer for 3 minutes” and “Start a laundry timer for 10 minutes”. Say “Start another timer for 3 minutes” to add one of the same length.
- With multiple timers, specify a name or number. Try “Pause timer 2” or “Resume the laundry timer”. “Cancel the laundry timer” resets it and keeps the name.
- Open **Voice settings → Test and recordings → Command simulator**. Type a phrase or record or upload audio, transcribe it and select **Use in simulator**.
- Choose a device and sound context, then select **Simulate**. Previews cannot control a device or save a schedule. Only eligible phrases that miss the fixed list can go to the LLM, and only if you select the checkbox.

Changing the device language keeps the selected model. For Wyoming, set `language` to `device` in the transcription settings to follow the device language.

## Calendars and text reminders

Under **Calendars & reminders** in `/admin`, expand **Calendar source settings** to add named Google, Apple iCloud, or other ICS sources. Multiple sources are supported. URLs remain masked until the eye button is pressed and are masked again after saving.

Source settings and clock display selection are saved separately. Hiding a source does not delete its URL or change alarm source selection. URLs are stored in `webclock_state/calendar.json` and are excluded from the public clock, status APIs, and JSON backups downloaded from the admin page. Never commit this file or private URLs to a public repository.

### Select events and display windows

Expand a calendar under **Sources shown on the clock** to select individual occurrences or a recurring series. Shift-click selects a range at the same level. After saving, selected events join manual reminders in the **Current list**, ordered by event time. A series shows its next occurrence; the event catalog covers the next year.

Events appear on their event day by default. Open an item’s display window to start showing it a chosen number of days, hours, or minutes beforehand, ending at the event end or the end of that day. Individual occurrences also support explicit start and end date-times. Series windows are recalculated for each actual occurrence, including rescheduled events. Windows include the start, exclude the end, and use the management display timezone. These settings affect WebClock display only, leaving the original calendar and alarms unchanged. Groups still receive only their own selected content.

Each note, calendar item, and alarm lists its assigned groups on the right. In its editor, choose individual groups or **All current groups**, then **Save applied groups**. Group assignment is saved separately from other edits and does not automatically include groups created later. Partial series assignments are labeled and remain unchanged unless edited. An individual event can be removed from a group even when the whole calendar is selected, preserving other and future events. Device management offers **Select all current reminders**; alarms appear below reminders.

### Apple iCloud

1. Open [iCloud Calendar](https://www.icloud.com/calendar/) and sign in.
2. Open the calendar information button, enable **Public Calendar**, and copy the link.
3. Paste the `webcal://` or HTTPS link into WebClock and save it.

WebClock refreshes the read-only source about every five minutes. It does not need Apple credentials and does not sync the Apple Reminders app. Anyone with the public link can read the calendar, so use a separate calendar containing only items intended for the clock and stop public sharing when it is no longer needed. Masking the URL on screen does not change its access permissions.

### Memos and public broadcasts

Under **Calendar and memos → Memos**, enter the text, display window and delivery recipients. Edit, pause or delete existing memos in **Current List**.

- **All paired devices** is the default. It covers authorized devices on this account, including ungrouped devices and devices paired later.
- **Specific groups or devices** follows current group membership or the selected device identity.
- **All screens (public)** reaches anyone who can open this server’s clock, including unpaired browsers, **Open clock** and devices on other accounts. Only active administrators can publish in managed mode. Keep private information out of public memos.

After updating the server, reload the clock page on the iPad. Public memos require no pairing. Existing assignments stay unchanged until you edit them. Reconnecting clocks receive only currently visible memos. Desk clocks respect their local display preferences.

Manual reminders can use a specific date and time or a daily/weekly display window. No selected weekday means every day. An overnight window belongs to its starting day. Start and end cannot be equal; clear both fields to remove the window. Windows include the start, exclude the end, and use the admin timezone.

Expired reminders are hidden rather than deleted. Pausing preserves the content but stops display until resumed. During a brief server disconnection, the loaded clock continues with saved display settings and browser-local reminders; calendars and server reminders return after reconnection.

### Targeted text reminders

With **Specific groups or devices**, a device matching two selections displays the memo once. If you clear all selections and confirm, no device receives the memo. Older memos using **Keep existing assignments** still follow group or device settings. In self mode they can also appear on the shared clock when local memos are enabled.

Targeted reminders appear in the event list and next-event countdown like any other reminder. They are excluded from the server-local calendar source and from the group content assignment catalog. Reminders have no separate expiry time; use the display window, pause, or delete to stop showing one. An editor retains deleted targets with a warning until they are deselected and saved.

### Browser-local reminders and the connection panel

Open the connection panel with the connection-status button on the clock. Enter reminder text and an optional time, then add or delete it. These reminders stay in `localStorage` for the current site and browser and appear when the server is unavailable. The time is display text: it does not play a sound or hide the reminder afterward. New reminders have no date and remain until deleted; edit by deleting and adding again.

Browser-local reminders are not uploaded, shared across devices, or included in server backups. Clearing site data removes them. They are separate from the server's **Local reminders** source in `/admin` and cannot drive calendar-linked alarms. After reconnection, the clock displays server events and reminders again; browser-local items remain in the panel.

The same panel saves the Server URL; use **Reconnect now** to test it. Saving alone does not confirm a connection, so check the reported status. Opening the clock at another origin uses separate site storage. Saving local reminders and reopening offline are separate capabilities; offline reopening still requires the cache conditions below.

## Calendar-linked alarms

Each alarm can independently select one or more calendar sources, including server-local reminders from `/admin`:

- **Alarm at event time:** trigger 0–1440 minutes before a timed event; all-day events are ignored.
- **Alarm if the day has an event:** trigger at the alarm's fixed time when any selected source has an event that day; all-day and multi-day events count.

Alarm selection is independent from clock display selection. Calendar-linked alarms do not use separate repeat or holiday conditions; the selected calendars determine ring dates and count. A failed or removed source produces no alarms, while other readable sources continue to work.

After selecting sources, you can target one event and choose an occurrence or the entire recurring series. Without a target, the alarm follows all events from the selected sources. Occurrence links keep the original event identity across rescheduling and do not switch to another event after cancellation; series links follow that series. Subscription changes may take up to about five minutes to refresh; check the next-ring preview afterward.

## Browser alarms on iPad

1. Add an alarm in `/schedules`, choose its ring trigger and time, then choose once, every day, weekly, workdays, holidays, or specific dates under Repeat. Only weekly shows weekday controls, and only specific dates shows the date list. Use Selected groups and Selected devices to target groups or devices; when selected, the alarm is shown only on those targets, otherwise group-content assignment applies. Choose Bell, Classic Beep, Morning Piano, Chime, Melody, Woodland Marimba, Harbor at Dawn, Neon Beat, Café Jazz, Steel Tide, Morning Birdsong, Rooster Crow, School Bell, Wake Up in Chinese, English, or Japanese, and Silent. Each alarm has its own 0–100% volume, defaulting to 100%; preview uses the same volume, and 0% keeps visual alerts only.
2. Daily, weekday, and explicit-date rules may skip Taiwan holidays; make-up workdays remain workdays. Holiday-only and skip-holiday rules cannot be combined.
3. On the iPad clock page, tap the bell to enable audio and confirm the short sound. Enable it again after every reload or reopen.
4. When an alarm fires, tap twice to dismiss only this occurrence on the current page. The schedule and other devices remain active. Each alarm rings for 10 minutes by default. Use Advanced settings to set an automatic stop after 1–60 minutes.

Keep Safari in the foreground with the screen on, and check volume and mute settings. iOS may interrupt web audio and timers after screen lock, app switching, or tab switching, so background and locked-screen alarms are not guaranteed. Silent alarms still show the alarm message. Under **Sound & effects → Sound settings**, preview every tone. Under **Sound & effects → Flash and vibration**, configure the screen border and vibration for web clocks.

The page refreshes each alarm's next occurrence about every 15 seconds. A loaded next occurrence can fire during a short disconnection, but reopening the page or loading later occurrences requires a connection. Alarms processed more than 60 seconds late are not replayed. Dates outside holiday-data coverage remain unknown rather than guessed.

Under **Sound & effects → Sound settings**, choose an MP3, WAV, M4A, M4R, or OGG (up to 8 MiB and five minutes). The full track is selected and named after the file. You can rename it, drag either end of the same timeline or enter seconds, then preview and save the selection. The server receives only the selected WAV and checks its format, length, and size. Each account can keep eight clips. Choose the clip in the alarm editor. In Sound settings, select its name to rename, duplicate, trim a copy, or delete it. Use the checkboxes below to delete multiple clips. Use unprotected AAC for M4A/M4R. OGG imports depend on the codec support in the uploading browser.

## Next event, pause, and resume

The `/schedules` summary shows the next alarm. Its add/edit window shows current Taiwan time, the next ring, and time remaining. The main clock still cycles event/reminder text without an event countdown. Previews and countdowns do not prove execution or successful ringing.

Turning off a fixed-time recurring alarm offers a one-occurrence pause or permanent disable. A one-occurrence pause shows the skipped time and a resume countdown. After that skipped time, the enabled display returns and the next ring still follows the original rule. Turn it on during the pause to resume early; a permanently disabled alarm needs manual re-enabling. Date-based and calendar-linked alarms offer **Skip next** in the editor. Another date cannot be skipped while a future skipped occurrence is still pending.

## Device sync status

Open `/schedules#devices` to see devices. Managed mode lists current authorizations, including devices that have not reported yet. Each card shows the effective and reported names, type, registration/last-report times, firmware and revisions, and capabilities with their report time. Save a nonblank administrator name of at most 100 characters; later device registration and reports do not overwrite it. Clearing that name is not currently supported. Missing reports appear as **Unknown**; a capability is unsupported only when the device reports `false`. These observations do not establish hardware validation.

**Request sync** only queues a server command. The device polls by reporting its status, receives `sync`, downloads, validates, and saves data, then sends an ACK. The page distinguishes no request, waiting for confirmation, device-confirmed, and confirmation timeout, with request and acknowledgement times. After 300 seconds without ACK it shows a timeout, but the command remains and a matching late ACK can still confirm it. Repeated requests reuse the same command and original request time; an offline device cannot complete immediately.

If refresh fails, the page keeps the last successful list and marks it as not updated. Automatic list updates every 15 seconds and in-page language changes preserve unsaved name drafts, input focus, and text selection; reloading or reopening the page does not preserve drafts. `online` only means a report arrived within 120 seconds. Neither ACK nor reported revisions prove successful ringing or display updates. See the [device contract](../api/server-api_en.md#status-and-command-acknowledgement).

Schema 3 devices enrolled with a code authenticate with individual credentials. Their cards offer **Revoke access**; before the first report, naming and sync are unavailable but revocation remains available. Legacy self-mode devices use self-reported IDs and the shared `DEVICE_API_TOKEN`; their observations appear in the initially collapsed **Legacy devices / history** section at the bottom, without individual revocation. Its open/closed state survives automatic refresh and language changes within the page. Existing residual observations without a source marker are not automatically deleted based on guesses. Observations do not establish authorization. Opening the clock page alone does not enroll a device. Disabling retains credentials and observations; resuming allows the original credential to reconnect. Moving preserves device ID, name, capabilities and ACK without consuming another invitation slot. Invalid or restored credentials marked for re-enrollment cannot be resumed: remove access and enroll again. A disabled group still blocks private content.

## Night mode and offline use

Choose 24-hour or 12-hour (AM/PM) time under **Display settings → Time format**. The setting applies to clock, alarm, calendar reminder, and night-mode time displays and inputs. The default remains 24-hour time; switching formats does not change the actual scheduled times.

**Display settings → Clock style** offers Classic large, Flip clock and Seven-segment clock. The two new styles use lightweight CSS, ES5 and static DOM, and are listed as legacy Safari compatible designs. The page has one fixed-sample preview. Each style has dark and light palettes; the color mode control sits beside the Clock style heading and switches all three thumbnails to the matching variant. Choose Dark or Light; legacy Follow style values keep displaying in dark. Selecting a card or color mode only changes the draft; **Save style** writes the server value. A successful save means the server value changed, not that every display has synchronized. Resolution is device → group → shared default, with inherit/custom controls on group and device pages; restoring inheritance removes the override. First-generation iPad mini/iOS 9 hardware acceptance remains outstanding and cannot be replaced by desktop emulation.

Automatic night mode can set a daily start time, restore time, dim level, or black screen. It changes only the web page, not the hardware backlight or Auto-Lock setting. Manual black screen takes priority.

The clock starts basic time, date, and weekday rendering before connection, alarm, and offline-cache features. An already loaded page running in the foreground continues ticking through connection failures, rejected API requests, or optional-feature errors; unavailable browser storage does not block the basic clock. Invalid browser/API display settings are rejected as a whole, retaining the last valid settings or defaults on first load. After changing the Server URL or reconnecting manually, delayed responses from the previous connection cannot replace the current state.

Connection and offline-cache details stay inside the manually opened connection panel. Network or cache failures do not automatically show warnings or open the panel over the clock. Deliberate brightness 0, manual black screen, and night black screen remain effective while underlying time continues updating. This fallback does not imply execution when the OS suspends the browser, locks the screen, or the page has not loaded yet.

Offline reopening of the self-hosted clock requires HTTPS or localhost and a compatible browser. Plain `http://LAN_IP` cannot prepare the offline cache, although an already loaded page can continue ticking. The cache contains only the clock shell and display assets, never admin pages, APIs, private calendars, or server reminders.

## Backups, data, and updates

The admin page can download and import JSON backups. After validation and confirmation, an import replaces server display settings and manual reminders. Limits are 1 MiB, 1,000 reminders, and 1,000 characters per reminder. Pre-import data is stored in `webclock_state/before-import.json` and replaced on each import.

Admin version 1 JSON backups still contain only settings and manual reminders. They exclude smart schedules, devices, private calendar URLs, `.env`, and browser-local reminders; the existing import and `before-import.json` behavior is unchanged.

### Damaged server display settings

If `settings.json` contains invalid JSON, UTF-8, or display values, the server logs the path and error type and starts with normal display, 100% brightness, UTC+8, the deployment language, 24-hour time, and no night mode. The entire invalid object is ignored; startup leaves the original file untouched and cannot recover a last valid state that was never saved elsewhere. Valid brightness 0, manual black screen, and night settings remain supported.

Save display settings again or import a valid version 1 backup to repair them. Before replacing `settings.json` atomically, the server preserves the exact damaged bytes in a unique `settings.corrupt-*.json` in the same directory, with permissions 600. If preservation or saving fails, the request fails and the original settings file and in-memory state remain unchanged; failed imports retain the existing reminder rollback behavior. Host administrators keep these archives; they are not automatically deleted or included in admin JSON exports.

This recovery applies only to display settings. Permission and I/O errors still require repair; damaged authorization state still prevents startup and never enables anonymous management. The updater continues rejecting damaged saved data, so repair settings before retrying an update.

### Complete host-side data backup and restore

On Linux/macOS, run `scripts/backup_clock.py` with Python that already has the WebClock dependencies installed. It preserves the current single data space: `.env`, legacy `manual_notes.json`, default and custom state directories, and a custom reminder file, including smart schedules, devices, and `calendar.json` stored there. Source code, venv, runtime environment overrides, systemd units, Docker configuration, and browser localStorage are excluded. Preserve those separately and prepare matching source and dependencies when moving hosts.

**Before creating or restoring a backup, stop every service, container, and other process that writes this data.** `--stopped` is your confirmation; the tool does not stop or start services. Run the following from the installation directory with an account that can read and write the data; use administrator privileges when required to preserve original ownership. Each backup and pre-restore directory must be new and must not overlap data paths.

```bash
mkdir -p -m 700 "$HOME/private-webclock-backups"
venv/bin/python scripts/backup_clock.py create "$HOME/private-webclock-backups/backup-001" --project "$PWD" --stopped
venv/bin/python scripts/backup_clock.py verify "$HOME/private-webclock-backups/backup-001"
```

When a restore is needed, confirm every writer is stopped before running:

```bash
venv/bin/python scripts/backup_clock.py restore "$HOME/private-webclock-backups/backup-001" --project "$PWD" --stopped --yes --rollback-dir "$HOME/private-webclock-backups/before-restore-001"
```

`create` makes a mode `700` backup directory and mode `600` `manifest.json`, then verifies file contents with SHA-256. `verify` checks only the backup and needs no downtime. **Backups are unencrypted and contain private URLs and credentials.** Store them in a private directory outside the project and restrict access. Inside the project, only names matching `.webclock-backup*` are ignored by Git; arbitrary backup directories are not automatically ignored. Symlinks and special files are unsupported.

Target data paths come only from the target host's effective environment, `.env`, and explicit `--state-dir /target/state --notes-file /target/reminders.json` options, never from the source host's archived paths. If service environment overrides select custom paths, explicitly pass the actual paths to `create` and `restore`. Backups using custom locations require corresponding target locations with the same nesting and relative paths within each data root. The tool adjusts `WEBCLOCK_STATE_DIR` / `NOTES_FILE` only when an archived `.env` exists and target data paths differ, preserving its other settings. If the source used runtime environment variables without an `.env`, restore that environment separately before starting services. For Docker, stop the container first, then run host Python with the dependencies installed and pass host mount paths, not container `/app/...` paths. For Docker volumes, establish the actual host data location first.

`restore` requires `--yes` and a new `--rollback-dir`. It retains a complete pre-restore copy before replacing target data; ordinary content absent from the backup is restored as absent. Authorization markers, secrets and credentials follow the protected-restore rules above and cannot lower the protection mode. It attempts recovery on failure but does not resume automatically after power loss. If recovery is incomplete, keep services stopped and retain the pre-restore copy and `.webclock-restore-*` staging data for recovery. Copies preserve numeric UID/GID. After a privileged restore to another host or an external directory, check that the service account can traverse parent directories and read/write the data. After success, check data, paths, and permissions before manually starting services. This does not establish Raspberry Pi, Docker, or iPad acceptance.

### Updating the application

See the [installation guide](../installation.md#update) for update options. The Linux updater supports HTTP and native HTTPS. Follow that guide to set the verification hostname or private CA when needed.

Before updating a Docker release installation, back up your data and set `WEBCLOCK_VERSION` in `.env` to the desired official Release version (without `v`), then run:

```bash
docker compose pull
docker compose up -d --no-build
```

For a Linux service with the host updater enabled, open **Version updates** (`/updates`) in WebClock. Managed installations require an administrator. Self mode requires the host update key to install. For an older installation or host-side recovery, run this from the installation directory:

```bash
sudo python3 update_clock.py
```

The updater requires a clean Git worktree and a fast-forward update. Before stopping the service, it validates data paths and backs up the Python environment and state. It attempts rollback on failure. If recovery is incomplete, preserve `.webclock-update-*` and its `manifest.json`, `failed-data/`, and `failed-venv/`. Do not edit admin data during an update, and do not treat local tests as proof of Raspberry Pi deployment.

For the first migration from the old updater, keep the old service running and run the following commands from an installation that tracks `origin/main`:

```bash
git fetch origin
updater_file="$(mktemp /tmp/webclock-updater.XXXXXX)"
git show origin/main:update_clock.py > "$updater_file" &&
    sudo python3 "$updater_file" "$PWD"
```

This entry point loads the new updater and switches source only after validation and backup. Do not run the old update script, `git pull`, or overwrite the installation first. A non-Git installation cannot automatically recover overwritten source, and automatic recovery after power loss is not guaranteed.

See the [phase-one acceptance record](../acceptance/phase1-acceptance.md) for local verification, pending iPad mini 1 / iOS 9 checks, and Taiwan calendar maintenance after 2027 (Traditional Chinese).
