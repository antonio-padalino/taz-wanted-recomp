"""Differential test of the lifter: real x86 CPU vs lifted C, instruction by instruction.

For every instruction form the game uses, random test cases (operands, registers, flags,
memory, x87 stack) are generated. Each case runs
  - natively, in a 32-bit process (tests/harness/native_runner.c), and
  - through lift.py's translation compiled against runtime/recomp.h (tests/harness/lifted_runner.c),
and the resulting registers, flags, memory and x87 state are compared. Flags the Intel manual
leaves undefined for an instruction are ignored.

Usage: python tools/test_lifter.py game/disc_files/TAZ.EXE [--cases 64] [--seed 1] [--only ADD,SHL]
"""

import argparse
import json
import math
import os
import random
import struct
import subprocess
import sys
from collections import Counter, defaultdict

sys.path.insert(0, os.path.dirname(__file__))

from iced_x86 import (Code, Decoder, Encoder, FlowControl, Formatter, FormatterSyntax, Instruction,  # noqa: E402
                      MemoryOperand, MemorySize, Mnemonic, OpCodeInfo, OpCodeOperandKind, OpKind, Register,
                      RflagsBits)

from recomp.cfg import Program  # noqa: E402
from recomp.lift import FunctionLifter, MN  # noqa: E402
from recomp.pe import PEImage  # noqa: E402

DATA, MEMSZ = 0x20000000, 0x200
IN, OUT, HOST_ESP = 0x20001000, 0x20001400, 0x20001080
CODE = 0x30000000
STACK = DATA + 0x1C0

CN = {getattr(Code, n): n for n in dir(Code) if n.isupper()}
KN = {getattr(OpCodeOperandKind, n): n for n in dir(OpCodeOperandKind) if n.isupper()}
MS = {getattr(MemorySize, n): n for n in dir(MemorySize) if n.isupper()}

R32 = [Register.EAX, Register.ECX, Register.EDX, Register.EBX, Register.EBP, Register.ESI, Register.EDI]
R16 = [Register.AX, Register.CX, Register.DX, Register.BX, Register.BP, Register.SI, Register.DI]
R8 = [Register.AL, Register.CL, Register.DL, Register.BL, Register.AH, Register.CH, Register.DH, Register.BH]
REG_ORDER = ["eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi"]
REG_NAME = {Register.EAX: "eax", Register.ECX: "ecx", Register.EDX: "edx", Register.EBX: "ebx",
            Register.EBP: "ebp", Register.ESI: "esi", Register.EDI: "edi"}
FIXED = {"AL": Register.AL, "AX": Register.AX, "EAX": Register.EAX, "CL": Register.CL, "DX": Register.DX,
         "ST0": Register.ST0}
IMM = {"IMM8": OpKind.IMMEDIATE8, "IMM16": OpKind.IMMEDIATE16, "IMM32": OpKind.IMMEDIATE32,
       "IMM8SEX32": OpKind.IMMEDIATE8TO32, "IMM8SEX16": OpKind.IMMEDIATE8TO16, "IMM8_CONST_1": OpKind.IMMEDIATE8}
INTERESTING = [0, 1, 2, 3, 0x1F, 0x20, 0x7F, 0x80, 0xFF, 0x100, 0x7FFF, 0x8000, 0xFFFF, 0x10000,
               0x7FFFFFFF, 0x80000000, 0x80000001, 0xFFFFFFFE, 0xFFFFFFFF]

# raw encodings for implicit-operand string forms; prefixes are varied per case
STRING_FORMS = {
    "MOVSB_M8_M8": b"\xA4", "MOVSW_M16_M16": b"\x66\xA5", "MOVSD_M32_M32": b"\xA5",
    "STOSB_M8_AL": b"\xAA", "STOSW_M16_AX": b"\x66\xAB", "STOSD_M32_EAX": b"\xAB",
    "LODSB_AL_M8": b"\xAC", "LODSW_AX_M16": b"\x66\xAD", "LODSD_EAX_M32": b"\xAD",
    "SCASB_AL_M8": b"\xAE", "SCASW_AX_M16": b"\x66\xAF", "SCASD_EAX_M32": b"\xAF",
    "CMPSB_M8_M8": b"\xA6", "CMPSW_M16_M16": b"\x66\xA7", "CMPSD_M32_M32": b"\xA7",
    "XLAT_M8": b"\xD7",
}

FLAG_BITS = {RflagsBits.OF: 0x800, RflagsBits.SF: 0x80, RflagsBits.ZF: 0x40, RflagsBits.AF: 0x10,
             RflagsBits.CF: 0x1, RflagsBits.PF: 0x4, RflagsBits.DF: 0x400}
COMPARED_FLAGS = 0xCD5      # OF DF SF ZF AF PF CF


class Skip(Exception):
    pass


def to_eflags(rf):
    return sum(v for k, v in FLAG_BITS.items() if rf & k)


# ----------------------------------------------------------------- assembler

def asm(instrs, ip):
    enc = Encoder(32)
    out = bytearray()
    for ins in instrs:
        enc.encode(ins, ip + len(out))
        out += enc.take_buffer()
    return bytes(out)


def mabs(addr):
    return MemoryOperand(Register.NONE, Register.NONE, 1, addr, 4)


def prologue(fpu_count):
    seq = [Instruction.create(Code.PUSHAD), Instruction.create(Code.PUSHFD),
           Instruction.create_mem_reg(Code.MOV_RM32_R32, mabs(HOST_ESP), Register.ESP),
           Instruction.create(Code.FNINIT),
           Instruction.create_mem(Code.FLDCW_M2BYTE, mabs(IN + 0x70))]
    for j in reversed(range(fpu_count)):
        seq.append(Instruction.create_mem(Code.FLD_M64FP, mabs(IN + 0x28 + 8 * j)))
    seq += [Instruction.create_mem(Code.PUSH_RM32, mabs(IN + 0x20)), Instruction.create(Code.POPFD)]
    for n, r in enumerate([Register.EAX, Register.ECX, Register.EDX, Register.EBX, None,
                           Register.EBP, Register.ESI, Register.EDI]):
        if r is not None:
            seq.append(Instruction.create_reg_mem(Code.MOV_R32_RM32, r, mabs(IN + 4 * n)))
    seq.append(Instruction.create_reg_mem(Code.MOV_R32_RM32, Register.ESP, mabs(IN + 0x10)))
    return seq


def epilogue_parts():
    save = [Instruction.create_mem_reg(Code.MOV_RM32_R32, mabs(OUT + 4 * n), r)
            for n, r in enumerate([Register.EAX, Register.ECX, Register.EDX, Register.EBX, Register.ESP,
                                   Register.EBP, Register.ESI, Register.EDI])]
    save += [Instruction.create_reg_mem(Code.MOV_R32_RM32, Register.ESP, mabs(HOST_ESP)),
             Instruction.create(Code.PUSHFD), Instruction.create_mem(Code.POP_RM32, mabs(OUT + 0x20))]
    recover = [Instruction.create_mem(Code.FNSAVE_M108BYTE, mabs(OUT + 0x40)),
               Instruction.create(Code.POPFD), Instruction.create(Code.POPAD), Instruction.create(Code.RETND)]
    return save, recover


# ------------------------------------------------------------- case generation

def rval(rng):
    r = rng.random()
    if r < 0.35:
        return rng.choice(INTERESTING)
    if r < 0.8:
        return rng.getrandbits(32)
    return rng.randrange(64)


def nice_double(rng):
    r = rng.random()
    if r < 0.25:
        return float(rng.randint(-1000, 1000))
    if r < 0.35:
        return rng.choice([0.0, -0.0, 1.0, -1.0, 0.5, -0.5, 2.0, 1e-3, 1e6, 3.0])
    return rng.uniform(-1e4, 1e4) * (10 ** rng.randint(-6, 6))


def set_reg_value(state, reg, value):
    """Write `value` into the (sub)register `reg` of a register-state dict."""
    for regs, mask, shift in ((R32, 0xFFFFFFFF, 0), (R16, 0xFFFF, 0)):
        if reg in regs:
            name = REG_NAME[R32[regs.index(reg)]]
            state[name] = (state[name] & ~mask) | (value & mask)
            return
    i = R8.index(reg)
    name = REG_NAME[R32[i % 4]]
    shift = 8 if i >= 4 else 0
    state[name] = (state[name] & ~(0xFF << shift)) | ((value & 0xFF) << shift)


def reg_value(state, reg):
    if reg in R32:
        return state[REG_NAME[reg]]
    if reg in R16:
        return state[REG_NAME[R32[R16.index(reg)]]] & 0xFFFF
    i = R8.index(reg)
    return (state[REG_NAME[R32[i % 4]]] >> (8 if i >= 4 else 0)) & 0xFF


class CaseGen:
    def __init__(self, rng):
        self.rng = rng

    def new_state(self, fpu):
        rng = self.rng
        st = {r: rval(rng) for r in REG_ORDER}
        st["esp"] = STACK
        st["eflags"] = 0x202 | (rng.getrandbits(12) & 0x8D5)
        st["fpu"] = [nice_double(rng) for _ in range(rng.randint(2, 6))] if fpu else []
        st["cw"] = 0x027F
        st["mem"] = bytearray(rng.getrandbits(8) for _ in range(MEMSZ))
        return st

    def set_memory_operand(self, ins, i, st):
        """[base + esi*scale + disp8] with base pointing into the data buffer."""
        rng = self.rng
        base = rng.choice([Register.EBX, Register.EBP, Register.EDI, Register.ECX])
        st[REG_NAME[base]] = DATA + 0x80
        ins.set_op_kind(i, OpKind.MEMORY)
        ins.memory_base = base
        ins.memory_index, ins.memory_index_scale = Register.NONE, 1
        if rng.random() < 0.3:
            ins.memory_index, ins.memory_index_scale = Register.ESI, rng.choice([1, 2, 4, 8])
            st["esi"] = rng.randrange(16)
        ins.memory_displacement = rng.randrange(-0x60, 0x60) & 0xFFFFFFFF
        ins.memory_displ_size = 1

    def build(self, code, st, reg_only=False):
        """Instruction for `code` with random operands; adjusts `st` so memory operands are valid."""
        rng = self.rng
        oc = OpCodeInfo(code)
        ins = Instruction.create(code)
        for i in range(oc.op_count):
            k = KN[oc.op_kind(i)]
            if k in ("R32_OR_MEM", "R16_OR_MEM", "R8_OR_MEM"):
                if reg_only or rng.random() < 0.5:
                    regs = {"R32_OR_MEM": R32, "R16_OR_MEM": R16, "R8_OR_MEM": R8}[k]
                    ins.set_op_kind(i, OpKind.REGISTER)
                    ins.set_op_register(i, rng.choice(regs))
                    continue
                k = "MEM"
            if k in ("MEM", "MEM_OFFS") and reg_only:
                raise Skip("needs memory")
            if k == "MEM":
                self.set_memory_operand(ins, i, st)
            elif k == "MEM_OFFS":
                ins.set_op_kind(i, OpKind.MEMORY)
                ins.memory_base = Register.NONE
                ins.memory_index = Register.NONE
                ins.memory_displacement = DATA + rng.randrange(0x20, 0x180)
                ins.memory_displ_size = 4
            elif k in ("R32_REG", "R32_OPCODE", "R32_RM"):
                ins.set_op_kind(i, OpKind.REGISTER)
                ins.set_op_register(i, rng.choice(R32))
            elif k in ("R16_REG", "R16_OPCODE", "R16_RM"):
                ins.set_op_kind(i, OpKind.REGISTER)
                ins.set_op_register(i, rng.choice(R16))
            elif k in ("R8_REG", "R8_OPCODE", "R8_RM"):
                ins.set_op_kind(i, OpKind.REGISTER)
                ins.set_op_register(i, rng.choice(R8))
            elif k in FIXED:
                ins.set_op_kind(i, OpKind.REGISTER)
                ins.set_op_register(i, FIXED[k])
            elif k == "STI_OPCODE":
                ins.set_op_kind(i, OpKind.REGISTER)
                ins.set_op_register(i, Register.ST0 + rng.randrange(len(st["fpu"]) or 1))
            elif k in IMM:
                ins.set_op_kind(i, IMM[k])
                if k == "IMM8_CONST_1":
                    ins.set_immediate_u32(i, 1)
                elif k in ("IMM8SEX32", "IMM8SEX16"):
                    ins.set_immediate_i32(i, rng.choice([0, 1, -1, 127, -128]) if rng.random() < 0.3
                                          else rng.randrange(-128, 128))
                else:
                    bits = {"IMM8": 8, "IMM16": 16, "IMM32": 32}[k]
                    v = rval(rng) if rng.random() < 0.7 else rng.randrange(40)
                    ins.set_immediate_u32(i, v & ((1 << bits) - 1))
            else:
                raise Skip(f"operand kind {k}")
        return asm([ins], CODE)

    def gen(self, code):
        """Return (instruction bytes, state) for one test case of `code`."""
        rng = self.rng
        name = CN[code]
        fpu = name.startswith("F")
        st = self.new_state(fpu)
        if name in STRING_FORMS:
            raw = STRING_FORMS[name]
            kind = name[:4]
            prefixes = {"MOVS": [b"", b"\xF3"], "STOS": [b"", b"\xF3"], "LODS": [b""],
                        "SCAS": [b"", b"\xF3", b"\xF2"], "CMPS": [b"", b"\xF3", b"\xF2"], "XLAT": [b""]}[kind]
            raw = rng.choice(prefixes) + raw
            st["esi"] = DATA + 0x40 + rng.randrange(0x40)
            st["edi"] = DATA + 0x100 + rng.randrange(0x40)
            st["ecx"] = rng.randrange(9)
            st["ebx"] = DATA + 0x80
            st["eflags"] |= 0x400 if rng.random() < 0.3 else 0
            if kind in ("SCAS", "CMPS") and rng.random() < 0.5:   # make repeated compares run longer
                st["mem"][st["edi"] - DATA:st["edi"] - DATA + 8] = bytes(8)
                st["mem"][st["esi"] - DATA:st["esi"] - DATA + 8] = bytes(8)
                st["eax"] &= 0xFFFF0000
            return raw, st
        raw = self.build(code, st)
        return raw, st


def fixup_state(ins, st, rng):
    """Make the case safe and meaningful to execute natively. Raises Skip to retry."""
    m = MN[ins.mnemonic]
    mem_addr = None
    if any(ins.op_kind(i) == OpKind.MEMORY for i in range(ins.op_count)):
        base = reg_value(st, ins.memory_base) if ins.memory_base != Register.NONE else 0
        idx = reg_value(st, ins.memory_index) * ins.memory_index_scale if ins.memory_index != Register.NONE else 0
        mem_addr = (base + idx + ins.memory_displacement) & 0xFFFFFFFF
        if not (DATA <= mem_addr and mem_addr + 16 <= DATA + MEMSZ):
            raise Skip("memory out of buffer")

    def operand_value(i, bits):
        if ins.op_kind(i) == OpKind.REGISTER:
            return reg_value(st, ins.op_register(i))
        off = mem_addr - DATA
        return int.from_bytes(st["mem"][off:off + bits // 8], "little")

    if m in ("DIV", "IDIV"):
        bits = 32 if ins.op_kind(0) == OpKind.REGISTER and ins.op_register(0) in R32 else \
            16 if ins.op_kind(0) == OpKind.REGISTER and ins.op_register(0) in R16 else \
            8 if ins.op_kind(0) == OpKind.REGISTER else MS_BITS(ins)
        d = operand_value(0, bits)
        if bits == 32:
            n = (st["edx"] << 32) | st["eax"]
        elif bits == 16:
            n = ((st["edx"] & 0xFFFF) << 16) | (st["eax"] & 0xFFFF)
        else:
            n = st["eax"] & 0xFFFF
        if d == 0:
            raise Skip("div by zero")
        if m == "DIV":
            if n // d >= 1 << bits:
                raise Skip("div overflow")
        else:
            sn = n - (1 << (2 * bits)) if n >> (2 * bits - 1) else n
            sd = d - (1 << bits) if d >> (bits - 1) else d
            q = abs(sn) // abs(sd) * (1 if (sn < 0) == (sd < 0) else -1)
            if not -(1 << (bits - 1)) <= q < (1 << (bits - 1)):
                raise Skip("idiv overflow")
    if m in ("BT", "BTS", "BTR", "BTC") and mem_addr is not None and ins.op1_kind == OpKind.REGISTER:
        # register bit offsets address a bit string relative to the operand: keep it in the buffer
        set_reg_value(st, ins.op1_register, rng.randrange(-0x40, 0x80))
        if ins.op1_register in (ins.memory_base, ins.memory_index):
            raise Skip("bit offset register is also the address register")
    if m == "POPFD":
        off = STACK - DATA
        v = int.from_bytes(st["mem"][off:off + 4], "little")
        st["mem"][off:off + 4] = ((v & 0xCD5) | 0x202).to_bytes(4, "little")
    if m == "LEAVE":
        st["ebp"] = STACK + 4 * rng.randrange(4)
    fpu = st["fpu"]
    if m == "F2XM1":
        fpu[0] = rng.uniform(-1.0, 1.0)                 # defined only on [-1, 1]
    elif m in ("FSIN", "FCOS", "FSINCOS", "FPTAN"):
        fpu[0] = rng.uniform(-1000.0, 1000.0)           # x87 argument reduction drifts for huge inputs
    elif m == "FYL2X":
        fpu[0] = abs(fpu[0]) or 1.0
    elif m == "FSCALE" and len(fpu) > 1:
        fpu[1] = float(rng.randint(-30, 30))
    if mem_addr is not None and m.startswith("F"):
        kind = MS[ins.memory_size]
        off = mem_addr - DATA
        v = nice_double(rng)
        if kind == "FLOAT32":
            st["mem"][off:off + 4] = struct.pack("<f", v)
        elif kind == "FLOAT64":
            st["mem"][off:off + 8] = struct.pack("<d", v)
        elif kind in ("INT16", "INT32", "INT64"):
            n = {"INT16": 2, "INT32": 4, "INT64": 8}[kind]
            iv = max(min(int(v), (1 << (8 * n - 1)) - 1), -(1 << (8 * n - 1)))
            st["mem"][off:off + n] = iv.to_bytes(n, "little", signed=True)
        elif kind == "FLOAT80":
            st["mem"][off:off + 10] = f80_pack(v)
        elif m == "FLDCW":
            st["mem"][off:off + 2] = (0x027F | (rng.randrange(4) << 10)).to_bytes(2, "little")


def MS_BITS(ins):
    return {"UINT8": 8, "INT8": 8, "UINT16": 16, "INT16": 16, "UINT32": 32, "INT32": 32}[MS[ins.memory_size]]


def f80_pack(v):
    if v == 0:
        return bytes(8) + (0x8000 if math.copysign(1, v) < 0 else 0).to_bytes(2, "little")
    m, e = math.frexp(abs(v))
    mant = int(m * (1 << 64)) & 0xFFFFFFFFFFFFFFFF
    se = (e - 1 + 16383) | (0x8000 if v < 0 else 0)
    return mant.to_bytes(8, "little") + se.to_bytes(2, "little")


def f80_unpack(b):
    mant = int.from_bytes(b[:8], "little")
    se = int.from_bytes(b[8:10], "little")
    sign, exp = se >> 15, se & 0x7FFF
    if exp == 0x7FFF:
        v = math.inf if (mant << 1) & 0xFFFFFFFFFFFFFFFF == 0 else math.nan
    elif exp == 0 and mant == 0:
        v = 0.0
    else:
        try:
            v = math.ldexp(mant, exp - 16383 - 63)
        except OverflowError:
            v = math.inf      # beyond double range (x87 extended exponent)
    return -v if sign else v


# ---------------------------------------------------------------- pair tests
# Flags normally arrive lazily from a previous instruction; single-instruction cases always start
# from explicit flags. Pairs test that a consumer sees (or preserves) what a producer left behind.

PRODUCERS = {"ADD", "SUB", "ADC", "SBB", "AND", "OR", "XOR", "CMP", "TEST", "INC", "DEC", "NEG",
             "SHL", "SAL", "SHR", "SAR", "ROL", "ROR", "RCL", "RCR", "IMUL", "MUL", "BT", "BTS", "BTR",
             "BTC", "BSF", "BSR", "SHLD", "SHRD", "SAHF", "CMPXCHG", "XADD"}
CONSUMERS = {"ADC", "SBB", "INC", "DEC", "RCL", "RCR", "ROL", "ROR", "SHL", "SHR", "SAR", "LAHF",
             "PUSHFD", "CMC", "BT", "NOT", "MOV", "LEA", "XCHG", "MOVZX", "MOVSX"}


def lift_one(ins):
    fl = FunctionLifter(None, {"blocks": [], "tail_calls": {}, "jump_tables": []}, 0, {}, set())
    fl.lift_insn(ins)
    body = "\n".join(fl.out)
    return None if "unimplemented(" in body else body


def make_pairs(forms, gen, rng, per_form, only, fmt):
    by_mn = defaultdict(list)
    for code in forms:
        oc = OpCodeInfo(code)
        by_mn[MN[oc.mnemonic]].append(code)
    producers = [c for m in PRODUCERS for c in by_mn.get(m, [])]
    consumers = [c for m, cs in by_mn.items() for c in cs
                 if m in CONSUMERS or m.startswith("SET") or m.startswith("CMOV")]
    out = []
    for cc in sorted(consumers, key=lambda c: CN[c]):
        made = attempts = 0
        while made < per_form and attempts < per_form * 30:
            attempts += 1
            try:
                pc = rng.choice(producers)
                raw_a, st = gen.gen(pc)
                ia = next(iter(Decoder(32, raw_a, ip=CODE)))
                if ia.code != pc or ia.len != len(raw_a):
                    continue
                fixup_state(ia, st, rng)
                raw_b = gen.build(cc, st, reg_only=True)
            except (Skip, ValueError, TypeError):
                continue
            ib = next(iter(Decoder(32, raw_b, ip=CODE + len(raw_a))))
            if ib.code != cc or ib.len != len(raw_b):
                continue
            if only and MN[ib.mnemonic] not in only:
                break
            a_undef = to_eflags(ia.rflags_undefined)
            if a_undef & to_eflags(ib.rflags_read):
                continue        # consumer would read a flag the producer left undefined
            ba, bb = lift_one(ia), lift_one(ib)
            if ba is None or bb is None:
                continue
            undef = (a_undef & ~to_eflags(ib.rflags_modified)) | to_eflags(ib.rflags_undefined)
            if ib.op_count > 1 and ib.op1_kind == OpKind.REGISTER and ib.op1_register == Register.CL:
                undef |= a_undef    # a by-CL shift/rotate with count 0 leaves all flags untouched
            made += 1
            out.append({"code": f"pair -> {CN[cc]}", "raw": raw_a + raw_b, "st": st, "body": ba + "\n" + bb,
                        "text": f"{fmt.format(ia)} ; {fmt.format(ib)}", "undef": undef, "fpu": False,
                        "mn": MN[ib.mnemonic]})
    return out


# ------------------------------------------------------------------- driver

def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if r.returncode != 0:
        sys.exit(f"command failed: {' '.join(cmd)}\n{r.stdout}\n{r.stderr}")
    return r


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("exe")
    ap.add_argument("--cfg", default="analysis/cfg.json")
    ap.add_argument("--cases", type=int, default=64)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--only", help="comma-separated mnemonics to test")
    ap.add_argument("--out", default="build/harness")
    ap.add_argument("--show", type=int, default=3, help="mismatching cases to print per form")
    ap.add_argument("--pairs", type=int, default=24, help="producer->consumer flag pairs per consumer form")
    ap.add_argument("--runtime-include", help="directory holding recomp.h (default: runtime/)")
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)

    # instruction forms used by the game
    pe = PEImage(args.exe)
    prog = Program(pe)
    with open(args.cfg) as f:
        cfg = json.load(f)
    forms = Counter()
    for fn in cfg["functions"].values():
        for b in fn["blocks"]:
            a = b["start"]
            while a < b["end"]:
                ins = prog.insn(a)
                forms[ins.code] += 1
                a = ins.next_ip
    for cond in ("O", "NO", "B", "AE", "E", "NE", "BE", "A", "S", "NS", "P", "NP", "L", "GE", "LE", "G"):
        forms[getattr(Code, f"SET{cond}_RM8")] += 0   # Jcc shares these CC_* macros
    only = set(args.only.upper().split(",")) if args.only else None

    rng = random.Random(args.seed)
    gen = CaseGen(rng)
    fmt = Formatter(FormatterSyntax.MASM)
    save, recover = epilogue_parts()
    cases, skipped = [], Counter()
    for code in sorted(forms, key=lambda c: CN[c]):
        name = CN[code]
        made = attempts = 0
        while made < args.cases and attempts < args.cases * 20:
            attempts += 1
            try:
                raw, st = gen.gen(code)
            except Skip as e:
                skipped[f"{name}: {e}"] += 1
                break
            except (ValueError, TypeError) as e:
                skipped[f"{name}: cannot encode ({e})"] += 1
                break
            ins = next(iter(Decoder(32, raw, ip=CODE)))
            if ins.code != code or ins.len != len(raw):
                continue        # e.g. xchg eax,eax re-decodes as nop: retry with other operands
            if ins.flow_control not in (FlowControl.NEXT,) or MN[ins.mnemonic] in ("CPUID", "RDTSC"):
                skipped[f"{name}: control flow / nondeterministic"] += 1
                break
            if only and MN[ins.mnemonic] not in only:
                break
            fl = FunctionLifter(None, {"blocks": [], "tail_calls": {}, "jump_tables": []}, 0, {}, set())
            fl.lift_insn(ins)
            body = "\n".join(fl.out)
            if "unimplemented(" in body:
                skipped[f"{name}: not supported by the lifter"] += 1
                break
            try:
                fixup_state(ins, st, rng)
            except Skip:
                continue
            made += 1
            cases.append({"code": name, "raw": raw, "st": st, "body": body, "text": fmt.format(ins),
                          "undef": to_eflags(ins.rflags_undefined), "fpu": name.startswith("F"),
                          "mn": MN[ins.mnemonic]})

    cases += make_pairs(forms, gen, rng, args.pairs, only, fmt)

    # cases.bin: shared by both runners
    with open(os.path.join(args.out, "cases.bin"), "wb") as f:
        f.write(struct.pack("<II", 0x53414354, len(cases)))
        for n, c in enumerate(cases):
            st = c["st"]
            stub = asm(prologue(len(st["fpu"])), CODE) + c["raw"]
            stub += asm(save, CODE + len(stub))
            rec_off = len(stub)
            stub += asm(recover, CODE + len(stub))
            # IN block: regs +0x00, eflags +0x20, x87 count +0x24, x87 values +0x28, cw +0x70
            inblk = bytearray(0x80)
            struct.pack_into("<8I", inblk, 0, *[st[r] for r in REG_ORDER])
            struct.pack_into("<II", inblk, 0x20, st["eflags"], len(st["fpu"]))
            struct.pack_into("<8d", inblk, 0x28, *(st["fpu"] + [0.0] * (8 - len(st["fpu"]))))
            struct.pack_into("<H", inblk, 0x70, st["cw"])
            inblk = bytes(inblk)
            f.write(struct.pack("<IHH", n, len(stub), rec_off) + stub + inblk + bytes(st["mem"]))

    with open(os.path.join(args.out, "lifted_tests.c"), "w") as f:
        f.write('#include "recomp.h"\n\n')
        for n, c in enumerate(cases):
            f.write(f"static void t_{n:05d}(Ctx *c) {{ uint32_t t; (void)t;\n{c['body']}\n}}\n")
        f.write("\nconst GuestFn TESTS[] = {\n")
        f.write("".join(f"    t_{n:05d},\n" for n in range(len(cases))))
        f.write("};\n")

    # build and run both sides
    here = os.path.dirname(os.path.abspath(__file__))
    root = os.path.dirname(here)
    h = os.path.join(root, "tests", "harness")
    native = os.path.join(args.out, "native_runner.exe")
    lifted = os.path.join(args.out, "lifted_runner.exe")
    env32 = dict(os.environ, PATH=r"C:\msys64\mingw32\bin;" + os.environ["PATH"])
    env64 = dict(os.environ, PATH=r"C:\msys64\ucrt64\bin;" + os.environ["PATH"])
    run([r"C:\msys64\mingw32\bin\gcc.exe", "-O1", "-o", native, os.path.join(h, "native_runner.c")], env=env32)
    run([r"C:\msys64\ucrt64\bin\gcc.exe", "-O1", "-fno-strict-aliasing", "-fwrapv", "-w",
         "-I", args.runtime_include or os.path.join(root, "runtime"), "-o", lifted, os.path.join(h, "lifted_runner.c"),
         os.path.join(args.out, "lifted_tests.c"), "-lm"], env=env64)
    cases_bin = os.path.join(args.out, "cases.bin")
    nat_out, lif_out = os.path.join(args.out, "native.bin"), os.path.join(args.out, "lifted.bin")
    run([native, cases_bin, nat_out], env=env32)
    run([lifted, cases_bin, lif_out], env=env64)

    compare(cases, nat_out, lif_out, skipped, args.show)


# ----------------------------------------------------------------- compare

FPU_C_CHECK = {"FCOM", "FCOMP", "FCOMPP", "FUCOM", "FUCOMP", "FUCOMPP", "FICOM", "FICOMP", "FTST", "FXAM"}
NATIVE_REC = 8 * 4 + 4 + 4 + 108 + MEMSZ
LIFTED_REC = 8 * 4 + 4 + 4 + 2 + 2 + 4 + 8 * 8 + MEMSZ


def compare(cases, nat_path, lif_path, skipped, show):
    nat = open(nat_path, "rb").read()
    lif = open(lif_path, "rb").read()
    fails = defaultdict(list)
    faults = Counter()
    for n, c in enumerate(cases):
        a = nat[n * NATIVE_REC:(n + 1) * NATIVE_REC]
        b = lif[n * LIFTED_REC:(n + 1) * LIFTED_REC]
        nregs = struct.unpack_from("<8I", a, 0)
        nflags, nfault = struct.unpack_from("<II", a, 32)
        fsave = a[40:148]
        nmem = a[148:]
        lregs = struct.unpack_from("<8I", b, 0)
        lflags, _ = struct.unpack_from("<II", b, 32)
        lcw, lsw, ltop = struct.unpack_from("<HHI", b, 40)
        lst = struct.unpack_from("<8d", b, 48)
        lmem = b[112:]
        if nfault:
            faults[c["code"]] += 1
            continue
        diffs = []
        for i, r in enumerate(REG_ORDER):
            nv, lv = nregs[i], lregs[i]
            if c["mn"] == "FNSTSW" and r == "eax":
                nv, lv = nv & 0xFFFF4700 | (nv & 0x3800), lv & 0xFFFF4700 | (lv & 0x3800)
            if nv != lv:
                diffs.append(f"{r}: cpu {nv:08X} lifted {lv:08X}")
        mask = COMPARED_FLAGS & ~c["undef"]
        if (nflags ^ lflags) & mask:
            diffs.append(f"flags: cpu {nflags & mask:03X} lifted {lflags & mask:03X} (mask {mask:03X})")
        if nmem != lmem:
            off = next(i for i in range(MEMSZ) if nmem[i] != lmem[i])
            diffs.append(f"mem+{off:03X}: cpu {nmem[off:off + 8].hex()} lifted {lmem[off:off + 8].hex()}")
        if c["fpu"]:
            ncw, nsw = struct.unpack_from("<HxxH", fsave, 0)
            ntop = (nsw >> 11) & 7
            if ntop != (ltop & 7):
                diffs.append(f"x87 TOP: cpu {ntop} lifted {ltop & 7}")
            if (ncw ^ lcw) & 0x1F3F:
                diffs.append(f"x87 CW: cpu {ncw:04X} lifted {lcw:04X}")
            if c["mn"] in FPU_C_CHECK:
                cm = 0x4700 if c["mn"] == "FXAM" else 0x4500
                if (nsw ^ lsw) & cm:
                    diffs.append(f"x87 C-bits: cpu {nsw & cm:04X} lifted {lsw & cm:04X}")
            depth = (8 - ntop) % 8
            for i in range(depth):
                nv = f80_unpack(fsave[28 + 10 * i:38 + 10 * i])
                lv = lst[i]
                same = (math.isnan(nv) and math.isnan(lv)) or nv == lv or \
                    (math.isfinite(nv) and abs(nv - lv) <= 1e-12 * max(1.0, abs(nv)))
                if not same:
                    diffs.append(f"ST({i}): cpu {nv!r} lifted {lv!r}")
        if diffs:
            fails[c["code"]].append((c, diffs))

    total = len(cases)
    nforms = len({c["code"] for c in cases})
    bad = sum(len(v) for v in fails.values())
    print(f"{total} cases over {nforms} instruction forms: {total - bad - sum(faults.values())} pass, "
          f"{bad} fail, {sum(faults.values())} faulted natively")
    for code, items in sorted(fails.items(), key=lambda kv: -len(kv[1])):
        print(f"\nFAIL {code}: {len(items)} case(s)")
        for c, diffs in items[:show]:
            st = c["st"]
            regs = " ".join(f"{r}={st[r]:08X}" for r in REG_ORDER if r != "esp")
            print(f"    {c['text']}    [{regs} fl={st['eflags']:03X}"
                  + (f" st={st['fpu']}" if c['fpu'] else "") + "]")
            for d in diffs:
                print(f"        {d}")
    if faults:
        print(f"\nnative faults (generator bugs): {dict(faults)}")
    if skipped:
        print(f"\nforms not tested ({len(skipped)}):")
        for k in sorted(skipped):
            print(f"    {k}")


if __name__ == "__main__":
    main()
