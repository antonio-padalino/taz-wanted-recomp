"""Find instructions referencing an address (immediate or memory displacement).

Usage: python tools/xref.py <exe> 0x6414E4 [0x... ...] [--cfg analysis/cfg.json]
"""

import argparse
import json
import os
import sys

sys.path.insert(0, os.path.dirname(__file__))

from iced_x86 import Formatter, FormatterSyntax, OpKind  # noqa: E402

from recomp.cfg import Program  # noqa: E402
from recomp.pe import PEImage  # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("exe")
    ap.add_argument("addrs", nargs="+")
    ap.add_argument("--cfg", default="analysis/cfg.json")
    args = ap.parse_args()
    targets = {int(a, 16) for a in args.addrs}

    prog = Program(PEImage(args.exe))
    with open(args.cfg) as f:
        funcs = json.load(f)["functions"]
    fmt = Formatter(FormatterSyntax.MASM)
    seen = set()
    for entry, fn in funcs.items():
        for b in fn["blocks"]:
            a = b["start"]
            while a < b["end"]:
                ins = prog.insn(a)
                vals = set()
                for i in range(ins.op_count):
                    k = ins.op_kind(i)
                    if k in (OpKind.IMMEDIATE32, OpKind.IMMEDIATE8TO32):
                        vals.add(ins.immediate(i) & 0xFFFFFFFF)
                    elif k == OpKind.MEMORY:
                        vals.add(ins.memory_displacement & 0xFFFFFFFF)
                    elif k == OpKind.NEAR_BRANCH32:
                        vals.add(ins.near_branch_target)
                hit = vals & targets
                if hit and a not in seen:
                    seen.add(a)
                    print(f"{a:08X}  in {entry:>9}  {fmt.format(ins)}")
                a = ins.next_ip


if __name__ == "__main__":
    main()
