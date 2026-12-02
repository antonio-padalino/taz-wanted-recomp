/* Simple Win32 imports used by binkw32.dll: handle- and plain-struct-based calls passed through.
 * (HWND/HDC/HCURSOR values are 32-bit safe; RECT/POINT have identical 32/64-bit layouts.) */
#include <stdio.h>
#include <windows.h>

#include "com.h"

#define H(i) ((HWND)(uintptr_t)ARG(i))
#define U(x) ((uint32_t)(uintptr_t)(x))

/* ----------------------------------------------------------------- KERNEL32 */

static uint32_t copy_path(uint32_t buf, uint32_t size, const char *path) {
    uint32_t n = (uint32_t)strlen(path);
    if (n + 1 > size) return n + 1;
    memcpy(RAM + buf, path, n + 1);
    return n;
}

IMPORT(KERNEL32, GetWindowsDirectoryA) { RETURN_STDCALL(2, copy_path(ARG(0), ARG(1), "C:\\WINDOWS")); }
IMPORT(KERNEL32, GetSystemDirectoryA)  { RETURN_STDCALL(2, copy_path(ARG(0), ARG(1), "C:\\WINDOWS\\SYSTEM32")); }
IMPORT(KERNEL32, ResumeThread)         { RETURN_STDCALL(1, ResumeThread((HANDLE)(uintptr_t)ARG(0))); }

IMPORT(KERNEL32, WaitForMultipleObjects) {
    /* count, HANDLE* (32-bit handles), waitAll, timeout */
    uint32_t n = ARG(0);
    HANDLE h[MAXIMUM_WAIT_OBJECTS];
    if (n > MAXIMUM_WAIT_OBJECTS) n = MAXIMUM_WAIT_OBJECTS;
    for (uint32_t i = 0; i < n; i++) h[i] = (HANDLE)(uintptr_t)M32(ARG(1) + 4 * i);
    RETURN_STDCALL(4, WaitForMultipleObjects(n, h, ARG(2), ARG(3)));
}

/* -------------------------------------------------------------------- WINMM */

IMPORT(WINMM, timeGetTime) { RETURN_STDCALL(0, timeGetTime()); }

/* ------------------------------------------------------------------- USER32 */

IMPORT(USER32, GetActiveWindow)   { RETURN_STDCALL(0, U(GetActiveWindow())); }
IMPORT(USER32, GetTopWindow)      { RETURN_STDCALL(1, U(GetTopWindow(H(0)))); }
IMPORT(USER32, GetWindow)         { RETURN_STDCALL(2, U(GetWindow(H(0), ARG(1)))); }
IMPORT(USER32, IsWindowVisible)   { RETURN_STDCALL(1, IsWindowVisible(H(0))); }
IMPORT(USER32, DestroyWindow)     { RETURN_STDCALL(1, DestroyWindow(H(0))); }
IMPORT(USER32, GetSystemMetrics)  { RETURN_STDCALL(1, (uint32_t)GetSystemMetrics((int)ARG(0))); }
IMPORT(USER32, GetClientRect)     { RETURN_STDCALL(2, GetClientRect(H(0), GP(1))); }
IMPORT(USER32, GetWindowRect)     { RETURN_STDCALL(2, GetWindowRect(H(0), GP(1))); }
IMPORT(USER32, ClientToScreen)    { RETURN_STDCALL(2, ClientToScreen(H(0), GP(1))); }
IMPORT(USER32, ScreenToClient)    { RETURN_STDCALL(2, ScreenToClient(H(0), GP(1))); }
IMPORT(USER32, GetCursorPos)      { RETURN_STDCALL(1, GetCursorPos(GP(0))); }
IMPORT(USER32, SetCursor)         { RETURN_STDCALL(1, U(SetCursor((HCURSOR)(uintptr_t)ARG(0)))); }
IMPORT(USER32, GetDC)             { RETURN_STDCALL(1, U(GetDC(H(0)))); }
IMPORT(USER32, ReleaseDC)         { RETURN_STDCALL(2, ReleaseDC(H(0), (HDC)(uintptr_t)ARG(1))); }
IMPORT(USER32, UnregisterClassA)  { RETURN_STDCALL(2, UnregisterClassA(gstr(ARG(0)), GetModuleHandleA(NULL))); }

IMPORT(USER32, GetWindowThreadProcessId) {
    DWORD pid = 0, tid = GetWindowThreadProcessId(H(0), &pid);
    if (ARG(1)) M32(ARG(1)) = pid;
    RETURN_STDCALL(2, tid);
}

IMPORT(USER32, GetWindowLongA) {
    int idx = (int)ARG(1);
    if (idx == GWLP_WNDPROC || idx == GWLP_HINSTANCE) RETURN_STDCALL(2, 0);   /* host pointers: not meaningful */
    RETURN_STDCALL(2, (uint32_t)GetWindowLongA(H(0), idx));
}

IMPORT(USER32, GetClassLongA) {
    int idx = (int)ARG(1);
    if (idx == GCLP_WNDPROC || idx == GCLP_HMODULE || idx == GCLP_MENUNAME) RETURN_STDCALL(2, 0);
    RETURN_STDCALL(2, (uint32_t)GetClassLongPtrA(H(0), idx));
}

IMPORT(USER32, ChangeDisplaySettingsA) {
    logf_("[user32] ChangeDisplaySettingsA ignored (no display mode changes)\n");
    RETURN_STDCALL(2, DISP_CHANGE_SUCCESSFUL);
}

/* ------------------------------------------------------------------- GDI32 */

IMPORT(GDI32, GetDeviceCaps) { RETURN_STDCALL(2, (uint32_t)GetDeviceCaps((HDC)(uintptr_t)ARG(0), (int)ARG(1))); }
