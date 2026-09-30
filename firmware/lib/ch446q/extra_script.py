"""
PlatformIO extraScript for the ch446q library (see library.json).

The PIOC backend in ch446q.c (used unless CH446Q_BITBANG is defined) needs
ch446q_pioc_inc.h: a C byte-array of the assembled ch446q_pioc.asm
PIOC/RISC8B program, normally produced by WCH's WASM53B/BIN_HEX tools (see
README.md). This script runs risc8b_asm.py/bin_to_c_header.py - from-scratch
Python reimplementations of those two tools - to (re)generate that header
into the build directory before ch446q.c is compiled, and adds that
directory to the include path so `#include "ch446q_pioc_inc.h"` finds it.

Skipped entirely for a CH446Q_BITBANG build: that #include compiles out to
nothing in that case (see ch446q.c's #if !defined(CH446Q_BITBANG)), so
there's no need to assemble anything or to have Python available.

Also adds the firmware's own src/ (Delay_Us() in debug.h, used by both
backends) to this library's include path - PlatformIO only exposes a
project's top-level include/ to its libraries automatically, not src/.
"""

import os
import re
import shutil
import subprocess
import sys

Import("env", "pio_lib_builder")

LIB_SRC_DIR = os.path.join(pio_lib_builder.path, "src")
GEN_DIR = os.path.join(env.subst("$BUILD_DIR"), "ch446q_pioc_gen")


def is_bitbang_build():
    for define in env.get("CPPDEFINES", []):
        name = define[0] if isinstance(define, (list, tuple)) else define
        if name == "CH446Q_BITBANG":
            return True
    return False


def check_pioc_ram_limit():
    """Refuse to build a PIOC backend whose RAM overlaps the PIOC code area.

    PIOC's program is loaded at PIOC_SRAM_BASE = SRAM_BASE + 0x4000, and the
    platform's stock CH32X035 script declares the full 20K of RAM. That puts
    _eusrstack at 0x20005000 and grows the stack straight down through
    0x20004000, so Ch446q_Init()'s memcpy writes the coprocessor blob into the
    live stack: the firmware flashes, verifies, and then dies before USB comes
    up, with nothing on the mux lines and no port to ask. It cost an evening to
    find, so it fails the build now instead of the board.

    WCH's own PIOC example ships a linker script capped at 16K for this reason.
    Use the release_pioc / debug_pioc environments, which point at
    lib/ch446q/Link_CH32X035_pioc.ld.
    """
    ld = env.get("LDSCRIPT_PATH")
    if not ld or not os.path.isfile(ld):
        return
    with open(ld) as fh:
        text = fh.read()
    m = re.search(r"RAM \(xrw\)\s*:\s*ORIGIN\s*=\s*0x20000000\s*,\s*LENGTH\s*=\s*(\d+)K", text)
    if m and int(m.group(1)) > 16:
        raise SystemExit(
            "\nch446q: refusing to build the PIOC backend with %sK of RAM.\n"
            "  %s lets the stack run down through PIOC_SRAM_BASE (0x20004000),\n"
            "  so loading the coprocessor program overwrites it and the board\n"
            "  dies before USB. Build env release_pioc/debug_pioc instead, or\n"
            "  cap RAM at 16K.\n" % (m.group(1), ld)
        )


def generate_pioc_inc_header():
    asm_src = os.path.join(LIB_SRC_DIR, "ch446q_pioc.asm")
    asm_inc = os.path.join(LIB_SRC_DIR, "PIOC_INC.ASM")
    inc_header = os.path.join(GEN_DIR, "ch446q_pioc_inc.h")

    # Skip re-assembling if nothing has changed since the last build.
    if os.path.isfile(inc_header) and os.path.getmtime(inc_header) >= max(
        os.path.getmtime(asm_src), os.path.getmtime(asm_inc)
    ):
        return

    os.makedirs(GEN_DIR, exist_ok=True)
    # risc8b_asm.py writes its .BIN/.LST next to the source it's given, and
    # resolves the asm's "INCLUDE PIOC_INC.ASM" relative to that same
    # directory - so assemble a copy in the build dir, not the library's
    # own src/, to keep generated files out of the source tree entirely.
    shutil.copy2(asm_src, GEN_DIR)
    shutil.copy2(asm_inc, GEN_DIR)
    asm_copy = os.path.join(GEN_DIR, "ch446q_pioc.asm")
    bin_path = os.path.join(GEN_DIR, "ch446q_pioc.BIN")

    subprocess.run(
        [sys.executable, os.path.join(LIB_SRC_DIR, "risc8b_asm.py"), asm_copy],
        check=True,
    )
    subprocess.run(
        [
            sys.executable,
            os.path.join(LIB_SRC_DIR, "bin_to_c_header.py"),
            bin_path,
            inc_header,
        ],
        check=True,
    )


env.Append(CPPPATH=[env["PROJECT_SRC_DIR"]])

if not is_bitbang_build():
    check_pioc_ram_limit()
    generate_pioc_inc_header()
    env.Append(CPPPATH=[GEN_DIR])
