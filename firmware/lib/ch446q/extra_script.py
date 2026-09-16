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
    generate_pioc_inc_header()
    env.Append(CPPPATH=[GEN_DIR])
