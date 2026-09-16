#!/usr/bin/env python3
"""
bin_to_c_header.py - reimplementation of WCH's BIN_HEX.EXE (/C mode).

Converts a WASM53B .BIN file (raw little-endian 16-bit PIOC opcodes) into
the same C byte-array-initializer format BIN_HEX.EXE /C produces: 16 bytes
per line, "0xXX" uppercase hex, a trailing ASCII-art comment per line, and
no enclosing "static const ... = " (the including .c file supplies that).

Format verified byte-for-byte against WCH's own shipped output, e.g.
EVT/EXAM/PIOC/PIOC_IIC/Asm/PIOC_IIC_inc.h.

Usage:
    python3 bin_to_c_header.py INPUT.BIN OUTPUT.h
"""

import sys


def to_c_header(data: bytes) -> str:
    out = []
    for i in range(0, len(data), 16):
        chunk = data[i:i + 16]
        indent = "\t\t\t\t{" if i == 0 else "\t\t\t\t "
        hex_bytes = ",".join(f"0x{b:02X}" for b in chunk)
        is_last_chunk = (i + 16) >= len(data)
        terminator = "};" if is_last_chunk else ","
        # Matches BIN_HEX.EXE: printable range excludes the space character
        # (0x20 -> '.', i.e. isgraph() not isprint()) and '/' (0x2F -> '.',
        # presumably to avoid ever rendering "/*"/"*/" inside the enclosing
        # C comment; '*' 0x2A is excluded on the same assumption, though no
        # reference sample happened to contain one to confirm against).
        ascii_comment = "".join(chr(b) if (0x21 <= b <= 0x7E and b not in (0x2A, 0x2F)) else "." for b in chunk)
        out.append(f"{indent}{hex_bytes}{terminator}\t/* {ascii_comment} */")
    return "\n".join(out) + "\n"


def main(argv):
    if len(argv) != 3:
        print("usage: bin_to_c_header.py INPUT.BIN OUTPUT.h")
        return 1
    with open(argv[1], "rb") as f:
        data = f.read()
    if not data:
        print(f"error: '{argv[1]}' is empty")
        return 1
    with open(argv[2], "w", encoding="ascii", newline="\n") as f:
        f.write(to_c_header(data))
    print(f"Create data file {argv[2]}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
