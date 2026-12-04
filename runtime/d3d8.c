/* Direct3D 8: entry point and the methods whose arguments need real translation.
 * Everything else is generated into d3d8_thunks.c by tools/gen_d3d8.py.
 *
 * Backend: a 64-bit d3d8.dll (DXVK by default; RECOMP_D3D8 overrides the path).
 * The device is created windowed unless RECOMP_FULLSCREEN=1.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "d3d8_shim.h"
#include "d3d9_post.h"

#ifdef _WIN32
#define DEFAULT_D3D8 "third_party\\dxvk\\dxvk-3.1.1\\x64\\d3d8.dll"
#else
#define DEFAULT_D3D8 "libdxvk_d3d8.so.0"     /* DXVK-native: lib/ next to the executable (RUNPATH) */
#endif

/* ---------------------------------------------------------------- creation */

IMPORT(D3D8, Direct3DCreate8) {
    static IDirect3D8 *(WINAPI *create)(UINT);
    if (!create) {
        const char *path = getenv("RECOMP_D3D8");
        char full[MAX_PATH];
        GetFullPathNameA(path ? path : DEFAULT_D3D8, sizeof full, full, NULL);
        /* the post pass (d3d9_post.c) draws ink, shadows and every effect the F9 menu can switch
         * on at any time, so it is always set up (RECOMP_POST=0 leaves DXVK untouched) */
        int ink = !getenv("RECOMP_POST") || atoi(getenv("RECOMP_POST")) != 0;
        char cfg[1024] = "";
        GetEnvironmentVariableA("DXVK_CONFIG", cfg, sizeof cfg - 128);
        /* the ink pass reads depth through the "RESZ" resolve, which DXVK only offers when the
         * adapter reports AMD's vendor id (see d3d9_post.c) */
        if (ink) strcat(cfg, cfg[0] ? "; d3d9.customVendorId = 1002" : "d3d9.customVendorId = 1002");
        /* fps = vsync: windowed D3D8 presents immediately; make DXVK wait for the refresh */
        if (setting_fps() < 0) strcat(cfg, cfg[0] ? "; d3d9.presentInterval = 1" : "d3d9.presentInterval = 1");
        SetEnvironmentVariableA("DXVK_CONFIG", cfg);
        HMODULE m = LoadLibraryExA(full, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);   /* finds its own d3d9.dll */
        if (!m) fatal(c, "cannot load the Direct3D 8 backend %s (error %lu)", full, GetLastError());
        if (ink) post_hook_d3d8(m);         /* before it makes its D3D9 */
        create = (void *)GetProcAddress(m, "Direct3DCreate8");
        if (!create) fatal(c, "%s has no Direct3DCreate8", full);
        d3d8_register_types();
        logf_("[d3d8] backend %s\n", full);
    }
    IDirect3D8 *d3d = create(ARG(0));
    logf_("[d3d8] Direct3DCreate8(%u) -> %p\n", ARG(0), (void *)d3d);
    RETURN_STDCALL(1, com_wrap(d3d, T_IDirect3D8));
}

/* 32-bit D3DPRESENT_PARAMETERS: 13 dwords, hDeviceWindow at +24 */
static void pp_from_guest(uint32_t g, D3DPRESENT_PARAMETERS *pp) {
    pp->BackBufferWidth = M32(g);
    pp->BackBufferHeight = M32(g + 4);
    pp->BackBufferFormat = M32(g + 8);
    pp->BackBufferCount = M32(g + 12);
    pp->MultiSampleType = M32(g + 16);
    pp->SwapEffect = M32(g + 20);
    pp->hDeviceWindow = HOST_HWND((HWND)(uintptr_t)M32(g + 24));
    pp->Windowed = M32(g + 28);
    pp->EnableAutoDepthStencil = M32(g + 32);
    pp->AutoDepthStencilFormat = M32(g + 36);
    pp->Flags = M32(g + 40);
    pp->FullScreen_RefreshRateInHz = M32(g + 44);
    pp->FullScreen_PresentationInterval = M32(g + 48);
}

static void pp_to_guest(const D3DPRESENT_PARAMETERS *pp, uint32_t g) {
    M32(g) = pp->BackBufferWidth;
    M32(g + 4) = pp->BackBufferHeight;
    M32(g + 8) = pp->BackBufferFormat;
    M32(g + 12) = pp->BackBufferCount;
    M32(g + 16) = pp->MultiSampleType;
    M32(g + 20) = pp->SwapEffect;
    M32(g + 24) = (uint32_t)(uintptr_t)GUEST_HWND(pp->hDeviceWindow);
    M32(g + 28) = pp->Windowed;
    M32(g + 32) = pp->EnableAutoDepthStencil;
    M32(g + 36) = pp->AutoDepthStencilFormat;
    M32(g + 40) = pp->Flags;
    M32(g + 44) = pp->FullScreen_RefreshRateInHz;
    M32(g + 48) = pp->FullScreen_PresentationInterval;
}

static HWND game_window;

/* Size the game window for the back buffer: windowed = client area of the back buffer size
 * (scaled down to fit the work area, aspect kept), centred; borderless = covering the monitor. */
static void fit_window(HWND hwnd, const D3DPRESENT_PARAMETERS *pp, DisplayMode mode) {
    if (!hwnd) return;
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi = {sizeof mi};
    GetMonitorInfoA(mon, &mi);
    if (mode == DISPLAY_BORDERLESS) {
        SetWindowLongA(hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        return;
    }
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_VISIBLE;
    SetWindowLongA(hwnd, GWL_STYLE, style);
    int w = (int)pp->BackBufferWidth, h = (int)pp->BackBufferHeight;
    RECT r = {0, 0, w, h};
    AdjustWindowRect(&r, style, FALSE);
    int fw = mi.rcWork.right - mi.rcWork.left, fh = mi.rcWork.bottom - mi.rcWork.top;
    int ww = r.right - r.left, wh = r.bottom - r.top;
    if (ww > fw || wh > fh) {                       /* too big for the screen: scale down */
        double s = fmin((double)(fw - (ww - w)) / w, (double)(fh - (wh - h)) / h);
        r = (RECT){0, 0, (int)(w * s), (int)(h * s)};
        AdjustWindowRect(&r, style, FALSE);
        ww = r.right - r.left;
        wh = r.bottom - r.top;
    }
    SetWindowPos(hwnd, HWND_TOP, mi.rcWork.left + (fw - ww) / 2, mi.rcWork.top + (fh - wh) / 2, ww, wh,
                 SWP_FRAMECHANGED | SWP_SHOWWINDOW);
}

/* [graphics] options from settings.ini, each overridable by an environment variable */
int d3d8_graphics_setting(const char *key, const char *env, int def) {
    const char *e = getenv(env);
    return e ? atoi(e) : setting_int("graphics", key, def);
}

UINT d3d8_bb_width = 640, d3d8_bb_height = 480;      /* current back buffer */

/* Forced multisampling ([graphics] msaa = 0/2/4/8, default 4): the highest supported count up to
 * the setting, for both the back buffer and the auto depth buffer. Needs a discard swap chain and
 * a non-lockable back buffer (a failed back buffer lock would show up in the log). */
static void apply_msaa(IDirect3D8 *d3d, UINT adapter, D3DDEVTYPE type, D3DPRESENT_PARAMETERS *pp) {
    int want = d3d8_graphics_setting("msaa", "RECOMP_MSAA", 4);
    if (want < 2) return;
    if (pp->MultiSampleType != D3DMULTISAMPLE_NONE) return;     /* the game's own choice */
    D3DFORMAT bb = pp->BackBufferFormat == D3DFMT_UNKNOWN ? D3DFMT_X8R8G8B8 : pp->BackBufferFormat;
    for (int n = want > 16 ? 16 : want; n >= 2; n--) {
        if (FAILED(d3d->lpVtbl->CheckDeviceMultiSampleType(d3d, adapter, type, bb, pp->Windowed, n))) continue;
        if (pp->EnableAutoDepthStencil &&
            FAILED(d3d->lpVtbl->CheckDeviceMultiSampleType(d3d, adapter, type, pp->AutoDepthStencilFormat,
                                                           pp->Windowed, n)))
            continue;
        pp->MultiSampleType = (D3DMULTISAMPLE_TYPE)n;
        pp->SwapEffect = D3DSWAPEFFECT_DISCARD;
        pp->Flags &= ~D3DPRESENTFLAG_LOCKABLE_BACKBUFFER;     /* asked for by Taz, but never locked */
        logf_("[d3d8] multisampling: %dx\n", n);
        return;
    }
    logf_("[d3d8] multisampling: %dx requested, not supported\n", want);
}

/* Apply the display mode from settings.ini: windowed (default) and borderless never switch the
 * desktop resolution; fullscreen keeps the game's exclusive mode. */
static void apply_window_policy(D3DPRESENT_PARAMETERS *pp, HWND hwnd) {
    logf_("[d3d8] requested %ux%u fmt %d x%u, swap %d, %s, depth %d/%d, %u Hz, interval %08X\n",
          pp->BackBufferWidth, pp->BackBufferHeight, pp->BackBufferFormat, pp->BackBufferCount, pp->SwapEffect,
          pp->Windowed ? "windowed" : "fullscreen", pp->EnableAutoDepthStencil, pp->AutoDepthStencilFormat,
          pp->FullScreen_RefreshRateInHz, pp->FullScreen_PresentationInterval);
    DisplayMode mode = setting_display_mode();
    if (mode != DISPLAY_FULLSCREEN && !pp->Windowed) {
        pp->Windowed = TRUE;
        pp->FullScreen_RefreshRateInHz = 0;
        pp->FullScreen_PresentationInterval = 0;
        if (pp->SwapEffect == D3DSWAPEFFECT_FLIP) pp->SwapEffect = D3DSWAPEFFECT_DISCARD;
        logf_("[d3d8] display mode: %s\n", mode == DISPLAY_BORDERLESS ? "borderless" : "windowed");
    }
    if (mode != DISPLAY_FULLSCREEN) fit_window(hwnd, pp, mode);
    if (pp->BackBufferWidth && pp->BackBufferHeight) {
        d3d8_bb_width = pp->BackBufferWidth;
        d3d8_bb_height = pp->BackBufferHeight;
    }
}

/* What the game sees of its present parameters: our multisampling stays hidden from it. */
static void pp_to_guest_as_requested(D3DPRESENT_PARAMETERS *pp, const D3DPRESENT_PARAMETERS *asked, uint32_t g) {
    pp->MultiSampleType = asked->MultiSampleType;
    pp_to_guest(pp, g);
}

void d3d8_CreateDevice(Ctx *c) {
    /* this, adapter, type, focusWindow, behavior, pp*, device** */
    IDirect3D8 *self = com_host(c, ARG(0));
    D3DPRESENT_PARAMETERS pp;
    pp_from_guest(ARG(5), &pp);
    game_window = (HWND)(uintptr_t)(M32(ARG(5) + 24) ? M32(ARG(5) + 24) : ARG(3));   /* the guest's handle */
    apply_window_policy(&pp, game_window);
    D3DPRESENT_PARAMETERS asked = pp;
    apply_msaa(self, ARG(1), ARG(2), &pp);
    IDirect3DDevice8 *dev = NULL;
    HRESULT r = self->lpVtbl->CreateDevice(self, ARG(1), ARG(2), HOST_HWND((HWND)(uintptr_t)ARG(3)),
                                           ARG(4) | D3DCREATE_MULTITHREADED, &pp, &dev);
    if (FAILED(r) && pp.MultiSampleType != asked.MultiSampleType) {    /* retry without our multisampling */
        logf_("[d3d8] CreateDevice with multisampling failed (%08lX), retrying without\n", r);
        pp = asked;
        r = self->lpVtbl->CreateDevice(self, ARG(1), ARG(2), HOST_HWND((HWND)(uintptr_t)ARG(3)),
                                       ARG(4) | D3DCREATE_MULTITHREADED, &pp, &dev);
    }
    logf_("[d3d8] CreateDevice(adapter %u, type %u, behavior %08X) -> %08lX\n", ARG(1), ARG(2), ARG(4), r);
    pp_to_guest_as_requested(&pp, &asked, ARG(5));
    if (SUCCEEDED(r)) {
        post_attach(dev);
        d3d8_device_defaults(dev);
    }
    M32(ARG(6)) = SUCCEEDED(r) ? com_wrap(dev, T_IDirect3DDevice8) : 0;
    RETURN_STDCALL(7, (uint32_t)r);
}

void d3d8_Reset(Ctx *c) {
    IDirect3DDevice8 *self = com_host(c, ARG(0));
    D3DPRESENT_PARAMETERS pp;
    pp_from_guest(ARG(1), &pp);
    apply_window_policy(&pp, game_window);
    D3DPRESENT_PARAMETERS asked = pp;
    IDirect3D8 *d3d = NULL;
    D3DDEVICE_CREATION_PARAMETERS cp;
    if (SUCCEEDED(self->lpVtbl->GetDirect3D(self, &d3d)) && SUCCEEDED(self->lpVtbl->GetCreationParameters(self, &cp)))
        apply_msaa(d3d, cp.AdapterOrdinal, cp.DeviceType, &pp);
    if (d3d) d3d->lpVtbl->Release(d3d);
    post_release();                         /* its D3DPOOL_DEFAULT textures would block the Reset */
    HRESULT r = self->lpVtbl->Reset(self, &pp);
    if (FAILED(r) && pp.MultiSampleType != asked.MultiSampleType) {
        pp = asked;
        r = self->lpVtbl->Reset(self, &pp);
    }
    logf_("[d3d8] Reset -> %08lX\n", r);
    if (SUCCEEDED(r)) d3d8_device_defaults(self);
    pp_to_guest_as_requested(&pp, &asked, ARG(1));
    RETURN_STDCALL(2, (uint32_t)r);
}

void d3d8_CreateAdditionalSwapChain(Ctx *c) {
    IDirect3DDevice8 *self = com_host(c, ARG(0));
    D3DPRESENT_PARAMETERS pp;
    pp_from_guest(ARG(1), &pp);
    apply_window_policy(&pp, NULL);
    IDirect3DSwapChain8 *sc = NULL;
    HRESULT r = self->lpVtbl->CreateAdditionalSwapChain(self, &pp, &sc);
    pp_to_guest(&pp, ARG(1));
    M32(ARG(2)) = SUCCEEDED(r) ? com_wrap(sc, T_IDirect3DSwapChain8) : 0;
    RETURN_STDCALL(3, (uint32_t)r);
}

void d3d8_NotImplemented1(Ctx *c) { RETURN_STDCALL(2, D3DERR_INVALIDCALL); }

void d3d8_GetContainer(Ctx *c) {
    /* this, riid, container** - same vtable slot in every resource interface */
    IDirect3DSurface8 *self = com_host(c, ARG(0));
    const GUID *iid = (const GUID *)(RAM + ARG(1));
    void *out = NULL;
    HRESULT r = self->lpVtbl->GetContainer(self, iid, &out);
    int type = com_type_for_iid(iid);
    if (SUCCEEDED(r) && type < 0) { ((IUnknown *)out)->lpVtbl->Release(out); r = E_NOINTERFACE; }
    M32(ARG(2)) = SUCCEEDED(r) ? com_wrap(out, type) : 0;
    RETURN_STDCALL(3, (uint32_t)r);
}

/* ------------------------------------------------- vertex / index buffers
 * Each buffer has a guest shadow copy. All guest writes reach the host through the shadow,
 * so shadow and host never diverge and locks never need to copy host data in. */

static void buf_state_free(void *p) {
    BufState *s = p;
    if (s->shadow) guest_free(s->shadow);
    free(s);
}

void d3d8_Buffer_Lock(Ctx *c) {
    /* this, offset, size, BYTE** data, flags (identical for vertex and index buffers) */
    ComObj *o = com_obj(c, ARG(0));
    IDirect3DVertexBuffer8 *vb = o->host;     /* Lock/Unlock/GetDesc slots match for IB */
    BufState *s = o->state;
    if (!s) {
        uint32_t size;
        if (o->type == T_IDirect3DVertexBuffer8) {
            D3DVERTEXBUFFER_DESC d;
            vb->lpVtbl->GetDesc(vb, &d);
            size = d.Size;
        } else {
            D3DINDEXBUFFER_DESC d;
            IDirect3DIndexBuffer8 *ib = o->host;
            ib->lpVtbl->GetDesc(ib, &d);
            size = d.Size;
        }
        s = o->state = calloc(1, sizeof *s);
        o->state_free = buf_state_free;
        s->size = size;
        s->shadow = guest_alloc(size);
        memset(RAM + s->shadow, 0, size);
    }
    if (s->host) fatal(c, "nested lock of a %s", com_type_name(o->type));
    uint32_t off = ARG(1), len = ARG(2) ? ARG(2) : s->size - ARG(1);
    BYTE *p = NULL;
    HRESULT r = vb->lpVtbl->Lock(vb, off, ARG(2), &p, ARG(4));
    if (FAILED(r)) { M32(ARG(3)) = 0; RETURN_STDCALL(5, (uint32_t)r); }
    s->host = p;
    s->off = off;
    s->len = len;
    s->flags = ARG(4);
    M32(ARG(3)) = s->shadow + off;
    RETURN_STDCALL(5, (uint32_t)r);
}

void d3d8_Buffer_Unlock(Ctx *c) {
    ComObj *o = com_obj(c, ARG(0));
    IDirect3DVertexBuffer8 *vb = o->host;
    BufState *s = o->state;
    if (s && s->host) {
        if (!(s->flags & D3DLOCK_READONLY)) memcpy(s->host, RAM + s->shadow + s->off, s->len);
        s->host = NULL;
    }
    RETURN_STDCALL(1, (uint32_t)vb->lpVtbl->Unlock(vb));
}

/* ------------------------------------------------ surfaces and textures
 * Surfaces may be written by the GPU, so each lock gets a fresh guest staging copy. */

#define MAX_SURF_LOCKS 16

typedef struct {
    struct { uint32_t sub; uint8_t *host; uint32_t guest, bytes, flags; } l[MAX_SURF_LOCKS];
} SurfState;

static void surf_state_free(void *p) {
    SurfState *s = p;
    for (int i = 0; i < MAX_SURF_LOCKS; i++)
        if (s->l[i].guest) guest_free(s->l[i].guest);
    free(s);
}

static int is_block_compressed(D3DFORMAT f) {
    return f == D3DFMT_DXT1 || f == D3DFMT_DXT2 || f == D3DFMT_DXT3 || f == D3DFMT_DXT4 || f == D3DFMT_DXT5;
}

/* Stage a host D3DLOCKED_RECT into guest memory; writes the guest D3DLOCKED_RECT at `glr`. */
static void stage_lock(Ctx *c, ComObj *o, uint32_t sub, const D3DSURFACE_DESC *d, const RECT *rect,
                       const D3DLOCKED_RECT *lr, uint32_t flags, uint32_t glr) {
    SurfState *s = o->state;
    if (!s) { s = o->state = calloc(1, sizeof *s); o->state_free = surf_state_free; }
    int i = 0;
    while (i < MAX_SURF_LOCKS && s->l[i].host) i++;
    if (i == MAX_SURF_LOCKS) fatal(c, "too many simultaneous locks on a %s", com_type_name(o->type));
    uint32_t h = rect ? (uint32_t)(rect->bottom - rect->top) : d->Height;
    uint32_t rows = is_block_compressed(d->Format) ? (h + 3) / 4 : h;
    uint32_t bytes = (uint32_t)lr->Pitch * rows;
    uint32_t g = guest_alloc(bytes);
    if (!(flags & D3DLOCK_DISCARD)) memcpy(RAM + g, lr->pBits, bytes);
    s->l[i].sub = sub;
    s->l[i].host = lr->pBits;
    s->l[i].guest = g;
    s->l[i].bytes = bytes;
    s->l[i].flags = flags;
    M32(glr) = (uint32_t)lr->Pitch;
    M32(glr + 4) = g;
}

static void unstage_lock(ComObj *o, uint32_t sub) {
    SurfState *s = o->state;
    if (!s) return;
    for (int i = 0; i < MAX_SURF_LOCKS; i++)
        if (s->l[i].host && s->l[i].sub == sub) {
            if (!(s->l[i].flags & D3DLOCK_READONLY)) memcpy(s->l[i].host, RAM + s->l[i].guest, s->l[i].bytes);
            guest_free(s->l[i].guest);
            s->l[i].host = NULL;
            s->l[i].guest = 0;
            return;
        }
}

void d3d8_Surface_LockRect(Ctx *c) {
    /* this, D3DLOCKED_RECT*, const RECT*, flags */
    ComObj *o = com_obj(c, ARG(0));
    IDirect3DSurface8 *self = o->host;
    D3DSURFACE_DESC d;
    self->lpVtbl->GetDesc(self, &d);
    D3DLOCKED_RECT lr;
    HRESULT r = self->lpVtbl->LockRect(self, &lr, GP(2), ARG(3));
    if (SUCCEEDED(r)) stage_lock(c, o, 0, &d, GP(2), &lr, ARG(3), ARG(1));
    if (FAILED(r) || (d.Usage & D3DUSAGE_RENDERTARGET))    /* e.g. a back buffer made unlockable by MSAA */
        logf_("[d3d8] Surface::LockRect %ux%u fmt %d usage %08lX -> %08lX\n", d.Width, d.Height, d.Format, d.Usage, r);
    RETURN_STDCALL(4, (uint32_t)r);
}

void d3d8_Surface_UnlockRect(Ctx *c) {
    ComObj *o = com_obj(c, ARG(0));
    IDirect3DSurface8 *self = o->host;
    unstage_lock(o, 0);
    HRESULT r = self->lpVtbl->UnlockRect(self);
    if (SUCCEEDED(r)) d3d8_surface_uploaded(self);       /* HD texture replacement / dumping */
    RETURN_STDCALL(1, (uint32_t)r);
}

void d3d8_Texture_LockRect(Ctx *c) {
    /* this, level, D3DLOCKED_RECT*, const RECT*, flags */
    ComObj *o = com_obj(c, ARG(0));
    IDirect3DTexture8 *self = o->host;
    D3DSURFACE_DESC d;
    self->lpVtbl->GetLevelDesc(self, ARG(1), &d);
    D3DLOCKED_RECT lr;
    HRESULT r = self->lpVtbl->LockRect(self, ARG(1), &lr, GP(3), ARG(4));
    if (SUCCEEDED(r)) stage_lock(c, o, ARG(1), &d, GP(3), &lr, ARG(4), ARG(2));
    RETURN_STDCALL(5, (uint32_t)r);
}

void d3d8_Texture_UnlockRect(Ctx *c) {
    ComObj *o = com_obj(c, ARG(0));
    IDirect3DTexture8 *self = o->host;
    unstage_lock(o, ARG(1));
    HRESULT r = self->lpVtbl->UnlockRect(self, ARG(1));
    if (SUCCEEDED(r) && ARG(1) == 0) d3d8_texture_uploaded(self);
    RETURN_STDCALL(2, (uint32_t)r);
}

void d3d8_Cube_LockRect(Ctx *c) {
    /* this, face, level, D3DLOCKED_RECT*, const RECT*, flags */
    ComObj *o = com_obj(c, ARG(0));
    IDirect3DCubeTexture8 *self = o->host;
    D3DSURFACE_DESC d;
    self->lpVtbl->GetLevelDesc(self, ARG(2), &d);
    D3DLOCKED_RECT lr;
    HRESULT r = self->lpVtbl->LockRect(self, ARG(1), ARG(2), &lr, GP(4), ARG(5));
    if (SUCCEEDED(r)) stage_lock(c, o, (ARG(1) << 16) | ARG(2), &d, GP(4), &lr, ARG(5), ARG(3));
    RETURN_STDCALL(6, (uint32_t)r);
}

void d3d8_Cube_UnlockRect(Ctx *c) {
    ComObj *o = com_obj(c, ARG(0));
    IDirect3DCubeTexture8 *self = o->host;
    unstage_lock(o, (ARG(1) << 16) | ARG(2));
    RETURN_STDCALL(3, (uint32_t)self->lpVtbl->UnlockRect(self, ARG(1), ARG(2)));
}

/* Volume textures: not used by the game so far. */
void d3d8_LockBox(Ctx *c)   { fatal(c, "volume texture LockBox is not implemented yet"); }
void d3d8_UnlockBox(Ctx *c) { fatal(c, "volume texture UnlockBox is not implemented yet"); }

/* -------------------------------------------------------------- Present
 * Counts frames; RECOMP_SCREENSHOT=N saves the back buffer of every Nth frame to
 * build/shots/frame_XXXXXX.bmp (32-bit back buffers only); N,pairs also saves each following
 * frame (A/B shots with RECOMP_WIDESCREEN_AB). */

static void save_backbuffer(IDirect3DDevice8 *dev, uint32_t frame) {
    IDirect3DSurface8 *bb = NULL, *img = NULL;
    D3DSURFACE_DESC d;
    HRESULT r0 = dev->lpVtbl->GetBackBuffer(dev, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
    if (FAILED(r0)) { logf_("[d3d8] screenshot failed: GetBackBuffer %08lX\n", r0); return; }
    bb->lpVtbl->GetDesc(bb, &d);
    logf_("[d3d8] screenshot: back buffer %ux%u format %d\n", d.Width, d.Height, d.Format);
    HRESULT r1 = dev->lpVtbl->CreateImageSurface(dev, d.Width, d.Height, d.Format, &img);
    HRESULT r2 = SUCCEEDED(r1) ? dev->lpVtbl->CopyRects(dev, bb, NULL, 0, img, NULL) : E_FAIL;
    if (FAILED(r1) || FAILED(r2))
        logf_("[d3d8] screenshot failed: format %d, CreateImageSurface %08lX, CopyRects %08lX\n", d.Format, r1, r2);
    if ((d.Format == D3DFMT_X8R8G8B8 || d.Format == D3DFMT_A8R8G8B8) && SUCCEEDED(r1) && SUCCEEDED(r2)) {
        D3DLOCKED_RECT lr;
        HRESULT r3 = img->lpVtbl->LockRect(img, &lr, NULL, D3DLOCK_READONLY);
        if (FAILED(r3)) logf_("[d3d8] screenshot failed: LockRect %08lX\n", r3);
        if (SUCCEEDED(r3)) {
            char path[MAX_PATH];
            CreateDirectoryA("build/shots", NULL);
            snprintf(path, sizeof path, "build/shots/frame_%06u.bmp", frame);
            FILE *f = fopen(path, "wb");
            if (f) {
                uint32_t row = d.Width * 4, size = row * d.Height;
                BITMAPFILEHEADER fh = {0x4D42, 54 + size, 0, 0, 54};
                BITMAPINFOHEADER ih = {40, (LONG)d.Width, -(LONG)d.Height, 1, 32, BI_RGB, size, 0, 0, 0, 0};
                fwrite(&fh, sizeof fh, 1, f);
                fwrite(&ih, sizeof ih, 1, f);
                for (uint32_t y = 0; y < d.Height; y++) fwrite((uint8_t *)lr.pBits + y * lr.Pitch, row, 1, f);
                fclose(f);
                logf_("[d3d8] saved %s\n", path);
            }
            img->lpVtbl->UnlockRect(img);
        }
    }
    if (img) img->lpVtbl->Release(img);
    bb->lpVtbl->Release(bb);
}

static uint32_t draws, trace_frames = (uint32_t)-1, trace_from;
volatile uint32_t g_frame;      /* frames presented so far */
#define frame g_frame

/* decode the interesting arguments of a traced call (argument slots are still on the guest stack) */
static void trace_args(Ctx *c, const char *m) {
    if (!strcmp(m, "Device8::SetTransform") && ARG(2)) {
        const float *f = (const float *)(RAM + ARG(2));
        logf_("        state %u: [%g %g %g %g | %g %g %g %g | %g %g %g %g | %g %g %g %g] (from fn %08X, ret %08X)\n",
              ARG(1), f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9], f[10], f[11], f[12], f[13], f[14],
              f[15], c->cur_fn, M32(c->esp.d));
    } else if (!strcmp(m, "Device8::SetVertexShaderConstant") && ARG(2)) {
        const float *f = (const float *)(RAM + ARG(2));
        logf_("        c%u x%u: %g %g %g %g ...  (from fn %08X, ret %08X)\n", ARG(1), ARG(3), f[0], f[1], f[2], f[3],
              c->cur_fn, M32(c->esp.d));
    } else if (!strcmp(m, "Device8::DrawPrimitiveUP") && ARG(3)) {
        const float *f = (const float *)(RAM + ARG(3));
        logf_("        type %u, %u prims, stride %u, v0: %g %g %g %g\n", ARG(1), ARG(2), ARG(4), f[0], f[1], f[2], f[3]);
    } else if (!strcmp(m, "Device8::DrawPrimitive")) {
        logf_("        type %u, start %u, %u prims\n", ARG(1), ARG(2), ARG(3));
    } else if (!strcmp(m, "Device8::Clear")) {
        logf_("        %u rects, flags %X, color %08X, z %g, stencil %u\n", ARG(1), ARG(3), ARG(4), u2f(ARG(5)), ARG(6));
    } else if (!strcmp(m, "Device8::SetRenderState")) {
        logf_("        rs %u = %08X (%g)\n", ARG(1), ARG(2), u2f(ARG(2)));
    } else if (!strcmp(m, "Device8::SetVertexShader")) {
        logf_("        handle/FVF %08X\n", ARG(1));
    } else if (!strcmp(m, "Device8::SetRenderTarget")) {
        logf_("        target %08X depth %08X\n", ARG(1), ARG(2));
    } else if (!strcmp(m, "Device8::SetViewport") && ARG(1)) {
        const uint32_t *v = (const uint32_t *)(RAM + ARG(1));
        logf_("        %u,%u %ux%u z %g..%g\n", v[0], v[1], v[2], v[3], u2f(v[4]), u2f(v[5]));
    }
}

void d3d8_trace(Ctx *c, const char *method, HRESULT r) {
    static int failures;
    if (trace_frames == (uint32_t)-1) {
        const char *e = getenv("RECOMP_D3D_TRACE");
        trace_frames = e ? (uint32_t)atoi(e) : 0;   /* "N" or "FROM:N" */
        const char *colon = e ? strchr(e, 0x3A) : NULL;
        if (colon) { trace_from = (uint32_t)atoi(e); trace_frames = trace_from + (uint32_t)atoi(colon + 1); }
    }
    if (!strncmp(method, "Device8::Draw", 13)) draws++;
    static int census = -1;                 /* RECOMP_D3D_METHODS=1: log each method's first use */
    if (census < 0) census = getenv("RECOMP_D3D_METHODS") != NULL;
    if (census) {
        static const char *seen[512];
        static int nseen;
        int i = 0;
        while (i < nseen && seen[i] != method) i++;
        if (i == nseen && nseen < 512) {
            seen[nseen++] = method;
            logf_("[d3d8] first use, frame %u: %s\n", frame, method);
        }
        if (!strcmp(method, "Device8::CreateTexture"))
            logf_("[d3d8] CreateTexture %ux%u levels %u usage %X format %d pool %u\n", ARG(1), ARG(2), ARG(3), ARG(4),
                  ARG(5), ARG(6));
    }
    if (FAILED(r) && failures < 200) {
        failures++;
        logf_("[d3d8] frame %u: %s failed with %08lX\n", frame, method, r);
    } else if (frame >= trace_from && frame < trace_frames) {
        logf_("[d3d8] frame %u: %s -> %08lX\n", frame, method, r);
        trace_args(c, method);
    }
}

/* RECOMP_WATCH=addr,addr,...: log guest dwords (hex and float) whenever they change, per frame */
static void watch_memory(void) {
    static int n = -1;
    static uint32_t addrs[16], last[16];
    if (n < 0) {
        n = 0;
        const char *e = getenv("RECOMP_WATCH");
        while (e && *e && n < 16) {
            addrs[n] = (uint32_t)strtoul(e, (char **)&e, 16);
            last[n] = ~M32(addrs[n]);
            n++;
            if (*e == ',') e++;
        }
    }
    for (int i = 0; i < n; i++) {
        uint32_t v = M32(addrs[i]);
        if (v != last[i]) {
            logf_("[watch] frame %u: [%08X] = %08X (%g)\n", frame, addrs[i], v, u2f(v));
            last[i] = v;
        }
    }
}

/* RECOMP_FPS=N caps presentation at N frames per second (default 60; 0 = uncapped; vsync =
 * no cap here, DXVK waits for the display refresh instead - see Direct3DCreate8).
 * Windowed D3D presents immediately, while the original ran at the display refresh rate. */
static void limit_frame_rate(void) {
    static int fps = -1;
    static LARGE_INTEGER freq, next;
    if (fps < 0) {
        fps = setting_fps();
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&next);
        timeBeginPeriod(1);                     /* 1 ms Sleep granularity */
    }
    if (fps <= 0) return;
    LONGLONG period = freq.QuadPart / fps;
    next.QuadPart += period;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (now.QuadPart > next.QuadPart + period) {   /* fell behind: don't try to catch up */
        next = now;
        return;
    }
    for (;;) {
        QueryPerformanceCounter(&now);
        LONGLONG left = next.QuadPart - now.QuadPart;
        if (left <= 0) break;
        if (left * 1000 > freq.QuadPart * 2) Sleep(1);   /* sleep while > 2 ms remain, then spin */
    }
}

void d3d8_Present(Ctx *c) {
    static uint32_t every = (uint32_t)-1, pairs;
    watch_memory();
    IDirect3DDevice8 *self = com_host(c, ARG(0));
    if (every == (uint32_t)-1) {
        const char *e = getenv("RECOMP_SCREENSHOT");
        every = e ? (uint32_t)atoi(e) : 0;
        pairs = e && strstr(e, "pairs");
    }
    frame++;
    d3d8_end_scene_effects();
    if (every && (frame % every == 0 || (pairs && frame % every == 1 && frame > 1))) save_backbuffer(self, frame);
    /* frame timing for the summary: work = game + rendering (previous frame's end to this
     * Present's end, without the frame-rate limiter's wait); interval = present to present */
    static LARGE_INTEGER qf, t_prev_end, t_prev_present;
    static float work_ms[600], interval_ms[600];
    static uint32_t nt;
    if (!qf.QuadPart) QueryPerformanceFrequency(&qf);
    if (frame == 1 || frame % 600 == 0) {
        float wsum = 0, wmax = 0, imax = 0, sorted[600];
        uint32_t hitches = 0;
        for (uint32_t i = 0; i < nt; i++) {
            wsum += work_ms[i];
            wmax = fmaxf(wmax, work_ms[i]);
            imax = fmaxf(imax, interval_ms[i]);
            hitches += interval_ms[i] > 25.0f;
            sorted[i] = interval_ms[i];
        }
        for (uint32_t i = 1; i < nt; i++)       /* insertion sort, 600 values */
            for (uint32_t j = i; j > 0 && sorted[j - 1] > sorted[j]; j--) {
                float t = sorted[j]; sorted[j] = sorted[j - 1]; sorted[j - 1] = t;
            }
        logf_("[d3d8] frame %u (%u draw calls; 2D since last: %u squeezed, %u full-width; work avg %.1f max %.1f ms; "
              "interval p99 %.1f max %.1f ms, %u over 25 ms)\n", frame, draws, d3d8_hud_squeezed, d3d8_hud_full,
              nt ? wsum / nt : 0, wmax, nt ? sorted[nt * 99 / 100] : 0, imax, hitches);
        d3d8_hud_squeezed = d3d8_hud_full = 0;
        nt = 0;
    }
    draws = 0;
    HRESULT r = self->lpVtbl->Present(self, GP(1), GP(2), HOST_HWND((HWND)(uintptr_t)ARG(3)), GP(4));
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (t_prev_end.QuadPart && nt < 600) {
        work_ms[nt] = (float)(now.QuadPart - t_prev_end.QuadPart) * 1000.0f / (float)qf.QuadPart;
        interval_ms[nt] = (float)(now.QuadPart - t_prev_present.QuadPart) * 1000.0f / (float)qf.QuadPart;
        nt++;
    }
    t_prev_present = now;
    limit_frame_rate();
    QueryPerformanceCounter(&t_prev_end);
    RETURN_STDCALL(5, (uint32_t)r);
}

/* SetRenderState, with debug overrides: RECOMP_NOFOG=1 keeps fog disabled. */
void d3d8_SetRenderState(Ctx *c) {
    static int nofog = -1;
    if (nofog < 0) nofog = getenv("RECOMP_NOFOG") != NULL;
    IDirect3DDevice8 *self = com_host(c, ARG(0));
    uint32_t state = ARG(1), value = ARG(2);
    if (nofog && state == D3DRS_FOGENABLE) value = 0;
    HRESULT r = self->lpVtbl->SetRenderState(self, state, value);
    d3d8_trace(c, "Device8::SetRenderState", r);
    RETURN_STDCALL(3, (uint32_t)r);
}
