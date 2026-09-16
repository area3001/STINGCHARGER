#!/usr/bin/env python3
"""
risc8b_asm.py - A from-scratch reimplementation of WCH's WASM53B.EXE
(the WCH-RISC8B / PIOC assembler used by CH32X035's programmable IO core).

Reverse engineered from:
  - DS/CHRISC8B.PDF   : the official RISC8B instruction-set & assembler manual
                         (exact bit-level opcode encodings, addressing modes,
                         expression syntax, statement grammar, pseudo-ops).
  - UART/PIOC_UART/*.LST/*.ASM : real assembler output, used to empirically
                         verify every encoding formula below against ground
                         truth (source line -> PC -> 16-bit opcode).

Usage:
    python3 risc8b_asm.py SOURCE.ASM [/F | --full]

Produces SOURCE.LST and SOURCE.BIN next to the source file, mirroring
WASM53B's own behaviour (little-endian 16-bit words, one word per
instruction, /F pads to the full 4096-word (8KB) program space).
"""

import os
import sys


class AsmError(Exception):
    pass


# ---------------------------------------------------------------------------
# Expression tokenizer / evaluator
#
# Per CHRISC8B.PDF section 6.3/6.4:
#   - numbers: 0x../0X.. hex, H'..' hex, 0b../0B.. binary, B'..' binary,
#              0d../0D.. decimal, D'..' decimal, plain decimal, 'c' char
#   - operators: + - * / % & | ^ ~ << >>, evaluated **right to left** with
#     NO precedence (rightmost operator binds first, its result becomes the
#     right operand of the operator to its left, and so on)
#   - unary '-' (missing left operand defaults to 0) and unary '~'
#   - results of ~, << and >> are clamped to 0-255
# ---------------------------------------------------------------------------

def _parse_numeric_word(word):
    w = word
    if len(w) >= 2 and w[0] == '0' and w[1] in 'xX':
        return int(w[2:], 16)
    if len(w) >= 2 and w[0] == '0' and w[1] in 'bB':
        return int(w[2:], 2)
    if len(w) >= 2 and w[0] == '0' and w[1] in 'dD':
        return int(w[2:], 10)
    return int(w, 10)


def tokenize_expr(s):
    tokens = []
    i, n = 0, len(s)
    while i < n:
        c = s[i]
        if c.isspace():
            i += 1
            continue
        if c == '<' and i + 1 < n and s[i + 1] == '<':
            tokens.append(('op', '<<')); i += 2; continue
        if c == '>' and i + 1 < n and s[i + 1] == '>':
            tokens.append(('op', '>>')); i += 2; continue
        if c in '+-*/%&|^~':
            tokens.append(('op', c)); i += 1; continue
        if c == "'":
            if i + 2 < n and s[i + 2] == "'":
                tokens.append(('num', ord(s[i + 1])))
                i += 3
                continue
            raise AsmError(f"invalid char literal near '{s[i:]}'")
        if c in 'HhBbDd' and i + 1 < n and s[i + 1] == "'":
            j = s.find("'", i + 2)
            if j < 0:
                raise AsmError(f"unterminated quoted literal near '{s[i:]}'")
            base = {'h': 16, 'b': 2, 'd': 10}[c.lower()]
            tokens.append(('num', int(s[i + 2:j], base) if j > i + 2 else 0))
            i = j + 1
            continue
        if c.isdigit():
            j = i
            while j < n and s[j].isalnum():
                j += 1
            tokens.append(('num', _parse_numeric_word(s[i:j])))
            i = j
            continue
        if c.isalpha() or c in '_$#@':
            j = i
            while j < n and (s[j].isalnum() or s[j] in '_$#@'):
                j += 1
            tokens.append(('id', s[i:j]))
            i = j
            continue
        raise AsmError(f"unexpected character '{c}' in expression '{s}'")
    return tokens


def _parse_primary(tokens, idx, lookup):
    if idx >= len(tokens):
        raise AsmError("expression ends unexpectedly")
    tok = tokens[idx]
    if tok[0] == 'op' and tok[1] == '-':
        val, idx2 = _parse_primary(tokens, idx + 1, lookup)
        return (-val), idx2
    if tok[0] == 'op' and tok[1] == '~':
        val, idx2 = _parse_primary(tokens, idx + 1, lookup)
        return (~val) & 0xFF, idx2
    if tok[0] == 'num':
        return tok[1], idx + 1
    if tok[0] == 'id':
        name = tok[1].upper()
        if name not in lookup:
            raise AsmError(f"undefined label '{tok[1]}'")
        return lookup[name], idx + 1
    raise AsmError(f"unexpected token {tok}")


def _apply_op(op, a, b):
    if op == '+': return a + b
    if op == '-': return a - b
    if op == '*': return a * b
    if op == '/': return a // b if b != 0 else 0
    if op == '%': return a % b if b != 0 else 0
    if op == '&': return a & b
    if op == '|': return a | b
    if op == '^': return a ^ b
    if op == '<<': return (a << b) & 0xFF
    if op == '>>': return (a >> b) & 0xFF
    raise AsmError(f"unknown operator '{op}'")


def eval_expr(text, lookup):
    tokens = tokenize_expr(text)
    if not tokens:
        raise AsmError("empty expression")
    values = []
    idx = 0
    val, idx = _parse_primary(tokens, idx, lookup)
    values.append(val)
    ops = []
    while idx < len(tokens):
        tok = tokens[idx]
        if tok[0] != 'op':
            raise AsmError(f"expected operator in expression '{text}'")
        ops.append(tok[1])
        idx += 1
        val, idx = _parse_primary(tokens, idx, lookup)
        values.append(val)
    result = values[-1]
    for i in range(len(ops) - 1, -1, -1):
        result = _apply_op(ops[i], values[i], result)
    return result


# ---------------------------------------------------------------------------
# Instruction encoding tables
#
# Every RISC8B instruction is one 16-bit word. Formulas below were derived
# from CHRISC8B.PDF's binary opcode column and verified bit-for-bit against
# PIOC_UART.LST (see e.g. MOVA F -> 0x1000|F, MOV F,d -> (d<<12)|0x200|F,
# INC/DEC/.../RCR f,d -> (d<<12)|base|f, BC/BS/BTSC/BTSS f,b ->
# base|(b<<8)|f, JMP/CALL -> base|addr12, JNZ/JZ/JNC/JC -> base|addr10, etc).
# ---------------------------------------------------------------------------

FIXED = {
    'NOP': 0x0000, 'CLRA': 0x0004,
    'CLRWDT': 0x0008, 'WDT': 0x0008,
    'SLEEP': 0x000C, 'HALT': 0x000C,
    'WAITRD': 0x0010,
    'WAITWR': 0x0014, 'WAITSPI': 0x0014,
    'RDCODE': 0x0018,
    'WRCODE': 0x001C,
    'PUSHAS': 0x0020, 'PUSH': 0x0020,
    'POPAS': 0x0024, 'POP': 0x0024,
    'PUSHA2': 0x0028,
    'POPA2': 0x002C,
    'RET': 0x0030, 'RETURN': 0x0030,
    'RETZ': 0x0034, 'RETOK': 0x0034,
    'RETIE': 0x0038, 'RETI': 0x0038,
}

K2_TABLE = {'SLEEPX': 0x000C, 'RCODE': 0x0018, 'EXEC': 0x001C}      # base | (k2 & 3)
B3_TABLE = {'WAITB': 0x0010}                                        # base | (b & 7)
A2_TABLE = {'BCTC': 0x001C}                                         # base | (a & 3)
AB_TABLE = {'BP1F': 0x0080, 'BP2F': 0x00A0, 'BG1F': 0x00C0, 'BG2F': 0x00E0}
                                                                     # base | ((a&3)<<3) | (b&7)

CLR_F = {'CLR': 0x0100}                                             # base | (f & 0xFF)
MOVA_F9 = {'MOVA': 0x1000}                                          # base | (F & 0x1FF)
MOV_F9_D = {'MOV': 0x0200}                                          # (d<<12) | base | (F & 0x1FF)

FD_TABLE = {
    'INC': 0x0400, 'INCF': 0x0400,
    'DEC': 0x0500, 'DECF': 0x0500,
    'INCSZ': 0x0600, 'INCFSZ': 0x0600,
    'DECSZ': 0x0700, 'DECFSZ': 0x0700,
    'SWAP': 0x0800, 'SWAPF': 0x0800,
    'AND': 0x0900, 'ANDF': 0x0900,
    'IOR': 0x0A00, 'IORF': 0x0A00,
    'XOR': 0x0B00, 'XORF': 0x0B00,
    'ADD': 0x0C00, 'ADDF': 0x0C00,
    'SUB': 0x0D00, 'SUBF': 0x0D00,
    'RCL': 0x0E00, 'RCLF': 0x0E00, 'RLF': 0x0E00,
    'RCR': 0x0F00, 'RCRF': 0x0F00, 'RRF': 0x0F00,
}                                                                    # (d<<12) | base | (f & 0xFF)

FB_TABLE = {
    'BC': 0x4000, 'BCF': 0x4000,
    'BS': 0x4800, 'BSF': 0x4800,
    'BTSC': 0x5000, 'BTFSC': 0x5000,
    'BTSS': 0x5800, 'BTFSS': 0x5800,
}                                                                    # base | ((b&7)<<8) | (f & 0xFF)

K8_TABLE = {
    'RETL': 0x2000, 'DB': 0x2000,
    'RETLN': 0x2100, 'RETER': 0x2100,
    'MOVA1F': 0x2300,
    'MOVA2F': 0x2500,
    'MOVA2P': 0x2600,
    'MOVA1P': 0x2700,
    'MOVL': 0x2800,
    'ANDL': 0x2900,
    'IORL': 0x2A00,
    'XORL': 0x2B00,
    'ADDL': 0x2C00,
    'SUBL': 0x2D00,
    'CMPLN': 0x2E00,
    'CMPL': 0x2F00,
}                                                                    # base | (k & 0xFF)

K9_TABLE = {'MOVIP': 0x2200}                                        # base | (k9 & 0x1FF)
K10_TABLE = {'MOVIA': 0x2400}                                       # base | (k10 & 0x3FF)

ADDR12_TABLE = {'JMP': 0x6000, 'GOTO': 0x6000, 'CALL': 0x7000}      # base | (addr & 0xFFF)
ADDR10_TABLE = {'JNZ': 0x3000, 'JZ': 0x3400, 'JNC': 0x3800, 'JC': 0x3C00}
                                                                     # base | (addr & 0x3FF)

CMPZ_TABLE = {'CMPZ': 0x8000}                                       # 0x8000 | ((K7&0x7F)<<8) | (addr&0xFF)

RESERVED_DIRECTIVES = {'ORG', 'INCLUDE', 'END'}

ALL_MNEMONICS = set()
for tbl in (FIXED, K2_TABLE, B3_TABLE, A2_TABLE, AB_TABLE, CLR_F, MOVA_F9,
            MOV_F9_D, FD_TABLE, FB_TABLE, K8_TABLE, K9_TABLE, K10_TABLE,
            ADDR12_TABLE, ADDR10_TABLE, CMPZ_TABLE):
    ALL_MNEMONICS.update(tbl.keys())
ALL_MNEMONICS.add('DW')


def _d_bit(token):
    if token is None or token == '':
        return 1
    t = token.strip().upper()
    if t in ('0', 'A'):
        return 0
    if t in ('1', 'F'):
        return 1
    raise AsmError(f"unknown destination register '{token}'")


# ---------------------------------------------------------------------------
# Line parsing
# ---------------------------------------------------------------------------

class Line:
    __slots__ = ('label', 'mnemonic', 'op1', 'op2', 'comment', 'raw', 'lineno', 'file')

    def __init__(self, label, mnemonic, op1, op2, comment, raw, lineno, file):
        self.label = label
        self.mnemonic = mnemonic
        self.op1 = op1
        self.op2 = op2
        self.comment = comment
        self.raw = raw
        self.lineno = lineno
        self.file = file


_TWO_OPERAND_MNEMONICS = set(FD_TABLE) | set(FB_TABLE) | {'MOV'} | set(AB_TABLE) | set(CMPZ_TABLE)


def parse_line(raw_line, lineno, filename):
    raw = raw_line.rstrip('\n').rstrip('\r')
    comment = None
    semi = raw.find(';')
    if semi >= 0:
        comment = raw[semi + 1:]
        code = raw[:semi]
    else:
        code = raw

    if code.strip() == '':
        return Line(None, None, None, None, comment, raw, lineno, filename)

    leading_blank = code[0] in ' \t'
    code2 = code.replace(':', ' ')
    parts = code2.split(None, 1)
    first_word = parts[0] if parts else ''
    remainder = parts[1] if len(parts) > 1 else ''

    if (not leading_blank) and first_word.upper() not in RESERVED_DIRECTIVES:
        label = first_word
        parts2 = remainder.split(None, 1)
        mnemonic = parts2[0] if parts2 else ''
        operand_str = parts2[1] if len(parts2) > 1 else ''
    else:
        label = None
        mnemonic = first_word
        operand_str = remainder

    mnemonic_u = mnemonic.upper() if mnemonic else ''
    operand_str = operand_str.strip()

    op1 = op2 = None
    if operand_str:
        if ',' in operand_str:
            op1, op2 = (p.strip() for p in operand_str.split(',', 1))
        elif mnemonic_u in _TWO_OPERAND_MNEMONICS:
            sp = operand_str.split(None, 1)
            op1 = sp[0]
            op2 = sp[1].strip() if len(sp) > 1 else None
        else:
            op1 = operand_str

    return Line(label, mnemonic_u if mnemonic else None, op1, op2, comment, raw, lineno, filename)


# ---------------------------------------------------------------------------
# Assembler
# ---------------------------------------------------------------------------

class Assembler:
    MAX_WORDS = 4096  # RISC8B program space: 4096 x 16-bit instructions

    def __init__(self, top_file):
        self.top_file = os.path.abspath(top_file)
        self.top_dir = os.path.dirname(self.top_file)
        self.labels = {}          # NAME -> value
        self.code = {}            # pc -> 16-bit word
        self.max_pc = -1
        self.errors = []
        self.warnings = []
        self.listing = []         # list of (text) lines for the .LST file
        self.include_depth = 0

    # -- file iteration helpers -------------------------------------------------
    def _resolve_include(self, name, from_dir):
        candidates = [
            name,
            os.path.join(from_dir, name),
            os.path.join(self.top_dir, os.path.basename(name)),
            os.path.join(from_dir, os.path.basename(name)),
        ]
        for c in candidates:
            if os.path.isfile(c):
                return c
        raise AsmError(f"error opening include file '{name}'")

    def _read_lines(self, path):
        with open(path, 'r', encoding='utf-8', errors='replace') as f:
            return f.readlines()

    # -- pass 1: collect labels/constants, compute PCs ---------------------------
    def _pass1_file(self, path, pc):
        lines = self._read_lines(path)
        directory = os.path.dirname(path)
        for i, raw in enumerate(lines, start=1):
            ln = parse_line(raw, i, path)
            if ln.mnemonic is None:
                continue
            m = ln.mnemonic
            if m == 'EQU':
                if not ln.label:
                    raise AsmError(f"{path}:{i}: EQU without label")
                try:
                    val = eval_expr(ln.op1, self.labels)
                except AsmError:
                    val = 0
                self.labels[ln.label.upper()] = val & 0xFFFF
            elif m == 'ORG':
                try:
                    pc = eval_expr(ln.op1, self.labels) & 0xFFFF
                except AsmError:
                    pass
            elif m == 'INCLUDE':
                self.include_depth += 1
                if self.include_depth > 8:
                    raise AsmError("too many nesting layer")
                inc_path = self._resolve_include(ln.op1.strip(), directory)
                pc = self._pass1_file(inc_path, pc)
                self.include_depth -= 1
            elif m == 'END':
                return pc
            else:
                if ln.label:
                    self.labels[ln.label.upper()] = pc & 0xFFFF
                pc += 1
        return pc

    # -- pass 2: encode instructions, build listing/binary -----------------------
    def _emit(self, pc, word, lineno, path, text):
        word &= 0xFFFF
        if pc in self.code and self.code[pc] != 0:
            self.warnings.append(f"{path}:{lineno}: overwriting code at PC={pc:04X}H")
        self.code[pc] = word
        if pc > self.max_pc:
            self.max_pc = pc
        self.listing.append(f"L={lineno:04d}, P={pc:04X}, C={word:04X} : {text}")

    def _encode(self, ln):
        """Return 16-bit opcode for an already-classified instruction line."""
        m = ln.mnemonic

        if m in FIXED:
            return FIXED[m]

        if m in K2_TABLE:
            k2 = eval_expr(ln.op1, self.labels) if ln.op1 else 0
            if not (0 <= k2 <= 3):
                raise AsmError("invalid literal (k2 must be 0-3)")
            return K2_TABLE[m] | (k2 & 0x3)

        if m in B3_TABLE:
            b = eval_expr(ln.op1, self.labels)
            if not (0 <= b <= 7):
                raise AsmError("invalid bit selection address")
            return B3_TABLE[m] | (b & 0x7)

        if m in A2_TABLE:
            a = eval_expr(ln.op1, self.labels)
            if not (0 <= a <= 3):
                raise AsmError("invalid alone bit")
            return A2_TABLE[m] | (a & 0x3)

        if m in AB_TABLE:
            a = eval_expr(ln.op1, self.labels)
            b = eval_expr(ln.op2, self.labels) if ln.op2 else 0
            if not (0 <= a <= 3):
                raise AsmError("invalid alone bit")
            if not (0 <= b <= 7):
                raise AsmError("invalid bit selection address")
            return AB_TABLE[m] | ((a & 0x3) << 3) | (b & 0x7)

        if m in CLR_F:
            f = eval_expr(ln.op1, self.labels)
            if not (0 <= f <= 0xFF):
                raise AsmError("invalid address of F register")
            return CLR_F[m] | (f & 0xFF)

        if m in MOVA_F9:
            f = eval_expr(ln.op1, self.labels)
            if not (0 <= f <= 0x1FF):
                raise AsmError("invalid address of F register")
            return MOVA_F9[m] | (f & 0x1FF)

        if m in MOV_F9_D:
            f = eval_expr(ln.op1, self.labels)
            if not (0 <= f <= 0x1FF):
                raise AsmError("invalid address of F register")
            d = _d_bit(ln.op2)
            return MOV_F9_D[m] | (d << 12) | (f & 0x1FF)

        if m in FD_TABLE:
            f = eval_expr(ln.op1, self.labels)
            if not (0 <= f <= 0xFF):
                raise AsmError("invalid address of transfer")
            d = _d_bit(ln.op2)
            return FD_TABLE[m] | (d << 12) | (f & 0xFF)

        if m in FB_TABLE:
            f = eval_expr(ln.op1, self.labels)
            b = eval_expr(ln.op2, self.labels) if ln.op2 else 0
            if not (0 <= f <= 0xFF):
                raise AsmError("invalid address of transfer")
            if not (0 <= b <= 7):
                raise AsmError("invalid bit selection address")
            return FB_TABLE[m] | ((b & 0x7) << 8) | (f & 0xFF)

        if m in K8_TABLE:
            k = eval_expr(ln.op1, self.labels) if ln.op1 else 0
            if not (-256 <= k <= 0xFF):
                raise AsmError("invalid literal")
            return K8_TABLE[m] | (k & 0xFF)

        if m in K9_TABLE:
            k = eval_expr(ln.op1, self.labels)
            if not (0 <= k <= 0x1FF):
                raise AsmError("invalid 9-bit literal")
            return K9_TABLE[m] | (k & 0x1FF)

        if m in K10_TABLE:
            k = eval_expr(ln.op1, self.labels)
            if not (0 <= k <= 0x3FF):
                raise AsmError("invalid 10-bit literal")
            return K10_TABLE[m] | (k & 0x3FF)

        if m in ADDR12_TABLE:
            addr = eval_expr(ln.op1, self.labels)
            if not (0 <= addr <= 0xFFF):
                raise AsmError("invalid literal (12-bit address out of range)")
            return ADDR12_TABLE[m] | (addr & 0xFFF)

        if m in ADDR10_TABLE:
            addr = eval_expr(ln.op1, self.labels)
            if not (0 <= addr <= 0x3FF):
                raise AsmError(" 10-bit branch jump out of range")
            return ADDR10_TABLE[m] | (addr & 0x3FF)

        if m in CMPZ_TABLE:
            k7 = eval_expr(ln.op1, self.labels)
            addr = eval_expr(ln.op2, self.labels) if ln.op2 else 0
            if not (0 <= k7 <= 0x7F):
                raise AsmError("invalid 7-bit literal")
            return CMPZ_TABLE[m] | ((k7 & 0x7F) << 8) | (addr & 0xFF)

        if m == 'DW':
            val = eval_expr(ln.op1, self.labels) if ln.op1 else 0
            return val & 0xFFFF

        raise AsmError(f"unknown instruction '{m}'")

    def _pass2_file(self, path, pc, nest_level=0):
        lines = self._read_lines(path)
        directory = os.path.dirname(path)
        for i, raw in enumerate(lines, start=1):
            ln = parse_line(raw, i, path)
            text = ln.raw
            if ln.mnemonic is None:
                self.listing.append(f"L={i:04d}, ......, D=0000 : {text}")
                continue
            m = ln.mnemonic
            if m == 'EQU':
                try:
                    val = eval_expr(ln.op1, self.labels) & 0xFFFF
                except AsmError as e:
                    val = 0
                    self.errors.append(f"{path}:{i}: {e}")
                self.labels[ln.label.upper()] = val
                self.listing.append(f"L={i:04d}, ......, D={val:04X} : {text}")
            elif m == 'ORG':
                try:
                    pc = eval_expr(ln.op1, self.labels) & 0xFFFF
                except AsmError as e:
                    self.errors.append(f"{path}:{i}: {e}")
                self.listing.append(f"L={i:04d}, P={pc:04X}, ...... : {text}")
            elif m == 'INCLUDE':
                inc_path = self._resolve_include(ln.op1.strip(), directory)
                self.listing.append(f"L={i:04d}, NEST_INCLUDE={nest_level + 1} : {text}")
                pc = self._pass2_file(inc_path, pc, nest_level + 1)
                self.listing.append("## return from nesting file")
            elif m == 'END':
                self.listing.append(f"L={i:04d}, P={pc:04X}, .END.. : {text}")
                return pc
            else:
                try:
                    word = self._encode(ln)
                except AsmError as e:
                    self.errors.append(f"{path}:{i}: {e}")
                    word = 0
                if pc > self.MAX_WORDS - 1:
                    self.errors.append(f"{path}:{i}: too many code")
                self._emit(pc, word, i, path, text)
                pc += 1
        return pc

    def assemble(self):
        self.listing.append("Pass1 -------------------------------------------------------------------------")
        self.listing.append("LINE ,  PC ,  CODE/DATA: SOURCE")
        try:
            self._pass1_file(self.top_file, 0)
        except AsmError as e:
            self.errors.append(str(e))
        # reset state that pass 2 recomputes
        self.listing.append("")
        self.listing.append("Pass2 -------------------------------------------------------------------------")
        self.listing.append("LINE ,  PC ,  CODE/DATA: SOURCE")
        try:
            self._pass2_file(self.top_file, 0)
        except AsmError as e:
            self.errors.append(str(e))

    def to_binary(self, full_size=False):
        length = self.MAX_WORDS if full_size else (self.max_pc + 1 if self.max_pc >= 0 else 0)
        out = bytearray(length * 2)
        for pc, word in self.code.items():
            if pc < length:
                out[2 * pc] = word & 0xFF
                out[2 * pc + 1] = (word >> 8) & 0xFF
        return bytes(out)


def main(argv):
    if len(argv) < 2:
        print("  WASM53B  source_file_name  [/F] ")
        print("Enable full size BIN by parameter /F")
        return 1

    src = argv[1]
    full_size = any(a.upper() in ('/F', '--FULL') for a in argv[2:])

    if not os.path.splitext(src)[1]:
        src = src + '.ASM'
    if not os.path.isfile(src):
        # try uppercase/lowercase extension variants
        alt = src[:-4] + '.asm' if src.upper().endswith('.ASM') else None
        if alt and os.path.isfile(alt):
            src = alt
        else:
            print(f"error opening source file '{src}'")
            return 1

    asm = Assembler(src)
    asm.assemble()

    base = os.path.splitext(src)[0]
    lst_path = base + '.LST'
    bin_path = base + '.BIN'

    header = [
        "MCU CH53X ASSEMBLER:  WASM53B Ver 3.1 (Python re-implementation)",
        "Copyright (C) wch.cn 1998-2021, reimplemented for research/portability",
        "Website:   http://wch.cn",
        "",
        f"List file: {os.path.basename(lst_path)}",
        "",
    ]

    total_errors = len(asm.errors)
    total_warnings = len(asm.warnings)

    with open(lst_path, 'w', encoding='utf-8') as f:
        f.write("\n".join(header) + "\n")
        f.write("\n".join(asm.listing) + "\n")
        f.write("\n")
        for w in asm.warnings:
            f.write(f"## WARNING: {w}\n")
        for e in asm.errors:
            f.write(f"## ERROR: {e}\n")
        f.write(f"Total_Info: 00, Total_Warning: {total_warnings:02d}, Total_Error: {total_errors:02d}\n")
        if total_errors == 0:
            f.write(f"Success,  END={asm.max_pc + 1:04X}H \n")

    if total_errors == 0:
        data = asm.to_binary(full_size=full_size)
        with open(bin_path, 'wb') as f:
            f.write(data)
        print(f"Create data file {bin_path}")
        print(f"Success,  END={asm.max_pc + 1:04X}H ")
    else:
        print(f"Total_Info: 00, Total_Warning: {total_warnings:02d}, Total_Error: {total_errors:02d}")
        for e in asm.errors:
            print("ERROR:", e)

    for w in asm.warnings:
        print("WARNING:", w)

    return 0 if total_errors == 0 else 1


if __name__ == '__main__':
    sys.exit(main(sys.argv))
