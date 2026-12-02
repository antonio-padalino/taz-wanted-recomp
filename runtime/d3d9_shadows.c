/* Character shadows: the animated characters cast real, shaped shadows ([graphics] shadows = 1),
 * replacing the round blob the engine draws under them.
 *
 * The characters are the draws made with a vertex shader (skinning) - about a thousand small
 * pieces per frame. Each is recorded as it is drawn: the D3D9 vertex shader, declaration, vertex
 * buffer and its 96 shader constants. The bones (c0.., three registers each) give positions
 * relative to the character's origin, and c92..c95 hold (T * V * P) transposed, T being the
 * translation to that origin and V * P the camera. In the post pass, before the composite,
 * every piece is drawn again into a depth-only shadow map with c92..c95 replaced by
 * (T * V * P) * (V * P)^-1 * Lv * Lp = T * Lv * Lp: the same vertices, seen from the sun.
 * The composite then turns each screen pixel back into a world position (depth buffer and
 * inverse camera) and darkens it when the shadow map has something nearer the sun.
 *
 * The sun shines from a fixed direction; the shadow map (2048 x 2048) covers an orthographic box
 * fitted around the characters near the camera each frame, its centre snapped to whole texels so
 * the shadows do not shimmer as the box follows them.
 */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#include <d3d9.h>

#include "d3d9_post.h"

void logf_(const char *fmt, ...);
extern volatile uint32_t g_frame;

#define MAX_CASTERS 4096
#define WVP_REG 92
#define MAP_SIZE 2048
#define FOURCC_INTZ ((D3DFORMAT)MAKEFOURCC('I', 'N', 'T', 'Z'))
#define NEAR_CAMERA 3000.0f        /* characters farther than this from the camera cast no shadow */
#define BODY_MARGIN 220.0f         /* around the bones' origins: limbs, and room for the shadow */

static const float SUN[3] = {0.35f, -1.0f, 0.25f};   /* direction the light travels (y is up) */

typedef struct {
    IDirect3DVertexShader9 *vs;
    IDirect3DVertexDeclaration9 *decl;
    IDirect3DVertexBuffer9 *vb;
    UINT off, stride, start, prims;
    D3DPRIMITIVETYPE type;
    float c[96 * 4];
} Caster;

static Caster casters[MAX_CASTERS];
static int ncasters;
static IDirect3DTexture9 *map_tex, *dummy_tex;     /* INTZ depth (sampled later) + its colour target */

void shadow_record(void *device, unsigned type, unsigned start, unsigned prims) {
    IDirect3DDevice9 *dev = device;
    if (!dev || ncasters >= MAX_CASTERS) return;
    Caster *k = &casters[ncasters];
    memset(k, 0, offsetof(Caster, c));
    if (FAILED(dev->lpVtbl->GetVertexShader(dev, &k->vs)) || !k->vs) return;
    dev->lpVtbl->GetVertexDeclaration(dev, &k->decl);
    dev->lpVtbl->GetStreamSource(dev, 0, &k->vb, &k->off, &k->stride);
    if (!k->decl || !k->vb) {
        k->vs->lpVtbl->Release(k->vs);
        if (k->decl) k->decl->lpVtbl->Release(k->decl);
        if (k->vb) k->vb->lpVtbl->Release(k->vb);
        return;
    }
    dev->lpVtbl->GetVertexShaderConstantF(dev, 0, k->c, 96);
    k->type = (D3DPRIMITIVETYPE)type;
    k->start = start;
    k->prims = prims;
    ncasters++;
}

void shadow_end_frame(void) {
    for (int i = 0; i < ncasters; i++) {
        casters[i].vs->lpVtbl->Release(casters[i].vs);
        casters[i].decl->lpVtbl->Release(casters[i].decl);
        casters[i].vb->lpVtbl->Release(casters[i].vb);
    }
    ncasters = 0;
}

void shadow_release(void) {
    if (map_tex) map_tex->lpVtbl->Release(map_tex);
    if (dummy_tex) dummy_tex->lpVtbl->Release(dummy_tex);
    map_tex = dummy_tex = NULL;
}

/* ---------------------------------------------------------------- 4x4 maths (row vectors, row-major) */

static void mul4(float *o, const float *a, const float *b) {
    float t[16];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++)
            t[r * 4 + c] = a[r * 4] * b[c] + a[r * 4 + 1] * b[4 + c] + a[r * 4 + 2] * b[8 + c] + a[r * 4 + 3] * b[12 + c];
    memcpy(o, t, sizeof t);
}

static int inv4(float *o, const float *m) {
    double a[4][8];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 8; c++) a[r][c] = c < 4 ? m[r * 4 + c] : (c - 4 == r);
    for (int c = 0; c < 4; c++) {
        int p = c;
        for (int r = c + 1; r < 4; r++)
            if (fabs(a[r][c]) > fabs(a[p][c])) p = r;
        if (fabs(a[p][c]) < 1e-12) return 0;
        for (int k = 0; k < 8; k++) { double t = a[c][k]; a[c][k] = a[p][k]; a[p][k] = t; }
        double d = a[c][c];
        for (int k = 0; k < 8; k++) a[c][k] /= d;
        for (int r = 0; r < 4; r++)
            if (r != c) {
                double f = a[r][c];
                for (int k = 0; k < 8; k++) a[r][k] -= f * a[c][k];
            }
    }
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) o[r * 4 + c] = (float)a[r][c + 4];
    return 1;
}

static void caster_wvp(const Caster *k, float *m) {   /* c92..c95 hold the matrix transposed */
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) m[r * 4 + c] = k->c[(WVP_REG + c) * 4 + r];
}

/* ---------------------------------------------------------------- the shadow map */

static int ensure_map(IDirect3DDevice9 *dev) {
    if (map_tex) return 1;
    if (FAILED(dev->lpVtbl->CreateTexture(dev, MAP_SIZE, MAP_SIZE, 1, D3DUSAGE_DEPTHSTENCIL, FOURCC_INTZ,
                                          D3DPOOL_DEFAULT, &map_tex, NULL)) ||
        FAILED(dev->lpVtbl->CreateTexture(dev, MAP_SIZE, MAP_SIZE, 1, D3DUSAGE_RENDERTARGET, D3DFMT_R5G6B5,
                                          D3DPOOL_DEFAULT, &dummy_tex, NULL))) {
        logf_("[shadow] cannot create the shadow map: shadows off\n");
        shadow_release();
        return 0;
    }
    return 1;
}

/* Render the shadow map for this frame. On success fills cam_to_light (camera clip space ->
 * shadow map clip space) and returns the map texture; render target, depth buffer and the
 * states it sets are left changed (the caller restores them). */
void *shadow_render(void *device, const float *view, const float *proj, float *cam_to_light) {
    IDirect3DDevice9 *dev = device;
    if (!ncasters || !ensure_map(dev)) return NULL;
    float vp[16], vp_inv[16], view_inv[16];
    mul4(vp, view, proj);
    if (!inv4(vp_inv, vp) || !inv4(view_inv, view)) return NULL;
    const float *eye = view_inv + 12;

    /* box around the characters near the camera: their bones' origins in world space */
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    int used = 0;
    for (int i = 0; i < ncasters; i++) {
        float m[16], w[16];
        caster_wvp(&casters[i], m);
        mul4(w, m, vp_inv);                         /* = T: translation to the character's origin */
        const float *b = casters[i].c;
        float p[3] = {b[3] + w[12], b[7] + w[13], b[11] + w[14]};
        float dx = p[0] - eye[0], dy = p[1] - eye[1], dz = p[2] - eye[2];
        if (dx * dx + dy * dy + dz * dz > NEAR_CAMERA * NEAR_CAMERA) continue;
        for (int a = 0; a < 3; a++) {
            lo[a] = fminf(lo[a], p[a]);
            hi[a] = fmaxf(hi[a], p[a]);
        }
        used++;
    }
    if (!used) return NULL;

    /* light view: looking along SUN at the box centre */
    float z[3], x[3], y[3], len;
    len = sqrtf(SUN[0] * SUN[0] + SUN[1] * SUN[1] + SUN[2] * SUN[2]);
    for (int a = 0; a < 3; a++) z[a] = SUN[a] / len;
    x[0] = z[2]; x[1] = 0; x[2] = -z[0];              /* up (0,1,0) x z */
    len = sqrtf(x[0] * x[0] + x[2] * x[2]);
    x[0] /= len; x[2] /= len;
    y[0] = z[1] * x[2] - z[2] * x[1]; y[1] = z[2] * x[0] - z[0] * x[2]; y[2] = z[0] * x[1] - z[1] * x[0];
    float centre[3], radius = 0;
    for (int a = 0; a < 3; a++) {
        centre[a] = 0.5f * (lo[a] + hi[a]);
        radius += (hi[a] - lo[a]) * (hi[a] - lo[a]);
    }
    radius = 0.5f * sqrtf(radius) + BODY_MARGIN;
    /* snap the centre to whole texels in the light's x/y, against shimmering */
    float texel = 2.0f * radius / MAP_SIZE;
    float cx = centre[0] * x[0] + centre[1] * x[1] + centre[2] * x[2];
    float cy = centre[0] * y[0] + centre[1] * y[1] + centre[2] * y[2];
    float cz = centre[0] * z[0] + centre[1] * z[1] + centre[2] * z[2];
    cx = floorf(cx / texel) * texel;
    cy = floorf(cy / texel) * texel;
    float depth_range = 2.0f * radius + 4000.0f;   /* room behind the characters for the ground */
    float zn = cz - radius - 2000.0f;
    float lv[16] = {x[0], y[0], z[0], 0, x[1], y[1], z[1], 0, x[2], y[2], z[2], 0, -cx, -cy, -zn, 1};
    float lp[16] = {1.0f / radius, 0, 0, 0, 0, 1.0f / radius, 0, 0, 0, 0, 1.0f / depth_range, 0, 0, 0, 0, 1};
    float lvp[16], a_m[16];
    mul4(lvp, lv, lp);
    mul4(a_m, vp_inv, lvp);                         /* camera clip -> light clip; also re-aims c92 */
    memcpy(cam_to_light, a_m, sizeof a_m);

    /* draw the casters, depth only */
    IDirect3DSurface9 *ms = NULL, *ds = NULL;
    map_tex->lpVtbl->GetSurfaceLevel(map_tex, 0, &ms);
    dummy_tex->lpVtbl->GetSurfaceLevel(dummy_tex, 0, &ds);
    dev->lpVtbl->SetRenderTarget(dev, 0, ds);
    dev->lpVtbl->SetDepthStencilSurface(dev, ms);
    D3DVIEWPORT9 vpt = {0, 0, MAP_SIZE, MAP_SIZE, 0.0f, 1.0f};
    dev->lpVtbl->SetViewport(dev, &vpt);
    dev->lpVtbl->Clear(dev, 0, NULL, D3DCLEAR_ZBUFFER, 0, 1.0f, 0);
    static const DWORD rs[][2] = {
        {D3DRS_ZENABLE, TRUE}, {D3DRS_ZWRITEENABLE, TRUE}, {D3DRS_ZFUNC, D3DCMP_LESSEQUAL},
        {D3DRS_STENCILENABLE, FALSE}, {D3DRS_ALPHABLENDENABLE, FALSE}, {D3DRS_ALPHATESTENABLE, FALSE},
        {D3DRS_CULLMODE, D3DCULL_NONE}, {D3DRS_FOGENABLE, FALSE}, {D3DRS_SCISSORTESTENABLE, FALSE},
        {D3DRS_CLIPPLANEENABLE, 0}, {D3DRS_COLORWRITEENABLE, 0}, {D3DRS_FILLMODE, D3DFILL_SOLID},
        {D3DRS_DEPTHBIAS, 0}, {D3DRS_SLOPESCALEDEPTHBIAS, 0},
    };
    for (size_t i = 0; i < sizeof rs / sizeof *rs; i++) dev->lpVtbl->SetRenderState(dev, rs[i][0], rs[i][1]);
    dev->lpVtbl->SetPixelShader(dev, NULL);
    for (int i = 0; i < ncasters; i++) {
        Caster *k = &casters[i];
        float m[16], l[16], regs[16];
        caster_wvp(k, m);
        mul4(l, m, a_m);                            /* T * V * P * (V * P)^-1 * Lv * Lp */
        for (int r = 0; r < 4; r++)
            for (int c = 0; c < 4; c++) regs[r * 4 + c] = l[c * 4 + r];
        dev->lpVtbl->SetVertexShader(dev, k->vs);
        dev->lpVtbl->SetVertexDeclaration(dev, k->decl);
        dev->lpVtbl->SetStreamSource(dev, 0, k->vb, k->off, k->stride);
        dev->lpVtbl->SetVertexShaderConstantF(dev, 0, k->c, 96);
        dev->lpVtbl->SetVertexShaderConstantF(dev, WVP_REG, regs, 4);
        dev->lpVtbl->DrawPrimitive(dev, k->type, k->start, k->prims);
    }
    if (ms) ms->lpVtbl->Release(ms);
    if (ds) ds->lpVtbl->Release(ds);

    static int log_frame = -2;
    if (log_frame == -2) log_frame = getenv("RECOMP_SHADOW_LOG") ? atoi(getenv("RECOMP_SHADOW_LOG")) : -1;
    if (log_frame >= 0 && g_frame >= (uint32_t)log_frame) {
        logf_("[shadow] frame %u: %d casters (%d near), box centre %.0f %.0f %.0f radius %.0f\n", g_frame, ncasters,
              used, centre[0], centre[1], centre[2], radius);
        log_frame = -1;
    }
    return map_tex;
}
