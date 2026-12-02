/* Virtual DirectInput game controllers backed by XInput (Xbox pads; the Steam Deck under Steam
 * Input / Proton). The game's own joystick code (TAZ.EXE 0x57B0E0 enumeration, 0x57BB20
 * reading, 0x57BE60 input codes) supports 6 analog axes, 32 buttons and POV hats per device and
 * matches each player's device by the instance GUID stored in taz.dat; these devices give it a
 * fixed GUID per XInput slot and a fixed layout, so the launcher can write a ready-made mapping.
 *
 * Layout (DIJOYSTATE): lX/lY = left stick (the d-pad pushes it fully too, so menus and walking
 * work on either), lRx/lRy = right stick; buttons 0 A, 1 B, 2 X, 3 Y, 4 LB, 5 RB, 6 Back,
 * 7 Start, 8 left stick, 9 right stick, 10 LT, 11 RT, 12-15 d-pad up/right/down/left; POV 0 =
 * d-pad. The game applies a 35% dead zone per axis (0x57B990) and rescales beyond it; the sticks
 * get a small radial dead zone here and are lifted past the game's, so the full stick travel is
 * usable.
 *
 * RECOMP_PAD="frame:BUTTON[*hold],..." presses pad 1 buttons for tests (A B X Y LB RB BACK START
 * LS RS LT RT UP DOWN LEFT RIGHT, or LX+ LX- LY+ LY- RX+ RX- RY+ RY- for full stick deflections). */
#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>
#include <xinput.h>

#include "d3d9_post.h"
#include "runtime.h"
#include "xpad.h"

#define NPADS 2
#define NAXES 4
#define NBUTTONS 16
#define AXIS_MAX 65535
#define GAME_DEADZONE 0.36f     /* just past the game's own 35% */
#define STICK_DEADZONE 0.12f    /* radial, ours */

/* {7A2D5450-4144-4D50-5849-4E5055540001+n}: "TPAD", "XINPUT" */
static GUID pad_guid(int n) {
    GUID g = {0x7A2D5450, 0x4144, 0x4D50, {0x58, 0x49, 0x4E, 0x50, 0x55, 0x54, 0x00, (BYTE)(1 + n)}};
    return g;
}
static const GUID PRODUCT = {0x7A2D5450, 0x4144, 0x4D50, {0x58, 0x49, 0x4E, 0x50, 0x55, 0x54, 0x00, 0x00}};

int xpad_index(const GUID *g) {
    for (int i = 0; i < NPADS; i++) {
        GUID p = pad_guid(i);
        if (g && IsEqualGUID(g, &p)) return i;
    }
    return -1;
}

int xpad_count(void) { return NPADS; }

void xpad_instance(int n, DIDEVICEINSTANCEA *d) {
    memset(d, 0, sizeof *d);
    d->dwSize = sizeof *d;
    d->guidInstance = pad_guid(n);
    d->guidProduct = PRODUCT;
    d->dwDevType = DI8DEVTYPE_GAMEPAD | (DI8DEVTYPEGAMEPAD_STANDARD << 8);
    snprintf(d->tszInstanceName, sizeof d->tszInstanceName, "Controller %d (XInput)", n + 1);
    snprintf(d->tszProductName, sizeof d->tszProductName, "Xbox-style controller (XInput)");
}

/* ------------------------------------------------------------------ XInput */

typedef DWORD(WINAPI *XInputGetStateFn)(DWORD, XINPUT_STATE *);

static XInputGetStateFn xinput_get(void) {
    static XInputGetStateFn fn;
    static int tried;
    if (!tried) {
        tried = 1;
        const char *dlls[] = {"xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll"};
        for (int i = 0; i < 3 && !fn; i++) {
            HMODULE m = LoadLibraryA(dlls[i]);
            if (m) fn = (XInputGetStateFn)(void *)GetProcAddress(m, "XInputGetState");
            if (fn) logf_("[xpad] using %s\n", dlls[i]);
        }
        if (!fn) logf_("[xpad] no XInput DLL: controllers unavailable\n");
    }
    return fn;
}

/* Controller n is the n-th connected XInput slot, not slot n: Steam's virtual pads (Steam
 * Controller, PlayStation pads under Steam Input) need not start at slot 0. Polling an empty slot
 * is slow (about a millisecond), so the slots are scanned at most once a second. */
static int slot_of[NPADS] = {-1, -1};
static int rescan_now = 1;

static int xinput_slot(int n) {
    static ULONGLONG next;
    static int logged_none, last_count = -1;
    ULONGLONG now = GetTickCount64();
    XInputGetStateFn get = xinput_get();
    if (get && (rescan_now || now >= next) && (slot_of[n] < 0 || rescan_now)) {
        rescan_now = 0;
        next = now + 1000;
        int count = 0;
        slot_of[0] = slot_of[1] = -1;
        for (DWORD i = 0; i < 4 && count < NPADS; i++) {
            XINPUT_STATE s;
            if (get(i, &s) == ERROR_SUCCESS) slot_of[count++] = (int)i;
        }
        if (count != last_count) {
            if (count) logf_("[xpad] %d XInput controller(s): controller 1 = slot %d\n", count, slot_of[0]);
            else if (!logged_none++)
                logf_("[xpad] no XInput controller visible (a Steam Controller or a PlayStation pad only appears "
                      "when the game is started from Steam)\n");
            last_count = count;
        }
    }
    return slot_of[n];
}

/* ------------------------------------------------------------- test script */

typedef struct { uint32_t frame, hold; WORD buttons; int8_t axis, dir; ULONGLONG start; } PadKey;
static PadKey script[128];
static int nscript = -1;

static const struct { const char *name; WORD bit; int8_t axis, dir; } PAD_NAMES[] = {
    {"A", XINPUT_GAMEPAD_A}, {"B", XINPUT_GAMEPAD_B}, {"X", XINPUT_GAMEPAD_X}, {"Y", XINPUT_GAMEPAD_Y},
    {"LB", XINPUT_GAMEPAD_LEFT_SHOULDER}, {"RB", XINPUT_GAMEPAD_RIGHT_SHOULDER},
    {"BACK", XINPUT_GAMEPAD_BACK}, {"START", XINPUT_GAMEPAD_START},
    {"LS", XINPUT_GAMEPAD_LEFT_THUMB}, {"RS", XINPUT_GAMEPAD_RIGHT_THUMB},
    {"UP", XINPUT_GAMEPAD_DPAD_UP}, {"DOWN", XINPUT_GAMEPAD_DPAD_DOWN},
    {"LEFT", XINPUT_GAMEPAD_DPAD_LEFT}, {"RIGHT", XINPUT_GAMEPAD_DPAD_RIGHT},
    {"LT", 0, 4, 1}, {"RT", 0, 5, 1},
    {"LX+", 0, 0, 1}, {"LX-", 0, 0, -1}, {"LY+", 0, 1, 1}, {"LY-", 0, 1, -1},
    {"RX+", 0, 2, 1}, {"RX-", 0, 2, -1}, {"RY+", 0, 3, 1}, {"RY-", 0, 3, -1},
};

static void load_script(void) {
    if (nscript >= 0) return;
    nscript = 0;
    const char *e = getenv("RECOMP_PAD");
    while (e && *e && nscript < 128) {
        PadKey k = {(uint32_t)strtoul(e, (char **)&e, 10), 6, 0, -1, 0, 0};
        if (*e++ != ':') break;
        char name[16];
        int n = 0;
        while (*e && *e != ',' && *e != '*' && n < 15) name[n++] = *e++;
        name[n] = 0;
        if (*e == '*') { e++; k.hold = (uint32_t)strtoul(e, (char **)&e, 10); }
        if (*e == ',') e++;
        int found = 0;
        for (size_t i = 0; i < sizeof PAD_NAMES / sizeof *PAD_NAMES; i++)
            if (!_stricmp(name, PAD_NAMES[i].name)) {
                k.buttons = PAD_NAMES[i].bit;
                k.axis = PAD_NAMES[i].bit ? -1 : PAD_NAMES[i].axis;
                k.dir = PAD_NAMES[i].dir;
                found = 1;
            }
        if (!found) { logf_("[xpad] RECOMP_PAD: unknown button \"%s\"\n", name); continue; }
        script[nscript++] = k;
    }
    if (nscript) logf_("[xpad] pad script: %d presses\n", nscript);
}

static int script_state(XINPUT_STATE *s) {
    load_script();
    if (!nscript) return 0;
    memset(s, 0, sizeof *s);
    ULONGLONG now = GetTickCount64();
    for (int i = 0; i < nscript; i++) {
        PadKey *k = &script[i];
        if (g_frame < k->frame) continue;
        if (!k->start) k->start = now;
        if (now - k->start >= (ULONGLONG)k->hold * 1000 / 60) continue;
        s->Gamepad.wButtons |= k->buttons;
        SHORT full = k->dir > 0 ? 32767 : -32768;
        switch (k->axis) {
        case 0: s->Gamepad.sThumbLX = full; break;
        case 1: s->Gamepad.sThumbLY = full; break;
        case 2: s->Gamepad.sThumbRX = full; break;
        case 3: s->Gamepad.sThumbRY = full; break;
        case 4: s->Gamepad.bLeftTrigger = 255; break;
        case 5: s->Gamepad.bRightTrigger = 255; break;
        }
    }
    return 1;
}

/* --------------------------------------------------------- the device object */

typedef struct {
    IDirectInputDevice8AVtbl *lpVtbl;
    LONG refs;
    int pad;
    HWND hwnd;
    int logged;
} Pad;

#define PAD(p) ((Pad *)(p))

static HRESULT WINAPI p_QueryInterface(IDirectInputDevice8A *self, REFIID iid, void **out) {
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &IID_IDirectInputDevice8A)) {
        *out = self;
        PAD(self)->refs++;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI p_AddRef(IDirectInputDevice8A *self) { return (ULONG)++PAD(self)->refs; }
static ULONG WINAPI p_Release(IDirectInputDevice8A *self) {
    LONG n = --PAD(self)->refs;
    if (n == 0) free(self);
    return (ULONG)n;
}

static HRESULT WINAPI p_GetCapabilities(IDirectInputDevice8A *self, LPDIDEVCAPS caps) {
    if (!caps || caps->dwSize < 0x2C) return DIERR_INVALIDPARAM;
    DWORD size = caps->dwSize;
    memset(caps, 0, size);
    caps->dwSize = size;
    caps->dwFlags = DIDC_ATTACHED | DIDC_EMULATED;
    caps->dwDevType = DI8DEVTYPE_GAMEPAD | (DI8DEVTYPEGAMEPAD_STANDARD << 8);
    caps->dwAxes = NAXES;
    caps->dwButtons = NBUTTONS;
    caps->dwPOVs = 1;
    return DI_OK;
}

static const GUID *const AXIS_GUIDS[NAXES] = {&GUID_XAxis, &GUID_YAxis, &GUID_RxAxis, &GUID_RyAxis};
static const DWORD AXIS_OFS[NAXES] = {DIJOFS_X, DIJOFS_Y, DIJOFS_RX, DIJOFS_RY};

/* object n: axes, then buttons, then the POV */
static int object_info(int n, DIDEVICEOBJECTINSTANCEA *o) {
    memset(o, 0, sizeof *o);
    o->dwSize = sizeof *o;
    if (n < NAXES) {
        o->guidType = *AXIS_GUIDS[n];
        o->dwOfs = AXIS_OFS[n];
        o->dwType = DIDFT_ABSAXIS | DIDFT_MAKEINSTANCE(n);
        o->dwFlags = DIDOI_ASPECTPOSITION;
        static const char *names[NAXES] = {"Left stick X", "Left stick Y", "Right stick X", "Right stick Y"};
        strcpy(o->tszName, names[n]);
        return 1;
    }
    n -= NAXES;
    if (n < NBUTTONS) {
        o->guidType = GUID_Button;
        o->dwOfs = DIJOFS_BUTTON(n);
        o->dwType = DIDFT_PSHBUTTON | DIDFT_MAKEINSTANCE(n);
        static const char *names[NBUTTONS] = {"A", "B", "X", "Y", "LB", "RB", "Back", "Start", "Left stick",
                                              "Right stick", "LT", "RT", "D-pad up", "D-pad right",
                                              "D-pad down", "D-pad left"};
        strcpy(o->tszName, names[n]);
        return 1;
    }
    if (n == NBUTTONS) {
        o->guidType = GUID_POV;
        o->dwOfs = DIJOFS_POV(0);
        o->dwType = DIDFT_POV | DIDFT_MAKEINSTANCE(0);
        strcpy(o->tszName, "D-pad");
        return 1;
    }
    return 0;
}

static HRESULT WINAPI p_EnumObjects(IDirectInputDevice8A *self, LPDIENUMDEVICEOBJECTSCALLBACKA cb, LPVOID ref,
                                    DWORD flags) {
    DIDEVICEOBJECTINSTANCEA o;
    for (int n = 0; object_info(n, &o); n++) {
        DWORD kind = DIDFT_GETTYPE(o.dwType);
        if (flags != DIDFT_ALL && !(kind & flags)) continue;
        if (cb(&o, ref) == DIENUM_STOP) break;
    }
    return DI_OK;
}

static HRESULT WINAPI p_GetProperty(IDirectInputDevice8A *self, REFGUID prop, LPDIPROPHEADER h) {
    if ((uintptr_t)prop == (uintptr_t)DIPROP_RANGE && h && h->dwSize >= sizeof(DIPROPRANGE)) {
        ((DIPROPRANGE *)h)->lMin = 0;
        ((DIPROPRANGE *)h)->lMax = AXIS_MAX;
        return DI_OK;
    }
    if ((uintptr_t)prop == (uintptr_t)DIPROP_DEADZONE && h && h->dwSize >= sizeof(DIPROPDWORD)) {
        ((DIPROPDWORD *)h)->dwData = 0;
        return DI_OK;
    }
    return DIERR_UNSUPPORTED;
}

static HRESULT WINAPI p_SetProperty(IDirectInputDevice8A *self, REFGUID prop, LPCDIPROPHEADER h) { return DI_OK; }
static HRESULT WINAPI p_Acquire(IDirectInputDevice8A *self) { return DI_OK; }
static HRESULT WINAPI p_Unacquire(IDirectInputDevice8A *self) { return DI_OK; }

/* one stick, both axes: radial dead zone, then each axis lifted past the game's dead zone.
 * gain > 1 goes past the axis range on purpose: the engine does not clamp calibrated axes
 * (0x57BB20 / 0x57BE60), so the right stick turns the camera a little faster than full range. */
#define CAMERA_GAIN 1.2f
static void stick(SHORT sx, SHORT sy, LONG *ox, LONG *oy, float gain) {
    float x = sx / 32767.0f, y = -sy / 32767.0f;        /* DirectInput: +y is down */
    float m = sqrtf(x * x + y * y);
    if (m < STICK_DEADZONE) { x = y = 0; }
    else {
        float k = (fminf(m, 1.0f) - STICK_DEADZONE) / (1.0f - STICK_DEADZONE) / m;
        x *= k;
        y *= k;
    }
    float v[2] = {x, y};
    LONG *o[2] = {ox, oy};
    for (int i = 0; i < 2; i++) {
        float a = fabsf(v[i]);
        float lifted = a < 1e-4f ? 0 : GAME_DEADZONE + (1.0f - GAME_DEADZONE) * fminf(a, 1.0f);
        lifted *= gain;
        if (v[i] < 0) lifted = -lifted;
        *o[i] = (LONG)lroundf((lifted + 1.0f) * 0.5f * AXIS_MAX);
    }
}

static int focused(HWND hwnd) {
    HWND f = GetForegroundWindow();
    if (!f) return 0;
    DWORD pid = 0;
    GetWindowThreadProcessId(f, &pid);
    return pid == GetCurrentProcessId();
}

/* Keyboard too: with a controller selected the game binds only the joystick for that player, so
 * the player's keys (kept in the same taz.dat block, loaded at 0x6A5D38 / 0x6A5DC8: dwords
 * [4..0x11] = DIK + [0x12], [0x14..0x21] = the controller input of each action) are merged into
 * this controller's state: buttons pressed, axes pushed fully. */
static const uint32_t PLAYER_BLOCK[2] = {0x6A5D38, 0x6A5DC8};

/* the engine's keyboard state, read just before the joysticks each frame (0x57BB20) */
#define ENGINE_KEYS 0x751438

static int key_down(uint32_t dik) { return dik < 256 && (M8(ENGINE_KEYS + dik) & 0x80); }

static void merge_keyboard(Pad *p, DIJOYSTATE *js) {
    GUID mine = pad_guid(p->pad);
    for (int pl = 0; pl < 2; pl++) {
        uint32_t b = PLAYER_BLOCK[pl];
        if (memcmp(RAM + b, &mine, sizeof mine)) continue;
        uint32_t base = M32(b + 4 * 0x12);
        for (int a = 0; a < 14; a++) {
            if (!key_down(M32(b + 4 * (4 + a)) - base)) continue;
            uint32_t in = M32(b + 4 * (0x14 + a));
            if (in >= 1 && in <= 32) js->rgbButtons[in - 1] = 0x80;
            else if (in >= 0x21 && in < 0x21 + NAXES) {
                /* actions in pairs: left/right, forward/back, camera left/right (a = 10, 11) */
                int negative = a == 0 || a == 2 || a == 10;
                LONG *axes[NAXES] = {&js->lX, &js->lY, &js->lRx, &js->lRy};
                *axes[in - 0x21] = negative ? 0 : AXIS_MAX;
            }
        }
    }
}

/* Right stick up/down (-1..1, up positive) of each controller, for the vertical camera
 * (game_options.c): the game itself never reads the right stick's Y axis. */
static float look_y[NPADS];

float xpad_look_y(int player) {
    if (player < 0 || player > 1) return 0;
    for (int n = 0; n < NPADS; n++) {
        GUID g = pad_guid(n);
        if (!memcmp(RAM + PLAYER_BLOCK[player], &g, sizeof g)) return look_y[n];
    }
    return 0;
}

static HRESULT WINAPI p_GetDeviceState(IDirectInputDevice8A *self, DWORD size, LPVOID data) {
    if (!data || size < sizeof(DIJOYSTATE)) return DIERR_INVALIDPARAM;
    Pad *p = PAD(self);
    DIJOYSTATE *js = data;
    memset(data, 0, size);
    js->lX = js->lY = js->lRx = js->lRy = AXIS_MAX / 2 + 1;
    js->lZ = js->lRz = AXIS_MAX / 2 + 1;
    for (int i = 0; i < 4; i++) js->rgdwPOV[i] = 0xFFFFFFFF;

    XINPUT_STATE s;
    int ok;
    if (p->pad == 0 && script_state(&s)) ok = 1;
    else {
        int slot = xinput_slot(p->pad);
        XInputGetStateFn get = xinput_get();
        ok = 0;
        if (get && slot >= 0 && focused(p->hwnd)) {
            ok = get((DWORD)slot, &s) == ERROR_SUCCESS;
            if (!ok) rescan_now = 1;                    /* unplugged: look again */
        }
    }
    look_y[p->pad] = 0;
    if (!ok) goto keyboard;                             /* unplugged / not focused: centred, nothing held */
    if (!p->logged++) logf_("[xpad] controller %d active\n", p->pad + 1);

    XINPUT_GAMEPAD *g = &s.Gamepad;
    WORD b = g->wButtons;
    if (p->pad == 0 && fx_menu_pad(b)) goto keyboard;   /* the F9 effects menu has the pad (L3+R3) */
    stick(g->sThumbLX, g->sThumbLY, &js->lX, &js->lY, 1.0f);
    /* F9 menu "Invert camera stick" (on by default): the right stick turns the camera the other way */
    SHORT rx = g->sThumbRX;
    if (fx_get(FX_CAM_INVERT)) rx = rx == -32768 ? 32767 : (SHORT)-rx;
    stick(rx, g->sThumbRY, &js->lRx, &js->lRy, CAMERA_GAIN);
    {
        /* radial dead zone, like the turning axis, so diagonals tilt in proportion (the response
         * curve in game_options.c keeps the small Y of a sideways push from drifting the camera) */
        float x = g->sThumbRX / 32767.0f, y = g->sThumbRY / 32767.0f;
        float m = sqrtf(x * x + y * y);
        look_y[p->pad] = m < STICK_DEADZONE ? 0 : y * (fminf(m, 1.0f) - STICK_DEADZONE) / (1.0f - STICK_DEADZONE) / m;
    }
    int up = !!(b & XINPUT_GAMEPAD_DPAD_UP), down = !!(b & XINPUT_GAMEPAD_DPAD_DOWN);
    int left = !!(b & XINPUT_GAMEPAD_DPAD_LEFT), right = !!(b & XINPUT_GAMEPAD_DPAD_RIGHT);
    if (left != right) js->lX = left ? 0 : AXIS_MAX;
    if (up != down) js->lY = up ? 0 : AXIS_MAX;

    static const WORD BITS[10] = {XINPUT_GAMEPAD_A, XINPUT_GAMEPAD_B, XINPUT_GAMEPAD_X, XINPUT_GAMEPAD_Y,
                                  XINPUT_GAMEPAD_LEFT_SHOULDER, XINPUT_GAMEPAD_RIGHT_SHOULDER,
                                  XINPUT_GAMEPAD_BACK, XINPUT_GAMEPAD_START, XINPUT_GAMEPAD_LEFT_THUMB,
                                  XINPUT_GAMEPAD_RIGHT_THUMB};
    for (int i = 0; i < 10; i++) js->rgbButtons[i] = (b & BITS[i]) ? 0x80 : 0;
    js->rgbButtons[10] = g->bLeftTrigger > 60 ? 0x80 : 0;
    js->rgbButtons[11] = g->bRightTrigger > 60 ? 0x80 : 0;
    js->rgbButtons[12] = up ? 0x80 : 0;
    js->rgbButtons[13] = right ? 0x80 : 0;
    js->rgbButtons[14] = down ? 0x80 : 0;
    js->rgbButtons[15] = left ? 0x80 : 0;
    int dx = right - left, dy = down - up;
    if (dx || dy) {
        static const DWORD POV[3][3] = {{31500, 0, 4500}, {27000, 0xFFFFFFFF, 9000}, {22500, 18000, 13500}};
        js->rgdwPOV[0] = POV[dy + 1][dx + 1];
    }
keyboard:
    merge_keyboard(p, js);
    return DI_OK;
}

static HRESULT WINAPI p_GetDeviceData(IDirectInputDevice8A *self, DWORD cb, LPDIDEVICEOBJECTDATA d, LPDWORD n,
                                      DWORD flags) {
    if (n) *n = 0;                                      /* no buffered data */
    return DI_OK;
}
static HRESULT WINAPI p_SetDataFormat(IDirectInputDevice8A *self, LPCDIDATAFORMAT f) {
    if (f && f->dwDataSize < sizeof(DIJOYSTATE))
        logf_("[xpad] unexpected data format (%lu bytes)\n", f->dwDataSize);
    return DI_OK;
}
static HRESULT WINAPI p_SetEventNotification(IDirectInputDevice8A *self, HANDLE e) { return DI_OK; }
static HRESULT WINAPI p_SetCooperativeLevel(IDirectInputDevice8A *self, HWND w, DWORD flags) {
    PAD(self)->hwnd = w;
    return DI_OK;
}
static HRESULT WINAPI p_GetObjectInfo(IDirectInputDevice8A *self, LPDIDEVICEOBJECTINSTANCEA o, DWORD obj,
                                      DWORD how) {
    DIDEVICEOBJECTINSTANCEA info;
    for (int n = 0; object_info(n, &info); n++) {
        if ((how == DIPH_BYOFFSET && info.dwOfs == obj) || (how == DIPH_BYID && info.dwType == obj)) {
            DWORD size = o->dwSize;
            memcpy(o, &info, size < sizeof info ? size : sizeof info);
            o->dwSize = size;
            return DI_OK;
        }
    }
    return DIERR_OBJECTNOTFOUND;
}
static HRESULT WINAPI p_GetDeviceInfo(IDirectInputDevice8A *self, LPDIDEVICEINSTANCEA d) {
    DIDEVICEINSTANCEA i;
    xpad_instance(PAD(self)->pad, &i);
    DWORD size = d->dwSize;
    memcpy(d, &i, size < sizeof i ? size : sizeof i);
    d->dwSize = size;
    return DI_OK;
}
static HRESULT WINAPI p_RunControlPanel(IDirectInputDevice8A *self, HWND w, DWORD f) { return DI_OK; }
static HRESULT WINAPI p_Initialize(IDirectInputDevice8A *self, HINSTANCE h, DWORD v, REFGUID g) { return DI_OK; }
static HRESULT WINAPI p_CreateEffect(IDirectInputDevice8A *self, REFGUID g, LPCDIEFFECT e, LPDIRECTINPUTEFFECT *o,
                                     LPUNKNOWN u) { return DIERR_UNSUPPORTED; }
static HRESULT WINAPI p_EnumEffects(IDirectInputDevice8A *self, LPDIENUMEFFECTSCALLBACKA cb, LPVOID r, DWORD t) {
    return DI_OK;
}
static HRESULT WINAPI p_GetEffectInfo(IDirectInputDevice8A *self, LPDIEFFECTINFOA i, REFGUID g) {
    return DIERR_UNSUPPORTED;
}
static HRESULT WINAPI p_GetForceFeedbackState(IDirectInputDevice8A *self, LPDWORD s) { return DIERR_UNSUPPORTED; }
static HRESULT WINAPI p_SendForceFeedbackCommand(IDirectInputDevice8A *self, DWORD f) { return DIERR_UNSUPPORTED; }
static HRESULT WINAPI p_EnumCreatedEffectObjects(IDirectInputDevice8A *self, LPDIENUMCREATEDEFFECTOBJECTSCALLBACK cb,
                                                 LPVOID r, DWORD f) { return DI_OK; }
static HRESULT WINAPI p_Escape(IDirectInputDevice8A *self, LPDIEFFESCAPE e) { return DIERR_UNSUPPORTED; }
static HRESULT WINAPI p_Poll(IDirectInputDevice8A *self) { return DI_NOEFFECT; }
static HRESULT WINAPI p_SendDeviceData(IDirectInputDevice8A *self, DWORD cb, LPCDIDEVICEOBJECTDATA d, LPDWORD n,
                                       DWORD f) { return DIERR_UNSUPPORTED; }
static HRESULT WINAPI p_EnumEffectsInFile(IDirectInputDevice8A *self, LPCSTR f, LPDIENUMEFFECTSINFILECALLBACK cb,
                                          LPVOID r, DWORD fl) { return DIERR_UNSUPPORTED; }
static HRESULT WINAPI p_WriteEffectToFile(IDirectInputDevice8A *self, LPCSTR f, DWORD n, LPDIFILEEFFECT e,
                                          DWORD fl) { return DIERR_UNSUPPORTED; }
static HRESULT WINAPI p_BuildActionMap(IDirectInputDevice8A *self, LPDIACTIONFORMATA a, LPCSTR u, DWORD f) {
    return DIERR_UNSUPPORTED;
}
static HRESULT WINAPI p_SetActionMap(IDirectInputDevice8A *self, LPDIACTIONFORMATA a, LPCSTR u, DWORD f) {
    return DIERR_UNSUPPORTED;
}
static HRESULT WINAPI p_GetImageInfo(IDirectInputDevice8A *self, LPDIDEVICEIMAGEINFOHEADERA h) {
    return DIERR_UNSUPPORTED;
}

static IDirectInputDevice8AVtbl VTBL = {
    p_QueryInterface, p_AddRef, p_Release, p_GetCapabilities, p_EnumObjects, p_GetProperty, p_SetProperty,
    p_Acquire, p_Unacquire, p_GetDeviceState, p_GetDeviceData, p_SetDataFormat, p_SetEventNotification,
    p_SetCooperativeLevel, p_GetObjectInfo, p_GetDeviceInfo, p_RunControlPanel, p_Initialize, p_CreateEffect,
    p_EnumEffects, p_GetEffectInfo, p_GetForceFeedbackState, p_SendForceFeedbackCommand,
    p_EnumCreatedEffectObjects, p_Escape, p_Poll, p_SendDeviceData, p_EnumEffectsInFile, p_WriteEffectToFile,
    p_BuildActionMap, p_SetActionMap, p_GetImageInfo,
};

IDirectInputDevice8A *xpad_create(int n) {
    Pad *p = calloc(1, sizeof *p);
    p->lpVtbl = &VTBL;
    p->refs = 1;
    p->pad = n;
    xinput_get();
    logf_("[xpad] controller %d device created\n", n + 1);
    return (IDirectInputDevice8A *)p;
}
