/* Linux build: DirectInput 8 (ANSI) declarations. DirectInput8Create is implemented on SDL in
 * runtime/linux/input_sdl.c (system keyboard and mouse); game controllers are xpad.c's devices. */
#pragma once
#include <windows.h>

#ifndef DIRECTINPUT_VERSION
#define DIRECTINPUT_VERSION 0x0800
#endif

/* ----------------------------------------------------------------- GUIDs */

#define DI_GUID(name, a, b, c, d0, d1, d2, d3, d4, d5, d6, d7) \
    static const GUID name __attribute__((unused)) = {a, b, c, {d0, d1, d2, d3, d4, d5, d6, d7}}
DI_GUID(IID_IDirectInput8A, 0xBF798030, 0x483A, 0x4DA2, 0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00);
DI_GUID(IID_IDirectInputDevice8A, 0x54D41080, 0xDC15, 0x4833, 0xA4, 0x1B, 0x74, 0x8F, 0x73, 0xA3, 0x81, 0x79);
DI_GUID(GUID_SysMouse, 0x6F1D2B60, 0xD5A0, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);
DI_GUID(GUID_SysKeyboard, 0x6F1D2B61, 0xD5A0, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);
DI_GUID(GUID_XAxis, 0xA36D02E0, 0xC9F3, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);
DI_GUID(GUID_YAxis, 0xA36D02E1, 0xC9F3, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);
DI_GUID(GUID_ZAxis, 0xA36D02E2, 0xC9F3, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);
DI_GUID(GUID_RzAxis, 0xA36D02E3, 0xC9F3, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);
DI_GUID(GUID_Slider, 0xA36D02E4, 0xC9F3, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);
DI_GUID(GUID_Button, 0xA36D02F0, 0xC9F3, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);
DI_GUID(GUID_POV, 0xA36D02F2, 0xC9F3, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);
DI_GUID(GUID_Unknown, 0xA36D02F3, 0xC9F3, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);
DI_GUID(GUID_RxAxis, 0xA36D02F4, 0xC9F3, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);
DI_GUID(GUID_RyAxis, 0xA36D02F5, 0xC9F3, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);
DI_GUID(GUID_Key, 0x55728220, 0xD33C, 0x11CF, 0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00);

/* ------------------------------------------------------------- constants */

#define DI_OK S_OK
#define DI_NOEFFECT S_FALSE
#define DI_BUFFEROVERFLOW S_FALSE
#define DI_PROPNOEFFECT S_FALSE
#define DIERR_INVALIDPARAM E_INVALIDARG
#define DIERR_UNSUPPORTED E_NOTIMPL
#define DIERR_GENERIC E_FAIL
#define DIERR_OUTOFMEMORY E_OUTOFMEMORY
#define DIERR_NOINTERFACE E_NOINTERFACE
#define DIERR_OBJECTNOTFOUND ((HRESULT)0x80070002)
#define DIERR_OTHERAPPHASPRIO ((HRESULT)0x80070005)
#define DIERR_NOTACQUIRED ((HRESULT)0x8007000C)
#define DIERR_NOTINITIALIZED ((HRESULT)0x80070015)
#define DIERR_INPUTLOST ((HRESULT)0x8007001E)
#define DIERR_ACQUIRED ((HRESULT)0x800700AA)
#define DIERR_DEVICENOTREG ((HRESULT)0x80040154)

#define DIENUM_STOP 0
#define DIENUM_CONTINUE 1
#define DIEDFL_ALLDEVICES 0
#define DIEDFL_ATTACHEDONLY 1
#define DI8DEVCLASS_ALL 0
#define DI8DEVCLASS_DEVICE 1
#define DI8DEVCLASS_POINTER 2
#define DI8DEVCLASS_KEYBOARD 3
#define DI8DEVCLASS_GAMECTRL 4
#define DI8DEVTYPE_DEVICE 0x11
#define DI8DEVTYPE_MOUSE 0x12
#define DI8DEVTYPE_KEYBOARD 0x13
#define DI8DEVTYPE_JOYSTICK 0x14
#define DI8DEVTYPE_GAMEPAD 0x15
#define DI8DEVTYPEMOUSE_UNKNOWN 1
#define DI8DEVTYPEKEYBOARD_PCENH 4
#define DI8DEVTYPEGAMEPAD_STANDARD 2
#define DIDC_ATTACHED 0x1
#define DIDC_POLLEDDEVICE 0x2
#define DIDC_EMULATED 0x4
#define DISCL_EXCLUSIVE 0x1
#define DISCL_NONEXCLUSIVE 0x2
#define DISCL_FOREGROUND 0x4
#define DISCL_BACKGROUND 0x8
#define DISCL_NOWINKEY 0x10
#define DIGDD_PEEK 0x1
#define DIPH_DEVICE 0
#define DIPH_BYOFFSET 1
#define DIPH_BYID 2
#define DIDFT_ALL 0x00000000
#define DIDFT_RELAXIS 0x00000001
#define DIDFT_ABSAXIS 0x00000002
#define DIDFT_AXIS 0x00000003
#define DIDFT_PSHBUTTON 0x00000004
#define DIDFT_TGLBUTTON 0x00000008
#define DIDFT_BUTTON 0x0000000C
#define DIDFT_POV 0x00000010
#define DIDFT_ANYINSTANCE 0x00FFFF00
#define DIDFT_OPTIONAL 0x80000000
#define DIDFT_MAKEINSTANCE(n) ((WORD)(n) << 8)
#define DIDFT_GETTYPE(n) ((BYTE)(n))
#define DIDFT_GETINSTANCE(n) ((WORD)((n) >> 8))
#define DIDF_ABSAXIS 1
#define DIDF_RELAXIS 2
#define DIDOI_ASPECTPOSITION 0x00000100
#define MAKEDIPROP(p) ((const GUID *)(uintptr_t)(p))
#define DIPROP_BUFFERSIZE MAKEDIPROP(1)
#define DIPROP_AXISMODE MAKEDIPROP(2)
#define DIPROP_GRANULARITY MAKEDIPROP(3)
#define DIPROP_RANGE MAKEDIPROP(4)
#define DIPROP_DEADZONE MAKEDIPROP(5)
#define DIPROP_SATURATION MAKEDIPROP(6)

/* --------------------------------------------------------------- structs */

typedef struct {
    DWORD dwSize, dwFlags, dwDevType, dwAxes, dwButtons, dwPOVs, dwFFSamplePeriod, dwFFMinTimeResolution,
          dwFirmwareRevision, dwHardwareRevision, dwFFDriverVersion;
} DIDEVCAPS, *LPDIDEVCAPS;
typedef struct {
    DWORD dwSize;
    GUID guidInstance, guidProduct;
    DWORD dwDevType;
    CHAR tszInstanceName[MAX_PATH], tszProductName[MAX_PATH];
    GUID guidFFDriver;
    WORD wUsagePage, wUsage;
} DIDEVICEINSTANCEA, *LPDIDEVICEINSTANCEA;
typedef const DIDEVICEINSTANCEA *LPCDIDEVICEINSTANCEA;
typedef struct {
    DWORD dwSize;
    GUID guidType;
    DWORD dwOfs, dwType, dwFlags;
    CHAR tszName[MAX_PATH];
    DWORD dwFFMaxForce, dwFFForceResolution;
    WORD wCollectionNumber, wDesignatorIndex, wUsagePage, wUsage;
    DWORD dwDimension;
    WORD wExponent, wReserved;
} DIDEVICEOBJECTINSTANCEA, *LPDIDEVICEOBJECTINSTANCEA;
typedef const DIDEVICEOBJECTINSTANCEA *LPCDIDEVICEOBJECTINSTANCEA;
typedef struct { const GUID *pguid; DWORD dwOfs, dwType, dwFlags; } DIOBJECTDATAFORMAT, *LPDIOBJECTDATAFORMAT;
typedef const DIOBJECTDATAFORMAT *LPCDIOBJECTDATAFORMAT;
typedef struct {
    DWORD dwSize, dwObjSize, dwFlags, dwDataSize, dwNumObjs;
    LPDIOBJECTDATAFORMAT rgodf;
} DIDATAFORMAT, *LPDIDATAFORMAT;
typedef const DIDATAFORMAT *LPCDIDATAFORMAT;
typedef struct {
    DWORD dwOfs, dwData, dwTimeStamp, dwSequence;
    UINT_PTR uAppData;
} DIDEVICEOBJECTDATA, *LPDIDEVICEOBJECTDATA;
typedef const DIDEVICEOBJECTDATA *LPCDIDEVICEOBJECTDATA;
typedef struct { DWORD dwSize, dwHeaderSize, dwObj, dwHow; } DIPROPHEADER, *LPDIPROPHEADER;
typedef const DIPROPHEADER *LPCDIPROPHEADER;
typedef struct { DIPROPHEADER diph; DWORD dwData; } DIPROPDWORD, *LPDIPROPDWORD;
typedef struct { DIPROPHEADER diph; LONG lMin, lMax; } DIPROPRANGE, *LPDIPROPRANGE;
typedef struct { LONG lX, lY, lZ; BYTE rgbButtons[4]; } DIMOUSESTATE, *LPDIMOUSESTATE;
typedef struct { LONG lX, lY, lZ; BYTE rgbButtons[8]; } DIMOUSESTATE2, *LPDIMOUSESTATE2;
typedef struct {
    LONG lX, lY, lZ, lRx, lRy, lRz, rglSlider[2];
    DWORD rgdwPOV[4];
    BYTE rgbButtons[32];
} DIJOYSTATE, *LPDIJOYSTATE;
#define DIJOFS_X 0
#define DIJOFS_Y 4
#define DIJOFS_Z 8
#define DIJOFS_RX 12
#define DIJOFS_RY 16
#define DIJOFS_RZ 20
#define DIJOFS_SLIDER(n) (24 + 4 * (n))
#define DIJOFS_POV(n) (32 + 4 * (n))
#define DIJOFS_BUTTON(n) (48 + (n))
#define DIMOFS_X 0
#define DIMOFS_Y 4
#define DIMOFS_Z 8
#define DIMOFS_BUTTON0 12
#define DIMOFS_BUTTON1 13
#define DIMOFS_BUTTON2 14

/* effects and action maps: never used, only named in the device vtable */
typedef struct DIEFFECT DIEFFECT;
typedef const DIEFFECT *LPCDIEFFECT;
typedef struct DIEFFECTINFOA DIEFFECTINFOA, *LPDIEFFECTINFOA;
typedef struct DIEFFESCAPE DIEFFESCAPE, *LPDIEFFESCAPE;
typedef struct DIFILEEFFECT DIFILEEFFECT, *LPDIFILEEFFECT;
typedef struct DIACTIONFORMATA DIACTIONFORMATA, *LPDIACTIONFORMATA;
typedef struct DIDEVICEIMAGEINFOHEADERA DIDEVICEIMAGEINFOHEADERA, *LPDIDEVICEIMAGEINFOHEADERA;
typedef struct DICONFIGUREDEVICESPARAMSA DICONFIGUREDEVICESPARAMSA, *LPDICONFIGUREDEVICESPARAMSA;
typedef struct IDirectInputEffect IDirectInputEffect, *LPDIRECTINPUTEFFECT;
typedef struct IDirectInputDevice8A IDirectInputDevice8A, *LPDIRECTINPUTDEVICE8A;
typedef struct IDirectInput8A IDirectInput8A, *LPDIRECTINPUT8A;

typedef BOOL (*LPDIENUMDEVICESCALLBACKA)(LPCDIDEVICEINSTANCEA, LPVOID);
typedef BOOL (*LPDIENUMDEVICEOBJECTSCALLBACKA)(LPCDIDEVICEOBJECTINSTANCEA, LPVOID);
typedef BOOL (*LPDIENUMEFFECTSCALLBACKA)(const DIEFFECTINFOA *, LPVOID);
typedef BOOL (*LPDIENUMCREATEDEFFECTOBJECTSCALLBACK)(LPDIRECTINPUTEFFECT, LPVOID);
typedef BOOL (*LPDIENUMEFFECTSINFILECALLBACK)(const DIFILEEFFECT *, LPVOID);
typedef BOOL (*LPDIENUMDEVICESBYSEMANTICSCBA)(LPCDIDEVICEINSTANCEA, LPDIRECTINPUTDEVICE8A, DWORD, DWORD, LPVOID);
typedef BOOL (*LPDICONFIGUREDEVICESCALLBACK)(IUnknown *, LPVOID);

/* ------------------------------------------------------------ interfaces */

typedef struct IDirectInputDevice8AVtbl {
    HRESULT (*QueryInterface)(IDirectInputDevice8A *, REFIID, void **);
    ULONG (*AddRef)(IDirectInputDevice8A *);
    ULONG (*Release)(IDirectInputDevice8A *);
    HRESULT (*GetCapabilities)(IDirectInputDevice8A *, LPDIDEVCAPS);
    HRESULT (*EnumObjects)(IDirectInputDevice8A *, LPDIENUMDEVICEOBJECTSCALLBACKA, LPVOID, DWORD);
    HRESULT (*GetProperty)(IDirectInputDevice8A *, REFGUID, LPDIPROPHEADER);
    HRESULT (*SetProperty)(IDirectInputDevice8A *, REFGUID, LPCDIPROPHEADER);
    HRESULT (*Acquire)(IDirectInputDevice8A *);
    HRESULT (*Unacquire)(IDirectInputDevice8A *);
    HRESULT (*GetDeviceState)(IDirectInputDevice8A *, DWORD, LPVOID);
    HRESULT (*GetDeviceData)(IDirectInputDevice8A *, DWORD, LPDIDEVICEOBJECTDATA, LPDWORD, DWORD);
    HRESULT (*SetDataFormat)(IDirectInputDevice8A *, LPCDIDATAFORMAT);
    HRESULT (*SetEventNotification)(IDirectInputDevice8A *, HANDLE);
    HRESULT (*SetCooperativeLevel)(IDirectInputDevice8A *, HWND, DWORD);
    HRESULT (*GetObjectInfo)(IDirectInputDevice8A *, LPDIDEVICEOBJECTINSTANCEA, DWORD, DWORD);
    HRESULT (*GetDeviceInfo)(IDirectInputDevice8A *, LPDIDEVICEINSTANCEA);
    HRESULT (*RunControlPanel)(IDirectInputDevice8A *, HWND, DWORD);
    HRESULT (*Initialize)(IDirectInputDevice8A *, HINSTANCE, DWORD, REFGUID);
    HRESULT (*CreateEffect)(IDirectInputDevice8A *, REFGUID, LPCDIEFFECT, LPDIRECTINPUTEFFECT *, LPUNKNOWN);
    HRESULT (*EnumEffects)(IDirectInputDevice8A *, LPDIENUMEFFECTSCALLBACKA, LPVOID, DWORD);
    HRESULT (*GetEffectInfo)(IDirectInputDevice8A *, LPDIEFFECTINFOA, REFGUID);
    HRESULT (*GetForceFeedbackState)(IDirectInputDevice8A *, LPDWORD);
    HRESULT (*SendForceFeedbackCommand)(IDirectInputDevice8A *, DWORD);
    HRESULT (*EnumCreatedEffectObjects)(IDirectInputDevice8A *, LPDIENUMCREATEDEFFECTOBJECTSCALLBACK, LPVOID, DWORD);
    HRESULT (*Escape)(IDirectInputDevice8A *, LPDIEFFESCAPE);
    HRESULT (*Poll)(IDirectInputDevice8A *);
    HRESULT (*SendDeviceData)(IDirectInputDevice8A *, DWORD, LPCDIDEVICEOBJECTDATA, LPDWORD, DWORD);
    HRESULT (*EnumEffectsInFile)(IDirectInputDevice8A *, LPCSTR, LPDIENUMEFFECTSINFILECALLBACK, LPVOID, DWORD);
    HRESULT (*WriteEffectToFile)(IDirectInputDevice8A *, LPCSTR, DWORD, LPDIFILEEFFECT, DWORD);
    HRESULT (*BuildActionMap)(IDirectInputDevice8A *, LPDIACTIONFORMATA, LPCSTR, DWORD);
    HRESULT (*SetActionMap)(IDirectInputDevice8A *, LPDIACTIONFORMATA, LPCSTR, DWORD);
    HRESULT (*GetImageInfo)(IDirectInputDevice8A *, LPDIDEVICEIMAGEINFOHEADERA);
} IDirectInputDevice8AVtbl;
struct IDirectInputDevice8A { IDirectInputDevice8AVtbl *lpVtbl; };

typedef struct IDirectInput8AVtbl {
    HRESULT (*QueryInterface)(IDirectInput8A *, REFIID, void **);
    ULONG (*AddRef)(IDirectInput8A *);
    ULONG (*Release)(IDirectInput8A *);
    HRESULT (*CreateDevice)(IDirectInput8A *, REFGUID, LPDIRECTINPUTDEVICE8A *, LPUNKNOWN);
    HRESULT (*EnumDevices)(IDirectInput8A *, DWORD, LPDIENUMDEVICESCALLBACKA, LPVOID, DWORD);
    HRESULT (*GetDeviceStatus)(IDirectInput8A *, REFGUID);
    HRESULT (*RunControlPanel)(IDirectInput8A *, HWND, DWORD);
    HRESULT (*Initialize)(IDirectInput8A *, HINSTANCE, DWORD);
    HRESULT (*FindDevice)(IDirectInput8A *, REFGUID, LPCSTR, GUID *);
    HRESULT (*EnumDevicesBySemantics)(IDirectInput8A *, LPCSTR, LPDIACTIONFORMATA, LPDIENUMDEVICESBYSEMANTICSCBA,
                                      LPVOID, DWORD);
    HRESULT (*ConfigureDevices)(IDirectInput8A *, LPDICONFIGUREDEVICESCALLBACK, LPDICONFIGUREDEVICESPARAMSA, DWORD,
                                LPVOID);
} IDirectInput8AVtbl;
struct IDirectInput8A { IDirectInput8AVtbl *lpVtbl; };

HRESULT DirectInput8Create(HINSTANCE inst, DWORD version, REFIID iid, LPVOID *out, LPUNKNOWN outer);

/* ---------------------------------------------------- keyboard scan codes */

#define DIK_ESCAPE 0x01
#define DIK_1 0x02
#define DIK_2 0x03
#define DIK_3 0x04
#define DIK_4 0x05
#define DIK_5 0x06
#define DIK_6 0x07
#define DIK_7 0x08
#define DIK_8 0x09
#define DIK_9 0x0A
#define DIK_0 0x0B
#define DIK_MINUS 0x0C
#define DIK_EQUALS 0x0D
#define DIK_BACK 0x0E
#define DIK_TAB 0x0F
#define DIK_Q 0x10
#define DIK_W 0x11
#define DIK_E 0x12
#define DIK_R 0x13
#define DIK_T 0x14
#define DIK_Y 0x15
#define DIK_U 0x16
#define DIK_I 0x17
#define DIK_O 0x18
#define DIK_P 0x19
#define DIK_LBRACKET 0x1A
#define DIK_RBRACKET 0x1B
#define DIK_RETURN 0x1C
#define DIK_LCONTROL 0x1D
#define DIK_A 0x1E
#define DIK_S 0x1F
#define DIK_D 0x20
#define DIK_F 0x21
#define DIK_G 0x22
#define DIK_H 0x23
#define DIK_J 0x24
#define DIK_K 0x25
#define DIK_L 0x26
#define DIK_SEMICOLON 0x27
#define DIK_APOSTROPHE 0x28
#define DIK_GRAVE 0x29
#define DIK_LSHIFT 0x2A
#define DIK_BACKSLASH 0x2B
#define DIK_Z 0x2C
#define DIK_X 0x2D
#define DIK_C 0x2E
#define DIK_V 0x2F
#define DIK_B 0x30
#define DIK_N 0x31
#define DIK_M 0x32
#define DIK_COMMA 0x33
#define DIK_PERIOD 0x34
#define DIK_SLASH 0x35
#define DIK_RSHIFT 0x36
#define DIK_MULTIPLY 0x37
#define DIK_LMENU 0x38
#define DIK_SPACE 0x39
#define DIK_CAPITAL 0x3A
#define DIK_F1 0x3B
#define DIK_F2 0x3C
#define DIK_F3 0x3D
#define DIK_F4 0x3E
#define DIK_F5 0x3F
#define DIK_F6 0x40
#define DIK_F7 0x41
#define DIK_F8 0x42
#define DIK_F9 0x43
#define DIK_F10 0x44
#define DIK_NUMLOCK 0x45
#define DIK_SCROLL 0x46
#define DIK_NUMPAD7 0x47
#define DIK_NUMPAD8 0x48
#define DIK_NUMPAD9 0x49
#define DIK_SUBTRACT 0x4A
#define DIK_NUMPAD4 0x4B
#define DIK_NUMPAD5 0x4C
#define DIK_NUMPAD6 0x4D
#define DIK_ADD 0x4E
#define DIK_NUMPAD1 0x4F
#define DIK_NUMPAD2 0x50
#define DIK_NUMPAD3 0x51
#define DIK_NUMPAD0 0x52
#define DIK_DECIMAL 0x53
#define DIK_OEM_102 0x56
#define DIK_F11 0x57
#define DIK_F12 0x58
#define DIK_NUMPADENTER 0x9C
#define DIK_RCONTROL 0x9D
#define DIK_DIVIDE 0xB5
#define DIK_SYSRQ 0xB7
#define DIK_RMENU 0xB8
#define DIK_PAUSE 0xC5
#define DIK_HOME 0xC7
#define DIK_UP 0xC8
#define DIK_PRIOR 0xC9
#define DIK_LEFT 0xCB
#define DIK_RIGHT 0xCD
#define DIK_END 0xCF
#define DIK_DOWN 0xD0
#define DIK_NEXT 0xD1
#define DIK_INSERT 0xD2
#define DIK_DELETE 0xD3
#define DIK_LWIN 0xDB
#define DIK_RWIN 0xDC
#define DIK_APPS 0xDD
#define DIK_BACKSPACE DIK_BACK
#define DIK_NUMPADSTAR DIK_MULTIPLY
#define DIK_LALT DIK_LMENU
#define DIK_RALT DIK_RMENU
#define DIK_UPARROW DIK_UP
#define DIK_DOWNARROW DIK_DOWN
#define DIK_LEFTARROW DIK_LEFT
#define DIK_RIGHTARROW DIK_RIGHT
#define DIK_PGUP DIK_PRIOR
#define DIK_PGDN DIK_NEXT
