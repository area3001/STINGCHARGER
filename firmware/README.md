## Sting Charger firmware

This firmware runs on the [CH32X035](https://www.wch-ic.com/products/CH32X035.html) MCU
(U6, CH32X035G8U6) of the Sting Charger board. See
[../Hardware/STINGCHARGER_00.pdf](../Hardware/STINGCHARGER_00.pdf) for the full schematic
(Rev. 00).

Sting Charger is a 10-channel battery charger/monitor controller:

* A CH446Q analog crosspoint switch (U2) muxes 10 battery channels
  (`BAT.CH0`..`BAT.CH9`, from the battery connector P2) down to a single
  ADC input (`BAT_MON` -> a unity-gain buffer op-amp, U3 -> `PA0`), so the
  MCU can read each channel's voltage one at a time.
* 33 WS2812-style RGB LEDs on one chain (`LED.DATA`, `PA7`): 3 per battery
  channel plus 3 for an overall status indicator.
* A push-button-activated "dummy load" (SW1 / T1 / a 470R resistor bank)
  for test/calibration purposes.
* A program connector (P3) carrying UART, a presence-detect pin, and 10
  per-channel enable lines (`EN0`..`EN9`) intended to gate charging on a
  separate board.
* A USB-C connector (J1) wired to the MCU's native USB pins for power and
  ISP flashing (see "Flashing" below). A USB-CDC (virtual COM port) driver
  is available in `lib/usb_cdc/` but not yet wired into `main.c` - see
  `lib/usb_cdc/README.md`.

### Status

This is a firmware **skeleton**, not a finished charger implementation. The
schematic itself marks two blocks as undecided (`DUMMY LOAD?` and
`MOSFET?`), so the following are intentionally left open:

* **Charge control logic.** `EN0`..`EN9` are only ever initialized low
  (disabled) at boot. What should drive them (which channels to charge,
  in what order, for how long) is not implemented.
* **Battery voltage calibration.** `Bat_Mon_Read_mV()` assumes the ADC
  reference equals `VDD` (+5V) and that the buffer op-amp (U3) is unity
  gain, neither of which has been verified against real hardware. The
  red/yellow/green LED thresholds in `Channel_Color_For_mV()` are
  placeholders.
* **CH446Q serial protocol.** `Mux_Write()` shifts out address + data bits
  in the conventional order for this class of crosspoint switch (X3..X0,
  Y2..Y0, then a data bit, MSB first, latched by a STB pulse), but this has
  not been checked against a CH446Q timing diagram or with a logic
  analyzer. See `pioc/README.md` for an alternative, also-unverified driver
  that shifts DAT/CS-CK out via the CH32X035's PIOC coprocessor instead of
  bit-banging them on the main CPU (PIOC's IO0/IO1 already line up with
  `MUX.DAT`/`MUX.CS-CK` on PC18/PC19).
* **UART protocol.** USART3 is initialized (115200 8N1) but nothing is
  sent or parsed yet.
* **USB-CDC.** `lib/usb_cdc/` (see its README) implements a virtual COM
  port over J1's native USB pins, but hasn't been run on real hardware or
  against a host CDC-ACM driver, and isn't called from `main.c` yet.
* **SW2** (near the USB D+/D- lines, pulled up through R7) does not appear
  to connect to any MCU GPIO on the schematic; its purpose is unclear and
  it is not used by this firmware.

### Pinout

| MCU pin | Net (schematic) | Function |
|-|-|-|
| PA0 | `BAT_MON_BUFFER` | ADC input, buffered mux output |
| PA1 | `MUX.RST` | CH446Q reset |
| PA2 | `MUX.STB` | CH446Q strobe/latch |
| PA3 | `DUMMY.LOAD` | Dummy-load MOSFET (T1) gate, output |
| PA4 | `BUTTON` | Dummy-load test button (SW1), active low |
| PA5, PA6 | - | Unused |
| PA7 | `LED.DATA` | WS2812 chain (SPI1 MOSI + DMA) |
| PB0 | - | Debug `PRINT()` output (USART4 TX, `debug` env only) - not on the schematic, TX-only |
| PB3 | `UART.Rx` (USART3 TX) | To program connector P3 |
| PB4 | `UART.Tx` (USART3 RX) | To program connector P3 |
| PB5..PB12, PC14, PC15 | `EN0`..`EN9` | Per-channel enable, to program connector P3 |
| PC0 | `PRG.CONNECT` | Program connector presence detect, active low |
| PC3 | `CHG.CONNECT` | Battery connector presence detect, active low |
| PC16/PC17 | `USB.D_n`/`USB.D_p` | Native USB, connector J1 (power + ISP only) |
| PC18 | `MUX.DAT` | CH446Q serial data (frees the DIO debug pin) |
| PC19 | `MUX.CS/CK` | CH446Q serial clock (frees the DCK debug pin) |

Note: `PB6` doubles as the CH32X035's `BOOT` pin and is used here as `EN1`;
this only matters at reset/power-up (see "Flashing").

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

The mux's `Y1` output is `BAT_MON`; `Y7` (`EXT_MON`) is broken out to a
2-pin test header (P1) but not used by this firmware.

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
`PB6`/`BOOT` low (there is no dedicated boot button on this board per the schematic - short it
to GND, e.g. on the program connector), reconnect the USB cable. Then run:

```
wchisp flash <path to the firmware.bin file>
```
