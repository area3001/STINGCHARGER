# Host command protocol

A line-based, ASCII request/response protocol carried over
`USB_CDC_REPORT_PORT` (USB-CDC instance 0, the port named `config` - see `lib/usb_cdc/README.md` and
`src/main.c`'s `Protocol_Service()`). It lets a host PC drive the four
per-channel operations the hardware supports (measure, enable, charge,
connect to the external monitor header) and also carries the existing
button-triggered channel-scan output, now reformatted as unsolicited event
lines on the same port instead of the old ad hoc `CHn mV` text.

This is deliberately a plain-text line protocol, not a binary framing, so it
stays debuggable with any serial terminal and needs no library on the host
beyond splitting on `\n` - see `webapp/` for a browser (Web Serial API)
client.

## Framing

- Every line (both directions) is ASCII, terminated by `\n` (a trailing `\r`
  before it is tolerated and stripped).
- Lines are at most 64 bytes including the terminator; the device silently
  drops and resyncs on any incoming line longer than that.
- Fields within a line are separated by single spaces.
- The host may send requests back-to-back without waiting for each
  response; the device processes and answers them strictly in order. In
  practice, since every command below is a short blocking hardware
  operation (a few tens of ms at most, same as the existing channel scan),
  a host is expected to wait for a response before sending the next
  request.

## Requests (host -> device)

```
><tag> <CMD> [args...]
```

- `<tag>`: a 1-8 character token (letters/digits/`_`/`-`), chosen by the
  host and echoed back verbatim in the response. Used to match a response
  to its request; a host that sends one request at a time can just reuse
  the same tag, or an incrementing counter.
- `<CMD>`: one of `MEAS`, `ENABLE`, `CHARGE`, `MONITOR`, `PING` (below).

## Responses (device -> host)

```
<tag> OK [data...]
<tag> ERR <code> [message...]
```

Always echoes the request's `<tag>` as the first field (no leading marker -
a response is any line that isn't a `!`-prefixed event, see below). A
request the device can't even parse enough to find a tag gets `- ERR PARSE
...` (`-` as a placeholder tag).

Error codes:

| Code | Meaning |
|-|-|
| `PARSE` | line didn't start with `>`, was missing a tag/command, or used a tag longer than 8 characters |
| `CMD` | unrecognized command |
| `ARGS` | wrong number of arguments |
| `RANGE` | an argument parsed but is out of range (bad channel, mask, or flag) |
| `BUSY` | refused because of the measure/monitor/charge exclusivity rules below |

## Measure/monitor/charge exclusivity

The CH446Q mux only has one `BAT_MON` (`Y1`) and one `EXT_MON` (`Y7`)
output, and a charging channel's own crosspoint would conflict with either,
so:

- **Only one channel at a time can be measured or connected to the
  external monitor.** `MONITOR <ch> 1` automatically disconnects whichever
  other channel was previously monitored. `MEAS` refuses to run at all
  (`BUSY`) while any channel is connected to the monitor - turn that off
  first (`MONITOR <ch> 0`).
- **A channel can't be charging and measured/monitored at the same time.**
  `MEAS` and `MONITOR <ch> 1` transparently disconnect that one channel
  from the charger first (and `MONITOR <ch> 0` reconnects it afterward, if
  it's configured to charge - see below); `CHARGE <mask> 1` refuses
  (`BUSY`) if `mask` includes the channel currently connected to the
  monitor.

Only the requested channel is affected - every other channel keeps
charging (or stays disconnected) exactly as it was. The device remembers
which channels are configured to charge (defaulting to all 10, and updated
by `CHARGE`) so a `MEAS` or a `MONITOR ... 0` on one channel correctly
restores just that channel's charging state afterward, without disturbing
anyone else's.

## Commands

### `MEAS <ch>` - measure a channel's voltage

Disconnects just that channel from the charger, drains its node, connects it
to `BAT_MON`, settles, samples, disconnects it from `BAT_MON` again, then
reconnects it to the charger if it's configured to charge (see "exclusivity"
below). Every other channel is left untouched throughout.

- `ch`: `0`-`9`.
- Response: `<tag> OK <ch> <mv> <counts> beacon=<n>` - `mv` is millivolts, `counts` the
  raw averaged ADC reading, both decimal.
- `BUSY` if any channel is currently connected to the external monitor.

```
> >1 MEAS 3
< 1 OK 3 2431 3687
```

**Why the node is drained first.** The X node holds its charge once it is off
the rail, and so does `BAT_MON`, which every channel shares. Without a drain an
empty slot - or one behind a bad contact - reports whatever the previous
channel left there. The drain joins both to the 100 kΩ on the test header for
10 ms, and runs only if a probe at boot found that resistor fitted. A cell
that is present drives the node back to its own voltage, so this costs nothing
in accuracy. The method is the lab firmware's; see "Needs re-measuring" in
`README.md` for what is still to be confirmed on this one.

**Why counts are reported as well as millivolts.** The ADC's reference is VDD,
which is the same 2.7 V rail the cells charge from. A sagging rail therefore
moves the reference with the signal, which the board cannot see, and makes
readings come out *high* rather than low. Raw counts let a recorded log be
reinterpreted once that is characterised; millivolts alone cannot be undone.

### `ENABLE <ch> <0|1>` - toggle a channel's enable pin

Drives that channel's enable output on the program connector (P3). Enabling a
channel powers up the IN100 on that beacon, which starts transmitting; this is
not charge control, which goes through `Y0`.

- `ch`: `0`-`9`, the same channel numbering `MEAS` and `CHARGE` use. `1`: `0`
  (disable) or `1` (enable).
- Response: `<tag> OK <ch> <state>`.

**Channels are numbered in the order the cells are used, and `EN<n>` gates
channel `n`.** Channel 0 is the first cell used (beacon 1), channel 9 the last
(beacon 10). The schematic's charge-line names run the other way - `BAT.CH9`
charges channel 0 and `BAT.CH0` charges channel 9 - so anything reaching the
mux by net name has to invert. Measured on hardware: the `BAT.CH0` net serves
beacon 10, which `EN9` (P3 contact 7) gates. So `ENABLE 0 1` wakes the same tag
that `MEAS 0` reads.

```
> >2 ENABLE 3 1
< 2 OK 3 1
```

### `CHARGE <mask> <0|1>` - start/stop charging one or more channels

Connects (`1`) or disconnects (`0`) the given channels' CH446Q crosspoint to
the charger output (`Y0`), independently of every other channel's mux
state - this does not disturb channels outside the mask. Also updates which
channels are remembered as "should be charging" (see "exclusivity" below).
A channel the last scan found cut (see `!PANEL`) is remembered as selected
but stays off the charger until a scan or a new panel finds a cell there.

- `mask`: 3 hex digits, bit `n` = channel `n` (`0x000`-`0x3FF`).
- `1`: `0` (stop) or `1` (start).
- Response: `<tag> OK <mask> <state>` - `mask` echoed as 3 uppercase hex
  digits.
- `BUSY` (state `1` only) if `mask` includes the channel currently
  connected to the external monitor.

```
> >3 CHARGE 007 1
< 3 OK 007 1
```

(starts charging channels 0-2)

### `MONITOR <ch> <0|1>` - connect/disconnect a channel to the external monitor header

Connects (`1`) or disconnects (`0`) the given channel's CH446Q crosspoint to
`Y7` (`EXT_MON`, broken out to test header P1 - see `README.md`'s "CH446Q
channel mapping"), for probing that channel's raw signal externally.
Connecting a channel disconnects whichever other channel was previously
monitored, and disconnects this channel from the charger; disconnecting it
reconnects it to the charger if it's configured to charge (see
"exclusivity" below).

- `ch`: `0`-`9`. `1`: `0` or `1`.
- Response: `<tag> OK <ch> <state>`.

```
> >4 MONITOR 5 1
< 4 OK 5 1
```

### `BOOTLOADER` - reflash without touching the board

    >1 BOOTLOADER
    1 OK ISP in ~1s, upload now

Arms the boot-section switch and resets into WCH's USB ISP bootloader. The CDC
port disappears and the board reappears as `1a86:55e0`, ready for
`pio run -t upload`. No SW2/SW3 sequence.

**Start the upload immediately.** The bootloader waits only a few seconds before
falling through to the user program, so this has to be one motion - arm and flash
together, not two steps with a human in between. A script that sends the command,
polls for the ISP device and then uploads works reliably; a person typing the
upload afterwards generally does not.

Every LED goes dim purple first. Nothing refreshes a WS2812 once the application
stops, so the display freezes for the whole ISP session - without this the board
looks like it is running normally while it is sitting in the bootloader.

Charging stops and the crosspoints clear before the reset. The bootloader clears
the mode bit and re-locks the boot area after a flash, so there is no way to get
stuck in ISP.

**Still not a recovery path:** it needs the firmware running and USB enumerating.
A build that hangs before enumeration can only be reached with the buttons.

### `BOOTSTAT` / `BOOTARM <0|1>` / `RESET` - the boot-section switch

    >1 BOOTSTAT
    1 OK now statr=00001000 boot_mode=0 boot_lock=0 boot_ava=1 boot_status=0

The part can be told to start in its boot section - WCH's USB ISP bootloader -
instead of the user program, which would remove the SW2/SW3 button sequence from
a reflash. `FLASH->STATR` bit 14 is the switch, armed behind a key sequence and
acted on by the next reset.

`BOOTLOADER` above does this for you. These three are what established that it
works, and remain useful for inspecting the state:

| | |
|---|---|
| `BOOTSTAT` | read `FLASH->STATR` and decode the four boot bits |
| `BOOTARM 0` | arm via the SDK's `SystemReset_StartMode()`, which re-locks flash |
| `BOOTARM 1` | the same key sequence without re-locking, to test whether the re-lock clears the bit |
| `RESET` | software reset with nothing armed |

`BOOTARM` does **not** reset, so `BOOTSTAT` can be run in between: that separates
"the bit does not stick" from "it sticks and the reset ignores it". If it sticks
and a software `RESET` still comes back in the user program, the remaining
explanation is that only a power-on reset honours it.

`RESET` stops charging and flushes its reply before resetting, so the host sees
an acknowledgement rather than the port vanishing unannounced. It is useful on its
own as a remote reboot.

### `VREF` - read the internal reference

    >1 VREF
    1 OK counts=1823 present=1 cal_uv=0 vdd=2704

The ADC's reference is VDD, which is the +2V7 rail itself, so an ordinary reading
cannot see that rail move - when it sags, a cell reads high by exactly the amount
the reference dropped. VREFINT is a fixed bandgap measured against the same
moving reference, so it can.

`counts` is the raw reading. `present=0` means this part has no working channel 15
- the datasheet says some lots do not - and is detected rather than assumed.
`vdd` is VDD in mV, or **0 when it cannot be derived**, which is the case until
`VDDCAL` has run.

**This is reported, never applied**: `mv` from `MEAS` keeps its fixed-2700
meaning. The bandgap's part-to-part spread is +/-3.3%, larger than the rail sag it
would correct, so folding an uncalibrated reference into every reading would make
them worse. The ratio needs no calibration though: two `counts` readings give the
rail's movement between them directly, so sag can be measured without a meter even
when VDD cannot be stated in volts.

### `VDDCAL <mv>` - calibrate the reference against a meter

    >2 VDDCAL 2704
    2 OK counts=1823 cal_uv=1203450 vdd=2704

Tells the firmware what a meter reads on the rail right now, and back-calculates
this part's bandgap from the current VREFINT reading. `<mv>` must be 2400-3000.

Calibrate at one rail voltage and **verify at a second**: a single point cannot
distinguish a good calibration from a lucky one. The value lives in RAM only and
does not survive a reset, deliberately - a stale calibration silently applied to a
different board would be worse than none.

### Channel numbers, and why every per-cell record also carries a beacon

A **channel** is a position this firmware addresses; a **beacon** is the tag sitting in
it, numbered from 1 in the order tags are cut from the sheet. This firmware's rule is
`beacon = channel + 1`, and it says so in its `!READY` banner:

```
!READY config 10 beacon=ch+1 fw=0.1.0
```

The reason to state it, and to repeat the beacon in every record naming a single cell,
is that **the channel number alone does not identify a cell**. Another firmware for this
same board numbers channel 0 as the *other* end of the sheet, so the same channel number
means a different tag. Both are physically correct — they agree that `BAT.CH0` is beacon
10 — they simply count channels in opposite directions.

So a log that records only channel numbers cannot be read without knowing which build
produced it, and that build is usually nowhere in the file. A log that records the
beacon can: beacon numbers are comparable across both firmwares, because both map their
own channels to the same physical tags.

**Masks are channel-numbered**, not beacon-numbered — `CHARGE`, `STATUS`'s `mask`/`cut`/
`prs`, and `!PANEL`'s fields. A mask is a set rather than a cell, so there is nothing to
append a beacon to; quote the command form along with the value (`CHARGE 153 1`) and the
numbering is implied by the command.

### `PROG [ON|OFF]` - the UART pass-through port

The device can expose a second USB-CDC port (instance 1, named `prog`) which is
a transparent byte-for-byte bridge to the program connector's UART - the way
beacons get flashed through the flex. It is **off by default**, so a host that
only wants to talk to the charger sees exactly one serial port rather than
having to work out which of two answers this protocol.

- `PROG` with no argument reports the current state: `<tag> OK ON` or
  `<tag> OK OFF`.
- `PROG ON` adds the port, `PROG OFF` removes it. Response
  `<tag> OK <ON|OFF>, USB reconnecting`, or `<tag> OK <ON|OFF> unchanged` if it
  was already in that state (in which case nothing below happens).
- `<tag> ERR ARG expected ON or OFF` for anything else. The argument is
  uppercase, like every other token in this protocol.

**The whole device leaves the USB bus and comes back.** The number of
interfaces a USB device has is fixed for the life of a connection - the host
reads it once, during enumeration - so a port cannot be added or removed in
place. The device drops its pull-up for ~250 ms and re-enumerates with a
different configuration descriptor. Consequences for a host:

- *Every* port disappears and returns, including the `config` port the command
  came in on. A terminal or a Web Serial handle on it becomes invalid; the host
  has to reopen the port (and with Web Serial, the user may have to pick it
  again). Measured on macOS: the reply lands **+55 ms** after the request, all
  ports are gone by **+380 ms**, and the new set is up at **+980 ms**.
- **Read the reply promptly, and never block across the disconnect.** The device
  sends it 250 ms before detaching, but un-read buffered data is discarded when
  the port goes away - a host that issues a blocking read spanning the detach
  gets an error (`Errno 6, Device not configured` on macOS) instead of the
  confirmation it already had sitting in the buffer. 250 ms is roughly 4x the
  measured reply latency, so a host that reads continuously is unaffected.
- The setting is **not** persistent. A reset, a power cycle or a replug comes
  back with the pass-through off.
- On a host that caches configuration descriptors per VID/PID/serial - Windows
  does, macOS and Linux do not - the second enumeration may be served from the
  cache rather than re-read. This has not been tested on Windows; see
  `lib/usb_cdc/README.md`.

### `DRAIN [0|1]` - re-probe the drain resistor, with the numbers

No args, or `1`, re-runs the boot-time probe and reports what it saw. `0` forces the
firmware to believe the resistor is absent.

- Response: `<tag> OK fitted=<0|1> probe=<charged>,<after>`, or
  `<tag> OK fitted=0 forced` for `DRAIN 0`.
- `<tag> ERR BUSY channel <n> is on the external monitor` while a channel is monitored.
- `<tag> ERR ARG expected 0, 1 or nothing` otherwise.

The probe otherwise runs **once, at boot**: solder the 100k on and the board goes on
believing it is absent until somebody resets it.

Reporting the raw counts matters as much as re-running. The verdict is
`charged > DRAIN_PROBE_MIN_COUNTS && after < charged / 4`, so a connection that only just
passes — or only just fails — is indistinguishable from a solid one through `STATUS`'s
single `drn` bit. `probe=4010,180` is a healthy drain; `probe=4010,950` passes and is
about to stop.

`DRAIN 0` is for testing the no-drain paths without desoldering anything: `Mux_Drain()`
becomes a no-op and the sweep stops trusting its level test, which is how a unit that
never had the resistor behaves. A reset, or a plain `DRAIN`, undoes it.

**What that reveals is worth knowing before anyone builds a board without the resistor.**
Measured with `DRAIN 0` on a board holding three full cells and seven empty slots:

- the seven empty slots read **2642-2700 mV** — an empty slot looks like a full cell,
  because without the drain the shared `BAT_MON` bus keeps the previous reading;
- `prs` went to **000**. Without the level test, presence rests on pull-down alone, and
  pull-down only sees a cell that is *drawing*. A sheet of full cells therefore reads as
  **no sheet at all**.

So the resistor is not a refinement. Without it the board cannot tell a full cell from an
empty slot in either direction.

Note also that `cut` and `prs` are whatever the last sweep concluded: restoring the drain
does not refresh them, the next `SCAN` does.

The probe clears the crosspoint, so charging is restored when it finishes.

### `RAIL` - the rail pass presence detection is computed from

No args.

- Response: `<tag> OK rail=<counts> pulled=<mask> thr=<counts>`
- then one event per channel: `!RAIL <ch> <counts> <margin> beacon=<n>`

`rail` is the bare charge rail in ADC counts, `pulled` the channels sitting at least
`thr` counts below it, and `margin` each channel's own distance below the rail.

**`pulled` is not presence.** It is the pull-down test alone. Presence — `prs` in `STATUS`,
and what `!PANEL` is derived from — is pull-down **or** a held level, so the two legitimately
disagree: measured on a board with three full cells, `pulled=000` against `prs=380`, because
a full cell pulls the rail down by only 10-12 counts against a threshold of 200 and is
present by level instead. A flat cell would show a large margin and appear in both. Do not
read `pulled` as "which slots have cells".

**The margin is the number the pull-down test thresholds, and it is available nowhere
else.** `MEAS` measures a cell with its channel taken *off* the rail, which is a different
quantity. A channel a few counts either side of `thr` is a presence verdict about to flip,
and through `!PANEL` or `STATUS`'s `prs` it looks exactly like a solid one.

Disturbs the crosspoint, so charging is restored when it finishes.

### `SCAN` - sweep every channel now

No args. Runs the same channel sweep the user button triggers, without waiting for
the next automatic one (up to a minute away) and without anyone pressing anything.

The sweep runs from the main loop, so this only queues it: the response comes back
at once and the usual event lines follow, which is what a script should wait on.

- Response: `<tag> OK queued`, then `!MEAS` per channel, `!PANEL`, `!SCAN_DONE`.
- `<tag> ERR BUSY channel <n> is on the external monitor` if a channel is connected
  to the monitor header, since a sweep would take the crosspoint away from it
  mid-measurement.

Queued **quietly**: the channel LEDs keep showing charge status rather than
switching to the VU meter. A host asking for numbers is not the same as a person at
the board asking to see them, and the button is still the path that lights the VU
meter.

### `STATUS` - the state that is otherwise unaskable

No args. Reports what the firmware already knows but previously showed only as LED
colours, or as a side effect of waiting for the next `!PANEL`:

```
<tag> OK mask=3FF cut=07F prs=380 mon=-1 drn=1 cc=1 pc=1
```

| field | meaning |
|---|---|
| `mask` | charge mask, as `CHARGE` takes it |
| `cut` | channels the last sweep found cut off the sheet |
| `prs` | channels the last sweep found a cell in |
| `mon` | channel on the external monitor header, `-1` for none |
| `drn` | is the 100k across `P1` fitted? |
| `cc` | charge flex connected |
| `pc` | program flex connected |

Masks are in channel numbering, `0` being the first cell used — the same numbering
`CHARGE` takes and `MEAS` reports.

The reply is sized to fit `PROTOCOL_LINE_MAX` with the longest legal tag, 8 characters -
not merely with the short tags a test tends to use. An earlier version did not, and came
back as `ERR LEN` for any tag of 5 characters or more.

**`drn` is the field worth having.** Without that resistor the node drain is a no-op
(see `Mux_Drain()` in `src/main.c`), so a measurement that depends on draining
quietly measures something else. Until now the only way to know was a blinking
status LED, which no script can read.

### `LINESTATE` - what the host does with DTR/RTS

No args. Reports four hex fields - `<cur0> <seen0> <cur1> <seen1>` - the last
`SET_CONTROL_LINE_STATE` value seen on each CDC instance and every value ever
seen on it OR'd together. Bit 0 is DTR, bit 1 RTS. The device acts on neither
beyond the `!READY` banner below.

Read the `seen` fields, not the current ones: a host that raises DTR on open and
drops it on close leaves nothing behind in the current value. Measured this way,
both Chrome's Web Serial and pyserial raise DTR *and* RTS on open and clear both
on close.

- Response: `<tag> OK <cur0> <seen0> <cur1> <seen1>`.

### `PING` - connectivity check

No args. Lets a host (e.g. the web app on connect) confirm it's actually
talking to this protocol before sending real commands.

- Response: `<tag> OK PONG`.

### `EXCLUDE [<mask>] [SAVE]` - keep channels off the charger

Firmware before 0.3.0 answers it with `ERR`.

| Command | Effect |
|---|---|
| `EXCLUDE` | report the mask in force and the stored one |
| `EXCLUDE <mask>` | apply a hex channel mask (`000`-`3FF`) until the next reset |
| `EXCLUDE <mask> SAVE` | apply it **and** store it, so it is back at power-up |
| `EXCLUDE SAVE` | store the mask in force |
| `EXCLUDE 000 SAVE` | clear both |

- Response: `<tag> OK exclude=<mask> stored=<mask>`, `<tag> ERR ARG ...` for a bad
  argument, or `<tag> ERR FLASH ...` if it could not be stored. On an error nothing
  changes.

**How it differs from `CHARGE <mask> 0`:**
- **It wins over `CHARGE`:** a later `CHARGE ... 1` does not put an excluded channel back
  on.
- **It can be stored:** `SAVE` writes it to the last 256-byte page of flash, which the
  linker keeps out of the program.

The stored form is meant for a cell found bad on a sheet that stays on this charger
until its tags are used. An excluded channel is still measured and still swept, but a
sweep's presence test, which otherwise touches every channel to the charge rail, skips
it and counts it as present. Otherwise each start-up scan would top up a nearly empty
excluded cell by about 0.5 V.

Each excluded channel shows **one purple LED**. Through the orange sheet every colour is
already in use, so it differs from the monitor, which lights all three, by being one LED.
It is there so a stored exclusion is not left in place by accident for the next sheet.

Checked on a board (7 Oct 2026) with three dead cells on channels 7-9, `EXCLUDE 380`:
- **Charging stops at once:** the excluded cells fell steadily while the others held
  2.67 V. Clearing it made them jump to 2.3 V within 10 s.
- **Without `SAVE` it lasts until a reset,** and the stored mask is what comes back.
- **A stored mask holds across a reset and a full power cycle** with SW3, and the
  excluded cells get no charge at start-up, because the mask is read before the charger
  is first connected. Start-up scans no longer move them.
- **It holds across a re-flash with `wchisp`,** which erases only the pages the program
  needs.
- **Bad arguments are refused:** `400`, `zz` and an unknown word were rejected, and
  nothing changed.

Not yet checked: a re-flash from the web panel, whose flasher may erase more than
`wchisp` does.

### `AUTOSCAN [0|1]` - stop or restart the minute sweeps

With no argument, reports whether the unprompted sweeps run. `0` stops them, and `1`
restarts them, with the next one a full period later. Every reset turns them back on.

- Response: `<tag> OK autoscan=<0|1>`, or `<tag> ERR ARG ...` for anything but `0`/`1`.

**What it is for: capacity tests.** Every sweep's presence test closes each channel onto
the charge rail for a few milliseconds, **whether or not that channel is charging**. So
once a minute it tops up a cell that a test is deliberately discharging, by an amount
that has not been measured. With the sweeps stopped, a host reads cells with `MEAS`
alone. Button presses and `SCAN` still sweep, rail pass included.

While stopped, nothing refreshes the cut mask or the status LEDs, and a host that relies
on the minute's `!MEAS` events (the web panel's voltage table) sees none.

### `POWER` - what the board knows about its supply

No args.

- Response: `<tag> OK host=<0|1> dload=<0|1>`.

**`host`:** a computer has configured the USB device, and the bus is not suspended. A
power bank, a wall charger and the board's own 18650 all read `host=0`, because VBUS is
not wired to any pin, so the board cannot tell them apart.

**`dload`:** the dummy load is on. It is on while any channel charges, **unless a
computer is connected**: a computer does not switch itself off at low load, so the 53 mA
would be wasted. On a power bank it stays on as before. On the 18650 alone it also stays
on, wastefully, until the hardware can sense VBUS.

### `VERSION` - which build this is

No args. Reports the firmware version, the same value the `!READY` banner carries in
its `fw=` field.

- Response: `<tag> OK fw=<version>`.

The version is a [semantic version](https://semver.org) taken from git tags at build
time (`fw_version.py`, with the rule in `version.py`), and it considers only the firmware
sources, so a documentation-only commit leaves it unchanged:

| Build | Version |
|---|---|
| A release: sources identical to the newest `vX.Y.Z` tag | `X.Y.Z`, e.g. `0.1.0` |
| Source changes after that tag | `X.Y.(Z+1)-dev+<hash>`, e.g. `0.1.1-dev+fed79c5` |
| Built from uncommitted changes | the above with `dirty` in the build metadata, e.g. `0.1.0+dirty` |
| Built outside a git checkout | `unknown` |

A development build sorts after the release it follows and before the next one, as
semver precedence says it should.

Firmware from before this command answers it with `ERR`, and its banner has no `fw=`
field. A host should treat either as "older than versioning", not as a fault.

## Unsolicited events (device -> host)

Sent by the device on its own, never in response to a request - always
prefixed with `!` so a host can tell them apart from command responses on
the same stream. They come from the channel sweep (`Run_Channel_Scan()` in
`main.c`), whatever started it:

- the device's own timer, about once a minute (`AUTO_SCAN_PERIOD_MS`), deferred while
  a channel is on the external monitor;
- the user button;
- the `SCAN` command;
- a **replay** of the last sweep's cached results, sent straight after `!READY`
  each time a host opens the port (`Protocol_Report_Cached_State()`). These are up
  to one sweep period old, not a fresh measurement.

All four produce the same lines, so a host cannot tell them apart from the
lines alone. A host that cares about freshness treats the sweep following
`!READY` as the replay and the next one as the first live reading.

```
!MEAS <ch> <mv> beacon=<n>
```

One per channel, in channel order, as the scan sweeps all 10 - same
payload shape as a `MEAS` command's `OK` response, just unsolicited.


```
!READY config <channels> beacon=ch+1 fw=<version>
```

Sent once each time a host opens this port - the device sees DTR rise. It exists
so a host can tell this port from the `prog` port **without writing to either**,
which matters because `prog` is a transparent bridge to the UART bus shared by
all ten tags: probing it to find out what it is delivers those bytes to every
beacon. `prog` never sends this, or anything else of its own.

Arrives about 55 ms after the port is opened. `fw=` is the firmware version, as
`VERSION` reports it; a host should parse fields by name, because older firmware
sends fewer of them.

**Wait for it before sending commands.** Anything written to the port before the device has
armed its receive endpoint is lost - seen on two of three boots, always the query sent ahead
of the banner, every later one answered.

Waiting is necessary but was not the whole story, and the rest of it is now fixed. A first
command sent three seconds *after* the banner was also dropped, which that explanation does
not cover. The cause was on this side: a line was discarded outright unless its very first
character was `>`, so one stray byte ahead of a request cost the whole line, silently.

The condition is narrow and was measured: opening the port and sending immediately loses
nothing (0 of 20), but the first command after a **reset or re-enumeration** did - 3 of 4 on
the old firmware. The parser now resynchronises to the last `>` in a line, which absorbs a
stray prefix, and 8 of 8 post-reset first commands were answered afterwards, whether sent
before the banner or after it.

So waiting for `!READY` remains the documented rule, but a host that jumps the gun is no
longer punished for it.

It is an optimisation, not a
handshake: a host that does not raise DTR never sees it, so a client that depends
on identifying the port should fall back to `PING`. Only this port announces -
a banner on `prog` would corrupt the byte stream it exists to carry.


```
!PANEL <first> <faults> <cut>
```

Sent once after the last `!MEAS`: what the scan says about the sheet.

- `first`: the lowest channel that holds a cell, `0`-`9`, or `10` if none
  does. A channel holds one if it drags the charge rail down when connected
  to it, or reads at least 500 mV after the drain - see "Channel scan" in
  `README.md`. A flat cell counts: it drags the rail down hardest.
- `faults`: 3 hex digits, bit `n` = channel `n`, for channels at or above
  `first` that hold no cell.
- `cut`: 3 hex digits, the channels now kept **off the charger** as cut -
  every channel below `first`, or `000` when the device doesn't trust the
  answer enough to act on it (see below).

This rests on how a sheet is used. It starts full, and tags come off it one at
a time, channel 0 (beacon 1) first and channel 9 (beacon 10) last, with none
skipped. So the cells still on the sheet are always channels `first`..9 with
nothing missing, and:

- channels below `first` have been **cut**;
- a channel in `faults` holds no cell but **cannot have been cut**, so it is
  a bad contact or a cell gone open-circuit. Its three LEDs light red.

Two cases look alike and cannot be separated. An open-circuit cell at the
bottom of the run reads as a cut, and a sheet with every tag cut reads the same
as no sheet (`first` = `10`).

**Cut channels are taken off the charger**, whatever `CHARGE` selected, and
the dummy load and the charge-status LEDs follow. That only happens when it is
safe to: the boot probe must have found the drain resistor, and at least one
cell must have been found. Without the drain the level test is off, and a full
cell barely pulls the rail down, so a full cell at the bottom of the run would
look cut and a sheet of full cells would look like none. In those cases `cut`
is `000` and everything selected keeps charging.

A cut is not permanent. Every scan recomputes it, and the presence pass tests
every channel whether it is charging or not, so a cell wrongly taken for cut
charges again after the next scan. Plugging a panel in clears it too, since a
panel plugged in is a new sheet until a scan says otherwise.

The presence test and its thresholds come from the lab firmware, where they
were measured. They have not yet been run in this one.

```
!SCAN_DONE
```

Sent once after all 10 channels have been measured and every channel
configured to charge has been reconnected to the charger output.
