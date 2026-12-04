/* Linux build: windows and messages on SDL2, for the runtime's USER32 layer (user32.c).
 *
 * Each window is an SDL window (created with SDL_WINDOW_VULKAN for DXVK's SDL2 WSI). Window
 * handles are small integers; hostwin_sdl_window() gives DXVK the SDL_Window behind one.
 * PeekMessageA pumps SDL events into a Win32-style message queue (keys, mouse, focus, size,
 * close); DispatchMessageA calls the window class procedure, as on Windows. Size changes are
 * posted rather than sent, so guest window procedures only run from the game's message pump. */
#include <stdio.h>
#include <string.h>

#include <SDL2/SDL.h>
#include <windows.h>

#include "sdl_host.h"

#define WIN_BASE 0x00020000u
#define MAX_WINDOWS 16
#define MAX_CLASSES 16
#define QUEUE 512

typedef struct { char name[64]; WNDPROC proc; UINT style; } Class;
typedef struct {
    int used;
    SDL_Window *sdl;
    WNDPROC proc;
    char cls[64];
    DWORD style, ex;
    HWND parent;
    LONG userdata;
} Win;

static Class classes[MAX_CLASSES];
static Win wins[MAX_WINDOWS];
static MSG queue[QUEUE];
static int qhead, qcount;
static SDL_mutex *qlock;
static int cursor_count;
static DWORD main_tid;

/* ------------------------------------------------------------------ setup */

void sdl_host_init(void) {
    static int done;
    if (done) return;
    done = 1;
    SDL_SetHint(SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS, "0");
    SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_GAMECONTROLLER | SDL_INIT_JOYSTICK) != 0)
        fprintf(stderr, "[host] SDL_Init: %s\n", SDL_GetError());
    if (!getenv("DXVK_WSI_DRIVER")) setenv("DXVK_WSI_DRIVER", "SDL2", 1);
    qlock = SDL_CreateMutex();
    main_tid = GetCurrentThreadId();
}

static Win *win_of(HWND h) {
    uintptr_t v = (uintptr_t)h;
    if (v < WIN_BASE || (v - WIN_BASE) % 4 || (v - WIN_BASE) / 4 >= MAX_WINDOWS) return NULL;
    Win *w = &wins[(v - WIN_BASE) / 4];
    return w->used ? w : NULL;
}
static HWND handle_of(const Win *w) { return (HWND)(uintptr_t)(WIN_BASE + 4u * (unsigned)(w - wins)); }

static Win *win_of_sdl(Uint32 id) {
    SDL_Window *s = SDL_GetWindowFromID(id);
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (wins[i].used && wins[i].sdl == s) return &wins[i];
    return NULL;
}

static Win *main_win(void) {
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (wins[i].used && !wins[i].parent) return &wins[i];
    return NULL;
}

void *hostwin_sdl_window(HWND h) {
    Win *w = win_of(h);
    if (!w) w = main_win();
    return w ? w->sdl : NULL;
}

HWND hostwin_from_sdl(void *sdl) {
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (wins[i].used && wins[i].sdl == sdl) return handle_of(&wins[i]);
    return NULL;
}

/* -------------------------------------------------------------- the queue */

static void post(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    SDL_LockMutex(qlock);
    if (qcount < QUEUE) {
        MSG *m = &queue[(qhead + qcount++) % QUEUE];
        m->hwnd = h;
        m->message = msg;
        m->wParam = wp;
        m->lParam = lp;
        m->time = GetTickCount();
        GetCursorPos(&m->pt);
    }
    SDL_UnlockMutex(qlock);
}

BOOL PostMessageA(HWND h, UINT msg, WPARAM wp, LPARAM lp) { post(h, msg, wp, lp); return TRUE; }
void PostQuitMessage(int code) { post(NULL, WM_QUIT, (WPARAM)code, 0); }

/* SDL key -> Windows virtual key */
static UINT vk_of(SDL_Keycode k, SDL_Scancode sc) {
    if (k >= 'a' && k <= 'z') return (UINT)(k - 'a' + 'A');
    if (k >= '0' && k <= '9') return (UINT)k;
    if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F12) return VK_F1 + (UINT)(sc - SDL_SCANCODE_F1);
    if (sc >= SDL_SCANCODE_KP_1 && sc <= SDL_SCANCODE_KP_9) return VK_NUMPAD0 + 1 + (UINT)(sc - SDL_SCANCODE_KP_1);
    switch (sc) {
    case SDL_SCANCODE_KP_0: return VK_NUMPAD0;
    case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: return VK_RETURN;
    case SDL_SCANCODE_ESCAPE: return VK_ESCAPE;
    case SDL_SCANCODE_BACKSPACE: return VK_BACK;
    case SDL_SCANCODE_TAB: return VK_TAB;
    case SDL_SCANCODE_SPACE: return VK_SPACE;
    case SDL_SCANCODE_LEFT: return VK_LEFT;
    case SDL_SCANCODE_RIGHT: return VK_RIGHT;
    case SDL_SCANCODE_UP: return VK_UP;
    case SDL_SCANCODE_DOWN: return VK_DOWN;
    case SDL_SCANCODE_LSHIFT: case SDL_SCANCODE_RSHIFT: return VK_SHIFT;
    case SDL_SCANCODE_LCTRL: case SDL_SCANCODE_RCTRL: return VK_CONTROL;
    case SDL_SCANCODE_LALT: case SDL_SCANCODE_RALT: return VK_MENU;
    case SDL_SCANCODE_PAUSE: return VK_PAUSE;
    case SDL_SCANCODE_CAPSLOCK: return VK_CAPITAL;
    case SDL_SCANCODE_PAGEUP: return VK_PRIOR;
    case SDL_SCANCODE_PAGEDOWN: return VK_NEXT;
    case SDL_SCANCODE_HOME: return VK_HOME;
    case SDL_SCANCODE_END: return VK_END;
    case SDL_SCANCODE_INSERT: return VK_INSERT;
    case SDL_SCANCODE_DELETE: return VK_DELETE;
    case SDL_SCANCODE_PRINTSCREEN: return VK_SNAPSHOT;
    case SDL_SCANCODE_KP_MULTIPLY: return VK_MULTIPLY;
    case SDL_SCANCODE_KP_PLUS: return VK_ADD;
    case SDL_SCANCODE_KP_MINUS: return VK_SUBTRACT;
    case SDL_SCANCODE_KP_PERIOD: return VK_DECIMAL;
    case SDL_SCANCODE_KP_DIVIDE: return VK_DIVIDE;
    case SDL_SCANCODE_SEMICOLON: return VK_OEM_1;
    case SDL_SCANCODE_EQUALS: return VK_OEM_PLUS;
    case SDL_SCANCODE_COMMA: return VK_OEM_COMMA;
    case SDL_SCANCODE_MINUS: return VK_OEM_MINUS;
    case SDL_SCANCODE_PERIOD: return VK_OEM_PERIOD;
    case SDL_SCANCODE_SLASH: return VK_OEM_2;
    case SDL_SCANCODE_GRAVE: return VK_OEM_3;
    case SDL_SCANCODE_LEFTBRACKET: return VK_OEM_4;
    case SDL_SCANCODE_BACKSLASH: return VK_OEM_5;
    case SDL_SCANCODE_RIGHTBRACKET: return VK_OEM_6;
    case SDL_SCANCODE_APOSTROPHE: return VK_OEM_7;
    default: return 0;
    }
}

static WPARAM mouse_keys(void) {
    Uint32 b = SDL_GetMouseState(NULL, NULL);
    return (b & SDL_BUTTON_LMASK ? MK_LBUTTON : 0) | (b & SDL_BUTTON_RMASK ? MK_RBUTTON : 0) |
           (b & SDL_BUTTON_MMASK ? MK_MBUTTON : 0);
}

static void translate(const SDL_Event *e) {
    Win *w;
    switch (e->type) {
    case SDL_QUIT:
        if ((w = main_win())) post(handle_of(w), WM_CLOSE, 0, 0);
        break;
    case SDL_WINDOWEVENT:
        if (!(w = win_of_sdl(e->window.windowID))) break;
        switch (e->window.event) {
        case SDL_WINDOWEVENT_CLOSE: post(handle_of(w), WM_CLOSE, 0, 0); break;
        case SDL_WINDOWEVENT_FOCUS_GAINED:
            post(handle_of(w), WM_ACTIVATEAPP, 1, 0);
            post(handle_of(w), WM_ACTIVATE, WA_ACTIVE, 0);
            post(handle_of(w), WM_SETFOCUS, 0, 0);
            break;
        case SDL_WINDOWEVENT_FOCUS_LOST:
            post(handle_of(w), WM_ACTIVATE, WA_INACTIVE, 0);
            post(handle_of(w), WM_ACTIVATEAPP, 0, 0);
            post(handle_of(w), WM_KILLFOCUS, 0, 0);
            break;
        case SDL_WINDOWEVENT_SIZE_CHANGED:
            post(handle_of(w), WM_SIZE, SIZE_RESTORED, MAKELPARAM(e->window.data1, e->window.data2));
            break;
        case SDL_WINDOWEVENT_MOVED:
            post(handle_of(w), WM_MOVE, 0, MAKELPARAM(e->window.data1, e->window.data2));
            break;
        case SDL_WINDOWEVENT_MINIMIZED: post(handle_of(w), WM_SIZE, SIZE_MINIMIZED, 0); break;
        default: break;
        }
        break;
    case SDL_KEYDOWN: case SDL_KEYUP: {
        if (!(w = win_of_sdl(e->key.windowID)) && !(w = main_win())) break;
        UINT vk = vk_of(e->key.keysym.sym, e->key.keysym.scancode);
        if (!vk) break;
        int up = e->type == SDL_KEYUP, alt = (e->key.keysym.mod & KMOD_ALT) != 0;
        int sc = sdl_to_dik(e->key.keysym.scancode);
        LPARAM lp = 1 | (LPARAM)(sc & 0x7F) << 16 | (LPARAM)(sc & 0x80 ? 1 : 0) << 24 | (LPARAM)alt << 29 |
                    (LPARAM)(up || e->key.repeat) << 30 | (LPARAM)up << 31;
        UINT msg = alt || vk == VK_F1 + 9 ? (up ? WM_SYSKEYUP : WM_SYSKEYDOWN) : (up ? WM_KEYUP : WM_KEYDOWN);
        post(handle_of(w), msg, vk, lp);
        break;
    }
    case SDL_TEXTINPUT:
        if (!(w = win_of_sdl(e->text.windowID)) && !(w = main_win())) break;
        for (const unsigned char *s = (const unsigned char *)e->text.text; *s; s++)
            if (*s < 0x80) post(handle_of(w), WM_CHAR, *s, 1);
        break;
    case SDL_MOUSEMOTION:
        if ((w = win_of_sdl(e->motion.windowID)))
            post(handle_of(w), WM_MOUSEMOVE, mouse_keys(), MAKELPARAM(e->motion.x, e->motion.y));
        break;
    case SDL_MOUSEBUTTONDOWN: case SDL_MOUSEBUTTONUP: {
        if (!(w = win_of_sdl(e->button.windowID))) break;
        int down = e->type == SDL_MOUSEBUTTONDOWN;
        UINT msg = e->button.button == SDL_BUTTON_LEFT ? (down ? WM_LBUTTONDOWN : WM_LBUTTONUP)
                 : e->button.button == SDL_BUTTON_RIGHT ? (down ? WM_RBUTTONDOWN : WM_RBUTTONUP)
                 : e->button.button == SDL_BUTTON_MIDDLE ? (down ? WM_MBUTTONDOWN : WM_MBUTTONUP) : 0;
        if (msg) post(handle_of(w), msg, mouse_keys(), MAKELPARAM(e->button.x, e->button.y));
        break;
    }
    case SDL_MOUSEWHEEL:
        if ((w = win_of_sdl(e->wheel.windowID))) post(handle_of(w), WM_MOUSEWHEEL, (WPARAM)(uint16_t)(e->wheel.y * 120) << 16, 0);
        break;
    default: break;
    }
}

static void pump(void) {
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        input_sdl_event(&e);
        translate(&e);
    }
}

static int matches(const MSG *m, HWND h, UINT lo, UINT hi) {
    if (m->message == WM_QUIT) return 1;
    if (h == (HWND)(intptr_t)-1 ? m->hwnd != NULL : h && m->hwnd != h) return 0;
    return (!lo && !hi) || (m->message >= lo && m->message <= hi);
}

BOOL PeekMessageA(LPMSG out, HWND h, UINT lo, UINT hi, UINT remove) {
    if (GetCurrentThreadId() == main_tid) pump();
    BOOL got = FALSE;
    SDL_LockMutex(qlock);
    for (int i = 0; i < qcount; i++) {
        MSG *m = &queue[(qhead + i) % QUEUE];
        if (!matches(m, h, lo, hi)) continue;
        *out = *m;
        got = TRUE;
        if (remove & PM_REMOVE) {
            for (int k = i; k > 0; k--) queue[(qhead + k) % QUEUE] = queue[(qhead + k - 1) % QUEUE];
            qhead = (qhead + 1) % QUEUE;
            qcount--;
        }
        break;
    }
    SDL_UnlockMutex(qlock);
    return got;
}

BOOL TranslateMessage(const MSG *m) { (void)m; return TRUE; }      /* WM_CHAR comes from SDL text input */

LRESULT DispatchMessageA(const MSG *m) {
    Win *w = win_of(m->hwnd);
    return w && w->proc ? w->proc(m->hwnd, m->message, m->wParam, m->lParam) : 0;
}

/* ------------------------------------------------------- classes, windows */

ATOM RegisterClassA(const WNDCLASSA *wc) {
    for (int i = 0; i < MAX_CLASSES; i++)
        if (!classes[i].proc) {
            snprintf(classes[i].name, sizeof classes[i].name, "%s", wc->lpszClassName);
            classes[i].proc = wc->lpfnWndProc;
            classes[i].style = wc->style;
            return (ATOM)(0xC000 + i);
        }
    return 0;
}

BOOL UnregisterClassA(LPCSTR name, HINSTANCE inst) {
    (void)inst;
    for (int i = 0; i < MAX_CLASSES; i++)
        if (classes[i].proc && !strcasecmp(classes[i].name, name)) { classes[i].proc = NULL; return TRUE; }
    return FALSE;
}

int GetClassNameA(HWND h, LPSTR out, int n) {
    Win *w = win_of(h);
    if (!w || n <= 0) return 0;
    snprintf(out, (size_t)n, "%s", w->cls);
    return (int)strlen(out);
}

static int is_fullscreen_rect(int x, int y, int cx, int cy, int display) {
    SDL_Rect b;
    return !SDL_GetDisplayBounds(display, &b) && x == b.x && y == b.y && cx == b.w && cy == b.h;
}

HWND CreateWindowExA(DWORD ex, LPCSTR cls, LPCSTR title, DWORD style, int x, int y, int w, int h, HWND parent,
                     HMENU menu, HINSTANCE inst, LPVOID param) {
    sdl_host_init();
    WNDPROC proc = NULL;
    for (int i = 0; i < MAX_CLASSES; i++)
        if (classes[i].proc && !strcasecmp(classes[i].name, cls)) proc = classes[i].proc;
    Win *win = NULL;
    for (int i = 0; i < MAX_WINDOWS && !win; i++)
        if (!wins[i].used) win = &wins[i];
    if (!win) return NULL;
    if (w == CW_USEDEFAULT || w <= 0) w = 640;
    if (h == CW_USEDEFAULT || h <= 0) h = 480;
    Uint32 flags = SDL_WINDOW_VULKAN | SDL_WINDOW_HIDDEN | SDL_WINDOW_ALLOW_HIGHDPI;
    if (style & WS_THICKFRAME) flags |= SDL_WINDOW_RESIZABLE;
    if ((style & WS_POPUP) && !(style & WS_CAPTION)) flags |= SDL_WINDOW_BORDERLESS;
    SDL_Window *s = SDL_CreateWindow(title && *title ? title : "Taz: Wanted",
                                     x == CW_USEDEFAULT ? (int)SDL_WINDOWPOS_CENTERED : x,
                                     y == CW_USEDEFAULT ? (int)SDL_WINDOWPOS_CENTERED : y, w, h, flags);
    if (!s) { fprintf(stderr, "[host] SDL_CreateWindow: %s\n", SDL_GetError()); return NULL; }
    sdl_host_set_icon(s);
    memset(win, 0, sizeof *win);
    win->used = 1;
    win->sdl = s;
    win->proc = proc;
    win->style = style;
    win->ex = ex;
    win->parent = parent;
    snprintf(win->cls, sizeof win->cls, "%s", cls);
    HWND hwnd = handle_of(win);

    CREATESTRUCTA cs = {param, inst, menu, parent, h, w, y, x, (LONG)style, title, cls, ex};
    if (proc && !proc(hwnd, WM_NCCREATE, 0, (LPARAM)&cs)) { DestroyWindow(hwnd); return NULL; }
    if (proc && proc(hwnd, WM_CREATE, 0, (LPARAM)&cs) == -1) { DestroyWindow(hwnd); return NULL; }
    if (style & WS_VISIBLE) ShowWindow(hwnd, SW_SHOW);
    return hwnd;
}

BOOL DestroyWindow(HWND h) {
    Win *w = win_of(h);
    if (!w) return FALSE;
    if (w->proc) { w->proc(h, WM_DESTROY, 0, 0); w->proc(h, WM_NCDESTROY, 0, 0); }
    SDL_DestroyWindow(w->sdl);
    w->used = 0;
    return TRUE;
}

LRESULT DefWindowProcA(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    (void)lp;
    switch (msg) {
    case WM_CLOSE: DestroyWindow(h); return 0;
    case WM_NCCREATE: case WM_NCACTIVATE: case WM_ERASEBKGND: return 1;
    case WM_NCHITTEST: return 1;                    /* HTCLIENT */
    case WM_MOUSEACTIVATE: return 1;                /* MA_ACTIVATE */
    case WM_SYSCOMMAND: if ((wp & 0xFFF0) == SC_CLOSE) post(h, WM_CLOSE, 0, 0); return 0;
    default: return 0;
    }
}

BOOL ShowWindow(HWND h, int cmd) {
    Win *w = win_of(h);
    if (!w) return FALSE;
    BOOL was = (SDL_GetWindowFlags(w->sdl) & SDL_WINDOW_SHOWN) != 0;
    if (cmd == SW_HIDE) { SDL_HideWindow(w->sdl); w->style &= ~WS_VISIBLE; }
    else { SDL_ShowWindow(w->sdl); SDL_RaiseWindow(w->sdl); w->style |= WS_VISIBLE; }
    return was;
}

BOOL IsWindowVisible(HWND h) {
    Win *w = win_of(h);
    return w && (SDL_GetWindowFlags(w->sdl) & SDL_WINDOW_SHOWN);
}

/* style changes: borders follow WS_CAPTION; a captionless popup covering the display is made
 * a desktop-fullscreen window (the launcher's "borderless" mode) */
static void apply_style(Win *w) {
    SDL_SetWindowBordered(w->sdl, (w->style & WS_CAPTION) ? SDL_TRUE : SDL_FALSE);
    SDL_SetWindowResizable(w->sdl, (w->style & WS_THICKFRAME) ? SDL_TRUE : SDL_FALSE);
}

BOOL SetWindowPos(HWND h, HWND after, int x, int y, int cx, int cy, UINT flags) {
    (void)after;
    Win *w = win_of(h);
    if (!w) return FALSE;
    if (flags & SWP_FRAMECHANGED) apply_style(w);
    int display = SDL_GetWindowDisplayIndex(w->sdl);
    if (!(flags & SWP_NOSIZE) && !(flags & SWP_NOMOVE) && !(w->style & WS_CAPTION) &&
        is_fullscreen_rect(x, y, cx, cy, display < 0 ? 0 : display)) {
        SDL_SetWindowFullscreen(w->sdl, SDL_WINDOW_FULLSCREEN_DESKTOP);
    } else {
        if (SDL_GetWindowFlags(w->sdl) & SDL_WINDOW_FULLSCREEN) SDL_SetWindowFullscreen(w->sdl, 0);
        if (!(flags & SWP_NOSIZE)) SDL_SetWindowSize(w->sdl, cx, cy);
        if (!(flags & SWP_NOMOVE)) SDL_SetWindowPosition(w->sdl, x, y);
    }
    if (flags & SWP_SHOWWINDOW) ShowWindow(h, SW_SHOW);
    if (flags & SWP_HIDEWINDOW) ShowWindow(h, SW_HIDE);
    return TRUE;
}

LONG GetWindowLongA(HWND h, int idx) {
    Win *w = win_of(h);
    if (!w) return 0;
    switch (idx) {
    case GWL_STYLE: return (LONG)w->style;
    case GWL_EXSTYLE: return (LONG)w->ex;
    case GWL_USERDATA: return w->userdata;
    default: return 0;
    }
}

LONG SetWindowLongA(HWND h, int idx, LONG v) {
    Win *w = win_of(h);
    if (!w) return 0;
    LONG old = GetWindowLongA(h, idx);
    switch (idx) {
    case GWL_STYLE:
        w->style = (DWORD)v;
        if (v & WS_VISIBLE) ShowWindow(h, SW_SHOW);
        break;
    case GWL_EXSTYLE: w->ex = (DWORD)v; break;
    case GWL_USERDATA: w->userdata = v; break;
    default: break;
    }
    return old;
}

ULONG_PTR GetClassLongPtrA(HWND h, int idx) { (void)h; (void)idx; return 0; }

/* SDL sizes and positions windows by their client area: no frame to account for */
BOOL AdjustWindowRect(LPRECT r, DWORD style, BOOL menu) { (void)r; (void)style; (void)menu; return TRUE; }
BOOL AdjustWindowRectEx(LPRECT r, DWORD style, BOOL menu, DWORD ex) { (void)ex; return AdjustWindowRect(r, style, menu); }

BOOL GetClientRect(HWND h, LPRECT r) {
    Win *w = win_of(h);
    if (!w) return FALSE;
    int cx, cy;
    SDL_GetWindowSize(w->sdl, &cx, &cy);
    r->left = r->top = 0;
    r->right = cx;
    r->bottom = cy;
    return TRUE;
}

BOOL GetWindowRect(HWND h, LPRECT r) {
    Win *w = win_of(h);
    if (!w) return FALSE;
    int x, y, cx, cy;
    SDL_GetWindowPosition(w->sdl, &x, &y);
    SDL_GetWindowSize(w->sdl, &cx, &cy);
    r->left = x;
    r->top = y;
    r->right = x + cx;
    r->bottom = y + cy;
    return TRUE;
}

BOOL ClientToScreen(HWND h, LPPOINT p) {
    Win *w = win_of(h);
    if (!w) return FALSE;
    int x, y;
    SDL_GetWindowPosition(w->sdl, &x, &y);
    p->x += x;
    p->y += y;
    return TRUE;
}

BOOL ScreenToClient(HWND h, LPPOINT p) {
    Win *w = win_of(h);
    if (!w) return FALSE;
    int x, y;
    SDL_GetWindowPosition(w->sdl, &x, &y);
    p->x -= x;
    p->y -= y;
    return TRUE;
}

BOOL GetCursorPos(LPPOINT p) {
    int x = 0, y = 0;
    if (SDL_WasInit(SDL_INIT_VIDEO)) SDL_GetGlobalMouseState(&x, &y);
    p->x = x;
    p->y = y;
    return TRUE;
}

HCURSOR SetCursor(HCURSOR c) { static HCURSOR cur; HCURSOR old = cur; cur = c; return old; }

int ShowCursor(BOOL show) {
    cursor_count += show ? 1 : -1;
    if (SDL_WasInit(SDL_INIT_VIDEO)) SDL_ShowCursor(cursor_count >= 0 ? SDL_ENABLE : SDL_DISABLE);
    return cursor_count;
}

HCURSOR LoadCursorA(HINSTANCE inst, LPCSTR name) { (void)inst; (void)name; return (HCURSOR)(uintptr_t)0x00010010u; }
HICON LoadIconA(HINSTANCE inst, LPCSTR name) { (void)inst; (void)name; return (HICON)(uintptr_t)0x00010020u; }

DWORD GetWindowThreadProcessId(HWND h, LPDWORD pid) {
    (void)h;
    if (pid) *pid = GetCurrentProcessId();
    return main_tid;
}

HWND GetParent(HWND h) { Win *w = win_of(h); return w ? w->parent : NULL; }

HWND GetActiveWindow(void) {
    SDL_Window *f = SDL_WasInit(SDL_INIT_VIDEO) ? SDL_GetKeyboardFocus() : NULL;
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (wins[i].used && wins[i].sdl == f) return handle_of(&wins[i]);
    return NULL;
}

HWND GetForegroundWindow(void) { return GetActiveWindow(); }

HWND GetTopWindow(HWND h) {
    (void)h;
    Win *w = main_win();
    return w ? handle_of(w) : NULL;
}

HWND GetWindow(HWND h, UINT cmd) { return cmd == GW_OWNER ? GetParent(h) : NULL; }

HWND SetFocus(HWND h) {
    HWND old = GetActiveWindow();
    Win *w = win_of(h);
    if (w) SDL_RaiseWindow(w->sdl);
    return old;
}

BOOL SetForegroundWindow(HWND h) { SetFocus(h); return TRUE; }

BOOL SetWindowTextA(HWND h, LPCSTR s) {
    Win *w = win_of(h);
    if (!w) return FALSE;
    SDL_SetWindowTitle(w->sdl, s);
    return TRUE;
}

/* ------------------------------------------------------- displays, boxes */

int GetSystemMetrics(int idx) {
    sdl_host_init();
    SDL_Rect b = {0, 0, 1280, 800};
    SDL_GetDisplayBounds(0, &b);
    switch (idx) {
    case SM_CXSCREEN: case SM_CXFULLSCREEN: return b.w;
    case SM_CYSCREEN: case SM_CYFULLSCREEN: return b.h;
    case SM_CMONITORS: return SDL_GetNumVideoDisplays();
    default: return 0;
    }
}

BOOL SystemParametersInfoA(UINT action, UINT param, PVOID pv, UINT win_ini) {
    (void)param; (void)win_ini;
    if (action == SPI_GETWORKAREA) {
        sdl_host_init();
        SDL_Rect b = {0, 0, 1280, 800};
        SDL_GetDisplayUsableBounds(0, &b);
        RECT *r = pv;
        r->left = b.x;
        r->top = b.y;
        r->right = b.x + b.w;
        r->bottom = b.y + b.h;
        return TRUE;
    }
    if (pv) memset(pv, 0, sizeof(BOOL));
    return TRUE;
}

HMONITOR MonitorFromWindow(HWND h, DWORD flags) {
    (void)flags;
    Win *w = win_of(h);
    int d = w ? SDL_GetWindowDisplayIndex(w->sdl) : 0;
    return (HMONITOR)(uintptr_t)(d < 0 ? 1 : d + 1);
}

BOOL GetMonitorInfoA(HMONITOR m, LPMONITORINFO mi) {
    int d = (int)(uintptr_t)m - 1;
    SDL_Rect b = {0, 0, 1280, 800}, u;
    SDL_GetDisplayBounds(d, &b);
    if (SDL_GetDisplayUsableBounds(d, &u)) u = b;
    mi->rcMonitor = (RECT){b.x, b.y, b.x + b.w, b.y + b.h};
    mi->rcWork = (RECT){u.x, u.y, u.x + u.w, u.y + u.h};
    mi->dwFlags = d == 0 ? MONITORINFOF_PRIMARY : 0;
    return TRUE;
}

int MessageBoxA(HWND h, LPCSTR text, LPCSTR caption, UINT type) {
    Win *w = win_of(h);
    fprintf(stderr, "[host] message box \"%s\": %s\n", caption ? caption : "", text ? text : "");
    Uint32 f = (type & 0xF0) == MB_ICONERROR ? SDL_MESSAGEBOX_ERROR
             : (type & 0xF0) == MB_ICONWARNING ? SDL_MESSAGEBOX_WARNING : SDL_MESSAGEBOX_INFORMATION;
    SDL_ShowSimpleMessageBox(f, caption ? caption : "Taz: Wanted", text ? text : "", w ? w->sdl : NULL);
    return IDOK;
}

static void utf16_to_utf8(const uint16_t *s, char *out, size_t n) {
    size_t k = 0;
    for (; s && *s && k + 4 < n; s++) {
        unsigned c = *s;
        if (c < 0x80) out[k++] = (char)c;
        else if (c < 0x800) { out[k++] = (char)(0xC0 | c >> 6); out[k++] = (char)(0x80 | (c & 0x3F)); }
        else { out[k++] = (char)(0xE0 | c >> 12); out[k++] = (char)(0x80 | (c >> 6 & 0x3F)); out[k++] = (char)(0x80 | (c & 0x3F)); }
    }
    out[k] = 0;
}

int MessageBoxW(HWND h, const uint16_t *text, const uint16_t *caption, UINT type) {
    char t[1024], c[256];
    utf16_to_utf8(text, t, sizeof t);
    utf16_to_utf8(caption, c, sizeof c);
    return MessageBoxA(h, t, c, type);
}
