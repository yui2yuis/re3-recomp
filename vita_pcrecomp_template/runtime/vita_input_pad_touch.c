/* vita_input_pad_touch.c - PS Vita controller + 4:3 pillarboxed front touch-to-mouse mapper.
 *
 * Designed for both gamepad-driven (action/3D) and mouse-driven Win9x PC games
 * (RPG/SRPG/adventure such as The War of Genesis Side Story: The Tempest):
 * - Maps Vita buttons/D-Pad/Left Stick -> Win32 VK/scancode keyboard events.
 * - Maps Vita front touchscreen (1920x1088 native touch sensor) accurately through
 *   the active viewport (e.g., 4:3 pillarboxed x=117, y=0, w=726, h=544 on 960x544)
 *   into guest coordinates [0, VITA_GUEST_W-1] x [0, VITA_GUEST_H-1].
 * - Single-finger tap/drag -> Left Click; two-finger touch (or Circle / L trigger) -> Right Click.
 * - Select + L cycles aspect ratio (4:3 -> 16:9 stretch -> zoom) and automatically updates
 *   touch-to-mouse projection so taps always hit the exact pixel on screen.
 */
#include "vita_port_config.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <psp2/ctrl.h>
#if VITA_ENABLE_TOUCH_MOUSE
#include <psp2/touch.h>
#endif
#include "win32hle.h"

#define VITA_TOUCH_MAX_X 1920
#define VITA_TOUCH_MAX_Y 1088

enum {
    B_CROSS, B_CIRCLE, B_SQUARE, B_TRIANGLE,
    B_L, B_R, B_SELECT, B_START,
    B_L3, B_R3, B_L2, B_R2,
    B_UP, B_DOWN, B_LEFT, B_RIGHT,
    B_N
};

static const struct { uint8_t vk, scan; } k_keys[] = {
    { 0x26, 0x48 }, { 0x28, 0x50 }, { 0x25, 0x4B }, { 0x27, 0x4D }, /* Arrows */
    { 0x20, 0x39 }, { 0x0D, 0x1C }, { 0x1B, 0x01 }, { 0x09, 0x0F }, /* Space Enter Esc Tab */
    { 0x5A, 0x2C }, { 0x58, 0x2D }, { 0x43, 0x2E }, { 0x56, 0x2F }, /* Z X C V */
    { 0x41, 0x1E }, { 0x53, 0x1F }, { 0x44, 0x20 }, { 0x51, 0x10 }, /* A S D Q */
    { 0x4D, 0x32 }, { 0x42, 0x30 },                                 /* M B */
};

/* Default keyboard map (override per game via VITA_PADMAP env or edit here) */
static uint8_t g_map[B_N] = {
    [B_CROSS]    = 0x0D, /* Enter */
    [B_CIRCLE]   = 0x1B, /* Esc */
    [B_SQUARE]   = 0x20, /* Space */
    [B_TRIANGLE] = 0x09, /* Tab */
    [B_L]        = 0x51, /* Q */
    [B_R]        = 0x53, /* S */
    [B_SELECT]   = 0x4D, /* M */
    [B_START]    = 0x1B, /* Esc */
    [B_UP]       = 0x26,
    [B_DOWN]     = 0x28,
    [B_LEFT]     = 0x25,
    [B_RIGHT]    = 0x27,
};

static uint8_t g_down[256];
static int g_aspect_mode = 0;
static int g_aspect_combo_held = 0;
static int g_use_ext2 = 0;

#if VITA_ENABLE_TOUCH_MOUSE
static int g_mouse_x = VITA_GUEST_W / 2;
static int g_mouse_y = VITA_GUEST_H / 2;
static int g_mouse_l = 0;
static int g_mouse_r = 0;

/* Weak hooks: connect to your win32hle mouse injector (e.g. hle_input_mouse_move / button). */
__attribute__((weak)) void vita_inject_mouse_move(int gx, int gy) { (void)gx; (void)gy; }
__attribute__((weak)) void vita_inject_mouse_button(int btn, int down, int gx, int gy) {
    (void)btn; (void)down; (void)gx; (void)gy;
}

/* Convert Vita front-touch (1920x1088) -> active display viewport -> guest logical [0..W-1, 0..H-1].
 * Returns 1 if touch lies inside the active 4:3/aspect viewport, 0 if in black pillarbox margin. */
static int map_touch_to_guest(int tx, int ty, int *out_gx, int *out_gy) {
    int vx, vy, vw, vh;
    vita_present_get_viewport(&vx, &vy, &vw, &vh);
    if (vw <= 0 || vh <= 0) return 0;

    /* Scale touch sensor (1920x1088) -> display pixels (960x544) */
    float dx = (float)tx * ((float)VITA_DISP_W / (float)VITA_TOUCH_MAX_X);
    float dy = (float)ty * ((float)VITA_DISP_H / (float)VITA_TOUCH_MAX_Y);

    /* Reject touches outside the pillarboxed 4:3 viewport */
    if (dx < (float)vx || dx >= (float)(vx + vw) ||
        dy < (float)vy || dy >= (float)(vy + vh)) {
        return 0;
    }

    int gx = (int)(((dx - (float)vx) * (float)VITA_GUEST_W) / (float)vw);
    int gy = (int)(((dy - (float)vy) * (float)VITA_GUEST_H) / (float)vh);
    if (gx < 0) gx = 0; else if (gx >= VITA_GUEST_W) gx = VITA_GUEST_W - 1;
    if (gy < 0) gy = 0; else if (gy >= VITA_GUEST_H) gy = VITA_GUEST_H - 1;
    *out_gx = gx;
    *out_gy = gy;
    return 1;
}

static void poll_touch_mouse(void) {
    SceTouchData td;
    memset(&td, 0, sizeof td);
    if (sceTouchPeek(SCE_TOUCH_PORT_FRONT, &td, 1) < 0) return;

    int want_l = 0, want_r = 0;
    if (td.reportNum >= 1) {
        int gx = g_mouse_x, gy = g_mouse_y;
        if (map_touch_to_guest(td.report[0].x, td.report[0].y, &gx, &gy)) {
            if (gx != g_mouse_x || gy != g_mouse_y) {
                g_mouse_x = gx;
                g_mouse_y = gy;
                vita_inject_mouse_move(gx, gy);
            }
            if (td.reportNum >= 2) want_r = 1;
            else                   want_l = 1;
        }
    }
    if (want_l != g_mouse_l) {
        g_mouse_l = want_l;
        vita_inject_mouse_button(0 /* left */, want_l, g_mouse_x, g_mouse_y);
    }
    if (want_r != g_mouse_r) {
        g_mouse_r = want_r;
        vita_inject_mouse_button(1 /* right */, want_r, g_mouse_x, g_mouse_y);
    }
}
#endif

static uint8_t scan_of_vk(uint8_t vk) {
    for (size_t i = 0; i < sizeof k_keys / sizeof k_keys[0]; i++)
        if (k_keys[i].vk == vk) return k_keys[i].scan;
    return 0;
}

void vita_input_set_aspect(int fit) {
    g_aspect_mode = fit;
}

static void vita_input_poll(void) {
    SceCtrlData pad;
    memset(&pad, 0, sizeof pad);
    int rc = g_use_ext2 ? sceCtrlPeekBufferPositiveExt2(0, &pad, 1)
                        : sceCtrlPeekBufferPositive(0, &pad, 1);
    if (rc >= 0) {
        uint32_t btn = pad.buttons;
        uint32_t l_mask = g_use_ext2 ? (SCE_CTRL_L1 | SCE_CTRL_LTRIGGER) : SCE_CTRL_LTRIGGER;
        int combo = (btn & SCE_CTRL_SELECT) && (btn & l_mask);
        if (combo && !g_aspect_combo_held) {
            g_aspect_mode = (g_aspect_mode + 1) % 3;
            vita_present_set_aspect(g_aspect_mode);
        }
        g_aspect_combo_held = combo;
        if (combo) btn &= ~(SCE_CTRL_SELECT | l_mask);

        int held[B_N] = { 0 };
        held[B_CROSS]    = (btn & SCE_CTRL_CROSS) != 0;
        held[B_CIRCLE]   = (btn & SCE_CTRL_CIRCLE) != 0;
        held[B_SQUARE]   = (btn & SCE_CTRL_SQUARE) != 0;
        held[B_TRIANGLE] = (btn & SCE_CTRL_TRIANGLE) != 0;
        held[B_SELECT]   = (btn & SCE_CTRL_SELECT) != 0;
        held[B_START]    = (btn & SCE_CTRL_START) != 0;
        held[B_UP]       = (btn & SCE_CTRL_UP) != 0;
        held[B_DOWN]     = (btn & SCE_CTRL_DOWN) != 0;
        held[B_LEFT]     = (btn & SCE_CTRL_LEFT) != 0;
        held[B_RIGHT]    = (btn & SCE_CTRL_RIGHT) != 0;

        if (g_use_ext2) {
            held[B_L]  = (btn & SCE_CTRL_L1) != 0;
            held[B_R]  = (btn & SCE_CTRL_R1) != 0;
            held[B_L2] = (btn & SCE_CTRL_LTRIGGER) != 0;
            held[B_R2] = (btn & SCE_CTRL_RTRIGGER) != 0;
            held[B_L3] = (btn & SCE_CTRL_L3) != 0;
            held[B_R3] = (btn & SCE_CTRL_R3) != 0;
        } else {
            held[B_L]  = (btn & SCE_CTRL_LTRIGGER) != 0;
            held[B_R]  = (btn & SCE_CTRL_RTRIGGER) != 0;
        }

        int lx = (int)pad.lx - 128, ly = (int)pad.ly - 128;
        if (lx < -45) held[B_LEFT]  = 1;
        if (lx >  45) held[B_RIGHT] = 1;
        if (ly < -45) held[B_UP]    = 1;
        if (ly >  45) held[B_DOWN]  = 1;

        uint8_t want[256] = { 0 };
        for (int b = 0; b < B_N; b++)
            if (held[b] && g_map[b]) want[g_map[b]] = 1;
        for (int vk = 1; vk < 256; vk++) {
            if (want[vk] == g_down[vk]) continue;
            g_down[vk] = want[vk];
            hle_input_key(want[vk], (uint32_t)vk, scan_of_vk((uint8_t)vk));
        }
    }

#if VITA_ENABLE_TOUCH_MOUSE
    poll_touch_mouse();
#endif
}

void vita_input_init(void) {
    const char *m = getenv("VITA_PADMAP");
    if (m && *m) {
        char buf[256];
        snprintf(buf, sizeof buf, "%s", m);
        int b = 0;
        for (char *t = strtok(buf, ","); t && b < B_N; t = strtok(NULL, ","), b++)
            g_map[b] = (uint8_t)strtoul(t, NULL, 16);
    }

    sceCtrlSetSamplingModeExt(SCE_CTRL_MODE_ANALOG_WIDE);
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
    SceCtrlData probe;
    g_use_ext2 = (sceCtrlPeekBufferPositiveExt2(0, &probe, 1) >= 0);

#if VITA_ENABLE_TOUCH_MOUSE
    sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_START);
    sceTouchEnableTouchForce(SCE_TOUCH_PORT_FRONT);
#endif

    hle_screen_poll_hook = vita_input_poll;
}
