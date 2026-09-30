# Host command protocol

A line-based, ASCII request/response protocol carried over
`USB_CDC_REPORT_PORT` (USB-CDC instance 0 - see `lib/usb_cdc/README.md` and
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
| `PARSE` | line didn't start with `>`, or was missing a tag/command |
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
- Response: `<tag> OK <ch> <mv> <counts>` - `mv` is millivolts, `counts` the
  raw averaged ADC reading, both decimal.
- `BUSY` if any channel is currently connected to the external monitor.

```
> >1 MEAS 3
< 1 OK 3 2431 3687
```

**Why the node is drained first.** The X node holds its charge once it is off
the rail, and nothing on the board pulls it down, so without a drain an empty
slot - or one behind a bad contact - reports whatever the previous channel
measured. The drain is a brief connection to the 100 kΩ on the test header. A
cell that is present drives the node back to its own voltage in microseconds,
so this costs nothing in accuracy and makes an absent channel read a true zero.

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

**`ch` is a channel, not an `EN` number, and the two run in opposite
directions.** Measured on hardware: P3 contact 7 carries `EN9` while the flex
puts beacon 10's enable on that contact, and beacon 10 is charge channel 0. So
channel 0 is gated by `EN9` and channel 9 by `EN0`. The command takes a channel
and does the mapping, so `ENABLE 0 1` wakes the same tag that `MEAS 0` reads -
but anything driving the `EN` lines by another route has to invert.

```
> >2 ENABLE 3 1
< 2 OK 3 1
```

### `CHARGE <mask> <0|1>` - start/stop charging one or more channels

Connects (`1`) or disconnects (`0`) the given channels' CH446Q crosspoint to
the charger output (`Y0`), independently of every other channel's mux
state - this does not disturb channels outside the mask. Also updates which
channels are remembered as "should be charging" (see "exclusivity" below).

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

### `PING` - connectivity check

No args. Lets a host (e.g. the web app on connect) confirm it's actually
talking to this protocol before sending real commands.

- Response: `<tag> OK PONG`.

## Unsolicited events (device -> host)

Sent by the device on its own, never in response to a request - always
prefixed with `!` so a host can tell them apart from command responses on
the same stream. Currently only the button-triggered channel scan
(`Run_Channel_Scan()` in `main.c`) produces these:

```
!MEAS <ch> <mv>
```

One per channel, in channel order, as the scan sweeps all 10 - same
payload shape as a `MEAS` command's `OK` response, just unsolicited.

```
!SCAN_DONE
```

Sent once after all 10 channels have been measured and every channel has
been reconnected to the charger output.
