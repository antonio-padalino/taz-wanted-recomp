/* d3d9_fx.c entry points that take D3D9 types (only for d3d9_post.c / d3d9_fx.c). */
#pragma once

#include <d3d9.h>

#include "d3d9_post.h"

void fx_scene(IDirect3DDevice9 *dev, IDirect3DSurface9 *rt, IDirect3DSurface9 *ds, IDirect3DBaseTexture9 *depth,
              const InkParams *p);
void fx_present(IDirect3DDevice9 *dev);
void fx_release(void);

/* helpers from d3d9_post.c */
IDirect3DPixelShader9 *post_create_ps(const char *src);
void post_prepare_fullscreen(void);    /* vertex shader, declaration and neutral render states */
void post_draw_fullscreen(void);       /* the full-screen triangle */
