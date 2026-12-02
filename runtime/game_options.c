/* Game options applied to the loaded image before the guest starts ([game] in settings.ini).
 *
 * skip_intro = 1: no company logos and no intro cutscene at start-up.
 *  - The logos are the Bink movies Infogrames / Warner / Blitz, played by 0x4AA160 from the
 *    table at 0x64041C; their count is the byte at 0x640428 (3). Zero plays none.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "runtime.h"

#define LOGO_MOVIE_COUNT 0x640428

int skip_intro_on(void) {
    static int on = -1;
    if (on < 0) on = setting_int("game", "skip_intro", 0);
    if (getenv("RECOMP_SKIP_INTRO")) on = atoi(getenv("RECOMP_SKIP_INTRO"));
    return on;
}

void game_options_apply(void) {
    if (skip_intro_on()) {
        M8(LOGO_MOVIE_COUNT) = 0;
        logf_("[game] skip_intro: logo movies and intro cutscene skipped\n");
    }
}

/* ------------------------------------------------------------------ every frame (at Present)
 *
 * The main camera (0x708A50, updated by 0x4DFEF0 after the player update 0x480D20):
 *   +0x00 position, +0x20 desired position, +0x30 desired target, +0x60 distance (the desired
 *   position is pushed to exactly this far from the target, before collision), +0x64 pitch,
 *   +0x74 flags (0x1000 = player-controlled), +0xA4 the object it follows (position at +0xC0),
 *   +0x2E4 / +0x2E0 base distance / pitch, copied to +0x60 / +0x64 every frame by 0x4E0F00
 *   (which also applies the camera stick by rotating the desired position around the target).
 *
 * Camera distance: the base distance is scaled where the game keeps it; a new value from the
 * game (another area, a camera case) is noticed and scaled in turn.
 * Camera follows Taz = Off: the game's camera is a "string": the desired position stays put
 * while Taz moves, then gets pulled back to the distance, so every sideways step turns the view.
 * Moving the desired position along with Taz's own motion keeps the view's direction unless the
 * camera stick turns it. (Done once a frame here; per-frame differences telescope, so the error
 * stays within one frame of motion.)
 * Skip intro: the start-up intro cutscene (scene 0, state 9) is skipped the way the game skips
 * it on a button press: flag 8 at +0x4050 of the running cutscene (0x704D38), see 0x4A7B10. */

#define MAIN_CAMERA 0x708A50
#define F32(a) (*(float *)(RAM + (a)))

#include "d3d9_post.h"
#include "xpad.h"

static void camera_distance(void) {
    static float base = 0, written = -1;
    float cur = F32(MAIN_CAMERA + 0x2E4);
    if (cur <= 0) return;
    /* the game eases the distance a little every frame; only a clearly different value is a new
     * distance from the game (another area or camera case) */
    if (written <= 0 || fabsf(cur - written) > 0.05f * written) {
        static int n;
        if (getenv("RECOMP_CAMLOG") && n++ < 30)
            logf_("[cam] frame %u: base distance %.2f -> %.2f (we wrote %.2f)\n", g_frame, base, cur, written);
        base = cur;
    }
    written = base * fx_cam_distance();
    F32(MAIN_CAMERA + 0x2E4) = written;
}

static void camera_follow(void) {
    static float last[3];
    static uint32_t last_obj;
    uint32_t obj = M32(MAIN_CAMERA + 0xA4);
    int player_cam = (M32(MAIN_CAMERA + 0x74) & 0x1000) != 0 && M32(0x6C8C60) == 1;
    if (!obj || obj >= 0xFFFF0000u) { last_obj = 0; return; }
    float p[3] = {F32(obj + 0xC0), F32(obj + 0xC4), F32(obj + 0xC8)};
    if (fx_get(FX_CAM_AUTO) && player_cam && obj == last_obj) {
        float d[3] = {p[0] - last[0], p[1] - last[1], p[2] - last[2]};
        if (d[0] * d[0] + d[1] * d[1] + d[2] * d[2] < 300.0f * 300.0f)   /* not a teleport */
            for (int i = 0; i < 3; i++) F32(MAIN_CAMERA + 0x20 + 4 * i) += d[i];
    }
    memcpy(last, p, sizeof last);
    last_obj = obj;
}

/* Look up / down, like modern third-person games: the right stick's Y axis (never read by the
 * game) or Page Up / Page Down tilts the follow camera, and the tilt stays until the level changes.
 * The camera's pitch (radians) is +0x2E0, copied to +0x64 every frame by 0x4E0F00. Every frame
 * 0x40F9F0 eases it down to the default pitch, the constant at 0x649B44 (0.30), at only 0.26 rad/s
 * (15 degrees a second), and snaps it up there when it is lower; Taz's states also reset it to that
 * default. So the tilt moves the default (where the game settles, and what state changes reset to)
 * and, while the stick moves, the pitch too: the game's own easing would make looking up crawl at
 * 15 degrees a second while looking down jumped. The stick sets a turning speed through a response
 * curve, smoothed over a few frames. Not in look-around mode (camera flag 0x800), which has its own
 * pitch; cases using another pitch (0x3F060A92 overview) keep theirs until the stick moves. */
#define CAM_DEFAULT_PITCH 0x649B44
#define PITCH_SPEED 2.2f        /* rad/s at full stick (the game turns sideways at about pi) */
#define PITCH_CURVE 1.6f        /* response exponent: fine aim near the centre, full speed at the edge */
#define PITCH_LO -0.35f         /* camera low behind Taz, looking up */
#define PITCH_HI 1.25f          /* nearly overhead */
static void camera_pitch(void) {
    static float orig = -100, offset, vel;
    static int scene_was = -1;
    static LARGE_INTEGER last, freq;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    float dt = last.QuadPart ? (float)(now.QuadPart - last.QuadPart) / (float)freq.QuadPart : 0;
    last = now;
    if (dt > 0.05f) dt = 0.05f;
    if (orig == -100) orig = F32(CAM_DEFAULT_PITCH);

    int scene = (int)(int8_t)M8(0x704CF0);
    if (scene != scene_was) { offset = 0; vel = 0; scene_was = scene; }
    int mode = fx_get(FX_CAM_PITCH);                         /* 0 normal, 1 inverted, 2 off */
    uint32_t flags = M32(MAIN_CAMERA + 0x74);
    int player_cam = (flags & 0x1000) && !(flags & 0x800) && M32(0x6C8C60) == 1;
    float v = xpad_look_y(0);
    v = (v < 0 ? -1 : 1) * powf(fabsf(v), PITCH_CURVE);
    if (M8(0x751438 + 0xC9) & 0x80) v += 1;                 /* Page Up (the engine's key state) */
    if (M8(0x751438 + 0xD1) & 0x80) v -= 1;                 /* Page Down */
    if (v > 1) v = 1;
    if (v < -1) v = -1;
    if (mode == 1) v = -v;
    if (mode == 2 || !player_cam) v = 0;
    if (mode == 2) offset = 0;
    /* a lower pitch drops the camera and looks up: stick up looks up */
    float want = -v * PITCH_SPEED;
    float k = dt * 18.0f;                                    /* ~55 ms to reach the stick's speed */
    vel += (want - vel) * (k > 1 ? 1 : k);
    if (fabsf(vel) < 1e-3f && v == 0) vel = 0;
    float pitch = F32(MAIN_CAMERA + 0x2E0);
    if (vel != 0) {
        /* from where the camera is now, so a tilt continues smoothly from any game pitch */
        float target = pitch + vel * dt;
        if (target < PITCH_LO) { target = PITCH_LO; vel = 0; }
        if (target > PITCH_HI) { target = PITCH_HI; vel = 0; }
        offset = target - orig;
        F32(MAIN_CAMERA + 0x2E0) = target;
    }
    if (orig + offset < PITCH_LO) offset = PITCH_LO - orig;
    if (orig + offset > PITCH_HI) offset = PITCH_HI - orig;
    F32(CAM_DEFAULT_PITCH) = orig + offset;
    if (getenv("RECOMP_CAMLOG") && g_frame % 10 == 0)
        logf_("[pitch] frame %u: pitch %.3f default %.3f vel %.2f v %.2f flags %08x state %u\n", g_frame,
              F32(MAIN_CAMERA + 0x2E0), orig + offset, vel, v, flags, M32(0x6C8C60));
}

static void skip_intro_cutscene(void) {
    uint32_t cs = M32(0x704D38);
    if (skip_intro_on() && M8(0x704CF0) == 0 && M32(0x6C8C60) == 9 && cs) M32(cs + 0x4050) |= 8;
}

/* Fluid controls: two of Taz's states play a "stop" animation during which the stick is ignored
 * (Taz's state is +0xB0 of his state block at taz + 0x1C8, the state to return to +0xB4):
 *   0x0E  after the tornado (0x482240 starts "spindown"; 0x482440 waits for it to end, checking
 *         only jump and bite),
 *   0x01  the skid after running ("runstop").
 * With the stick pushed, the state ends now, the way the game ends it when the animation is over:
 * 0x0E also frees the spin effect (0x449610 on the handle at taz->+0x1CC +0x1A8), 0x01 clears the
 * skid accumulator at 0x689684. Player 1's taz object and input channels are at 0x6C8C88 / +8;
 * a channel's value is at +0x14 (0..0x7FF8), movement x / y at input +0x38 / +0x3C. */
static void fluid_controls(void) {
    if (!fx_get(FX_FLUID) || M32(0x6C8C60) != 1) return;
    uint32_t taz = M32(0x6C8C88), input = M32(0x6C8C88 + 8);
    if (!taz || !input || taz >= 0xFFFF0000u) return;
    uint32_t st = M32(taz + 0x1C8);
    if (!st) return;
    uint32_t state = M32(st + 0xB0), back = M32(st + 0xB4);
    if (state != 0x0E && state != 0x01) return;
    /* only back to ordinary states: the setter 0x4D98B0 does extra work for 10, 0x23, 0x2B, 0x37 */
    if (back == 10 || back == 0x23 || back == 0x2B || back == 0x37 || back == 0x55 || back == state) return;
    uint32_t cx = M32(input + 0x38), cy = M32(input + 0x3C);
    int mx = cx ? (int)M32(cx + 0x14) : 0, my = cy ? (int)M32(cy + 0x14) : 0;
    if (abs(mx) < 0x2000 && abs(my) < 0x2000) return;          /* stick not pushed */
    if (state == 0x0E) {
        uint32_t fx = M32(taz + 0x1CC);
        if (fx) {
            uint32_t args[2] = {input, M32(fx + 0x1A8)};
            M32(fx + 0x1A8) = guest_call(t_ctx, 0x449610, 2, args);
        }
    } else {
        M32(0x689684) = 0;
    }
    static int logged;
    if (logged++ < 20) logf_("[game] fluid controls: state %X -> %X (stick %d,%d)\n", state, back, mx, my);
    M32(st + 0xB8) = state;                 /* as 0x4D98B0 sets a state */
    M32(st + 0xB0) = back;
    M32(st + 0x11C) = 0;
    M8(st + 0x120) = 1;
}

/* RECOMP_TOUR=1: visit every level in turn (for the HD textures: every texture a level uploads is
 * dumped). Uses the game's own level change, the "scenechange" message with "_<level>" that the
 * hubs send (0x567340, see 0x4A7B10 state 5). A level counts as loaded when the game is back in
 * state 1 with that scene; it then stays for RECOMP_TOUR_FRAMES (default 600) before the next. */
static const struct { int scene; const char *name; } TOUR[] = {
    {3, "zoohub"}, {4, "icedome"}, {5, "safari"}, {6, "aqua"}, {7, "zooboss"},
    {8, "cityhub"}, {9, "deptstr"}, {10, "museum"}, {11, "contruct"}, {12, "cityboss"},
    {13, "westhub"}, {14, "ghost"}, {15, "goldmine"}, {16, "grandc"}, {17, "westboss"},
    {18, "tazhub"}, {19, "tazboss1"}, {20, "tazboss2"}, {21, "vrmuseum"}, {22, "vrgrandc"},
    {23, "vrdeptstr"}, {24, "deaqua"}, {25, "deconstruct"}, {26, "detasmania"}, {27, "rcicedome"},
    {28, "rcgoldmine"}, {29, "rcsafari"}, {34, "tasmania_intro"},
    /* development leftovers, last: */ {36, "demodept"}, {35, "zoohub_startgame"}, {2, "playpen"},
};

/* Loads a scene the way the game does from boss and race levels (0x49B310, the "scenechange"
 * handler): no lock check (a request from a hub goes through 0x49B120, which refuses levels the
 * save has not opened yet) and no "return to base?" dialog. */
void dinput_press(uint8_t dik, uint32_t at, uint32_t frames);   /* dinput8.c */

static void tour_load(int scene) {
    uint32_t a1[6] = {0x6C8C18, 0, (uint32_t)scene, 0x3F800000, 0, 0};
    uint32_t ecx = t_ctx->ecx.d;
    t_ctx->ecx.d = 0x708D38;                        /* thiscall: the game passes this object */
    guest_call(t_ctx, 0x436250, 6, a1);
    t_ctx->ecx.d = ecx;
    uint32_t a2[5] = {0x6C8C18, 5, 0, 0, 0};
    guest_call(t_ctx, 0x4A9610, 5, a2);
}

static void tour(void) {
    static int on = -1, next = 0, frames_left = 0, stay, waiting, seen_load;
    static uint32_t sent_at;
    if (on < 0) {
        on = getenv("RECOMP_TOUR") && atoi(getenv("RECOMP_TOUR"));
        stay = getenv("RECOMP_TOUR_FRAMES") ? atoi(getenv("RECOMP_TOUR_FRAMES")) : 600;
        const char *from = getenv("RECOMP_TOUR_FROM");     /* start at this level */
        for (int i = 0; from && i < (int)(sizeof TOUR / sizeof *TOUR); i++)
            if (!strcmp(from, TOUR[i].name)) next = i;
    }
    if (!on || next > (int)(sizeof TOUR / sizeof *TOUR)) return;
    int scene = (int)(int8_t)M8(0x704CF0), state = (int)M32(0x6C8C60);
    uint32_t cs = M32(0x704D38);
    if (cs) M32(cs + 0x4050) |= 8;                  /* skip level intro cutscenes, as a button press does */
    if (waiting) {
        /* loaded: in the scene and playing (state 1; races wait at their start, state 14) */
        if (state != 1 && state != 14) seen_load = 1;   /* left the old level (loading is state 5, 6 or 8) */
        /* the scene number changes at once, while the old level still runs until the fade: real loads
         * have all taken 1900+ frames, so before 1500 it is not loaded yet; boss levels may then sit
         * in their own intro states, so any non-loading state counts */
        static uint32_t last_key;
        if (state == 14 && g_frame - last_key > 120) {   /* mission briefing book: "press jump" */
            dinput_press(0x39, g_frame + 10, 6);             /* Space */
            dinput_press(0x2E, g_frame + 60, 6);             /* C, jump in the test key layout */
            last_key = g_frame;
        }
        if (seen_load && scene == TOUR[next].scene && g_frame - sent_at > 1500 && state != 5 && state != 6 &&
            state != 8 && state != 9 && state != 14) {
            logf_("[tour] %s loaded (frame %u, %u frames after the request, state %d)\n", TOUR[next].name, g_frame,
                  g_frame - sent_at, state);
            waiting = 0;
            frames_left = stay;
            next++;
        } else if (g_frame - sent_at > 7200) {
            logf_("[tour] %s did not load (scene %d, state %d)\n", TOUR[next].name, scene, state);
            waiting = 0;
            frames_left = 0;
            next++;
        }
        return;
    }
    if (state == 5 || state == 6 || state == 8 || state == 9 || scene <= 1) { frames_left = stay; return; }   /* not in a level yet */
    if (frames_left-- > 0) return;
    const char *only = getenv("RECOMP_TOUR_LIST");          /* comma-separated: visit just these */
    while (only && next < (int)(sizeof TOUR / sizeof *TOUR)) {
        char key[40];
        snprintf(key, sizeof key, ",%s,", TOUR[next].name);
        char list[512];
        snprintf(list, sizeof list, ",%s,", only);
        if (strstr(list, key)) break;
        next++;
    }
    if (next == (int)(sizeof TOUR / sizeof *TOUR)) {
        logf_("[tour] done: all %d levels visited\n", next);
        next++;
        return;
    }
    logf_("[tour] -> %s\n", TOUR[next].name);
    tour_load(TOUR[next].scene);
    waiting = 1;
    seen_load = 0;
    sent_at = g_frame;
}

void game_options_frame(void) {
    tour();
    fluid_controls();
    camera_distance();
    camera_follow();
    camera_pitch();
    skip_intro_cutscene();
    static int log_every = -1;
    if (log_every < 0) log_every = getenv("RECOMP_CAMLOG") ? atoi(getenv("RECOMP_CAMLOG")) : 0;
    if (log_every && g_frame % (uint32_t)log_every == 0)
        logf_("[cam] scene %d state %d frame %u dist %.1f pitch %.3f flags %08X pos %.0f %.0f %.0f target %.0f %.0f %.0f\n",
              (int)(int8_t)M8(0x704CF0), (int)M32(0x6C8C60), g_frame, F32(MAIN_CAMERA + 0x60),
              F32(MAIN_CAMERA + 0x64), M32(MAIN_CAMERA + 0x74), F32(MAIN_CAMERA), F32(MAIN_CAMERA + 4),
              F32(MAIN_CAMERA + 8), F32(MAIN_CAMERA + 0x30), F32(MAIN_CAMERA + 0x34), F32(MAIN_CAMERA + 0x38));
}
