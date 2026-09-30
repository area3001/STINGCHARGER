# ch446q

PlatformIO library driving the CH446Q analog crosspoint mux (U2) on Sting
Charger. Public API: `inc/ch446q.h`
(`Ch446q_Init()`/`Ch446q_Write()`/`Ch446q_Reset()`), used from
`../../src/main.c`. `src/ch446q.c` implements it one of two ways, chosen at
compile time with the `CH446Q_BITBANG` build flag (see
`../../platformio.ini`) via inline `#if defined(CH446Q_BITBANG)`:

* **Bit-banged (the default).** Toggles DAT/CS-CK (PC18/PC19) as plain
  GPIOs from the main CPU. **Verified on hardware** - see "Status".
* **PIOC-based.** Shifts the same bits out using the CH32X035's PIOC
  coprocessor, the way WCH's own `PIOC_IIC` example implements I2C on top
  of PIOC. **This backend does not boot** - see "Status".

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

Both backends were taken to a board with a logic analyser on
`MUX.RST`/`MUX.DAT`/`MUX.CS-CK`/`MUX.STB` on 30 Sep 2026. That is the test
this section used to ask for, and the two came out very differently.

**The bit-banged backend is verified.** 38 crosspoint writes were captured
across a boot scan and five commands, and every one of them is exactly
seven clock pulses with the switch state presented on DAT and held across
the `STB` pulse rather than clocked as an eighth bit - which is what
CH446DS1 section 5 requires. Write counts matched the commands exactly
(1, 1, 10, 6 for a `MEAS`, 10), and `PING` produced no mux activity at all.

**The PIOC backend does not boot.** A board flashed with it verifies on
write, then enumerates no USB and drives *no edges at all* on the mux
lines. Nothing on those four lines ever moves. Since a merely mis-shifting
coprocessor would still produce edges, the core is not executing this
program at all - the fault is in startup or code loading, not in the wire
protocol below.

The failure was invisible because `Ch446q_Write()` waited on `RB_INT_REQ`
with no timeout, so the first write spins forever, before USB comes up: the
board looks bricked and has no port to ask. That wait is now bounded (1 ms,
against an expected ~21 us), which does not fix the backend but does turn
the hang into a write that visibly does nothing.

**Do not use this backend.** `platformio.ini` therefore defaults to
`-DCH446Q_BITBANG`; removing it selects PIOC and produces a board that does
not start.

Diagnosing it is tractable, and three plausible causes have already been
eliminated by comparison against WCH's own `PIOC_IIC` example and the
RISC8B manual (both in `openwch/ch32x035` under `EVT/EXAM/PIOC/`):

* **The startup sequence is not the fault.** `Ch446q_Init()`'s
  memcpy/`RB_MST_RESET`/`RB_MST_IO_EN`/`RB_MST_CLK_GATE` order is
  byte-for-byte what `PIOC_IIC`'s `main.c` does, including asserting reset
  *after* the code is copied.
* **The `MOV`/`MOVA` operand order is correct**, despite reading backwards:
  the manual gives `MOV reg,A` as `A=[reg]` (a read) and `MOVA reg` as
  `[reg]=A` (a write), so `MOV MUX_BYTE,A` / `MOVA SFR_DATA_EXCH` does load
  the host's byte into the shift source.
* **The prologue matches** - same `ORG`/`DW`/`JMP MCU_START`/`DW 0x0FFF`,
  and `CLK_10`/`DELAY_US` are copied verbatim from the vendor example.

* **The assembler is not the fault.** `risc8b_asm.py` reproduces WCH's
  shipped `PIOC_IIC.BIN` byte-for-byte, all 980 bytes, from their own
  source. (It does have one limitation, found doing that: it cannot parse a
  label alone on its own line. No program here has one.)
* **`BS SFR_SYS_CFG,SB_INT_REQ` is the right completion signal** - it is
  what `PIOC_IIC` and `RGB1W` both use.
* **The USB stack is not being excluded from the build.** Both backends link
  identical symbol sets: 265 symbols, 37 of them USB/CDC, no difference. The
  missing enumeration is a runtime hang, not a link-time omission.

One real bug was found and fixed along the way. `SFR_PORT_DIR` is 1 for
output and 0 for input - `PIOC-EN.pdf` 5.8 says "the default direction after
reset is input", and `RGB1W.ASM` annotates `BS` as `;LOW` (driving) against
`BC` as `;PULLUP`. `MCU_START` used `BC` on both direction bits while its
comment claimed push-pull output, so the program ran with IO0/IO1 as inputs
and drove nothing. **Fixing it does not make the backend boot**, so it was
not the whole story, but it would have produced a silent no-op even once the
hang is solved.

**Two leads remain, both differences from the vendor example:**

1. **WCH enable the PIOC interrupt and we do not.** `PIOC_INIT()` calls
   `NVIC_EnableIRQ(PIOC_IRQn)` and handles completion in `PIOC_IRQHandler`;
   `Ch446q_Write()` instead polls `R8_SYS_CFG & RB_INT_REQ` with the
   interrupt never armed. If that status bit only becomes visible to the
   master when the interrupt path is enabled, polling would never see it -
   which is exactly the observed hang.
2. **We enable a clock they do not.** `Ch446q_Init()` calls
   `RCC_AHBPeriphClockCmd(RCC_AHBPeriph_IO2W, ENABLE)`, which appears
   nowhere in `PIOC_IIC`. Their GPIO configuration is otherwise identical to
   ours line for line.

Each is one flash to test.
