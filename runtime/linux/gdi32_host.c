/* Linux build: the GDI subset the runtime uses - memory DCs, 32-bit DIB sections and
 * anti-aliased text (TextOutA/DrawTextA) for the F9 effects menu (d3d9_fx.c), rasterized with
 * stb_truetype from a system font (Noto Sans or DejaVu Sans; RECOMP_FONT / RECOMP_FONT_BOLD
 * override). Handles are small integers, as the guest's GDI32 imports hand them to the game. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL2/SDL.h>
#include <windows.h>

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "stb_truetype.h"

#include "sdl_host.h"

#define GDI_BASE 0x00030000u
#define MAX_GDI 256

typedef enum { G_FREE, G_DC, G_BITMAP, G_FONT, G_STOCK } GType;
typedef struct {
    GType type;
    union {
        struct { HGDIOBJ bitmap, font; COLORREF text, bk; int bkmode; } dc;
        struct { int w, h, top_down; uint8_t *bits; } bmp;
        struct { int height, weight; } font;
        struct { int index; } stock;
    };
} GObj;

static GObj objs[MAX_GDI];

static HGDIOBJ new_obj(GType t, GObj **out) {
    for (int i = 0; i < MAX_GDI; i++)
        if (objs[i].type == G_FREE) {
            memset(&objs[i], 0, sizeof objs[i]);
            objs[i].type = t;
            *out = &objs[i];
            return (HGDIOBJ)(uintptr_t)(GDI_BASE + 4u * (unsigned)i);
        }
    *out = NULL;
    return NULL;
}

static GObj *obj_of(HGDIOBJ h, GType t) {
    uintptr_t v = (uintptr_t)h;
    if (v < GDI_BASE || (v - GDI_BASE) % 4 || (v - GDI_BASE) / 4 >= MAX_GDI) return NULL;
    GObj *o = &objs[(v - GDI_BASE) / 4];
    return o->type != G_FREE && (t == G_FREE || o->type == t) ? o : NULL;
}

/* ------------------------------------------------------------------ fonts */

typedef struct { int loaded; stbtt_fontinfo info; unsigned char *data; } FontFile;
static FontFile regular, bold;

static void load_font(FontFile *f, int want_bold) {
    if (f->loaded) return;
    f->loaded = -1;
    const char *env = getenv(want_bold ? "RECOMP_FONT_BOLD" : "RECOMP_FONT");
    static const char *REG[] = {
        "/usr/share/fonts/noto/NotoSans-Regular.ttf", "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/google-noto/NotoSans-Regular.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/liberation/LiberationSans-Regular.ttf", NULL};
    static const char *BOLD[] = {
        "/usr/share/fonts/noto/NotoSans-SemiBold.ttf", "/usr/share/fonts/noto/NotoSans-Bold.ttf",
        "/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf", "/usr/share/fonts/google-noto/NotoSans-Bold.ttf",
        "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/dejavu/DejaVuSans-Bold.ttf", "/usr/share/fonts/liberation/LiberationSans-Bold.ttf", NULL};
    const char *const *list = want_bold ? BOLD : REG;
    for (int i = -1; i < 0 || list[i]; i++) {
        const char *path = i < 0 ? env : list[i];
        if (!path) continue;
        FILE *fp = fopen(path, "rb");
        if (!fp) continue;
        fseek(fp, 0, SEEK_END);
        long n = ftell(fp);
        fseek(fp, 0, SEEK_SET);
        f->data = malloc((size_t)n);
        if (fread(f->data, 1, (size_t)n, fp) == (size_t)n &&
            stbtt_InitFont(&f->info, f->data, stbtt_GetFontOffsetForIndex(f->data, 0))) {
            fclose(fp);
            f->loaded = 1;
            fprintf(stderr, "[gdi] font %s\n", path);
            return;
        }
        fclose(fp);
        free(f->data);
        f->data = NULL;
    }
    if (want_bold) { load_font(&regular, 0); if (regular.loaded > 0) { *f = regular; return; } }
    fprintf(stderr, "[gdi] no TrueType font found: menu text will be blank (set RECOMP_FONT)\n");
}

static stbtt_fontinfo *font_info(int weight) {
    FontFile *f = weight >= FW_SEMIBOLD ? &bold : &regular;
    load_font(f, weight >= FW_SEMIBOLD);
    return f->loaded > 0 ? &f->info : NULL;
}

static float font_scale(stbtt_fontinfo *fi, int height) {
    if (height < 0) return stbtt_ScaleForMappingEmToPixels(fi, (float)-height);
    return stbtt_ScaleForPixelHeight(fi, (float)(height ? height : 16));
}

/* --------------------------------------------------------------- objects */

HGDIOBJ GetStockObject(int i) {
    static HGDIOBJ stock[32];
    if (i < 0 || i >= 32) return NULL;
    if (!stock[i]) {
        GObj *o;
        stock[i] = new_obj(i == SYSTEM_FONT || i == DEFAULT_GUI_FONT ? G_FONT : G_STOCK, &o);
        if (o && o->type == G_FONT) { o->font.height = 16; o->font.weight = FW_NORMAL; }
        else if (o) o->stock.index = i;
    }
    return stock[i];
}

HDC CreateCompatibleDC(HDC dc) {
    (void)dc;
    GObj *o;
    HDC h = new_obj(G_DC, &o);
    if (o) { o->dc.text = 0; o->dc.bk = 0xFFFFFF; o->dc.bkmode = OPAQUE; o->dc.font = GetStockObject(SYSTEM_FONT); }
    return h;
}

HDC GetDC(HWND w) { (void)w; return CreateCompatibleDC(NULL); }
int ReleaseDC(HWND w, HDC dc) { (void)w; return DeleteDC(dc); }

BOOL DeleteDC(HDC dc) {
    GObj *o = obj_of(dc, G_DC);
    if (!o) return FALSE;
    o->type = G_FREE;
    return TRUE;
}

BOOL DeleteObject(HGDIOBJ h) {
    GObj *o = obj_of(h, G_FREE);
    if (!o || o->type == G_STOCK || o->type == G_DC) return FALSE;
    if (o->type == G_BITMAP) free(o->bmp.bits);
    o->type = G_FREE;
    return TRUE;
}

HGDIOBJ SelectObject(HDC dc, HGDIOBJ h) {
    GObj *d = obj_of(dc, G_DC), *o = obj_of(h, G_FREE);
    if (!d || !o) return NULL;
    HGDIOBJ old = NULL;
    if (o->type == G_BITMAP) { old = d->dc.bitmap; d->dc.bitmap = h; }
    else if (o->type == G_FONT) { old = d->dc.font; d->dc.font = h; }
    return old ? old : GetStockObject(NULL_BRUSH);
}

COLORREF SetBkColor(HDC dc, COLORREF c) {
    GObj *d = obj_of(dc, G_DC);
    if (!d) return 0;
    COLORREF old = d->dc.bk;
    d->dc.bk = c;
    return old;
}

int SetBkMode(HDC dc, int mode) {
    GObj *d = obj_of(dc, G_DC);
    if (!d) return 0;
    int old = d->dc.bkmode;
    d->dc.bkmode = mode;
    return old;
}

COLORREF SetTextColor(HDC dc, COLORREF c) {
    GObj *d = obj_of(dc, G_DC);
    if (!d) return 0;
    COLORREF old = d->dc.text;
    d->dc.text = c;
    return old;
}

HFONT CreateFontIndirectA(const LOGFONTA *lf) {
    GObj *o;
    HFONT h = new_obj(G_FONT, &o);
    if (o) { o->font.height = lf->lfHeight; o->font.weight = lf->lfWeight ? lf->lfWeight : FW_NORMAL; }
    return h;
}

HFONT CreateFontA(int h, int w, int esc, int orient, int weight, DWORD italic, DWORD underline, DWORD strike,
                  DWORD charset, DWORD out_prec, DWORD clip_prec, DWORD quality, DWORD pitch, LPCSTR face) {
    LOGFONTA lf = {0};
    lf.lfHeight = h;
    lf.lfWeight = weight;
    (void)w; (void)esc; (void)orient; (void)italic; (void)underline; (void)strike; (void)charset;
    (void)out_prec; (void)clip_prec; (void)quality; (void)pitch; (void)face;
    return CreateFontIndirectA(&lf);
}

HBITMAP CreateDIBSection(HDC dc, const BITMAPINFO *bi, UINT usage, void **bits, HANDLE section, DWORD offset) {
    (void)dc; (void)usage; (void)section; (void)offset;
    if (bi->bmiHeader.biBitCount != 32) { if (bits) *bits = NULL; return NULL; }
    GObj *o;
    HBITMAP h = new_obj(G_BITMAP, &o);
    if (!o) return NULL;
    o->bmp.w = bi->bmiHeader.biWidth;
    o->bmp.h = abs(bi->bmiHeader.biHeight);
    o->bmp.top_down = bi->bmiHeader.biHeight < 0;
    o->bmp.bits = calloc((size_t)o->bmp.w * (size_t)o->bmp.h, 4);
    if (bits) *bits = o->bmp.bits;
    return h;
}

BOOL GdiFlush(void) { return TRUE; }

int GetDeviceCaps(HDC dc, int idx) {
    (void)dc;
    switch (idx) {
    case BITSPIXEL: return 32;
    case PLANES: return 1;
    case HORZRES: return GetSystemMetrics(SM_CXSCREEN);
    case VERTRES: return GetSystemMetrics(SM_CYSCREEN);
    case LOGPIXELSX: case LOGPIXELSY: return 96;
    case VREFRESH: {
        SDL_DisplayMode m;
        return SDL_WasInit(SDL_INIT_VIDEO) && !SDL_GetCurrentDisplayMode(0, &m) && m.refresh_rate ? m.refresh_rate : 60;
    }
    default: return 0;
    }
}

/* ------------------------------------------------------------------- text */

typedef struct { GObj *bmp; stbtt_fontinfo *fi; float scale; int ascent, line; } TextCtx;

static int text_ctx(HDC dc, TextCtx *t, GObj **d) {
    *d = obj_of(dc, G_DC);
    if (!*d) return 0;
    GObj *f = obj_of((*d)->dc.font, G_FONT);
    t->bmp = obj_of((*d)->dc.bitmap, G_BITMAP);
    t->fi = font_info(f ? f->font.weight : FW_NORMAL);
    if (!t->fi) return 0;
    t->scale = font_scale(t->fi, f ? f->font.height : 16);
    int asc, desc, gap;
    stbtt_GetFontVMetrics(t->fi, &asc, &desc, &gap);
    t->ascent = (int)lroundf((float)asc * t->scale);
    t->line = (int)lroundf((float)(asc - desc) * t->scale);
    return 1;
}

static int text_width(const TextCtx *t, const char *s, int n) {
    float x = 0;
    for (int i = 0; i < n; i++) {
        int adv, lsb, cp = (uint8_t)s[i];
        stbtt_GetCodepointHMetrics(t->fi, cp, &adv, &lsb);
        x += (float)adv * t->scale;
        if (i + 1 < n) x += (float)stbtt_GetCodepointKernAdvance(t->fi, cp, (uint8_t)s[i + 1]) * t->scale;
    }
    return (int)ceilf(x);
}

static void put(GObj *b, int x, int y, COLORREF c, int a) {
    if (!b || x < 0 || y < 0 || x >= b->bmp.w || y >= b->bmp.h || a <= 0) return;
    int row = b->bmp.top_down ? y : b->bmp.h - 1 - y;
    uint8_t *p = b->bmp.bits + ((size_t)row * (size_t)b->bmp.w + (size_t)x) * 4;
    int rgb[3] = {GetBValue(c), GetGValue(c), GetRValue(c)};
    for (int k = 0; k < 3; k++) p[k] = (uint8_t)((p[k] * (255 - a) + rgb[k] * a + 127) / 255);
}

static void draw(GObj *d, const TextCtx *t, int x, int y, const char *s, int n) {
    if (d->dc.bkmode == OPAQUE) {
        int w = text_width(t, s, n);
        for (int yy = 0; yy < t->line; yy++)
            for (int xx = 0; xx < w; xx++) put(t->bmp, x + xx, y + yy, d->dc.bk, 255);
    }
    float pen = (float)x;
    int base = y + t->ascent;
    for (int i = 0; i < n; i++) {
        int cp = (uint8_t)s[i], w, h, ox, oy, adv, lsb;
        float sub = pen - floorf(pen);
        unsigned char *g = stbtt_GetCodepointBitmapSubpixel(t->fi, t->scale, t->scale, sub, 0, cp, &w, &h, &ox, &oy);
        for (int gy = 0; g && gy < h; gy++)
            for (int gx = 0; gx < w; gx++) put(t->bmp, (int)floorf(pen) + ox + gx, base + oy + gy, d->dc.text, g[gy * w + gx]);
        stbtt_FreeBitmap(g, NULL);
        stbtt_GetCodepointHMetrics(t->fi, cp, &adv, &lsb);
        pen += (float)adv * t->scale;
        if (i + 1 < n) pen += (float)stbtt_GetCodepointKernAdvance(t->fi, cp, (uint8_t)s[i + 1]) * t->scale;
    }
}

BOOL TextOutA(HDC dc, int x, int y, LPCSTR s, int n) {
    GObj *d;
    TextCtx t;
    if (!text_ctx(dc, &t, &d)) return FALSE;
    draw(d, &t, x, y, s, n);
    return TRUE;
}

int DrawTextA(HDC dc, LPCSTR s, int n, LPRECT r, UINT format) {
    GObj *d;
    TextCtx t;
    if (!text_ctx(dc, &t, &d)) return 0;
    if (n < 0) n = (int)strlen(s);
    int w = text_width(&t, s, n);
    if (format & DT_CALCRECT) { r->right = r->left + w; r->bottom = r->top + t.line; return t.line; }
    int x = format & DT_RIGHT ? r->right - w : format & DT_CENTER ? (r->left + r->right - w) / 2 : r->left;
    int y = (format & DT_SINGLELINE) && (format & DT_VCENTER) ? (r->top + r->bottom - t.line) / 2
          : (format & DT_SINGLELINE) && (format & DT_BOTTOM) ? r->bottom - t.line : r->top;
    draw(d, &t, x, y, s, n);
    return t.line;
}
