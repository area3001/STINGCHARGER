# CH446Q over PIOC

This is an alternative driver for the CH446Q mux (U2) that shifts its
DAT/CS-CK bits out using the CH32X035's PIOC coprocessor instead of
bit-banging them on the main CPU, the same way WCH's own `PIOC_IIC` example
implements I2C on top of PIOC (see
`~/development/personal/fri3d/ch32x035/EVT/EXAM/PIOC/PIOC_IIC/`, which this
was modeled on).

**It is not wired into the default build.** These files live outside
`../src/` on purpose, because `ch446q_pioc.c` `#include`s a generated
header (`ch446q_pioc_inc.h`) that doesn't exist yet - see "Build" below.
The existing bit-banged driver in `../src/main.c` (`Mux_Write()`) keeps
working unchanged either way.

## Why PIOC fits here

PIOC owns exactly two GPIOs, called IO0/IO1, which by default map to
PC18/PC19 - and those are *already* `MUX.DAT`/`MUX.CS-CK` on this board (see
`../README.md`'s pinout table), so no rewiring is needed. `MUX.STB` (PA2)
and `MUX.RST` (PA1) are not PIOC pins, so they stay ordinary GPIOs, pulsed
from the main CPU exactly as `Mux_Write()`/`Mux_Reset()` already do - only
the 8-bit DAT/CS-CK shift itself moves to PIOC.

## How it works

`ch446q_pioc.asm` is a small program for PIOC's RISC8B core (not C - see
WCH's `CHRISC8B-EN.pdf`/`PIOC-EN.pdf` in the same EVT SDK tree for the
instruction set and SFR map). It idles waiting for the main CPU, then:

1. main CPU writes the byte to shift (`X3 X2 X1 X0 Y2 Y1 Y0 ON`, MSB first
   - same order as `Mux_Write()`) into a PIOC data register and pokes
   `R8_CTRL_WR` to start it
2. PIOC clocks the 8 bits out on DAT/CS-CK, using the same ~1us timing as
   the existing bit-banged version
3. PIOC sets a "done" flag; `Ch446q_PIOC_Write()` polls for it, clears it,
   then pulses `MUX.STB` itself (PIOC doesn't own that pin)

This was hand-written against the RISC8B instruction set manual, following
the exact instruction patterns used in WCH's shipped `PIOC_IIC`/`PIOC_UART`/
WS2812 (`RGB1W`) examples, but **has not been assembled or run** - see
"Status" below.

## Build

You need WCH's PIOC toolchain, `WASM53B.EXE` (RISC8B assembler) and
`BIN_HEX.EXE` (BIN-to-C-array converter), both 32-bit Windows console
tools. They ship inside the CH32X035 EVT SDK, under
`EVT/EXAM/PIOC/Tool_Manual/Tool/`, or from WCH's website. This Mac has
neither the tools nor Wine, so this step has to happen on Windows (or under
Wine/an emulator elsewhere) - see `build.bat` (adjust the `TOOLS` path to
wherever you extracted them):

```
cd firmware/pioc
build.bat
```

This produces `ch446q_pioc.LST` (disassembly - check it against the source
before trusting it) and `ch446q_pioc_inc.h` (the C byte array
`ch446q_pioc.c` includes).

## Integrate

Once `ch446q_pioc_inc.h` exists:

1. Copy `ch446q_pioc.c`/`.h` into `../src/`.
2. In `../src/main.c`, `#include "ch446q_pioc.h"`, call `Ch446q_PIOC_Init()`
   instead of (or alongside) `Mux_GPIO_Init()`, and call
   `Ch446q_PIOC_Write(x, y, on)` instead of `Mux_Write(x, y, on)` (called
   from `Mux_Select_Channel()`). Keep `Mux_Reset()` as-is - PIOC doesn't
   touch `MUX.RST`.
3. `pio run`.

## Status

**Not verified.** Like the existing bit-banged driver (see `../README.md`'s
open questions), this hasn't been checked against a CH446Q timing diagram,
assembled with WASM53B, or tested on real hardware - do that (ideally with
a logic analyzer on DAT/CS-CK/STB) before relying on it. If it doesn't
behave, the bit-banged `Mux_Write()` in `../src/main.c` is the known-working
fallback.
