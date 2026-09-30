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

Click **Connect**, pick the Sting Charger's first USB-CDC port (the one
carrying the host protocol, `USB_CDC_REPORT_PORT` - **not** the
UART-bridge port) from the browser's port picker, at 115200 baud (set
automatically).

## What it does

- **Channels table**: a Charging/Monitoring/Idle status badge per channel,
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
- **Measure all**: runs `MEAS` on every channel in sequence.
- **Start/stop charging selected**: checks channels then sends a single
  `CHARGE` command with the resulting bitmask.
- **Ping**: round-trip latency check.
- **Log**: every line sent and received, plus unsolicited `!MEAS`/
  `!SCAN_DONE` events from a button-triggered channel scan on the board
  itself, shown live alongside anything the web app requested.
