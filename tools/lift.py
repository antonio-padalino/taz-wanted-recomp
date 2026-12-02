"""Generate C sources from analysis/cfg.json.

Usage:
  python tools/lift.py <exe> [--cfg analysis/cfg.json] [--out gen] [--runtime runtime]
                       [--all | --root ADDR ... --table START:END ... --stop ADDR ...]

Without --all, only functions reachable from the roots (the entry point, plus every function
pointer in the given tables) are lifted, never descending into --stop functions. All other
known functions become stubs that report themselves when called.
"""

import argparse
import glob
import json
import os
import re
import sys
from collections import Counter

sys.path.insert(0, os.path.dirname(__file__))

from recomp.cfg import Program  # noqa: E402
from recomp.lift import FunctionLifter, fname  # noqa: E402
from recomp.pe import PEImage  # noqa: E402

FUNCS_PER_FILE = 150


def c_ident(s):
    return re.sub(r"\W", "_", s)


def import_key(dll, name):
    return f"imp_{c_ident(dll.upper().removesuffix('.DLL'))}_{c_ident(name)}"


def implemented_imports(runtime_dir):
    found = set()
    for path in glob.glob(os.path.join(runtime_dir, "*.c")):
        with open(path) as f:
            for dll, name in re.findall(r"^IMPORT\(\s*(\w+)\s*,\s*(\w+)\s*\)", f.read(), re.M):
                found.add(f"imp_{dll}_{name}")
    return found


def overridden_functions(runtime_dir):
    found = set()
    for path in glob.glob(os.path.join(runtime_dir, "*.c")):
        with open(path) as f:
            found |= {int(a, 16) for a in re.findall(r"^OVERRIDE\(\s*([0-9A-Fa-f]{8})\s*\)", f.read(), re.M)}
    return found


def wrapped_functions(runtime_dir):
    """WRAP(address) at line start in a runtime file: the function is still lifted, but as
    lifted_XXXXXXXX; the runtime's f_XXXXXXXX wraps it (code before and after the original)."""
    found = set()
    for path in glob.glob(os.path.join(runtime_dir, "*.c")):
        with open(path) as f:
            found |= {int(a, 16) for a in re.findall(r"^WRAP\(\s*([0-9A-Fa-f]{8})\s*\)", f.read(), re.M)}
    return found


def reachable(funcs, roots, stops):
    seen, work = set(), [r for r in roots if r in funcs]
    while work:
        e = work.pop()
        if e in seen or e in stops:
            continue
        seen.add(e)
        f = funcs[e]
        nxt = list(f["calls"]) + [v for v in f["tail_calls"].values() if isinstance(v, int)]
        nxt += [r for r in f["code_refs"] if r in funcs]
        if f["falls_into"] is not None:
            nxt.append(f["falls_into"])
        work.extend(n for n in nxt if n in funcs and n not in seen)
    return seen


def c_str(s):
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("exe")
    ap.add_argument("--cfg", default="analysis/cfg.json")
    ap.add_argument("--module", action="append", default=[],
                    help="additional module to lift, as PATH:CFG (e.g. a DLL the exe imports)")
    ap.add_argument("--out", default="gen")
    ap.add_argument("--runtime", default="runtime")
    ap.add_argument("--all", action="store_true")
    ap.add_argument("--root", action="append", default=[])
    ap.add_argument("--table", action="append", default=[])
    ap.add_argument("--stop", action="append", default=[])
    args = ap.parse_args()

    # modules: the exe first, then DLLs (path, cfg); each lifted with its own decoder
    specs = [(args.exe, args.cfg)] + [tuple(m.rsplit(":", 1)) for m in args.module]
    modules = []
    for path, cfg_path in specs:
        pe = PEImage(path)
        with open(cfg_path) as f:
            funcs = {int(k, 16): v for k, v in json.load(f)["functions"].items()}
        modules.append({"path": path, "name": os.path.basename(path), "pe": pe, "prog": Program(pe),
                        "funcs": funcs})
    for a in modules:
        for b in modules:
            if a is not b and a["pe"].base < b["pe"].base + b["pe"].size_of_image                     and b["pe"].base < a["pe"].base + a["pe"].size_of_image:
                sys.exit(f"{a['name']} and {b['name']} overlap; relocation is not supported")

    known = set().union(*(set(m["funcs"]) for m in modules))
    main_mod = modules[0]
    stops = {int(s, 16) for s in args.stop}
    lift_sets = []
    for n, m in enumerate(modules):
        if args.all or n > 0:
            lift_sets.append(set(m["funcs"]) - stops)
        else:
            pe = m["pe"]
            roots = {pe.entry} | {int(r, 16) for r in args.root}
            for t in args.table:
                start, end = (int(x, 16) for x in t.split(":"))
                roots |= {pe.u32(a) for a in range(start, end, 4) if pe.u32(a)}
            lift_sets.append(reachable(m["funcs"], roots, stops))
    overrides = overridden_functions(args.runtime) & known
    lift_sets = [ls - overrides for ls in lift_sets]
    lift_set = set().union(*lift_sets)
    wraps = wrapped_functions(args.runtime) & lift_set

    # imports of all modules, indexed in one table; imports served by another lifted module's
    # export are "internal": the IAT holds the export address and calls become direct calls
    exports = {}
    for m in modules:
        for name, addr in m["pe"].exports.items():
            exports[(m["name"].lower(), name)] = addr
    imports = []
    for m in modules:
        imports += sorted(m["pe"].imports.values(), key=lambda i: i.iat_va)
    import_index = {imp.iat_va: n for n, imp in enumerate(imports)}
    internal = {imp.iat_va: exports[(imp.dll.lower(), imp.name)] for imp in imports
                if (imp.dll.lower(), imp.name) in exports}
    have = implemented_imports(args.runtime)

    os.makedirs(args.out, exist_ok=True)
    for old in glob.glob(os.path.join(args.out, "*.c")) + glob.glob(os.path.join(args.out, "*.h")):
        os.remove(old)

    with open(os.path.join(args.out, "funcs.h"), "w") as f:
        f.write("#pragma once\n#include \"recomp.h\"\n\n")
        for e in sorted(known):
            f.write(f"void {fname(e)}(Ctx *c);\n")
        for e in sorted(wraps):
            f.write(f"void lifted_{e:08X}(Ctx *c);\n")

    unsupported = Counter()
    for n, m in enumerate(modules):
        lifted = sorted(lift_sets[n])
        tag = "" if n == 0 else f"m{n}_"
        for k in range(0, len(lifted), FUNCS_PER_FILE):
            with open(os.path.join(args.out, f"lifted_{tag}{k // FUNCS_PER_FILE:03d}.c"), "w") as f:
                f.write("#include \"funcs.h\"\n\n")
                for e in lifted[k:k + FUNCS_PER_FILE]:
                    fl = FunctionLifter(m["prog"], m["funcs"][e], e, import_index, known, internal)
                    code = fl.lift()
                    if e in wraps:
                        code = code.replace(f"void {fname(e)}(Ctx *c) {{", f"void lifted_{e:08X}(Ctx *c) {{", 1)
                    f.write(code + "\n\n")
                    unsupported += fl.unsupported

    with open(os.path.join(args.out, "stubs.c"), "w") as f:
        f.write("#include \"funcs.h\"\n\n")
        for e in sorted(known - lift_set - overrides):
            f.write(f"void {fname(e)}(Ctx *c) {{ missing_function(c, 0x{e:X}u); }}\n")

    with open(os.path.join(args.out, "dispatch.c"), "w") as f:
        f.write("#include \"funcs.h\"\n#include \"runtime.h\"\n\n")
        f.write("const FuncEntry FUNCS[] = {\n")
        for e in sorted(known):
            f.write(f"    {{0x{e:X}u, {fname(e)}}},\n")
        f.write("};\n")
        f.write(f"const uint32_t NUM_FUNCS = {len(known)};\n")

    keys = [import_key(i.dll, i.name) for i in imports]
    with open(os.path.join(args.out, "imports.c"), "w") as f:
        f.write("#include \"funcs.h\"\n#include \"runtime.h\"\n\n")
        for k in sorted(set(keys) & have):
            f.write(f"void {k}(Ctx *c);\n")
        f.write("\nconst ImportEntry IMPORTS[] = {\n")
        for imp, k in zip(imports, keys):
            if imp.iat_va in internal:
                t = internal[imp.iat_va]
                impl, target = fname(t), f"0x{t:X}u"
            else:
                impl, target = (k if k in have else "0"), "0"
            f.write(f"    {{0x{imp.iat_va:X}u, \"{imp.dll}\", \"{imp.name}\", {impl}, {target}}},\n")
        f.write("};\n")
        f.write(f"const uint32_t NUM_IMPORTS = {len(imports)};\n")

    with open(os.path.join(args.out, "modules.c"), "w") as f:
        f.write("#include \"funcs.h\"\n#include \"runtime.h\"\n\n")
        for n, m in enumerate(modules):
            ex = sorted(m["pe"].exports.items())
            f.write(f"static const ExportEntry EXPORTS_{n}[] = {{\n")
            f.write("".join(f"    {{{c_str(name)}, 0x{addr:X}u}},\n" for name, addr in ex) or "    {0, 0},\n")
            f.write("};\n")
        f.write("\nconst ModuleInfo MODULES[] = {\n")
        for n, m in enumerate(modules):
            pe = m["pe"]
            is_dll = int(n > 0)
            entry_fn = fname(pe.entry) if pe.entry in known else "0"
            f.write(f"    {{{c_str(m['name'])}, 0x{pe.base:X}u, 0x{pe.size_of_image:X}u, 0x{pe.timestamp:X}u, "
                    f"0x{pe.entry:X}u, {entry_fn}, {is_dll}, EXPORTS_{n}, {len(pe.exports)}}},\n")
        f.write("};\n")
        f.write(f"const uint32_t NUM_MODULES = {len(modules)};\n")

    for n, m in enumerate(modules):
        insns = sum(b["insns"] for e in lift_sets[n] for b in m["funcs"][e]["blocks"])
        print(f"{m['name']}: lifted {len(lift_sets[n])} functions ({insns} instructions)")
    print(f"{len(wraps)} wrapped functions")
    print(f"{len(overrides)} native overrides, {len(known - lift_set - overrides)} stubs")
    print(f"imports: {len(imports)} total, {len(internal)} between lifted modules, "
          f"{len(set(keys) & have)} implemented by the runtime")
    if unsupported:
        print(f"unsupported instructions ({sum(unsupported.values())}): {dict(unsupported.most_common())}")
    else:
        print("unsupported instructions: none")


if __name__ == "__main__":
    main()
