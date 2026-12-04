/* Shared by the generated D3D8 thunks (d3d8_thunks.c) and the hand-written parts (d3d8.c). */
#pragma once

#include <d3d8.h>

#include "com.h"
#include "d3d8_gen.h"

/* Window handles as Direct3D sees them: on Linux, DXVK's SDL2 backend wants the SDL_Window
 * behind the runtime's window handle (runtime/linux/user32_host.c) */
#ifdef _WIN32
#define HOST_HWND(h) (h)
#define GUEST_HWND(h) (h)
#else
#define HOST_HWND(h) ((h) ? (HWND)hostwin_sdl_window(h) : NULL)
#define GUEST_HWND(h) ((h) ? hostwin_from_sdl(h) : NULL)
#endif

/* Call tracing: failures are always logged (first 200); RECOMP_D3D_TRACE=N logs every call
 * during the first N frames. Also counts draw calls for the per-frame summary. */
void d3d8_trace(Ctx *c, const char *method, HRESULT r);

/* per-buffer state: the guest shadow copy of a vertex/index buffer (d3d8.c) */
typedef struct {
    uint32_t shadow, size;
    uint8_t *host;              /* host pointer of the outstanding lock */
    uint32_t off, len, flags;
} BufState;

extern UINT d3d8_bb_width, d3d8_bb_height;          /* current back buffer size */
extern volatile uint32_t g_frame;                     /* frames presented so far */
extern uint32_t d3d8_hud_squeezed, d3d8_hud_full;     /* 2D draw counts for the frame summary */
int d3d8_graphics_setting(const char *key, const char *env, int def);   /* [graphics] in settings.ini */
void d3d8_end_scene_effects(void);    /* before Present: post effects not yet run this frame */
/* HD textures (d3d8_textures.c) */
void d3d8_texture_uploaded(IDirect3DTexture8 *tex);   /* after level 0 was written */
void d3d8_surface_uploaded(IDirect3DSurface8 *s);     /* after a surface was written: level 0 of a texture? */
int d3d8_hd_textures_on(void);                        /* replacements enabled and present */
void d3d8_texture_mark_2d(void);
int d3d8_blob_shadow_bound(void);                     /* stage 0 holds the engine's round shadow blob */                      /* the stage-0 texture is drawn as 2D (ui.txt) */
void d3d8_device_defaults(IDirect3DDevice8 *dev);     /* after CreateDevice / Reset (d3d8_enhance.c) */
int d3d8_ab_off(void);                                /* RECOMP_WIDESCREEN_AB: enhancements off this frame */
