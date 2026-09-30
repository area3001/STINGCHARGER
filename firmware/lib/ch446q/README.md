# ch446q

PlatformIO library driving the CH446Q analog crosspoint mux (U2) on Sting
Charger. Public API: `inc/ch446q.h`
(`Ch446q_Init()`/`Ch446q_Write()`/`Ch446q_Reset()`), used from
`../../src/main.c`. `src/ch446q.c` implements it one of two ways, chosen at
compile time with the `CH446Q_BITBANG` build flag (see
`../../platformio.ini`) via inline `#if defined(CH446Q_BITBANG)`:

* **Bit-banged.** Toggles DAT/CS-CK (PC18/PC19) as plain GPIOs from the main
  CPU. Verified on hardware; select it with `release_bitbang`/`debug_bitbang`.
* **PIOC-based.** Shifts the same bits out using the CH32X035's PIOC
  coprocessor, the way WCH's own `PIOC_IIC` example implements I2C on top
  of PIOC. **Faster, deterministic, and the default.** Requires RAM capped at
  16K, which the `release`/`debug` environments do. See "Status".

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

**Both backends are verified on hardware** (30 Sep 2026), with a logic analyser
on `MUX.RST`/`MUX.DAT`/`MUX.CS-CK`/`MUX.STB` and the same command sequence sent
to each: `PING`, `CHARGE 001 1`, `CHARGE 001 0`, `CHARGE 3FF 1`, `MEAS 0`,
`CHARGE 3FF 0`.

Both drive the wire protocol CH446DS1 section 5 requires: **every write is
exactly seven clock pulses**, with the switch state presented on DAT and held
across the `STB` pulse rather than clocked as an eighth bit. Write counts matched
the commands exactly on both - 1, 1, 10, 6 for the `MEAS`, 10 - and `PING`
produced no mux activity at all.

| | clock period | |
|---|---|---|
| bit-banged | 11.40 us median, 11.04-11.40 spread | varies with what the CPU is doing |
| PIOC | **3.30 us**, min and median identical | 3.45x faster and deterministic |

PIOC is the better backend, which is what it was written for, and it is now the
default: `release` and `debug` select it and cap RAM at 16K. The bit-banged one
stays available as `release_bitbang`/`debug_bitbang`, needs no linker constraint,
and keeps all 20K.

### Why PIOC did not boot, and what it cost to find

A board built with the PIOC backend used to flash, verify, and then enumerate no
USB and drive no edges at all. The cause was not in this driver, the assembly, or
the coprocessor handshake:

**PIOC's program is loaded at `PIOC_SRAM_BASE` = `SRAM_BASE + 0x4000`, and the
platform's stock CH32X035 linker script declares the full 20K of RAM.** That puts
`_eusrstack` at `0x20005000` and grows the stack down through `0x20004000`, so
`Ch446q_Init()`'s `memcpy` wrote the coprocessor blob straight into the live
stack. The firmware died before `main()` got as far as USB. WCH's own PIOC
example ships a linker script capped at 16K for precisely this reason.

Capping RAM at 16K fixes it. `lib/ch446q/Link_CH32X035_pioc.ld` does that, the
`release`/`debug` environments select it, and `extra_script.py` now
**fails the build** rather than let a PIOC backend link against an overlapping
RAM region again. A bit-banged build touches none of that area and keeps all 20K.

Things that were investigated and were *not* the fault, recorded so nobody
repeats them: the startup sequence is byte-for-byte WCH's own; `MOV`/`MOVA`
operand order is correct despite reading backwards (`MOV reg,A` is a read);
`risc8b_asm.py` reproduces WCH's shipped `PIOC_IIC.BIN` byte-for-byte from their
source; `BS SFR_SYS_CFG,SB_INT_REQ` is the signal both vendor examples use;
arming `PIOC_IRQn` instead of polling changes nothing; and both backends link
identical symbol sets, so the USB stack was never being excluded.

One genuine bug was found along the way and is fixed: `SFR_PORT_DIR` is 1 for
output and 0 for input, and `MCU_START` used `BC` on both direction bits while
its comment claimed push-pull output, so the program would have run with
IO0/IO1 as inputs and driven nothing.

