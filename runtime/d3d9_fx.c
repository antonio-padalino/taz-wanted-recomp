/* Post-processing effects and the in-game effects menu (F9, or both sticks pressed on a pad).
 *
 * Runs on the same D3D9 device as the ink pass (d3d9_post.c), after the ink / shadow composite
 * and before the 2D layer, so menus and HUD stay crisp:
 *   scene   - the composite resolved into a texture (StretchRect)
 *   ao      - screen-space ambient occlusion from the depth buffer, half resolution
 *   blur    - quarter-resolution blurred copy of the scene (bloom and depth of field)
 *   final   - FXAA, chromatic aberration, sharpening, AO, haze, depth of field, bloom, colour
 *             grading, vignette, grain, pixelate + dither, written back to the back buffer
 *   rim     - additive rim light on character pixels (stencil 1, see d3d8_enhance.c)
 * At Present: CRT scanlines (over everything, HUD included), then the menu.
 * Alpha-to-coverage is the D3D9 "ATOC" render-state hack (D3DRS_ADAPTIVETESS_Y), which DXVK
 * implements: alpha-tested textures (fences, foliage) get MSAA-smoothed edges.
 *
 * Settings: [effects] in settings.ini (levels per effect); ink and shadows live in [graphics]. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#include <d3d9.h>

#include "d3d9_fx.h"

void logf_(const char *fmt, ...);
int setting_int(const char *section, const char *key, int def);
void setting_write_int(const char *section, const char *key, int v);

/* ------------------------------------------------------------------ settings */

typedef struct { const char *name, *section, *key; int def, nlevels; const char *const *levels; const char *group; } FxItem;

static const char *const ONOFF[] = {"Off", "On"};
static const char *const STRENGTH[] = {"Off", "Low", "Medium", "High"};
static const char *const PIXEL[] = {"Off", "480 lines", "360 lines", "240 lines"};
static const char *const AO_LEVELS[] = {"Off", "Soft", "Strong", "Cartoon"};
static const char *const DIST[] = {"Closer", "Default", "Far", "Farther"};
static const char *const FOV[] = {"Default", "+10%", "+20%", "+30%"};
static const char *const AUTO[] = {"On", "Off"};
static const char *const TEXT[] = {"Default", "Smaller", "Small"};
static const char *const BOX[] = {"On", "Off"};
static const char *const MENU_SPEED[] = {"Original", "Fast", "Faster"};
static const char *const PITCH[] = {"Normal", "Inverted", "Off"};

static const FxItem ITEMS[FX_COUNT] = {
    [FX_FXAA] = {"FXAA (post anti-aliasing)", "effects", "fxaa", 1, 2, ONOFF, "Anti-aliasing"},
    [FX_ATOC] = {"Alpha-to-coverage (smooth cut-outs)", "effects", "atoc", 1, 2, ONOFF, NULL},
    [FX_INK] = {"Ink outlines", "graphics", "ink", 1, 2, ONOFF, "Cartoon"},
    [FX_SHADOWS] = {"Character shadows", "graphics", "shadows", 1, 2, ONOFF, NULL},
    [FX_RIM] = {"Rim light on characters", "effects", "rim", 0, 4, STRENGTH, NULL},
    [FX_AO] = {"Ambient occlusion", "effects", "ao", 0, 4, AO_LEVELS, "Light"},
    [FX_BLOOM] = {"Bloom", "effects", "bloom", 0, 4, STRENGTH, NULL},
    [FX_HAZE] = {"Distance haze", "effects", "haze", 0, 4, STRENGTH, NULL},
    [FX_GRADE] = {"Vivid colours", "effects", "grade", 0, 4, STRENGTH, "Colour & lens"},
    [FX_SHARPEN] = {"Sharpen", "effects", "sharpen", 0, 4, STRENGTH, NULL},
    [FX_VIGNETTE] = {"Vignette", "effects", "vignette", 0, 4, STRENGTH, NULL},
    [FX_DOF] = {"Depth of field (far blur)", "effects", "dof", 0, 4, STRENGTH, NULL},
    [FX_GRAIN] = {"Film grain", "effects", "grain", 0, 4, STRENGTH, "Retro"},
    [FX_CA] = {"Chromatic aberration", "effects", "ca", 0, 4, STRENGTH, NULL},
    [FX_CRT] = {"CRT scanlines", "effects", "crt", 0, 4, STRENGTH, NULL},
    [FX_PIXEL] = {"Pixelate + dither", "effects", "pixel", 0, 4, PIXEL, NULL},
    [FX_CAM_DIST] = {"Camera distance", "game", "camera_distance", 1, 4, DIST, "Camera"},
    [FX_CAM_FOV] = {"Field of view", "game", "camera_fov", 0, 4, FOV, NULL},
    [FX_CAM_AUTO] = {"Camera follows Taz around", "game", "camera_auto", 0, 2, AUTO, NULL},
    [FX_CAM_INVERT] = {"Invert camera stick", "game", "camera_invert", 1, 2, ONOFF, NULL},
    [FX_CAM_PITCH] = {"Look up / down (right stick, PgUp / PgDn)", "game", "camera_pitch", 0, 3, PITCH, NULL},
    [FX_TEXT_SIZE] = {"Text size", "game", "text_size", 0, 3, TEXT, "Interface"},
    [FX_TEXT_BOX] = {"Box behind subtitles", "game", "text_box", 0, 2, BOX, NULL},
    [FX_MENU_SPEED] = {"Menu speed", "game", "menu_speed", 2, 3, MENU_SPEED, NULL},
    [FX_FLUID] = {"Fluid controls (skip stop animations)", "game", "fluid_controls", 1, 2, ONOFF, "Controls"},
};

static int level[FX_COUNT];
static int loaded;

/* presets: Original (as shipped), Clean (anti-aliasing and the cartoon look), Modern, Retro */
#define NPRESETS 4
static const char *const PRESET_NAMES[NPRESETS + 1] = {"Original", "Clean", "Modern", "Retro", "Custom"};
static const int PRESETS[NPRESETS][FX_VISUAL_COUNT] = {
    /*          fxaa atoc ink sh rim ao bl hz gr sh vg df gn ca crt px */
    [0] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    [1] = {1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    [2] = {1, 1, 1, 1, 1, 2, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0},
    [3] = {0, 1, 1, 1, 0, 1, 1, 0, 1, 0, 2, 0, 2, 1, 2, 2},
};
_Static_assert(FX_VISUAL_COUNT == 16, "update the presets");

static void load(void) {
    if (loaded) return;
    loaded = 1;
    for (int i = 0; i < FX_COUNT; i++) {
        int v = setting_int(ITEMS[i].section, ITEMS[i].key, ITEMS[i].def);
        level[i] = v < 0 ? 0 : v >= ITEMS[i].nlevels ? ITEMS[i].nlevels - 1 : v;
    }
    const char *e = getenv("RECOMP_FX");             /* "key=level,...": tests */
    while (e && *e) {
        char key[32];
        int n = 0, v = 0;
        while (*e && *e != '=' && n < 31) key[n++] = *e++;
        key[n] = 0;
        if (*e == '=') v = (int)strtol(e + 1, (char **)&e, 10);
        if (*e == ',') e++;
        for (int i = 0; i < FX_COUNT; i++)
            if (!strcmp(key, ITEMS[i].key)) level[i] = v;
        if (!strcmp(key, "preset") && v >= 0 && v < NPRESETS) memcpy(level, PRESETS[v], sizeof PRESETS[v]);
    }
    if (getenv("RECOMP_INK")) level[FX_INK] = atoi(getenv("RECOMP_INK")) != 0;
    if (getenv("RECOMP_SHADOWS")) level[FX_SHADOWS] = atoi(getenv("RECOMP_SHADOWS")) != 0;
}

static void save(void) {
    for (int i = 0; i < FX_COUNT; i++) setting_write_int(ITEMS[i].section, ITEMS[i].key, level[i]);
}

int fx_get(int i) {
    load();
    return level[i];
}

static const float DIST_K[] = {0.75f, 1.0f, 1.3f, 1.6f}, FOV_K[] = {1.0f, 1.1f, 1.2f, 1.3f},
                   TEXT_K[] = {1.0f, 0.85f, 0.72f};
float fx_cam_distance(void) { load(); return DIST_K[level[FX_CAM_DIST]]; }
float fx_cam_fov(void) { load(); return FOV_K[level[FX_CAM_FOV]]; }
float fx_text_scale(void) { load(); return TEXT_K[level[FX_TEXT_SIZE]]; }
float fx_menu_speed(void) {
    static const float K[3] = {1.0f, 2.0f, 3.0f};
    load();
    return K[level[FX_MENU_SPEED]];
}

int fx_scene_active(void) {
    load();
    for (int i = 0; i < FX_VISUAL_COUNT; i++)
        if (level[i] && i != FX_ATOC && i != FX_INK && i != FX_SHADOWS && i != FX_CRT) return 1;
    return 0;
}

/* ------------------------------------------------------------------ shaders */

static const char PS_AO[] =
    "sampler2D depth_tex : register(s0);\n"
    "float4 px : register(c0);   // 1/w, 1/h (full res), strength, radius (world units)\n"
    "float4 pz : register(c1);   // _33, _43, _11, _22\n"
    "float4 tp : register(c2);   // 1/(w/2), 1/(h/2)\n"
    "float d(float2 uv) { return tex2Dlod(depth_tex, float4(uv, 0, 0)).r; }\n"
    "float3 P(float2 uv, float dd) {\n"
    "    float z = pz.y / (dd - pz.x);\n"
    "    return float3((uv.x * 2 - 1) * z / pz.z, (1 - uv.y * 2) * z / pz.w, z);\n"
    "}\n"
    "float4 main(float2 vpos : VPOS) : COLOR {\n"
    "    float2 uv = (vpos + 0.5) * tp.xy;\n"
    "    float dc = d(uv);\n"
    "    if (dc >= 1) return 1;\n"
    "    float3 p = P(uv, dc);\n"
    "    float2 dx = float2(3 * px.x, 0), dy = float2(0, 3 * px.y);   // 3 px: steadier than 24-bit depth steps\n"
    "    float3 pr = P(uv + dx, d(uv + dx)) - p, pl = p - P(uv - dx, d(uv - dx));\n"
    "    float3 pd = P(uv + dy, d(uv + dy)) - p, pu = p - P(uv - dy, d(uv - dy));\n"
    "    float3 ex = abs(pr.z) < abs(pl.z) ? pr : pl, ey = abs(pd.z) < abs(pu.z) ? pd : pu;\n"
    "    float3 n = normalize(cross(ex, ey));\n"
    "    if (dot(n, p) > 0) n = -n;\n"
    "    float R = max(px.w, 0.12 * p.z);                // grows with distance, past the precision cut below\n"
    "    float2 r = float2(R * pz.z / p.z * 0.5, R * pz.w / p.z * 0.5);\n"
    "    r = min(r, 0.08);\n"
    "    // rotation from a 4x4 Bayer pattern: the 4x4 blur that follows cancels it exactly (the\n"
    "    // interleaved-gradient noise used before left diagonal hatching)\n"
    "    float2 q = fmod(vpos, 4), qa = fmod(q, 2), qc = floor(q / 2);\n"
    "    float noise = (4 * (2 * qa.x + 3 * qa.y - 4 * qa.x * qa.y) + (2 * qc.x + 3 * qc.y - 4 * qc.x * qc.y) + 0.5) / 16.0;\n"
    "    float occ = 0;\n"
    "    for (int i = 0; i < 12; i++) {\n"
    "        float a = (i + 0.5) / 12.0, ang = a * 15.708 + noise * 6.2832;\n"
    "        float2 o = float2(cos(ang), sin(ang)) * a * r;\n"
    "        float ds = d(uv + o);\n"
    "        if (ds >= 1) continue;\n"
    "        float3 v = P(uv + o, ds) - p;\n"
    "        float vv = dot(v, v);\n"
    "        if (vv < 0.0016 * p.z * p.z) continue;     // depth-precision steps on flat ground\n"
    "        occ += saturate(dot(v, n) * rsqrt(vv + 1) - 0.35) * 1.5 * saturate(1 - vv / (R * R * 1.5));\n"
    "    }\n"
    "    return saturate(1 - occ / 12.0 * 3.0);            // raw occlusion; strength applied at the end\n"
    "}\n";

/* edge-preserving 4-pixel box blur at half resolution (run horizontally, then vertically):
 * removes the 4x4 sampling pattern without bleeding across depth edges */
static const char PS_AOBLUR[] =
    "sampler2D ao_tex : register(s0);\n"
    "sampler2D depth_tex : register(s1);\n"
    "float4 st : register(c0);   // step (uv, half res), 1/(w/2), 1/(h/2)\n"
    "float4 pz : register(c1);   // _33, _43\n"
    "float Z(float2 uv) { float d = tex2Dlod(depth_tex, float4(uv, 0, 0)).r; return d >= 1 ? 1e6 : pz.y / (d - pz.x); }\n"
    "float4 main(float2 vpos : VPOS) : COLOR {\n"
    "    float2 uv = (vpos + 0.5) * st.zw;\n"
    "    float z = Z(uv), sum = 0, wsum = 0;\n"
    "    for (int i = -4; i < 4; i++) {\n"
    "        float2 t = uv + st.xy * i;\n"
    "        float w = saturate(1 - abs(Z(t) - z) / (0.04 * z));\n"
    "        sum += tex2Dlod(ao_tex, float4(t, 0, 0)).r * w;\n"
    "        wsum += w;\n"
    "    }\n"
    "    return (sum / max(wsum, 1e-4)).xxxx;\n"
    "}\n";

static const char PS_DOWN[] =                        /* 4x4 box: 4 bilinear taps */
    "sampler2D src : register(s0);\n"
    "float4 px : register(c0);   // 1/w, 1/h of the source, 1/w, 1/h of the target\n"
    "float4 main(float2 vpos : VPOS) : COLOR {\n"
    "    float2 uv = (vpos + 0.5) * px.zw;\n"
    "    float4 c = tex2Dlod(src, float4(uv + float2(-px.x, -px.y), 0, 0)) + tex2Dlod(src, float4(uv + float2(px.x, -px.y), 0, 0))\n"
    "             + tex2Dlod(src, float4(uv + float2(-px.x, px.y), 0, 0)) + tex2Dlod(src, float4(uv + float2(px.x, px.y), 0, 0));\n"
    "    return c * 0.25;\n"
    "}\n";

static const char PS_BLUR[] =                        /* 9-tap Gaussian in 5 bilinear taps */
    "sampler2D src : register(s0);\n"
    "float4 px : register(c0);   // step (uv), 1/w, 1/h of the target\n"
    "float4 main(float2 vpos : VPOS) : COLOR {\n"
    "    float2 uv = (vpos + 0.5) * px.zw;\n"
    "    float4 c = tex2Dlod(src, float4(uv, 0, 0)) * 0.2270270;\n"
    "    c += (tex2Dlod(src, float4(uv + px.xy * 1.3846, 0, 0)) + tex2Dlod(src, float4(uv - px.xy * 1.3846, 0, 0))) * 0.3162162;\n"
    "    c += (tex2Dlod(src, float4(uv + px.xy * 3.2308, 0, 0)) + tex2Dlod(src, float4(uv - px.xy * 3.2308, 0, 0))) * 0.0702703;\n"
    "    return c;\n"
    "}\n";

static const char PS_FINAL[] =
    "sampler2D scene : register(s0);   // linear\n"
    "sampler2D depth_tex : register(s1); // point\n"
    "sampler2D ao_tex : register(s2);  // linear, half res\n"
    "sampler2D blur_tex : register(s3); // linear, quarter res\n"
    "float4 px : register(c0);   // 1/w, 1/h, time, aspect\n"
    "float4 pz : register(c1);   // _33, _43, _11, _22\n"
    "float4 k0 : register(c2);   // fxaa, sharpen, ao, bloom\n"
    "float4 k1 : register(c3);   // dof, haze, grade, vignette\n"
    "float4 k2 : register(c4);   // ca, grain, pixel lines, 0\n"
    "float4 hz : register(c5);   // haze colour\n"
    "float3 S(float2 uv) { return tex2Dlod(scene, float4(uv, 0, 0)).rgb; }\n"
    "float L(float3 c) { return dot(c, float3(0.299, 0.587, 0.114)); }\n"
    "float3 fxaa(float2 uv) {\n"
    "    float2 p = px.xy;\n"
    "    float3 nw = S(uv + float2(-1, -1) * p), ne = S(uv + float2(1, -1) * p);\n"
    "    float3 sw = S(uv + float2(-1, 1) * p), se = S(uv + float2(1, 1) * p), m = S(uv);\n"
    "    float lnw = L(nw), lne = L(ne), lsw = L(sw), lse = L(se), lm = L(m);\n"
    "    float lmin = min(lm, min(min(lnw, lne), min(lsw, lse)));\n"
    "    float lmax = max(lm, max(max(lnw, lne), max(lsw, lse)));\n"
    "    if (lmax - lmin < max(0.0312, lmax * 0.125)) return m;\n"
    "    float2 dir = float2(-((lnw + lne) - (lsw + lse)), (lnw + lsw) - (lne + lse));\n"
    "    float red = max((lnw + lne + lsw + lse) * 0.03125, 1.0 / 128.0);\n"
    "    float rcp = 1.0 / (min(abs(dir.x), abs(dir.y)) + red);\n"
    "    dir = clamp(dir * rcp, -8, 8) * p;\n"
    "    float3 a = 0.5 * (S(uv + dir * (1.0 / 3.0 - 0.5)) + S(uv + dir * (2.0 / 3.0 - 0.5)));\n"
    "    float3 b = a * 0.5 + 0.25 * (S(uv - dir * 0.5) + S(uv + dir * 0.5));\n"
    "    float lb = L(b);\n"
    "    return (lb < lmin || lb > lmax) ? a : b;\n"
    "}\n"
    "float4 main(float2 vpos : VPOS) : COLOR {\n"
    "    float2 uv = (vpos + 0.5) * px.xy;\n"
    "    float2 vres = float2(k2.z * px.w, k2.z), cell = 0;\n"
    "    if (k2.z > 0) { cell = floor(uv * vres); uv = (cell + 0.5) / vres; }\n"
    "    float3 col = (k0.x > 0 && k2.z == 0) ? fxaa(uv) : S(uv);\n"
    "    if (k2.x > 0) {\n"
    "        float2 o = (uv - 0.5) * k2.x * 0.008;\n"
    "        col.r = S(uv + o).r; col.b = S(uv - o).b;\n"
    "    }\n"
    "    if (k0.y > 0 && k2.z == 0) {                 // contrast-adaptive sharpening\n"
    "        float3 n = S(uv - float2(0, px.y)), s = S(uv + float2(0, px.y));\n"
    "        float3 e = S(uv + float2(px.x, 0)), w = S(uv - float2(px.x, 0));\n"
    "        float3 mn = min(col, min(min(n, s), min(e, w))), mx = max(col, max(max(n, s), max(e, w)));\n"
    "        float3 amp = sqrt(saturate(min(mn, 1 - mx) / max(mx, 1e-4)));\n"
    "        col = saturate(col + (col - 0.25 * (n + s + e + w)) * amp * k0.y);\n"
    "    }\n"
    "    float dd = tex2Dlod(depth_tex, float4(uv, 0, 0)).r;\n"
    "    float z = dd < 1 ? pz.y / (dd - pz.x) : 1e6;\n"
    "    if (k0.z > 0 && dd < 1) {\n"
    "        float occ = 1 - tex2Dlod(ao_tex, float4(uv, 0, 0)).r;\n"
    "        if (hz.w > 0) {                          // cartoon: one flat, cool contact shade, crisp edge\n"
    "            float t = smoothstep(0.30, 0.36, occ);\n"
    "            col *= lerp(1, float3(0.72, 0.70, 0.82), t);\n"
    "        } else col *= 1 - k0.z * occ;\n"
    "    }\n"
    "    if (k2.w == 1) return float4(tex2Dlod(ao_tex, float4(uv, 0, 0)).rrr, 1);   // debug: AO\n"
    "    if (k1.y > 0 && dd < 1) col = lerp(col, hz.rgb, k1.y * (1 - exp(-max(z - 3000, 0) / 40000)));\n"
    "    float3 bl = tex2Dlod(blur_tex, float4(uv, 0, 0)).rgb;\n"
    "    if (k1.x > 0) col = lerp(col, bl, k1.x * smoothstep(4000, 20000, z));\n"
    "    if (k0.w > 0) col += k0.w * max(bl - 0.6, 0) * 2.0;\n"
    "    if (k1.z > 0) {                              // vibrance, gentle S-curve, a touch of warmth\n"
    "        float l = L(col), sat = max(col.r, max(col.g, col.b)) - min(col.r, min(col.g, col.b));\n"
    "        col = lerp(l.xxx, col, 1 + k1.z * 0.9 * (1 - sat));\n"
    "        col = lerp(col, smoothstep(0, 1, saturate(col)), k1.z * 0.6);\n"
    "        col *= float3(1 + 0.04 * k1.z, 1, 1 - 0.04 * k1.z);\n"
    "    }\n"
    "    if (k1.w > 0) {\n"
    "        float2 c = (uv - 0.5) * float2(1, 0.8);\n"
    "        col *= 1 - k1.w * saturate(pow(dot(c, c) * 2.6, 1.6));\n"
    "    }\n"
    "    if (k2.y > 0) {\n"
    "        float n = frac(sin(dot(vpos + px.z * 37.0, float2(12.9898, 78.233))) * 43758.5453) - 0.5;\n"
    "        col += n * k2.y * 0.09 * (0.4 + 0.6 * L(col));\n"
    "    }\n"
    "    if (k2.z > 0) {                              // 4x4 Bayer dither to 5 bits per channel\n"
    "        float2 q = fmod(cell, 4), a = fmod(q, 2), c = floor(q / 2);\n"
    "        float b2a = 2 * a.x + 3 * a.y - 4 * a.x * a.y, b2c = 2 * c.x + 3 * c.y - 4 * c.x * c.y;\n"
    "        float b = (4 * b2a + b2c + 0.5) / 16.0 - 0.5;\n"
    "        col = floor(saturate(col) * 31 + 0.5 + b) / 31;\n"
    "    }\n"
    "    return float4(saturate(col), 1);\n"
    "}\n";

static const char PS_RIM[] =
    "sampler2D depth_tex : register(s0);\n"
    "float4 px : register(c0);   // 1/w, 1/h, strength\n"
    "float4 pz : register(c1);   // _33, _43, _11, _22\n"
    "float4 lv : register(c2);   // sun direction in view space (towards the sun)\n"
    "float d(float2 uv) { return tex2Dlod(depth_tex, float4(uv, 0, 0)).r; }\n"
    "float3 P(float2 uv, float dd) {\n"
    "    float z = pz.y / (dd - pz.x);\n"
    "    return float3((uv.x * 2 - 1) * z / pz.z, (1 - uv.y * 2) * z / pz.w, z);\n"
    "}\n"
    "// a silhouette rim: lit where the surface just beyond this pixel, towards the sun on screen,\n"
    "// is far behind (the character's outline on its sunny side)\n"
    "float4 main(float2 vpos : VPOS) : COLOR {\n"
    "    float2 uv = (vpos + 0.5) * px.xy;\n"
    "    float dc = d(uv);\n"
    "    if (dc >= 1) return 0;\n"
    "    float z = pz.y / (dc - pz.x);\n"
    "    float2 dir = normalize(float2(lv.x, -lv.y) + float2(0, -0.35));   // sun side, a little from above\n"
    "    float w = lv.w;                                // rim width in pixels\n"
    "    float rim = 0;\n"
    "    for (int i = 1; i <= 3; i++) {\n"
    "        float ds = d(uv + dir * px.xy * w * i / 3.0);\n"
    "        float zs = ds >= 1 ? 1e6 : pz.y / (ds - pz.x);\n"
    "        rim = max(rim, saturate((zs - z - 30) / 60) * (1.15 - i * 0.15));\n"
    "    }\n"
    "    return float4(float3(1.0, 0.95, 0.82) * rim * px.z, 0);\n"
    "}\n";

static const char PS_CRT[] =
    "sampler2D scene : register(s0);\n"
    "float4 px : register(c0);   // 1/w, 1/h, strength, scanline period (pixels)\n"
    "float4 main(float2 vpos : VPOS) : COLOR {\n"
    "    float2 uv = (vpos + 0.5) * px.xy;\n"
    "    float3 c = tex2Dlod(scene, float4(uv, 0, 0)).rgb;\n"
    "    float s = 0.5 + 0.5 * cos(6.2832 * (vpos.y + 0.5) / px.w);\n"
    "    float l = dot(c, float3(0.3, 0.6, 0.1));\n"
    "    float scan = lerp(1, lerp(0.45, 1.0, s) + l * 0.35 * (1 - s), px.z);\n"
    "    float m = fmod(vpos.x, 3);\n"
    "    float3 mask = m < 1 ? float3(1, 0.75, 0.75) : m < 2 ? float3(0.75, 1, 0.75) : float3(0.75, 0.75, 1);\n"
    "    c *= scan * lerp(1, mask, px.z * 0.8) * (1 + 0.25 * px.z);\n"
    "    return float4(saturate(c), 1);\n"
    "}\n";

static const char PS_MENU[] =
    "sampler2D menu : register(s0);\n"
    "float4 rc : register(c0);   // x, y, w, h (pixels)\n"
    "float4 main(float2 vpos : VPOS) : COLOR {\n"
    "    float2 uv = (vpos + 0.5 - rc.xy) / rc.zw;\n"
    "    clip(min(uv, 1 - uv));\n"
    "    float3 t = tex2Dlod(menu, float4(uv, 0, 0)).rgb;\n"
    "    float cov = max(t.r, max(t.g, t.b));\n"
    "    float4 panel = float4(0.04, 0.05, 0.10, 0.82);\n"
    "    return lerp(panel, float4(t / max(cov, 1e-3), 1), cov);\n"
    "}\n";

static IDirect3DPixelShader9 *ps_ao, *ps_aoblur, *ps_down, *ps_blur, *ps_final, *ps_rim, *ps_crt, *ps_menu;
static int shaders_failed;

static int ensure_shaders(IDirect3DDevice9 *dev) {
    if (ps_final || shaders_failed) return !shaders_failed;
    struct { const char *src; IDirect3DPixelShader9 **out; } list[] = {
        {PS_AO, &ps_ao}, {PS_AOBLUR, &ps_aoblur}, {PS_DOWN, &ps_down}, {PS_BLUR, &ps_blur}, {PS_FINAL, &ps_final},
        {PS_RIM, &ps_rim}, {PS_CRT, &ps_crt}, {PS_MENU, &ps_menu},
    };
    for (size_t i = 0; i < sizeof list / sizeof *list; i++) {
        *list[i].out = post_create_ps(list[i].src);
        if (!*list[i].out) {
            logf_("[fx] shader %u failed: effects off\n", (unsigned)i);
            shaders_failed = 1;
            return 0;
        }
    }
    logf_("[fx] effect shaders ready\n");
    return 1;
}

/* ------------------------------------------------------------------ targets */

static IDirect3DTexture9 *scene_tex, *ao_tex, *ao2_tex, *q1_tex, *q2_tex;
static UINT tw, th;
static D3DFORMAT tfmt;

void fx_release(void) {
    IDirect3DTexture9 **t[] = {&scene_tex, &ao_tex, &ao2_tex, &q1_tex, &q2_tex};
    for (size_t i = 0; i < 5; i++)
        if (*t[i]) { (*t[i])->lpVtbl->Release(*t[i]); *t[i] = NULL; }
    tw = th = 0;
}

static int ensure_targets(IDirect3DDevice9 *dev, UINT w, UINT h, D3DFORMAT fmt) {
    if (scene_tex && tw == w && th == h && tfmt == fmt) return 1;
    fx_release();
    HRESULT r = dev->lpVtbl->CreateTexture(dev, w, h, 1, D3DUSAGE_RENDERTARGET, fmt, D3DPOOL_DEFAULT, &scene_tex, NULL);
    if (SUCCEEDED(r)) r = dev->lpVtbl->CreateTexture(dev, (w + 1) / 2, (h + 1) / 2, 1, D3DUSAGE_RENDERTARGET,
                                                     D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &ao_tex, NULL);
    if (SUCCEEDED(r)) r = dev->lpVtbl->CreateTexture(dev, (w + 1) / 2, (h + 1) / 2, 1, D3DUSAGE_RENDERTARGET,
                                                     D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &ao2_tex, NULL);
    if (SUCCEEDED(r)) r = dev->lpVtbl->CreateTexture(dev, (w + 3) / 4, (h + 3) / 4, 1, D3DUSAGE_RENDERTARGET, fmt,
                                                     D3DPOOL_DEFAULT, &q1_tex, NULL);
    if (SUCCEEDED(r)) r = dev->lpVtbl->CreateTexture(dev, (w + 3) / 4, (h + 3) / 4, 1, D3DUSAGE_RENDERTARGET, fmt,
                                                     D3DPOOL_DEFAULT, &q2_tex, NULL);
    if (FAILED(r)) { logf_("[fx] render targets failed (%08lX)\n", r); fx_release(); return 0; }
    tw = w; th = h; tfmt = fmt;
    logf_("[fx] targets %ux%u\n", w, h);
    return 1;
}

static void sampler(IDirect3DDevice9 *dev, DWORD s, IDirect3DBaseTexture9 *t, int linear) {
    dev->lpVtbl->SetTexture(dev, s, t);
    DWORD f = linear ? D3DTEXF_LINEAR : D3DTEXF_POINT;
    dev->lpVtbl->SetSamplerState(dev, s, D3DSAMP_MINFILTER, f);
    dev->lpVtbl->SetSamplerState(dev, s, D3DSAMP_MAGFILTER, f);
    dev->lpVtbl->SetSamplerState(dev, s, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
    dev->lpVtbl->SetSamplerState(dev, s, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    dev->lpVtbl->SetSamplerState(dev, s, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    dev->lpVtbl->SetSamplerState(dev, s, D3DSAMP_SRGBTEXTURE, FALSE);
}

/* draw the full-screen triangle with ps into surface (viewport = its size) */
static void pass(IDirect3DDevice9 *dev, IDirect3DSurface9 *target, IDirect3DPixelShader9 *ps) {
    D3DSURFACE_DESC d;
    target->lpVtbl->GetDesc(target, &d);
    dev->lpVtbl->SetRenderTarget(dev, 0, target);
    D3DVIEWPORT9 vp = {0, 0, d.Width, d.Height, 0, 1};
    dev->lpVtbl->SetViewport(dev, &vp);
    dev->lpVtbl->SetPixelShader(dev, ps);
    post_draw_fullscreen();
}

static IDirect3DSurface9 *surf(IDirect3DTexture9 *t) {
    IDirect3DSurface9 *s = NULL;
    t->lpVtbl->GetSurfaceLevel(t, 0, &s);
    return s;
}

static const float AO_K[] = {0, 0.55f, 1.0f, 1.0f}, BLOOM_K[] = {0, 0.35f, 0.6f, 1.0f},
                   RIM_K[] = {0, 0.22f, 0.4f, 0.65f}, GRADE_K[] = {0, 0.3f, 0.55f, 0.85f},
                   SHARP_K[] = {0, 0.35f, 0.65f, 1.0f}, VIG_K[] = {0, 0.25f, 0.45f, 0.7f},
                   DOF_K[] = {0, 0.5f, 0.8f, 1.0f}, HAZE_K[] = {0, 0.25f, 0.45f, 0.7f},
                   GRAIN_K[] = {0, 0.4f, 0.7f, 1.0f}, CA_K[] = {0, 0.4f, 0.7f, 1.0f},
                   CRT_K[] = {0, 0.45f, 0.7f, 1.0f}, PIXEL_LINES[] = {0, 480, 360, 240};

/* After the ink / shadow composite, before the 2D layer. rt: the (multisampled) back buffer with
 * its depth-stencil still bound; depth: the scene's depth as a texture. States are restored by the
 * caller's state block. */
void fx_scene(IDirect3DDevice9 *dev, IDirect3DSurface9 *rt, IDirect3DSurface9 *ds, IDirect3DBaseTexture9 *depth,
              const InkParams *p) {
    load();
    if (!fx_scene_active() || !ensure_shaders(dev)) return;
    D3DSURFACE_DESC d;
    rt->lpVtbl->GetDesc(rt, &d);
    if (!ensure_targets(dev, d.Width, d.Height, d.Format)) return;
    float w = (float)d.Width, h = (float)d.Height;
    float pz[4] = {p->z33, p->z43, p->proj[0], p->proj[5]};
    IDirect3DSurface9 *s_scene = surf(scene_tex), *s_ao = surf(ao_tex), *s_q1 = surf(q1_tex), *s_q2 = surf(q2_tex);

    dev->lpVtbl->SetRenderState(dev, D3DRS_STENCILENABLE, FALSE);
    dev->lpVtbl->SetRenderState(dev, D3DRS_ALPHABLENDENABLE, FALSE);
    dev->lpVtbl->StretchRect(dev, rt, NULL, s_scene, NULL, D3DTEXF_NONE);

    if (level[FX_AO]) {
        sampler(dev, 0, depth, 0);
        float c[12] = {1 / w, 1 / h, AO_K[level[FX_AO]], 70.0f, pz[0], pz[1], pz[2], pz[3],
                       1.0f / ((d.Width + 1) / 2), 1.0f / ((d.Height + 1) / 2), 0, 0};
        dev->lpVtbl->SetPixelShaderConstantF(dev, 0, c, 3);
        pass(dev, s_ao, ps_ao);
        /* blur: ao -> ao2 (horizontal) -> ao (vertical) */
        float hw = (float)((d.Width + 1) / 2), hh = (float)((d.Height + 1) / 2);
        IDirect3DSurface9 *s_ao2 = surf(ao2_tex);
        sampler(dev, 1, depth, 0);
        float b1[8] = {1 / hw, 0, 1 / hw, 1 / hh, pz[0], pz[1], 0, 0};
        sampler(dev, 0, (IDirect3DBaseTexture9 *)ao_tex, 0);
        dev->lpVtbl->SetPixelShaderConstantF(dev, 0, b1, 2);
        pass(dev, s_ao2, ps_aoblur);
        float b2[8] = {0, 1 / hh, 1 / hw, 1 / hh, pz[0], pz[1], 0, 0};
        sampler(dev, 0, (IDirect3DBaseTexture9 *)ao2_tex, 0);
        dev->lpVtbl->SetPixelShaderConstantF(dev, 0, b2, 2);
        pass(dev, s_ao, ps_aoblur);
        s_ao2->lpVtbl->Release(s_ao2);
    }
    if (level[FX_BLOOM] || level[FX_DOF]) {
        float qw = (float)((d.Width + 3) / 4), qh = (float)((d.Height + 3) / 4);
        sampler(dev, 0, (IDirect3DBaseTexture9 *)scene_tex, 1);
        float c0[4] = {1 / w, 1 / h, 1 / qw, 1 / qh};
        dev->lpVtbl->SetPixelShaderConstantF(dev, 0, c0, 1);
        pass(dev, s_q1, ps_down);
        for (int it = 0; it < 2; it++) {          /* twice: a wide, soft glow */
            sampler(dev, 0, (IDirect3DBaseTexture9 *)q1_tex, 1);
            float ch[4] = {1.5f / qw, 0, 1 / qw, 1 / qh};
            dev->lpVtbl->SetPixelShaderConstantF(dev, 0, ch, 1);
            pass(dev, s_q2, ps_blur);
            sampler(dev, 0, (IDirect3DBaseTexture9 *)q2_tex, 1);
            float cv[4] = {0, 1.5f / qh, 1 / qw, 1 / qh};
            dev->lpVtbl->SetPixelShaderConstantF(dev, 0, cv, 1);
            pass(dev, s_q1, ps_blur);
        }
    }

    /* final: back into the back buffer */
    sampler(dev, 0, (IDirect3DBaseTexture9 *)scene_tex, 1);
    sampler(dev, 1, depth, 0);
    sampler(dev, 2, (IDirect3DBaseTexture9 *)ao_tex, 1);
    sampler(dev, 3, (IDirect3DBaseTexture9 *)q1_tex, 1);
    static float t;
    t += 1.0f;
    if (t > 1000) t = 0;
    float c[24] = {1 / w, 1 / h, t, w / h,
                   pz[0], pz[1], pz[2], pz[3],
                   level[FX_FXAA] ? 1.0f : 0.0f, SHARP_K[level[FX_SHARPEN]], AO_K[level[FX_AO]], BLOOM_K[level[FX_BLOOM]],
                   DOF_K[level[FX_DOF]], HAZE_K[level[FX_HAZE]], GRADE_K[level[FX_GRADE]], VIG_K[level[FX_VIGNETTE]],
                   CA_K[level[FX_CA]], GRAIN_K[level[FX_GRAIN]], PIXEL_LINES[level[FX_PIXEL]],
                   getenv("RECOMP_FX_DEBUG") ? (float)atoi(getenv("RECOMP_FX_DEBUG")) : 0.0f,
                   0.72f, 0.82f, 0.95f, level[FX_AO] == 3 ? 1.0f : 0.0f};   /* haze colour; w: cartoon AO */
    dev->lpVtbl->SetPixelShaderConstantF(dev, 0, c, 6);
    pass(dev, rt, ps_final);

    if (level[FX_RIM] && level[FX_SHADOWS]) {     /* characters only: the stencil they left (shadows on) */
        dev->lpVtbl->SetDepthStencilSurface(dev, ds);
        dev->lpVtbl->SetRenderState(dev, D3DRS_STENCILENABLE, TRUE);
        dev->lpVtbl->SetRenderState(dev, D3DRS_STENCILREF, 1);
        dev->lpVtbl->SetRenderState(dev, D3DRS_STENCILMASK, 0xFF);
        dev->lpVtbl->SetRenderState(dev, D3DRS_STENCILWRITEMASK, 0);
        dev->lpVtbl->SetRenderState(dev, D3DRS_STENCILFUNC, D3DCMP_EQUAL);
        dev->lpVtbl->SetRenderState(dev, D3DRS_ALPHABLENDENABLE, TRUE);
        dev->lpVtbl->SetRenderState(dev, D3DRS_SRCBLEND, D3DBLEND_ONE);
        dev->lpVtbl->SetRenderState(dev, D3DRS_DESTBLEND, D3DBLEND_ONE);
        dev->lpVtbl->SetRenderState(dev, D3DRS_BLENDOP, D3DBLENDOP_ADD);
        sampler(dev, 0, depth, 0);
        /* sun direction (towards the sun) in view space: -SUN through the view rotation */
        static const float sun[3] = {-0.35f, 1.0f, -0.25f};
        float lv[3];
        for (int i = 0; i < 3; i++) lv[i] = sun[0] * p->view[0 * 4 + i] + sun[1] * p->view[1 * 4 + i] + sun[2] * p->view[2 * 4 + i];
        float n = sqrtf(lv[0] * lv[0] + lv[1] * lv[1] + lv[2] * lv[2]);
        float cr[12] = {1 / w, 1 / h, RIM_K[level[FX_RIM]], 0, pz[0], pz[1], pz[2], pz[3],
                        lv[0] / n, lv[1] / n, lv[2] / n, fmaxf(2.0f, 4.0f * h / 1080.0f)};
        dev->lpVtbl->SetPixelShaderConstantF(dev, 0, cr, 3);
        pass(dev, rt, ps_rim);
    }
    dev->lpVtbl->SetRenderTarget(dev, 0, rt);
    s_scene->lpVtbl->Release(s_scene);
    s_ao->lpVtbl->Release(s_ao);
    s_q1->lpVtbl->Release(s_q1);
    s_q2->lpVtbl->Release(s_q2);
}

/* ------------------------------------------------------------------ menu */

static int menu_open, cursor = -1;     /* cursor -1 = the preset row */
static int menu_dirty = 1;
static IDirect3DTexture9 *menu_tex;
#define MENU_W 560
#define ROW_H 26

static int preset_index(void) {
    for (int i = 0; i < NPRESETS; i++)
        if (!memcmp(level, PRESETS[i], sizeof PRESETS[i])) return i;
    return NPRESETS;
}

static int menu_rows(void) {
    int rows = 1;                       /* preset */
    for (int i = 0; i < FX_COUNT; i++) rows += 1 + (ITEMS[i].group != NULL);
    return rows;
}

static void menu_change(int dir) {
    if (cursor < 0) {
        int pi = preset_index();
        pi = pi == NPRESETS ? (dir > 0 ? 0 : NPRESETS - 1) : (pi + dir + NPRESETS) % NPRESETS;
        memcpy(level, PRESETS[pi], sizeof PRESETS[pi]);
    } else {
        int n = ITEMS[cursor].nlevels;
        level[cursor] = (level[cursor] + dir + n) % n;
    }
    menu_dirty = 1;
}

static void menu_nav(int up, int down, int left, int right, int toggle, int close) {
    if (close) { menu_open = 0; save(); return; }
    if (up) cursor = cursor <= -1 ? FX_COUNT - 1 : cursor - 1;
    if (down) cursor = cursor >= FX_COUNT - 1 ? -1 : cursor + 1;
    if (left) menu_change(-1);
    if (right || toggle) menu_change(1);
    if (up || down) menu_dirty = 1;
}

static void menu_toggle(void) {
    load();
    menu_open = !menu_open;
    menu_dirty = 1;
    if (!menu_open) save();
}

static uint8_t kprev[256], ksuppress[256];

int fx_menu_keys(uint8_t *k) {
    int before = menu_open;
#define EDGE(x) ((k[x] & 0x80) && !(kprev[x] & 0x80))
    if (EDGE(0x43)) menu_toggle();                  /* F9 */
    else if (menu_open)
        menu_nav(EDGE(0xC8), EDGE(0xD0), EDGE(0xCB), EDGE(0xCD), EDGE(0x1C) || EDGE(0x39), EDGE(0x01));
#undef EDGE
    memcpy(kprev, k, 256);
    if (menu_open || before) {
        for (int i = 0; i < 256; i++) ksuppress[i] = k[i] & 0x80;   /* held keys stay hidden after closing */
        memset(k, 0, 256);
        return 1;
    }
    for (int i = 0; i < 256; i++) {
        if (!(k[i] & 0x80)) ksuppress[i] = 0;
        if (ksuppress[i]) k[i] = 0;
    }
    return 0;
}

static WORD pprev, psuppress;

int fx_menu_pad(WORD b) {
    WORD edge = b & ~pprev;
    const WORD STICKS = 0x0040 | 0x0080;            /* XINPUT_GAMEPAD_LEFT_THUMB | RIGHT_THUMB */
    int was_open = menu_open;
    if ((b & STICKS) == STICKS && (edge & STICKS)) menu_toggle();
    else if (menu_open)
        menu_nav(edge & 0x0001, edge & 0x0002, edge & 0x0004, edge & 0x0008, edge & 0x1000, edge & 0x2000);
    pprev = b;
    if (menu_open || was_open) { psuppress = b; return 1; }
    psuppress &= b;
    return psuppress != 0;
}

int fx_menu_open(void) { return menu_open; }

static void menu_render_texture(IDirect3DDevice9 *dev) {
    int rows = menu_rows() + 3, H = rows * ROW_H + 16;
    if (!menu_tex && FAILED(dev->lpVtbl->CreateTexture(dev, MENU_W, H, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED,
                                                       &menu_tex, NULL)))
        return;
    BITMAPINFO bi = {{sizeof(BITMAPINFOHEADER), MENU_W, -H, 1, 32, BI_RGB}};
    void *bits = NULL;
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    HGDIOBJ old = SelectObject(dc, bmp);
    memset(bits, 0, (size_t)MENU_W * H * 4);
    HFONT f = CreateFontA(19, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, "Segoe UI");
    HFONT fb = CreateFontA(19, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, "Segoe UI");
    SelectObject(dc, f);
    SetBkMode(dc, TRANSPARENT);
    int y = 8;
    RECT r;
    SelectObject(dc, fb);
    SetTextColor(dc, RGB(255, 200, 40));
    TextOutA(dc, 16, y, "SETTINGS", 8);
    y += ROW_H + 4;
    for (int row = -1; row < FX_COUNT; row++) {
        if (row >= 0 && ITEMS[row].group) {
            SelectObject(dc, fb);
            SetTextColor(dc, RGB(130, 170, 255));
            TextOutA(dc, 16, y, ITEMS[row].group, (int)strlen(ITEMS[row].group));
            y += ROW_H;
        }
        int sel = row == cursor;
        SelectObject(dc, f);
        SetTextColor(dc, sel ? RGB(255, 230, 60) : RGB(235, 235, 235));
        const char *name = row < 0 ? "Preset" : ITEMS[row].name;
        const char *val = row < 0 ? PRESET_NAMES[preset_index()] : ITEMS[row].levels[level[row]];
        char line[96];
        snprintf(line, sizeof line, "%s%s", sel ? "> " : "   ", name);
        TextOutA(dc, 22, y, line, (int)strlen(line));
        char v[48];
        snprintf(v, sizeof v, sel ? "<  %s  >" : "%s", val);
        if (!sel && !strcmp(val, "Off")) SetTextColor(dc, RGB(140, 140, 150));
        SetRect(&r, 300, y, MENU_W - 16, y + ROW_H);
        DrawTextA(dc, v, -1, &r, DT_RIGHT | DT_SINGLELINE);
        y += ROW_H;
    }
    y += 6;
    SetTextColor(dc, RGB(160, 160, 175));
    const char *help = "Up/Down select   Left/Right change   F9 or L3+R3 close";
    TextOutA(dc, 16, y, help, (int)strlen(help));
    GdiFlush();
    D3DLOCKED_RECT lr;
    if (SUCCEEDED(menu_tex->lpVtbl->LockRect(menu_tex, 0, &lr, NULL, 0))) {
        for (int i = 0; i < H; i++) memcpy((uint8_t *)lr.pBits + i * lr.Pitch, (uint8_t *)bits + i * MENU_W * 4, MENU_W * 4);
        menu_tex->lpVtbl->UnlockRect(menu_tex, 0);
    }
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteObject(f);
    DeleteObject(fb);
    DeleteDC(dc);
    menu_dirty = 0;
}

/* ------------------------------------------------------------------ present */

static void alpha_to_coverage(IDirect3DDevice9 *dev) {
    static int last = -1;
    int on = level[FX_ATOC];
    if (on != last) {
        dev->lpVtbl->SetRenderState(dev, D3DRS_ADAPTIVETESS_Y, on ? (DWORD)MAKEFOURCC('A', 'T', 'O', 'C') : 0);
        last = on;
    }
}

/* At Present (after the 2D layer): CRT over the whole frame, then the menu. */
void fx_present(IDirect3DDevice9 *dev) {
    load();
    alpha_to_coverage(dev);
    if (!level[FX_CRT] && !menu_open) return;
    if (!ensure_shaders(dev)) return;
    IDirect3DSurface9 *bb = NULL;
    if (FAILED(dev->lpVtbl->GetBackBuffer(dev, 0, 0, D3DBACKBUFFER_TYPE_MONO, &bb))) return;
    D3DSURFACE_DESC d;
    bb->lpVtbl->GetDesc(bb, &d);
    IDirect3DStateBlock9 *sb = NULL;
    if (FAILED(dev->lpVtbl->CreateStateBlock(dev, D3DSBT_ALL, &sb))) { bb->lpVtbl->Release(bb); return; }
    IDirect3DSurface9 *old_rt = NULL;
    dev->lpVtbl->GetRenderTarget(dev, 0, &old_rt);
    int began = SUCCEEDED(dev->lpVtbl->BeginScene(dev));
    post_prepare_fullscreen();
    float w = (float)d.Width, h = (float)d.Height;
    if (level[FX_CRT] && ensure_targets(dev, d.Width, d.Height, d.Format)) {
        IDirect3DSurface9 *s = surf(scene_tex);
        dev->lpVtbl->StretchRect(dev, bb, NULL, s, NULL, D3DTEXF_NONE);
        s->lpVtbl->Release(s);
        sampler(dev, 0, (IDirect3DBaseTexture9 *)scene_tex, 0);
        float period = h / 270.0f < 2 ? 2 : roundf(h / 270.0f);
        float c[4] = {1 / w, 1 / h, CRT_K[level[FX_CRT]], period};
        dev->lpVtbl->SetPixelShaderConstantF(dev, 0, c, 1);
        pass(dev, bb, ps_crt);
    }
    if (menu_open) {
        if (menu_dirty || !menu_tex) menu_render_texture(dev);
        if (menu_tex) {
            D3DSURFACE_DESC md;
            menu_tex->lpVtbl->GetLevelDesc(menu_tex, 0, &md);
            float scale = h * 0.9f / md.Height;
            if (scale > h / 720.0f * 1.25f) scale = h / 720.0f * 1.25f;
            float c[4] = {w * 0.03f, h * 0.05f, md.Width * scale, md.Height * scale};
            dev->lpVtbl->SetPixelShaderConstantF(dev, 0, c, 1);
            sampler(dev, 0, (IDirect3DBaseTexture9 *)menu_tex, 1);
            dev->lpVtbl->SetRenderState(dev, D3DRS_ALPHABLENDENABLE, TRUE);
            dev->lpVtbl->SetRenderState(dev, D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
            dev->lpVtbl->SetRenderState(dev, D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
            dev->lpVtbl->SetRenderState(dev, D3DRS_BLENDOP, D3DBLENDOP_ADD);
            pass(dev, bb, ps_menu);
        }
    }
    if (began) dev->lpVtbl->EndScene(dev);
    sb->lpVtbl->Apply(sb);
    sb->lpVtbl->Release(sb);
    if (old_rt) { dev->lpVtbl->SetRenderTarget(dev, 0, old_rt); old_rt->lpVtbl->Release(old_rt); }
    bb->lpVtbl->Release(bb);
}
