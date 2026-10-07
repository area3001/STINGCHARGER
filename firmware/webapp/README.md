# Sting Charger web control panel

A single self-contained `index.html` (no build step, no dependencies) that
talks to a Sting Charger board over USB using the
[Web Serial API](https://developer.mozilla.org/en-US/docs/Web/API/Web_Serial_API),
speaking the host command protocol documented in [`../PROTOCOL.md`](../PROTOCOL.md).

## Running it

Web Serial requires a Chromium-based browser (Chrome, Edge, Opera - not
Firefox or Safari) and a secure context. Either:

- Open `index.html` directly (`file://`) - Chromium treats local files as a
  secure context, so this usually works as-is, or
- Serve the folder locally, e.g. `python3 -m http.server` from `webapp/`
  and open `http://localhost:8000`, if your browser refuses the `file://`
  origin.

Click **Connect** and pick the Sting Charger from the browser's port picker, at
115200 baud (set automatically).

**The picker is only the permission grant.** Once this page has been granted a
port, `getPorts()` hands it back with no dialog and no user gesture, so later
clicks on **Connect** find the device by themselves - and they find the *right*
one even with the program port on, because a port is identified by listening for
the device's `!READY` banner rather than by what the browser can say about it.
Whether the grant survives a browser restart depends on the origin: an `http://`
origin keeps it, and a `file://` one is not guaranteed to, so if the picker keeps
coming back after you quit the browser, serve the folder locally as above. Current firmware exposes only one port - the
`config` port carrying the host protocol (`USB_CDC_REPORT_PORT`) - so there is
nothing to get wrong. If the board has been sent `PROG ON` (see `PROTOCOL.md`),
a second port named `prog` appears alongside it; that one is the raw UART bridge
to the program connector and does **not** speak this protocol.

## What it does

- **Tags table**, one row per position on the charger. Each is labelled by the
  **tag** in it, 1 to 10, with the **protocol channel** that addresses it beside
  it in small type - `Tag 1 ch0` through `Tag 10 ch9`. Both are there on purpose:
  the tag number is what a person is looking at and what the board's own
  documentation counts from 1, while the channel is what the device speaks and
  what every event line in the log says. Showing one while meaning the other is
  how an off-by-one reaches a bug report. The tag number is **taken from the device**,
  which appends `beacon=<n>` to every `!MEAS`, rather than computed here - so this page
  cannot disagree with the firmware about which cell a channel holds, even on firmware
  that numbers channels the other way round. Until a measurement arrives it falls back
  to `n+1`, which is the connected firmware's own rule. Per row: a Charging/Monitoring/Idle status badge,
  its voltage (via `MEAS`, colored the same red/empty - yellow/charging -
  green/full as the board's LEDs), an enable toggle (`ENABLE`), and a
  connect/disconnect button for the external-monitor header (`MONITOR`).
- **Program port** toggle in the connection bar, showing whether the device's
  UART pass-through port is on and switching it (`PROG`). Because adding or
  removing a USB port means re-enumerating, **this drops the app's own
  connection every time** - the button says so. The app waits for the device to
  come back and reopens the port by itself, needing no new permission since the
  browser already granted it.
  Which port to reopen is not obvious: Web Serial's `getInfo()` reports only the
  USB vendor and product IDs, which both of a composite device's CDC functions
  share, so there is nothing to choose between them up front. The app does not
  guess and does not probe - probing would mean writing into the program port,
  which bridges the UART bus shared by all ten tags, and those bytes would reach
  every beacon. Instead it **listens**: the device sends `!READY config 10` about
  55 ms after a host opens its protocol port (see `PROTOCOL.md`), and the program
  port, being a transparent bridge, says nothing. So each candidate is opened in
  turn and identified in silence.
  If that fails it asks you to press **Connect** - which itself tries the same
  silent identification before falling back to the browser's picker - and a
  manual pick is checked the same way, with a `PING` as a fallback for a browser
  that doesn't raise DTR on open. Pick the program port by mistake and you are
  told so, rather than being left looking at what seems like a dead board.
- **Firmware version** of the connected board, beside **Connected** and in the
  flash panel, read from the `!READY` banner's `fw=` field, or with `VERSION` if the
  banner was missed. When the page offers published firmware (below), the panel also
  says whether the board already runs it. A board on firmware from before version
  reporting is shown as such.
- **Flash firmware** over USB. Pick a `.bin` (`.hex` and `.elf` work too), or use the
  **published firmware** (below), and press **Flash**. With the board connected, no
  buttons are needed: it is asked to reboot into WCH's ISP bootloader with the
  `BOOTLOADER` command, the image is written and verified, and the reset at the end
  brings the application firmware back up - after which the app reconnects itself.

  **The first flash of a board needs the buttons**, because a board without this
  firmware has no `BOOTLOADER` command to answer. The same goes for one whose
  firmware does not run or does not enumerate. Press **Flash** while disconnected:
  the device dialog opens. Then switch the board off with SW3, hold SW2, switch it
  back on, release SW2, and pick the WCH device. The bootloader times out within a
  few seconds, which is why the dialog is opened first. The USB cable stays plugged
  in throughout. In this path nothing ties the write to a particular board, so
  keep other CH32 boards unplugged. A write is refused unless the
  bootloader reports `0x5623`, the CH32X035G8U6. That is checked as the raw
  `(chipId, deviceType)` pair rather than by name, because `wchisp-web`'s built-in
  chip database has no entry for this part and prints it as `Unknown[0x5623]` - a
  name check rejects the very chip this firmware is built for.

  **That check establishes the part, not the board.** Any other CH32X035 reports
  the same values and would pass it. What ties the operation to this board is the
  step before: `BOOTLOADER` is sent over the port that answered this protocol, so
  the board that reboots into ISP is certainly the charger. The hole that leaves is
  a *second* board already sitting in ISP, which the browser's device dialog cannot
  distinguish - so unplug other CH32 boards before flashing, which the panel says
  too.

  Two notes on how this is put together. The ISP work is done by
  [`wchisp-web`](https://www.npmjs.com/package/wchisp-web), loaded from a CDN at a
  pinned version with an integrity hash rather than committed to this repository:
  it is **GPL-2.0-only** and this repository is MIT, so shipping the file here
  would make the combined page GPL-2.0 as well. The cost is that the flasher alone
  needs network the first time; if the script does not load, it says so and the
  rest of the page is unaffected.

  The second note is about the browser's permission model, which is the only
  genuinely awkward part. WebUSB's `requestDevice()` must be called from a user
  gesture, and at the instant of the click the bootloader does not exist yet - the
  board is still running the application, so there is nothing to grant permission
  to. So the device chooser is opened *before* the board is rebooted, which reads
  backwards but works: the chooser is live, and the bootloader appears in the list
  while you are already looking at it.

  **The chooser appears on every flash**, and that is not a shortcut left untaken.
  `getDevices()` would skip it, but only for a device the browser still holds
  permission for, and the WCH bootloader carries no USB serial number - every time
  the board re-enters ISP the browser sees a new device and the previous grant does
  not apply. This was measured rather than assumed: an earlier version of this panel
  remembered the grant and skipped the dialog, and the skipped attempt failed every
  time with nothing permitted to open.
- **Measure/monitor/charge exclusivity** (see `PROTOCOL.md`): only one
  channel at a time can be measured or connected to the external monitor,
  and a channel can't be charging while it's being measured or monitored -
  the app mirrors the device's own bookkeeping to reflect this: while a
  channel is being monitored, "Measure" is disabled everywhere (the device
  would refuse it) and that channel's charge-selection checkbox is
  disabled too.
- **Measure all**: runs `MEAS` on every channel in sequence, then fills in
  the **Sheet** column. Tags come off the sheet one at a time, tag 1 first and
  tag 10 last, with none skipped, so every tag below the lowest one reading
  a cell shows as **Cut**. An empty position above that point can't have been
  cut, so it shows as **Dead or bad contact**. A button scan on the board
  fills in the same column from its `!PANEL` event, which is the better
  answer: "Measure all" only has voltages, so it takes a flat cell (which
  reads near zero) for missing, while the board's scan also checks whether
  each cell pulls the charge rail down. Channels the board has taken off the
  charger as cut show as **Idle (cut)** in the Status column, even if they
  are still selected for charging.
- **Start/stop charging selected**: checks channels then sends a single
  `CHARGE` command with the resulting bitmask. The checkbox in the table
  header selects or deselects every channel at once (except a monitored one,
  which can't be charged), and shows a dash when only some are selected.
- **Ping**: round-trip latency check.
- **Log**: every line sent and received, plus unsolicited `!MEAS`/
  `!PANEL`/`!SCAN_DONE` events from a button-triggered channel scan on the board
  itself, shown live alongside anything the web app requested.

## Publishing firmware next to the page

When `index.html` is served from a website, the flash panel can offer the matching
firmware itself, so nobody has to download a `.bin` first. It looks for
`firmware.json` in the same folder as the page:

```json
{"file": "stingcharger-0.1.0.bin", "version": "0.1.0", "commit": "fed79c5",
 "date": "2026-10-05", "size": 22820, "sha256": "…"}
```

The page fetches the image the manifest names, checks its size and SHA-256 **when the
page loads**, and offers it only if both match. Any problem is shown in the panel
before anyone presses Flash. Opened as a local file, or from a folder without a
manifest, the option stays unavailable, and the local file picker works as before.

To publish a release, from `firmware/`:

```
git tag -a v0.1.0                 # the release's version; see VERSION in PROTOCOL.md
pio run -e release
python3 webapp/make_manifest.py .pio/build/release/firmware.bin --out publish/
```

Then upload `publish/firmware.json` and `publish/stingcharger-<version>.bin` next to
`index.html`.

The tag's message becomes the summary at the top of the GitHub release, which the
release workflow builds when the tag is pushed. So write it as release notes: a first
line, a blank line, then what changed, for example

```
Keep bad cells off the charger

- EXCLUDE [<mask>] [SAVE] keeps channels off the charger ...
- Web panel: a Charger column ...
```

The workflow adds the file list and the image's SHA-256 below it and leaves the
release as a draft. Without a tag on the current sources, the same steps publish a development
build, `X.Y.(Z+1)-dev+<hash>`.

`make_manifest.py` refuses two cases, because the published name would then claim a
build the image is not:
- **uncommitted firmware sources;**
- **an image that does not carry the version string it is about to be named after.**

It names the image by the same rule `fw_version.py` uses for the version the board
reports (both use `version.py`), which is what lets the panel compare the two.
