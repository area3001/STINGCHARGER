#!/bin/sh
# Assembles ch446q_pioc.asm into ch446q_pioc_inc.h, the macOS/Linux
# counterpart to build.bat.
#
# Uses risc8b_asm.py and bin_to_c_header.py - from-scratch Python
# reimplementations of WCH's WASM53B.EXE (RISC8B assembler) and BIN_HEX.EXE
# (/C mode, BIN-to-C-array converter), reverse engineered from CHRISC8B.PDF
# and validated byte-for-byte against WCH's own shipped tool output (see the
# comments at the top of each script). No Windows or Wine required.
#
# Output: ch446q_pioc.BIN, ch446q_pioc.LST, and ch446q_pioc_inc.h (the C
# byte-array initializer ch446q_pioc.c #includes - see README.md).

set -e
cd "$(dirname "$0")"

python3 risc8b_asm.py ch446q_pioc.asm
python3 bin_to_c_header.py ch446q_pioc.BIN ch446q_pioc_inc.h
