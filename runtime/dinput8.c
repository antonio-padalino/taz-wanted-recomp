/* DirectInput 8 (ANSI) on top of the host dinput8.dll, via the generic COM bridge. */
#define DIRECTINPUT_VERSION 0x0800
#include <initguid.h>
#include <dinput.h>
#include <stdlib.h>

#include "com.h"
#include "d3d9_post.h"
#include "xpad.h"

static int T_DI8, T_DIDEV8;
static IDirectInputDevice8A *keyboard;     /* the system keyboard device, for RECOMP_KEYS */

/* property "GUIDs" are usually MAKEDIPROP(n) integers, not pointers */
static const GUID *guid_or_const(uint32_t a) {
    return a < 0x10000 ? (const GUID *)(uintptr_t)a : (const GUID *)(RAM + a);
}

static void unsupported_0(Ctx *c) { RETURN_STDCALL(1, DIERR_UNSUPPORTED); }
static void unsupported_1(Ctx *c) { RETURN_STDCALL(2, DIERR_UNSUPPORTED); }
static void unsupported_2(Ctx *c) { RETURN_STDCALL(3, DIERR_UNSUPPORTED); }
static void unsupported_3(Ctx *c) { RETURN_STDCALL(4, DIERR_UNSUPPORTED); }
static void unsupported_4(Ctx *c) { RETURN_STDCALL(5, DIERR_UNSUPPORTED); }

/* ------------------------------------------------------- enumeration callbacks */

typedef struct { Ctx *c; uint32_t cb, ref; } EnumCtx;

static BOOL CALLBACK enum_devices_cb(LPCDIDEVICEINSTANCEA d, LPVOID p) {
    EnumCtx *e = p;
    DIDEVICEINSTANCEA copy = *d;                /* no pointers: same layout on 32-bit */
    uint32_t area, args[2] = {0, e->ref};
    /* the struct goes on the guest stack; its address is the first argument */
    Ctx saved = *e->c;
    e->c->esp.d -= (sizeof copy + 15) & ~15u;
    area = e->c->esp.d;
    memcpy(RAM + area, &copy, sizeof copy);
    args[0] = area;
    uint32_t r = guest_call(e->c, e->cb, 2, args);
    *e->c = saved;
    return r;
}

static BOOL CALLBACK enum_objects_cb(LPCDIDEVICEOBJECTINSTANCEA d, LPVOID p) {
    EnumCtx *e = p;
    DIDEVICEOBJECTINSTANCEA copy = *d;
    Ctx saved = *e->c;
    e->c->esp.d -= (sizeof copy + 15) & ~15u;
    uint32_t area = e->c->esp.d;
    memcpy(RAM + area, &copy, sizeof copy);
    uint32_t args[2] = {area, e->ref};
    uint32_t r = guest_call(e->c, e->cb, 2, args);
    *e->c = saved;
    return r;
}

/* ----------------------------------------------------------- IDirectInput8A */

static void di_CreateDevice(Ctx *c) {
    /* this, rguid, device**, outer */
    IDirectInput8A *self = com_host(c, ARG(0));
    IDirectInputDevice8A *dev = NULL;
    const GUID *g = GP(1);
    int pad = xpad_index(g);
    HRESULT r = pad >= 0 ? (dev = xpad_create(pad), DI_OK) : self->lpVtbl->CreateDevice(self, g, &dev, NULL);
    if (SUCCEEDED(r) && IsEqualGUID(g, &GUID_SysKeyboard)) keyboard = dev;
    logf_("[dinput8] CreateDevice(%s) -> %08lX\n",
          IsEqualGUID(g, &GUID_SysKeyboard) ? "keyboard" : IsEqualGUID(g, &GUID_SysMouse) ? "mouse" : "other", r);
    M32(ARG(2)) = SUCCEEDED(r) ? com_wrap(dev, T_DIDEV8) : 0;
    RETURN_STDCALL(4, (uint32_t)r);
}

static void di_EnumDevices(Ctx *c) {
    /* this, devType, callback, ref, flags */
    IDirectInput8A *self = com_host(c, ARG(0));
    EnumCtx e = {c, ARG(2), ARG(3)};
    /* the virtual XInput controllers first (xpad.c), always listed so a pad plugged in later works */
    DWORD type = ARG(1);
    if (type == DI8DEVCLASS_ALL || type == DI8DEVCLASS_GAMECTRL || type == DI8DEVTYPE_GAMEPAD)
        for (int i = 0; i < xpad_count(); i++) {
            DIDEVICEINSTANCEA d;
            xpad_instance(i, &d);
            if (enum_devices_cb(&d, &e) == DIENUM_STOP) RETURN_STDCALL(5, DI_OK);
        }
    RETURN_STDCALL(5, (uint32_t)self->lpVtbl->EnumDevices(self, ARG(1), enum_devices_cb, &e, ARG(4)));
}

static void di_GetDeviceStatus(Ctx *c) {
    IDirectInput8A *self = com_host(c, ARG(0));
    RETURN_STDCALL(2, (uint32_t)self->lpVtbl->GetDeviceStatus(self, (REFGUID)GP(1)));
}

static void di_RunControlPanel(Ctx *c) { RETURN_STDCALL(3, DI_OK); }
static void di_Initialize(Ctx *c)      { RETURN_STDCALL(3, DI_OK); }

static void di_FindDevice(Ctx *c) {
    IDirectInput8A *self = com_host(c, ARG(0));
    RETURN_STDCALL(4, (uint32_t)self->lpVtbl->FindDevice(self, (REFGUID)GP(1), GP(2), GP(3)));
}

static const GuestFn VT_DI8[] = {
    com_QueryInterface, com_AddRef, com_Release,
    di_CreateDevice, di_EnumDevices, di_GetDeviceStatus, di_RunControlPanel, di_Initialize, di_FindDevice,
    unsupported_4 /* EnumDevicesBySemantics */, unsupported_4 /* ConfigureDevices */,
};

/* ----------------------------------------------------- IDirectInputDevice8A */

#define SELF IDirectInputDevice8A *self = com_host(c, ARG(0))

static void dev_GetCapabilities(Ctx *c) { SELF; RETURN_STDCALL(2, (uint32_t)self->lpVtbl->GetCapabilities(self, GP(1))); }

static void dev_EnumObjects(Ctx *c) {
    SELF;
    EnumCtx e = {c, ARG(1), ARG(2)};
    RETURN_STDCALL(4, (uint32_t)self->lpVtbl->EnumObjects(self, enum_objects_cb, &e, ARG(3)));
}

static void dev_GetProperty(Ctx *c) { SELF; RETURN_STDCALL(3, (uint32_t)self->lpVtbl->GetProperty(self, guid_or_const(ARG(1)), GP(2))); }
static void dev_SetProperty(Ctx *c) { SELF; RETURN_STDCALL(3, (uint32_t)self->lpVtbl->SetProperty(self, guid_or_const(ARG(1)), GP(2))); }
/* ------------------------------------------------------------- input script
 * RECOMP_KEYS="frame:KEY[*hold],..." presses KEY (a DIK name or 0xNN scancode) at the given
 * frame for `hold` frames (default 6), on the keyboard device in both immediate and buffered
 * mode. While a script is set, the keyboard also works when the window is not focused. */

/* hold is in 1/60 s, measured in real time from the first poll that sees the press: the game
 * sometimes polls input without presenting frames (e.g. waiting for keys to be released). */
typedef struct { uint32_t frame, hold; uint8_t dik; uint8_t down_sent, up_sent; ULONGLONG start; } ScriptKey;

/* 1 while key k is pressed, starting its timer on the first call at or after its frame */
static int key_active(ScriptKey *k) {
    if (g_frame < k->frame) return 0;
    ULONGLONG now = GetTickCount64();
    if (!k->start) k->start = now;
    return now - k->start < (ULONGLONG)k->hold * 1000 / 60;
}

static ScriptKey script[256];
static int nscript = -1;

static const struct { const char *name; uint8_t dik; } DIK_NAMES[] = {
    {"ESCAPE", DIK_ESCAPE}, {"RETURN", DIK_RETURN}, {"ENTER", DIK_RETURN}, {"SPACE", DIK_SPACE},
    {"TAB", DIK_TAB}, {"BACK", DIK_BACK}, {"UP", DIK_UP}, {"DOWN", DIK_DOWN}, {"LEFT", DIK_LEFT},
    {"RIGHT", DIK_RIGHT}, {"LCONTROL", DIK_LCONTROL}, {"RCONTROL", DIK_RCONTROL}, {"LSHIFT", DIK_LSHIFT},
    {"RSHIFT", DIK_RSHIFT}, {"LMENU", DIK_LMENU}, {"ALT", DIK_LMENU}, {"F1", DIK_F1}, {"F2", DIK_F2},
    {"F3", DIK_F3}, {"F4", DIK_F4}, {"NUMPAD0", DIK_NUMPAD0}, {"NUMPADENTER", DIK_NUMPADENTER},
    {"A", DIK_A}, {"B", DIK_B}, {"C", DIK_C}, {"D", DIK_D}, {"E", DIK_E}, {"F", DIK_F}, {"G", DIK_G},
    {"H", DIK_H}, {"I", DIK_I}, {"J", DIK_J}, {"K", DIK_K}, {"L", DIK_L}, {"M", DIK_M}, {"N", DIK_N},
    {"O", DIK_O}, {"P", DIK_P}, {"Q", DIK_Q}, {"R", DIK_R}, {"S", DIK_S}, {"T", DIK_T}, {"U", DIK_U},
    {"V", DIK_V}, {"W", DIK_W}, {"X", DIK_X}, {"Y", DIK_Y}, {"Z", DIK_Z}, {"1", DIK_1}, {"2", DIK_2},
    {"3", DIK_3}, {"4", DIK_4}, {"5", DIK_5}, {"6", DIK_6}, {"7", DIK_7}, {"8", DIK_8}, {"9", DIK_9},
    {"0", DIK_0},
};

static void load_script(void) {
    if (nscript >= 0) return;
    nscript = 0;
    const char *e = getenv("RECOMP_KEYS");
    while (e && *e && nscript < 256) {
        ScriptKey k = {(uint32_t)strtoul(e, (char **)&e, 10), 6, 0, 0, 0, 0};
        if (*e++ != ':') break;
        char name[32];
        int n = 0;
        while (*e && *e != ',' && *e != '*' && n < 31) name[n++] = *e++;
        name[n] = 0;
        if (*e == '*') { e++; k.hold = (uint32_t)strtoul(e, (char **)&e, 10); }
        if (*e == ',') e++;
        if (!strncmp(name, "0x", 2)) k.dik = (uint8_t)strtoul(name, NULL, 16);
        for (size_t i = 0; i < sizeof DIK_NAMES / sizeof *DIK_NAMES && !k.dik; i++)
            if (!_stricmp(name, DIK_NAMES[i].name)) k.dik = DIK_NAMES[i].dik;
        if (!k.dik) { logf_("[dinput8] RECOMP_KEYS: unknown key \"%s\"\n", name); continue; }
        script[nscript++] = k;
    }
    if (nscript) logf_("[dinput8] input script: %d key presses\n", nscript);
}

static int scripted(IDirectInputDevice8A *dev) {
    load_script();
    return nscript > 0 && dev == keyboard;
}

static void dev_Acquire(Ctx *c) {
    SELF;
    HRESULT r = self->lpVtbl->Acquire(self);
    if (FAILED(r) && scripted(self)) r = DI_OK;        /* headless: pretend we have the keyboard */
    RETURN_STDCALL(1, (uint32_t)r);
}
static void dev_Unacquire(Ctx *c)   { SELF; RETURN_STDCALL(1, (uint32_t)self->lpVtbl->Unacquire(self)); }
static void dev_Poll(Ctx *c)        { SELF; RETURN_STDCALL(1, (uint32_t)self->lpVtbl->Poll(self)); }

static struct { uint8_t dik; uint32_t from, to; } injected[8];

/* press key `dik` from frame `at` for `frames` frames (up to 8 pending presses) */
void dinput_press(uint8_t dik, uint32_t at, uint32_t frames) {
    int slot = 0;
    for (int i = 0; i < 8; i++)
        if (!injected[i].dik || g_frame >= injected[i].to) { slot = i; break; }
    injected[slot].dik = dik;
    injected[slot].from = at;
    injected[slot].to = at + frames;
}

static void dev_GetDeviceState(Ctx *c) {
    SELF;
    HRESULT r = self->lpVtbl->GetDeviceState(self, ARG(1), GP(2));
    if (scripted(self) && ARG(2) && ARG(1) >= 256) {
        static int logged;
        if (!logged++) logf_("[dinput8] keyboard read in immediate mode (GetDeviceState)\n");
        if (FAILED(r)) { memset(RAM + ARG(2), 0, ARG(1)); r = DI_OK; }
        uint32_t f = g_frame;
        for (int i = 0; i < nscript; i++)
            if (key_active(&script[i])) M8(ARG(2) + script[i].dik) = 0x80;
    }
    /* keys pressed from code (dinput_press, e.g. the level tour confirming a dialog) */
    int pressing = 0;
    for (int i = 0; i < 8; i++)
        pressing |= injected[i].dik && g_frame >= injected[i].from && g_frame < injected[i].to;
    if (pressing && self == keyboard && ARG(2) && ARG(1) >= 256) {
        if (FAILED(r)) { memset(RAM + ARG(2), 0, ARG(1)); r = DI_OK; }
        for (int i = 0; i < 8; i++)
            if (injected[i].dik && g_frame >= injected[i].from && g_frame < injected[i].to)
                M8(ARG(2) + injected[i].dik) = 0x80;
    }
    /* F9 effects menu (d3d9_fx.c): while it is open the game sees no keys */
    if (self == keyboard && ARG(2) && ARG(1) >= 256 && SUCCEEDED(r)) fx_menu_keys(RAM + ARG(2));
    RETURN_STDCALL(3, (uint32_t)r);
}

static void dev_GetDeviceData(Ctx *c) {
    /* this, cbObjectData (20 on 32-bit: uAppData is pointer-sized), rgdod*, inOut*, flags */
    SELF;
    uint32_t gsize = ARG(1), garr = ARG(2), n = M32(ARG(3));
    DIDEVICEOBJECTDATA *host = garr && n ? calloc(n, sizeof *host) : NULL;
    DWORD inout = n;
    HRESULT r = self->lpVtbl->GetDeviceData(self, sizeof(DIDEVICEOBJECTDATA), host, &inout, ARG(4));
    if (scripted(self)) {
        static int logged;
        if (!logged++) logf_("[dinput8] keyboard read in buffered mode (GetDeviceData)\n");
        if (FAILED(r)) { inout = 0; r = DI_OK; }
        uint32_t f = g_frame;
        for (int i = 0; i < nscript && host && !(ARG(4) & DIGDD_PEEK); i++) {
            ScriptKey *k = &script[i];
            int active = key_active(k);
            int down = !k->down_sent && active, up = k->down_sent && !k->up_sent && !active;
            if ((down || up) && inout < n) {
                host[inout] = (DIDEVICEOBJECTDATA){k->dik, down ? 0x80u : 0u, GetTickCount(), 0, 0};
                inout++;
                if (down) k->down_sent = 1; else k->up_sent = 1;
            }
        }
    }
    if (host) {
        for (DWORD i = 0; i < inout; i++) {
            uint32_t g = garr + i * gsize;
            M32(g) = host[i].dwOfs;
            M32(g + 4) = host[i].dwData;
            M32(g + 8) = host[i].dwTimeStamp;
            M32(g + 12) = host[i].dwSequence;
            if (gsize >= 20) M32(g + 16) = (uint32_t)host[i].uAppData;
        }
        free(host);
    }
    M32(ARG(3)) = inout;
    RETURN_STDCALL(5, (uint32_t)r);
}

static void dev_SetDataFormat(Ctx *c) {
    /* 32-bit DIDATAFORMAT: size, objSize, flags, dataSize, numObjs, rgodf*;
       32-bit DIOBJECTDATAFORMAT: pguid*, ofs, type, flags */
    SELF;
    uint32_t g = ARG(1), nobj = M32(g + 16), objs = M32(g + 20), objsize = M32(g + 4);
    DIOBJECTDATAFORMAT *o = calloc(nobj ? nobj : 1, sizeof *o);
    for (uint32_t i = 0; i < nobj; i++) {
        uint32_t e = objs + i * objsize;
        o[i].pguid = M32(e) ? (const GUID *)(RAM + M32(e)) : NULL;
        o[i].dwOfs = M32(e + 4);
        o[i].dwType = M32(e + 8);
        o[i].dwFlags = M32(e + 12);
    }
    DIDATAFORMAT f = {sizeof f, sizeof *o, M32(g + 8), M32(g + 12), nobj, o};
    HRESULT r = self->lpVtbl->SetDataFormat(self, &f);
    free(o);                                    /* DirectInput copies the format */
    RETURN_STDCALL(2, (uint32_t)r);
}

static void dev_SetEventNotification(Ctx *c) {
    SELF;
    RETURN_STDCALL(2, (uint32_t)self->lpVtbl->SetEventNotification(self, (HANDLE)(uintptr_t)ARG(1)));
}

static void dev_SetCooperativeLevel(Ctx *c) {
    SELF;
    RETURN_STDCALL(3, (uint32_t)self->lpVtbl->SetCooperativeLevel(self, (HWND)(uintptr_t)ARG(1), ARG(2)));
}

static void dev_GetObjectInfo(Ctx *c) { SELF; RETURN_STDCALL(4, (uint32_t)self->lpVtbl->GetObjectInfo(self, GP(1), ARG(2), ARG(3))); }
static void dev_GetDeviceInfo(Ctx *c) { SELF; RETURN_STDCALL(2, (uint32_t)self->lpVtbl->GetDeviceInfo(self, GP(1))); }
static void dev_RunControlPanel(Ctx *c) { RETURN_STDCALL(3, DI_OK); }
static void dev_Initialize(Ctx *c)      { RETURN_STDCALL(4, DI_OK); }
static void dev_GetForceFeedbackState(Ctx *c) { RETURN_STDCALL(2, DIERR_UNSUPPORTED); }
static void dev_SendForceFeedbackCommand(Ctx *c) { RETURN_STDCALL(2, DIERR_UNSUPPORTED); }

static const GuestFn VT_DIDEV8[] = {
    com_QueryInterface, com_AddRef, com_Release,
    dev_GetCapabilities, dev_EnumObjects, dev_GetProperty, dev_SetProperty, dev_Acquire, dev_Unacquire,
    dev_GetDeviceState, dev_GetDeviceData, dev_SetDataFormat, dev_SetEventNotification,
    dev_SetCooperativeLevel, dev_GetObjectInfo, dev_GetDeviceInfo, dev_RunControlPanel, dev_Initialize,
    unsupported_4 /* CreateEffect */, unsupported_3 /* EnumEffects */, unsupported_2 /* GetEffectInfo */,
    dev_GetForceFeedbackState, dev_SendForceFeedbackCommand, unsupported_3 /* EnumCreatedEffectObjects */,
    unsupported_1 /* Escape */, dev_Poll, unsupported_4 /* SendDeviceData */,
    unsupported_4 /* EnumEffectsInFile */, unsupported_4 /* WriteEffectToFile */,
    unsupported_3 /* BuildActionMap */, unsupported_3 /* SetActionMap */, unsupported_1 /* GetImageInfo */,
};

_Static_assert(sizeof VT_DI8 / sizeof *VT_DI8 == 11, "IDirectInput8A has 11 methods");
_Static_assert(sizeof VT_DIDEV8 / sizeof *VT_DIDEV8 == 32, "IDirectInputDevice8A has 32 methods");

/* ------------------------------------------------------------------- entry */

IMPORT(DINPUT8, DirectInput8Create) {
    /* hinst, version, riid, out**, outer */
    static int registered;
    if (!registered) {
        T_DI8 = com_register_type("IDirectInput8A", &IID_IDirectInput8A, 11, VT_DI8);
        T_DIDEV8 = com_register_type("IDirectInputDevice8A", &IID_IDirectInputDevice8A, 32, VT_DIDEV8);
        registered = 1;
    }
    IDirectInput8A *di = NULL;
    HRESULT r = DirectInput8Create(GetModuleHandleA(NULL), ARG(1), &IID_IDirectInput8A, (void **)&di, NULL);
    logf_("[dinput8] DirectInput8Create(version %04X) -> %08lX\n", ARG(1), r);
    if (ARG(3)) M32(ARG(3)) = SUCCEEDED(r) ? com_wrap(di, T_DI8) : 0;
    RETURN_STDCALL(5, (uint32_t)r);
}
