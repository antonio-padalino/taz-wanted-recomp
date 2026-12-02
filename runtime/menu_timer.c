/* Faster menus. Menu items animate with their own frame time, 0x6C7EE0 (real seconds per frame;
 * gameplay uses 0x6F4C48), which the frame timer 0x4DC0C0 sets along with the gameplay one.
 * While a menu is up the menu frame time is scaled by the F9 "Menu speed", so items slide, drop
 * and fade in (PageItemFX.cpp) in a fraction of the original second. The effects that loop on a
 * shown item (the selected option's letter wave and flashing, the popup wobble) are wrapped to
 * see the original frame time again: sped up they looked like trembling.
 * Most item effects clamp the step to 0.05 s, which caps the speed-up at about 3x at 60 fps.
 * WRAP(addr): tools/lift.py lifts the original as lifted_XXXXXXXX and calls reach f_XXXXXXXX. */
#include "funcs.h"
#include "d3d9_post.h"

#define WRAP(addr) void f_##addr(Ctx *c)

#define MENU_DT 0x6C7EE0u

static float scale = 1.0f;   /* applied to this frame's menu frame time */

static int menu_up(void) {
    uint32_t state = M32(0x6C8C60);
    return state == 3                                   /* pause menu */
        || (state == 1 && (int8_t)M8(0x704CF0) == 1);   /* front end (scene 1) */
}

/* the frame timer */
WRAP(004DC0C0) {
    lifted_004DC0C0(c);
    float k = fx_menu_speed();
    scale = k != 1.0f && menu_up() ? k : 1.0f;
    MF32(MENU_DT) *= scale;
}

/* run a looping effect with the unscaled frame time */
static void at_normal_speed(Ctx *c, void (*lifted)(Ctx *)) {
    float dt = MF32(MENU_DT);
    MF32(MENU_DT) = dt / scale;
    lifted(c);
    MF32(MENU_DT) = dt;
}

WRAP(00537DD0) { at_normal_speed(c, lifted_00537DD0); }   /* per-letter wave of the selected option */
WRAP(00536AD0) { at_normal_speed(c, lifted_00536AD0); }   /* flashing */
WRAP(00535950) { at_normal_speed(c, lifted_00535950); }   /* popup item wobble */
