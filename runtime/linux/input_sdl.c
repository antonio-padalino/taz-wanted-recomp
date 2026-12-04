/* Linux build: input on SDL2.
 *
 *  - DirectInput8Create: the system keyboard and mouse as IDirectInputDevice8A objects, read
 *    immediately (keyboard state, accumulated mouse motion) or buffered (key/button events),
 *    which is what dinput8.c's bridge forwards the guest's calls to;
 *  - XInputGetState (the "xinput1_4.dll" pseudo-module of LoadLibraryA): SDL game controllers,
 *    for xpad.c's virtual DirectInput pads. On a Steam Deck under Steam, the built-in controls
 *    arrive as Steam Input's virtual Xbox pad. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL2/SDL.h>
#include <windows.h>
#include <dinput.h>
#include <xinput.h>

#include "sdl_host.h"

/* ------------------------------------------------------------ scan codes */

int sdl_to_dik(SDL_Scancode sc) {
    static const struct { SDL_Scancode sc; uint8_t dik; } MAP[] = {
        {SDL_SCANCODE_ESCAPE, DIK_ESCAPE}, {SDL_SCANCODE_1, DIK_1}, {SDL_SCANCODE_2, DIK_2}, {SDL_SCANCODE_3, DIK_3},
        {SDL_SCANCODE_4, DIK_4}, {SDL_SCANCODE_5, DIK_5}, {SDL_SCANCODE_6, DIK_6}, {SDL_SCANCODE_7, DIK_7},
        {SDL_SCANCODE_8, DIK_8}, {SDL_SCANCODE_9, DIK_9}, {SDL_SCANCODE_0, DIK_0}, {SDL_SCANCODE_MINUS, DIK_MINUS},
        {SDL_SCANCODE_EQUALS, DIK_EQUALS}, {SDL_SCANCODE_BACKSPACE, DIK_BACK}, {SDL_SCANCODE_TAB, DIK_TAB},
        {SDL_SCANCODE_Q, DIK_Q}, {SDL_SCANCODE_W, DIK_W}, {SDL_SCANCODE_E, DIK_E}, {SDL_SCANCODE_R, DIK_R},
        {SDL_SCANCODE_T, DIK_T}, {SDL_SCANCODE_Y, DIK_Y}, {SDL_SCANCODE_U, DIK_U}, {SDL_SCANCODE_I, DIK_I},
        {SDL_SCANCODE_O, DIK_O}, {SDL_SCANCODE_P, DIK_P}, {SDL_SCANCODE_LEFTBRACKET, DIK_LBRACKET},
        {SDL_SCANCODE_RIGHTBRACKET, DIK_RBRACKET}, {SDL_SCANCODE_RETURN, DIK_RETURN}, {SDL_SCANCODE_LCTRL, DIK_LCONTROL},
        {SDL_SCANCODE_A, DIK_A}, {SDL_SCANCODE_S, DIK_S}, {SDL_SCANCODE_D, DIK_D}, {SDL_SCANCODE_F, DIK_F},
        {SDL_SCANCODE_G, DIK_G}, {SDL_SCANCODE_H, DIK_H}, {SDL_SCANCODE_J, DIK_J}, {SDL_SCANCODE_K, DIK_K},
        {SDL_SCANCODE_L, DIK_L}, {SDL_SCANCODE_SEMICOLON, DIK_SEMICOLON}, {SDL_SCANCODE_APOSTROPHE, DIK_APOSTROPHE},
        {SDL_SCANCODE_GRAVE, DIK_GRAVE}, {SDL_SCANCODE_LSHIFT, DIK_LSHIFT}, {SDL_SCANCODE_BACKSLASH, DIK_BACKSLASH},
        {SDL_SCANCODE_Z, DIK_Z}, {SDL_SCANCODE_X, DIK_X}, {SDL_SCANCODE_C, DIK_C}, {SDL_SCANCODE_V, DIK_V},
        {SDL_SCANCODE_B, DIK_B}, {SDL_SCANCODE_N, DIK_N}, {SDL_SCANCODE_M, DIK_M}, {SDL_SCANCODE_COMMA, DIK_COMMA},
        {SDL_SCANCODE_PERIOD, DIK_PERIOD}, {SDL_SCANCODE_SLASH, DIK_SLASH}, {SDL_SCANCODE_RSHIFT, DIK_RSHIFT},
        {SDL_SCANCODE_KP_MULTIPLY, DIK_MULTIPLY}, {SDL_SCANCODE_LALT, DIK_LMENU}, {SDL_SCANCODE_SPACE, DIK_SPACE},
        {SDL_SCANCODE_CAPSLOCK, DIK_CAPITAL}, {SDL_SCANCODE_F1, DIK_F1}, {SDL_SCANCODE_F2, DIK_F2},
        {SDL_SCANCODE_F3, DIK_F3}, {SDL_SCANCODE_F4, DIK_F4}, {SDL_SCANCODE_F5, DIK_F5}, {SDL_SCANCODE_F6, DIK_F6},
        {SDL_SCANCODE_F7, DIK_F7}, {SDL_SCANCODE_F8, DIK_F8}, {SDL_SCANCODE_F9, DIK_F9}, {SDL_SCANCODE_F10, DIK_F10},
        {SDL_SCANCODE_NUMLOCKCLEAR, DIK_NUMLOCK}, {SDL_SCANCODE_SCROLLLOCK, DIK_SCROLL},
        {SDL_SCANCODE_KP_7, DIK_NUMPAD7}, {SDL_SCANCODE_KP_8, DIK_NUMPAD8}, {SDL_SCANCODE_KP_9, DIK_NUMPAD9},
        {SDL_SCANCODE_KP_MINUS, DIK_SUBTRACT}, {SDL_SCANCODE_KP_4, DIK_NUMPAD4}, {SDL_SCANCODE_KP_5, DIK_NUMPAD5},
        {SDL_SCANCODE_KP_6, DIK_NUMPAD6}, {SDL_SCANCODE_KP_PLUS, DIK_ADD}, {SDL_SCANCODE_KP_1, DIK_NUMPAD1},
        {SDL_SCANCODE_KP_2, DIK_NUMPAD2}, {SDL_SCANCODE_KP_3, DIK_NUMPAD3}, {SDL_SCANCODE_KP_0, DIK_NUMPAD0},
        {SDL_SCANCODE_KP_PERIOD, DIK_DECIMAL}, {SDL_SCANCODE_NONUSBACKSLASH, DIK_OEM_102}, {SDL_SCANCODE_F11, DIK_F11},
        {SDL_SCANCODE_F12, DIK_F12}, {SDL_SCANCODE_KP_ENTER, DIK_NUMPADENTER}, {SDL_SCANCODE_RCTRL, DIK_RCONTROL},
        {SDL_SCANCODE_KP_DIVIDE, DIK_DIVIDE}, {SDL_SCANCODE_PRINTSCREEN, DIK_SYSRQ}, {SDL_SCANCODE_RALT, DIK_RMENU},
        {SDL_SCANCODE_PAUSE, DIK_PAUSE}, {SDL_SCANCODE_HOME, DIK_HOME}, {SDL_SCANCODE_UP, DIK_UP},
        {SDL_SCANCODE_PAGEUP, DIK_PRIOR}, {SDL_SCANCODE_LEFT, DIK_LEFT}, {SDL_SCANCODE_RIGHT, DIK_RIGHT},
        {SDL_SCANCODE_END, DIK_END}, {SDL_SCANCODE_DOWN, DIK_DOWN}, {SDL_SCANCODE_PAGEDOWN, DIK_NEXT},
        {SDL_SCANCODE_INSERT, DIK_INSERT}, {SDL_SCANCODE_DELETE, DIK_DELETE}, {SDL_SCANCODE_LGUI, DIK_LWIN},
        {SDL_SCANCODE_RGUI, DIK_RWIN}, {SDL_SCANCODE_APPLICATION, DIK_APPS},
    };
    static uint8_t table[SDL_NUM_SCANCODES];
    static int built;
    if (!built) {
        for (size_t i = 0; i < sizeof MAP / sizeof *MAP; i++) table[MAP[i].sc] = MAP[i].dik;
        built = 1;
    }
    return sc >= 0 && sc < SDL_NUM_SCANCODES ? table[sc] : 0;
}

/* ------------------------------------------------------ keyboard & mouse */

#define BUF 256
typedef struct { DWORD ofs, data, time, seq; } Event;

typedef struct {
    IDirectInputDevice8AVtbl *lpVtbl;
    int refs, mouse, acquired;
    DWORD buffer_size;
    Event events[BUF];
    int head, count;
} Dev;

static Dev *keyboard, *mouse;
static DWORD seq;
static LONG mouse_dx, mouse_dy, mouse_dz;

static int focused(void) {
    Uint32 f = 0;
    SDL_Window *w = SDL_GetKeyboardFocus();
    if (w) f = SDL_GetWindowFlags(w);
    return w && (f & SDL_WINDOW_INPUT_FOCUS);
}

static void push(Dev *d, DWORD ofs, DWORD data) {
    if (!d || !d->acquired || !d->buffer_size) return;
    if (d->count == BUF) { d->head = (d->head + 1) % BUF; d->count--; }
    d->events[(d->head + d->count++) % BUF] = (Event){ofs, data, GetTickCount(), ++seq};
}

void input_sdl_event(const SDL_Event *e) {
    switch (e->type) {
    case SDL_KEYDOWN: case SDL_KEYUP:
        if (!e->key.repeat) {
            int dik = sdl_to_dik(e->key.keysym.scancode);
            if (dik) push(keyboard, (DWORD)dik, e->type == SDL_KEYDOWN ? 0x80 : 0);
        }
        break;
    case SDL_MOUSEMOTION:
        mouse_dx += e->motion.xrel;
        mouse_dy += e->motion.yrel;
        if (e->motion.xrel) push(mouse, DIMOFS_X, (DWORD)e->motion.xrel);
        if (e->motion.yrel) push(mouse, DIMOFS_Y, (DWORD)e->motion.yrel);
        break;
    case SDL_MOUSEWHEEL:
        mouse_dz += e->wheel.y * 120;
        push(mouse, DIMOFS_Z, (DWORD)(e->wheel.y * 120));
        break;
    case SDL_MOUSEBUTTONDOWN: case SDL_MOUSEBUTTONUP: {
        int b = e->button.button == SDL_BUTTON_LEFT ? 0 : e->button.button == SDL_BUTTON_RIGHT ? 1
              : e->button.button == SDL_BUTTON_MIDDLE ? 2 : -1;
        if (b >= 0) push(mouse, DIMOFS_BUTTON0 + (DWORD)b, e->type == SDL_MOUSEBUTTONDOWN ? 0x80 : 0);
        break;
    }
    case SDL_CONTROLLERDEVICEADDED:
        if (!SDL_GameControllerFromInstanceID(SDL_JoystickGetDeviceInstanceID(e->cdevice.which)))
            SDL_GameControllerOpen(e->cdevice.which);
        break;
    default: break;
    }
}

#define DEV(self) ((Dev *)(self))

static HRESULT d_QueryInterface(IDirectInputDevice8A *self, REFIID iid, void **out) {
    if (IsEqualGUID(iid, &IID_IDirectInputDevice8A)) { DEV(self)->refs++; *out = self; return DI_OK; }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG d_AddRef(IDirectInputDevice8A *self) { return (ULONG)++DEV(self)->refs; }
static ULONG d_Release(IDirectInputDevice8A *self) { return (ULONG)(DEV(self)->refs > 0 ? --DEV(self)->refs : 0); }

static HRESULT d_GetCapabilities(IDirectInputDevice8A *self, LPDIDEVCAPS c) {
    if (!c) return DIERR_INVALIDPARAM;
    DWORD size = c->dwSize;
    memset(c, 0, size);
    c->dwSize = size;
    c->dwFlags = DIDC_ATTACHED;
    if (DEV(self)->mouse) { c->dwDevType = DI8DEVTYPE_MOUSE | (DI8DEVTYPEMOUSE_UNKNOWN << 8); c->dwAxes = 3; c->dwButtons = 3; }
    else { c->dwDevType = DI8DEVTYPE_KEYBOARD | (DI8DEVTYPEKEYBOARD_PCENH << 8); c->dwButtons = 128; }
    return DI_OK;
}
static HRESULT d_EnumObjects(IDirectInputDevice8A *self, LPDIENUMDEVICEOBJECTSCALLBACKA cb, LPVOID ref, DWORD f) {
    return DI_OK;
}
static HRESULT d_GetProperty(IDirectInputDevice8A *self, REFGUID prop, LPDIPROPHEADER h) {
    if (prop == DIPROP_BUFFERSIZE && h && h->dwSize >= sizeof(DIPROPDWORD)) {
        ((DIPROPDWORD *)h)->dwData = DEV(self)->buffer_size;
        return DI_OK;
    }
    return DIERR_UNSUPPORTED;
}
static HRESULT d_SetProperty(IDirectInputDevice8A *self, REFGUID prop, LPCDIPROPHEADER h) {
    if (prop == DIPROP_BUFFERSIZE && h && h->dwSize >= sizeof(DIPROPDWORD)) {
        DWORD n = ((const DIPROPDWORD *)h)->dwData;
        DEV(self)->buffer_size = n < BUF ? n : BUF;
    }
    return DI_OK;
}
static HRESULT d_Acquire(IDirectInputDevice8A *self) {
    if (DEV(self)->acquired) return DI_NOEFFECT;
    DEV(self)->acquired = 1;
    return DI_OK;
}
static HRESULT d_Unacquire(IDirectInputDevice8A *self) { DEV(self)->acquired = 0; DEV(self)->count = 0; return DI_OK; }

static HRESULT d_GetDeviceState(IDirectInputDevice8A *self, DWORD size, LPVOID data) {
    Dev *d = DEV(self);
    if (!d->acquired) return DIERR_NOTACQUIRED;
    memset(data, 0, size);
    if (!focused()) return DI_OK;
    if (!d->mouse) {
        int n;
        const Uint8 *k = SDL_GetKeyboardState(&n);
        for (int sc = 0; sc < n; sc++) {
            int dik = k[sc] ? sdl_to_dik((SDL_Scancode)sc) : 0;
            if (dik && (DWORD)dik < size) ((uint8_t *)data)[dik] = 0x80;
        }
        return DI_OK;
    }
    if (size < sizeof(DIMOUSESTATE)) return DIERR_INVALIDPARAM;
    DIMOUSESTATE2 *m = data;
    Uint32 b = SDL_GetMouseState(NULL, NULL);
    m->lX = mouse_dx;
    m->lY = mouse_dy;
    m->lZ = mouse_dz;
    mouse_dx = mouse_dy = mouse_dz = 0;
    m->rgbButtons[0] = b & SDL_BUTTON_LMASK ? 0x80 : 0;
    m->rgbButtons[1] = b & SDL_BUTTON_RMASK ? 0x80 : 0;
    m->rgbButtons[2] = b & SDL_BUTTON_MMASK ? 0x80 : 0;
    return DI_OK;
}

static HRESULT d_GetDeviceData(IDirectInputDevice8A *self, DWORD cb, LPDIDEVICEOBJECTDATA out, LPDWORD n,
                               DWORD flags) {
    Dev *d = DEV(self);
    if (!d->acquired) return DIERR_NOTACQUIRED;
    if (!d->buffer_size) return DIERR_INVALIDPARAM;          /* DIERR_NOTBUFFERED */
    DWORD want = *n, got = 0;
    int peek = (flags & DIGDD_PEEK) != 0;
    for (; got < want && got < (DWORD)d->count; got++) {
        Event *e = &d->events[(d->head + (int)got) % BUF];
        if (out) {
            DIDEVICEOBJECTDATA *o = (DIDEVICEOBJECTDATA *)((uint8_t *)out + got * cb);
            o->dwOfs = e->ofs;
            o->dwData = e->data;
            o->dwTimeStamp = e->time;
            o->dwSequence = e->seq;
            if (cb >= sizeof *o) o->uAppData = 0;
        }
    }
    if (!peek) { d->head = (d->head + (int)got) % BUF; d->count -= (int)got; }
    *n = got;
    return DI_OK;
}

static HRESULT d_SetDataFormat(IDirectInputDevice8A *self, LPCDIDATAFORMAT f) { return f ? DI_OK : DIERR_INVALIDPARAM; }
static HRESULT d_SetEventNotification(IDirectInputDevice8A *self, HANDLE e) { return DI_OK; }
static HRESULT d_SetCooperativeLevel(IDirectInputDevice8A *self, HWND w, DWORD f) { return DI_OK; }
static HRESULT d_GetObjectInfo(IDirectInputDevice8A *self, LPDIDEVICEOBJECTINSTANCEA o, DWORD obj, DWORD how) {
    return DIERR_OBJECTNOTFOUND;
}

static void instance(int is_mouse, DIDEVICEINSTANCEA *i) {
    memset(i, 0, sizeof *i);
    i->dwSize = sizeof *i;
    i->guidInstance = i->guidProduct = is_mouse ? GUID_SysMouse : GUID_SysKeyboard;
    i->dwDevType = is_mouse ? DI8DEVTYPE_MOUSE | (DI8DEVTYPEMOUSE_UNKNOWN << 8)
                            : DI8DEVTYPE_KEYBOARD | (DI8DEVTYPEKEYBOARD_PCENH << 8);
    snprintf(i->tszInstanceName, sizeof i->tszInstanceName, is_mouse ? "Mouse" : "Keyboard");
    snprintf(i->tszProductName, sizeof i->tszProductName, is_mouse ? "Mouse" : "Keyboard");
}

static HRESULT d_GetDeviceInfo(IDirectInputDevice8A *self, LPDIDEVICEINSTANCEA d) {
    DIDEVICEINSTANCEA i;
    instance(DEV(self)->mouse, &i);
    DWORD size = d->dwSize;
    memcpy(d, &i, size < sizeof i ? size : sizeof i);
    d->dwSize = size;
    return DI_OK;
}
static HRESULT d_RunControlPanel(IDirectInputDevice8A *self, HWND w, DWORD f) { return DI_OK; }
static HRESULT d_Initialize(IDirectInputDevice8A *self, HINSTANCE h, DWORD v, REFGUID g) { return DI_OK; }
static HRESULT d_CreateEffect(IDirectInputDevice8A *self, REFGUID g, LPCDIEFFECT e, LPDIRECTINPUTEFFECT *o, LPUNKNOWN u) {
    return DIERR_UNSUPPORTED;
}
static HRESULT d_EnumEffects(IDirectInputDevice8A *self, LPDIENUMEFFECTSCALLBACKA cb, LPVOID r, DWORD t) { return DI_OK; }
static HRESULT d_GetEffectInfo(IDirectInputDevice8A *self, LPDIEFFECTINFOA i, REFGUID g) { return DIERR_UNSUPPORTED; }
static HRESULT d_GetForceFeedbackState(IDirectInputDevice8A *self, LPDWORD s) { return DIERR_UNSUPPORTED; }
static HRESULT d_SendForceFeedbackCommand(IDirectInputDevice8A *self, DWORD f) { return DIERR_UNSUPPORTED; }
static HRESULT d_EnumCreatedEffectObjects(IDirectInputDevice8A *self, LPDIENUMCREATEDEFFECTOBJECTSCALLBACK cb, LPVOID r,
                                          DWORD f) { return DI_OK; }
static HRESULT d_Escape(IDirectInputDevice8A *self, LPDIEFFESCAPE e) { return DIERR_UNSUPPORTED; }
static HRESULT d_Poll(IDirectInputDevice8A *self) { return DI_NOEFFECT; }
static HRESULT d_SendDeviceData(IDirectInputDevice8A *self, DWORD cb, LPCDIDEVICEOBJECTDATA d, LPDWORD n, DWORD f) {
    return DIERR_UNSUPPORTED;
}
static HRESULT d_EnumEffectsInFile(IDirectInputDevice8A *self, LPCSTR f, LPDIENUMEFFECTSINFILECALLBACK cb, LPVOID r,
                                   DWORD fl) { return DIERR_UNSUPPORTED; }
static HRESULT d_WriteEffectToFile(IDirectInputDevice8A *self, LPCSTR f, DWORD n, LPDIFILEEFFECT e, DWORD fl) {
    return DIERR_UNSUPPORTED;
}
static HRESULT d_BuildActionMap(IDirectInputDevice8A *self, LPDIACTIONFORMATA a, LPCSTR u, DWORD f) { return DIERR_UNSUPPORTED; }
static HRESULT d_SetActionMap(IDirectInputDevice8A *self, LPDIACTIONFORMATA a, LPCSTR u, DWORD f) { return DIERR_UNSUPPORTED; }
static HRESULT d_GetImageInfo(IDirectInputDevice8A *self, LPDIDEVICEIMAGEINFOHEADERA h) { return DIERR_UNSUPPORTED; }

static IDirectInputDevice8AVtbl DEV_VTBL = {
    d_QueryInterface, d_AddRef, d_Release, d_GetCapabilities, d_EnumObjects, d_GetProperty, d_SetProperty,
    d_Acquire, d_Unacquire, d_GetDeviceState, d_GetDeviceData, d_SetDataFormat, d_SetEventNotification,
    d_SetCooperativeLevel, d_GetObjectInfo, d_GetDeviceInfo, d_RunControlPanel, d_Initialize, d_CreateEffect,
    d_EnumEffects, d_GetEffectInfo, d_GetForceFeedbackState, d_SendForceFeedbackCommand,
    d_EnumCreatedEffectObjects, d_Escape, d_Poll, d_SendDeviceData, d_EnumEffectsInFile, d_WriteEffectToFile,
    d_BuildActionMap, d_SetActionMap, d_GetImageInfo,
};

static Dev *new_dev(int is_mouse) {
    Dev *d = calloc(1, sizeof *d);
    d->lpVtbl = &DEV_VTBL;
    d->refs = 1;
    d->mouse = is_mouse;
    return d;
}

/* --------------------------------------------------------- IDirectInput8A */

typedef struct { IDirectInput8AVtbl *lpVtbl; int refs; } DI;

static HRESULT i_QueryInterface(IDirectInput8A *self, REFIID iid, void **out) {
    if (IsEqualGUID(iid, &IID_IDirectInput8A)) { *out = self; return DI_OK; }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG i_AddRef(IDirectInput8A *self) { return (ULONG)++((DI *)self)->refs; }
static ULONG i_Release(IDirectInput8A *self) { return (ULONG)(((DI *)self)->refs > 0 ? --((DI *)self)->refs : 0); }

static HRESULT i_CreateDevice(IDirectInput8A *self, REFGUID g, LPDIRECTINPUTDEVICE8A *out, LPUNKNOWN outer) {
    if (IsEqualGUID(g, &GUID_SysKeyboard)) {
        if (!keyboard) keyboard = new_dev(0);
        else keyboard->refs++;
        *out = (LPDIRECTINPUTDEVICE8A)keyboard;
        return DI_OK;
    }
    if (IsEqualGUID(g, &GUID_SysMouse)) {
        if (!mouse) mouse = new_dev(1);
        else mouse->refs++;
        *out = (LPDIRECTINPUTDEVICE8A)mouse;
        return DI_OK;
    }
    *out = NULL;
    return DIERR_DEVICENOTREG;
}

static HRESULT i_EnumDevices(IDirectInput8A *self, DWORD type, LPDIENUMDEVICESCALLBACKA cb, LPVOID ref, DWORD flags) {
    DIDEVICEINSTANCEA i;
    if (type == DI8DEVCLASS_ALL || type == DI8DEVCLASS_KEYBOARD || type == DI8DEVTYPE_KEYBOARD) {
        instance(0, &i);
        if (cb(&i, ref) == DIENUM_STOP) return DI_OK;
    }
    if (type == DI8DEVCLASS_ALL || type == DI8DEVCLASS_POINTER || type == DI8DEVTYPE_MOUSE) {
        instance(1, &i);
        if (cb(&i, ref) == DIENUM_STOP) return DI_OK;
    }
    return DI_OK;                   /* game controllers: xpad.c lists its own */
}

static HRESULT i_GetDeviceStatus(IDirectInput8A *self, REFGUID g) {
    return IsEqualGUID(g, &GUID_SysKeyboard) || IsEqualGUID(g, &GUID_SysMouse) ? DI_OK : DIERR_DEVICENOTREG;
}
static HRESULT i_RunControlPanel(IDirectInput8A *self, HWND w, DWORD f) { return DI_OK; }
static HRESULT i_Initialize(IDirectInput8A *self, HINSTANCE h, DWORD v) { return DI_OK; }
static HRESULT i_FindDevice(IDirectInput8A *self, REFGUID g, LPCSTR name, GUID *out) { return DIERR_DEVICENOTREG; }
static HRESULT i_EnumDevicesBySemantics(IDirectInput8A *self, LPCSTR u, LPDIACTIONFORMATA a,
                                        LPDIENUMDEVICESBYSEMANTICSCBA cb, LPVOID r, DWORD f) { return DIERR_UNSUPPORTED; }
static HRESULT i_ConfigureDevices(IDirectInput8A *self, LPDICONFIGUREDEVICESCALLBACK cb, LPDICONFIGUREDEVICESPARAMSA p,
                                  DWORD f, LPVOID r) { return DIERR_UNSUPPORTED; }

static IDirectInput8AVtbl DI_VTBL = {
    i_QueryInterface, i_AddRef, i_Release, i_CreateDevice, i_EnumDevices, i_GetDeviceStatus, i_RunControlPanel,
    i_Initialize, i_FindDevice, i_EnumDevicesBySemantics, i_ConfigureDevices,
};

HRESULT DirectInput8Create(HINSTANCE inst, DWORD version, REFIID iid, LPVOID *out, LPUNKNOWN outer) {
    (void)inst; (void)version; (void)outer;
    if (!IsEqualGUID(iid, &IID_IDirectInput8A)) { *out = NULL; return E_NOINTERFACE; }
    sdl_host_init();
    DI *di = calloc(1, sizeof *di);
    di->lpVtbl = &DI_VTBL;
    di->refs = 1;
    *out = di;
    return DI_OK;
}

/* ----------------------------------------------------------------- XInput */

static SDL_GameController *pad_at(DWORD index) {
    static int scanned;
    if (!scanned) {
        sdl_host_init();
        for (int i = 0; i < SDL_NumJoysticks(); i++)
            if (SDL_IsGameController(i)) SDL_GameControllerOpen(i);
        scanned = 1;
    }
    DWORD n = 0;
    for (int i = 0; i < SDL_NumJoysticks(); i++) {
        if (!SDL_IsGameController(i)) continue;
        SDL_GameController *c = SDL_GameControllerFromInstanceID(SDL_JoystickGetDeviceInstanceID(i));
        if (!c) c = SDL_GameControllerOpen(i);
        if (c && SDL_GameControllerGetAttached(c) && n++ == index) return c;
    }
    return NULL;
}

static SHORT axis(SDL_GameController *c, SDL_GameControllerAxis a, int flip) {
    int v = SDL_GameControllerGetAxis(c, a);
    if (flip) v = -v - 1;
    return (SHORT)(v < -32768 ? -32768 : v > 32767 ? 32767 : v);
}

DWORD host_xinput_get_state(DWORD index, void *state) {
    XINPUT_STATE *s = state;
    SDL_GameController *c = pad_at(index);
    if (!c) return ERROR_DEVICE_NOT_CONNECTED;
    static const struct { SDL_GameControllerButton b; WORD bit; } B[] = {
        {SDL_CONTROLLER_BUTTON_DPAD_UP, XINPUT_GAMEPAD_DPAD_UP}, {SDL_CONTROLLER_BUTTON_DPAD_DOWN, XINPUT_GAMEPAD_DPAD_DOWN},
        {SDL_CONTROLLER_BUTTON_DPAD_LEFT, XINPUT_GAMEPAD_DPAD_LEFT}, {SDL_CONTROLLER_BUTTON_DPAD_RIGHT, XINPUT_GAMEPAD_DPAD_RIGHT},
        {SDL_CONTROLLER_BUTTON_START, XINPUT_GAMEPAD_START}, {SDL_CONTROLLER_BUTTON_BACK, XINPUT_GAMEPAD_BACK},
        {SDL_CONTROLLER_BUTTON_LEFTSTICK, XINPUT_GAMEPAD_LEFT_THUMB}, {SDL_CONTROLLER_BUTTON_RIGHTSTICK, XINPUT_GAMEPAD_RIGHT_THUMB},
        {SDL_CONTROLLER_BUTTON_LEFTSHOULDER, XINPUT_GAMEPAD_LEFT_SHOULDER},
        {SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, XINPUT_GAMEPAD_RIGHT_SHOULDER}, {SDL_CONTROLLER_BUTTON_A, XINPUT_GAMEPAD_A},
        {SDL_CONTROLLER_BUTTON_B, XINPUT_GAMEPAD_B}, {SDL_CONTROLLER_BUTTON_X, XINPUT_GAMEPAD_X},
        {SDL_CONTROLLER_BUTTON_Y, XINPUT_GAMEPAD_Y},
    };
    SDL_GameControllerUpdate();
    XINPUT_STATE n = {0};
    for (size_t i = 0; i < sizeof B / sizeof *B; i++)
        if (SDL_GameControllerGetButton(c, B[i].b)) n.Gamepad.wButtons |= B[i].bit;
    n.Gamepad.bLeftTrigger = (BYTE)(SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_TRIGGERLEFT) >> 7);
    n.Gamepad.bRightTrigger = (BYTE)(SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) >> 7);
    n.Gamepad.sThumbLX = axis(c, SDL_CONTROLLER_AXIS_LEFTX, 0);
    n.Gamepad.sThumbLY = axis(c, SDL_CONTROLLER_AXIS_LEFTY, 1);
    n.Gamepad.sThumbRX = axis(c, SDL_CONTROLLER_AXIS_RIGHTX, 0);
    n.Gamepad.sThumbRY = axis(c, SDL_CONTROLLER_AXIS_RIGHTY, 1);
    static XINPUT_GAMEPAD last[4];
    static DWORD packet[4];
    if (index < 4 && memcmp(&last[index], &n.Gamepad, sizeof n.Gamepad)) { last[index] = n.Gamepad; packet[index]++; }
    n.dwPacketNumber = index < 4 ? packet[index] : 0;
    *s = n;
    return ERROR_SUCCESS;
}

/* ---------------------------------------------------------- window icon */

void sdl_host_set_icon(SDL_Window *w) {
    /* packaged build (tools/package_linux.py): icon.bmp next to taz; source tree: as on Windows */
    const char *paths[] = {"icon.bmp", "local/icon.bmp", "assets/taz_icon.bmp"};
    for (size_t i = 0; i < sizeof paths / sizeof *paths; i++) {
        SDL_Surface *s = SDL_LoadBMP(paths[i]);
        if (s) { SDL_SetWindowIcon(w, s); SDL_FreeSurface(s); return; }
    }
}
