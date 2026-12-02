"""Lift x86 functions (from cfg.json) to C code targeting runtime/recomp.h."""

from collections import Counter

from iced_x86 import (Code, Formatter, FormatterSyntax, MemorySize, MemorySizeExt, Mnemonic, OpKind, Register,
                      RegisterExt)

MN = {getattr(Mnemonic, n): n for n in dir(Mnemonic) if n.isupper()}
CODE = {getattr(Code, n): n for n in dir(Code) if n.isupper()}

REG32 = {Register.EAX: "c->eax.d", Register.ECX: "c->ecx.d", Register.EDX: "c->edx.d", Register.EBX: "c->ebx.d",
         Register.ESP: "c->esp.d", Register.EBP: "c->ebp.d", Register.ESI: "c->esi.d", Register.EDI: "c->edi.d"}
REG16 = {Register.AX: "c->eax.w", Register.CX: "c->ecx.w", Register.DX: "c->edx.w", Register.BX: "c->ebx.w",
         Register.SP: "c->esp.w", Register.BP: "c->ebp.w", Register.SI: "c->esi.w", Register.DI: "c->edi.w"}
REG8 = {Register.AL: "c->eax.b.l", Register.CL: "c->ecx.b.l", Register.DL: "c->edx.b.l", Register.BL: "c->ebx.b.l",
        Register.AH: "c->eax.b.h", Register.CH: "c->ecx.b.h", Register.DH: "c->edx.b.h", Register.BH: "c->ebx.b.h"}
REGS = {**REG32, **REG16, **REG8}

CTYPE = {8: "uint8_t", 16: "uint16_t", 32: "uint32_t"}
CONDS = ["O", "NO", "B", "AE", "E", "NE", "BE", "A", "S", "NS", "P", "NP", "L", "GE", "LE", "G"]
ALU = {"ADD": "add", "SUB": "sub", "AND": "and", "OR": "or", "XOR": "xor", "ADC": "adc", "SBB": "sbb"}
SHIFTS = {"SHL": "shl", "SAL": "shl", "SHR": "shr", "SAR": "sar", "ROL": "rol", "ROR": "ror",
          "RCL": "rcl", "RCR": "rcr"}
MS = {getattr(MemorySize, n): n for n in dir(MemorySize) if n.isupper()}

FPU_ARITH = {"ADD": ("+", False), "SUB": ("-", False), "SUBR": ("-", True),
             "MUL": ("*", False), "DIV": ("/", False), "DIVR": ("/", True)}
FPU_CONST = {"FLDZ": "0.0", "FLD1": "1.0", "FLDPI": "M_PI", "FLDL2E": "M_LOG2E",
             "FLDL2T": "3.32192809488736234787", "FLDLG2": "0.30102999566398119521", "FLDLN2": "M_LN2"}
FPU_UNARY = {"FCHS": "-ST(0)", "FABS": "fabs(ST(0))", "FSQRT": "sqrt(ST(0))", "FSIN": "sin(ST(0))",
             "FCOS": "cos(ST(0))", "FRNDINT": "fround(c, ST(0))", "F2XM1": "exp2(ST(0)) - 1.0"}
IMMEDIATES = (OpKind.IMMEDIATE8, OpKind.IMMEDIATE16, OpKind.IMMEDIATE32,
              OpKind.IMMEDIATE8TO16, OpKind.IMMEDIATE8TO32)


def fname(addr):
    return f"f_{addr:08X}"


def label(addr):
    return f"L_{addr:08X}"


class Unsupported(Exception):
    pass


class FunctionLifter:
    trace_blocks = True     # record c->cur_block at every block (cheap, invaluable for crashes)

    def __init__(self, prog, fn_json, entry, import_index, known_functions, internal=None):
        self.prog = prog
        self.fn = fn_json
        self.entry = entry
        self.import_index = import_index        # iat va -> index
        self.internal = internal or {}          # iat va -> export address in another lifted module
        self.known = known_functions            # set of function entries
        self.blocks = {b["start"]: b for b in fn_json["blocks"]}
        self.tail_calls = {int(k, 16): v for k, v in fn_json["tail_calls"].items()}
        self.fmt = Formatter(FormatterSyntax.MASM)
        self.unsupported = Counter()
        self.out = []

    # ---------------------------------------------------------------- operands

    def ea(self, ins):
        parts = []
        if ins.memory_base != Register.NONE:
            parts.append(REG32[ins.memory_base])
        if ins.memory_index != Register.NONE:
            scale = ins.memory_index_scale
            parts.append(REG32[ins.memory_index] + (f" * {scale}u" if scale != 1 else ""))
        disp = ins.memory_displacement & 0xFFFFFFFF
        if disp or not parts:
            parts.append(f"0x{disp:X}u")
        if ins.memory_segment == Register.FS:
            parts.append("c->fs_base")
        elif ins.memory_segment not in (Register.DS, Register.SS, Register.ES, Register.CS, Register.NONE):
            raise Unsupported("segment")
        return "(uint32_t)(" + " + ".join(parts) + ")"

    def mem_bits(self, ins):
        return MemorySizeExt.size(ins.memory_size) * 8

    def size(self, ins, i):
        k = ins.op_kind(i)
        if k == OpKind.REGISTER:
            return RegisterExt.size(ins.op_register(i)) * 8
        if k == OpKind.MEMORY:
            return self.mem_bits(ins)
        raise Unsupported("operand size")

    def op(self, ins, i, bits=None):
        """C expression (an lvalue for registers and memory) for operand i."""
        k = ins.op_kind(i)
        if k == OpKind.REGISTER:
            r = ins.op_register(i)
            if r not in REGS:
                raise Unsupported("register")
            return REGS[r]
        if k == OpKind.MEMORY:
            b = self.mem_bits(ins)
            if b not in (8, 16, 32):
                raise Unsupported("memory size")
            return f"M{b}({self.ea(ins)})"
        if k in IMMEDIATES:
            bits = bits or 32
            return f"0x{ins.immediate(i) & ((1 << bits) - 1):X}u"
        raise Unsupported("operand kind")

    # ------------------------------------------------------------------ output

    def emit(self, line):
        self.out.append("    " + line)

    def goto_or_tail(self, site, target):
        if target in self.blocks:
            return f"goto {label(target)};"
        if site in self.tail_calls or target in self.known:
            return f"{{ {fname(target)}(c); return; }}"
        return f"{{ unresolved_jump(c, 0x{site:X}u, 0x{target:X}u); return; }}"

    # -------------------------------------------------------------- functions

    def lift(self):
        e = self.entry
        self.out.append(f"void {fname(e)}(Ctx *c) {{")
        self.emit(f"c->cur_fn = 0x{e:X}u;")
        self.emit("uint32_t t; (void)t;")
        order = sorted(self.blocks)
        if order[0] != e:
            self.emit(f"goto {label(e)};")
        for n, start in enumerate(order):
            b = self.blocks[start]
            nxt_textual = order[n + 1] if n + 1 < len(order) else None
            self.out.append(f"{label(start)}:")
            self.lift_block(b, nxt_textual)
        self.out.append("}")
        return "\n".join(self.out)

    def lift_block(self, b, nxt_textual):
        insns = []
        a = b["start"]
        while a < b["end"]:
            insns.append(self.prog.insn(a))
            a = insns[-1].next_ip
        self.block_start = b["start"]
        if self.trace_blocks:
            self.emit(f"c->cur_block = 0x{b['start']:X}u;")
        for ins in insns[:-1]:
            self.lift_insn(ins)
        last = insns[-1]
        term = b["term"]
        site = last.ip

        if term in ("fall", "into_invalid"):
            self.lift_insn(last)
            if term == "into_invalid":
                self.emit(f"guest_trap(c, 0x{last.next_ip:X}u); return;")
            elif b["succs"] and b["succs"][0] != nxt_textual:
                self.emit(f"goto {label(b['succs'][0])};")
        elif term == "fall_into_function":
            self.lift_insn(last)
            self.emit(f"{fname(last.next_ip)}(c); return;")
        elif term == "call_noreturn":
            self.lift_insn(last)
            self.emit(f"noreturn_returned(c, 0x{site:X}u); return;")
        elif term == "jcc":
            self.lift_jcc(last, nxt_textual)
        elif term == "jmp":
            self.emit(f"goto {label(last.near_branch_target)};")
        elif term == "tail_call":
            target = self.tail_calls[site]
            if isinstance(target, str):
                mem = last.memory_displacement & 0xFFFFFFFF
                if mem in self.internal:
                    self.emit(f"{fname(self.internal[mem])}(c); return;  /* {target} */")
                else:
                    self.emit(f"call_import(c, {self.import_index[mem]}); return;  /* {target} */")
            else:
                self.emit(f"{fname(target)}(c); return;")
        elif term == "switch":
            self.lift_switch(last)
        elif term == "dynamic_tail_call":
            self.emit(f"t = {self.op(last, 0)};")
            self.emit("call_indirect(c, t); return;")
        elif term == "indirect_jmp":
            self.emit(f"t = {self.op(last, 0)};")
            self.emit(f"unresolved_jump(c, 0x{site:X}u, t); return;")
        elif term == "ret":
            pop = last.immediate16 if last.op_count else 0
            self.emit(f"c->esp.d += {4 + pop}; return;")
        elif term == "trap":
            self.emit(f"guest_trap(c, 0x{site:X}u); return;")
        else:
            raise ValueError(term)

    def lift_jcc(self, ins, nxt_textual):
        m = MN[ins.mnemonic]
        t, f = ins.near_branch_target, ins.next_ip
        if m == "JECXZ":
            cond = "c->ecx.d == 0"
        elif m == "LOOP":
            cond = "--c->ecx.d != 0"
        elif m == "LOOPE":
            cond = "--c->ecx.d != 0 && get_zf(c)"
        elif m == "LOOPNE":
            cond = "--c->ecx.d != 0 && !get_zf(c)"
        else:
            cond = f"CC_{m[1:]}(c)"
        self.emit(f"if ({cond}) {self.goto_or_tail(ins.ip, t)}")
        if f != nxt_textual or f not in self.blocks:
            self.emit(self.goto_or_tail(ins.ip, f))

    def lift_switch(self, ins):
        fn = self.fn
        jt = next(j for j in fn["jump_tables"] if j["jump"] == ins.ip)
        self.emit(f"t = {self.op(ins, 0)};")
        self.emit("switch (t) {")
        for target in sorted({x for x in jt["targets"] if x is not None}):
            self.emit(f"case 0x{target:X}u: goto {label(target)};")
        self.emit(f"default: bad_switch(c, 0x{ins.ip:X}u, t); return;")
        self.emit("}")

    # ----------------------------------------------------------- instructions

    def lift_insn(self, ins):
        try:
            self._lift_insn(ins)
        except Unsupported:
            m = MN.get(ins.mnemonic, "?")
            self.unsupported[m] += 1
            text = self.fmt.format(ins).replace('"', "'")
            self.emit(f'unimplemented(c, 0x{ins.ip:X}u, "{text}"); return;')

    def _lift_insn(self, ins):
        m = MN[ins.mnemonic]
        op = self.op
        emit = self.emit

        if m in ("NOP", "WAIT", "FWAIT", "PAUSE", "PREFETCHNTA", "PREFETCHT0"):
            return
        if m == "MOV":
            if ins.op0_kind == OpKind.REGISTER and RegisterExt.is_segment_register(ins.op0_register) or \
               ins.op_count > 1 and ins.op1_kind == OpKind.REGISTER and RegisterExt.is_segment_register(ins.op1_register):
                raise Unsupported("segment mov")
            bits = self.size(ins, 0)
            emit(f"{op(ins, 0)} = {op(ins, 1, bits)};")
            return
        if m in ("MOVZX", "MOVSX"):
            d, s = self.size(ins, 0), self.size(ins, 1)
            src = op(ins, 1)
            if m == "MOVSX":
                st = {8: "int8_t", 16: "int16_t"}[s]
                dt = {16: "int16_t", 32: "int32_t"}[d]
                emit(f"{op(ins, 0)} = ({CTYPE[d]})({dt})({st}){src};")
            else:
                emit(f"{op(ins, 0)} = ({CTYPE[d]}){src};")
            return
        if m == "LEA":
            emit(f"{op(ins, 0)} = ({CTYPE[self.size(ins, 0)]}){self.ea(ins)};")
            return
        if m == "XCHG":
            bits = self.size(ins, 0)
            emit(f"{{ {CTYPE[bits]} x = {op(ins, 0)}; {op(ins, 0)} = {op(ins, 1)}; {op(ins, 1)} = x; }}")
            return
        if m in ALU:
            bits = self.size(ins, 0)
            emit(f"{op(ins, 0)} = {ALU[m]}{bits}(c, {op(ins, 0)}, {op(ins, 1, bits)});")
            return
        if m == "CMP":
            bits = self.size(ins, 0)
            emit(f"sub{bits}(c, {op(ins, 0)}, {op(ins, 1, bits)});")
            return
        if m == "TEST":
            bits = self.size(ins, 0)
            emit(f"and{bits}(c, {op(ins, 0)}, {op(ins, 1, bits)});")
            return
        if m in ("INC", "DEC", "NEG"):
            bits = self.size(ins, 0)
            emit(f"{op(ins, 0)} = {m.lower()}{bits}(c, {op(ins, 0)});")
            return
        if m == "NOT":
            emit(f"{op(ins, 0)} = ~{op(ins, 0)};")
            return
        if m in SHIFTS:
            bits = self.size(ins, 0)
            cnt = op(ins, 1, 8) if ins.op_count > 1 else "1u"
            emit(f"{op(ins, 0)} = {SHIFTS[m]}{bits}(c, {op(ins, 0)}, {cnt});")
            return
        if m in ("SHLD", "SHRD"):
            if self.size(ins, 0) != 32:
                raise Unsupported("16-bit shld")
            emit(f"{op(ins, 0)} = {m.lower()}32(c, {op(ins, 0)}, {op(ins, 1)}, {op(ins, 2, 8)});")
            return
        if m == "IMUL":
            if ins.op_count == 1:
                bits = self.size(ins, 0)
                if bits not in (8, 32):
                    raise Unsupported("imul1")
                emit(f"imul1_{bits}(c, {op(ins, 0)});")
            else:
                bits = self.size(ins, 0)
                a = op(ins, 1) if ins.op_count == 3 else op(ins, 0)
                b = op(ins, 2, bits) if ins.op_count == 3 else op(ins, 1, bits)
                emit(f"{op(ins, 0)} = imul{bits}(c, {a}, {b});")
            return
        if m in ("MUL", "DIV", "IDIV"):
            bits = self.size(ins, 0)
            if (m, bits) not in (("MUL", 32), ("MUL", 8), ("DIV", 32), ("DIV", 16), ("DIV", 8), ("IDIV", 32)):
                raise Unsupported("muldiv size")
            emit(f"{m.lower()}1_{bits}(c, {op(ins, 0)});")
            return
        if m == "CDQ":
            emit("c->edx.d = (uint32_t)((int32_t)c->eax.d >> 31);")
            return
        if m == "CWDE":
            emit("c->eax.d = (uint32_t)(int32_t)(int16_t)c->eax.w;")
            return
        if m == "CBW":
            emit("c->eax.w = (uint16_t)(int16_t)(int8_t)c->eax.b.l;")
            return
        if m == "CWD":
            emit("c->edx.w = (uint16_t)((int16_t)c->eax.w >> 15);")
            return
        if m == "PUSH":
            if ins.op0_kind == OpKind.REGISTER and RegisterExt.is_segment_register(ins.op0_register):
                raise Unsupported("push seg")
            if ins.op0_kind not in IMMEDIATES and self.size(ins, 0) != 32:
                raise Unsupported("push16")
            emit(f"t = {op(ins, 0, 32)}; PUSH32(c, t);")
            return
        if m == "POP":
            if ins.op0_kind == OpKind.REGISTER and RegisterExt.is_segment_register(ins.op0_register):
                raise Unsupported("pop seg")
            emit(f"t = POP32(c); {op(ins, 0)} = t;")
            return
        if m == "PUSHAD":
            emit("t = c->esp.d; PUSH32(c, c->eax.d); PUSH32(c, c->ecx.d); PUSH32(c, c->edx.d); "
                 "PUSH32(c, c->ebx.d); PUSH32(c, t); PUSH32(c, c->ebp.d); PUSH32(c, c->esi.d); PUSH32(c, c->edi.d);")
            return
        if m == "POPAD":
            emit("c->edi.d = POP32(c); c->esi.d = POP32(c); c->ebp.d = POP32(c); c->esp.d += 4; "
                 "c->ebx.d = POP32(c); c->edx.d = POP32(c); c->ecx.d = POP32(c); c->eax.d = POP32(c);")
            return
        if m == "PUSHFD":
            emit("PUSH32(c, flags_get(c));")
            return
        if m == "POPFD":
            emit("flags_set(c, POP32(c));")
            return
        if m == "LEAVE":
            emit("c->esp.d = c->ebp.d; c->ebp.d = POP32(c);")
            return
        if m.startswith("SET") and m[3:] in CONDS:
            emit(f"{op(ins, 0)} = CC_{m[3:]}(c) ? 1 : 0;")
            return
        if m.startswith("CMOV") and m[4:] in CONDS:
            emit(f"if (CC_{m[4:]}(c)) {op(ins, 0)} = {op(ins, 1)};")
            return
        if m == "CALL":
            self.lift_call(ins)
            return
        if m in ("CLD", "STD"):
            emit(f"c->df = {1 if m == 'STD' else 0};")
            return
        if m in ("CLC", "STC", "CMC"):
            emit({"CLC": "set_cf(c, 0);", "STC": "set_cf(c, 1);", "CMC": "set_cf(c, !get_cf(c));"}[m])
            return
        if m == "SAHF":
            emit("flags_set(c, (flags_get(c) & ~0xD5u) | (c->eax.b.h & 0xD5u));")
            return
        if m == "LAHF":
            emit("c->eax.b.h = (uint8_t)(flags_get(c) & 0xD7u);")
            return
        if m in ("BT", "BTS", "BTR", "BTC"):
            self.lift_bt(ins, m)
            return
        if m in ("BSF", "BSR"):
            bits = self.size(ins, 0)
            if bits != 32:
                raise Unsupported("bsf16")
            fn = "__builtin_ctz(t)" if m == "BSF" else "31 - __builtin_clz(t)"
            emit(f"t = {op(ins, 1)}; if (t) {{ {op(ins, 0)} = {fn}; flags_result(c, 1, 32, 0, 0); }} "
                 f"else flags_set(c, flags_get(c) | FL_ZF);")
            return
        if m == "BSWAP":
            emit(f"{op(ins, 0)} = __builtin_bswap32({op(ins, 0)});")
            return
        if m == "XADD":
            bits = self.size(ins, 0)
            emit(f"{{ {CTYPE[bits]} x = {op(ins, 0)}; {op(ins, 0)} = add{bits}(c, x, {op(ins, 1)}); {op(ins, 1)} = x; }}")
            return
        if m == "CMPXCHG":
            bits = self.size(ins, 0)
            acc = {8: "c->eax.b.l", 16: "c->eax.w", 32: "c->eax.d"}[bits]
            emit(f"sub{bits}(c, {acc}, {op(ins, 0)}); if (get_zf(c)) {op(ins, 0)} = {op(ins, 1)}; "
                 f"else {acc} = {op(ins, 0)};")
            return
        if m == "XORPS" and ins.op1_kind == OpKind.REGISTER:
            d, s = ins.op0_register - Register.XMM0, ins.op1_register - Register.XMM0
            self.emit(f"c->xmm[{d}].q[0] ^= c->xmm[{s}].q[0]; c->xmm[{d}].q[1] ^= c->xmm[{s}].q[1];"
                      if d != s else f"c->xmm[{d}].q[0] = c->xmm[{d}].q[1] = 0;")
            return
        if m == "XLATB":
            emit("c->eax.b.l = M8(c->ebx.d + c->eax.b.l);")
            return
        if m == "CPUID":
            emit("guest_cpuid(c);")
            return
        if m == "RDTSC":
            emit("guest_rdtsc(c);")
            return
        if self.lift_string(ins, m):
            return
        if self.lift_fpu_control(ins, m):
            return
        if m.startswith("F") and self.lift_fpu(ins, m):
            return
        if m in ("INT3", "UD2", "HLT"):
            emit(f"guest_trap(c, 0x{ins.ip:X}u); return;")
            return
        raise Unsupported(m)

    def lift_call(self, ins):
        nxt = ins.next_ip
        if ins.op0_kind == OpKind.NEAR_BRANCH32:
            t = ins.near_branch_target
            restore = f" c->cur_fn = 0x{self.entry:X}u;"
            if self.trace_blocks:
                restore += f" c->cur_block = 0x{self.block_start:X}u;"
            self.emit(f"PUSH32(c, 0x{nxt:X}u); {fname(t)}(c);{restore}")
            return
        if ins.op0_kind == OpKind.MEMORY and ins.memory_base == Register.NONE \
                and ins.memory_index == Register.NONE \
                and (ins.memory_displacement & 0xFFFFFFFF) in self.import_index:
            mem = ins.memory_displacement & 0xFFFFFFFF
            if mem in self.internal:       # import from another lifted module: direct call
                self.emit(f"PUSH32(c, 0x{nxt:X}u); {fname(self.internal[mem])}(c);")
            else:
                self.emit(f"PUSH32(c, 0x{nxt:X}u); call_import(c, {self.import_index[mem]});")
            return
        self.emit(f"t = {self.op(ins, 0)}; PUSH32(c, 0x{nxt:X}u); call_indirect(c, t);")

    def lift_bt(self, ins, m):
        bits = self.size(ins, 0)
        if bits != 32:
            raise Unsupported("bt16")
        if ins.op0_kind == OpKind.MEMORY and ins.op1_kind == OpKind.REGISTER:
            # bit string: register offset may address beyond the dword
            base = self.ea(ins)
            emit_addr = f"(uint32_t)({base} + (uint32_t)(((int32_t){self.op(ins, 1)} >> 5) * 4))"
            target = f"M32({emit_addr})"
            bit = f"({self.op(ins, 1)} & 31)"
        else:
            target = self.op(ins, 0)
            bit = f"({self.op(ins, 1, 8)} & 31)"
        self.emit(f"t = ({target} >> {bit}) & 1; set_cf(c, t);")
        if m == "BTS":
            self.emit(f"{target} |= 1u << {bit};")
        elif m == "BTR":
            self.emit(f"{target} &= ~(1u << {bit});")
        elif m == "BTC":
            self.emit(f"{target} ^= 1u << {bit};")

    def lift_string(self, ins, m):
        name = CODE[ins.code]
        for kind in ("MOVS", "STOS", "LODS", "SCAS", "CMPS"):
            if name.startswith(kind) and name[len(kind)] in "BWD" and "XMM" not in name:
                bits = {"B": 8, "W": 16, "D": 32}[name[len(kind)]]
                low = kind.lower()
                if ins.has_repe_prefix or ins.has_rep_prefix:
                    prefix = "repe_" if kind in ("SCAS", "CMPS") else "rep_"
                elif ins.has_repne_prefix:
                    prefix = "repne_"
                else:
                    prefix = ""
                if prefix and kind == "LODS":
                    raise Unsupported("rep lods")
                self.emit(f"{prefix}{low}{bits}(c);")
                return True
        return False

    # ------------------------------------------------------------------- x87

    def fpu_load(self, ins, i):
        """Value of an x87 source operand as a C double expression."""
        if ins.op_kind(i) == OpKind.REGISTER:
            return f"ST({ins.op_register(i) - Register.ST0})"
        a = self.ea(ins)
        kind = MS[ins.memory_size]
        return {"FLOAT32": f"(double)MF32({a})", "FLOAT64": f"MF64({a})", "FLOAT80": f"f80_load({a})",
                "INT16": f"(double)(int16_t)M16({a})", "INT32": f"(double)(int32_t)M32({a})",
                "INT64": f"(double)(int64_t)M64({a})"}[kind]

    def fpu_store(self, ins, value):
        """Statement storing a double into an x87 destination operand."""
        if ins.op0_kind == OpKind.REGISTER:
            return f"ST({ins.op0_register - Register.ST0}) = {value};"
        a = self.ea(ins)
        kind = MS[ins.memory_size]
        return {"FLOAT32": f"MF32({a}) = (float)({value});", "FLOAT64": f"MF64({a}) = {value};",
                "FLOAT80": f"f80_store({a}, {value});",
                "INT16": f"M16({a}) = (uint16_t)fist16(c, {value});",
                "INT32": f"M32({a}) = (uint32_t)fist32(c, {value});",
                "INT64": f"M64({a}) = (uint64_t)fist64(c, {value});"}[kind]

    def lift_fpu(self, ins, m):
        emit = self.emit
        if m in ("FLD", "FILD"):
            emit(f"{{ double v = {self.fpu_load(ins, 0)}; fpush(c, v); }}")
        elif m in ("FST", "FSTP", "FIST", "FISTP"):
            emit(self.fpu_store(ins, "ST(0)"))
            if m.endswith("P"):
                emit("fpop(c);")
        elif m in FPU_CONST:
            emit(f"fpush(c, {FPU_CONST[m]});")
        elif m in FPU_UNARY:
            emit(f"ST(0) = {FPU_UNARY[m]};")
        elif m == "FXCH":
            n = ins.op1_register - Register.ST0 if ins.op_count == 2 else 1
            emit(f"{{ double x = ST(0); ST(0) = ST({n}); ST({n}) = x; }}")
        elif m in ("FCOM", "FCOMP", "FCOMPP", "FUCOM", "FUCOMP", "FUCOMPP", "FICOM", "FICOMP"):
            src = self.fpu_load(ins, ins.op_count - 1) if ins.op_count else "ST(1)"
            emit(f"fcom(c, ST(0), {src});")
            emit("fpop(c); " * (m.count("P")))
        elif m in ("FCOMI", "FCOMIP", "FUCOMI", "FUCOMIP"):
            emit(f"fcomi(c, ST(0), {self.fpu_load(ins, 1)});")
            if m.endswith("P"):
                emit("fpop(c);")
        elif m == "FTST":
            emit("fcom(c, ST(0), 0.0);")
        elif m == "FXAM":
            emit("fxam(c);")
        elif m == "FPATAN":
            emit("ST(1) = atan2(ST(1), ST(0)); fpop(c);")
        elif m == "FPTAN":
            emit("ST(0) = tan(ST(0)); fpush(c, 1.0); c->fpu_sw &= ~FSW_C2;")
        elif m == "FSINCOS":
            emit("{ double x = ST(0); ST(0) = sin(x); fpush(c, cos(x)); c->fpu_sw &= ~FSW_C2; }")
        elif m == "FYL2X":
            emit("ST(1) = ST(1) * log2(ST(0)); fpop(c);")
        elif m == "FSCALE":
            emit("ST(0) = ldexp(ST(0), (int)trunc(ST(1)));")
        elif m in ("FPREM", "FPREM1"):
            fn = "fmod" if m == "FPREM" else "remainder"
            emit(f"ST(0) = {fn}(ST(0), ST(1)); c->fpu_sw &= ~FSW_C2;")
        elif m == "FFREE":
            pass
        elif m == "FINCSTP":
            emit("c->top = (c->top + 1) & 7;")
        elif m == "FDECSTP":
            emit("c->top = (c->top - 1) & 7;")
        else:
            base = m[1:]
            integer = base.startswith("I") and base[1:].rstrip("P") in FPU_ARITH
            if integer:
                base = base[1:]
            pop = base.endswith("P") and base[:-1] in FPU_ARITH
            if pop:
                base = base[:-1]
            if base not in FPU_ARITH:
                return False
            sym, rev = FPU_ARITH[base]
            if ins.op_count == 1:
                dst, src = "ST(0)", self.fpu_load(ins, 0)
            elif ins.op_count == 2:
                dst, src = f"ST({ins.op0_register - Register.ST0})", self.fpu_load(ins, 1)
            else:
                dst, src = "ST(1)", "ST(0)"
            expr = f"{src} {sym} {dst}" if rev else f"{dst} {sym} {src}"
            emit(f"{dst} = {expr};" + (" fpop(c);" if pop else ""))
        return True

    def lift_fpu_control(self, ins, m):
        if m == "FNINIT":
            self.emit("fpu_init(c);")
        elif m == "FNCLEX":
            self.emit("c->fpu_sw &= 0x7F00u;")
        elif m == "FNSTCW":
            self.emit(f"M16({self.ea(ins)}) = c->fpu_cw;")
        elif m == "FLDCW":
            self.emit(f"c->fpu_cw = M16({self.ea(ins)});")
        elif m == "FNSTSW":
            val = "(uint16_t)((c->fpu_sw & ~0x3800u) | ((c->top & 7u) << 11))"
            if ins.op0_kind == OpKind.REGISTER:
                self.emit(f"c->eax.w = {val};")
            else:
                self.emit(f"M16({self.ea(ins)}) = {val};")
        else:
            return False
        return True
