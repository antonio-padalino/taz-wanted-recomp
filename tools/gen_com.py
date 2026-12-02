"""Generate COM method thunks (guest -> host) from MinGW headers.

Every method of every listed interface gets a thunk that reads its guest arguments, translates
them and calls the host object. Parameter types are resolved through the header's typedefs
(`LPDIRECTSOUND` -> IDirectSound*, `LPDWORD` -> DWORD*, `D3DVALUE` -> float) and classified:

  scalar / enum / HWND / HANDLE   passed through (32-bit values)
  float                            reinterpreted from the 32-bit stack slot
  T * (non-interface)              RAM + address: only for structs without pointers, whose 32-
                                   and 64-bit layouts match (D3DMATRIX, RECT, DSBCAPS, ...)
  interface *                      unwrapped to the host object
  interface **                     host result wrapped into a guest object

Structs that contain pointers (POINTER_STRUCTS) and anything else unclassifiable must be in the
API's MANUAL table, implemented by hand in runtime/<api>.c - otherwise generation fails.

Usage: python tools/gen_com.py d3d8|dsound|all
"""

import argparse
import re

INCLUDE = "C:/msys64/ucrt64/include"

APIS = {
    "d3d8": {
        "header": f"{INCLUDE}/d3d8.h",
        "shim_header": "d3d8_shim.h",
        "out": "runtime/d3d8_thunks.c",
        "gen_header": "runtime/d3d8_gen.h",
        "register": "d3d8_register_types",
        "trace": "d3d8_trace",
        "strip": "IDirect3D",          # trace names: IDirect3DDevice8 -> Device8
        "interfaces": None,           # all interfaces in the header
        "manual": {
            "*.QueryInterface": "com_QueryInterface",
            "*.AddRef": "com_AddRef",
            "*.Release": "com_Release",
            "*.GetContainer": "d3d8_GetContainer",
            "IDirect3D8.RegisterSoftwareDevice": "d3d8_NotImplemented1",
            "IDirect3D8.CreateDevice": "d3d8_CreateDevice",
            "IDirect3DDevice8.Reset": "d3d8_Reset",
            "IDirect3DDevice8.Present": "d3d8_Present",
            "IDirect3DDevice8.SetRenderState": "d3d8_SetRenderState",
            "IDirect3DDevice8.SetTransform": "d3d8_SetTransform",
            "IDirect3DDevice8.GetTransform": "d3d8_GetTransform",
            "IDirect3DDevice8.SetTextureStageState": "d3d8_SetTextureStageState",
            "IDirect3DDevice8.SetTexture": "d3d8_SetTexture",
            "IDirect3DDevice8.SetVertexShader": "d3d8_SetVertexShader",
            "IDirect3DDevice8.SetStreamSource": "d3d8_SetStreamSource",
            "IDirect3DDevice8.SetIndices": "d3d8_SetIndices",
            "IDirect3DDevice8.DrawPrimitive": "d3d8_DrawPrimitive",
            "IDirect3DDevice8.DrawIndexedPrimitive": "d3d8_DrawIndexedPrimitive",
            "IDirect3DDevice8.DrawPrimitiveUP": "d3d8_DrawPrimitiveUP",
            "IDirect3DDevice8.DrawIndexedPrimitiveUP": "d3d8_DrawIndexedPrimitiveUP",
            "IDirect3DDevice8.CreateAdditionalSwapChain": "d3d8_CreateAdditionalSwapChain",
            "IDirect3DVertexBuffer8.Lock": "d3d8_Buffer_Lock",
            "IDirect3DVertexBuffer8.Unlock": "d3d8_Buffer_Unlock",
            "IDirect3DIndexBuffer8.Lock": "d3d8_Buffer_Lock",
            "IDirect3DIndexBuffer8.Unlock": "d3d8_Buffer_Unlock",
            "IDirect3DSurface8.LockRect": "d3d8_Surface_LockRect",
            "IDirect3DSurface8.UnlockRect": "d3d8_Surface_UnlockRect",
            "IDirect3DTexture8.LockRect": "d3d8_Texture_LockRect",
            "IDirect3DTexture8.UnlockRect": "d3d8_Texture_UnlockRect",
            "IDirect3DCubeTexture8.LockRect": "d3d8_Cube_LockRect",
            "IDirect3DCubeTexture8.UnlockRect": "d3d8_Cube_UnlockRect",
            "IDirect3DVolume8.LockBox": "d3d8_LockBox",
            "IDirect3DVolume8.UnlockBox": "d3d8_UnlockBox",
            "IDirect3DVolumeTexture8.LockBox": "d3d8_LockBox",
            "IDirect3DVolumeTexture8.UnlockBox": "d3d8_UnlockBox",
        },
    },
    "dsound": {
        "header": f"{INCLUDE}/dsound.h",
        "shim_header": "dsound_shim.h",
        "out": "runtime/dsound_thunks.c",
        "gen_header": "runtime/dsound_gen.h",
        "register": "dsound_register_types",
        "trace": "dsound_trace",
        "strip": "IDirectSound",       # IDirectSoundBuffer8 -> Buffer8
        "interfaces": ["IDirectSound", "IDirectSound8", "IDirectSoundBuffer", "IDirectSoundBuffer8",
                       "IDirectSoundNotify", "IDirectSound3DListener", "IDirectSound3DBuffer"],
        "manual": {
            "*.QueryInterface": "com_QueryInterface",
            "*.AddRef": "com_AddRef",
            "*.Release": "com_Release",
            "*.CreateSoundBuffer": "ds_CreateSoundBuffer",
            "*.Lock": "ds_Buffer_Lock",
            "*.Unlock": "ds_Buffer_Unlock",
            "IDirectSound.Initialize": "ds_Initialize",
            "IDirectSound8.Initialize": "ds_Initialize",
            "IDirectSoundBuffer.Initialize": "ds_Buffer_Initialize",
            "IDirectSoundBuffer8.Initialize": "ds_Buffer_Initialize",
            "IDirectSoundBuffer8.SetFX": "ds_Unsupported3",
            "IDirectSoundBuffer8.GetObjectInPath": "ds_GetObjectInPath",
            "IDirectSoundNotify.SetNotificationPositions": "ds_SetNotificationPositions",
        },
        # Native DirectSound returns the same pointer for IDirectSoundBuffer and ...Buffer8 (and
        # IDirectSound/8), and wrappers are keyed by host pointer: give the older interface the
        # newer, prefix-compatible vtable so either wrapper serves both.
        "aliases": {"IDirectSound": "IDirectSound8", "IDirectSoundBuffer": "IDirectSoundBuffer8"},
    },
}

# structs with pointer members: their 32-bit layout differs, so methods taking them need MANUAL
POINTER_STRUCTS = {"D3DPRESENT_PARAMETERS", "D3DLOCKED_RECT", "D3DLOCKED_BOX", "DSBUFFERDESC",
                   "DSEFFECTDESC", "DSBPOSITIONNOTIFY"}

U32_RETURNS = {"HRESULT", "ULONG", "UINT", "DWORD", "WINBOOL", "BOOL", "D3DPOOL", "D3DRESOURCETYPE"}

METHOD_RE = re.compile(
    r"STDMETHOD(?:_\(\s*([^,]+?)\s*,\s*(\w+)\s*\)|\(\s*(\w+)\s*\))\s*\(\s*THIS_?\s*(.*?)\)\s*PURE;", re.S)
IFACE_RE = re.compile(r'DECLARE_INTERFACE_(?:IID_)?\((\w+),\s*(\w+)(?:,\s*"([0-9a-fA-F-]+)")?\)')
GUID_RE = re.compile(r"DEFINE_GUID\(\s*IID_(\w+)\s*,\s*([^)]*)\)")
IFACE_TYPEDEF_RE = re.compile(r"typedef\s+struct\s+(\w+)\s*\*\s*(\w+)\s*(?:,\s*\*\*\s*(\w+))?\s*;")
FLOAT_TYPEDEF_RE = re.compile(r"typedef\s+float\s+(\w+)\s*(?:,\s*\*\s*(\w+))?\s*;")


def parse(header):
    text = open(header).read()
    guids = {}
    for name, args in GUID_RE.findall(text):
        v = [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", args)]
        guids[name] = "{0x%08X, 0x%04X, 0x%04X, {%s}}" % (v[0], v[1], v[2], ", ".join("0x%02X" % b for b in v[3:]))
    typedefs = {}
    for iface, lp, lplp in IFACE_TYPEDEF_RE.findall(text):
        typedefs[lp] = (iface, 1)
        if lplp:
            typedefs[lplp] = (iface, 2)
    floats = set()
    for name, ptr in FLOAT_TYPEDEF_RE.findall(text):
        floats.add(name)
        if ptr:
            typedefs[ptr] = ("float", 1)
    ifaces = []
    matches = list(IFACE_RE.finditer(text))
    for n, m in enumerate(matches):
        end = matches[n + 1].start() if n + 1 < len(matches) else len(text)
        body = text[m.end():end]
        body = body[:body.index("};")] if "};" in body else body
        methods = []
        for mm in METHOD_RE.finditer(body):
            ret = (mm.group(1) or "HRESULT").strip()
            name = mm.group(2) or mm.group(3)
            params = [" ".join(p.split()) for p in mm.group(4).split(",") if p.strip()]
            methods.append((ret, name, params))
        guid = guid_init(m.group(3)) if m.group(3) else guids.get(m.group(1))
        ifaces.append((m.group(1), guid, methods))
    return ifaces, typedefs, floats


def guid_init(s):
    p = s.split("-")
    tail = p[3] + p[4]
    return "{0x%s, 0x%s, 0x%s, {%s}}" % (p[0], p[1], p[2], ", ".join("0x" + tail[i:i + 2] for i in range(0, 16, 2)))


def resolve(p, typedefs, floats):
    """-> (name, base type, pointer depth, C type spelling)"""
    toks = p.replace("*", " * ").split()
    name = toks[-1]
    type_toks = toks[:-1]
    stars = type_toks.count("*")
    words = [t for t in type_toks if t not in ("const", "CONST", "struct", "*")]
    base = " ".join(words)
    const = any(t in ("const", "CONST") for t in type_toks)
    if base in typedefs:                                   # LPDIRECTSOUND, LPD3DVALUE
        base, extra = typedefs[base]
        stars += extra
    elif base in ("LPVOID", "LPCVOID"):
        base, stars, const = "void", stars + 1, base == "LPCVOID"
    elif base in ("LPCGUID", "LPGUID"):
        base, stars, const = "GUID", stars + 1, base == "LPCGUID"
    elif re.fullmatch(r"LPC[A-Z0-9_]+", base) and base not in ("LPCSTR",):
        base, stars, const = base[3:], stars + 1, True
    elif re.fullmatch(r"LP[A-Z0-9_]+", base) and base not in ("LPSTR", "LPCSTR"):
        base, stars = base[2:], stars + 1
    if base in floats:
        base = "float"
    ctype = ("const " if const else "") + base + " " + "*" * stars
    return name, base, stars, ctype.strip()


def gen_thunk(api, iface, ret, name, params, typedefs, floats, ifaces):
    fn = f"m_{iface}_{name}"
    pre, args, post = [], [], []
    for i, p in enumerate(params, start=1):
        pname, base, stars, ctype = resolve(p, typedefs, floats)
        a = f"ARG({i})"
        is_iface = base in ifaces or base == "IUnknown"
        if base in POINTER_STRUCTS:
            raise SystemExit(f"{iface}::{name} takes {base}, which contains pointers - add it to MANUAL")
        if stars == 0:
            if base == "float":
                args.append(f"u2f({a})")
            elif base in ("REFIID", "REFGUID"):
                args.append(f"(const GUID *)GP({i})")
            elif base in ("HWND", "HANDLE"):
                args.append(f"({base})(uintptr_t){a}")
            else:
                args.append(f"({base}){a}")
        elif stars == 1 and base == "IUnknown":
            args.append("NULL")                            # aggregation is not supported
        elif stars == 1 and is_iface:
            args.append(f"({base} *)com_host(c, {a})")
        elif stars == 1:
            args.append(f"({ctype})GP({i})")
        elif stars == 2 and is_iface:
            pre.append(f"{base} *out{i} = NULL;")
            args.append(f"&out{i}")
            post.append(f"if ({a}) M32({a}) = com_wrap(out{i}, T_{base});")
        else:
            raise SystemExit(f"cannot translate {iface}::{name} parameter '{p}' - add it to MANUAL")
    call = f"self->lpVtbl->{name}(self{''.join(', ' + x for x in args)})"
    lines = [f"static void {fn}(Ctx *c) {{", f"    {iface} *self = ({iface} *)com_host(c, ARG(0));"]
    lines += [f"    {x}" for x in pre]
    if ret == "void":
        lines.append(f"    {call};")
        result = "0"
    else:
        lines.append(f"    {ret} r = {call};")
        if ret not in U32_RETURNS and ret != "HMONITOR":
            raise SystemExit(f"unexpected return type {ret} in {iface}::{name}")
        result = "(uint32_t)(uintptr_t)r" if ret == "HMONITOR" else "(uint32_t)r"
    short = iface[len(api["strip"]):] if iface.startswith(api["strip"]) else iface
    lines.append(f'    {api["trace"]}(c, "{short}::{name}", {"r" if ret == "HRESULT" else "0"});')
    lines += [f"    {x}" for x in post]
    lines += [f"    RETURN_STDCALL({len(params) + 1}, {result});", "}"]
    return fn, "\n".join(lines)


def generate(key):
    api = APIS[key]
    parsed, typedefs, floats = parse(api["header"])
    wanted = api["interfaces"]
    if wanted:
        by_name = {i[0]: i for i in parsed}
        parsed = [by_name[w] for w in wanted]
    names = {i[0] for i in parsed}

    out = [f"/* Generated by tools/gen_com.py from MinGW's {api['header'].split('/')[-1]} - do not edit. */",
           f'#include "{api["shim_header"]}"', ""]
    manual_used, tables, total = set(), [], 0
    for iface, guid, methods in parsed:
        out.append(f"/* ---- {iface} ({len(methods)} methods) */")
        out.append(f"static const GUID IIDX_{iface} = {guid};")
        entries = []
        for ret, name, params in methods:
            manual = api["manual"].get(f"{iface}.{name}") or api["manual"].get(f"*.{name}")
            if manual:
                entries.append(manual)
                manual_used.add(manual)
                continue
            fn, code = gen_thunk(api, iface, ret, name, params, typedefs, floats, names)
            out.append(code)
            entries.append(fn)
        total += len(methods)
        tables.append((iface, entries))
        out.append("")

    out.append("/* ---- vtables */")
    for iface, entries in tables:
        out.append(f"int T_{iface};")
        out.append(f"static const GuestFn VT_{iface}[] = {{")
        out += [f"    {e}," for e in entries]
        out.append("};")
    out.append("")
    out.append(f"void {api['register']}(void) {{")
    aliases = api.get("aliases", {})
    sizes = {iface: len(entries) for iface, entries in tables}
    for iface, entries in tables:
        vt = aliases.get(iface, iface)
        out.append(f'    T_{iface} = com_register_type("{iface}", &IIDX_{iface}, {sizes[vt]}, VT_{vt});')
    out.append("}")

    hdr = [f"extern int T_{iface};" for iface, _ in tables]
    hdr += [f"void {m}(Ctx *c);" for m in sorted(manual_used) if not m.startswith("com_")]
    with open(api["out"], "w") as f:
        f.write("\n".join(out) + "\n")
    with open(api["gen_header"], "w") as f:
        f.write(f"/* Generated by tools/gen_com.py - do not edit. */\n#pragma once\n#include \"recomp.h\"\n\n")
        f.write("\n".join(hdr) + f"\nvoid {api['register']}(void);\n")
    generated = sum(1 for _, e in tables for x in e if x not in manual_used)
    print(f"{key}: {len(parsed)} interfaces, {total} methods, {generated} generated, "
          f"{len(manual_used)} hand-written")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("api", choices=list(APIS) + ["all"])
    args = ap.parse_args()
    for key in APIS if args.api == "all" else [args.api]:
        generate(key)


if __name__ == "__main__":
    main()
