/* USER32: real host windows whose window procedures call back into guest code.
 *
 * HWND/HICON/HCURSOR/HBRUSH values are 32-bit safe on 64-bit Windows and are passed through.
 * Messages whose parameters are plain values are forwarded to the guest window procedure;
 * WM_(NC)CREATE get a 32-bit CREATESTRUCTA copy; other pointer-carrying messages are handled
 * by the host DefWindowProc.
 */
#include <stdio.h>
#include <windows.h>

#include "runtime.h"

#define MAX_CLASSES 16
#define MAX_WINDOWS 32

static struct { char name[64]; uint32_t proc; } classes[MAX_CLASSES];
static struct { HWND hwnd; uint32_t proc; } windows[MAX_WINDOWS];
static uint32_t pending_proc;           /* guest proc for the window being created */
static uint32_t pending_name, pending_class;
static volatile int quit_requested;     /* the main window was closed */

/* translation of the message currently handled by the guest, for DefWindowProcA */
static struct { HWND hwnd; UINT msg; uint32_t guest_lparam; LPARAM host_lparam; } xlat[8];
static int nxlat;

static uint32_t class_proc(const char *name) {
    for (int i = 0; i < MAX_CLASSES; i++)
        if (classes[i].proc && !_stricmp(classes[i].name, name)) return classes[i].proc;
    return 0;
}

static uint32_t window_proc(HWND hwnd) {
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (windows[i].hwnd == hwnd) return windows[i].proc;
    uint32_t proc = pending_proc;
    if (!proc) {
        char cls[64];
        if (GetClassNameA(hwnd, cls, sizeof cls)) proc = class_proc(cls);
    }
    if (proc)
        for (int i = 0; i < MAX_WINDOWS; i++)
            if (!windows[i].hwnd) { windows[i].hwnd = hwnd; windows[i].proc = proc; break; }
    return proc;
}

static int scalar_message(UINT m) {
    switch (m) {
    case WM_ACTIVATE: case WM_ACTIVATEAPP: case WM_SETFOCUS: case WM_KILLFOCUS: case WM_SIZE:
    case WM_MOVE: case WM_CLOSE: case WM_DESTROY: case WM_NCDESTROY: case WM_QUIT: case WM_PAINT:
    case WM_ERASEBKGND: case WM_SHOWWINDOW: case WM_ENABLE: case WM_KEYDOWN: case WM_KEYUP:
    case WM_CHAR: case WM_DEADCHAR: case WM_SYSKEYDOWN: case WM_SYSKEYUP: case WM_SYSCHAR:
    case WM_SYSCOMMAND: case WM_TIMER: case WM_MOUSEMOVE: case WM_LBUTTONDOWN: case WM_LBUTTONUP:
    case WM_LBUTTONDBLCLK: case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_RBUTTONDBLCLK:
    case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_MOUSEWHEEL: case WM_SETCURSOR: case WM_NCHITTEST:
    case WM_NCACTIVATE: case WM_CAPTURECHANGED: case WM_ENTERSIZEMOVE: case WM_EXITSIZEMOVE:
    case WM_ENTERMENULOOP: case WM_EXITMENULOOP: case WM_POWERBROADCAST: case WM_DISPLAYCHANGE:
    case WM_CANCELMODE: case WM_MOUSEACTIVATE: case WM_NCMOUSEMOVE: case WM_NCLBUTTONDOWN:
    case WM_INITMENU: case WM_MENUCHAR: case WM_QUERYNEWPALETTE: case WM_PALETTECHANGED:
        return 1;
    default:
        return m >= WM_USER && m < 0xC000;   /* application-defined messages */
    }
}

static LRESULT CALLBACK host_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    uint32_t proc = window_proc(hwnd);
    Ctx *c = t_ctx;
    if (!proc) return DefWindowProcA(hwnd, msg, wp, lp);

    if (msg == WM_CREATE || msg == WM_NCCREATE) {
        const CREATESTRUCTA *cs = (const CREATESTRUCTA *)lp;
        uint32_t g[12] = {(uint32_t)(uintptr_t)cs->lpCreateParams, (uint32_t)(uintptr_t)cs->hInstance,
                          (uint32_t)(uintptr_t)cs->hMenu, (uint32_t)(uintptr_t)cs->hwndParent,
                          (uint32_t)cs->cy, (uint32_t)cs->cx, (uint32_t)cs->y, (uint32_t)cs->x,
                          (uint32_t)cs->style, pending_name, pending_class, cs->dwExStyle};
        g[1] = 0x00400000u;              /* guest hInstance */
        uint32_t area;
        /* reserve the struct first so its address is known before the call */
        Ctx saved = *c;
        c->esp.d -= sizeof g;
        area = c->esp.d;
        memcpy(RAM + area, g, sizeof g);
        uint32_t args[4] = {(uint32_t)(uintptr_t)hwnd, msg, (uint32_t)wp, area};
        if (nxlat < 8) xlat[nxlat++] = (typeof(xlat[0])){hwnd, msg, area, lp};
        uint32_t r = guest_call(c, proc, 4, args);
        nxlat--;
        *c = saved;
        return (LRESULT)(int32_t)r;
    }
    if (!scalar_message(msg)) return DefWindowProcA(hwnd, msg, wp, lp);

    uint32_t args[4] = {(uint32_t)(uintptr_t)hwnd, msg, (uint32_t)wp, (uint32_t)lp};
    return (LRESULT)(int32_t)guest_call(c, proc, 4, args);
}

IMPORT(USER32, DefWindowProcA) {
    HWND hwnd = (HWND)(uintptr_t)ARG(0);
    UINT msg = ARG(1);
    LPARAM lp = (LPARAM)(int32_t)ARG(3);
    for (int i = nxlat - 1; i >= 0; i--)
        if (xlat[i].hwnd == hwnd && xlat[i].msg == msg && xlat[i].guest_lparam == ARG(3)) { lp = xlat[i].host_lparam; break; }
    if (msg == WM_CLOSE || (msg == WM_DESTROY && !GetParent(hwnd))) {
        /* Taz leaves WM_CLOSE to DefWindowProc, which destroys the window while the game loop
         * runs on, invisible (its per-frame message pump, 0x57F400, even discards WM_QUIT). The
         * original ran fullscreen without a close button; our windowed mode has one, and Alt+F4
         * sends WM_CLOSE too. Keep the window and end the process at the next message pump, the
         * game's frame boundary. */
        if (!quit_requested) logf_("[user32] window closed: exiting at the next frame\n");
        quit_requested = 1;
        if (msg == WM_CLOSE) RETURN_STDCALL(4, 0);
    }
    RETURN_STDCALL(4, (uint32_t)DefWindowProcA(hwnd, msg, (WPARAM)ARG(2), lp));
}

/* ------------------------------------------------------------ classes/windows */

IMPORT(USER32, RegisterClassA) {
    uint32_t wc = ARG(0);
    const char *name = gstr(M32(wc + 36));
    int i = 0;
    while (i < MAX_CLASSES && classes[i].proc) i++;
    if (i == MAX_CLASSES) fatal(t_ctx, "too many window classes");
    snprintf(classes[i].name, sizeof classes[i].name, "%s", name);
    classes[i].proc = M32(wc + 4);

    WNDCLASSA host = {0};
    host.style = M32(wc);
    host.lpfnWndProc = host_wndproc;
    host.cbClsExtra = (int)M32(wc + 8);
    host.cbWndExtra = (int)M32(wc + 12);
    host.hInstance = GetModuleHandleA(NULL);
    host.hIcon = (HICON)(uintptr_t)M32(wc + 20);
    host.hCursor = (HCURSOR)(uintptr_t)M32(wc + 24);
    host.hbrBackground = (HBRUSH)(uintptr_t)M32(wc + 28);
    host.lpszClassName = name;
    ATOM a = RegisterClassA(&host);
    logf_("[user32] RegisterClassA(\"%s\", proc %08X) -> %u\n", name, classes[i].proc, a);
    RETURN_STDCALL(1, a);
}

IMPORT(USER32, CreateWindowExA) {
    /* exStyle, class, title, style, x, y, w, h, parent, menu, hInstance, param */
    const char *cls = gstr(ARG(1));
    const char *title = ARG(2) ? gstr(ARG(2)) : "";
    pending_proc = class_proc(cls);
    pending_name = ARG(2);
    pending_class = ARG(1);
    HWND h = CreateWindowExA(ARG(0), cls, title, ARG(3), (int)ARG(4), (int)ARG(5), (int)ARG(6), (int)ARG(7),
                             (HWND)(uintptr_t)ARG(8), (HMENU)(uintptr_t)ARG(9), GetModuleHandleA(NULL),
                             (void *)(uintptr_t)ARG(11));
    pending_proc = 0;
    logf_("[user32] CreateWindowExA(\"%s\", \"%s\", style %08X, %dx%d at %d,%d) -> %p\n", cls, title, ARG(3),
          (int)ARG(6), (int)ARG(7), (int)ARG(4), (int)ARG(5), (void *)h);
    RETURN_STDCALL(12, (uint32_t)(uintptr_t)h);
}

/* ----------------------------------------------------------------- messages */

static void msg_from_guest(uint32_t g, MSG *m) {
    m->hwnd = (HWND)(uintptr_t)M32(g);
    m->message = M32(g + 4);
    m->wParam = M32(g + 8);
    m->lParam = (LPARAM)(int32_t)M32(g + 12);
    m->time = M32(g + 16);
    m->pt.x = (LONG)M32(g + 20);
    m->pt.y = (LONG)M32(g + 24);
}

static void msg_to_guest(const MSG *m, uint32_t g) {
    M32(g) = (uint32_t)(uintptr_t)m->hwnd;
    M32(g + 4) = m->message;
    M32(g + 8) = (uint32_t)m->wParam;
    M32(g + 12) = (uint32_t)m->lParam;
    M32(g + 16) = m->time;
    M32(g + 20) = (uint32_t)m->pt.x;
    M32(g + 24) = (uint32_t)m->pt.y;
}

IMPORT(USER32, PeekMessageA) {
    if (quit_requested) {                   /* window closed (see DefWindowProcA) */
        logf_("[user32] exit\n");
        fflush(NULL);
        ExitProcess(0);
    }
    MSG m;
    BOOL got = PeekMessageA(&m, (HWND)(uintptr_t)ARG(1), ARG(2), ARG(3), ARG(4));
    if (got) msg_to_guest(&m, ARG(0));
    RETURN_STDCALL(5, got);
}

IMPORT(USER32, TranslateMessage) {
    MSG m;
    msg_from_guest(ARG(0), &m);
    RETURN_STDCALL(1, TranslateMessage(&m));
}

IMPORT(USER32, DispatchMessageA) {
    MSG m;
    msg_from_guest(ARG(0), &m);
    RETURN_STDCALL(1, (uint32_t)DispatchMessageA(&m));
}

IMPORT(USER32, PostMessageA) {
    RETURN_STDCALL(4, PostMessageA((HWND)(uintptr_t)ARG(0), ARG(1), ARG(2), (LPARAM)(int32_t)ARG(3)));
}

IMPORT(USER32, PostQuitMessage) { PostQuitMessage((int)ARG(0)); RETURN_STDCALL(1, 0); }

/* ------------------------------------------------------------ simple calls */

#define H(i) ((HWND)(uintptr_t)ARG(i))

IMPORT(USER32, LoadIconA) {
    /* the game asks for its own icon in TAZ.EXE, which is not a host module: use the recomp icon
     * embedded in our executable (runtime/taz.rc) */
    HICON h = LoadIconA(GetModuleHandleA(NULL), MAKEINTRESOURCEA(1));
    RETURN_STDCALL(2, (uint32_t)(uintptr_t)(h ? h : LoadIconA(NULL, (LPCSTR)IDI_APPLICATION)));
}

IMPORT(USER32, LoadCursorA) {
    uint32_t id = ARG(1);
    LPCSTR name = id < 0x10000 ? (LPCSTR)(uintptr_t)id : (LPCSTR)IDC_ARROW;
    HCURSOR h = ARG(0) ? LoadCursorA(NULL, (LPCSTR)IDC_ARROW) : LoadCursorA(NULL, name);
    RETURN_STDCALL(2, (uint32_t)(uintptr_t)h);
}

IMPORT(USER32, ShowCursor)          { RETURN_STDCALL(1, (uint32_t)ShowCursor(ARG(0))); }
IMPORT(USER32, SetFocus)            { RETURN_STDCALL(1, (uint32_t)(uintptr_t)SetFocus(H(0))); }
IMPORT(USER32, SetForegroundWindow) { RETURN_STDCALL(1, SetForegroundWindow(H(0))); }
IMPORT(USER32, SetWindowTextA)      { RETURN_STDCALL(2, SetWindowTextA(H(0), gstr(ARG(1)))); }

IMPORT(USER32, SetWindowPos) {
    RETURN_STDCALL(7, SetWindowPos(H(0), (HWND)(uintptr_t)(int32_t)ARG(1), (int)ARG(2), (int)ARG(3), (int)ARG(4),
                                   (int)ARG(5), ARG(6)));
}

IMPORT(USER32, AdjustWindowRect)   { RETURN_STDCALL(3, AdjustWindowRect((RECT *)(RAM + ARG(0)), ARG(1), ARG(2))); }
IMPORT(USER32, AdjustWindowRectEx) {
    RETURN_STDCALL(4, AdjustWindowRectEx((RECT *)(RAM + ARG(0)), ARG(1), ARG(2), ARG(3)));
}

IMPORT(USER32, SystemParametersInfoA) {
    uint32_t action = ARG(0);
    switch (action) {
    case SPI_GETWORKAREA:
        RETURN_STDCALL(4, SystemParametersInfoA(action, 0, RAM + ARG(2), 0));
    case SPI_GETSCREENSAVEACTIVE: case SPI_GETLOWPOWERACTIVE: case SPI_GETPOWEROFFACTIVE: {
        BOOL v = FALSE;
        BOOL ok = SystemParametersInfoA(action, 0, &v, 0);
        if (ARG(2)) M32(ARG(2)) = (uint32_t)v;
        RETURN_STDCALL(4, ok);
    }
    default:
        /* setters (screensaver, sticky keys, ...) would change host-wide settings: ignore */
        logf_("[user32] SystemParametersInfoA(%04X) ignored\n", action);
        RETURN_STDCALL(4, 1);
    }
}

IMPORT(USER32, MessageBoxA) {
    logf_("[user32] MessageBoxA(\"%s\", \"%s\")\n", ARG(2) ? gstr(ARG(2)) : "", ARG(1) ? gstr(ARG(1)) : "");
    RETURN_STDCALL(4, MessageBoxA(H(0), ARG(1) ? gstr(ARG(1)) : NULL, ARG(2) ? gstr(ARG(2)) : NULL, ARG(3)));
}

IMPORT(USER32, MessageBoxW) {
    RETURN_STDCALL(4, MessageBoxW(H(0), ARG(1) ? (LPCWSTR)(RAM + ARG(1)) : NULL,
                                  ARG(2) ? (LPCWSTR)(RAM + ARG(2)) : NULL, ARG(3)));
}

/* wvsprintfA(buffer, format, va_list): the va_list is a guest pointer to 32-bit arguments.
 * Supports wsprintf's conversions (no floating point): c d i u x X s S p with flags/width/precision. */
IMPORT(USER32, wvsprintfA) {
    char *out = gstr(ARG(0));
    const char *f = gstr(ARG(1));
    uint32_t ap = ARG(2);
    size_t n = 0, cap = 1024;          /* wsprintf's documented maximum */
    while (*f && n + 1 < cap) {
        if (*f != '%') { out[n++] = *f++; continue; }
        char spec[32];
        size_t k = 0;
        spec[k++] = *f++;
        while (*f && strchr("-#0 +", *f) && k < 20) spec[k++] = *f++;
        while (*f >= '0' && *f <= '9' && k < 24) spec[k++] = *f++;
        if (*f == '.') { spec[k++] = *f++; while (*f >= '0' && *f <= '9' && k < 28) spec[k++] = *f++; }
        int wide = 0;
        while (*f == 'l' || *f == 'h') { wide = *f == 'l'; f++; }   /* sizes are all 32-bit here */
        char conv = *f ? *f++ : 0;
        int r = 0;
        switch (conv) {
        case 'd': case 'i': case 'u': case 'x': case 'X': case 'c':
            spec[k++] = conv; spec[k] = 0;
            r = snprintf(out + n, cap - n, spec, M32(ap)); ap += 4; break;
        case 'p':
            r = snprintf(out + n, cap - n, "%08X", M32(ap)); ap += 4; break;
        case 's': case 'S':
            if (conv == 'S' || wide) { spec[k++] = 'l'; }
            spec[k++] = 's'; spec[k] = 0;
            if (conv == 'S' || wide) r = snprintf(out + n, cap - n, spec, M32(ap) ? (wchar_t *)(RAM + M32(ap)) : L"(null)");
            else r = snprintf(out + n, cap - n, spec, M32(ap) ? gstr(M32(ap)) : "(null)");
            ap += 4; break;
        case '%':
            out[n] = '%'; r = 1; break;
        default:
            r = 0; break;
        }
        if (r > 0) n += (size_t)r < cap - n ? (size_t)r : cap - n - 1;
    }
    out[n] = 0;
    RETURN_STDCALL(3, n);
}
