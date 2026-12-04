/* Screen-space ink outlines, drawn on the Direct3D 9 device that DXVK's d3d8.dll wraps.
 *
 * Direct3D 8 cannot read the depth buffer or run modern pixel shaders, but DXVK implements
 * D3D8 on its own D3D9 device. Its D3D8 objects (D3D8WrappedObject) hold exactly one member, the
 * wrapped D3D9 object, right after the COM header; post_attach() finds it by looking for a
 * pointer whose vtable lies inside DXVK's d3d9.dll and confirms it with QueryInterface.
 *
 * The pass (post_ink), run once per frame between the 3D scene and the 2D layer:
 *   1. resolve the (multisampled) depth buffer into an INTZ texture - the "RESZ" driver hack,
 *      which DXVK implements: INTZ texture on sampler 0, D3DRS_POINTSIZE = RESZ_CODE;
 *   2. resolve the colour buffer into a texture (StretchRect);
 *   3. draw a full-screen triangle with a pixel shader that darkens pixels where the depth
 *      Laplacian says the surface ends (silhouettes) or bends (creases).
 * In D3D's post-projection depth d, planes are linear in screen space, so the Laplacian of d is
 * zero on any flat surface (ground at grazing angles never gets lines) and large where depth
 * jumps; dividing by (d - _33), proportional to 1/view-z, makes it independent of distance.
 * A D3D9 state block restores every state the pass touches, so DXVK's D3D8 layer (which passes
 * state straight through) never notices. Shaders are compiled at start-up with Windows'
 * d3dcompiler_47.dll.
 */
#ifndef _WIN32
#define _GNU_SOURCE                         /* dladdr */
#endif
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#ifndef _WIN32
#include <dlfcn.h>
#include <unistd.h>
#endif

#include <d3d9.h>
#include <d3dcompiler.h>

#include "d3d9_fx.h"

void logf_(const char *fmt, ...);

#define FOURCC_INTZ ((D3DFORMAT)MAKEFOURCC('I', 'N', 'T', 'Z'))
#define RESZ_CODE 0x7FA05000u

static const GUID IID_D3D9Device = {0xd0223b96, 0xbf7a, 0x43fd, {0x92, 0xbd, 0xa4, 0x3b, 0x0d, 0x82, 0xb9, 0xeb}};

static IDirect3DDevice9 *dev;
static IDirect3DVertexShader9 *vs;
static IDirect3DPixelShader9 *ps, *ps_fill;
static IDirect3DVertexDeclaration9 *decl;
static IDirect3DStateBlock9 *saved;
static IDirect3DTexture9 *color_tex, *depth_tex, *fill_tex;   /* fill_tex: crack-filled depth (R32F) */
static UINT tex_w, tex_h;
static D3DFORMAT tex_fmt;
static int broken;              /* a step failed: stop trying (logged once) */

/* Crack fill: hairline seams between nearly coplanar polygons (the grass rims over the cliffs on
 * the title screen) let single pixels of the far background through; the edge test correctly
 * outlines each one, which drew dotted lines. A pixel takes the nearer depth when both
 * neighbours on opposite sides (horizontal, vertical or diagonal) are nearer - true of 1-pixel
 * cracks and specks, never of a real edge, where every opposite pair straddles it. */
static const char PS_FILL_SRC[] =
    "sampler2D depth_tex : register(s0);\n"
    "float4 px : register(c0);\n"
    "float d(float2 uv) { return tex2Dlod(depth_tex, float4(uv, 0, 0)).r; }\n"
    "float4 main(float2 vpos : VPOS) : COLOR {\n"
    "    float2 uv = (vpos + 0.5) * px.xy, x = float2(px.x, 0), y = float2(0, px.y);\n"
    "    float c = d(uv);\n"
    "    float h = max(d(uv - x), d(uv + x)), v = max(d(uv - y), d(uv + y));\n"
    "    float d1 = max(d(uv - x - y), d(uv + x + y)), d2 = max(d(uv + x - y), d(uv - x + y));\n"
    "    return min(c, min(min(h, v), min(d1, d2))).xxxx;\n"
    "}\n";

static const char VS_SRC[] =
    "float4 main(float4 p : POSITION) : POSITION { return p; }\n";

static const char PS_SRC[] =
    "sampler2D color_tex : register(s0);\n"
    "sampler2D depth_tex : register(s1);\n"
    "sampler2D raw_tex : register(s2);           // unfilled depth (debug view 4)\n"
    "float4 px : register(c0);      // 1/w, 1/h, sample offset (pixels), strength\n"
    "float4 pz : register(c1);      // _33, _43, ink ramp start and end (relative depth Laplacian)\n"
    "float4 dbg : register(c2);     // x: RECOMP_INK_DEBUG (1 tint, 2 depth, 3 line mask)\n"
    "sampler2D shadow_tex : register(s3);        // character shadow map (light-space depth)\n"
    "float4 cl0 : register(c3);     // c3..c6: camera clip space -> shadow map clip space (rows)\n"
    "float4 cl1 : register(c4);\n"
    "float4 cl2 : register(c5);\n"
    "float4 cl3 : register(c6);\n"
    "float4 sh : register(c7);      // x: shadow darkness (0 = off), y: depth bias, z: 1 / map size, w: ink on\n"
    "float lit_at(float2 uv, float dd) {               // 1 = sunlit, 0 = in a character's shadow\n"
    "    float4 p = (uv.x * 2 - 1) * cl0 + (1 - uv.y * 2) * cl1 + dd * cl2 + cl3;\n"
    "    p.xyz /= p.w;\n"
    "    float2 s = float2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5);\n"
    "    if (any(s != saturate(s)) || p.z >= 1) return 1;\n"
    "    float lit = 0;\n"
    "    for (int i = 0; i < 4; i++) {                 // 2x2 taps: soft by a texel, no stair steps\n"
    "        float2 t = s + (float2(i % 2, i / 2) - 0.5) * sh.z;\n"
    "        lit += p.z - sh.y <= tex2Dlod(shadow_tex, float4(t, 0, 0)).r ? 0.25 : 0;\n"
    "    }\n"
    "    return lit;\n"
    "}\n"
    "float d(float2 uv) { return tex2Dlod(depth_tex, float4(uv, 0, 0)).r; }\n"
    "// line strength at uv: positive depth Laplacian = neighbours farther than the plane through\n"
    "// this pixel, i.e. the near side of a silhouette or a convex crease; divided by (_33 - d),\n"
    "// which is proportional to 1 / view z, so the test does not depend on the distance\n"
    "float lap_at(float2 uv, float c, float2 o) {      // isotropic 8-neighbour Laplacian\n"
    "    float l = d(uv - float2(o.x, 0)), r = d(uv + float2(o.x, 0));\n"
    "    float u = d(uv - float2(0, o.y)), b = d(uv + float2(0, o.y));\n"
    "    float ul = d(uv - o), br = d(uv + o), ur = d(uv + float2(o.x, -o.y)), bl = d(uv + float2(-o.x, o.y));\n"
    "    return 4.0 * (l + r + u + b) + (ul + ur + bl + br) - 20.0 * c;\n"
    "}\n"
    "float ink_at(float2 uv, float2 o) {\n"
    "    float c = d(uv);\n"
    "    if (c >= 1.0) return 0;                          // sky / nothing drawn\n"
    "    float w = 5.0 * max(pz.x - c, 1e-7);\n"
    "    // The edge must show at the sample distance and at twice it: a real silhouette has the\n"
    "    // farther surface at both, while per-pixel depth noise (nearly coplanar layers, like the\n"
    "    // grass rims over the cliffs on the title screen) lines up only by chance - that drew\n"
    "    // dotted lines a few pixels outside such layers. A step responds equally at both\n"
    "    // distances and a crease twice as much at 2o, so the minimum keeps both intact.\n"
    "    float lap = min(lap_at(uv, c, o), lap_at(uv, c, 2.0 * o)) / w;\n"
    "    float z = pz.y / (c - pz.x);                     // view z, for the distance fade\n"
    "    return smoothstep(pz.z, pz.w, lap) * (1.0 - smoothstep(6000.0, 30000.0, z));\n"
    "}\n"
    "float4 main(float2 vpos : VPOS) : COLOR {\n"
    "    float2 uv = (vpos + 0.5) * px.xy;\n"
    "    float2 o = px.z * px.xy, h = 0.5 * px.xy;\n"
    "    float4 col = tex2Dlod(color_tex, float4(uv, 0, 0));\n"
    "    if (dbg.x == 1) return float4(col.r, col.g * 0.5, col.b * 0.5, 1);\n"
    "    if (dbg.x == 4) { float f = d(uv), r0 = tex2Dlod(raw_tex, float4(uv, 0, 0)).r;\n"
    "        return float4(f != r0 ? 1 : 0, saturate(ink_at(uv, px.z * px.xy)), 0, 1); }\n"
    "    if (dbg.x == 2) { float c = d(uv); return float4(frac(c * 100), frac(c * 1000), frac(c * 10000), 1); }\n"
    "    if (sh.x > 0) {                                  // character shadows\n"
    "        float dd = d(uv);\n"
    "        if (dd < 1) {\n"
    "            float lit = lit_at(uv, dd);\n"
    "            if (dbg.x == 5) return float4(lit, lit, lit, 1);\n"
    "            col.rgb *= 1 - sh.x * (1 - lit);\n"
    "        }\n"
    "    }\n"
    "    if (sh.w == 0) return col;\n"
    "    // average over a 2x2 pixel footprint: soft, anti-aliased line edges\n"
    "    float ink = 0.25 * (ink_at(uv + float2(-h.x, -h.y), o) + ink_at(uv + float2(h.x, -h.y), o) +\n"
    "                        ink_at(uv + float2(-h.x, h.y), o) + ink_at(uv + float2(h.x, h.y), o));\n"
    "    if (dbg.x == 3) return float4(ink, ink, ink, 1);\n"
    "    col.rgb *= 1.0 - ink * px.w;\n"
    "    return col;\n"
    "}\n";

static int fail(const char *what, HRESULT r) {
    logf_("[post] ink outlines off: %s failed (%08lX)\n", what, r);
    broken = 1;
    return 0;
}

#ifndef _WIN32
/* Linux has no d3dcompiler: shaders come precompiled (tools/gen_shaders.py, run on Windows,
 * compiles every *_SRC / PS_* string of d3d9_post.c and d3d9_fx.c into runtime/linux/shaders.h) */
#include "linux/shaders.h"

typedef struct { ID3D10BlobVtbl *lpVtbl; const void *data; SIZE_T size; } StaticBlob;
static HRESULT STDMETHODCALLTYPE blob_qi(ID3DBlob *b, REFIID riid, void **out) { *out = b; return S_OK; }
static ULONG STDMETHODCALLTYPE blob_ref(ID3DBlob *b) { return 1; }
static LPVOID STDMETHODCALLTYPE blob_ptr(ID3DBlob *b) { return (LPVOID)((StaticBlob *)b)->data; }
static SIZE_T STDMETHODCALLTYPE blob_size(ID3DBlob *b) { return ((StaticBlob *)b)->size; }
static ID3D10BlobVtbl BLOB_VTBL = {blob_qi, blob_ref, blob_ref, blob_ptr, blob_size};

static ID3DBlob *compile(const char *src, const char *target) {
    uint64_t h = 0xCBF29CE484222325ull;             /* FNV-1a of target + source */
    for (const char *p = target; *p; p++) h = (h ^ (uint8_t)*p) * 0x100000001B3ull;
    for (const char *p = src; *p; p++) h = (h ^ (uint8_t)*p) * 0x100000001B3ull;
    for (size_t i = 0; i < sizeof PRECOMPILED / sizeof *PRECOMPILED; i++)
        if (PRECOMPILED[i].hash == h) {
            StaticBlob *b = malloc(sizeof *b);      /* tiny, kept: a handful per run */
            b->lpVtbl = &BLOB_VTBL;
            b->data = PRECOMPILED[i].code;
            b->size = PRECOMPILED[i].size;
            return (ID3DBlob *)b;
        }
    logf_("[post] no precompiled %s shader for this source (run tools/gen_shaders.py on Windows)\n", target);
    return NULL;
}
#else
static ID3DBlob *compile(const char *src, const char *target) {
    static HRESULT(WINAPI * fn)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO *, ID3DInclude *, LPCSTR, LPCSTR,
                                UINT, UINT, ID3DBlob **, ID3DBlob **);
    if (!fn) {
        HMODULE m = LoadLibraryA("d3dcompiler_47.dll");
        if (m) fn = (void *)GetProcAddress(m, "D3DCompile");
        if (!fn) return NULL;
    }
    ID3DBlob *code = NULL, *err = NULL;
    HRESULT r = fn(src, strlen(src), target, NULL, NULL, "main", target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code,
                   &err);
    if (FAILED(r)) logf_("[post] %s: %s\n", target, err ? (const char *)err->lpVtbl->GetBufferPointer(err) : "?");
    if (err) err->lpVtbl->Release(err);
    return SUCCEEDED(r) ? code : NULL;
}
#endif

/* ------------------------------------------------------- D3D8 compatibility mode
 * DXVK's D3D8 layer creates its D3D9 interface and switches it to "D3D8 compatibility" through
 * an internal bridge interface; devices made from it accept only shader model 1 (too little for
 * the depth maths). post_hook_d3d8() patches d3d8.dll's import of Direct3DCreate9: the D3D9
 * interface gets a copy of its vtable whose QueryInterface hands out, for the bridge, a wrapper
 * that ignores SetD3DCompatibility and forwards GetConfig. What else the mode changes on the
 * device is small (relaxed StretchRect/GetRenderTargetData validation, state blocks not counted
 * as losable resources, vendor render-state hacks enabled); see README "Ink outlines".
 * [graphics] ink = 0 skips the hook entirely. */

static const GUID IID_LegacyInterfaceBridge = {0xD3D0D3D9, 0xA407, 0x773E, {0x18, 0xE9, 0xCA, 0xFE, 0xBE, 0xEF, 0x30, 0x00}};

typedef struct Bridge { void **vtbl; IUnknown *real; } Bridge;
static Bridge bridge;
static void *bridge_vtbl[5];
static void **real_vtbl;                    /* the D3D9 interface's own vtable */
#define VTBL_COPY 64                        /* more than IDirect3D9Ex's 22 methods + C++ destructors */
static void *vtbl_copy[2 + VTBL_COPY];      /* 2 entries before: Itanium ABI offset-to-top, RTTI */
static IDirect3D9 *(WINAPI *real_create9)(UINT);

static HRESULT STDMETHODCALLTYPE bridge_qi(Bridge *b, REFIID riid, void **out) {
    return b->real->lpVtbl->QueryInterface(b->real, riid, out);
}
static ULONG STDMETHODCALLTYPE bridge_addref(Bridge *b) { return b->real->lpVtbl->AddRef(b->real); }
static ULONG STDMETHODCALLTYPE bridge_release(Bridge *b) { return b->real->lpVtbl->Release(b->real); }
static void STDMETHODCALLTYPE bridge_set_compat(Bridge *b, uint8_t level) {
    static int logged;
    (void)b;
    if (!logged++) logf_("[post] D3D9 compatibility level %u requested by d3d8.dll: ignored (shader model 3 stays available)\n",
          level);
}
static const void *STDMETHODCALLTYPE bridge_get_config(Bridge *b) {
    return ((const void *(STDMETHODCALLTYPE *)(IUnknown *))((void **)*(void **)b->real)[4])(b->real);
}

static HRESULT STDMETHODCALLTYPE d3d9_qi_hook(IDirect3D9 *self, REFIID riid, void **out) {
    HRESULT r = ((HRESULT(STDMETHODCALLTYPE *)(IDirect3D9 *, REFIID, void **))real_vtbl[0])(self, riid, out);
    if (SUCCEEDED(r) && IsEqualGUID(riid, &IID_LegacyInterfaceBridge)) {
        bridge_vtbl[0] = (void *)bridge_qi;
        bridge_vtbl[1] = (void *)bridge_addref;
        bridge_vtbl[2] = (void *)bridge_release;
        bridge_vtbl[3] = (void *)bridge_set_compat;
        bridge_vtbl[4] = (void *)bridge_get_config;
        bridge.vtbl = bridge_vtbl;
        bridge.real = *out;
        *out = &bridge;
    }
    return r;
}

static IDirect3D9 *WINAPI create9_hook(UINT sdk) {
    IDirect3D9 *d = real_create9(sdk);
    if (d && !real_vtbl) {
        real_vtbl = *(void ***)d;
        memcpy(vtbl_copy, real_vtbl - 2, sizeof vtbl_copy);
        vtbl_copy[2] = (void *)d3d9_qi_hook;
    }
    if (d) *(void ***)d = vtbl_copy + 2;
    return d;
}

#ifndef _WIN32
/* Linux: libdxvk_d3d8.so imports Direct3DCreate9 dynamically, so this executable's exported
 * definition (CMake exports it) takes precedence over libdxvk_d3d9.so's. */
#include <dlfcn.h>
static int create9_hooked;

__attribute__((visibility("default"))) IDirect3D9 *Direct3DCreate9(UINT sdk) {
    if (!real_create9) real_create9 = (IDirect3D9 * (*)(UINT)) dlsym(RTLD_NEXT, "Direct3DCreate9");
    if (!real_create9) { logf_("[post] Direct3DCreate9 not found after this executable\n"); return NULL; }
    return create9_hooked ? create9_hook(sdk) : real_create9(sdk);
}

void post_hook_d3d8(void *d3d8_module) {
    (void)d3d8_module;
    create9_hooked = 1;
    logf_("[post] hooked d3d8's Direct3DCreate9\n");
}

/* is p a readable pointer to an object whose vtable lies in DXVK's d3d9 library? */
static int object_in_d3d9(void *p) {
    static int fds[2] = {-1, -1};
    if (!p || ((uintptr_t)p & 7)) return 0;
    if (fds[0] < 0 && pipe(fds)) return 0;
    uintptr_t vt;
    if (write(fds[1], p, sizeof vt) != sizeof vt) return 0;        /* EFAULT: not readable */
    if (read(fds[0], &vt, sizeof vt) != sizeof vt) return 0;
    Dl_info info;
    return dladdr((void *)vt, &info) && info.dli_fname && strstr(info.dli_fname, "d3d9");
}
#else
void post_hook_d3d8(void *d3d8_module) {
    uint8_t *base = d3d8_module;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    for (IMAGE_IMPORT_DESCRIPTOR *imp = (void *)(base + dir.VirtualAddress); imp->Name; imp++) {
        if (_stricmp((const char *)base + imp->Name, "d3d9.dll")) continue;
        IMAGE_THUNK_DATA *names = (void *)(base + imp->OriginalFirstThunk), *iat = (void *)(base + imp->FirstThunk);
        for (; names->u1.AddressOfData; names++, iat++) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            IMAGE_IMPORT_BY_NAME *n = (void *)(base + names->u1.AddressOfData);
            if (strcmp((const char *)n->Name, "Direct3DCreate9")) continue;
            DWORD old;
            VirtualProtect(&iat->u1.Function, sizeof iat->u1.Function, PAGE_READWRITE, &old);
            real_create9 = (void *)iat->u1.Function;
            iat->u1.Function = (ULONG_PTR)create9_hook;
            VirtualProtect(&iat->u1.Function, sizeof iat->u1.Function, old, &old);
            logf_("[post] hooked d3d8.dll's Direct3DCreate9\n");
            return;
        }
    }
    logf_("[post] d3d8.dll does not import Direct3DCreate9: shader model 1 only, no ink outlines\n");
}

/* is p a readable pointer to an object whose vtable lies in module [base, base + size)? */
static int object_in(void *p, uintptr_t base, uintptr_t size) {
    MEMORY_BASIC_INFORMATION mi;
    if (!p || ((uintptr_t)p & 7) || !VirtualQuery(p, &mi, sizeof mi) || mi.State != MEM_COMMIT ||
        (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
        return 0;
    uintptr_t vt = *(uintptr_t *)p;
    return vt >= base && vt < base + size;
}
#endif

IDirect3DDevice9 *post_device(void) { return broken ? NULL : dev; }
int post_ready(void) { return dev && vs && ps && !broken; }

int post_attach(void *d3d8_device) {
    dev = NULL;
#ifdef _WIN32
    HMODULE m = GetModuleHandleA("d3d9.dll");
    if (!m) { logf_("[post] no d3d9.dll loaded\n"); return 0; }
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)((uint8_t *)m + ((IMAGE_DOS_HEADER *)m)->e_lfanew);
    uintptr_t base = (uintptr_t)m, size = nt->OptionalHeader.SizeOfImage;
#define object_in_d3d9(p) object_in(p, base, size)
#endif
    for (int off = 8; off <= 64; off += 8) {
        void *p = *(void **)((uint8_t *)d3d8_device + off);
        if (!object_in_d3d9(p)) continue;
        IDirect3DDevice9 *d = NULL;
        if (SUCCEEDED(((IUnknown *)p)->lpVtbl->QueryInterface(p, &IID_D3D9Device, (void **)&d))) {
            dev = d;
            d->lpVtbl->Release(d);          /* owned by the D3D8 device: keep a weak pointer */
            logf_("[post] D3D9 device %p (D3D8 device + %d)\n", (void *)d, off);
            break;
        }
    }
    if (!dev) { logf_("[post] D3D9 device not found\n"); return 0; }
    if (vs) return 1;                       /* shaders survive a Reset */
    ID3DBlob *vb = compile(VS_SRC, "vs_3_0"), *pb = compile(PS_SRC, "ps_3_0"), *fb = compile(PS_FILL_SRC, "ps_3_0");
    HRESULT r = E_FAIL;
    if (vb && pb) {
        r = dev->lpVtbl->CreateVertexShader(dev, vb->lpVtbl->GetBufferPointer(vb), &vs);
        if (SUCCEEDED(r)) r = dev->lpVtbl->CreatePixelShader(dev, pb->lpVtbl->GetBufferPointer(pb), &ps);
        if (SUCCEEDED(r) && fb) r = dev->lpVtbl->CreatePixelShader(dev, fb->lpVtbl->GetBufferPointer(fb), &ps_fill);
    }
    if (vb) vb->lpVtbl->Release(vb);
    if (pb) pb->lpVtbl->Release(pb);
    if (fb) fb->lpVtbl->Release(fb);
    if (FAILED(r)) { fail("shader creation", r); dev = NULL; return 0; }
    static const D3DVERTEXELEMENT9 el[] = {{0, 0, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_POSITION, 0}, D3DDECL_END()};
    r = dev->lpVtbl->CreateVertexDeclaration(dev, el, &decl);
    if (FAILED(r)) { fail("CreateVertexDeclaration", r); dev = NULL; return 0; }
    return 1;
}

IDirect3DPixelShader9 *post_create_ps(const char *src) {
    if (!dev) return NULL;
    ID3DBlob *b = compile(src, "ps_3_0");
    IDirect3DPixelShader9 *out = NULL;
    if (b) dev->lpVtbl->CreatePixelShader(dev, b->lpVtbl->GetBufferPointer(b), &out);
    if (b) b->lpVtbl->Release(b);
    return out;
}

static const float FULLSCREEN_TRI[3][4] = {{-1, 1, 0, 1}, {3, 1, 0, 1}, {-1, -3, 0, 1}};   /* covers the screen */

void post_prepare_fullscreen(void) {
    static const DWORD rs[][2] = {
        {D3DRS_ZENABLE, FALSE}, {D3DRS_ZWRITEENABLE, FALSE}, {D3DRS_STENCILENABLE, FALSE},
        {D3DRS_ALPHABLENDENABLE, FALSE}, {D3DRS_ALPHATESTENABLE, FALSE}, {D3DRS_CULLMODE, D3DCULL_NONE},
        {D3DRS_FOGENABLE, FALSE}, {D3DRS_SCISSORTESTENABLE, FALSE}, {D3DRS_CLIPPLANEENABLE, 0},
        {D3DRS_COLORWRITEENABLE, 0xF}, {D3DRS_SRGBWRITEENABLE, FALSE}, {D3DRS_FILLMODE, D3DFILL_SOLID},
    };
    for (size_t i = 0; i < sizeof rs / sizeof *rs; i++) dev->lpVtbl->SetRenderState(dev, rs[i][0], rs[i][1]);
    dev->lpVtbl->SetVertexDeclaration(dev, decl);
    dev->lpVtbl->SetVertexShader(dev, vs);
}

void post_draw_fullscreen(void) {
    dev->lpVtbl->DrawPrimitiveUP(dev, D3DPT_TRIANGLELIST, 1, FULLSCREEN_TRI, sizeof FULLSCREEN_TRI[0]);
}

void post_present(void) {
    if (post_ready()) fx_present(dev);
}

void post_record_caster(unsigned type, unsigned start, unsigned prims) {
    if (dev && !broken) shadow_record(dev, type, start, prims);
}

void post_end_frame(void) { shadow_end_frame(); }

void post_release(void) {
    shadow_release();
    fx_release();
    if (color_tex) color_tex->lpVtbl->Release(color_tex);
    if (fill_tex) fill_tex->lpVtbl->Release(fill_tex);
    fill_tex = NULL;
    if (depth_tex) depth_tex->lpVtbl->Release(depth_tex);
    if (saved) saved->lpVtbl->Release(saved);
    color_tex = depth_tex = NULL;
    saved = NULL;
    tex_w = tex_h = 0;
}

static int ensure_targets(UINT w, UINT h, D3DFORMAT fmt) {
    if (color_tex && tex_w == w && tex_h == h && tex_fmt == fmt) return 1;
    post_release();
    HRESULT r = dev->lpVtbl->CreateTexture(dev, w, h, 1, D3DUSAGE_RENDERTARGET, fmt, D3DPOOL_DEFAULT, &color_tex, NULL);
    if (FAILED(r)) return fail("colour texture", r);
    r = dev->lpVtbl->CreateTexture(dev, w, h, 1, D3DUSAGE_DEPTHSTENCIL, FOURCC_INTZ, D3DPOOL_DEFAULT, &depth_tex, NULL);
    if (FAILED(r)) return fail("INTZ depth texture", r);
    if (ps_fill && FAILED(dev->lpVtbl->CreateTexture(dev, w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_R32F, D3DPOOL_DEFAULT,
                                                     &fill_tex, NULL))) {
        logf_("[post] no R32F target: ink without crack filling\n");
        fill_tex = NULL;
    }
    r = dev->lpVtbl->CreateStateBlock(dev, D3DSBT_ALL, &saved);
    if (FAILED(r)) return fail("CreateStateBlock", r);
    tex_w = w;
    tex_h = h;
    tex_fmt = fmt;
    logf_("[post] ink outline targets %ux%u\n", w, h);
    return 1;
}

void post_ink(const InkParams *p) {
    if (!dev || broken) return;
    IDirect3DSurface9 *rt = NULL, *ds = NULL, *color = NULL;
    D3DSURFACE_DESC d;
    if (FAILED(dev->lpVtbl->GetRenderTarget(dev, 0, &rt))) return;
    if (FAILED(dev->lpVtbl->GetDepthStencilSurface(dev, &ds))) { rt->lpVtbl->Release(rt); return; }
    rt->lpVtbl->GetDesc(rt, &d);
    if (!ensure_targets(d.Width, d.Height, d.Format)) goto out;

    saved->lpVtbl->Capture(saved);
    /* 1. depth: RESZ resolves the bound depth buffer into the INTZ texture on sampler 0 */
    dev->lpVtbl->SetTexture(dev, 0, (IDirect3DBaseTexture9 *)depth_tex);
    dev->lpVtbl->SetRenderState(dev, D3DRS_POINTSIZE, RESZ_CODE);
    /* 2. colour */
    color_tex->lpVtbl->GetSurfaceLevel(color_tex, 0, &color);
    HRESULT r = dev->lpVtbl->StretchRect(dev, rt, NULL, color, NULL, D3DTEXF_NONE);
    if (FAILED(r)) { saved->lpVtbl->Apply(saved); fail("StretchRect", r); goto out; }

    /* 2b. character shadow map (switches render target and depth buffer; put back below) */
    float cam_to_light[16] = {0};
    IDirect3DBaseTexture9 *smap = NULL;
    if (p->shadow > 0) {
        smap = shadow_render(dev, p->view, p->proj, cam_to_light);
        dev->lpVtbl->SetRenderTarget(dev, 0, rt);
        dev->lpVtbl->SetDepthStencilSurface(dev, ds);
    }

    /* 3. the outline pass */
    static const DWORD rs[][2] = {
        {D3DRS_ZENABLE, FALSE}, {D3DRS_ZWRITEENABLE, FALSE}, {D3DRS_STENCILENABLE, FALSE},
        {D3DRS_ALPHABLENDENABLE, FALSE}, {D3DRS_ALPHATESTENABLE, FALSE}, {D3DRS_CULLMODE, D3DCULL_NONE},
        {D3DRS_FOGENABLE, FALSE}, {D3DRS_SCISSORTESTENABLE, FALSE}, {D3DRS_CLIPPLANEENABLE, 0},
        {D3DRS_COLORWRITEENABLE, 0xF}, {D3DRS_SRGBWRITEENABLE, FALSE}, {D3DRS_FILLMODE, D3DFILL_SOLID},
    };
    for (size_t i = 0; i < sizeof rs / sizeof *rs; i++) dev->lpVtbl->SetRenderState(dev, rs[i][0], rs[i][1]);
    for (DWORD s = 0; s < 4; s++) {
        dev->lpVtbl->SetSamplerState(dev, s, D3DSAMP_MINFILTER, D3DTEXF_POINT);
        dev->lpVtbl->SetSamplerState(dev, s, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
        dev->lpVtbl->SetSamplerState(dev, s, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
        dev->lpVtbl->SetSamplerState(dev, s, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        dev->lpVtbl->SetSamplerState(dev, s, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        dev->lpVtbl->SetSamplerState(dev, s, D3DSAMP_SRGBTEXTURE, FALSE);
    }
    D3DVIEWPORT9 vp = {0, 0, d.Width, d.Height, 0.0f, 1.0f};
    static const float tri[3][4] = {{-1, 1, 0, 1}, {3, 1, 0, 1}, {-1, -3, 0, 1}};   /* covers the screen */
    IDirect3DBaseTexture9 *depth_in = (IDirect3DBaseTexture9 *)depth_tex;
    if (fill_tex) {                         /* 3a. crack-filled depth into fill_tex */
        IDirect3DSurface9 *fs = NULL;
        fill_tex->lpVtbl->GetSurfaceLevel(fill_tex, 0, &fs);
        dev->lpVtbl->SetRenderTarget(dev, 0, fs);
        dev->lpVtbl->SetViewport(dev, &vp);
        dev->lpVtbl->SetTexture(dev, 0, (IDirect3DBaseTexture9 *)depth_tex);
        dev->lpVtbl->SetVertexDeclaration(dev, decl);
        dev->lpVtbl->SetVertexShader(dev, vs);
        dev->lpVtbl->SetPixelShader(dev, ps_fill);
        float pc[4] = {1.0f / d.Width, 1.0f / d.Height, 0, 0};
        dev->lpVtbl->SetPixelShaderConstantF(dev, 0, pc, 1);
        dev->lpVtbl->DrawPrimitiveUP(dev, D3DPT_TRIANGLELIST, 1, tri, sizeof tri[0]);
        dev->lpVtbl->SetRenderTarget(dev, 0, rt);   /* also resets the viewport */
        if (fs) fs->lpVtbl->Release(fs);
        static int ri = -1;                 /* RECOMP_INK_RAW=1: without crack filling */
        if (ri < 0) ri = getenv("RECOMP_INK_RAW") != NULL;
        if (!ri) depth_in = (IDirect3DBaseTexture9 *)fill_tex;
    }
    dev->lpVtbl->SetTexture(dev, 0, (IDirect3DBaseTexture9 *)color_tex);
    dev->lpVtbl->SetTexture(dev, 1, depth_in);
    dev->lpVtbl->SetTexture(dev, 2, (IDirect3DBaseTexture9 *)depth_tex);   /* debug view 4 */
    dev->lpVtbl->SetTexture(dev, 3, smap);
    dev->lpVtbl->SetViewport(dev, &vp);
    dev->lpVtbl->SetVertexDeclaration(dev, decl);
    dev->lpVtbl->SetVertexShader(dev, vs);
    dev->lpVtbl->SetPixelShader(dev, ps);
    float offset = p->width * (float)d.Height / 1080.0f;
    if (offset < 1.0f) offset = 1.0f;
    static float debug = -1;
    if (debug < 0) debug = getenv("RECOMP_INK_DEBUG") ? (float)atoi(getenv("RECOMP_INK_DEBUG")) : 0;
    float c[32] = {1.0f / d.Width, 1.0f / d.Height, offset, p->strength, p->z33, p->z43, p->ramp0, p->ramp1,
                   debug, 0, 0, 0};
    memcpy(c + 12, cam_to_light, sizeof cam_to_light);
    c[28] = smap ? p->shadow : 0.0f;                  /* shadow darkness, 0 = none this frame */
    c[29] = 0.0015f;                                 /* depth bias (light clip space, ~6 units) */
    c[30] = 1.0f / 2048.0f;
    c[31] = p->ink ? 1.0f : 0.0f;
    dev->lpVtbl->SetPixelShaderConstantF(dev, 0, c, 8);
    if (smap) {
        /* two passes split by the stencil the character draws left (1): characters never shadow
         * themselves */
        dev->lpVtbl->SetRenderState(dev, D3DRS_STENCILENABLE, TRUE);
        dev->lpVtbl->SetRenderState(dev, D3DRS_STENCILREF, 1);
        dev->lpVtbl->SetRenderState(dev, D3DRS_STENCILMASK, 0xFF);
        dev->lpVtbl->SetRenderState(dev, D3DRS_STENCILWRITEMASK, 0);
        dev->lpVtbl->SetRenderState(dev, D3DRS_STENCILFUNC, D3DCMP_NOTEQUAL);
        dev->lpVtbl->DrawPrimitiveUP(dev, D3DPT_TRIANGLELIST, 1, tri, sizeof tri[0]);
        c[28] = 0;
        dev->lpVtbl->SetPixelShaderConstantF(dev, 7, c + 28, 1);
        dev->lpVtbl->SetRenderState(dev, D3DRS_STENCILFUNC, D3DCMP_EQUAL);
    }
    dev->lpVtbl->DrawPrimitiveUP(dev, D3DPT_TRIANGLELIST, 1, tri, sizeof tri[0]);
    fx_scene(dev, rt, ds, depth_in, p);    /* d3d9_fx.c: the visual effects */
    saved->lpVtbl->Apply(saved);

out:
    if (color) color->lpVtbl->Release(color);
    if (ds) ds->lpVtbl->Release(ds);
    rt->lpVtbl->Release(rt);
}
