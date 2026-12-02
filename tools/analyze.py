"""Disassemble a PE32 executable and recover its control-flow graph.

Usage:
  python tools/analyze.py <exe> [--ghidra analysis/functions.csv] [--out analysis/cfg.json]
  python tools/analyze.py <exe> [--ghidra ...] --dump 0x401000     print one function
"""

import argparse
import csv
import json
import os
import sys
import time
from collections import Counter

sys.path.insert(0, os.path.dirname(__file__))

from iced_x86 import Formatter, FormatterSyntax  # noqa: E402

from recomp.cfg import Program  # noqa: E402
from recomp.pe import PEImage  # noqa: E402


def load_ghidra_entries(path):
    entries = set()
    with open(path) as f:
        for row in csv.DictReader(f):
            if not row["entry"].startswith("EXTERNAL"):
                entries.add(int(row["entry"], 16))
    return entries


def gaps(prog, covered):
    for sec in prog.text:
        start = None
        for a in range(sec.va, sec.va + sec.vsize + 1):
            inside = a < sec.va + sec.vsize and a not in covered
            if inside and start is None:
                start = a
            elif not inside and start is not None:
                yield start, a
                start = None


def classify_gap(pe, start, end):
    data = pe.read(start, end - start)
    if all(b == 0xCC for b in data):
        return "int3 padding"
    if all(b == 0x00 for b in data):
        return "zero"
    if all(b in (0x90, 0xCC) for b in data):
        return "nop/int3 padding"
    # MSVC alignment fillers: lea esi,[esi+0] / mov edi,edi / lea ecx,[ecx] ...
    if len(data) <= 15 and set(data) <= {0x8D, 0x49, 0x00, 0x64, 0x24, 0xA4, 0x9B, 0x90, 0x8B, 0xFF,
                                          0xC0, 0x74, 0x26, 0x36, 0x2E, 0x76, 0xBC, 0x27, 0xCC}:
        return "alignment filler"
    return "unknown"


def data_code_pointers(pe):
    """Dwords in non-executable sections that point into executable code. With a relocation
    table (DLLs) only relocated dwords count - exactly the real pointers, no float lookalikes."""
    found = {}
    if pe.relocations:
        for a in pe.relocations:
            sec = pe.section_of(a)
            if sec and not sec.executable and pe.is_code(pe.u32(a)):
                found.setdefault(pe.u32(a), []).append(a)
        return found
    for sec in pe.sections:
        if sec.executable:
            continue
        n = min(sec.vsize, sec.raw_size) if sec.vsize else sec.raw_size
        for a in range(sec.va, sec.va + n - 3, 4):
            v = pe.u32(a)
            if pe.is_code(v):
                found.setdefault(v, []).append(a)
    return found


def to_json(prog):
    out = {
        "image_base": prog.pe.base,
        "entry": prog.pe.entry,
        "noreturn": sorted(prog.noreturn),
        "address_taken": sorted(prog.address_taken),
        "functions": {},
    }
    for e, fn in sorted(prog.functions.items()):
        out["functions"][f"{e:#x}"] = {
            "blocks": [
                {"start": b.start, "end": b.end, "insns": b.insns, "succs": b.succs, "term": b.term}
                for b in sorted(fn.blocks.values(), key=lambda b: b.start)
            ],
            "calls": sorted(fn.calls),
            "import_calls": {f"{k:#x}": v for k, v in sorted(fn.import_calls.items())},
            "dynamic_calls": sorted(fn.dynamic_calls),
            "tail_calls": {f"{k:#x}": v for k, v in sorted(fn.tail_calls.items())},
            "jump_tables": [
                {"jump": j.jump, "table": j.table, "count": j.count, "targets": j.targets,
                 "byte_table": j.byte_table, "byte_count": j.byte_count, "bounded": j.bounded}
                for j in fn.jump_tables
            ],
            "unresolved_jumps": fn.unresolved_jumps,
            "dynamic_tail_calls": fn.dynamic_tail_calls,
            "code_refs": sorted(fn.code_refs),
            "ret_pops": sorted(fn.ret_pops),
            "returns": fn.has_return,
            "falls_into": fn.falls_into,
            "errors": fn.errors,
        }
    return out


def dump(prog, entry):
    fn = prog.functions.get(entry)
    if fn is None:
        sys.exit(f"no function at {entry:#x}")
    fmt = Formatter(FormatterSyntax.MASM)
    fmt.first_operand_char_index = 10
    tag = " [noreturn]" if entry in prog.noreturn else ""
    print(f"function {entry:#x}{tag}  blocks={len(fn.blocks)} ret_pops={sorted(fn.ret_pops)}")
    for b in sorted(fn.blocks.values(), key=lambda b: b.start):
        print(f"\n  block {b.start:#x}  -> {b.term} {[hex(s) for s in b.succs]}")
        a = b.start
        while a < b.end:
            ins = prog.insn(a)
            note = ""
            if a in fn.import_calls:
                note = f"   ; {fn.import_calls[a]}"
            elif a in fn.tail_calls:
                t = fn.tail_calls[a]
                note = f"   ; tail -> {t if isinstance(t, str) else hex(t)}"
            print(f"    {a:08x}  {prog.pe.read(a, ins.len).hex():<16} {fmt.format(ins)}{note}")
            a = ins.next_ip


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("exe")
    ap.add_argument("--ghidra", help="Ghidra functions.csv to use as extra seeds")
    ap.add_argument("--seeds", default="analysis_seeds.txt",
                    help="file of extra function entries (hex, one per line, # comments), e.g. targets "
                         "the runtime reported as 'indirect call to unknown code address'")
    ap.add_argument("--out", default="analysis/cfg.json")
    ap.add_argument("--dump", help="print the disassembly of one function and exit")
    args = ap.parse_args()

    pe = PEImage(args.exe)
    prog = Program(pe)
    ghidra = load_ghidra_entries(args.ghidra) if args.ghidra else set()

    ptrs = data_code_pointers(pe)
    t0 = time.time()
    seeds = set()
    if os.path.exists(args.seeds):
        with open(args.seeds) as f:
            seeds = {int(line.split("#")[0], 16) for line in f if line.split("#")[0].strip()}
    seeds |= set(pe.exports.values())
    rounds = prog.analyze({pe.entry} | ghidra | seeds, data_pointers=ptrs)
    elapsed = time.time() - t0

    if args.dump:
        dump(prog, int(args.dump, 16))
        return

    os.makedirs(os.path.dirname(args.out) or ".", exist_ok=True)
    with open(args.out, "w") as f:
        json.dump(to_json(prog), f)

    fns = prog.functions.values()
    blocks = sum(len(fn.blocks) for fn in fns)
    insns = sum(b.insns for fn in fns for b in fn.blocks.values())
    text_size = sum(s.vsize for s in prog.text)
    covered, _ = prog.covered_bytes()
    terms = Counter(b.term for fn in fns for b in fn.blocks.values())

    print(f"analysed in {elapsed:.1f}s, {rounds} pointer-discovery round(s)")
    print(f"functions      {len(prog.functions)}  (ghidra {len(ghidra)}, new {len(set(prog.functions) - ghidra)})")
    print(f"noreturn       {len(prog.noreturn)}")
    print(f"address-taken  {len(prog.address_taken)}  "
          f"({len(prog.address_taken - set(prog.functions))} are block starts, not entries)")
    print(f"blocks         {blocks}")
    print(f"instructions   {insns}")
    print(f"coverage       {len(covered)}/{text_size} bytes of code sections ({100 * len(covered) / text_size:.2f}%)")
    print(f"block ends     {dict(terms.most_common())}")

    jts = [j for fn in fns for j in fn.jump_tables]
    print(f"jump tables    {len(jts)}  (two-level {sum(j.byte_table is not None for j in jts)}, "
          f"guessed size {sum(not j.bounded for j in jts)})")
    print(f"import calls   {sum(len(fn.import_calls) for fn in fns)}")
    print(f"dynamic calls  {sum(len(fn.dynamic_calls) for fn in fns)}  (through registers/memory)")
    print(f"dyn tail calls {sum(len(fn.dynamic_tail_calls) for fn in fns)}  (jmp [global] thunks)")
    unresolved = [(fn.entry, a) for fn in fns for a in fn.unresolved_jumps]
    print(f"unresolved jmp {len(unresolved)}")
    for e, a in unresolved[:10]:
        print(f"    {a:#x} in {e:#x}: {Formatter(FormatterSyntax.MASM).format(prog.insn(a))}")
    errors = [(fn.entry, a) for fn in fns for a in fn.errors]
    print(f"decode errors  {len(errors)}")
    for e, a in errors[:10]:
        print(f"    {a:#x} in {e:#x}")
    falls = [fn for fn in fns if fn.falls_into is not None]
    print(f"fall-through into another function: {len(falls)}")
    for fn in falls[:5]:
        print(f"    {fn.entry:#x} -> {fn.falls_into:#x}")

    gap_kinds = Counter()
    unknown = []
    for s, e in gaps(prog, covered):
        kind = classify_gap(pe, s, e)
        gap_kinds[kind] += e - s
        if kind == "unknown":
            unknown.append((s, e))
    print(f"gap bytes      {dict(gap_kinds)}")

    entries = set(prog.functions)
    at_entry = {v for v in ptrs if v in entries}
    at_block = {v for v in ptrs if v not in entries and any(v in fn.blocks for fn in fns)}
    in_gap = {v for v in ptrs if v not in covered}
    print(f"data -> code pointers: {len(ptrs)} distinct targets; {len(at_entry)} function entries, "
          f"{len(at_block)} block starts (e.g. SEH handlers), {len(in_gap)} into undiscovered bytes")
    code_refs = {v for fn in fns for v in fn.code_refs}
    print(f"code -> code imm32 refs: {len(code_refs)} distinct; "
          f"{len(code_refs - entries - {b for fn in fns for b in fn.blocks})} not at a known entry/block")

    print(f"\nunknown gaps: {len(unknown)} ({sum(e - s for s, e in unknown)} bytes); largest:")
    for s, e in sorted(unknown, key=lambda g: g[0] - g[1])[:12]:
        mark = " <- pointed to from data" if s in ptrs else ""
        print(f"    {s:#x}..{e:#x} ({e - s} bytes){mark}")


if __name__ == "__main__":
    main()
