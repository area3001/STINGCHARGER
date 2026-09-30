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

Click **Connect**, pick the Sting Charger's `config` port (the one
carrying the host protocol, `USB_CDC_REPORT_PORT` - **not** `prog`, the
UART-bridge port) from the browser's port picker, at 115200 baud (set
automatically).

## What it does

- **Channels table**, labelled CH1 to CH10 - one more than the protocol's
  `0`-`9` channel numbers, which are what the log shows: a Charging/Monitoring/Idle status badge per channel,
  its voltage (via `MEAS`, colored the same red/empty - yellow/charging -
  green/full as the board's LEDs), an enable toggle (`ENABLE`), and a
  connect/disconnect button for the external-monitor header (`MONITOR`).
- **Measure/monitor/charge exclusivity** (see `PROTOCOL.md`): only one
  channel at a time can be measured or connected to the external monitor,
  and a channel can't be charging while it's being measured or monitored -
  the app mirrors the device's own bookkeeping to reflect this: while a
  channel is being monitored, "Measure" is disabled everywhere (the device
  would refuse it) and that channel's charge-selection checkbox is
  disabled too.
- **Measure all**: runs `MEAS` on every channel in sequence, then fills in
  the **Sheet** column. Tags come off the sheet one at a time, CH1 first and
  CH10 last, with none skipped, so every channel below the lowest one reading
  a cell shows as **Cut**. An empty channel above that point can't have been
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
