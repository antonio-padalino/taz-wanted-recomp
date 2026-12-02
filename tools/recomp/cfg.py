"""Recursive-descent disassembly and control-flow graph recovery for 32-bit MSVC code."""

from dataclasses import dataclass, field

from iced_x86 import Code, Decoder, FlowControl, Mnemonic, OpKind, Register

# Imports that never return to the caller.
NORETURN_IMPORTS = {
    "ExitProcess", "ExitThread", "FatalAppExitA", "FatalAppExitW", "RaiseException",
    "_exit", "exit", "abort", "_CxxThrowException", "longjmp",
}

# Instructions MSVC never emits in user-mode game code; decoding one means we are in data.
DATA_SIGNATURE_MNEMONICS = {
    Mnemonic.IN, Mnemonic.INSB, Mnemonic.INSW, Mnemonic.INSD,
    Mnemonic.OUT, Mnemonic.OUTSB, Mnemonic.OUTSW, Mnemonic.OUTSD,
    Mnemonic.HLT, Mnemonic.CLI, Mnemonic.STI, Mnemonic.ARPL, Mnemonic.BOUND,
    Mnemonic.LES, Mnemonic.LDS, Mnemonic.INTO, Mnemonic.IRET, Mnemonic.IRETD, Mnemonic.RETF,
    Mnemonic.SALC, Mnemonic.AAA, Mnemonic.AAS, Mnemonic.DAA, Mnemonic.DAS,
    Mnemonic.AAM, Mnemonic.AAD, Mnemonic.INT1,
}

# 8/16-bit general registers -> their 32-bit parent, for matching `cmp al, N` style bounds.
_FULL32 = {
    Register.AL: Register.EAX, Register.AH: Register.EAX, Register.AX: Register.EAX,
    Register.BL: Register.EBX, Register.BH: Register.EBX, Register.BX: Register.EBX,
    Register.CL: Register.ECX, Register.CH: Register.ECX, Register.CX: Register.ECX,
    Register.DL: Register.EDX, Register.DH: Register.EDX, Register.DX: Register.EDX,
    Register.SI: Register.ESI, Register.DI: Register.EDI, Register.BP: Register.EBP,
}


def full32(reg):
    return _FULL32.get(reg, reg)


@dataclass
class JumpTable:
    jump: int                 # address of the indirect jmp
    table: int                # address of the dword target table
    count: int
    targets: list
    byte_table: int = None    # MSVC two-level switch: byte index table
    byte_count: int = 0
    bounded: bool = True      # False when the size was guessed, not derived from a cmp


@dataclass
class Block:
    start: int
    end: int                  # exclusive
    insns: int
    succs: list
    term: str                 # how the block ends, see Function.analyze


@dataclass
class Function:
    entry: int
    blocks: dict = field(default_factory=dict)
    calls: set = field(default_factory=set)            # direct call targets
    import_calls: dict = field(default_factory=dict)   # call site -> "dll!name"
    dynamic_calls: list = field(default_factory=list)  # call sites through registers/memory
    tail_calls: dict = field(default_factory=dict)     # jmp site -> target function / "dll!name"
    jump_tables: list = field(default_factory=list)
    unresolved_jumps: list = field(default_factory=list)
    dynamic_tail_calls: list = field(default_factory=list)  # `jmp [global]` function-pointer thunks
    code_refs: set = field(default_factory=set)        # imm32 operands pointing into code
    ret_pops: set = field(default_factory=set)         # `ret N` values seen
    has_return: bool = False
    falls_into: int = None                              # runs straight into another function
    errors: list = field(default_factory=list)


class Program:
    def __init__(self, pe):
        self.pe = pe
        self.text = [s for s in pe.sections if s.executable]
        self._cache = {}
        self.functions = {}
        self.noreturn = set()          # function entries
        self.entries = set()
        self.address_taken = set()     # code addresses referenced by pointers (entries or blocks)

    # ---------------------------------------------------------------- decoding

    def insn(self, addr):
        """Decode the instruction at addr (cached). Returns None outside executable sections."""
        ins = self._cache.get(addr)
        if ins is not None:
            return ins
        sec = self.pe.section_of(addr)
        if sec is None or not sec.executable:
            return None
        window = min(sec.end - addr, 512)
        data = self.pe.read(addr, window)
        safe_end = addr + window - (15 if addr + window < sec.end else 0)
        for i in Decoder(32, data, ip=addr):
            if i.ip >= safe_end and i.ip != addr:
                break
            self._cache.setdefault(i.ip, i)
        return self._cache[addr]

    # ------------------------------------------------------------ whole program

    def analyze(self, seeds, data_pointers=(), max_rounds=10):
        """Analyse everything reachable from seeds, then grow the program with validated
        address-taken code: imm32 operands and data dwords that point into code.

        Returns the number of discovery rounds."""
        self.entries = {s for s in seeds if self.pe.is_code(s)}
        self.address_taken = set()
        self._fixpoint(max_rounds)
        for round_no in range(1, max_rounds + 1):
            covered, starts = self.covered_bytes()
            candidates = set(data_pointers)
            for fn in self.functions.values():
                candidates |= fn.code_refs
            new = set()
            for t in sorted(candidates):
                if t in self.entries:
                    self.address_taken.add(t)
                elif t in starts:
                    # Points at an instruction already inside another function: it is still
                    # called through the pointer (e.g. a vtable method another function also
                    # tail-jumps into), so it needs its own entry. Jumps into it from the other
                    # function then become tail calls, which is equivalent.
                    self.address_taken.add(t)
                    new.add(t)
                elif t not in covered:
                    fn = self._validate_candidate(t, covered, starts)
                    if fn is not None:
                        new.add(t)
                        for b in fn.blocks.values():
                            covered.update(range(b.start, b.end))
                            starts.update(self._insn_starts(b))
            if not new:
                return round_no
            self.entries |= new
            self.address_taken |= new
            self._fixpoint(max_rounds)
        return max_rounds

    def covered_bytes(self):
        covered, starts = set(), set()
        for fn in self.functions.values():
            for b in fn.blocks.values():
                covered.update(range(b.start, b.end))
                starts.update(self._insn_starts(b))
            for jt in fn.jump_tables:
                for i, t in enumerate(jt.targets):
                    if t is not None:
                        covered.update(range(jt.table + 4 * i, jt.table + 4 * i + 4))
                if jt.byte_table is not None:
                    covered.update(range(jt.byte_table, jt.byte_table + jt.byte_count))
        return covered, starts

    def _insn_starts(self, block):
        a = block.start
        while a < block.end:
            yield a
            a = self._cache[a].next_ip

    def _validate_candidate(self, t, covered, starts):
        """Decode a candidate entry and reject it if it looks like data rather than code."""
        fn = self._analyze_function(t)
        if fn.errors or fn.unresolved_jumps:
            return None
        for b in fn.blocks.values():
            if b.term == "into_invalid":
                return None
            for a in self._insn_starts(b):
                if a in starts:
                    continue                       # shares an instruction with known code
                ins = self._cache[a]
                if any(x in covered for x in range(a, ins.next_ip)):
                    return None                    # straddles known instructions
                if ins.mnemonic in DATA_SIGNATURE_MNEMONICS or ins.is_jmp_far or ins.is_call_far \
                        or ins.is_jmp_far_indirect or ins.is_call_far_indirect \
                        or self.pe.read(a, 2) == b"\0\0":
                    return None
        return fn

    def _fixpoint(self, max_rounds):
        """Analyse all functions from self.entries until entries and noreturn facts are stable."""
        for round_no in range(1, max_rounds + 1):
            self.functions = {}
            work = sorted(self.entries)
            while work:
                entry = work.pop()
                if entry in self.functions:
                    continue
                fn = self._analyze_function(entry)
                self.functions[entry] = fn
                for t in fn.calls:
                    if t not in self.entries and self.pe.is_code(t):
                        self.entries.add(t)
                        work.append(t)
            noreturn = self._compute_noreturn()
            stable = noreturn == self.noreturn
            self.noreturn = noreturn
            if stable:
                return round_no
        return max_rounds

    def _compute_noreturn(self):
        """A function never returns if every exit is a call to a noreturn target."""
        result = set()
        changed = True
        while changed:
            changed = False
            for e, fn in self.functions.items():
                if e in result or fn.has_return or fn.unresolved_jumps or fn.dynamic_tail_calls:
                    continue
                if fn.falls_into is not None and fn.falls_into not in result:
                    continue
                if all(self._target_noreturn(t, result) for t in fn.tail_calls.values()):
                    result.add(e)
                    changed = True
        return result

    def _target_noreturn(self, target, known):
        if isinstance(target, str):
            return target.split("!")[1] in NORETURN_IMPORTS
        return target in known

    def _import_at(self, mem):
        imp = self.pe.imports.get(mem)
        return f"{imp.dll}!{imp.name}" if imp else None

    def _call_returns(self, target):
        if isinstance(target, str):
            return target.split("!")[1] not in NORETURN_IMPORTS
        return target not in self.noreturn

    # -------------------------------------------------------------- one function

    def _analyze_function(self, entry):
        fn = Function(entry)
        leaders = {entry}
        seen = set()
        edges = {}          # instruction address -> successor block starts, for block terminators
        terms = {}          # instruction address -> terminator kind
        prev = {}           # fallthrough predecessor, used for jump table back-slicing
        work = [entry]

        def other_entry(t):
            return t != entry and t in self.entries

        while work:
            addr = work.pop()
            while addr not in seen:
                ins = self.insn(addr)
                if ins is None or ins.code == Code.INVALID:
                    fn.errors.append(addr)
                    break
                seen.add(addr)
                nxt = ins.next_ip
                fc = ins.flow_control
                self._collect_code_refs(fn, ins)

                if fc == FlowControl.CONDITIONAL_BRANCH:
                    t = ins.near_branch_target
                    edges[addr], terms[addr] = [t, nxt], "jcc"
                    if other_entry(t):
                        fn.tail_calls[addr] = t      # conditional tail call
                    else:
                        leaders.add(t)
                        work.append(t)
                        prev.setdefault(t, addr)     # lets switch back-slicing follow taken edges
                    if other_entry(nxt):
                        fn.falls_into = nxt
                        break
                    leaders.add(nxt)
                    prev[nxt] = addr
                    addr = nxt
                    continue

                if fc == FlowControl.NEXT or (fc == FlowControl.INTERRUPT and ins.mnemonic != Mnemonic.INT3):
                    if other_entry(nxt):
                        fn.falls_into = nxt
                        edges[addr], terms[addr] = [nxt], "fall_into_function"
                        break
                    prev[nxt] = addr
                    addr = nxt
                    continue

                if fc == FlowControl.UNCONDITIONAL_BRANCH:
                    t = ins.near_branch_target
                    if t != entry and t in self.entries:
                        fn.tail_calls[addr] = t
                        edges[addr], terms[addr] = [], "tail_call"
                    else:
                        leaders.add(t)
                        edges[addr], terms[addr] = [t], "jmp"
                        work.append(t)
                    break

                if fc in (FlowControl.CALL, FlowControl.INDIRECT_CALL):
                    target = None
                    if fc == FlowControl.CALL:
                        target = ins.near_branch_target
                        fn.calls.add(target)
                    else:
                        mem = self._absolute_mem(ins)
                        target = self._import_at(mem) if mem is not None else None
                        if target:
                            fn.import_calls[addr] = target
                        else:
                            fn.dynamic_calls.append(addr)
                    if target is not None and not self._call_returns(target):
                        edges[addr], terms[addr] = [], "call_noreturn"
                        break
                    if other_entry(nxt):
                        fn.falls_into = nxt
                        edges[addr], terms[addr] = [nxt], "fall_into_function"
                        break
                    prev[nxt] = addr
                    addr = nxt
                    continue

                if fc == FlowControl.INDIRECT_BRANCH:
                    mem = self._absolute_mem(ins)
                    imp = self._import_at(mem) if mem is not None else None
                    if imp:
                        fn.tail_calls[addr] = imp
                        edges[addr], terms[addr] = [], "tail_call"
                        break
                    if mem is not None:
                        fn.dynamic_tail_calls.append(addr)
                        edges[addr], terms[addr] = [], "dynamic_tail_call"
                        break
                    if ins.op0_kind == OpKind.MEMORY and ins.memory_base == Register.NONE \
                            and not self.pe.is_code(ins.memory_displacement & 0xFFFFFFFF):
                        # jmp [idx*4 + table in .data]: dispatch through a function-pointer
                        # table (MSVC switch tables always live in .text)
                        fn.dynamic_tail_calls.append(addr)
                        edges[addr], terms[addr] = [], "dynamic_tail_call"
                        break
                    jt = self._recover_jump_table(ins, prev)
                    if jt:
                        fn.jump_tables.append(jt)
                        targets = sorted(set(jt.targets) - {None})
                        leaders.update(targets)
                        work.extend(targets)
                        edges[addr], terms[addr] = targets, "switch"
                    else:
                        fn.unresolved_jumps.append(addr)
                        edges[addr], terms[addr] = [], "indirect_jmp"
                    break

                if fc == FlowControl.RETURN:
                    fn.has_return = True
                    fn.ret_pops.add(ins.immediate16 if ins.op_count else 0)
                    edges[addr], terms[addr] = [], "ret"
                    break

                # int3, ud2, and anything else that stops execution
                edges[addr], terms[addr] = [], "trap"
                break

        fn.blocks = self._build_blocks(leaders & seen, seen, edges, terms)
        return fn

    def _build_blocks(self, leaders, seen, edges, terms):
        blocks = {}
        for start in sorted(leaders):
            addr, n = start, 0
            while True:
                ins = self._cache[addr]
                n += 1
                if addr in terms:
                    blocks[start] = Block(start, ins.next_ip, n, edges.get(addr, []), terms[addr])
                    break
                nxt = ins.next_ip
                if nxt not in seen:
                    blocks[start] = Block(start, nxt, n, [], "into_invalid")
                    break
                if nxt in leaders:
                    blocks[start] = Block(start, nxt, n, [nxt], "fall")
                    break
                addr = nxt
        return blocks

    # ----------------------------------------------------------------- helpers

    @staticmethod
    def _absolute_mem(ins):
        """Return the address of a `[disp32]` memory operand with no base/index, else None."""
        if ins.op_count and ins.op0_kind == OpKind.MEMORY \
                and ins.memory_base == Register.NONE and ins.memory_index == Register.NONE:
            return ins.memory_displacement & 0xFFFFFFFF
        return None

    def _collect_code_refs(self, fn, ins):
        """Record imm32 operands (e.g. `push offset WndProc`) that point into code."""
        for i in range(ins.op_count):
            if ins.op_kind(i) in (OpKind.IMMEDIATE32, OpKind.IMMEDIATE8TO32):
                v = ins.immediate(i) & 0xFFFFFFFF
                if v > 0x10000 and self.pe.is_code(v):
                    fn.code_refs.add(v)

    def _const_reg(self, addr, reg, prev):
        """Find a constant loaded into reg shortly before addr: `mov reg, imm` or `push imm; pop reg`."""
        for _ in range(6):
            if addr is None:
                return None
            ins = self._cache[addr]
            if ins.op_count and ins.op0_kind == OpKind.REGISTER and ins.op0_register == reg:
                if ins.mnemonic == Mnemonic.MOV and ins.op1_kind in (OpKind.IMMEDIATE32, OpKind.IMMEDIATE8TO32):
                    return ins.immediate(1) & 0xFFFFFFFF
                if ins.mnemonic == Mnemonic.POP:
                    p = self._cache.get(prev.get(addr))
                    if p is not None and p.mnemonic == Mnemonic.PUSH \
                            and p.op0_kind in (OpKind.IMMEDIATE8TO32, OpKind.IMMEDIATE32):
                        return p.immediate(0) & 0xFFFFFFFF
                return None
            addr = prev.get(addr)
        return None

    def _recover_jump_table(self, jmp, prev):
        """Match the MSVC switch patterns:

            cmp  idx, N ; ja default ; jmp [idx*4 + table]
            cmp  idx, N ; ja default ; movzx idx2, byte [idx + bytes] ; jmp [idx2*4 + table]
        """
        if jmp.op0_kind == OpKind.MEMORY:
            if jmp.memory_base != Register.NONE or jmp.memory_index_scale != 4:
                return None
            idx, table = jmp.memory_index, jmp.memory_displacement & 0xFFFFFFFF
            addr = prev.get(jmp.ip)
        elif jmp.op0_kind == OpKind.REGISTER:
            # mov reg, [idx*4 + table] ; jmp reg
            addr = prev.get(jmp.ip)
            ld = self._cache.get(addr) if addr is not None else None
            if ld is None or ld.mnemonic != Mnemonic.MOV or ld.op0_kind != OpKind.REGISTER \
                    or ld.op0_register != jmp.op0_register or ld.op1_kind != OpKind.MEMORY \
                    or ld.memory_base != Register.NONE or ld.memory_index_scale != 4:
                return None
            idx, table = ld.memory_index, ld.memory_displacement & 0xFFFFFFFF
            addr = prev.get(addr)
        else:
            return None

        byte_table = None
        bound = None
        steps = 0
        came_from = jmp.ip
        guard = None        # (jcc mnemonic, reached via taken edge) guarding the jump
        while addr is not None and steps < 12:
            ins = self._cache[addr]
            steps += 1
            if ins.flow_control == FlowControl.CONDITIONAL_BRANCH and guard is None:
                guard = (ins.mnemonic, ins.near_branch_target == came_from)
            elif ins.mnemonic == Mnemonic.MOVZX and ins.op0_kind == OpKind.REGISTER \
                    and full32(ins.op0_register) == full32(idx) and ins.op1_kind == OpKind.MEMORY \
                    and ins.memory_index == Register.NONE and ins.memory_displacement and byte_table is None:
                byte_table = ins.memory_displacement & 0xFFFFFFFF
                idx = ins.memory_base
            elif ins.mnemonic == Mnemonic.CMP and ins.op0_kind == OpKind.REGISTER \
                    and full32(ins.op0_register) == full32(idx):
                if ins.op1_kind in (OpKind.IMMEDIATE8, OpKind.IMMEDIATE32, OpKind.IMMEDIATE8TO32):
                    bound = ins.immediate(1) & 0xFFFFFFFF
                elif ins.op1_kind == OpKind.REGISTER:
                    bound = self._const_reg(prev.get(addr), ins.op1_register, prev)
                if bound is None:
                    break
                # `idx < N` guards make N exclusive; `idx <= N` (the usual ja-default form) inclusive
                if guard in ((Mnemonic.JAE, False), (Mnemonic.JB, True)):
                    bound -= 1
                break
            elif ins.mnemonic == Mnemonic.AND and ins.op0_kind == OpKind.REGISTER \
                    and full32(ins.op0_register) == full32(idx) \
                    and ins.op1_kind in (OpKind.IMMEDIATE8, OpKind.IMMEDIATE32, OpKind.IMMEDIATE8TO32):
                bound = ins.immediate(1) & 0xFFFFFFFF
                break
            elif ins.op_count and ins.op0_kind == OpKind.REGISTER \
                    and full32(ins.op0_register) == full32(idx) \
                    and ins.mnemonic not in (Mnemonic.TEST, Mnemonic.CMP):
                break   # index rewritten before any bound check: give up on the bound
            came_from, addr = addr, prev.get(addr)

        bounded = bound is not None and bound < 4096
        if byte_table is not None:
            if not bounded:
                return None
            indices = self.pe.read(byte_table, bound + 1)
            count = max(indices) + 1
        elif bounded:
            count = bound + 1
        else:
            count = 0
            while count < 256 and self.pe.is_code(self.pe.u32(table + 4 * count)):
                count += 1
            if count == 0:
                return None

        if not self.pe.is_code(table):
            return None
        targets = [self.pe.u32(table + 4 * i) for i in range(count)]
        if bounded:
            # Entries the guard makes unreachable may hold garbage (e.g. MSVC memcpy's tables
            # overlap the preceding instruction at index 0); keep them as None.
            targets = [t if self.pe.is_code(t) else None for t in targets]
            if not any(targets):
                return None
        elif not all(self.pe.is_code(t) for t in targets):
            return None
        return JumpTable(jmp.ip, table, count, targets, byte_table,
                         (bound + 1) if byte_table is not None else 0, bounded)
