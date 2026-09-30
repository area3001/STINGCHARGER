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
* 33 WS2812-style RGB LEDs on one chain (`LED.DATA`, `PA7`): 3 per battery
  channel plus 3 for an overall status indicator - **eleven groups of three, not
  ten.** The status group is last in the array (`STATUS_LED_BASE` = 30) but
  appears **first** on the board, so reading the display left to right gives
  `[STATUS] [CH9=beacon 1] [CH8=beacon 2] ... [CH0=beacon 10]`.

  Worth stating because it is an easy and expensive mistake: the status group
  shows **solid green whenever a battery pack is connected** (blue for a
  programmer, off for neither), and it does that from the moment a sheet is
  plugged in, before any scan. Counting it as the first channel therefore makes
  every column read one beacon out, and makes an apparently full cell appear at a
  position that may be empty. It is not a measurement and no threshold or drain
  setting affects it.
* A user button (SW1, `PA4`) that triggers a scan of all 10 channels on
  each press - see "Channel scan" below.
* T1 + a 470R resistor bank: a MOSFET-switched "dummy load" for
  test/calibration purposes, toggled on/off every
  `DUMMY_LOAD_TOGGLE_INTERVAL_S` seconds by a TIM3 timer interrupt (see
  "Status" - what should actually drive it is still open).
* A program connector (P3) carrying UART (USART3, bridged transparently to
  USB - see below), a presence-detect pin, and 10 per-channel enable lines
  (`EN0`..`EN9`) intended to gate charging on a separate board.
* A USB-C connector (J1) wired to the MCU's native USB pins for power, ISP
  flashing (see "Flashing" below), and a USB-CDC (virtual COM port) driver
  (`lib/usb_cdc/`) exposing two virtual COM ports: one carries a
  request/response host command protocol (measure/enable/charge/monitor a
  channel, plus the channel-scan results) - see "Host command protocol"
  below - the other is a transparent byte-for-byte bridge to USART3/P3 (so
  a host can talk to whatever's on the program connector over USB instead
  of needing its own UART adapter) - see `lib/usb_cdc/README.md` and
  "UART <-> USB bridge" below.

### Known: an unpopulated channel reports an artefact, not a voltage

On a partly populated sheet, empty channels do not read zero. They report a
reproducible fraction - measured 0.605 - of whatever channel was measured before
them, decaying when read repeatedly. The cause is the `BAT_MON` bus: it is shared
by every channel, holds the previous reading, and an empty channel is too
high-impedance to overwrite it.

The drain that is supposed to prevent this is ineffective as it stands. See the
comment on `NODE_DRAIN_US` in `src/main.c` for what was measured, which four
variants were tried, and why three of them made it worse. **It needs a meter on
P1 and on the `BAT_MON` net before anyone changes it again.**

Consequences worth knowing meanwhile: the button scan and the VU meter show these
artefacts as cell states, so an empty position can light up; and repeated presses
can raise the readings, because the charger is reconnected between scans. A fully
populated sheet hides all of it, since every channel then has a cell to drive the
bus.

### Status

This is a firmware **skeleton**, not a finished charger implementation. The
schematic itself marks two blocks as undecided (`DUMMY LOAD?` and
`MOSFET?`), so the following are intentionally left open:

* **Charge control logic.** `EN0`..`EN9` are only ever initialized low
  (disabled) at boot. What should drive them (which channels to charge,
  in what order, for how long) is not implemented.
* **Dummy load.** `PA3`/`DUMMY.LOAD` (T1's gate) is **held on for as long as
  any channel is charging**, and off otherwise - `Dummy_Load_Update()`, called
  wherever the charge mask changes and re-asserted by `TIM3_IRQHandler()`.

  Its job is to keep a USB power bank awake. Ten solid-state cells draw
  milliamps only briefly - they take most of their charge within minutes -
  after which the whole panel falls to microamps, far below the load at which a
  bank concludes nothing is connected. Banks switch off under negligible load
  by design, under the power-saving rules they are sold to, and one was
  observed doing exactly that partway through charging a panel of empty tags.

  That matters more than it sounds, because the panel then feeds the board
  backwards through the charge rail - a charged panel connected with no USB
  cable at all still lights the LEDs - so a stalled charger looks identical to
  a working one while the cells drain.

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
* **Channel scan blocks the main loop.** The ~200ms button-triggered scan
  (see "Channel scan") uses the same blocking `Delay_Ms()`/`Delay_Us()` as
  the rest of this firmware; there's no background timer to make it
  non-blocking, so nothing else (status LEDs, USB-CDC RX, the UART bridge,
  a second button press) is serviced mid-scan.
* **USB-CDC.** `lib/usb_cdc/` (see its README) implements two virtual COM
  ports over J1's native USB pins (one composite device, two CDC-ACM
  functions), both now wired into `main.c` - see "Channel scan" and "UART
  <-> USB bridge". Still hasn't been run on real hardware or against a host
  CDC-ACM driver.
* **SW2** (near the USB D+/D- lines, pulled up through R7) does not appear
  to connect to any MCU GPIO on the schematic; its purpose is unclear and
  it is not used by this firmware.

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
| PB3 | `UART.Rx` (USART3 TX) | To program connector P3; bridged to USB, see "UART <-> USB bridge" |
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
(read directly off the schematic, not sequential):

| Channel | CH446Q X input |
|-|-|
| BAT.CH0 | X14 |
| BAT.CH1 | X15 |
| BAT.CH2 | X6 |
| BAT.CH3 | X7 |
| BAT.CH4 | X8 |
| BAT.CH5 | X9 |
| BAT.CH6 | X10 |
| BAT.CH7 | X11 |
| BAT.CH8 | X13 |
| BAT.CH9 | X12 |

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
2. Wait `MUX_SETTLE_MS` (10ms, `#define`d in `main.c`).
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

Once all 10 channels have been measured, `Run_Channel_Scan()` calls
`Mux_Connect_Charger()`: disable every crosspoint, wait `MUX_SETTLE_MS`,
then connect *every* `BAT.CHx` to the charger output (`Y0`) at once (again,
one `Ch446q_Write()` per channel - configure and enable happen together,
same as during the scan itself). This is what keeps every connected ITEN cell
charging between scans, rather than leaving them all disconnected until the
next button press.

`Run_Channel_Scan()` also (re)starts a `VU_METER_DISPLAY_S` (5s) countdown
(`vu_meter_off_in_ms`), decremented by `MAIN_LOOP_PERIOD_MS` on every main
loop iteration - no separate timer peripheral, since the main loop already
runs on its own steady ~20ms cadence (`Delay_Ms(MAIN_LOOP_PERIOD_MS)` at the
bottom of it). When it reaches 0, `Clear_Channel_LEDs()` blanks the 30
channel LEDs (the 3 STATUS LEDs are unaffected), so the last scan's VU-meter
reading doesn't stay lit indefinitely. Pressing the button again mid-countdown
restarts it from `VU_METER_DISPLAY_S` once the new scan finishes.

The whole scan (10 channels x ~20ms of settling + sampling each, plus the
charger-reconnect step) blocks the main loop for roughly 200ms, same as
every other mux/ADC/LED operation in this firmware - there's no background
timer to make the `MUX_SETTLE_MS` waits non-blocking (see "Status"). `main()`
also calls `Mux_Connect_Charger()` once at startup (right after
`Ch446q_Init()`), so every channel charges by default from power-up, not
just after the first button press.

### Host command protocol

`USB_CDC_REPORT_PORT` (`main.c`, instance `0`) carries a line-based
request/response protocol - a host sends `MEAS`/`ENABLE`/`CHARGE`/`MONITOR`/
`PING` commands and gets a matching response, and the button-triggered
channel scan above sends its `!MEAS`/`!SCAN_DONE` results as unsolicited
events on the same port. See [`PROTOCOL.md`](PROTOCOL.md) for the full wire
format, and [`webapp/`](webapp/) for a browser (Web Serial API) client that
speaks it - `Protocol_Service()` in `main.c` implements the device side.

### UART <-> USB bridge

`USB_CDC_UART_BRIDGE_PORT` (`main.c`, currently instance `1`) is bridged
transparently, byte-for-byte, to USART3/the program connector (P3) - it
carries no protocol of its own, so a host can talk to whatever's on the
other end of P3 (e.g. a device being programmed) over USB instead of
needing a separate UART adapter wired to P3 directly.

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

## Building

Use [platformio](https://platformio.org) to build this project. You should install the
[ch32v platform package](https://github.com/Community-PIO-CH32V/platform-ch32v) as well. If
you use the command line, build using:

```
pio run
```

## Flashing

The easiest way to flash Sting Charger is using the USB-C port and a tool like
[wchisp](https://github.com/ch32-rs/wchisp). First, disconnect the USB cable. While holding
`PC17`/`BOOT` low (this is J1's USB `D+` line - there is no dedicated boot button or test point
broken out on this board per the schematic, so this means shorting `D+` to GND directly at the
USB-C connector), reconnect the USB cable. Then run:

```
wchisp flash <path to the firmware.bin file>
```
