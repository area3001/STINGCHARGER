# ch446q

PlatformIO library driving the CH446Q analog crosspoint mux (U2) on Sting
Charger. Public API: `inc/ch446q.h`
(`Ch446q_Init()`/`Ch446q_Write()`/`Ch446q_Reset()`), used from
`../../src/main.c`. `src/ch446q.c` implements it one of two ways, chosen at
compile time with the `CH446Q_BITBANG` build flag (see
`../../platformio.ini`) via inline `#if defined(CH446Q_BITBANG)`:

* **PIOC-based (default).** Shifts DAT/CS-CK bits out using the CH32X035's
  PIOC coprocessor instead of bit-banging them on the main CPU, the same
  way WCH's own `PIOC_IIC` example implements I2C on top of PIOC.
* **Bit-banged fallback.** Toggles the same two pins (PC18/PC19) as plain
  GPIOs from the main CPU. Use this if the PIOC driver doesn't behave - it
  hasn't been checked against a CH446Q timing diagram or tested on real
  hardware either, see "Status" below.

## Why PIOC fits here

PIOC owns exactly two GPIOs, called IO0/IO1, which by default map to
PC18/PC19 - and those are *already* `MUX.DAT`/`MUX.CS-CK` on this board (see
`../../README.md`'s pinout table), so no rewiring is needed. `MUX.STB`
(PA2) and `MUX.RST` (PA1) are not PIOC pins, so they stay ordinary GPIOs,
configured by `Ch446q_Init()` and pulsed by `Ch446q_Write()`/
`Ch446q_Reset()` exactly the same way regardless of backend - only the
8-bit DAT/CS-CK shift itself differs.

## How the PIOC backend works

`src/ch446q_pioc.asm` is a small program for PIOC's RISC8B core (not C -
see WCH's `CHRISC8B-EN.pdf`/`PIOC-EN.pdf` in the CH32X035 EVT SDK for the
instruction set and SFR map). It idles waiting for the main CPU, then:

1. main CPU writes the byte to shift (`X3 X2 X1 X0 Y2 Y1 Y0 ON`, MSB first
   - same order as the bit-banged backend) into a PIOC data register and
   pokes `R8_CTRL_WR` to start it
2. PIOC clocks the 8 bits out on DAT/CS-CK, using the same ~1us timing as
   the bit-banged backend
3. PIOC sets a "done" flag; `Ch446q_Write()` polls for it, clears it, then
   pulses `MUX.STB` itself (PIOC doesn't own that pin)

This was hand-written against the RISC8B instruction set manual, following
the exact instruction patterns used in WCH's shipped `PIOC_IIC`/`PIOC_UART`/
WS2812 (`RGB1W`) examples.

## Build integration

The PIOC backend needs `ch446q_pioc_inc.h`: a C byte-array of
`src/ch446q_pioc.asm` assembled for PIOC's RISC8B core. Originally this
required WCH's PIOC toolchain - `WASM53B.EXE` (RISC8B assembler) and
`BIN_HEX.EXE` (BIN-to-C-array converter), both 32-bit Windows console
tools, shipped inside the CH32X035 EVT SDK under
`EVT/EXAM/PIOC/Tool_Manual/Tool/` - which meant doing this step on Windows
or under Wine.

That's no longer necessary: `src/risc8b_asm.py` and `src/bin_to_c_header.py`
are from-scratch Python reimplementations of those two tools (reverse
engineered from WCH's `CHRISC8B.PDF` instruction-set manual and validated
byte-for-byte against WCH's own shipped `WASM53B`/`BIN_HEX` output - see
the comments at the top of each script). They run anywhere Python 3 does,
and **this is now fully automatic**: `library.json`'s `build.extraScript`
points at `extra_script.py`, which PlatformIO runs before compiling this
library. It assembles `ch446q_pioc.asm` and generates
`ch446q_pioc_inc.h` into the build directory (nothing is written into this
library's own source tree), then adds that directory to the include path
so `ch446q.c`'s `#include "ch446q_pioc_inc.h"` finds it. It's skipped
entirely for a `CH446Q_BITBANG` build, since that `#include` compiles out
to nothing in that case.

Just run `pio run` (or `pio run -e <env>`) as usual - nothing to do by
hand. `src/build.sh`/`build.bat` still exist for manually re-assembling and
inspecting `ch446q_pioc.LST`/`.BIN` without a full firmware build.

## Status

**Assembles and builds cleanly, but not verified on hardware.** The
generated code builds with no warnings under `pio run` and the RISC8B
opcodes were spot-checked by hand against `ch446q_pioc.LST`, but - like the
bit-banged backend (see `../../README.md`'s open questions) - none of this
has been checked against a CH446Q timing diagram or tested on real
hardware. Do that (ideally with a logic analyzer on DAT/CS-CK/STB) before
relying on it. If the PIOC backend doesn't behave, adding
`-DCH446Q_BITBANG` to an environment's `build_flags` in
`../../platformio.ini` switches to the bit-banged fallback instead.
