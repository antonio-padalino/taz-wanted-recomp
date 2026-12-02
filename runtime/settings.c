/* Runtime settings from settings.ini (written by the launcher), next to the project root.
 *
 *   [display]  mode = windowed | borderless | fullscreen     fps = vsync | N (0 = uncapped)
 *   [graphics] widescreen = 1, hud = 1, anisotropy = 16 (d3d8_enhance.c), msaa = 4 (d3d8.c)
 *
 * Environment variables override the file (RECOMP_FULLSCREEN=1, RECOMP_FPS=N, RECOMP_MSAA=N, ...). */
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>

#include "runtime.h"

static const char *ini_path(void) {
    static char path[MAX_PATH];
    if (!path[0]) {
        const char *e = getenv("RECOMP_SETTINGS");
        GetFullPathNameA(e ? e : "settings.ini", sizeof path, path, NULL);
    }
    return path;
}

int setting_int(const char *section, const char *key, int def) {
    return (int)GetPrivateProfileIntA(section, key, def, ini_path());
}

void setting_write_int(const char *section, const char *key, int v) {   /* the in-game effects menu */
    char s[16];
    snprintf(s, sizeof s, "%d", v);
    WritePrivateProfileStringA(section, key, s, ini_path());
}

void setting_str(const char *section, const char *key, const char *def, char *out, size_t n) {
    GetPrivateProfileStringA(section, key, def, out, (DWORD)n, ini_path());
}

DisplayMode setting_display_mode(void) {
    const char *fs = getenv("RECOMP_FULLSCREEN");
    if (fs && *fs == '1') return DISPLAY_FULLSCREEN;
    char mode[32];
    setting_str("display", "mode", "windowed", mode, sizeof mode);
    if (!_stricmp(mode, "fullscreen")) return DISPLAY_FULLSCREEN;
    if (!_stricmp(mode, "borderless")) return DISPLAY_BORDERLESS;
    return DISPLAY_WINDOWED;
}

/* frame cap: N fps, 0 = uncapped, -1 = "vsync": presentation locked to the display refresh
 * (the smoothest: a 60 fps cap on a 100 Hz panel holds frames alternately for 2 and 1 refreshes).
 * The game's logic runs on real time, so any rate works. */
int setting_fps(void) {
    const char *e = getenv("RECOMP_FPS");
    char v[32];
    if (e) snprintf(v, sizeof v, "%s", e);
    else setting_str("display", "fps", "60", v, sizeof v);
    return !_stricmp(v, "vsync") ? -1 : atoi(v);
}
