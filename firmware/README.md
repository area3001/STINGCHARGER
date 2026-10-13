## Sting Charger firmware

This firmware runs on the [CH32X035](https://www.wch-ic.com/products/CH32X035.html) MCU
(U6, CH32X035G8U6) of the Sting Charger board. See
[../Hardware/STINGCHARGER_00/OUTPUT/STING CHARGER_00.PDF](<../Hardware/STINGCHARGER_00/OUTPUT/STING CHARGER_00.PDF>) for the full schematic
(Rev. 00).

Sting Charger is a 10-channel battery charger/monitor controller:

* A CH446Q analog crosspoint switch (U2) muxes 10 battery channels
  (`BAT.CH0`..`BAT.CH9`, from the battery connector P2) down to a single
  ADC input (`BAT_MON` -> a unity-gain buffer op-amp, U3 -> `PA0`), so the
  MCU can read each channel's voltage one at a time.
* 33 WS2812-style RGB LEDs on one chain (`LED.DATA`, `PA7`): the first 3
  are an overall status indicator, then 3 per battery channel in reverse
  order: CH9 is LEDs 3-5 and CH0 is LEDs 30-32.

  The three status LEDs are independent indicators, not one colour:

  | | |
  |---|---|
  | 0 link | green: panel on P2 · blue: programmer on P3 · off: neither |
  | 1 activity | breathing amber while charging · solid green when every selected cell is charged · slow dim pulse when idle |
  | 2 attention | red: a cell on the rail and still flat · slow amber blink: no drain resistor fitted |

  LED 1 never goes fully dark, deliberately: a hung firmware is otherwise
  indistinguishable from an idle one, and this board can flash, verify and then
  do nothing with no USB to ask and nothing lit.
* A user button (SW1, `PA4`) that triggers a scan of all 10 channels on
  each press - see "Channel scan" below. One scan also runs at startup, so the
  board has measured the panel before anyone asks it anything.
* T1 + a 470R resistor bank: a MOSFET-switched "dummy load" for
  test/calibration purposes, toggled on/off every
  `DUMMY_LOAD_TOGGLE_INTERVAL_S` seconds by a TIM3 timer interrupt (see
  "Status" - what should actually drive it is still open).
* A program connector (P3) carrying UART (USART3, bridged transparently to
  USB - see below), a presence-detect pin, and 10 per-channel enable lines
  (`EN0`..`EN9`) intended to gate charging on a separate board.
* A USB-C connector (J1) wired to the MCU's native USB pins for power, ISP
  flashing (see "Flashing" below), and a USB-CDC (virtual COM port) driver
  (`lib/usb_cdc/`) exposing up to two virtual COM ports: one, named `config`,
  carries a request/response host command protocol (measure/enable/charge/monitor
  a channel, plus the channel-scan results) - see "Host command protocol"
  below - the other, named `prog`, is a transparent byte-for-byte bridge to
  USART3/P3 (so a host can talk to whatever's on the program connector over USB
  instead of needing its own UART adapter). `prog` is **off by default** and
  switched on with the `PROG` command over `config`, so a host normally sees one
  unambiguous port - see `lib/usb_cdc/README.md` and "UART <-> USB bridge"
  below.

### Needs re-measuring: empty channels, the drain and presence

On a partly populated sheet, empty channels used to report a reproducible
fraction - measured 0.605 - of whatever channel was measured before them. The
`BAT_MON` bus is shared by every channel and holds the previous reading, and an
empty channel is too high-impedance to overwrite it.

Two things have changed since, both taken from the lab firmware, which has run
them on hardware:

- **`MUX.RST` was idling at the wrong level.** The CH446Q's reset is active
  high and, per its datasheet, holds every crosspoint open while high. This
  driver idled it high. It now idles low and pulses high to clear.
- **The drain now empties `BAT_MON` as well as the channel's node**, for 10 ms,
  by joining Y1 to Y7 through the unused X0 (`Mux_Drain()`). It runs only if a
  boot-time probe finds the 100k across P1 (`Drain_Probe()`).

The earlier drain measurements (commit `b32847f`), including one that found this
very arrangement made things worse, were taken with the reset line wrong. They
need repeating before either they or this fix are taken to describe the board.
The quickest check: `MEAS` an empty channel straight after a full one. It should
read tens of millivolts, not about 60% of the full one.

A fully populated sheet hides all of it, since every channel then has a cell to
drive the bus.

### Status

This is a firmware **skeleton**, not a finished charger implementation. The
schematic itself marks two blocks as undecided (`DUMMY LOAD?` and
`MOSFET?`), so the following are intentionally left open:

* **Charge control logic.** `EN0`..`EN9` are only ever initialized low
  (disabled) at boot. What should drive them (which channels to charge,
  in what order, for how long) is not implemented.
* **Dummy load.** `PA3`/`DUMMY.LOAD` (T1's gate) is **on while any channel is
  charging and no computer is connected over USB**, and off otherwise -
  `Dummy_Load_Wanted()` / `Dummy_Load_Update()`, called wherever the charge mask
  changes and re-asserted by `TIM3_IRQHandler()`, which also notices a host
  coming or going.

  Its job is to keep a USB power bank awake. Ten solid-state cells draw
  milliamps only briefly - they take most of their charge within minutes -
  after which the whole panel falls to microamps, far below the load at which a
  bank concludes nothing is connected. Banks switch off under negligible load
  by design, under the power-saving rules they are sold to, and one was
  observed doing exactly that partway through charging a panel of empty tags on
  the vendor's stock charger.

  On the stock charger that failure is also invisible: once the bank is off, a
  charged panel feeds the charger backwards through its charge rail and keeps
  its LEDs lit (it does so even with no USB cable connected at all), so a
  stalled charger looks identical to a working one while the cells drain.

  A computer that has configured the USB device does not switch itself off, so
  the load (about 53 mA) stays off while one is connected. A wall charger and
  the board's own 18650 look the same as a power bank from here - VBUS is not
  wired to any pin - so on those the load still runs.

  It was previously toggled every `DUMMY_LOAD_TOGGLE_INTERVAL_S` seconds as a
  test pattern, which is off half the time; a bank only has to notice once.
* **Battery voltage calibration.** `Bat_Mon_Read_mV_Averaged()` assumes the
  ADC reference equals `VDD` (+2.7V, from U1) and that the buffer op-amp
  (U3) is unity gain, neither of which has been verified against real
  hardware. `BATTERY_MV_EMPTY`/`BATTERY_MV_FULL` (used by the
  red/yellow/green LED thresholds in `Channel_Color_For_mV()` and the VU
  meter's `Vu_Level_For_mV()`) are set to the 1.5-2.7V charge-discharge
  range common to all three ITEN cells in `Datasheets/ITEN Battery/`, but
  not otherwise tuned/verified.
* **CH446Q serial protocol.** `Ch446q_Write()` shifts out address + data
  bits in the conventional order for this class of crosspoint switch
  (X3..X0, Y2..Y0, then a data bit, MSB first, latched by a STB pulse), but
  this has not been checked against a CH446Q timing diagram or with a logic
  analyzer. Two implementations live side by side, both since verified
  in the `ch446q` library (`lib/ch446q/src/ch446q.c`) and are selected at
  compile time (see `lib/ch446q/inc/ch446q.h`): by default DAT/CS-CK
  (PC18/PC19) are shifted out via the CH32X035's PIOC coprocessor (see
  `lib/ch446q/README.md`); adding `-DCH446Q_BITBANG` to an environment's
  `build_flags` in `platformio.ini` switches to bit-banging the same two
  pins from the main CPU instead.
* **UART protocol.** USART3 itself doesn't parse anything - it's bridged
  byte-for-byte to USB (see "UART <-> USB bridge"), so whatever protocol
  ends up on the program connector is entirely up to the host and whatever
  it's talking to.
* **Channel scan blocks the main loop.** The ~450ms button-triggered scan
  (see "Channel scan") uses the same blocking `Delay_Ms()`/`Delay_Us()` as
  the rest of this firmware; there's no background timer to make it
  non-blocking, so nothing else (status LEDs, USB-CDC RX, the UART bridge,
  a second button press) is serviced mid-scan.
* **USB-CDC.** `lib/usb_cdc/` (see its README) implements up to two virtual
  COM ports over J1's native USB pins (one composite device, two CDC-ACM
  functions), both wired into `main.c` - see "Channel scan" and "UART <-> USB
  bridge". Only the first is enumerated unless the `PROG` command asks for the
  second.
* **SW2** is the **boot button**: it grounds `PC17`/`UD+` - which is the USB `D+`
  line and also this part's boot pin - and is pulled up through `R7`. The
  schematic annotates that pin `BOOT`. Holding it while the board is powered up
  enters WCH's ISP bootloader; see "Flashing". Not used by this firmware, which
  reaches ISP in software instead (`BOOTLOADER` in `PROTOCOL.md`), but it is the
  way in when the firmware does not run or does not enumerate.
* **SW3** is the **power on/off slider**. Together with SW2 it is the whole boot
  sequence - off, hold SW2, on - so the USB cable never has to be touched. Neither
  switch is marked on the silkscreen, which is on the list for the next revision.

### Pinout

| MCU pin | Net (schematic) | Function |
|-|-|-|
| PA0 | `BAT_MON_BUFFER` | ADC input, buffered mux output |
| PA1 | `MUX.RST` | CH446Q reset |
| PA2 | `MUX.STB` | CH446Q strobe/latch |
| PA3 | `DUMMY.LOAD` | Dummy-load MOSFET (T1) gate, output; held on while any channel is charging - see TIM3 |
| PA4 | `BUTTON` | User button (SW1), active low; debounced EXTI4 interrupt triggers a channel scan (see "Channel scan") |
| PA5, PA6 | - | Unused |
| PA7 | `LED.DATA` | WS2812 chain (SPI1 MOSI + DMA) |
| PB0 | `DEBUG.TX` | Debug `PRINT()` output (USART4 TX, `debug` env only), TX-only, broken out to 2-pin debug header P4 (`DEBUG.TX`/GND) |
| PB3 | `UART.Rx` (USART3 TX) | To program connector P3; bridged to USB, see "UART <-> USB bridge". `AF_PP` only while the bridge is on, weak pull-up otherwise |
| PB4 | `UART.Tx` (USART3 RX) | To program connector P3, pulled up (`IPU`); bridged to USB, see "UART <-> USB bridge" |
| PB5..PB12, PC14, PC15 | `EN0`..`EN9` | Per-channel enable, to program connector P3 |
| PC0 | `PRG.CONNECT` | Program connector presence detect, active low |
| PC3 | `CHG.CONNECT` | Battery connector presence detect, active low |
| PC16/PC17 | `USB.D_n`/`USB.D_p` | Native USB, connector J1 (power + ISP only); `PC17` doubles as the CH32X035's `BOOT` strap pin |
| PC18 | `MUX.DAT` | CH446Q serial data (frees the DIO debug pin) |
| PC19 | `MUX.CS/CK` | CH446Q serial clock (frees the DCK debug pin) |

Note: per the CH32X035 datasheet, `PC17` (the USB `D_p` line, J1) is the
`BOOT` strap pin, not `PB6` - this only matters at reset/power-up (see
"Flashing"). `PB6` is a plain GPIO here, used as `EN1`.

### CH446Q channel mapping

The 10 battery channels are wired to the CH446Q's X inputs in this order
(read directly off the schematic, not sequential).

**The schematic's `BAT.CH<n>` names run opposite to the channels.** Channels
are numbered in the order the cells are used: channel 0 is the first cell
(beacon 1), charged by `BAT.CH9`; channel 9 is the last (beacon 10), charged by
`BAT.CH0`. The `EN<n>` names already match: `EN<n>` gates channel `n`. In
`main.c`, `bat_ch_to_x[]` is indexed by net name and `CHANNEL_X()` does the
reversal.

| Channel | Schematic net | CH446Q X input |
|-|-|-|
| 0 | BAT.CH9 | X12 |
| 1 | BAT.CH8 | X13 |
| 2 | BAT.CH7 | X11 |
| 3 | BAT.CH6 | X10 |
| 4 | BAT.CH5 | X9 |
| 5 | BAT.CH4 | X8 |
| 6 | BAT.CH3 | X7 |
| 7 | BAT.CH2 | X6 |
| 8 | BAT.CH1 | X15 |
| 9 | BAT.CH0 | X14 |

The mux's `Y1` output is `BAT_MON`; `Y0` is the charger output (see
"Channel scan" - every channel is reconnected there between scans); `Y7`
(`EXT_MON`) is broken out to a 2-pin test header (P1) but not used by this
firmware.

### Channel scan

Pressing the user button (SW1/`PA4`) triggers a one-shot scan of all 10
battery channels, implemented as an explicit state machine in
`Scan_Channel()`/`Run_Channel_Scan()` (`src/main.c`). The button press is
caught in `EXTI7_0_IRQHandler()` (falling edge on `PA4`'s EXTI line);
debouncing works by masking that IRQ as soon as it fires and only
re-arming it once the scan has finished and a `BUTTON_DEBOUNCE_MS` (50ms)
guard delay has passed in the main loop, which by then has long outlasted
any contact bounce.

For each of the 10 channels, in order:

1. Disable every CH446Q crosspoint (`Ch446q_Reset()`).
2. Wait `MUX_SETTLE_MS` (10ms, `#define`d in `main.c`), then drain the
   channel's node and `BAT_MON` together through `EXT_MON` (`Y7`) for
   `DRAIN_MS` (10ms) - `Mux_Drain()`, a no-op if the boot probe found no
   resistor across P1. See "Needs re-measuring" above.
3. Connect that channel to `BAT_MON` (`Ch446q_Write()`) - the CH446Q has no
   separate global output-enable, so its `STB` latch pulse both configures
   *and* enables the new crosspoint in the same call.
4. Wait `MUX_SETTLE_MS` again to let the connection settle.
5. Take `CHANNEL_SCAN_SAMPLES` (16) back-to-back ADC readings and average
   them (`Bat_Mon_Read_mV_Averaged()`).
6. Report the result: if a USB host is connected (`USB_CDC_IsOpen()`), write
   a `!MEAS <n> <mV>` event line over USB-CDC (see "Host command protocol"
   below); set that channel's 3 LEDs as a VU meter (`Set_Channel_VU_Meter()`
   - 0..3 of them lit, proportional to how full the reading is between
   `BATTERY_MV_EMPTY` and `BATTERY_MV_FULL`, colored red/yellow/green same
   as before).

Before those per-channel measurements, `Rail_Pass()` checks which channels
hold a cell at all. It reads the bare charge rail through the unused X0, then
closes each channel onto the rail and `BAT_MON` together: a cell drags that
node below the bare rail, an empty slot doesn't. A channel counts as present if
it pulled the rail down by at least `PRESENT_PULLDOWN_COUNTS` (200), or - with
the drain fitted - measured at least `CELL_PRESENT_MV` (500 mV). The two tests
cover opposite ends: a flat cell barely registers a voltage but pulls hardest,
and a full cell barely pulls but reads clearly. Method and thresholds are the
lab firmware's, measured there, and not yet run in this one.

Once all 10 channels have been measured, `Run_Channel_Scan()` works out
which tags are still on the sheet (`Panel_First_On_Sheet()`). A sheet starts
full, and tags come off it one at a time, channel 0 (beacon 1) first and
channel 9 (beacon 10) last, with none skipped. So the cells still on it are
always a run from some channel up to 9, and the lowest present channel marks
where that run starts. Channels below it have been cut. A channel above it
that isn't present cannot have been cut, so it is a bad contact or a cell gone
open-circuit, and its three LEDs light red. The result goes out as a `!PANEL`
event (see `PROTOCOL.md`), and the cut channels are taken off the charger
(`g_cut_mask`), separately from the host's own `CHARGE` selection. That only
happens when the boot probe found the drain resistor and at least one cell was
found: without the drain, a full cell barely registers and would look cut.
Every scan recomputes it, and plugging a panel in clears it.

Then it calls `Mux_Connect_Charger()`: disable every crosspoint, wait
`MUX_SETTLE_MS`, then connect every `BAT.CHx` that `g_charge_mask` selects to
the charger output (`Y0`) (again, one `Ch446q_Write()` per channel -
configure and enable happen together, same as during the scan itself). This is
what keeps the cells charging between scans, rather than leaving them all
disconnected until the next button press.

`Run_Channel_Scan()` also (re)starts a `VU_METER_DISPLAY_S` (5s) countdown
(`vu_meter_off_in_ms`), decremented by `MAIN_LOOP_PERIOD_MS` on every main
loop iteration - no separate timer peripheral, since the main loop already
runs on its own steady ~20ms cadence (`Delay_Ms(MAIN_LOOP_PERIOD_MS)` at the
bottom of it). When it reaches 0 the 30 channel LEDs go back to showing each
channel's charge status (`Set_Channel_Charge_Status()`; the 3 STATUS LEDs are
unaffected), which is also what they show from power-up until the first
press. Pressing the button again mid-countdown restarts it from
`VU_METER_DISPLAY_S` once the new scan finishes.

The charge status is dim, all three LEDs of a channel alike, and redrawn every
main-loop pass so a host's `CHARGE` or `MONITOR` shows immediately:

| Colour | Meaning |
|-|-|
| blue | connected to the charger output (`Y0`) |
| purple | connected to the external monitor (`MONITOR`), so off the charger |
| purple, one LED | kept off the charger by `EXCLUDE`, until restart or stored (see PROTOCOL.md) |
| off | not charging - switched off with `CHARGE <mask> 0`, or cut |

"Charging" here means connected to the charger, which is all the board can
know: there is no current sense, so a full cell on the rail looks the same as
one still filling.

The whole scan (the ~120ms presence pass, 10 channels x ~30ms of draining,
settling and sampling each, plus the charger-reconnect step) blocks the main
loop for roughly 450ms, same as
every other mux/ADC/LED operation in this firmware - there's no background
timer to make the `MUX_SETTLE_MS` waits non-blocking (see "Status"). `main()`
also calls `Mux_Connect_Charger()` once at startup (right after
`Ch446q_Init()`), so every channel charges by default from power-up, not
just after the first button press.

### Host command protocol

`USB_CDC_REPORT_PORT` (`main.c`, instance `0`, named `config` on the host)
carries a line-based
request/response protocol - a host sends `MEAS`/`ENABLE`/`CHARGE`/`MONITOR`/
`PING` commands and gets a matching response, and the button-triggered
channel scan above sends its `!MEAS`/`!PANEL`/`!SCAN_DONE` results as unsolicited
events on the same port. See [`PROTOCOL.md`](PROTOCOL.md) for the full wire
format, and [`webapp/`](webapp/) for a browser (Web Serial API) client that
speaks it - `Protocol_Service()` in `main.c` implements the device side.

### UART <-> USB bridge

`USB_CDC_UART_BRIDGE_PORT` (`main.c`, currently instance `1`, named `prog` on
the host) is bridged
transparently, byte-for-byte, to USART3/the program connector (P3) - it
carries no protocol of its own, so a host can talk to whatever's on the
other end of P3 (e.g. a device being programmed) over USB instead of
needing a separate UART adapter wired to P3 directly.

This port is **optional and off after every reset**: `PROG ON` on the `config`
port adds it and `PROG OFF` removes it (see `PROTOCOL.md`). The point is that a
host looking for the charger then has one port to choose from rather than two
that look alike, which was a standing source of confusion for the web UI's port
picker. Switching it re-enumerates the whole device, so every port - the `config`
port included - drops and returns; `USB_CDC_SetActiveInstances()` in
`lib/usb_cdc/README.md` explains why that is unavoidable. While the bridge is
off, USART3 keeps listening but `Uart_Bridge_Service()` discards what it hears,
so switching on does not deliver a backlog.

- **UART -> USB**: `USART3_IRQHandler()` (an RXNE interrupt) copies each
  received byte into a 256-byte ring (`uart_rx_buf`); `Uart_Bridge_Service()`
  (called every main-loop iteration, alongside `USB_CDC_Poll()`) drains up
  to `UART_BRIDGE_CHUNK` (64) bytes of it per call into
  `USB_CDC_Write(USB_CDC_UART_BRIDGE_PORT, ...)`. If that ring fills up
  (e.g. `Uart_Bridge_Service()` isn't being called often enough, or
  `USB_CDC_Write()` can't enqueue fast enough because the host isn't
  reading), further received bytes are simply dropped rather than
  overwriting older ones - there's no flow control back to whatever's
  driving P3.
- **USB -> UART**: `Uart_Bridge_Service()` reads up to `UART_BRIDGE_CHUNK`
  bytes from `USB_CDC_UART_BRIDGE_PORT` and writes them to USART3 with a
  blocking wait on `USART_FLAG_TXE` per byte (fine at 115200 baud - at
  most ~64 x 87us = ~5.6ms of the main loop's ~20ms budget).

`PB4` (USART3 RX, the `UART.Tx` net) is configured `GPIO_Mode_IPU` (pulled
up), not the floating input STM32-style USART code more commonly uses, so
that an unconnected/floating program connector idles at the UART's actual
idle level (high) instead of picking up noise as spurious framing errors -
see `USART3_Init()`. This was also a real bug fix: the pre-bridge revision
of `USART3_Init()` configured *both* `PB3` (TX) and `PB4` (RX) as
`GPIO_Mode_AF_PP` (push-pull output), which is correct for TX but not RX -
harmless while nothing used USART3's RX path, but would have prevented
receiving anything at all now that this bridge depends on it.

#### PB3's idle state, and what is worth measuring

`PB3` (USART3 TX, the `UART.Rx` net) is `AF_PP` only while the bridge is on;
with it off, `Uart_Tx_Pin_Drive()` leaves the pin as a weak pull-up instead.
The reason is what the net reaches. On the beacon panel `UART.Rx` is **one bus
shared by all ten tags**, landing on ten IN100 `MGPIO4` (UART RX) pins in
parallel, and each of those chips takes its `VCC` from its own cell - so those
rails sit at **1.1-2.7 V**, below this board's VDD rather than at it.

That leaves three options and no free one:

- **Push-pull all the time** (what this firmware did before the `PROG` command)
  holds ten input pins 0.6-2.2 V above their own supplies, forward-biasing each
  chip's upper input clamp with nothing in series to limit it.
- **High-impedance** hands ten CMOS inputs an undefined level - the same mistake
  `PB4`'s pull-up exists to avoid, but on the far side of the connector, where a
  floating UART RX on a powered IN100 can oscillate and draw current out of the
  cell this board is trying to charge.
- **A pull-up** keeps the defined idle-high level while capping the worst case at
  roughly (VDD - Vcell) / 40 kOhm, tens of microamps for the whole bus. It also
  puts `PB3` in the same bounded regime `PB4` has always been in.

The third is what is implemented, as the choice least likely to be wrong.
**None of it has been measured.** The board this was written on has no 16-way
connector fitted for the `DO NOT USE` tail, so `PB3` goes nowhere on it and the
question could not be settled either way. Two things to check on a board that
does have one, in order of how cheaply they close:

1. **Is there series resistance per tag** between the connector's `UART.Rx`
   contact and each `MGPIO4` pin? If the panel already limits the current, the
   whole concern is moot and `PB3` can go back to plain `AF_PP`.
2. **Does driving `PB3` inject into the cells?** This needs no probing of the
   flex, because `MEAS` already reports every rail. With the tail plugged in and
   every channel disabled, read a channel, switch `PB3` between its driven and
   pull-up states, and read it again. Injection at the push-pull end would be
   hundreds of microamps into a 150 uAh cell - several C, so unmissable if real.
   Use an empty slot as the control: it must not move in either state.

Worth measuring rather than arguing about, because an injected charge current
looks exactly like charging working slightly better than it does, which is the
kind of artefact a shared net on this board has produced before.

## Building

Use [platformio](https://platformio.org) to build this project. `platformio.ini` pins the
[ch32v platform package](https://github.com/Community-PIO-CH32V/platform-ch32v) and its
NoneOS SDK to the commits the releases were built with, and PlatformIO installs them on the
first build. If you use the command line, build using:

```
pio run
```

## Flashing

The easiest route is the web app: open [`webapp/`](webapp/), pick a `.bin` in its
**Flash firmware** panel and press Flash. It sends `BOOTLOADER` itself, writes and
verifies over WebUSB, and resets the board back into the application - no buttons,
no replug, and no toolchain. See [`webapp/README.md`](webapp/README.md).

From a shell, `BOOTLOADER` over USB (see `PROTOCOL.md`) resets a running board
straight into ISP, so the button sequence below is only needed when the firmware is
not running or does not enumerate. The upload must follow immediately - the
bootloader times out in a few seconds.

From a shell with [wchisp](https://github.com/ch32-rs/wchisp): switch the board off
with **SW3** (the power slider), hold **SW2** - the boot button, which grounds
`PC17`/`BOOT`, J1's USB `D+` line - and switch SW3 back on while holding it. This is
the "SW2/SW3 sequence" `PROTOCOL.md` refers to; the USB cable can stay plugged in.
Then run:

```
wchisp flash <path to the firmware.bin file>
```
