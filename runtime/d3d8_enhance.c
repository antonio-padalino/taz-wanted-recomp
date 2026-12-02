/* Direct3D 8 graphics enhancements, done in the shim (the game code is untouched).
 * [graphics] options in settings.ini (each has an environment override):
 *
 *   widescreen = 1   Hor+ widescreen: done in the engine itself (camera.c overrides its
 *                    projection builder), so rendering, culling and CPU-projected sprites agree.
 *                    This file only supplies the factor, (4/3) / back buffer aspect.
 *   hud = 1          keep the 2D layer (menus, HUD, text) 4:3 and centred instead of stretched:
 *                    the pixel-space orthographic projection it is drawn with is squeezed around
 *                    the centre. Draws spanning (nearly) the whole width - fades, full-screen
 *                    backgrounds - stay full width. Pre-transformed (XYZRHW) draws are sprites the
 *                    engine projected itself, already widescreen; RECOMP_HUD_RHW=1 squeezes them
 *                    too (from a corrected copy of their vertices), as before the engine fix.
 *   anisotropy = 16  linear minification becomes N-tap anisotropic (0 = off).
 *
 * RECOMP_WIDESCREEN_AB=1 turns widescreen and hud off on odd frames, for A/B screenshots of
 * consecutive frames (RECOMP_SCREENSHOT frame N shows what was drawn during frame N-1).
 * Multisampling ([graphics] msaa) is set up with the device, in d3d8.c. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d8_shim.h"
#include "d3d9_post.h"

void game_options_frame(void);          /* game_options.c */

uint32_t d3d8_hud_squeezed, d3d8_hud_full;
static int shadows_on(void);

int d3d8_ab_off(void) {
    static int ab = -1;
    if (ab < 0) ab = getenv("RECOMP_WIDESCREEN_AB") != NULL;
    return ab && (g_frame & 1);
}

static float widescreen_factor(void) {
    static int on = -1;
    if (on < 0) on = d3d8_graphics_setting("widescreen", "RECOMP_WIDESCREEN", 1);
    float aspect = (float)d3d8_bb_width / (float)d3d8_bb_height;
    return on && !d3d8_ab_off() && aspect > 4.0f / 3.0f + 0.01f ? (4.0f / 3.0f) / aspect : 1.0f;
}

/* for the engine's projection (camera.c): no A/B toggling, it is rebuilt only now and then */
float d3d8_widescreen_factor(void) {
    static int on = -1;
    if (on < 0) on = d3d8_graphics_setting("widescreen", "RECOMP_WIDESCREEN", 1);
    float aspect = (float)d3d8_bb_width / (float)d3d8_bb_height;
    return on && aspect > 4.0f / 3.0f + 0.01f ? (4.0f / 3.0f) / aspect : 1.0f;
}

static float hud_factor(void) {
    static int on = -1;
    if (on < 0) on = d3d8_graphics_setting("hud", "RECOMP_HUD", 1);
    return on ? widescreen_factor() : 1.0f;
}

/* ---------------------------------------------------------------- transforms
 * GetTransform hands back the matrices the game set, so read-modify-write code never compounds
 * the correction. */

static D3DMATRIX world, view, proj;          /* as the game set them */
static D3DMATRIX proj_used;                  /* the projection D3D has */
static int have_proj, proj_ortho;            /* proj_ortho: an orthographic projection, squeezed */
static int proj_is_ortho;                    /* an orthographic (2D) projection, squeezed or not */

/* ---------------------------------------------------------------- ink outlines
 * [graphics] ink = 1: screen-space ink lines (d3d9_post.c), drawn once per frame between the 3D
 * scene and the 2D layer - at the first orthographic projection (menus, text), else at Present -
 * so text and HUD never get outlined. ink_strength = 0..100 (darkness), ink_width = sample
 * offset in pixels at 1080 lines. RECOMP_INK_RAMP=start,end tunes the edge thresholds. */

static int scene_3d, inked;                 /* this frame: perspective seen, ink pass done */
static D3DMATRIX scene_view, scene_proj;    /* the 3D camera of this frame (for shadows) */
static float persp_33, persp_43;

/* [graphics] shadows = 1: the animated characters cast real, shaped shadows (d3d9_shadows.c),
 * drawn in the same post pass; the engine's round blob under them is then skipped.
 * shadow_strength = 0..100 (darkness). */
static int shadows_on(void) { return fx_get(FX_SHADOWS); }   /* live: the F9 menu can switch it */

static void run_ink(void) {
    static int on = -1, strength, width, shadow_strength;   /* on: settings read */
    static float ramp0 = 0.08f, ramp1 = 0.16f;   /* lower: weak edges (grass rims) flicker into dots */
    if (on < 0) {
        on = 1;
        strength = d3d8_graphics_setting("ink_strength", "RECOMP_INK_STRENGTH", 85);
        width = d3d8_graphics_setting("ink_width", "RECOMP_INK_WIDTH", 2);
        shadow_strength = d3d8_graphics_setting("shadow_strength", "RECOMP_SHADOW_STRENGTH", 45);
        const char *e = getenv("RECOMP_INK_RAMP");
        if (e) sscanf(e, "%f,%f", &ramp0, &ramp1);
    }
    inked = 1;
    int ink = fx_get(FX_INK);
    if ((!ink && !shadows_on() && !fx_scene_active()) || !scene_3d || d3d8_ab_off()) return;
    InkParams p = {persp_33, persp_43, strength / 100.0f, (float)width, ramp0, ramp1, ink,
                   shadows_on() ? shadow_strength / 100.0f : 0.0f};
    memcpy(p.view, &scene_view._11, sizeof p.view);
    memcpy(p.proj, &scene_proj._11, sizeof p.proj);
    post_ink(&p);
}

void d3d8_end_scene_effects(void) {
    if (!inked) run_ink();
    post_present();                     /* CRT filter and the F9 effects menu, over everything */
    game_options_frame();               /* game_options.c: camera options */
    post_end_frame();
    scene_3d = inked = 0;
}

static void squeeze_x(D3DMATRIX *m, float k) {
    m->_11 *= k;
    m->_21 *= k;
    m->_31 *= k;
    m->_41 *= k;
}

void d3d8_SetTransform(Ctx *c) {
    IDirect3DDevice8 *self = com_host(c, ARG(0));
    D3DTRANSFORMSTATETYPE state = (D3DTRANSFORMSTATETYPE)ARG(1);
    const D3DMATRIX *m = GP(2);
    if (m && state == D3DTS_WORLD) world = *m;
    if (m && state == D3DTS_VIEW) view = *m;
    if (m && state == D3DTS_PROJECTION) {
        proj = proj_used = *m;
        have_proj = 1;
        proj_ortho = proj_is_ortho = 0;
        if (m->_34 != 0.0f && m->_44 == 0.0f) {                     /* perspective (already wide) */
            scene_3d = 1;
            scene_proj = *m;
            persp_33 = m->_33;
            persp_43 = m->_43;
        } else if (m->_14 == 0.0f && m->_24 == 0.0f && m->_34 == 0.0f && m->_44 != 0.0f) {
            if (!inked) run_ink();                                  /* 3D done, 2D starts */
            float k = hud_factor();                                 /* orthographic: 2D */
            proj_is_ortho = 1;
            squeeze_x(&proj_used, k);
            proj_ortho = k != 1.0f;
        }
        m = &proj_used;
    }
    HRESULT r = self->lpVtbl->SetTransform(self, state, m);
    d3d8_trace(c, "Device8::SetTransform", r);
    RETURN_STDCALL(3, (uint32_t)r);
}

void d3d8_GetTransform(Ctx *c) {
    IDirect3DDevice8 *self = com_host(c, ARG(0));
    D3DTRANSFORMSTATETYPE state = (D3DTRANSFORMSTATETYPE)ARG(1);
    D3DMATRIX *out = GP(2);
    HRESULT r = self->lpVtbl->GetTransform(self, state, out);
    if (SUCCEEDED(r) && out && state == D3DTS_PROJECTION && have_proj) *out = proj;
    d3d8_trace(c, "Device8::GetTransform", r);
    RETURN_STDCALL(3, (uint32_t)r);
}

/* ---------------------------------------------------------------- 2D draws */

static DWORD cur_fvf;                       /* current FVF, or a vertex shader handle (odd) */
static int stencil_marking;                 /* character pixels are being marked in the stencil */

/* With character shadows on, before every draw: skinned (vertex shader) draws mark their visible
 * pixels with stencil 1, so the composite keeps them out of the shadows (no self-shadowing); the
 * game never uses the stencil itself (no stencil states, and Clear wipes it each frame). Returns
 * 1 for the engine's round shadow blob, which the caller skips. */
static IDirect3DDevice8 *self_of(Ctx *c) { return com_host(c, ARG(0)); }

static int shadow_gate(Ctx *c, IDirect3DDevice8 *self) {
    (void)c;
    if (!shadows_on() || !post_ready()) {           /* no post pass: keep the game's blob */
        if (stencil_marking) self->lpVtbl->SetRenderState(self, D3DRS_STENCILENABLE, FALSE);
        stencil_marking = 0;
        return 0;
    }
    int skinned = cur_fvf & 1;
    if (skinned != stencil_marking) {
        stencil_marking = skinned;
        self->lpVtbl->SetRenderState(self, D3DRS_STENCILENABLE, skinned);
        if (skinned) {
            self->lpVtbl->SetRenderState(self, D3DRS_STENCILFUNC, D3DCMP_ALWAYS);
            self->lpVtbl->SetRenderState(self, D3DRS_STENCILREF, 1);
            self->lpVtbl->SetRenderState(self, D3DRS_STENCILPASS, D3DSTENCILOP_REPLACE);
            self->lpVtbl->SetRenderState(self, D3DRS_STENCILFAIL, D3DSTENCILOP_KEEP);
            self->lpVtbl->SetRenderState(self, D3DRS_STENCILZFAIL, D3DSTENCILOP_KEEP);
            self->lpVtbl->SetRenderState(self, D3DRS_STENCILMASK, 0xFF);
            self->lpVtbl->SetRenderState(self, D3DRS_STENCILWRITEMASK, 0xFF);
        }
    }
    return !skinned && d3d8_blob_shadow_bound();
}

/* The frame's camera, for the shadows: the view in force when a fixed-function 3D draw is made.
 * (Not on SetTransform: before switching to 2D the game sets an identity view while the 3D
 * projection is still current.) */
static void note_scene_view(void) {
    if (!proj_is_ortho && have_proj && proj._34 != 0.0f && !(cur_fvf & 1) &&
        (cur_fvf & D3DFVF_POSITION_MASK) != D3DFVF_XYZRHW &&
        !(view._11 == 1.0f && view._22 == 1.0f && view._33 == 1.0f && view._41 == 0.0f && view._42 == 0.0f &&
          view._43 == 0.0f))
        scene_view = view;
}
static uint32_t stream0, stream0_stride;    /* guest vertex buffer wrapper on stream 0 */
static uint32_t cur_ib, cur_base_vertex;    /* guest index buffer wrapper, base vertex index */

static int is_fvf(void) { return !(cur_fvf & 1); }
static int is_pretransformed(void) { return is_fvf() && (cur_fvf & D3DFVF_POSITION_MASK) == D3DFVF_XYZRHW; }

static uint32_t prim_vertices(D3DPRIMITIVETYPE t, uint32_t n) {
    switch (t) {
    case D3DPT_POINTLIST: return n;
    case D3DPT_LINELIST: return 2 * n;
    case D3DPT_LINESTRIP: return n + 1;
    case D3DPT_TRIANGLELIST: return 3 * n;
    default: return n + 2;                  /* strips and fans */
    }
}

/* guest shadow of a buffer wrapper's contents (NULL if never locked) */
static const uint8_t *buffer_shadow(Ctx *c, uint32_t guest, uint32_t *size) {
    if (!guest) return NULL;
    BufState *s = com_obj(c, guest)->state;
    if (!s) return NULL;
    *size = s->size;
    return RAM + s->shadow;
}

static float f32(const uint8_t *p) {
    float f;
    memcpy(&f, p, 4);
    return f;
}

enum { DRAW_AS_IS, DRAW_COPY, DRAW_FULL_WIDTH_ORTHO, DRAW_FULL_COPY };   /* FULL_COPY: full width, from *copy */

/* RECOMP_HUD_LOG=N (or N-M): log every 2D draw's extent during frame N (frames N..M) */
uint64_t d3d8_tex0_hash(void);
static uint32_t M32_host(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static int hud_log(void) {
    static int at = -2, to = -1;
    if (at == -2) {
        const char *e = getenv("RECOMP_HUD_LOG");
        at = e ? atoi(e) : -1;
        to = e && strchr(e, '-') ? atoi(strchr(e, '-') + 1) : at;
    }
    return at >= 0 && g_frame >= (uint32_t)at && g_frame <= (uint32_t)to;
}


/* 1 if one of the guest return addresses rets[0..n) is among the first `depth` stack words: the
 * draw comes (through the engine's draw helpers) from that code */
static int guest_called_from(const uint32_t *rets, int n, uint32_t depth) {
    uint32_t sp = t_ctx->esp.d;
    for (uint32_t k = 0; k < depth; k++) {
        uint32_t w = M32(sp + 4 * k);
        for (int i = 0; i < n; i++)
            if (w == rets[i]) return 1;
    }
    return 0;
}
static const uint32_t text_rets[2] = {0x577DA8, 0x5780ED};   /* the two text renderers */
static const uint32_t box_rets[2] = {0x4D1388, 0x4D1484};    /* 0x4D158D's text box: fill, border */

/* How to draw vertices v[0..n) of which v[first..n) are used. DRAW_COPY: from *copy, a squeezed
 * copy of all n; DRAW_FULL_WIDTH_ORTHO: under the game's unsqueezed orthographic projection.
 * Draws centred off screen stay unsqueezed too: the game parks things there to hide them, like
 * the mouse pointer, a quad centred on its tip at x = 960 + 988 at 1920 wide, whose transparent
 * left half overlaps the screen - squeezed, the arrow would show at the 4:3 edge. */
static int plan_draw(const uint8_t *v, uint32_t first, uint32_t n, uint32_t stride, const void **copy) {
    static uint8_t *buf;
    static size_t cap;
    if (!v || first >= n || stride < 12 || !is_fvf()) return DRAW_AS_IS;
    float lo = 1e30f, hi = -1e30f;
    static int rhw = -1;
    if (rhw < 0) rhw = getenv("RECOMP_HUD_RHW") != NULL;
    if (is_pretransformed() && hud_log()) {
        uint32_t ra[4] = {0}, nra = 0, sp = t_ctx->esp.d;
        for (uint32_t k = 0; k < 96 && nra < 4; k++) {
            uint32_t w = M32(sp + 4 * k);
            if (w > 0x401000 && w < 0x5F7000) ra[nra++] = w;
        }
        logf_("[hud] rhw n %u x %g..%g y %g..%g color %08X tex %016llX stride %u fvf %X ret %08X %08X %08X %08X\n",
              n - first, f32(v + first * stride), f32(v + (n - 1) * stride), f32(v + first * stride + 4),
              f32(v + (n - 1) * stride + 4), stride >= 20 ? M32_host(v + first * stride + 16) : 0,
              (unsigned long long)d3d8_tex0_hash(), stride, (unsigned)cur_fvf, ra[0], ra[1], ra[2], ra[3]);
    }
    if (is_pretransformed() && !rhw) return DRAW_AS_IS;     /* engine-projected sprites */
    if (is_pretransformed()) {
        float k = hud_factor();
        if (k == 1.0f) return DRAW_AS_IS;
        for (uint32_t i = first; i < n; i++) {
            float x = f32(v + i * stride);
            lo = fminf(lo, x);
            hi = fmaxf(hi, x);
        }
        if (hud_log()) logf_("[hud] rhw n %u x %g..%g fn %08X\n", n - first, lo, hi, t_ctx->cur_fn);
        if (hi - lo >= 0.9f * (float)d3d8_bb_width) {
            d3d8_hud_full++;
            return DRAW_AS_IS;
        }
        float mid = 0.5f * (lo + hi);
        if (mid < 0.0f || mid > (float)d3d8_bb_width) return DRAW_AS_IS;       /* parked off screen */
        size_t bytes = (size_t)n * stride;
        if (bytes > cap) {
            cap = bytes * 2;
            buf = realloc(buf, cap);
        }
        memcpy(buf, v, bytes);
        float cx = 0.5f * (float)d3d8_bb_width;
        for (uint32_t i = first; i < n; i++) {
            float x = cx + (f32(buf + i * stride) - cx) * k;
            memcpy(buf + i * stride, &x, 4);
        }
        d3d8_hud_squeezed++;
        *copy = buf;
        return DRAW_COPY;
    }
    if (!proj_ortho) return DRAW_AS_IS;
    float ylo = 1e30f, yhi = -1e30f;
    /* clip-space x of each vertex under the game's own world * view * projection */
    D3DMATRIX wv, m;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            wv.m[i][j] = 0;
            for (int t = 0; t < 4; t++) wv.m[i][j] += world.m[i][t] * view.m[t][j];
        }
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            m.m[i][j] = 0;
            for (int t = 0; t < 4; t++) m.m[i][j] += wv.m[i][t] * proj.m[t][j];
        }
    for (uint32_t i = first; i < n; i++) {
        const uint8_t *p = v + i * stride;
        float x = f32(p), y = f32(p + 4), z = f32(p + 8);
        float cx = x * m._11 + y * m._21 + z * m._31 + m._41;
        float cy = x * m._12 + y * m._22 + z * m._32 + m._42;
        float cw = x * m._14 + y * m._24 + z * m._34 + m._44;
        if (cw != 0.0f) { cx /= cw; cy /= cw; }
        lo = fminf(lo, cx);
        hi = fmaxf(hi, cx);
        ylo = fminf(ylo, cy);
        yhi = fmaxf(yhi, cy);
    }
    if (hud_log()) {
        uint32_t ra[6] = {0}, nra = 0, sp = t_ctx->esp.d;
        for (uint32_t k = 0; k < 96 && nra < 6; k++) {          /* guest return addresses on the stack */
            uint32_t w = M32(sp + 4 * k);
            if (w > 0x401000 && w < 0x5F7000) ra[nra++] = w;
        }
        logf_("[hud] ortho f%u n %u x %g..%g y %g..%g color %08X tex %016llX stride %u ret %08X %08X %08X %08X %08X %08X\n",
              g_frame, n - first, lo, hi, f32(v + first * stride + 4), f32(v + (n - 1) * stride + 4),
              stride >= 28 ? M32_host(v + first * stride + 24) : 0, (unsigned long long)d3d8_tex0_hash(), stride,
              ra[0], ra[1], ra[2], ra[3], ra[4], ra[5]);
    }
    if (hi - lo >= 1.8f) {
        d3d8_hud_full++;
        /* A full-screen overlay (the fades to black of loading screens, the pause dimming) has its
         * edges exactly on the screen's: half a pixel off, the top row and left column of pixels
         * fell outside it and the picture under a black screen showed as a thin frame. Such quads
         * are drawn 2 pixels larger on every side (scaled about their centre; 2D, so linear). */
        if (lo > -1.02f && hi < 1.02f && ylo > -1.02f && yhi < 1.02f && yhi - ylo >= 1.98f && hi - lo >= 1.98f &&
            d3d8_bb_width && d3d8_bb_height) {
            size_t bytes = (size_t)n * stride;
            if (bytes > cap) {
                cap = bytes * 2;
                buf = realloc(buf, cap);
            }
            memcpy(buf, v, bytes);
            float ox = 0, oy = 0;
            for (uint32_t i = first; i < n; i++) { ox += f32(buf + i * stride); oy += f32(buf + i * stride + 4); }
            ox /= (float)(n - first);
            oy /= (float)(n - first);
            float sx = 1.0f + 4.0f / (float)d3d8_bb_width, sy = 1.0f + 4.0f / (float)d3d8_bb_height;
            for (uint32_t i = first; i < n; i++) {
                float xy[2] = {ox + (f32(buf + i * stride) - ox) * sx, oy + (f32(buf + i * stride + 4) - oy) * sy};
                memcpy(buf + i * stride, xy, 8);
            }
            *copy = buf;
            return DRAW_FULL_COPY;
        }
        return DRAW_FULL_WIDTH_ORTHO;
    }
    if (0.5f * (lo + hi) < -1.0f || 0.5f * (lo + hi) > 1.0f) return DRAW_FULL_WIDTH_ORTHO;   /* parked off screen */
    d3d8_hud_squeezed++;
    /* F9 menu "Text size": the game draws text glyph by glyph (0x577DA8) or a string at a time
     * (0x577DE0, returning to 0x5780ED) in string-local coordinates (a line spans about y -19..21
     * around the string's origin; the world matrix places it), so scaling the local positions
     * shrinks the string around its own anchor with the spacing intact. Text drawn at absolute
     * positions (|y| beyond a line) is left alone. */
    float ts = fx_text_scale();
    if (ts != 1.0f && guest_called_from(text_rets, 2, 8)) {
        for (uint32_t i = first; i < n; i++)
            if (fabsf(f32(v + i * stride + 4)) > 64.0f) return DRAW_AS_IS;
        size_t bytes = (size_t)n * stride;
        if (bytes > cap) {
            cap = bytes * 2;
            buf = realloc(buf, cap);
        }
        memcpy(buf, v, bytes);
        for (uint32_t i = first; i < n; i++) {
            float xy[2] = {f32(buf + i * stride) * ts, f32(buf + i * stride + 4) * ts};
            memcpy(buf + i * stride, xy, 8);
        }
        *copy = buf;
        return DRAW_COPY;
    }
    return DRAW_AS_IS;
}


/* RECOMP_HUD_LOG=frame: every draw call of that frame, with its guest return addresses */
static void hud_trace(const char *what, uint32_t type, uint32_t prims) {
    if (!hud_log()) return;
    uint32_t ra[5] = {0}, nra = 0, sp = t_ctx->esp.d;
    for (uint32_t k = 0; k < 96 && nra < 5; k++) {
        uint32_t w = M32(sp + 4 * k);
        if (w > 0x401000 && w < 0x5F7000) ra[nra++] = w;
    }
    logf_("[draw] %s type %u prims %u fvf %X ortho %d tex %016llX ret %08X %08X %08X %08X %08X%c",
          what, type, prims, (unsigned)cur_fvf, proj_is_ortho, (unsigned long long)d3d8_tex0_hash(),
          ra[0], ra[1], ra[2], ra[3], ra[4], 10);
}


/* RECOMP_SKIP_RET=addr[,addr]: debugging, skip draws whose guest call chain holds a return address */
static int skip_by_ret(void) {
    static uint32_t want[8];
    static int n = -1;
    if (n < 0) {
        n = 0;
        const char *e = getenv("RECOMP_SKIP_RET");
        while (e && *e && n < 8) { want[n++] = (uint32_t)strtoul(e, (char **)&e, 16); if (*e == ',') e++; }
    }
    if (!n) return 0;
    uint32_t sp = t_ctx->esp.d;
    for (uint32_t k = 0; k < 96; k++) {
        uint32_t w = M32(sp + 4 * k);
        for (int i = 0; i < n; i++) if (w == want[i]) return 1;
    }
    return 0;
}

static void unsqueeze(IDirect3DDevice8 *self, int on) {
    self->lpVtbl->SetTransform(self, D3DTS_PROJECTION, on ? &proj : &proj_used);
}

/* the ...UP calls leave stream 0 and the indices unset: put the game's back */
static void restore_streams(Ctx *c, IDirect3DDevice8 *self, int indices) {
    self->lpVtbl->SetStreamSource(self, 0, com_host(c, stream0), stream0_stride);
    if (indices) self->lpVtbl->SetIndices(self, com_host(c, cur_ib), cur_base_vertex);
}

void d3d8_SetVertexShader(Ctx *c) {
    IDirect3DDevice8 *self = com_host(c, ARG(0));
    cur_fvf = ARG(1);
    HRESULT r = self->lpVtbl->SetVertexShader(self, cur_fvf);
    d3d8_trace(c, "Device8::SetVertexShader", r);
    RETURN_STDCALL(2, (uint32_t)r);
}

void d3d8_SetStreamSource(Ctx *c) {
    IDirect3DDevice8 *self = com_host(c, ARG(0));
    HRESULT r = self->lpVtbl->SetStreamSource(self, ARG(1), com_host(c, ARG(2)), ARG(3));
    if (ARG(1) == 0 && SUCCEEDED(r)) {
        stream0 = ARG(2);
        stream0_stride = ARG(3);
    }
    d3d8_trace(c, "Device8::SetStreamSource", r);
    RETURN_STDCALL(4, (uint32_t)r);
}

void d3d8_SetIndices(Ctx *c) {
    IDirect3DDevice8 *self = com_host(c, ARG(0));
    HRESULT r = self->lpVtbl->SetIndices(self, com_host(c, ARG(1)), ARG(2));
    if (SUCCEEDED(r)) {
        cur_ib = ARG(1);
        cur_base_vertex = ARG(2);
    }
    d3d8_trace(c, "Device8::SetIndices", r);
    RETURN_STDCALL(3, (uint32_t)r);
}

void d3d8_DrawPrimitive(Ctx *c) {
    hud_trace("DP", ARG(1), ARG(3));
    if (skip_by_ret()) RETURN_STDCALL(4, D3D_OK);
    note_scene_view();
    if (shadow_gate(c, self_of(c))) RETURN_STDCALL(4, D3D_OK);   /* blob under a character: skipped */

    if (proj_is_ortho) d3d8_texture_mark_2d();   /* menus, HUD, text, loading screens */
    IDirect3DDevice8 *self = com_host(c, ARG(0));
    D3DPRIMITIVETYPE type = ARG(1);
    uint32_t start = ARG(2), prims = ARG(3), size = 0, n = prim_vertices(type, prims);
    const uint8_t *vb = buffer_shadow(c, stream0, &size);
    const void *copy = NULL;
    int how = vb && (start + n) * stream0_stride <= size
                  ? plan_draw(vb + start * stream0_stride, 0, n, stream0_stride, &copy)
                  : DRAW_AS_IS;
    HRESULT r;
    if (how == DRAW_COPY || how == DRAW_FULL_COPY) {
        if (how == DRAW_FULL_COPY) unsqueeze(self, 1);
        r = self->lpVtbl->DrawPrimitiveUP(self, type, prims, copy, stream0_stride);
        if (how == DRAW_FULL_COPY) unsqueeze(self, 0);
        restore_streams(c, self, 0);
    } else {
        if (how == DRAW_FULL_WIDTH_ORTHO) unsqueeze(self, 1);
        r = self->lpVtbl->DrawPrimitive(self, type, start, prims);
        if (how == DRAW_FULL_WIDTH_ORTHO) unsqueeze(self, 0);
        if (!is_fvf() && SUCCEEDED(r) && shadows_on()) post_record_caster(type, start, prims);   /* character */
    }
    d3d8_trace(c, "Device8::DrawPrimitive", r);
    RETURN_STDCALL(4, (uint32_t)r);
}

void d3d8_DrawIndexedPrimitive(Ctx *c) {
    hud_trace("DIP", ARG(1), ARG(5));
    if (skip_by_ret()) RETURN_STDCALL(6, D3D_OK);
    note_scene_view();
    if (shadow_gate(c, self_of(c))) RETURN_STDCALL(6, D3D_OK);   /* blob under a character: skipped */

    if (proj_is_ortho) d3d8_texture_mark_2d();   /* menus, HUD, text, loading screens */
    /* this, type, minIndex, numVertices, startIndex, primCount */
    IDirect3DDevice8 *self = com_host(c, ARG(0));
    D3DPRIMITIVETYPE type = ARG(1);
    uint32_t min = ARG(2), nv = ARG(3), start = ARG(4), prims = ARG(5), vsize = 0, isize = 0;
    const uint8_t *vb = buffer_shadow(c, stream0, &vsize), *ib = buffer_shadow(c, cur_ib, &isize);
    const void *copy = NULL;
    int how = DRAW_AS_IS;
    D3DFORMAT ifmt = D3DFMT_INDEX16;
    uint32_t isz = 2;
    if (vb && ib && is_fvf()) {
        D3DINDEXBUFFER_DESC d;
        IDirect3DIndexBuffer8 *ibh = com_host(c, cur_ib);
        ibh->lpVtbl->GetDesc(ibh, &d);
        ifmt = d.Format;
        isz = ifmt == D3DFMT_INDEX32 ? 4 : 2;
        /* DrawIndexedPrimitiveUP reads vertices from index 0, so plan from the base vertex on */
        if ((start + prim_vertices(type, prims)) * isz <= isize &&
            (cur_base_vertex + min + nv) * stream0_stride <= vsize)
            how = plan_draw(vb + cur_base_vertex * stream0_stride, min, min + nv, stream0_stride, &copy);
    }
    HRESULT r;
    if (how == DRAW_COPY || how == DRAW_FULL_COPY) {
        if (how == DRAW_FULL_COPY) unsqueeze(self, 1);
        r = self->lpVtbl->DrawIndexedPrimitiveUP(self, type, min, nv, prims, ib + start * isz, ifmt, copy,
                                                 stream0_stride);
        if (how == DRAW_FULL_COPY) unsqueeze(self, 0);
        restore_streams(c, self, 1);
    } else {
        if (how == DRAW_FULL_WIDTH_ORTHO) unsqueeze(self, 1);
        r = self->lpVtbl->DrawIndexedPrimitive(self, type, min, nv, start, prims);
        if (how == DRAW_FULL_WIDTH_ORTHO) unsqueeze(self, 0);
    }
    d3d8_trace(c, "Device8::DrawIndexedPrimitive", r);
    RETURN_STDCALL(6, (uint32_t)r);
}

void d3d8_DrawPrimitiveUP(Ctx *c) {
    hud_trace("DPUP", ARG(1), ARG(2));
    if (skip_by_ret()) RETURN_STDCALL(5, D3D_OK);
    /* F9 menu "Box behind subtitles: Off": the translucent box and border behind subtitles and
     * menu prompts */
    if (proj_is_ortho && fx_get(FX_TEXT_BOX) && guest_called_from(box_rets, 2, 48)) RETURN_STDCALL(5, D3D_OK);
    if (shadow_gate(c, self_of(c))) RETURN_STDCALL(5, D3D_OK);   /* blob under a character: skipped */

    if (proj_is_ortho) d3d8_texture_mark_2d();   /* menus, HUD, text, loading screens */
    IDirect3DDevice8 *self = com_host(c, ARG(0));
    D3DPRIMITIVETYPE type = ARG(1);
    uint32_t prims = ARG(2), stride = ARG(4);
    const void *v = GP(3), *copy = NULL;
    int how = plan_draw(v, 0, prim_vertices(type, prims), stride, &copy);
    int full = how == DRAW_FULL_WIDTH_ORTHO || how == DRAW_FULL_COPY;
    if (full) unsqueeze(self, 1);
    HRESULT r = self->lpVtbl->DrawPrimitiveUP(self, type, prims, copy ? copy : v, stride);
    if (full) unsqueeze(self, 0);
    stream0 = 0;                            /* as D3D does */
    d3d8_trace(c, "Device8::DrawPrimitiveUP", r);
    RETURN_STDCALL(5, (uint32_t)r);
}

void d3d8_DrawIndexedPrimitiveUP(Ctx *c) {
    hud_trace("DIPUP", ARG(1), ARG(4));
    if (skip_by_ret()) RETURN_STDCALL(9, D3D_OK);
    if (shadow_gate(c, self_of(c))) RETURN_STDCALL(9, D3D_OK);   /* blob under a character: skipped */

    if (proj_is_ortho) d3d8_texture_mark_2d();   /* menus, HUD, text, loading screens */
    /* this, type, minIndex, numVertices, primCount, indices, indexFormat, vertices, stride */
    IDirect3DDevice8 *self = com_host(c, ARG(0));
    D3DPRIMITIVETYPE type = ARG(1);
    uint32_t min = ARG(2), nv = ARG(3), prims = ARG(4), stride = ARG(8);
    const void *v = GP(7), *copy = NULL;
    int how = plan_draw(v, min, min + nv, stride, &copy);
    int full = how == DRAW_FULL_WIDTH_ORTHO || how == DRAW_FULL_COPY;
    if (full) unsqueeze(self, 1);
    HRESULT r = self->lpVtbl->DrawIndexedPrimitiveUP(self, type, min, nv, prims, GP(5), ARG(6),
                                                     copy ? copy : v, stride);
    if (full) unsqueeze(self, 0);
    stream0 = 0;
    cur_ib = 0;
    d3d8_trace(c, "Device8::DrawIndexedPrimitiveUP", r);
    RETURN_STDCALL(9, (uint32_t)r);
}

/* ---------------------------------------------------------------- filtering */

void d3d8_SetTextureStageState(Ctx *c) {
    static int aniso = -1;
    if (aniso < 0) aniso = d3d8_graphics_setting("anisotropy", "RECOMP_ANISOTROPY", 16);
    IDirect3DDevice8 *self = com_host(c, ARG(0));
    DWORD stage = ARG(1), value = ARG(3);
    D3DTEXTURESTAGESTATETYPE type = (D3DTEXTURESTAGESTATETYPE)ARG(2);
    HRESULT r;
    if (type == D3DTSS_MIPFILTER && value == D3DTEXF_NONE && d3d8_hd_textures_on()) {
        r = self->lpVtbl->SetTextureStageState(self, stage, type, D3DTEXF_LINEAR);   /* HD textures have mips */
    } else if (aniso > 1 && type == D3DTSS_MINFILTER && value == D3DTEXF_LINEAR) {
        self->lpVtbl->SetTextureStageState(self, stage, D3DTSS_MAXANISOTROPY, (DWORD)aniso);
        r = self->lpVtbl->SetTextureStageState(self, stage, type, D3DTEXF_ANISOTROPIC);
    } else if (aniso > 1 && type == D3DTSS_MAXANISOTROPY) {
        r = D3D_OK;                                 /* keep ours */
    } else {
        r = self->lpVtbl->SetTextureStageState(self, stage, type, value);
    }
    d3d8_trace(c, "Device8::SetTextureStageState", r);
    RETURN_STDCALL(4, (uint32_t)r);
}

/* The game's textures have no mip levels, so it never asks for mip filtering; HD replacements
 * come with mips and would shimmer in the distance without it. Trilinear on a one-level texture
 * is the same as no mip filter, so this is safe for every stage. */
void d3d8_device_defaults(IDirect3DDevice8 *dev) {
    if (!d3d8_hd_textures_on()) return;
    for (DWORD s = 0; s < 8; s++) dev->lpVtbl->SetTextureStageState(dev, s, D3DTSS_MIPFILTER, D3DTEXF_LINEAR);
}
