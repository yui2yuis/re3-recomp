/* re3_vita_pad.c - Native PS Vita controller input for Resident Evil 3.
 *
 * Reads the PS Vita hardware controls directly via sceCtrlPeekBufferPositive
 * (with analog sticks and PSTV L2/R2/L3/R3 support via Ext2 when available)
 * and translates them into the keyboard events that Bio3_PC.exe reads through
 * win32hle's DirectInput keyboard layer (matching bio3.ini's [Keyboard]):
 *
 *   D-Pad / Left Stick   Arrows  (VK 26/28/25/27)  Move / Turn
 *   Cross  (X)           Space   (VK 20)           Action / Shoot / Confirm
 *   Circle (O)           Z       (VK 5A)           Run / Cancel / Dodge
 *   Square ([])          V       (VK 56)           Key6 (Secondary / Reload)
 *   Triangle (/\)        X       (VK 58)           Status / Inventory / Skip
 *   L Trigger / L2       B       (VK 42)           Aim Target Switch (L1)
 *   R Trigger / R2       S       (VK 53)           Ready Weapon / Aim (R1)
 *   Select               M       (VK 4D)           Map
 *   Start                -       (Vita menu)       Game Menu (Resume / Title / Aspect / Cheats)
 *   Right Stick / R3     Q       (VK 51)           Options / Pause
 *
 *   Select + L (press)   Cycle aspect ratio: Fullscreen (16:9) -> 4:3 -> Zoom
 *   Select + R (press)   Toggle Cheat Menu (pause overlay)
 *
 * RE3_PADMAP in ux0:data/re3/re3.env overrides the mapping (up to 16 hex VKs):
 *   Cross,Circle,Square,Triangle,L,R,Select,Start,L3,R3,L2,R2,Up,Down,Left,Right
 */
#ifndef RE3_VITA_ENABLE_LOG
#define RE3_VITA_ENABLE_LOG 0
#endif
#ifndef RE3_VITA_ENABLE_DIAG_LOG
#define RE3_VITA_ENABLE_DIAG_LOG RE3_VITA_ENABLE_LOG
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <psp2/ctrl.h>
#include "win32hle.h"
#include "re3_cheats.h"

enum {
    B_CROSS, B_CIRCLE, B_SQUARE, B_TRIANGLE,
    B_L, B_R, B_SELECT, B_START,
    B_L3, B_R3, B_L2, B_R2,
    B_UP, B_DOWN, B_LEFT, B_RIGHT,
    B_N
};

/* Virtual-key code -> PC/AT set-1 scan code */
static const struct { uint8_t vk, scan; } k_keys[] = {
    { 0x26, 0x48 }, { 0x28, 0x50 }, { 0x25, 0x4B }, { 0x27, 0x4D }, /* Arrows */
    { 0x20, 0x39 }, { 0x5A, 0x2C }, { 0x56, 0x2F }, { 0x42, 0x30 }, /* Space Z V B */
    { 0x53, 0x1F }, { 0x4D, 0x32 }, { 0x58, 0x2D }, { 0x51, 0x10 }, /* S M X Q */
    { 0x0D, 0x1C }, { 0x1B, 0x01 },                                 /* Enter Esc */
};

static uint8_t g_map[B_N] = {
    [B_CROSS]    = 0x20, /* Space: Action / Confirm / Shoot */
    [B_CIRCLE]   = 0x5A, /* Z: Run / Cancel */
    [B_SQUARE]   = 0x56, /* V: Key6 */
    [B_TRIANGLE] = 0x58, /* X: Status / Inventory / Skip */
    [B_L]        = 0x42, /* B: Aim target switch */
    [B_R]        = 0x53, /* S: Aim / Ready weapon */
    [B_SELECT]   = 0x4D, /* M: Map */
    [B_START]    = 0x00, /* Vita Game Menu (default) */
    [B_L3]       = 0x00,
    [B_R3]       = 0x51, /* Q: Pause / Options */
    [B_L2]       = 0x42, /* B */
    [B_R2]       = 0x53, /* S */
    [B_UP]       = 0x26,
    [B_DOWN]     = 0x28,
    [B_LEFT]     = 0x25,
    [B_RIGHT]    = 0x27,
};

static uint8_t g_down[256];
static int g_trace;
static int g_aspect_mode = 0; /* 0: 4:3 (default), 1: stretch (16:9), 2: zoom */
static int g_aspect_combo_held;
static int g_cheat_combo_held;
static int g_cheat_pending;
static int g_game_menu_held;
static int g_game_menu_pending;
static uint32_t g_wait_release_mask;
static int g_use_ext2;

extern void vita_present_set_aspect(int fit);

static uint8_t scan_of_vk(uint8_t vk) {
    for (size_t i = 0; i < sizeof k_keys / sizeof k_keys[0]; i++)
        if (k_keys[i].vk == vk) return k_keys[i].scan;
    return 0;
}

void re3_vita_pad_set_aspect(int fit) {
    g_aspect_mode = fit;
}

static void vita_pad_poll(void) {
    re3_cheats_tick();

    SceCtrlData pad;
    memset(&pad, 0, sizeof pad);
    int rc = g_use_ext2 ? sceCtrlPeekBufferPositiveExt2(0, &pad, 1)
                        : sceCtrlPeekBufferPositive(0, &pad, 1);
    if (rc < 0) return;

    uint32_t btn = pad.buttons;

    /* On Ext2, handheld Vita L/R arrive in SCE_CTRL_L1/R1 and L2/R2 in
     * SCE_CTRL_LTRIGGER/RTRIGGER; on standard sampling, L/R arrive in
     * SCE_CTRL_LTRIGGER/RTRIGGER. Handle both cleanly. */
    uint32_t l_mask = g_use_ext2 ? (SCE_CTRL_L1 | SCE_CTRL_LTRIGGER) : SCE_CTRL_LTRIGGER;
    uint32_t r_mask = g_use_ext2 ? (SCE_CTRL_R1 | SCE_CTRL_RTRIGGER) : SCE_CTRL_RTRIGGER;

    if (g_wait_release_mask) {
        g_wait_release_mask &= btn;
        btn &= ~g_wait_release_mask;
    }

    int cheat_combo = (btn & SCE_CTRL_SELECT) && (btn & r_mask);
    if (cheat_combo && !g_cheat_combo_held) {
        g_cheat_pending = 1;
    }
    g_cheat_combo_held = cheat_combo;
    if (cheat_combo || g_cheat_pending) {
        btn &= ~(SCE_CTRL_SELECT | r_mask);
    }

    if (g_cheat_pending && vita_present_can_pause_cheat()) {
        g_cheat_pending = 0;
        for (int vk = 1; vk < 256; vk++) {
            if (!g_down[vk]) continue;
            g_down[vk] = 0;
            hle_input_key(0, (uint32_t)vk, scan_of_vk((uint8_t)vk));
        }
        re3_cheats_menu_run(g_use_ext2);
        g_cheat_combo_held = 1;
        g_wait_release_mask = SCE_CTRL_SELECT | r_mask | SCE_CTRL_CROSS | SCE_CTRL_CIRCLE;
        return;
    }

    if (g_map[B_START] == 0) {
        int start_btn = (btn & SCE_CTRL_START) != 0;
        if (start_btn && !g_game_menu_held) {
            g_game_menu_pending = 1;
        }
        g_game_menu_held = start_btn;
        if (start_btn || g_game_menu_pending) {
            btn &= ~SCE_CTRL_START;
        }
        if (g_game_menu_pending && vita_present_can_pause_cheat()) {
            g_game_menu_pending = 0;
            for (int vk = 1; vk < 256; vk++) {
                if (!g_down[vk]) continue;
                g_down[vk] = 0;
                hle_input_key(0, (uint32_t)vk, scan_of_vk((uint8_t)vk));
            }
            re3_game_menu_run(g_use_ext2, &g_aspect_mode);
            g_game_menu_held = 1;
            g_wait_release_mask = SCE_CTRL_START | SCE_CTRL_SELECT |
                                  SCE_CTRL_CROSS | SCE_CTRL_CIRCLE | SCE_CTRL_TRIANGLE;
            return;
        }
    }

    int combo = (btn & SCE_CTRL_SELECT) && (btn & l_mask);
    if (combo && !g_aspect_combo_held) {
        g_aspect_mode = (g_aspect_mode == 0) ? 1 : (g_aspect_mode == 1) ? 2 : 0;
        vita_present_set_aspect(g_aspect_mode);
#if RE3_VITA_ENABLE_DIAG_LOG
        fprintf(stderr, "[pad] aspect mode -> %s\n",
                g_aspect_mode == 0 ? "4:3" : g_aspect_mode == 2 ? "zoom" : "stretch");
        fflush(stderr);
#endif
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

    /* Left analog stick -> directional arrows (deadzone +/- 45 around 128) */
    int lx = (int)pad.lx - 128;
    int ly = (int)pad.ly - 128;
    if (lx < -45) held[B_LEFT]  = 1;
    if (lx >  45) held[B_RIGHT] = 1;
    if (ly < -45) held[B_UP]    = 1;
    if (ly >  45) held[B_DOWN]  = 1;

    /* Right analog stick push -> R3 (Options / Pause) on handheld Vita */
    int rx = (int)pad.rx - 128;
    int ry = (int)pad.ry - 128;
    if (rx < -80 || rx > 80 || ry < -80 || ry > 80) held[B_R3] = 1;

    uint8_t want[256] = { 0 };
    for (int b = 0; b < B_N; b++)
        if (held[b] && g_map[b]) want[g_map[b]] = 1;

    for (int vk = 1; vk < 256; vk++) {
        if (want[vk] == g_down[vk]) continue;
        g_down[vk] = want[vk];
        hle_input_key(want[vk], (uint32_t)vk, scan_of_vk((uint8_t)vk));
#if RE3_VITA_ENABLE_DIAG_LOG
        if (g_trace) fprintf(stderr, "[pad] vk %02X %s\n", vk, want[vk] ? "down" : "up");
#endif
    }
}

void re3_vita_pad_init(void) {
    const char *m = getenv("RE3_PADMAP");
    if (m && *m) {
        char buf[256];
        snprintf(buf, sizeof buf, "%s", m);
        int b = 0;
        for (char *t = strtok(buf, ","); t && b < B_N; t = strtok(NULL, ","), b++)
            g_map[b] = (uint8_t)strtoul(t, NULL, 16);
    }
    g_trace = getenv("RE3_PADTRACE") != NULL;

    /* Enable full analog sampling; probe Ext2 for PSTV/DS4 L2/R2/L3/R3 */
    sceCtrlSetSamplingModeExt(SCE_CTRL_MODE_ANALOG_WIDE);
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
    SceCtrlData probe;
    g_use_ext2 = (sceCtrlPeekBufferPositiveExt2(0, &probe, 1) >= 0);

    re3_cheats_init();
    hle_screen_poll_hook = vita_pad_poll;
#if RE3_VITA_ENABLE_DIAG_LOG
    fprintf(stderr, "[pad] PS Vita controller initialized (ext2=%d)\n", g_use_ext2);
#endif
}
