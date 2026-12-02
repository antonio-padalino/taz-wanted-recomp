/* Taz: Wanted (recompiled) launcher.
 *
 * Edits the game's own settings file (game/c_drive/TazWanted/taz.dat - the format config.exe
 * wrote, decoded from TAZ.EXE's reader) and the runtime's settings.ini, then starts taz.exe
 * from the launcher's own folder (play/ for the published build). See README "Launcher".
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <commctrl.h>
#include <shellapi.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ taz.dat */

#define TAZDAT_SIZE 0x16C
#define P_BLOCK(p) ((p) ? 0xD8 : 0x48)          /* player control blocks, 0x90 bytes each */
#define NUM_ACTIONS 14

static const char *ACTION_NAMES[NUM_ACTIONS] = {
    "Move left", "Move right", "Move forward", "Move back", "Jump", "Spin", "Tip-toe", "Bite",
    "Rant / special", "Look around", "Rotate camera left", "Rotate camera right", "Pause", "Map",
};
/* dword index of each action inside a player block (decoded from TAZ.EXE 0x48AB10) */
static const int ACTION_FIELD[NUM_ACTIONS] = {4, 5, 6, 7, 8, 9, 0xA, 0xB, 0xC, 0xD, 0xE, 0xF, 0x10, 0x11};
/* defaults from TAZ.EXE 0x48C100 (= the manual's default controls), as DirectInput scan codes */
static const uint8_t DEFAULT_KEYS[2][NUM_ACTIONS] = {
    {0xCB, 0xCD, 0xC8, 0xD0, 0x2E, 0x21, 0x2D, 0x13, 0x20, 0x2F, 0x12, 0x14, 0x19, 0x39},
    {0x4B, 0x4D, 0x48, 0x50, 0x52, 0x9C, 0x49, 0x4A, 0x4C, 0x51, 0x47, 0x4F, 0x19, 0x39},
};
/* the keys the engine can bind (TAZ.EXE table at 0x658848) */
static const uint8_t VALID_KEYS[] = {
    0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x1e, 0x30, 0x2e,
    0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32, 0x31, 0x18, 0x19, 0x10, 0x13, 0x1f, 0x14, 0x16,
    0x2f, 0x11, 0x2d, 0x15, 0x2c, 0x1a, 0x1b, 0x1c, 0x27, 0x28, 0x2b, 0x29, 0x1d, 0x9d, 0x2a, 0x36, 0x38, 0xb8,
    0x33, 0x34, 0x35, 0x39, 0x3b, 0x3c, 0x3d, 0x3e, 0x3f, 0x40, 0x41, 0x42, 0x43, 0x44, 0x57, 0x58, 0x64, 0x65,
    0x66, 0x45, 0x46, 0x3a, 0x52, 0x4f, 0x50, 0x51, 0x4b, 0x4c, 0x4d, 0x47, 0x48, 0x49, 0x53, 0x37, 0x4a, 0x4e,
    0xb5, 0x9c, 0xb7, 0xc5, 0xc7, 0xcf, 0xc9, 0xd1, 0xd2, 0xd3, 0xc8, 0xd0, 0xcb, 0xcd, 0xdb, 0xdc, 0xdd,
};
/* taz.dat language value: 0 English, 1 French, 2 German, 3 Italian, 4 Spanish */
static const char *LANGUAGES[] = {"English", "French", "German", "Italian", "Spanish"};

static uint8_t tazdat[TAZDAT_SIZE];

static uint32_t rd32(int off) { uint32_t v; memcpy(&v, tazdat + off, 4); return v; }
static void wr32(int off, uint32_t v) { memcpy(tazdat + off, &v, 4); }

static void tazdat_defaults(void) {         /* same as tools/make_install.py default_taz_dat() */
    static const uint8_t display_guid[16] = {0x54, 0x41, 0xba, 0x5a, 0x5a, 0x5d, 0x4e, 0x1f,
                                             0x9b, 0x0e, 0x3c, 0x0d, 0xe7, 0xa2, 0xd0, 0x01};
    memset(tazdat, 0, sizeof tazdat);
    float version = 18.0f;
    memcpy(tazdat, &version, 4);
    memcpy(tazdat + 0x14, display_guid, 16);
    wr32(0x24, 640); wr32(0x28, 480); wr32(0x2C, 32); wr32(0x30, 32);
    wr32(0x38, 1); wr32(0x3C, 1);                      /* cartoon lighting, cartoon outlines */
    wr32(0x44, 300);                                   /* draw distance (x250) */
    memset(tazdat + 0x48, 0xFF, 16);                   /* both players: default controls */
    memset(tazdat + 0xD8, 0xFF, 16);
}

static int custom_controls(int p) {         /* GUID all zero = custom keyboard mapping */
    for (int i = 0; i < 16; i++)
        if (tazdat[P_BLOCK(p) + i]) return 0;
    return 1;
}

/* Virtual XInput controllers (runtime/xpad.c): one instance GUID per slot; selecting one writes
 * its GUID and CONTROLLER_MAP. The player's keys stay in the block (as DIK + PAD_BASE) and the
 * runtime merges them into the controller, so the keyboard keeps working. */
#define NUM_PADS 2
#define PAD_BASE 0x27       /* [0x12]: joystick inputs (0x01..0x26) come before the key codes */
/* [0x14..0x21] per action: button + 1 (0 A, 1 B, 2 X, 3 Y, 4 LB, 5 RB, 6 Back, 7 Start, 8 LS, 9 RS,
 * 10 LT, 11 RT) or 0x21 + axis (0 left X, 1 left Y, 2 right X, 3 right Y); same in tools/test_run.py */
static const uint32_t CONTROLLER_MAP[NUM_ACTIONS] = {0x21, 0x21, 0x22, 0x22, 1, 3, 11, 2, 4, 12, 0x24, 0x24, 8, 7};
static const char *CONTROLLER_NAMES[NUM_ACTIONS] = {
    "Left stick / d-pad", "Left stick / d-pad", "Left stick / d-pad", "Left stick / d-pad", "A", "X", "LT", "B",
    "Y", "RT", "Right stick", "Right stick", "Start", "Back",
};

static void pad_guid(int n, uint8_t g[16]) {
    static const uint8_t base[16] = {0x50, 0x54, 0x2D, 0x7A, 0x44, 0x41, 0x50, 0x4D,
                                     0x58, 0x49, 0x4E, 0x50, 0x55, 0x54, 0x00, 0x00};
    memcpy(g, base, 16);
    g[15] = (uint8_t)(1 + n);
}

static int player_pad(int p) {              /* controller slot of player p, or -1 */
    for (int n = 0; n < NUM_PADS; n++) {
        uint8_t g[16];
        pad_guid(n, g);
        if (!memcmp(tazdat + P_BLOCK(p), g, 16)) return n;
    }
    return -1;
}

static uint8_t player_key(int p, int a) {
    if (!custom_controls(p) && player_pad(p) < 0) return DEFAULT_KEYS[p][a];
    int b = P_BLOCK(p);
    return (uint8_t)(rd32(b + 4 * ACTION_FIELD[a]) - rd32(b + 4 * 0x12));
}

static void write_pad(int p, int n, const uint8_t *keys) {
    int b = P_BLOCK(p);
    memset(tazdat + b, 0, 0x90);
    pad_guid(n, tazdat + b);
    wr32(b + 4 * 0x12, PAD_BASE);
    for (int a = 0; a < NUM_ACTIONS; a++) {
        wr32(b + 4 * ACTION_FIELD[a], PAD_BASE + keys[a]);
        wr32(b + 4 * (0x14 + a), CONTROLLER_MAP[a]);
    }
}

static void set_player_keys(int p, const uint8_t *keys, int defaults) {
    int b = P_BLOCK(p);
    int pad = player_pad(p);
    if (pad >= 0) { write_pad(p, pad, defaults ? DEFAULT_KEYS[p] : keys); return; }
    if (defaults) { memset(tazdat + b, 0xFF, 16); return; }
    memset(tazdat + b, 0, 16);                     /* custom keyboard */
    wr32(b + 4 * 0x12, 0);                         /* no joystick buttons before the key codes */
    for (int a = 0; a < NUM_ACTIONS; a++) wr32(b + 4 * ACTION_FIELD[a], keys[a]);
}

/* mode 0 = keyboard only, 1 + n = controller n (and the keyboard) */
static void set_player_mode(int p, int mode) {
    uint8_t keys[NUM_ACTIONS];
    for (int a = 0; a < NUM_ACTIONS; a++) keys[a] = player_key(p, a);
    if (mode > 0) { write_pad(p, mode - 1, keys); return; }
    if (player_pad(p) < 0) return;
    memset(tazdat + P_BLOCK(p), 0, 0x90);
    set_player_keys(p, keys, !memcmp(keys, DEFAULT_KEYS[p], NUM_ACTIONS));
}

/* ------------------------------------------------------------------- paths */

static char exe_dir[MAX_PATH], root[MAX_PATH], tazdat_path[MAX_PATH], ini_path[MAX_PATH];

static void init_paths(void) {
    GetModuleFileNameA(NULL, exe_dir, sizeof exe_dir);
    *strrchr(exe_dir, '\\') = 0;                    /* .../play or .../build */
    strcpy(root, exe_dir);
    *strrchr(root, '\\') = 0;                       /* project root */
    snprintf(tazdat_path, sizeof tazdat_path, "%s\\game\\c_drive\\TazWanted\\taz.dat", root);
    snprintf(ini_path, sizeof ini_path, "%s\\settings.ini", root);
}

static void load_tazdat(void) {
    FILE *f = fopen(tazdat_path, "rb");
    float version = 0;
    if (f && fread(tazdat, 1, sizeof tazdat, f) == sizeof tazdat) memcpy(&version, tazdat, 4);
    if (f) fclose(f);
    if (version != 18.0f) tazdat_defaults();
}

static int save_tazdat(void) {
    FILE *f = fopen(tazdat_path, "wb");
    if (!f) return 0;
    fwrite(tazdat, 1, sizeof tazdat, f);
    fclose(f);
    return 1;
}

/* --------------------------------------------------------------------- UI */

enum {
    ID_RES = 100, ID_MODE, ID_FPS, ID_LIGHTING, ID_OUTLINES, ID_DRAW, ID_LANG, ID_KEYS1, ID_KEYS2,
    ID_WIDE, ID_HUD, ID_MSAA, ID_ANISO, ID_INK, ID_INK_WIDTH, ID_HDTEX, ID_SHADOWS, ID_PAD1, ID_PAD2, ID_SKIP,
    ID_PLAY, ID_SAVE, ID_QUIT,
    ID_KEY0 = 200, ID_DEFAULTS = 300, ID_OK, ID_CANCEL,
};

static HWND main_wnd, keys_wnd;
static HFONT font;
static int dpi = 96;
static struct { int w, h; } res[64];
static int nres;
static const char *MODES[] = {"Windowed", "Borderless fullscreen", "Exclusive fullscreen"};
static const char *MODE_KEYS[] = {"windowed", "borderless", "fullscreen"};
static const int FPS_VALUES[] = {-1, 30, 60, 120, 144, 0};     /* -1 = "vsync" */
#define NUM_FPS 6
/* [graphics] in settings.ini, read by runtime/d3d8.c and d3d8_enhance.c (same defaults) */
static const int MSAA_VALUES[] = {0, 2, 4, 8};
static const char *MSAA_NAMES[] = {"Off", "2x MSAA", "4x MSAA", "8x MSAA"};
static const int ANISO_VALUES[] = {0, 2, 4, 8, 16};
static const char *ANISO_NAMES[] = {"Standard (bilinear, original)", "Anisotropic 2x", "Anisotropic 4x",
                                    "Anisotropic 8x", "Anisotropic 16x"};
static const char *INK_WIDTH_NAMES[] = {"Thin lines", "Medium lines", "Thick lines"};   /* ink_width 1..3 */
#define DEFAULT_MSAA 4
#define DEFAULT_ANISO 16

static int value_index(const int *values, int n, int v, int def) {
    for (int i = 0; i < n; i++)
        if (values[i] == v) return i;
    return def;
}

static void write_int(const char *section, const char *key, int v) {
    char s[16];
    snprintf(s, sizeof s, "%d", v);
    WritePrivateProfileStringA(section, key, s, ini_path);
}

static int S(int v) { return MulDiv(v, dpi, 96); }

static HWND add(HWND parent, const char *cls, const char *text, DWORD style, int x, int y, int w, int h, int id) {
    HWND c = CreateWindowExA(0, cls, text, WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(w), S(h), parent,
                             (HMENU)(intptr_t)id, GetModuleHandleA(NULL), NULL);
    SendMessageA(c, WM_SETFONT, (WPARAM)font, TRUE);
    return c;
}

static void key_name(uint8_t dik, char *out, int n) {
    LONG lp = (LONG)(dik & 0x7F) << 16 | ((dik & 0x80) ? 1 << 24 : 0);
    if (!GetKeyNameTextA(lp, out, n)) snprintf(out, n, "key 0x%02X", dik);
}

static int add_resolution(int w, int h) {
    for (int i = 0; i < nres; i++)
        if (res[i].w == w && res[i].h == h) return i;
    if (nres == 64) return -1;
    res[nres].w = w;
    res[nres].h = h;
    return nres++;
}

static int cmp_res(const void *a, const void *b) {
    const int *x = a, *y = b;
    return x[0] * x[1] - y[0] * y[1] ? x[0] * x[1] - y[0] * y[1] : x[0] - y[0];
}

static void fill_resolutions(HWND combo) {
    DEVMODEA dm = {.dmSize = sizeof dm};
    add_resolution(640, 480);
    add_resolution(800, 600);
    add_resolution(1024, 768);
    for (DWORD i = 0; EnumDisplaySettingsA(NULL, i, &dm); i++)
        if (dm.dmBitsPerPel == 32 && dm.dmPelsWidth >= 640 && dm.dmPelsHeight >= 480)
            add_resolution((int)dm.dmPelsWidth, (int)dm.dmPelsHeight);
    int cur_w = (int)rd32(0x24), cur_h = (int)rd32(0x28);
    add_resolution(cur_w, cur_h);
    qsort(res, nres, sizeof *res, cmp_res);
    for (int i = 0; i < nres; i++) {
        char s[64];
        int w = res[i].w, h = res[i].h;
        const char *tag = w * 3 == h * 4 ? "  (4:3)" : w * 9 == h * 16 ? "  (16:9)" : w * 10 == h * 16 ? "  (16:10)" : "";
        snprintf(s, sizeof s, "%d x %d%s", w, h, tag);
        SendMessageA(combo, CB_ADDSTRING, 0, (LPARAM)s);
        if (w == cur_w && h == cur_h) SendMessageA(combo, CB_SETCURSEL, i, 0);
    }
}

static void load_ui(void) {
    char mode[32];
    GetPrivateProfileStringA("display", "mode", "windowed", mode, sizeof mode, ini_path);
    int m = 0;
    for (int i = 0; i < 3; i++)
        if (!_stricmp(mode, MODE_KEYS[i])) m = i;
    SendDlgItemMessageA(main_wnd, ID_MODE, CB_SETCURSEL, m, 0);
    char fps_s[16];
    GetPrivateProfileStringA("display", "fps", "vsync", fps_s, sizeof fps_s, ini_path);
    int fps = _stricmp(fps_s, "vsync") ? atoi(fps_s) : -1, f = 0;
    for (int i = 0; i < NUM_FPS; i++)
        if (FPS_VALUES[i] == fps) f = i;
    SendDlgItemMessageA(main_wnd, ID_FPS, CB_SETCURSEL, f, 0);
    CheckDlgButton(main_wnd, ID_LIGHTING, rd32(0x38) ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(main_wnd, ID_OUTLINES, rd32(0x3C) ? BST_CHECKED : BST_UNCHECKED);
    SendDlgItemMessageA(main_wnd, ID_DRAW, TBM_SETPOS, TRUE, (LPARAM)rd32(0x44));
    CheckDlgButton(main_wnd, ID_WIDE, GetPrivateProfileIntA("graphics", "widescreen", 1, ini_path) ? BST_CHECKED : 0);
    CheckDlgButton(main_wnd, ID_HUD, GetPrivateProfileIntA("graphics", "hud", 1, ini_path) ? BST_CHECKED : 0);
    int msaa = (int)GetPrivateProfileIntA("graphics", "msaa", DEFAULT_MSAA, ini_path);
    SendDlgItemMessageA(main_wnd, ID_MSAA, CB_SETCURSEL, value_index(MSAA_VALUES, 4, msaa, 2), 0);
    int aniso = (int)GetPrivateProfileIntA("graphics", "anisotropy", DEFAULT_ANISO, ini_path);
    SendDlgItemMessageA(main_wnd, ID_ANISO, CB_SETCURSEL, value_index(ANISO_VALUES, 5, aniso, 4), 0);
    EnableWindow(GetDlgItem(main_wnd, ID_HUD), IsDlgButtonChecked(main_wnd, ID_WIDE) == BST_CHECKED);
    CheckDlgButton(main_wnd, ID_SHADOWS, GetPrivateProfileIntA("graphics", "shadows", 1, ini_path) ? BST_CHECKED : 0);
    CheckDlgButton(main_wnd, ID_HDTEX, GetPrivateProfileIntA("graphics", "hd_textures", 1, ini_path) ? BST_CHECKED : 0);
    CheckDlgButton(main_wnd, ID_INK, GetPrivateProfileIntA("graphics", "ink", 1, ini_path) ? BST_CHECKED : 0);
    int ink_width = (int)GetPrivateProfileIntA("graphics", "ink_width", 2, ini_path);
    SendDlgItemMessageA(main_wnd, ID_INK_WIDTH, CB_SETCURSEL, ink_width >= 1 && ink_width <= 3 ? ink_width - 1 : 1, 0);
    EnableWindow(GetDlgItem(main_wnd, ID_INK_WIDTH), IsDlgButtonChecked(main_wnd, ID_INK) == BST_CHECKED);
    /* player 1 on the untouched default controls: use controller 1 (the keyboard keeps working,
     * with the same default keys), so a pad works without visiting the launcher's settings */
    static const uint8_t ALL_FF[16] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                                       0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    if (!memcmp(tazdat + P_BLOCK(0), ALL_FF, 16)) set_player_mode(0, 1);
    for (int pl = 0; pl < 2; pl++) SendDlgItemMessageA(main_wnd, ID_PAD1 + pl, CB_SETCURSEL, player_pad(pl) + 1, 0);
    CheckDlgButton(main_wnd, ID_SKIP, GetPrivateProfileIntA("game", "skip_intro", 0, ini_path) ? BST_CHECKED : 0);
    uint32_t lang = rd32(0x168);
    SendDlgItemMessageA(main_wnd, ID_LANG, CB_SETCURSEL, lang < 5 ? lang : 0, 0);
}

static int save_all(void) {
    int r = (int)SendDlgItemMessageA(main_wnd, ID_RES, CB_GETCURSEL, 0, 0);
    if (r >= 0) { wr32(0x24, (uint32_t)res[r].w); wr32(0x28, (uint32_t)res[r].h); }
    wr32(0x2C, 32);
    wr32(0x30, 32);
    wr32(0x34, 0);
    wr32(0x38, IsDlgButtonChecked(main_wnd, ID_LIGHTING) == BST_CHECKED);
    wr32(0x3C, IsDlgButtonChecked(main_wnd, ID_OUTLINES) == BST_CHECKED);
    wr32(0x44, (uint32_t)SendDlgItemMessageA(main_wnd, ID_DRAW, TBM_GETPOS, 0, 0));
    wr32(0x168, (uint32_t)SendDlgItemMessageA(main_wnd, ID_LANG, CB_GETCURSEL, 0, 0));
    int m = (int)SendDlgItemMessageA(main_wnd, ID_MODE, CB_GETCURSEL, 0, 0);
    int f = (int)SendDlgItemMessageA(main_wnd, ID_FPS, CB_GETCURSEL, 0, 0);
    char fps[16];
    int fv = FPS_VALUES[f < 0 ? 0 : f];
    if (fv < 0) snprintf(fps, sizeof fps, "vsync");
    else snprintf(fps, sizeof fps, "%d", fv);
    WritePrivateProfileStringA("display", "mode", MODE_KEYS[m < 0 ? 0 : m], ini_path);
    WritePrivateProfileStringA("display", "fps", fps, ini_path);
    write_int("graphics", "widescreen", IsDlgButtonChecked(main_wnd, ID_WIDE) == BST_CHECKED);
    write_int("graphics", "hud", IsDlgButtonChecked(main_wnd, ID_HUD) == BST_CHECKED);
    write_int("game", "skip_intro", IsDlgButtonChecked(main_wnd, ID_SKIP) == BST_CHECKED);
    write_int("graphics", "shadows", IsDlgButtonChecked(main_wnd, ID_SHADOWS) == BST_CHECKED);
    write_int("graphics", "hd_textures", IsDlgButtonChecked(main_wnd, ID_HDTEX) == BST_CHECKED);
    write_int("graphics", "ink", IsDlgButtonChecked(main_wnd, ID_INK) == BST_CHECKED);
    int iw = (int)SendDlgItemMessageA(main_wnd, ID_INK_WIDTH, CB_GETCURSEL, 0, 0);
    write_int("graphics", "ink_width", iw < 0 ? 2 : iw + 1);
    int a = (int)SendDlgItemMessageA(main_wnd, ID_MSAA, CB_GETCURSEL, 0, 0);
    write_int("graphics", "msaa", MSAA_VALUES[a < 0 ? 2 : a]);
    a = (int)SendDlgItemMessageA(main_wnd, ID_ANISO, CB_GETCURSEL, 0, 0);
    write_int("graphics", "anisotropy", ANISO_VALUES[a < 0 ? 4 : a]);
    if (!save_tazdat()) {
        MessageBoxA(main_wnd, "Could not write taz.dat. Has the game been installed (tools/make_install.py)?",
                    "Taz: Wanted launcher", MB_ICONERROR);
        return 0;
    }
    return 1;
}

static void show_log_tail(const char *log, DWORD code) {
    char text[4096] = "", msg[4600];
    FILE *f = fopen(log, "rb");
    if (f) {
        fseek(f, 0, SEEK_END);
        long n = ftell(f), start = n > 1500 ? n - 1500 : 0;
        fseek(f, start, SEEK_SET);
        size_t got = fread(text, 1, sizeof text - 1, f);
        text[got] = 0;
        fclose(f);
    }
    snprintf(msg, sizeof msg, "The game stopped with code %lu.\n\nEnd of %s:\n\n%s", code, log, text);
    MessageBoxA(main_wnd, msg, "Taz: Wanted - the game stopped", MB_ICONWARNING);
}

static void play(void) {
    if (!save_all()) return;
    char game[MAX_PATH], cmd[3 * MAX_PATH], log[MAX_PATH];
    snprintf(game, sizeof game, "%s\\taz.exe", exe_dir);
    snprintf(cmd, sizeof cmd, "\"%s\" \"%s\\game\\disc_files\\TAZ.EXE\"", game, root);
    snprintf(log, sizeof log, "%s\\last_run.log", exe_dir);
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    HANDLE h = CreateFileA(log, GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, 0, NULL);
    STARTUPINFOA si = {.cb = sizeof si, .dwFlags = STARTF_USESTDHANDLES, .hStdOutput = h, .hStdError = h};
    PROCESS_INFORMATION pi;
    if (!CreateProcessA(game, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, root, &si, &pi)) {
        CloseHandle(h);
        MessageBoxA(main_wnd, "Could not start taz.exe next to the launcher.", "Taz: Wanted launcher", MB_ICONERROR);
        return;
    }
    CloseHandle(h);
    ShowWindow(main_wnd, SW_HIDE);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    ShowWindow(main_wnd, SW_SHOW);
    SetForegroundWindow(main_wnd);
    if (code != 0) show_log_tail(log, code);
}

/* ------------------------------------------------------------ controls window */

static int keys_player, capturing = -1;
static uint8_t edit_keys[NUM_ACTIONS];
static int edit_defaults;

static void refresh_keys(void) {
    for (int a = 0; a < NUM_ACTIONS; a++) {
        char name[64];
        if (a == capturing) snprintf(name, sizeof name, "Press a key... (Esc cancels)");
        else key_name(edit_keys[a], name, sizeof name);
        SetDlgItemTextA(keys_wnd, ID_KEY0 + a, name);
    }
    SetDlgItemTextA(keys_wnd, ID_DEFAULTS, edit_defaults ? "Using default controls" : "Restore defaults");
}

static int valid_key(uint8_t dik) {
    for (size_t i = 0; i < sizeof VALID_KEYS; i++)
        if (VALID_KEYS[i] == dik) return 1;
    return 0;
}

static LRESULT CALLBACK keys_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_COMMAND: {
        int id = LOWORD(wp);
        if (id >= ID_KEY0 && id < ID_KEY0 + NUM_ACTIONS) {
            capturing = id - ID_KEY0;
            refresh_keys();
            SetFocus(w);                        /* key presses now come to this window */
        } else if (id == ID_DEFAULTS) {
            memcpy(edit_keys, DEFAULT_KEYS[keys_player], NUM_ACTIONS);
            edit_defaults = 1;
            capturing = -1;
            refresh_keys();
        } else if (id == ID_OK || id == ID_CANCEL) {
            if (id == ID_OK) set_player_keys(keys_player, edit_keys, edit_defaults);
            DestroyWindow(w);
        }
        return 0;
    }
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (capturing >= 0) {
            uint8_t dik = (uint8_t)(((lp >> 16) & 0x7F) | ((lp >> 24) & 1 ? 0x80 : 0));
            if (wp == VK_ESCAPE) capturing = -1;
            else if (!valid_key(dik)) MessageBeep(MB_ICONWARNING);
            else {
                edit_keys[capturing] = dik;
                edit_defaults = 0;
                capturing = -1;
            }
            refresh_keys();
            return 0;
        }
        break;
    case WM_DESTROY:
        EnableWindow(main_wnd, TRUE);
        SetForegroundWindow(main_wnd);
        keys_wnd = NULL;
        capturing = -1;
        return 0;
    }
    return DefWindowProcA(w, msg, wp, lp);
}

static void open_keys(int p) {
    keys_player = p;
    for (int a = 0; a < NUM_ACTIONS; a++) edit_keys[a] = player_key(p, a);
    edit_defaults = player_pad(p) >= 0 ? !memcmp(edit_keys, DEFAULT_KEYS[p], NUM_ACTIONS) : !custom_controls(p);
    char title[64];
    snprintf(title, sizeof title, player_pad(p) >= 0 ? "Player %d controls (keyboard, controller)"
                                                     : "Player %d keyboard controls", p + 1);
    RECT r = {0, 0, S(player_pad(p) >= 0 ? 480 : 360), S(46 + NUM_ACTIONS * 26 + 44)};
    AdjustWindowRect(&r, WS_CAPTION | WS_SYSMENU, FALSE);
    RECT m;
    GetWindowRect(main_wnd, &m);
    keys_wnd = CreateWindowExA(WS_EX_DLGMODALFRAME, "TazKeys", title, WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
                               m.left + S(30), m.top + S(30), r.right - r.left, r.bottom - r.top, main_wnd, NULL,
                               GetModuleHandleA(NULL), NULL);
    int pad = player_pad(p);
    add(keys_wnd, "STATIC", "Click an action, then press the key to assign. In game you will see the "
                            "matching icon, not the key name.", 0, 12, 8, pad >= 0 ? 456 : 336, 32, -1);
    for (int a = 0; a < NUM_ACTIONS; a++) {
        add(keys_wnd, "STATIC", ACTION_NAMES[a], SS_CENTERIMAGE, 12, 44 + a * 26, 150, 22, -1);
        add(keys_wnd, "BUTTON", "", BS_PUSHBUTTON, 170, 44 + a * 26, 178, 22, ID_KEY0 + a);
        if (pad >= 0) add(keys_wnd, "STATIC", CONTROLLER_NAMES[a], SS_CENTERIMAGE, 358, 44 + a * 26, 120, 22, -1);
    }
    int y = 44 + NUM_ACTIONS * 26 + 10;
    add(keys_wnd, "BUTTON", "", BS_PUSHBUTTON, 12, y, 150, 26, ID_DEFAULTS);
    add(keys_wnd, "BUTTON", "OK", BS_DEFPUSHBUTTON, 196, y, 74, 26, ID_OK);
    add(keys_wnd, "BUTTON", "Cancel", BS_PUSHBUTTON, 274, y, 74, 26, ID_CANCEL);
    refresh_keys();
    EnableWindow(main_wnd, FALSE);
}

/* --------------------------------------------------------------- main window */

static void build_main(HWND w) {
    add(w, "BUTTON", "Display", BS_GROUPBOX, 10, 8, 420, 112, -1);
    add(w, "STATIC", "Resolution", SS_CENTERIMAGE, 24, 30, 110, 22, -1);
    fill_resolutions(add(w, "COMBOBOX", "", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 140, 30, 276, 300, ID_RES));
    add(w, "STATIC", "Display mode", SS_CENTERIMAGE, 24, 58, 110, 22, -1);
    HWND mode = add(w, "COMBOBOX", "", CBS_DROPDOWNLIST | WS_TABSTOP, 140, 58, 276, 200, ID_MODE);
    for (int i = 0; i < 3; i++) SendMessageA(mode, CB_ADDSTRING, 0, (LPARAM)MODES[i]);
    add(w, "STATIC", "Frame rate cap", SS_CENTERIMAGE, 24, 86, 110, 22, -1);
    HWND fps = add(w, "COMBOBOX", "", CBS_DROPDOWNLIST | WS_TABSTOP, 140, 86, 276, 200, ID_FPS);
    const char *fps_names[] = {"Match display (vsync, smoothest)", "30 fps", "60 fps", "120 fps", "144 fps",
                               "Unlimited"};
    for (int i = 0; i < NUM_FPS; i++) SendMessageA(fps, CB_ADDSTRING, 0, (LPARAM)fps_names[i]);

    add(w, "BUTTON", "Graphics  (more effects in game: press F9)", BS_GROUPBOX, 10, 128, 420, 284, -1);
    add(w, "BUTTON", "Cartoon lighting (cel-shaded characters)", BS_AUTOCHECKBOX | WS_TABSTOP, 24, 148, 380, 22,
        ID_LIGHTING);
    add(w, "BUTTON", "Cartoon outlines (the game's own, on characters)", BS_AUTOCHECKBOX | WS_TABSTOP, 24, 172, 380, 22,
        ID_OUTLINES);
    add(w, "BUTTON", "Ink outlines on everything", BS_AUTOCHECKBOX | WS_TABSTOP, 24, 196, 250, 22, ID_INK);
    HWND inkw = add(w, "COMBOBOX", "", CBS_DROPDOWNLIST | WS_TABSTOP, 280, 195, 136, 200, ID_INK_WIDTH);
    for (int i = 0; i < 3; i++) SendMessageA(inkw, CB_ADDSTRING, 0, (LPARAM)INK_WIDTH_NAMES[i]);
    add(w, "BUTTON", "Character shadows (cast by the sun)", BS_AUTOCHECKBOX | WS_TABSTOP, 24, 220, 396, 22,
        ID_SHADOWS);
    add(w, "BUTTON", "Widescreen (see more at the sides instead of stretching)", BS_AUTOCHECKBOX | WS_TABSTOP, 24,
        244, 396, 22, ID_WIDE);
    add(w, "BUTTON", "Keep menus and HUD in 4:3 shape", BS_AUTOCHECKBOX | WS_TABSTOP, 44, 268, 376, 22, ID_HUD);
    add(w, "STATIC", "Anti-aliasing", SS_CENTERIMAGE, 24, 296, 110, 22, -1);
    HWND msaa = add(w, "COMBOBOX", "", CBS_DROPDOWNLIST | WS_TABSTOP, 140, 296, 276, 200, ID_MSAA);
    for (int i = 0; i < 4; i++) SendMessageA(msaa, CB_ADDSTRING, 0, (LPARAM)MSAA_NAMES[i]);
    add(w, "STATIC", "Texture filtering", SS_CENTERIMAGE, 24, 324, 110, 22, -1);
    HWND aniso = add(w, "COMBOBOX", "", CBS_DROPDOWNLIST | WS_TABSTOP, 140, 324, 276, 200, ID_ANISO);
    for (int i = 0; i < 5; i++) SendMessageA(aniso, CB_ADDSTRING, 0, (LPARAM)ANISO_NAMES[i]);
    add(w, "BUTTON", "HD textures (AI-upscaled, from game\\textures\\hd)", BS_AUTOCHECKBOX | WS_TABSTOP, 24, 352,
        396, 22, ID_HDTEX);
    add(w, "STATIC", "Draw distance", SS_CENTERIMAGE, 24, 378, 100, 22, -1);
    add(w, "STATIC", "Near", SS_CENTERIMAGE | SS_RIGHT, 120, 378, 36, 22, -1);
    HWND draw = add(w, TRACKBAR_CLASSA, "", TBS_HORZ | TBS_NOTICKS | WS_TABSTOP, 160, 376, 214, 26, ID_DRAW);
    SendMessageA(draw, TBM_SETRANGE, TRUE, MAKELPARAM(40, 300));     /* 10,000 .. 75,000 units */
    add(w, "STATIC", "Far", SS_CENTERIMAGE, 380, 378, 40, 22, -1);

    add(w, "BUTTON", "Game", BS_GROUPBOX, 10, 420, 420, 140, -1);
    add(w, "STATIC", "Language", SS_CENTERIMAGE, 24, 442, 110, 22, -1);
    HWND lang = add(w, "COMBOBOX", "", CBS_DROPDOWNLIST | WS_TABSTOP, 140, 442, 276, 200, ID_LANG);
    for (int i = 0; i < 5; i++) SendMessageA(lang, CB_ADDSTRING, 0, (LPARAM)LANGUAGES[i]);
    for (int pl = 0; pl < 2; pl++) {
        int y = 470 + pl * 28;
        add(w, "STATIC", pl ? "Player 2" : "Player 1", SS_CENTERIMAGE, 24, y, 110, 22, -1);
        HWND pad = add(w, "COMBOBOX", "", CBS_DROPDOWNLIST | WS_TABSTOP, 140, y, 190, 200, ID_PAD1 + pl);
        SendMessageA(pad, CB_ADDSTRING, 0, (LPARAM)"Keyboard");
        SendMessageA(pad, CB_ADDSTRING, 0, (LPARAM)"Controller 1 + keyboard");
        SendMessageA(pad, CB_ADDSTRING, 0, (LPARAM)"Controller 2 + keyboard");
        add(w, "BUTTON", "Keys...", BS_PUSHBUTTON | WS_TABSTOP, 336, y - 1, 80, 24, ID_KEYS1 + pl);
    }

    add(w, "BUTTON", "Skip the company logos and intro at start-up", BS_AUTOCHECKBOX | WS_TABSTOP, 24, 528, 392,
        22, ID_SKIP);

    add(w, "BUTTON", "Play", BS_DEFPUSHBUTTON | WS_TABSTOP, 10, 572, 200, 34, ID_PLAY);
    add(w, "BUTTON", "Save", BS_PUSHBUTTON | WS_TABSTOP, 220, 572, 100, 34, ID_SAVE);
    add(w, "BUTTON", "Quit", BS_PUSHBUTTON | WS_TABSTOP, 330, 572, 100, 34, ID_QUIT);

    char build[256] = "", line[256];
    snprintf(line, sizeof line, "%s\\BUILDS.txt", exe_dir);
    FILE *f = fopen(line, "r");
    if (f && fgets(build, sizeof build, f)) build[strcspn(build, "\r\n")] = 0;
    if (f) fclose(f);
    add(w, "STATIC", build[0] ? build : "development build", SS_LEFTNOWORDWRAP, 10, 614, 420, 18, -1);
    load_ui();
}

static LRESULT CALLBACK main_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_PLAY: play(); return 0;
        case ID_SAVE: if (save_all()) SetWindowTextA(w, "Taz: Wanted - settings saved"); return 0;
        case ID_QUIT: DestroyWindow(w); return 0;
        case ID_PAD1:
        case ID_PAD2:
            if (HIWORD(wp) == CBN_SELCHANGE)
                set_player_mode(LOWORD(wp) - ID_PAD1,
                                (int)SendDlgItemMessageA(w, LOWORD(wp), CB_GETCURSEL, 0, 0));
            return 0;
        case ID_KEYS1: open_keys(0); return 0;
        case ID_KEYS2: open_keys(1); return 0;
        case ID_INK:
            EnableWindow(GetDlgItem(w, ID_INK_WIDTH), IsDlgButtonChecked(w, ID_INK) == BST_CHECKED);
            return 0;
        case ID_WIDE:
            EnableWindow(GetDlgItem(w, ID_HUD), IsDlgButtonChecked(w, ID_WIDE) == BST_CHECKED);
            return 0;
        }
        break;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(w, msg, wp, lp);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmdline, int show) {
    SetProcessDPIAware();
    HDC dc = GetDC(NULL);
    dpi = GetDeviceCaps(dc, LOGPIXELSY);
    ReleaseDC(NULL, dc);
    INITCOMMONCONTROLSEX icc = {sizeof icc, ICC_BAR_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    NONCLIENTMETRICSA ncm = {sizeof ncm};
    SystemParametersInfoA(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0);
    font = CreateFontIndirectA(&ncm.lfMessageFont);

    init_paths();
    load_tazdat();

    HICON icon = LoadIconA(inst, MAKEINTRESOURCEA(1));     /* the recomp icon (launcher.rc) */
    WNDCLASSA wc = {0, main_proc, 0, 0, inst, icon, LoadCursorA(NULL, IDC_ARROW), (HBRUSH)(COLOR_BTNFACE + 1),
                    NULL, "TazLauncher"};
    RegisterClassA(&wc);
    wc.lpfnWndProc = keys_proc;
    wc.lpszClassName = "TazKeys";
    RegisterClassA(&wc);

    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT r = {0, 0, S(440), S(638)};
    AdjustWindowRect(&r, style, FALSE);
    main_wnd = CreateWindowExA(0, "TazLauncher", "Taz: Wanted (recompiled)", style, CW_USEDEFAULT, CW_USEDEFAULT,
                               r.right - r.left, r.bottom - r.top, NULL, NULL, inst, NULL);
    build_main(main_wnd);
    ShowWindow(main_wnd, show);

    MSG m;
    while (GetMessageA(&m, NULL, 0, 0) > 0) {
        if (keys_wnd && capturing >= 0 && (m.message == WM_KEYDOWN || m.message == WM_SYSKEYDOWN) &&
            m.hwnd != keys_wnd && IsChild(keys_wnd, m.hwnd))
            m.hwnd = keys_wnd;                  /* deliver captured keys to the controls window */
        if ((keys_wnd && capturing >= 0) || !IsDialogMessageA(keys_wnd ? keys_wnd : main_wnd, &m)) {
            TranslateMessage(&m);
            DispatchMessageA(&m);
        }
    }
    return 0;
}
