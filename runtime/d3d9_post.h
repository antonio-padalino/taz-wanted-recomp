/* Post-processing on the Direct3D 9 device under DXVK's d3d8.dll (d3d9_post.c). Plain C types
 * only: d3d8.h and d3d9.h cannot be included in the same file. */
#pragma once

typedef struct {
    float z33, z43;         /* the scene's perspective projection _33 and _43, to linearise depth */
    float strength;         /* 0..1: how dark the lines are */
    float width;            /* sample offset in pixels at 1080 lines (scaled with the resolution) */
    float ramp0, ramp1;     /* relative depth Laplacian where lines start and reach full strength */
    int ink;                /* draw the ink lines */
    float shadow;           /* 0..1: darkness of character shadows (0 = off) */
    float view[16], proj[16];   /* the frame's 3D camera (row-major, row vectors) */
} InkParams;

void post_hook_d3d8(void *d3d8_module);   /* before Direct3DCreate8: keep shader model 3 */
int post_attach(void *d3d8_device);    /* find the D3D9 device; 0 if unavailable */
void post_release(void);               /* before Reset: free the D3DPOOL_DEFAULT resources */
void post_ink(const InkParams *p);     /* shadows and ink outlines over what has been drawn so far */
void post_record_caster(unsigned type, unsigned start, unsigned prims);   /* after a vertex-shader draw */
int post_ready(void);                                 /* the post pass works (shaders built, device found) */
void post_end_frame(void);             /* at Present: forget this frame's recorded casters */

/* character shadows (d3d9_shadows.c; device and texture pointers are IDirect3D*9) */
void shadow_record(void *dev, unsigned type, unsigned start, unsigned prims);
void *shadow_render(void *dev, const float *view, const float *proj, float *cam_to_light);
void shadow_end_frame(void);
void shadow_release(void);

/* visual effects and the in-game effects menu (d3d9_fx.c) */
enum {
    FX_FXAA, FX_ATOC, FX_INK, FX_SHADOWS, FX_RIM, FX_AO, FX_BLOOM, FX_HAZE,
    FX_GRADE, FX_SHARPEN, FX_VIGNETTE, FX_DOF, FX_GRAIN, FX_CA, FX_CRT, FX_PIXEL,
    FX_VISUAL_COUNT,                   /* the presets cover the items above */
    FX_CAM_DIST = FX_VISUAL_COUNT, FX_CAM_FOV, FX_CAM_AUTO, FX_CAM_INVERT, FX_CAM_PITCH, FX_TEXT_SIZE, FX_TEXT_BOX, FX_MENU_SPEED, FX_FLUID, FX_COUNT
};
float fx_cam_distance(void);          /* camera distance multiplier */
float fx_cam_fov(void);               /* field-of-view multiplier */
float fx_text_scale(void);            /* menu / subtitle text size multiplier */
float fx_menu_speed(void);            /* menu animation speed (menu_timer.c) */
int fx_get(int effect);                /* current level (0 = off); ink and shadows included */
int fx_scene_active(void);             /* any effect that needs the pass before the 2D layer */
int fx_menu_keys(unsigned char *keys); /* keyboard state (256 bytes): F9 menu; 1 = hidden from the game */
int fx_menu_pad(unsigned short xinput_buttons);   /* the same for a pad (both sticks pressed) */
int fx_menu_open(void);
void post_present(void);               /* at Present: CRT filter and the menu */
