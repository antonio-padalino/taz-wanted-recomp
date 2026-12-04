/* Taz: ReWanted - Linux / Steam Deck launcher.
 *
 * A controller-friendly full-screen menu shown before the game (Steam Game Mode has no way to pick
 * a launch option for a non-Steam game): play, or edit the settings the Windows launcher edits -
 * the runtime's settings.ini and the game's own taz.dat (format: see launcher/launcher.c). The post
 * effects stay in the in-game menu (L3 + R3).
 *
 * Runs from the packaged folder (tools/package_linux.py) and starts ./taz with
 * game/disc_files/TAZ.EXE; ./launcher --play (e.g. as a Steam launch option) skips the menu.
 */
#define _GNU_SOURCE
#include <SDL.h>
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "stb_truetype.h"

#define W 1280
#define H 800

/* ------------------------------------------------------------------ ini files */

typedef struct { char **lines; int n, cap; } Ini;

static void ini_add(Ini *ini, int at, const char *s) {
    if (ini->n == ini->cap) {
        ini->cap = ini->cap ? ini->cap * 2 : 64;
        ini->lines = realloc(ini->lines, ini->cap * sizeof *ini->lines);
    }
    memmove(ini->lines + at + 1, ini->lines + at, (ini->n - at) * sizeof *ini->lines);
    ini->lines[at] = strdup(s);
    ini->n++;
}

static void ini_load(Ini *ini, const char *path) {
    ini->n = 0;
    FILE *f = fopen(path, "r");
    if (!f) return;
    char buf[512];
    while (fgets(buf, sizeof buf, f)) {
        buf[strcspn(buf, "\r\n")] = 0;
        ini_add(ini, ini->n, buf);
    }
    fclose(f);
}

static int ini_save(const Ini *ini, const char *path) {
    FILE *f = fopen(path, "w");
    if (!f) return 0;
    for (int i = 0; i < ini->n; i++) fprintf(f, "%s\n", ini->lines[i]);
    return fclose(f) == 0;
}

static int is_section(const char *l, const char *sec) {
    size_t n = strlen(sec);
    return l[0] == '[' && !strncasecmp(l + 1, sec, n) && l[n + 1] == ']';
}

/* line index of key in section, or -1; *end = where to append a new key of that section (-1: none) */
static int ini_find(const Ini *ini, const char *sec, const char *key, int *end) {
    int in = 0;
    size_t kl = strlen(key);
    if (end) *end = -1;
    for (int i = 0; i < ini->n; i++) {
        const char *l = ini->lines[i];
        if (l[0] == '[') { in = is_section(l, sec); if (in && end) *end = i + 1; continue; }
        if (!in) continue;
        if (end && l[0]) *end = i + 1;
        if (!strncasecmp(l, key, kl) && (l[kl] == '=' || l[kl] == ' ')) return i;
    }
    return -1;
}

static const char *ini_get(const Ini *ini, const char *sec, const char *key, const char *def) {
    int i = ini_find(ini, sec, key, NULL);
    if (i < 0) return def;
    const char *v = strchr(ini->lines[i], '=');
    if (!v) return def;
    v++;
    while (*v == ' ') v++;
    return v;
}

static void ini_set(Ini *ini, const char *sec, const char *key, const char *val) {
    char line[512];
    snprintf(line, sizeof line, "%s=%s", key, val);
    int end, i = ini_find(ini, sec, key, &end);
    if (i >= 0) { free(ini->lines[i]); ini->lines[i] = strdup(line); return; }
    if (end < 0) {
        char head[128];
        snprintf(head, sizeof head, "[%s]", sec);
        ini_add(ini, ini->n, head);
        end = ini->n;
    }
    ini_add(ini, end, line);
}

/* ------------------------------------------------------------------ taz.dat */

#define TAZDAT_PATH "game/c_drive/TazWanted/taz.dat"
#define TAZDAT_SIZE 0x16C
#define PAD_BASE 0x27
static uint8_t tazdat[TAZDAT_SIZE];
static int tazdat_ok;

static uint32_t rd32(int off) { uint32_t v; memcpy(&v, tazdat + off, 4); return v; }
static void wr32(int off, uint32_t v) { memcpy(tazdat + off, &v, 4); }

/* player 1 on virtual controller 1 (runtime/xpad.c), the Windows launcher's mapping */
static const uint8_t PAD_GUID[16] = {0x50, 0x54, 0x2D, 0x7A, 0x44, 0x41, 0x50, 0x4D,
                                     0x58, 0x49, 0x4E, 0x50, 0x55, 0x54, 0x00, 0x01};
static const uint32_t CONTROLLER_MAP[14] = {0x21, 0x21, 0x22, 0x22, 1, 3, 11, 2, 4, 12, 0x24, 0x24, 8, 7};
static const uint8_t DEFAULT_KEYS[14] = {0xCB, 0xCD, 0xC8, 0xD0, 0x2E, 0x21, 0x2D, 0x13, 0x20, 0x2F, 0x12, 0x14, 0x19, 0x39};

static int p1_on_pad(void) { return !memcmp(tazdat + 0x48, PAD_GUID, 16); }

static void set_p1_pad(int on) {
    int b = 0x48;
    if (on == p1_on_pad()) return;
    if (!on) { memset(tazdat + b, 0, 0x90); memset(tazdat + b, 0xFF, 16); return; }   /* default keyboard */
    memset(tazdat + b, 0, 0x90);
    memcpy(tazdat + b, PAD_GUID, 16);
    wr32(b + 4 * 0x12, PAD_BASE);
    for (int a = 0; a < 14; a++) {
        wr32(b + 4 * (4 + a), PAD_BASE + DEFAULT_KEYS[a]);
        wr32(b + 4 * (0x14 + a), CONTROLLER_MAP[a]);
    }
}

static void tazdat_load(void) {
    FILE *f = fopen(TAZDAT_PATH, "rb");
    tazdat_ok = f && fread(tazdat, 1, TAZDAT_SIZE, f) == TAZDAT_SIZE;
    if (f) fclose(f);
}

static int tazdat_save(void) {
    if (!tazdat_ok) return 0;
    FILE *f = fopen(TAZDAT_PATH, "wb");
    if (!f) return 0;
    fwrite(tazdat, 1, TAZDAT_SIZE, f);
    return fclose(f) == 0;
}

/* ------------------------------------------------------------------ options */

enum { T_INI, T_DAT, T_RES, T_PAD };
#define MAXV 18

typedef struct {
    const char *header;                     /* section title shown above this row */
    const char *label;
    int type;
    const char *sec, *key;                  /* T_INI */
    int off;                                /* T_DAT */
    const char *def;                        /* value when missing */
    int n;
    const char *names[MAXV], *vals[MAXV];
    int cur;
} Opt;

static Opt OPTS[] = {
    {"Display", "Resolution", T_RES, .def = "1280x800", .n = 7,
     .names = {"1280 x 800 (Steam Deck)", "1920 x 1080", "1920 x 1200", "2560 x 1440", "3840 x 2160", "960 x 600", "640 x 480"},
     .vals = {"1280x800", "1920x1080", "1920x1200", "2560x1440", "3840x2160", "960x600", "640x480"}},
    {NULL, "Display mode", T_INI, "display", "mode", .def = "borderless", .n = 3,
     .names = {"Full screen (borderless)", "Full screen (exclusive)", "Window"}, .vals = {"borderless", "fullscreen", "windowed"}},
    {NULL, "Frame rate", T_INI, "display", "fps", .def = "vsync", .n = 8,
     .names = {"V-sync", "30 fps", "40 fps", "60 fps", "90 fps", "120 fps", "144 fps", "Unlimited"},
     .vals = {"vsync", "30", "40", "60", "90", "120", "144", "0"}},
    {"Graphics", "Widescreen", T_INI, "graphics", "widescreen", .def = "1", .n = 2,
     .names = {"Off (4:3, as in 2002)", "On (see more at the sides)"}, .vals = {"0", "1"}},
    {NULL, "Widescreen HUD and menus", T_INI, "graphics", "hud", .def = "1", .n = 2,
     .names = {"Stretched", "Correct proportions"}, .vals = {"0", "1"}},
    {NULL, "HD textures", T_INI, "graphics", "hd_textures", .def = "1", .n = 2, .names = {"Off", "On"}, .vals = {"0", "1"}},
    {NULL, "Anti-aliasing (MSAA)", T_INI, "graphics", "msaa", .def = "4", .n = 4,
     .names = {"Off", "2x", "4x", "8x"}, .vals = {"0", "2", "4", "8"}},
    {NULL, "Texture filtering", T_INI, "graphics", "anisotropy", .def = "16", .n = 5,
     .names = {"Bilinear", "2x anisotropic", "4x anisotropic", "8x anisotropic", "16x anisotropic"},
     .vals = {"0", "2", "4", "8", "16"}},
    {NULL, "Character shadows", T_INI, "graphics", "shadows", .def = "1", .n = 2, .names = {"Off", "On"}, .vals = {"0", "1"}},
    {NULL, "Ink outlines", T_INI, "graphics", "ink", .def = "1", .n = 2, .names = {"Off", "On"}, .vals = {"0", "1"}},
    {NULL, "Ink line width", T_INI, "graphics", "ink_width", .def = "2", .n = 3,
     .names = {"Thin", "Medium", "Thick"}, .vals = {"1", "2", "3"}},
    {NULL, "Cartoon lighting", T_DAT, .off = 0x38, .def = "1", .n = 2, .names = {"Off", "On"}, .vals = {"0", "1"}},
    {NULL, "Cartoon outlines (original)", T_DAT, .off = 0x3C, .def = "1", .n = 2, .names = {"Off", "On"}, .vals = {"0", "1"}},
    {NULL, "Draw distance", T_DAT, .off = 0x44, .def = "300", .n = 14,
     .names = {"10,000", "15,000", "20,000", "25,000", "30,000", "35,000", "40,000", "45,000", "50,000", "55,000",
               "60,000", "65,000", "70,000", "75,000 (farthest)"},
     .vals = {"40", "60", "80", "100", "120", "140", "160", "180", "200", "220", "240", "260", "280", "300"}},
    {"Game", "Language", T_DAT, .off = 0x168, .def = "0", .n = 5,
     .names = {"English", "French", "German", "Italian", "Spanish"}, .vals = {"0", "1", "2", "3", "4"}},
    {NULL, "Skip intro videos", T_INI, "game", "skip_intro", .def = "0", .n = 2, .names = {"Off", "On"}, .vals = {"0", "1"}},
    {NULL, "Player 1 controls", T_PAD, .def = "1", .n = 2, .names = {"Keyboard", "Controller (and keyboard)"},
     .vals = {"0", "1"}},
};
#define NOPTS ((int)(sizeof OPTS / sizeof *OPTS))

static Ini settings;
static char res_extra[32];

static int find_val(const Opt *o, const char *v) {
    for (int i = 0; i < o->n; i++)
        if (!strcasecmp(o->vals[i], v) || (atoi(v) == atoi(o->vals[i]) && v[0] >= '0' && v[0] <= '9' &&
                                          o->vals[i][0] >= '0' && o->vals[i][0] <= '9' && !strchr(o->vals[i], 'x')))
            return i;
    return -1;
}

static void opts_load(void) {
    ini_load(&settings, "settings.ini");
    tazdat_load();
    for (int k = 0; k < NOPTS; k++) {
        Opt *o = &OPTS[k];
        char v[32];
        switch (o->type) {
        case T_INI: snprintf(v, sizeof v, "%s", ini_get(&settings, o->sec, o->key, o->def)); break;
        case T_DAT: snprintf(v, sizeof v, "%u", tazdat_ok ? rd32(o->off) : (unsigned)atoi(o->def)); break;
        case T_RES: snprintf(v, sizeof v, "%ux%u", tazdat_ok ? rd32(0x24) : 1280u, tazdat_ok ? rd32(0x28) : 800u); break;
        case T_PAD: snprintf(v, sizeof v, "%d", tazdat_ok ? p1_on_pad() : 1); break;
        }
        int i = find_val(o, v);
        if (i < 0 && o->type == T_RES && o->n < MAXV) {          /* keep an unlisted resolution */
            snprintf(res_extra, sizeof res_extra, "%s", v);
            o->vals[o->n] = o->names[o->n] = res_extra;
            i = o->n++;
        }
        if (i < 0) i = find_val(o, o->def);
        o->cur = i < 0 ? 0 : i;
    }
}

static int opts_save(void) {
    for (int k = 0; k < NOPTS; k++) {
        Opt *o = &OPTS[k];
        const char *v = o->vals[o->cur];
        switch (o->type) {
        case T_INI: ini_set(&settings, o->sec, o->key, v); break;
        case T_DAT: wr32(o->off, (uint32_t)atoi(v)); break;
        case T_RES: { unsigned w = 0, h = 0; sscanf(v, "%ux%u", &w, &h); if (w && h) { wr32(0x24, w); wr32(0x28, h); } break; }
        case T_PAD: set_p1_pad(atoi(v)); break;
        }
    }
    int ok = ini_save(&settings, "settings.ini");
    return tazdat_save() && ok;
}

/* ------------------------------------------------------------------ menu */

typedef struct { const char *name, *desc; } Mode;

enum { M_PLAY, M_SETTINGS, M_QUIT, NMODES };
static const Mode MODES[NMODES] = {
    {"Play", "Start the game with your settings."},
    {"Settings", "Resolution, frame rate, graphics, language and controls. The post effects are in the "
                 "in-game menu: click both sticks (L3 + R3)."},
    {"Quit", "Back to Steam."},
};

#define TITLE "Taz: ReWanted"
#define SUBTITLE "Taz: Wanted (2002), statically recompiled to run natively on Linux and Steam Deck"

/* ------------------------------------------------------------------ drawing */

/* The look follows the original 2002 launcher (the .SAR files in disc_files/LAUNCHER): blue
 * checkerboard, yellow cards with navy borders, slanted white buttons with orange shadows. Its
 * "TAZ WANTED" picture is loaded at run time from the user's own game files (it is not part of
 * this project); without them the launcher draws a plain title instead. */

static SDL_Window *win;
static SDL_Renderer *ren;
static SDL_Texture *btn_a, *btn_b, *btn_dpad, *bg_tex, *art_logo;
static SDL_Texture *bar_menu[2], *bar_row[2];           /* [selected] */

typedef struct { stbtt_bakedchar ch[224]; SDL_Texture *tex; float size; } Font;
static Font f_big, f_med, f_hint, f_hdr, f_small;
static uint8_t *ttf_title, *ttf_text;                   /* ttf_text may alias ttf_title */
static stbtt_fontinfo font_info;                        /* title font, for the button letters */

/* Lilita One (titles) and Varela Round (text), both SIL OFL, ship in fonts/ next to the launcher;
 * the system fonts are only a fallback */
static const char *FONTS_TITLE[] = {
    "fonts/LilitaOne-Regular.ttf",
    "/usr/share/fonts/noto/NotoSans-Bold.ttf", "/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf",
    "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf", NULL};
static const char *FONTS_TEXT[] = {"fonts/VarelaRound-Regular.ttf", NULL};

static uint8_t *load_font(const char *env, const char **paths) {
    for (int i = -1; i < 0 || paths[i]; i++) {
        const char *p = i < 0 ? env : paths[i];
        if (!p) continue;
        FILE *f = fopen(p, "rb");
        if (!f) continue;
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        uint8_t *d = malloc(n);
        if (fread(d, 1, n, f) != (size_t)n) { free(d); d = NULL; }
        fclose(f);
        if (d) return d;
    }
    return NULL;
}

static SDL_Texture *argb_tex(const uint32_t *px, int w, int h) {
    SDL_Texture *t = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, w, h);
    SDL_UpdateTexture(t, NULL, px, w * 4);
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(t, SDL_ScaleModeLinear);
    return t;
}

static int font_bake(Font *f, const uint8_t *ttf, float size) {
    enum { AW = 1024, AH = 1024 };
    uint8_t *a = calloc(AW, AH);
    f->size = size;
    if (stbtt_BakeFontBitmap(ttf, 0, size, a, AW, AH, 32, 224, f->ch) <= 0) { free(a); return 0; }
    uint32_t *rgba = malloc(AW * AH * 4);
    for (int i = 0; i < AW * AH; i++) rgba[i] = 0x00FFFFFFu | ((uint32_t)a[i] << 24);
    f->tex = argb_tex(rgba, AW, AH);
    SDL_SetTextureScaleMode(f->tex, SDL_ScaleModeNearest);
    free(a);
    free(rgba);
    return 1;
}

static int fonts_init(void) {
    ttf_title = load_font(getenv("RECOMP_FONT_TITLE"), FONTS_TITLE);
    if (!ttf_title) { fprintf(stderr, "launcher: no font found (set RECOMP_FONT_TITLE)\n"); return 0; }
    ttf_text = load_font(getenv("RECOMP_FONT_TEXT"), FONTS_TEXT);
    if (!ttf_text) ttf_text = ttf_title;
    if (!stbtt_InitFont(&font_info, ttf_title, stbtt_GetFontOffsetForIndex(ttf_title, 0))) return 0;
    return font_bake(&f_big, ttf_title, 52) && font_bake(&f_med, ttf_title, 32) && font_bake(&f_hint, ttf_title, 24)
        && font_bake(&f_hdr, ttf_title, 21) && font_bake(&f_small, ttf_text, 23);
}

/* text is UTF-8; Latin-1 is drawn, anything else becomes '?' */
static int next_cp(const char **s) {
    const uint8_t *p = (const uint8_t *)*s;
    int c = *p++;
    if (c >= 0xC0 && c < 0xE0 && (*p & 0xC0) == 0x80) c = ((c & 0x1F) << 6) | (*p++ & 0x3F);
    else if (c >= 0x80) { while ((*p & 0xC0) == 0x80) p++; c = '?'; }
    *s = (const char *)p;
    return c >= 32 && c < 256 ? c : '?';
}

static float text_w(Font *f, const char *s) {
    float w = 0;
    while (*s) w += f->ch[next_cp(&s) - 32].xadvance;
    return w;
}

static void text(Font *f, const char *s, float x, float y, SDL_Color c) {    /* y = baseline */
    SDL_SetTextureColorMod(f->tex, c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(f->tex, c.a);
    x = SDL_floorf(x + .5f);
    y = SDL_floorf(y + .5f);
    while (*s) {
        stbtt_aligned_quad q;
        stbtt_GetBakedQuad(f->ch, 1024, 1024, next_cp(&s) - 32, &x, &y, &q, 1);
        SDL_Rect src = {(int)(q.s0 * 1024), (int)(q.t0 * 1024), (int)((q.s1 - q.s0) * 1024), (int)((q.t1 - q.t0) * 1024)};
        SDL_FRect dst = {q.x0, q.y0, q.x1 - q.x0, q.y1 - q.y0};
        SDL_RenderCopyF(ren, f->tex, &src, &dst);
    }
}

/* word-wrapped text; returns the y of the next line */
static float text_wrap(Font *f, const char *s, float x, float y, float width, SDL_Color c) {
    char line[512] = "";
    while (*s) {
        const char *sp = strchr(s, ' ');
        size_t wl = sp ? (size_t)(sp - s) : strlen(s);
        char cand[512];
        snprintf(cand, sizeof cand, "%s%s%.*s", line, line[0] ? " " : "", (int)wl, s);
        if (line[0] && text_w(f, cand) > width) {
            text(f, line, x, y, c);
            y += f->size * 1.35f;
            snprintf(line, sizeof line, "%.*s", (int)wl, s);
        } else
            snprintf(line, sizeof line, "%s", cand);
        s += wl;
        while (*s == ' ') s++;
    }
    if (line[0]) { text(f, line, x, y, c); y += f->size * 1.35f; }
    return y;
}

/* white text with a navy drop shadow, for titles on the blue background */
static void title_text(Font *f, const char *s, float x, float y, int sh);

static void fill(float x, float y, float w, float h, SDL_Color c) {
    SDL_SetRenderDrawColor(ren, c.r, c.g, c.b, c.a);
    SDL_FRect r = {x, y, w, h};
    SDL_RenderFillRectF(ren, &r);
}

static const SDL_Color WHITE = {255, 255, 255, 255}, NAVY = {0, 9, 84, 255}, YEL = {255, 204, 0, 255},
                       YEL_D = {226, 155, 0, 255}, ORA = {255, 150, 0, 255}, LAV = {205, 208, 238, 255},
                       PALE = {225, 228, 250, 255}, SHADOW = {40, 45, 120, 255}, BLUE = {85, 93, 170, 255},
                       CHECK = {97, 104, 177, 255};

static void title_text(Font *f, const char *s, float x, float y, int sh) {
    text(f, s, x + sh, y + sh, NAVY);
    text(f, s, x, y, WHITE);
}

/* a yellow card with a navy border and a drop shadow, as in the original launcher */
static void card(float x, float y, float w, float h) {
    fill(x + 8, y + 8, w, h, SHADOW);
    fill(x, y, w, h, NAVY);
    fill(x + 4, y + 4, w - 8, h - 8, YEL);
    fill(x + 4, y + 4, 6, h - 8, YEL_D);
}

/* ---- software drawing for the pre-rendered pieces (anti-aliased by 4x4 supersampling) */

static float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

static void blend(uint32_t *p, SDL_Color c, float a) {
    if (a <= 0) return;
    float da = (*p >> 24) / 255.f, oa = a + da * (1 - a);
    float r = ((*p >> 16) & 255), g = ((*p >> 8) & 255), b = (*p & 255);
    r = (c.r * a + r * da * (1 - a)) / oa;
    g = (c.g * a + g * da * (1 - a)) / oa;
    b = (c.b * a + b * da * (1 - a)) / oa;
    *p = ((uint32_t)(oa * 255 + .5f) << 24) | ((uint32_t)(r + .5f) << 16) | ((uint32_t)(g + .5f) << 8) | (uint32_t)(b + .5f);
}

static int in_quad(const float *q, float x, float y) {          /* convex, clockwise on screen */
    for (int i = 0; i < 4; i++) {
        float ax = q[i * 2], ay = q[i * 2 + 1], bx = q[(i + 1) % 4 * 2], by = q[(i + 1) % 4 * 2 + 1];
        if ((bx - ax) * (y - ay) - (by - ay) * (x - ax) < 0) return 0;
    }
    return 1;
}

/* fill quad q, optionally only below y_min (for the lavender half) */
static void draw_quad(uint32_t *px, int w, int h, const float *q, SDL_Color c, float y_min) {
    float x0 = w, y0 = h, x1 = 0, y1 = 0;
    for (int i = 0; i < 4; i++) {
        x0 = SDL_min(x0, q[i * 2]); x1 = SDL_max(x1, q[i * 2]);
        y0 = SDL_min(y0, q[i * 2 + 1]); y1 = SDL_max(y1, q[i * 2 + 1]);
    }
    for (int y = SDL_max(0, (int)y0); y < SDL_min(h, (int)y1 + 1); y++)
        for (int x = SDL_max(0, (int)x0); x < SDL_min(w, (int)x1 + 1); x++) {
            int n = 0;
            for (int sy = 0; sy < 4; sy++)
                for (int sx = 0; sx < 4; sx++) {
                    float fx = x + (sx + .5f) / 4, fy = y + (sy + .5f) / 4;
                    n += fy >= y_min && in_quad(q, fx, fy);
                }
            blend(&px[y * w + x], c, n / 16.f);
        }
}

/* the original's slanted button: x, y, w, h inside a texture with margin P; g grows it */
#define BAR_P 18
static void bar_quad(float *q, float x, float y, float w, float h, float dx, float dy, float g) {
    const float sl = 6;
    float v[8] = {x + sl + dx - g, y + dy - g, x + w + dx + g, y + 2 + dy - g,
                  x + w - sl + dx + g, y + h + dy + g, x + dx - g, y + h - 2 + dy + g};
    memcpy(q, v, sizeof v);
}

static SDL_Texture *make_bar(int w, int h, int sel) {
    int tw = w + 2 * BAR_P, th = h + 2 * BAR_P;
    uint32_t *px = calloc(tw * th, 4);
    float q[8], x = BAR_P, y = BAR_P;
    if (sel) {
        bar_quad(q, x, y, w, h, 4, 4, 12); draw_quad(px, tw, th, q, SHADOW, -1);
        bar_quad(q, x, y, w, h, 0, 0, 13); draw_quad(px, tw, th, q, NAVY, -1);
        bar_quad(q, x, y, w, h, 0, 0, 10); draw_quad(px, tw, th, q, ORA, -1);
    } else {
        bar_quad(q, x, y, w, h, 6, 6, 0); draw_quad(px, tw, th, q, YEL_D, -1);
    }
    bar_quad(q, x, y, w, h, 0, 0, 3); draw_quad(px, tw, th, q, NAVY, -1);
    bar_quad(q, x, y, w, h, 0, 0, 0); draw_quad(px, tw, th, q, WHITE, -1);
    draw_quad(px, tw, th, q, LAV, y + h / 2 + 1);
    SDL_Texture *t = argb_tex(px, tw, th);
    free(px);
    return t;
}

static void bar(SDL_Texture *t, float x, float y) {
    int w, h;
    SDL_QueryTexture(t, NULL, NULL, &w, &h);
    SDL_FRect d = {x - BAR_P, y - BAR_P, (float)w, (float)h};
    SDL_RenderCopyF(ren, t, NULL, &d);
}

/* checkerboard and the large faint circles, drawn once */
static SDL_Texture *make_background(void) {
    uint32_t *px = malloc(W * H * 4);
    static const struct { float r, w; } RINGS[] = {{520, 60}, {380, 30}, {260, 14}};
    const SDL_Color ring = {140, 150, 215, 255};
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            SDL_Color c = ((x / 40 + y / 40) & 1) ? CHECK : BLUE;
            px[y * W + x] = 0xFF000000u | (c.r << 16) | (c.g << 8) | c.b;
            float dx = x + .5f - 980, dy = y + .5f - 380, d = SDL_sqrtf(dx * dx + dy * dy);
            for (int i = 0; i < 3; i++) {
                float mid = RINGS[i].r - RINGS[i].w / 2;
                blend(&px[y * W + x], ring, clamp01(RINGS[i].w / 2 - SDL_fabsf(d - mid) + .5f) * 70 / 255.f);
            }
        }
    SDL_Texture *t = argb_tex(px, W, H);
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_NONE);
    free(px);
    return t;
}

static SDL_Texture *load_bmp(const char *path) {
    SDL_Surface *s = SDL_LoadBMP(path);
    if (!s) return NULL;
    SDL_Texture *t = SDL_CreateTextureFromSurface(ren, s);
    SDL_FreeSurface(s);
    if (t) SDL_SetTextureScaleMode(t, SDL_ScaleModeLinear);
    return t;
}

/* The logo card's picture, from the user's game files: game/launcher/logo_card.bmp (the picture
 * AI-upscaled by tools/launcher_art.py), else the original 145x139 one inside FEBG.SAR (the 2002
 * launcher's bitmaps are 24-bit BMPs named .SAR). */
static SDL_Rect logo_src;

static void load_logo_art(void) {
    if ((art_logo = load_bmp("game/launcher/logo_card.bmp"))) {
        logo_src = (SDL_Rect){0, 0, 0, 0};
        SDL_QueryTexture(art_logo, NULL, NULL, &logo_src.w, &logo_src.h);
        return;
    }
    if ((art_logo = load_bmp("game/disc_files/LAUNCHER/FEBG.SAR")) ||
        (art_logo = load_bmp("game/disc_files/launcher/FEBG.SAR")))
        logo_src = (SDL_Rect){352, 29, 145, 139};
}

/* the logo card: the "TAZ WANTED" picture, or a plain title without the game files */
static void logo_card(float x, float y, float w, float h) {
    card(x, y, w, h);
    if (art_logo) {
        SDL_FRect d = {x + 10, y + 10, w - 20, h - 20};
        SDL_RenderCopyF(ren, art_logo, &logo_src, &d);
    } else {
        Font *f = w > 300 ? &f_big : &f_med;
        text(f, "TAZ", x + (w - text_w(f, "TAZ")) / 2, y + h / 2 - 4, NAVY);
        text(f, "ReWanted", x + (w - text_w(f, "ReWanted")) / 2, y + h / 2 + f->size, NAVY);
    }
}

/* Button glyphs, drawn once into textures at 96 px with anti-aliased edges and shown scaled down
 * with linear filtering. Letters are centred on their outline, not their advance. */
#define GS 96

static float sd_box(float px, float py, float bx, float by, float r) {    /* rounded box, centred */
    float qx = SDL_fabsf(px) - bx + r, qy = SDL_fabsf(py) - by + r;
    float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
    return SDL_sqrtf(ox * ox + oy * oy) + (qx > qy ? (qx < 0 ? qx : 0) : (qy < 0 ? qy : 0)) - r;
}

/* face button: a navy rim, the button colour, the letter in navy */
static SDL_Texture *make_button(int letter, SDL_Color c) {
    static uint32_t px[GS * GS];
    float scale = stbtt_ScaleForPixelHeight(&font_info, 64);
    int x0, y0, x1, y1;
    stbtt_GetCodepointBitmapBox(&font_info, letter, scale, scale, &x0, &y0, &x1, &y1);
    int gw = x1 - x0, gh = y1 - y0;
    uint8_t *gl = calloc(gw * gh, 1);
    stbtt_MakeCodepointBitmap(&font_info, gl, gw, gh, gw, scale, scale, letter);
    int ox = (GS - gw) / 2, oy = (GS - gh) / 2;
    for (int y = 0; y < GS; y++)
        for (int x = 0; x < GS; x++) {
            float dx = x + .5f - GS / 2.f, dy = y + .5f - GS / 2.f, d = SDL_sqrtf(dx * dx + dy * dy);
            px[y * GS + x] = 0;
            blend(&px[y * GS + x], NAVY, clamp01(GS / 2.f - 2 - d));                 /* rim */
            float shade = 1.1f - 0.25f * (y / (float)GS);
            SDL_Color cc = {(Uint8)SDL_min(255.f, c.r * shade), (Uint8)SDL_min(255.f, c.g * shade),
                            (Uint8)SDL_min(255.f, c.b * shade), 255};
            blend(&px[y * GS + x], cc, clamp01(GS / 2.f - 9 - d));
            int gx = x - ox, gy = y - oy;
            float la = gx >= 0 && gy >= 0 && gx < gw && gy < gh ? gl[gy * gw + gx] / 255.f : 0;
            blend(&px[y * GS + x], NAVY, la * clamp01(GS / 2.f - 9 - d));
        }
    free(gl);
    return argb_tex(px, GS, GS);
}

/* d-pad with the left and right arms lit: "change a value" */
static SDL_Texture *make_dpad(void) {
    static uint32_t px[GS * GS];
    for (int y = 0; y < GS; y++)
        for (int x = 0; x < GS; x++) {
            float dx = x + .5f - GS / 2.f, dy = y + .5f - GS / 2.f;
            float sd = SDL_min(sd_box(dx, dy, 44, 15, 6), sd_box(dx, dy, 15, 44, 6));
            int lit = SDL_fabsf(dx) > 15 && SDL_fabsf(dy) <= 15;              /* left / right arms */
            SDL_Color c = lit ? WHITE : (SDL_Color){150, 155, 200, 255};
            float tx = SDL_fabsf(dx) - 30, ty = SDL_fabsf(dy);                /* arrow notches */
            if (lit && tx > -8 && tx < 6 && ty < (tx + 8) * 0.75f) c = NAVY;
            px[y * GS + x] = 0;
            blend(&px[y * GS + x], c, clamp01(.5f - sd));
        }
    return argb_tex(px, GS, GS);
}

static void art_init(void) {
    btn_a = make_button('A', (SDL_Color){110, 205, 95, 255});
    btn_b = make_button('B', (SDL_Color){235, 95, 90, 255});
    btn_dpad = make_dpad();
    bg_tex = make_background();
    bar_menu[0] = make_bar(540, 62, 0);
    bar_menu[1] = make_bar(540, 62, 1);
    bar_row[0] = make_bar(904, 46, 0);
    bar_row[1] = make_bar(904, 46, 1);
    load_logo_art();
}

/* footer hint: a button glyph and its action */
static float hint(float x, SDL_Texture *btn, const char *what) {
    SDL_FRect d = {x, H - 57, 38, 38};
    SDL_RenderCopyF(ren, btn, NULL, &d);
    text(&f_hint, what, x + 48, H - 30, WHITE);
    return x + 48 + text_w(&f_hint, what) + 40;
}

static void background(void) {
    SDL_RenderCopy(ren, bg_tex, NULL, NULL);
    fill(0, H - 76, W, 4, YEL);
    fill(0, H - 72, W, 72, NAVY);
}

/* the smaller header of the settings and error screens */
static void screen_header(const char *title) {
    logo_card(40, 28, 190, 182);
    title_text(&f_big, title, 260, 95, 3);
    text(&f_small, TITLE, 262, 132, PALE);
}

/* ------------------------------------------------------------------ input */

enum { K_NONE, K_UP, K_DOWN, K_LEFT, K_RIGHT, K_OK, K_BACK, K_QUIT };

static int held, held_since, held_last, mouse_y = -1, mouse_x, mouse_click;

/* Tests: LAUNCHER_KEYS="d,d,r,a,b,..." (u d l r a b) presses one key every 0.6 s, and with
 * LAUNCHER_SHOTS=DIR the frame before each press is saved as DIR/launcher_NN.bmp */
static const char *script_keys;
static int script_step, script_next, script_init, script_shot_taken;

static void present(void) {
    if (script_keys && *script_keys && !script_shot_taken && (int)SDL_GetTicks() >= script_next) {
        const char *dir = getenv("LAUNCHER_SHOTS");
        if (dir) {
            int w, h;
            SDL_GetRendererOutputSize(ren, &w, &h);
            SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
            if (s && !SDL_RenderReadPixels(ren, NULL, SDL_PIXELFORMAT_ARGB8888, s->pixels, s->pitch)) {
                char p[PATH_MAX];
                snprintf(p, sizeof p, "%s/launcher_%02d.bmp", dir, script_step);
                SDL_SaveBMP(s, p);
            }
            SDL_FreeSurface(s);
        }
        script_shot_taken = 1;
    }
    SDL_RenderPresent(ren);
}

static int scripted_key(void) {
    if (!script_init) { script_init = 1; script_keys = getenv("LAUNCHER_KEYS"); script_next = SDL_GetTicks() + 1500; }
    if (!script_shot_taken) return K_NONE;
    script_shot_taken = 0;
    script_step++;
    script_next = SDL_GetTicks() + 600;
    char c = *script_keys++;
    if (*script_keys == ',') script_keys++;
    return c == 'u' ? K_UP : c == 'd' ? K_DOWN : c == 'l' ? K_LEFT : c == 'r' ? K_RIGHT
         : c == 'a' ? K_OK : c == 'b' ? K_BACK : K_NONE;
}

static int poll_input(void) {
    SDL_Event e;
    int k = scripted_key();
    mouse_click = 0;
    while (SDL_PollEvent(&e)) {
        switch (e.type) {
        case SDL_QUIT: return K_QUIT;
        case SDL_CONTROLLERDEVICEADDED: SDL_GameControllerOpen(e.cdevice.which); break;
        case SDL_KEYDOWN:
            switch (e.key.keysym.sym) {
            case SDLK_UP: k = K_UP; break;
            case SDLK_DOWN: k = K_DOWN; break;
            case SDLK_LEFT: k = K_LEFT; break;
            case SDLK_RIGHT: k = K_RIGHT; break;
            case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE: if (!e.key.repeat) k = K_OK; break;
            case SDLK_ESCAPE: case SDLK_BACKSPACE: if (!e.key.repeat) k = K_BACK; break;
            }
            break;
        case SDL_CONTROLLERBUTTONDOWN: {
            int d = 0;
            switch (e.cbutton.button) {
            case SDL_CONTROLLER_BUTTON_A: k = K_OK; break;
            case SDL_CONTROLLER_BUTTON_B: k = K_BACK; break;
            case SDL_CONTROLLER_BUTTON_DPAD_UP: d = K_UP; break;
            case SDL_CONTROLLER_BUTTON_DPAD_DOWN: d = K_DOWN; break;
            case SDL_CONTROLLER_BUTTON_DPAD_LEFT: d = K_LEFT; break;
            case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: d = K_RIGHT; break;
            }
            if (d) { k = held = d; held_since = held_last = SDL_GetTicks(); }
            break;
        }
        case SDL_CONTROLLERBUTTONUP: held = 0; break;
        case SDL_CONTROLLERAXISMOTION: {
            int a = e.caxis.axis, v = e.caxis.value, d = 0;
            if (a == SDL_CONTROLLER_AXIS_LEFTY) d = v < -20000 ? K_UP : v > 20000 ? K_DOWN : 0;
            else if (a == SDL_CONTROLLER_AXIS_LEFTX) d = v < -20000 ? K_LEFT : v > 20000 ? K_RIGHT : 0;
            else break;
            if (d && d != held) { k = held = d; held_since = held_last = SDL_GetTicks(); }
            else if (!d && (a == SDL_CONTROLLER_AXIS_LEFTY ? (held == K_UP || held == K_DOWN)
                                                             : (held == K_LEFT || held == K_RIGHT))) held = 0;
            break;
        }
        case SDL_MOUSEMOTION: mouse_x = e.motion.x; mouse_y = e.motion.y; break;
        case SDL_MOUSEBUTTONDOWN:
            mouse_x = e.button.x; mouse_y = e.button.y;
            mouse_click = e.button.button == SDL_BUTTON_LEFT ? 1 : e.button.button == SDL_BUTTON_RIGHT ? 2 : 0;
            break;
        }
    }
    int now = SDL_GetTicks();                           /* held d-pad / stick repeats */
    if (k == K_NONE && held && now - held_since > 380 && now - held_last > 90) { k = held; held_last = now; }
    return k;
}

/* ------------------------------------------------------------------ screens */

static char status[160];
static int status_until;

static void draw_status(void) {                         /* right side of the footer */
    if (status[0] && (int)SDL_GetTicks() < status_until)
        text(&f_hint, status, W - 60 - text_w(&f_hint, status), H - 30, YEL);
}

enum { MENU_X = 570, MENU_Y = 100, MENU_STEP = 96, MENU_W = 540, MENU_H = 62 };

/* returns the chosen mode */
static int main_menu(int sel) {
    for (;;) {
        int k = poll_input();
        int hover = -1;
        for (int i = 0; i < NMODES; i++)
            if (mouse_y >= MENU_Y + i * MENU_STEP && mouse_y < MENU_Y + i * MENU_STEP + MENU_H && mouse_x >= MENU_X &&
                mouse_x < MENU_X + MENU_W) hover = i;
        if (hover >= 0 && (mouse_click || k == K_NONE)) {
            static int last_mouse_y = -2;
            if (mouse_y != last_mouse_y || mouse_click) sel = hover;
            last_mouse_y = mouse_y;
        }
        if (k == K_QUIT || k == K_BACK) return M_QUIT;
        if (k == K_UP) sel = (sel + NMODES - 1) % NMODES;
        if (k == K_DOWN) sel = (sel + 1) % NMODES;
        if (k == K_OK || (mouse_click == 1 && hover >= 0)) return sel;

        background();
        logo_card(60, 56, 400, 384);
        title_text(&f_big, TITLE, 60, 510, 3);
        text_wrap(&f_small, SUBTITLE, 62, 548, 420, PALE);
        card(520, 56, 640, 594);
        for (int i = 0; i < NMODES; i++) {
            float y = MENU_Y + i * MENU_STEP;
            bar(bar_menu[i == sel], MENU_X, y);
            text(&f_med, MODES[i].name, MENU_X + 26, y + 42, NAVY);
        }
        fill(566, 420, 548, 190, NAVY);                 /* description box */
        fill(572, 426, 536, 178, WHITE);
        fill(572, 515, 536, 89, LAV);
        text(&f_med, MODES[sel].name, 596, 470, NAVY);
        text_wrap(&f_small, MODES[sel].desc, 596, 510, 490, NAVY);
        float x = hint(60, btn_a, "Select");
        hint(x, btn_b, "Quit");
        draw_status();
        present();
        SDL_Delay(8);
    }
}

/* settings rows: a section title (when it starts, or at the top) then the row */
enum { ROWS_X = 296, ROWS_W = 904, ROWS_Y0 = 172, ROW_H = 46, ROW_STEP = 58, HDR_H = 40, ROWS_BOTTOM = 700 };

static int settings_layout(int top, int *idx, float *ys, float *hys) {
    int n = 0;
    float y = ROWS_Y0;
    for (int i = top; i < NOPTS && n < 64; i++) {
        float hy = -1;
        if (OPTS[i].header || i == top) { hy = y; y += HDR_H; }
        if (y + ROW_H > ROWS_BOTTOM) break;
        idx[n] = i; ys[n] = y; hys[n] = hy; n++;
        y += ROW_STEP;
    }
    return n;
}

static void settings_menu(void) {
    opts_load();
    int sel = 0, top = 0, idx[64], n;
    float ys[64], hys[64];
    for (;;) {
        int k = poll_input();
        if (k == K_QUIT) return;
        if (k == K_BACK) break;
        if (k == K_UP) sel = (sel + NOPTS - 1) % NOPTS;
        if (k == K_DOWN) sel = (sel + 1) % NOPTS;
        int d = k == K_LEFT ? -1 : k == K_RIGHT || k == K_OK ? 1 : 0;
        /* mouse / touch: a click selects the row and changes it (right half: forward, right button: back) */
        n = settings_layout(top, idx, ys, hys);
        for (int v = 0; v < n; v++)
            if (mouse_click && mouse_y >= ys[v] && mouse_y < ys[v] + ROW_H && mouse_x >= ROWS_X && mouse_x < ROWS_X + ROWS_W) {
                sel = idx[v];
                d = mouse_click == 2 ? -1 : mouse_x < 760 ? 0 : 1;
            }
        if (d) { Opt *o = &OPTS[sel]; o->cur = (o->cur + o->n + d) % o->n; }
        if (sel < top) top = sel;
        for (;;) {                                      /* keep the selection on screen */
            n = settings_layout(top, idx, ys, hys);
            if (n && sel <= idx[n - 1]) break;
            top++;
        }

        background();
        screen_header("Settings");
        card(260, 152, 980, 556);
        for (int v = 0; v < n; v++) {
            Opt *o = &OPTS[idx[v]];
            if (hys[v] >= 0) {
                const char *h = o->header;
                for (int j = idx[v]; !h && j >= 0; j--) h = OPTS[j].header;
                char up[64];
                int m = 0;
                for (; h[m] && m < 63; m++) up[m] = (h[m] >= 'a' && h[m] <= 'z') ? h[m] - 32 : h[m];
                up[m] = 0;
                text(&f_hdr, up, ROWS_X + 4, hys[v] + 25, NAVY);
            }
            bar(bar_row[idx[v] == sel], ROWS_X, ys[v]);
            text(&f_small, o->label, ROWS_X + 26, ys[v] + 31, NAVY);
            char val[96];
            snprintf(val, sizeof val, "<  %s  >", o->names[o->cur]);
            text(&f_small, val, ROWS_X + ROWS_W - 30 - text_w(&f_small, val), ys[v] + 31, NAVY);
        }
        if (!tazdat_ok) {
            const char *m = "taz.dat not found: game settings cannot be saved";
            text(&f_hint, m, W - 60 - text_w(&f_hint, m), H - 30, YEL);
        }
        float x = hint(60, btn_a, "Change");
        x = hint(x, btn_dpad, "Change");
        hint(x, btn_b, "Save and back");
        present();
        SDL_Delay(8);
    }
    snprintf(status, sizeof status, opts_save() ? "Settings saved" : "Could not save the settings!");
    status_until = SDL_GetTicks() + 2500;
}

/* shown when the game stops with an error: the end of last_run.log */
static void error_screen(int code) {
    char tail[2048] = "";
    FILE *f = fopen("last_run.log", "rb");
    if (f) {
        fseek(f, 0, SEEK_END);
        long n = ftell(f), start = n > 900 ? n - 900 : 0;
        fseek(f, start, SEEK_SET);
        size_t got = fread(tail, 1, sizeof tail - 1, f);
        tail[got] = 0;
        fclose(f);
    }
    for (;;) {
        int k = poll_input();
        if (k == K_OK || k == K_BACK || k == K_QUIT || mouse_click) return;
        background();
        screen_header("The game stopped");
        card(260, 152, 980, 556);
        char head[96];
        snprintf(head, sizeof head, "The game stopped unexpectedly (code %d). End of last_run.log:", code);
        text(&f_hdr, head, 290, 196, NAVY);
        fill(286, 212, 928, 476, NAVY);
        fill(290, 216, 920, 468, WHITE);
        SDL_Rect clip = {290, 216, 920, 468};
        SDL_RenderSetClipRect(ren, &clip);
        float y = 246;
        for (char *line = tail, *nl; line && *line && y < 680; line = nl) {
            nl = strchr(line, '\n');
            if (nl) *nl++ = 0;
            text(&f_small, line, 306, y, NAVY);
            y += 28;
            if (nl) nl[-1] = '\n';
        }
        SDL_RenderSetClipRect(ren, NULL);
        hint(60, btn_a, "Back to the menu");
        present();
        SDL_Delay(16);
    }
}

/* ------------------------------------------------------------------ main */

static int ui_open(void) {
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS)) {
        fprintf(stderr, "launcher: SDL_Init: %s\n", SDL_GetError());
        return 0;
    }
    win = SDL_CreateWindow(TITLE, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, W, H,
                           SDL_WINDOW_FULLSCREEN_DESKTOP | SDL_WINDOW_ALLOW_HIGHDPI);
    if (!win) { fprintf(stderr, "launcher: window: %s\n", SDL_GetError()); return 0; }
    SDL_Surface *ic = SDL_LoadBMP("icon.bmp");
    if (ic) SDL_SetWindowIcon(win, ic);
    ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!ren) ren = SDL_CreateRenderer(win, -1, 0);
    if (!ren) { fprintf(stderr, "launcher: renderer: %s\n", SDL_GetError()); return 0; }
    SDL_RenderSetLogicalSize(ren, W, H);
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
    if (ic) SDL_FreeSurface(ic);
    for (int i = 0; i < SDL_NumJoysticks(); i++)
        if (SDL_IsGameController(i)) SDL_GameControllerOpen(i);
    held = 0;
    if (!fonts_init()) return 0;
    art_init();
    return 1;
}

static void ui_close(void) {
    if (ren) SDL_DestroyRenderer(ren);
    if (win) SDL_DestroyWindow(win);
    ren = NULL; win = NULL;                              /* textures go with the renderer */
    btn_a = btn_b = btn_dpad = bg_tex = art_logo = NULL;
    bar_menu[0] = bar_menu[1] = bar_row[0] = bar_row[1] = NULL;
    f_big.tex = f_med.tex = f_hint.tex = f_hdr.tex = f_small.tex = NULL;
    if (ttf_text != ttf_title) free(ttf_text);
    free(ttf_title);
    ttf_title = ttf_text = NULL;
    SDL_Quit();
}

/* the game, with settings.ini */
static int run_game(void) {
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0) return 127;
    if (pid == 0) {
        int fd = open("last_run.log", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) { dup2(fd, 1); dup2(fd, 2); close(fd); }
        execl("./taz", "./taz", "game/disc_files/TAZ.EXE", (char *)NULL);
        fprintf(stderr, "launcher: cannot start ./taz: %s\n", strerror(errno));
        _exit(127);
    }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

int main(int argc, char **argv) {
    char exe[PATH_MAX];                             /* everything is relative to the launcher's folder */
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n > 0) { exe[n] = 0; if (chdir(dirname(exe))) {} }

    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "--play")) return run_game();     /* Steam launch option: skip the menu */

    int sel = M_PLAY;
    for (;;) {
        if (!ui_open()) { ui_close(); return run_game(); }     /* no display / font: just play */
        int m;
        for (;;) {
            m = main_menu(sel);
            if (m != M_SETTINGS) break;
            settings_menu();
            sel = M_SETTINGS;
        }
        ui_close();
        if (m == M_QUIT) return 0;
        sel = M_PLAY;
        int code = run_game();
        if (code == 0) return 0;                    /* quit from the game: back to Steam */
        if (!ui_open()) return code;
        error_screen(code);
        ui_close();
    }
}
