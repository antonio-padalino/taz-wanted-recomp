/* The engine's perspective projection, made widescreen at the source.
 *
 * 0x56B040 builds the 3D projection into 0x7411A8 from the camera globals: near 0x740F14,
 * far 0x740F18, horizontal FOV 0x740F1C, vertical FOV 0x740F20 (radians), then multiplies in the
 * viewport adjustment at 0x741164. Everything 3D derives from that matrix: the transform given
 * to D3D, the skinned models' world-view-projection (0x740F88), the screen matrix that projects
 * sprites on the CPU (0x741108) and the sphere-frustum culling (0x56BA10, which reads _11/_22).
 * The FOVs come from the game's data for a 4:3 screen, so a wider back buffer was stretched,
 * and once the D3D shim widened the picture, objects the engine still culled at the 4:3 edges
 * popped in at the sides. Multiplying the x scale by (4/3) / aspect here ([graphics]
 * widescreen) widens all of them consistently ("Hor+": the vertical FOV stays as designed).
 */
#include <math.h>

#include "runtime.h"

#define OVERRIDE(addr) void f_##addr(Ctx *c)
#define RETURN_CDECL(value) do { c->eax.d = (uint32_t)(value); c->esp.d += 4; return; } while (0)
#define F32(a) (*(float *)(RAM + (a)))

float fx_cam_fov(void);                   /* d3d9_fx.c: F9 menu field of view */
float d3d8_widescreen_factor(void);       /* d3d8_enhance.c: (4/3) / aspect, or 1 */

OVERRIDE(0056B040) {
    float near_ = F32(0x740F14), far_ = F32(0x740F18);
    float q = far_ / (far_ - near_);
    /* [game] camera_fov (F9 menu): the half-angles widened by fx_cam_fov(), kept below 80 degrees */
    double k = fx_cam_fov(), hx = F32(0x740F1C) * F32(0x5F8EBC) * k, hy = F32(0x740F20) * F32(0x5F8EBC) * k;
    if (hx > 1.4) hx = 1.4;
    if (hy > 1.4) hy = 1.4;
    float x = F32(0x5F8EB8) / (float)tan(hx);
    float y = F32(0x5F8EB8) / (float)tan(hy);
    float p[16] = {x * d3d8_widescreen_factor(), 0, 0, 0,
                   0, y, 0, 0,
                   0, 0, q, 1,
                   F32(0x741148), F32(0x74114C), -(near_ * q) + F32(0x741150), 0};
    /* 0x56A150: out = p * viewport (row-major) */
    const float *m = (const float *)(RAM + 0x741164);
    float *out = (float *)(RAM + 0x7411A8);
    for (int r = 0; r < 4; r++)
        for (int k = 0; k < 4; k++)
            out[r * 4 + k] = p[r * 4 + 0] * m[0 * 4 + k] + p[r * 4 + 1] * m[1 * 4 + k] + p[r * 4 + 2] * m[2 * 4 + k] +
                             p[r * 4 + 3] * m[3 * 4 + k];
    RETURN_CDECL(0);
}
