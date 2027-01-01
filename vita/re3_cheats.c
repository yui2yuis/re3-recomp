/* re3_cheats.c - PS Vita cheat menu & Bio3_PC.exe runtime hooks.
 *
 * All 6 cheats start OFF on boot and are toggled at runtime via the
 * translucent pause overlay (opened/closed with Select + R).
 *
 * Verified Bio3_PC.exe (GOG) guest addresses:
 *   0x00A5BD94  player struct (nonzero when in-game)
 *   0x00A5BE60  int16_t  player HP (max 200)
 *   0x00A5BE62  int16_t  player max HP
 *   0x00A5BE66  uint16_t player status flags (0x0200 = poison)
 *   0x00A5BF60  uint16_t poison tick timer
 *   0x00A61584  uint32_t inventory ptr (+0x12C..+0x132: u16[4] gunpowder batches)
 *   0x00A610F8  uint32_t play time (60 Hz ticks)
 *   0x00A61110  uint8_t  save count (reused at end of sub_004460A0 for rank grade)
 *   0x00A5BA20  uint32_t game state flags (0x800000 = door fade, 0x4000 = new game)
 *   0x00A610FC  uint32_t system flags (0x800 = door file loading)
 *   0x00A34CC0  uint32_t object ptr array[0]
 *   0x00A61A54  uint8_t  display/render mode
 *   0x00A61130  uint16_t door frame state
 *   0x00A4BB69  uint8_t  door animation active flag
 */
#ifndef RE3_VITA_ENABLE_LOG
#define RE3_VITA_ENABLE_LOG 0
#endif
#ifndef RE3_VITA_ENABLE_DIAG_LOG
#define RE3_VITA_ENABLE_DIAG_LOG RE3_VITA_ENABLE_LOG
#endif

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <psp2/ctrl.h>
#include "recomp_types.h"
#include "win32hle.h"
#include "re3_cheats.h"

extern int re3_movie_is_playing(void);
extern void vita_present_set_aspect(int fit);

static int g_cheats[RE3_CHEAT_COUNT];
static int g_cursor;

static int g_in_save_dab0;
static int g_resume_timer_sync;
static int g_craft_spoof_depth;
static int g_skip_next_title_fmv;

static const char *const k_cheat_labels[RE3_CHEAT_COUNT] = {
    "INFINITE HP (200)",
    "CLEAR STATUS (NO POISON)",
    "AMMO CRAFT PROFICIENCY (MAX)",
    "RANK: 0 SAVES & FREEZE TIME",
    "DOOR SKIP",
    "EAGLE 6.0: 100% CRIT (MAGNUM)",
};

static inline uint8_t *gptr(uint32_t va) {
    return (uint8_t *)((uintptr_t)va + (uintptr_t)g_mem_base);
}

static inline uint8_t rd8(const uint8_t *p) { return *p; }

static inline uint16_t rdu16(const uint8_t *p) {
    uint16_t v;
    memcpy(&v, p, 2);
    return v;
}

static inline uint32_t rd32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static inline void wr8(uint8_t *p, uint8_t v) { *p = v; }

static inline void wr16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); }

static inline void wr32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }

static int in_game_active(void) {
    if (!g_mem_base) return 0;
    return rd32(gptr(0x00A5BD94u)) != 0u && rdu16(gptr(0x00A5BE62u)) > 0u;
}

static void apply_immediate_cheats(void) {
    if (!in_game_active()) return;
    if (g_cheats[RE3_CHEAT_INF_HP]) {
        wr16(gptr(0x00A5BE60u), 200u);
    }
    if (g_cheats[RE3_CHEAT_CLEAR_STATUS]) {
        uint16_t pf = rdu16(gptr(0x00A5BE66u));
        if (pf & 0x0200u) wr16(gptr(0x00A5BE66u), (uint16_t)(pf & 0xFDFFu));
        if (rdu16(gptr(0x00A5BF60u)) != 0u) wr16(gptr(0x00A5BF60u), 0u);
    }
}

void re3_cheats_init(void) {
    memset(g_cheats, 0, sizeof g_cheats);
    g_cursor = 0;
    g_in_save_dab0 = 0;
    g_resume_timer_sync = 0;
    g_craft_spoof_depth = 0;
    g_skip_next_title_fmv = 0;
}

int re3_cheat_enabled(int id) {
    if (id < 0 || id >= RE3_CHEAT_COUNT) return 0;
    return g_cheats[id];
}

void re3_cheat_toggle(int id) {
    if (id < 0 || id >= RE3_CHEAT_COUNT) return;
    g_cheats[id] ^= 1;
    if (g_cheats[id]) {
        apply_immediate_cheats();
        if (id == RE3_CHEAT_RANK_FREEZE && in_game_active() &&
            !(rd32(gptr(0x00A5BA20u)) & 0x4000u)) {
            wr8(gptr(0x00A61110u), 0u);
        }
    }
}

const char *re3_cheat_label(int id) {
    if (id < 0 || id >= RE3_CHEAT_COUNT) return "";
    return k_cheat_labels[id];
}

void re3_cheats_tick(void) {
    apply_immediate_cheats();
}

void re3_cheats_on_resume(void) {
    g_resume_timer_sync = 1;
}

static void re3_cheats_menu_run_inner(int use_ext2, int manage_audio) {
    uint32_t r_mask = use_ext2 ? (SCE_CTRL_R1 | SCE_CTRL_RTRIGGER) : SCE_CTRL_RTRIGGER;
    int prev_combo = 1;
    int prev_cross = 1;
    int prev_circle = 1;
    int prev_up = 0;
    int prev_down = 0;
    int hold_up = 0;
    int hold_down = 0;

    if (manage_audio) {
        hle_dsound_set_master(0.0f);
        vita_present_cheat_prepare();
    }

    for (;;) {
        vita_present_cheat_frame(g_cursor, g_cheats, RE3_CHEAT_COUNT);

        SceCtrlData pad;
        memset(&pad, 0, sizeof pad);
        int rc = use_ext2 ? sceCtrlPeekBufferPositiveExt2(0, &pad, 1)
                          : sceCtrlPeekBufferPositive(0, &pad, 1);
        if (rc < 0) continue;

        uint32_t btn = pad.buttons;
        int combo = (btn & SCE_CTRL_SELECT) && (btn & r_mask);
        int cross = (btn & SCE_CTRL_CROSS) != 0;
        int circle = (btn & SCE_CTRL_CIRCLE) != 0;

        int up = (btn & SCE_CTRL_UP) != 0 || ((int)pad.ly - 128) < -60;
        int down = (btn & SCE_CTRL_DOWN) != 0 || ((int)pad.ly - 128) > 60;

        if ((combo && !prev_combo) || (circle && !prev_circle)) {
            break;
        }

        if (up) {
            if (!prev_up || (hold_up >= 12 && (hold_up % 4) == 0)) {
                g_cursor = (g_cursor + RE3_CHEAT_COUNT - 1) % RE3_CHEAT_COUNT;
            }
            hold_up++;
        } else {
            hold_up = 0;
        }

        if (down) {
            if (!prev_down || (hold_down >= 12 && (hold_down % 4) == 0)) {
                g_cursor = (g_cursor + 1) % RE3_CHEAT_COUNT;
            }
            hold_down++;
        } else {
            hold_down = 0;
        }

        if (cross && !prev_cross) {
            re3_cheat_toggle(g_cursor);
        }

        prev_combo = combo;
        prev_cross = cross;
        prev_circle = circle;
        prev_up = up;
        prev_down = down;
    }

    if (manage_audio) {
        re3_cheats_on_resume();
        hle_dsound_set_master(1.0f);
    }
}

void re3_cheats_menu_run(int use_ext2) {
    re3_cheats_menu_run_inner(use_ext2, 1);
}

/* ---- Cheat 3: Max Ammo Crafting Proficiency (Keep Normal/Enhanced Prompt) ---- */
extern void __real_sub_004DAE30(void);
extern void __real_sub_004DB0D0(void);
extern void __real_sub_004DBAE0(void);

static void run_with_max_craft_counts(void (*real_fn)(void)) {
    if (!g_cheats[RE3_CHEAT_CRAFT_ENHANCED] || !g_mem_base || g_craft_spoof_depth > 0) {
        real_fn();
        return;
    }
    uint32_t inv = rd32(gptr(0x00A61584u));
    if (!inv) {
        real_fn();
        return;
    }

    uint16_t orig[4];
    uint16_t spoof[4];
    for (uint32_t k = 0; k < 4u; k++) {
        orig[k] = rdu16(gptr(inv + 0x12Cu + k * 2u));
        spoof[k] = (orig[k] < 250u) ? 250u : orig[k];
        wr16(gptr(inv + 0x12Cu + k * 2u), spoof[k]);
    }

    g_craft_spoof_depth++;
    real_fn();
    g_craft_spoof_depth--;

    if (rd32(gptr(0x00A61584u)) == inv) {
        for (uint32_t k = 0; k < 4u; k++) {
            uint16_t cur = rdu16(gptr(inv + 0x12Cu + k * 2u));
            uint16_t delta = (cur >= spoof[k]) ? (uint16_t)(cur - spoof[k]) : 0u;
            uint32_t next = (uint32_t)orig[k] + (uint32_t)delta;
            wr16(gptr(inv + 0x12Cu + k * 2u), next > 0xFFFFu ? 0xFFFFu : (uint16_t)next);
        }
    }
}

void __wrap_sub_004DAE30(void) { run_with_max_craft_counts(__real_sub_004DAE30); }
void __wrap_sub_004DB0D0(void) { run_with_max_craft_counts(__real_sub_004DB0D0); }
void __wrap_sub_004DBAE0(void) { run_with_max_craft_counts(__real_sub_004DBAE0); }

/* ---- Cheat 4 (Rank: 0 Saves & Freeze Time) + Cheat 1/2 tick ---- */
extern void __real_sub_0044F1D0(void);
extern void __real_sub_0044DAB0(void);
extern void __real_sub_00442D00(void);
extern void __real_sub_00445700(void);

void __wrap_sub_0044F1D0(void) {
    apply_immediate_cheats();
    if (!g_mem_base) {
        __real_sub_0044F1D0();
        return;
    }
    int freeze = g_cheats[RE3_CHEAT_RANK_FREEZE] || g_resume_timer_sync;
    uint32_t saved_t = rd32(gptr(0x00A610F8u));
    if (g_cheats[RE3_CHEAT_RANK_FREEZE] && g_in_save_dab0) {
        wr8(gptr(0x00A61110u), 0u);
    }
    __real_sub_0044F1D0();
    if (freeze && (rd32(gptr(0x00A5BA20u)) & 0x4000u) == 0u) {
        wr32(gptr(0x00A610F8u), saved_t);
    }
    g_resume_timer_sync = 0;
}

void __wrap_sub_0044DAB0(void) {
    if (!g_cheats[RE3_CHEAT_RANK_FREEZE] || !g_mem_base) {
        __real_sub_0044DAB0();
        return;
    }
    g_in_save_dab0 = 1;
    __real_sub_0044DAB0();
    g_in_save_dab0 = 0;
    wr8(gptr(0x00A61110u), 0u);
}

void __wrap_sub_00442D00(void) {
    if (!g_cheats[RE3_CHEAT_RANK_FREEZE] || !g_mem_base) {
        __real_sub_00442D00();
        return;
    }
    uint32_t saved_t = rd32(gptr(0x00A610F8u));
    __real_sub_00442D00();
    wr32(gptr(0x00A610F8u), saved_t);
}

void __wrap_sub_00445700(void) {
    if (g_cheats[RE3_CHEAT_RANK_FREEZE] && g_mem_base) {
        wr8(gptr(0x00A61110u), 0u);
    }
    __real_sub_00445700();
}

/* ---- Cheat 5: Door Skip On / Off + Safe Room-Load Gate & Sound OOM Guard ---- */
extern void __real_sub_004696D0(void);
extern void __real_sub_00469970(void);
extern void __real_sub_00469A90(void);
extern void __real_sub_00469B20(void);
extern void __real_sub_00468770(void);
extern void __real_sub_0040A490(void);
extern void sub_0042AB00(void);

#define DOOR_LOAD_WAIT_CAP_FRAMES 180

static volatile int g_room_load_done = 1;
static volatile int g_room_load_busy = 0;

static int re3_can_return_to_title(const char **reason_out) {
    if (!g_mem_base) {
        if (reason_out) *reason_out = "NOT READY";
        return 0;
    }
    uint32_t game_flags = rd32(gptr(0x00A5BA20u));
    uint32_t sys_flags  = rd32(gptr(0x00A610FCu));
    if (re3_movie_is_playing() || (game_flags & 0x00010000u)) {
        if (reason_out) *reason_out = "SKIP MOVIE FIRST";
        return 0;
    }
    if (g_room_load_busy || !g_room_load_done ||
        (sys_flags & 0x00000800u) || (game_flags & 0x00800000u)) {
        if (reason_out) *reason_out = "LOADING ROOM...";
        return 0;
    }
    if (game_flags & 0x00040000u) {
        if (reason_out) *reason_out = "SAVING / LOADING...";
        return 0;
    }
    if (rd32(gptr(0x00A5BD94u)) == 0u && (game_flags & 0x08000000u) == 0u) {
        if (reason_out) *reason_out = "ALREADY AT TITLE";
        return 0;
    }
    if (reason_out) *reason_out = "";
    return 1;
}

void re3_game_menu_run(int use_ext2, int *aspect_mode_io) {
    int cursor = 0;
    int confirm_mode = 0;
    int confirm_yes = 0;
    int prev_cross = 1;
    int prev_circle = 1;
    int prev_start = 1;
    int prev_up = 1;
    int prev_down = 1;
    int prev_left = 1;
    int prev_right = 1;
    int hold_up = 0;
    int hold_down = 0;

    hle_dsound_set_master(0.0f);
    vita_present_cheat_prepare();

    for (;;) {
        const char *reason = "";
        int can_reset = re3_can_return_to_title(&reason);
        int cur_aspect = aspect_mode_io ? *aspect_mode_io : 0;

        vita_present_game_menu_frame(cursor, cur_aspect, can_reset, reason,
                                     confirm_mode, confirm_yes);

        SceCtrlData pad;
        memset(&pad, 0, sizeof pad);
        int rc = use_ext2 ? sceCtrlPeekBufferPositiveExt2(0, &pad, 1)
                          : sceCtrlPeekBufferPositive(0, &pad, 1);
        if (rc < 0) continue;

        uint32_t btn = pad.buttons;
        int cross  = (btn & SCE_CTRL_CROSS) != 0;
        int circle = (btn & SCE_CTRL_CIRCLE) != 0;
        int start  = (btn & SCE_CTRL_START) != 0;
        int up     = (btn & SCE_CTRL_UP) != 0    || ((int)pad.ly - 128) < -60;
        int down   = (btn & SCE_CTRL_DOWN) != 0  || ((int)pad.ly - 128) > 60;
        int left   = (btn & SCE_CTRL_LEFT) != 0  || ((int)pad.lx - 128) < -60;
        int right  = (btn & SCE_CTRL_RIGHT) != 0 || ((int)pad.lx - 128) > 60;

        if (confirm_mode) {
            if ((circle && !prev_circle) || (start && !prev_start)) {
                confirm_mode = 0;
                confirm_yes = 0;
            } else if ((left && !prev_left) || (right && !prev_right)) {
                confirm_yes ^= 1;
            } else if (cross && !prev_cross) {
                if (confirm_yes) {
                    const char *chk_reason = "";
                    if (re3_can_return_to_title(&chk_reason)) {
                        g_skip_next_title_fmv = 1;
                        wr32(gptr(0x00A5BA20u), rd32(gptr(0x00A5BA20u)) | 0x00200000u);
#if RE3_VITA_ENABLE_LOG
                        fprintf(stderr, "[menu] return to title triggered (0x00A5BA20 |= 0x200000)\n");
                        fflush(stderr);
#endif
                        break;
                    }
                    confirm_mode = 0;
                    confirm_yes = 0;
                } else {
                    confirm_mode = 0;
                    confirm_yes = 0;
                }
            }
        } else {
            if ((circle && !prev_circle) || (start && !prev_start)) {
                break;
            }

            if (up) {
                if (!prev_up || (hold_up >= 12 && (hold_up % 4) == 0)) {
                    cursor = (cursor + 3) % 4;
                }
                hold_up++;
            } else {
                hold_up = 0;
            }

            if (down) {
                if (!prev_down || (hold_down >= 12 && (hold_down % 4) == 0)) {
                    cursor = (cursor + 1) % 4;
                }
                hold_down++;
            } else {
                hold_down = 0;
            }

            if (cursor == 2 && aspect_mode_io) {
                if (left && !prev_left) {
                    *aspect_mode_io = (*aspect_mode_io + 2) % 3;
                    vita_present_set_aspect(*aspect_mode_io);
                } else if (right && !prev_right) {
                    *aspect_mode_io = (*aspect_mode_io + 1) % 3;
                    vita_present_set_aspect(*aspect_mode_io);
                }
            }

            if (cross && !prev_cross) {
                if (cursor == 0) {
                    break;
                } else if (cursor == 1) {
                    if (can_reset) {
                        confirm_mode = 1;
                        confirm_yes = 0;
                    }
                } else if (cursor == 2 && aspect_mode_io) {
                    *aspect_mode_io = (*aspect_mode_io + 1) % 3;
                    vita_present_set_aspect(*aspect_mode_io);
                } else if (cursor == 3) {
                    re3_cheats_menu_run_inner(use_ext2, 0);
                    prev_cross = 1;
                    prev_circle = 1;
                    prev_start = 1;
                    prev_up = 1;
                    prev_down = 1;
                    prev_left = 1;
                    prev_right = 1;
                    hold_up = 0;
                    hold_down = 0;
                    continue;
                }
            }
        }

        prev_cross = cross;
        prev_circle = circle;
        prev_start = start;
        prev_up = up;
        prev_down = down;
        prev_left = left;
        prev_right = right;
    }

    re3_cheats_on_resume();
    hle_dsound_set_master(1.0f);
}
static int g_in_door_wait = 0;
static int g_door_wait_frames = 0;
static int g_door_x_deferred = 0;
static int g_door_x_masked = 0;

static void door_skip_yield_1(void) {
    uint32_t saved_esp = g_esp;
    uint32_t saved_cur = g_cur_func;
    g_esp -= 4u;
    wr32(gptr(g_esp), 1u);
    g_esp -= 4u;
    wr32(gptr(g_esp), 0xDEAD0000u);
    sub_0042AB00();
    g_esp = saved_esp;
    g_cur_func = saved_cur;
}

void __wrap_sub_004696D0(void) {
    g_room_load_done = 0;
    g_door_wait_frames = 0;
    g_door_x_deferred = 0;
    g_door_x_masked = 0;
    __real_sub_004696D0();
}

void __wrap_sub_00468770(void) {
    g_room_load_busy = 1;
    __real_sub_00468770();
    g_room_load_busy = 0;
    g_room_load_done = 1;
}

void __wrap_sub_00469A90(void) {
    __real_sub_00469A90();
    if (!g_in_door_wait || !g_mem_base) {
        return;
    }
    g_door_wait_frames++;
    int still_loading = (!g_room_load_done || g_room_load_busy ||
                         (rd32(gptr(0x00A610FCu)) & 0x800u)) &&
                        (g_door_wait_frames < DOOR_LOAD_WAIT_CAP_FRAMES);
    uint8_t btn = rd8(gptr(0x00A5B9FCu));
    if (still_loading) {
        if (btn & 0x80u) {
            g_door_x_deferred = 1;
            g_door_x_masked = 1;
            wr8(gptr(0x00A5B9FCu), (uint8_t)(btn & ~0x80u));
        }
    } else if (g_door_x_deferred) {
        g_door_x_deferred = 0;
        wr16(gptr(0x00A61130u), 0u);
        wr8(gptr(0x00A4BB69u), 0u);
    }
}

void __wrap_sub_00469B20(void) {
    if (g_door_x_masked && g_mem_base) {
        wr8(gptr(0x00A5B9FCu), (uint8_t)(rd8(gptr(0x00A5B9FCu)) | 0x80u));
        g_door_x_masked = 0;
    }
    __real_sub_00469B20();
}

void __wrap_sub_00469970(void) {
    if (!g_mem_base) {
        __real_sub_00469970();
        return;
    }
    if (!g_cheats[RE3_CHEAT_DOOR_SKIP]) {
        g_in_door_wait = 1;
        g_door_wait_frames = 0;
        g_door_x_deferred = 0;
        g_door_x_masked = 0;
        __real_sub_00469970();
        if (g_door_x_masked) {
            wr8(gptr(0x00A5B9FCu), (uint8_t)(rd8(gptr(0x00A5B9FCu)) | 0x80u));
            g_door_x_masked = 0;
        }
        g_in_door_wait = 0;
        g_door_x_deferred = 0;
        return;
    }
    while (rd32(gptr(0x00A5BA20u)) & 0x800000u) {
        door_skip_yield_1();
    }
    uint32_t obj = rd32(gptr(0x00A34CC0u));
    if (obj && !(rd8(gptr(obj + 0xC1u)) & 0x40u)) {
        wr8(gptr(0x00A61A54u), 1u);
    }
    if (rd8(gptr(0x00A4BB69u)) != 0u) {
        int frames = 0;
        do {
            door_skip_yield_1();
            frames++;
        } while (frames < DOOR_LOAD_WAIT_CAP_FRAMES &&
                 (!g_room_load_done || g_room_load_busy ||
                  (rd32(gptr(0x00A610FCu)) & 0x800u)));
        wr16(gptr(0x00A61130u), 0u);
        wr8(gptr(0x00A4BB69u), 0u);
        door_skip_yield_1();
    }
    g_esp += 4u;
}

void __wrap_sub_0040A490(void) {
    __real_sub_0040A490();
    if (g_eax >= 0x10u && g_eax != 0xFFFFFFFFu) {
#if RE3_VITA_ENABLE_DIAG_LOG
        static uint32_t s_clamp_hits;
        if (++s_clamp_hits <= 16u || (s_clamp_hits & 63u) == 0u) {
            fprintf(stderr, "[snd-guard] sub_0040A490 returned 0x%08X -> clamped to -1 (hits=%u)\n",
                    g_eax, s_clamp_hits);
            fflush(stderr);
        }
#endif
        g_eax = 0xFFFFFFFFu;
    }
}

extern void __real_sub_00411560(void);
extern void __real_sub_004110F0(void);

static inline recomp_func_t resolve_guest_or_import(uint32_t va) {
    if (!va) return NULL;
    recomp_func_t fn = recomp_lookup(va);
    if (!fn) fn = recomp_lookup_import(va);
    return fn;
}

/* Replace sub_00411560's unused malloc(bytes)/free() with direct Lock -> memcpy -> Unlock. */
void __wrap_sub_00411560(void) {
    if (!g_mem_base) {
        __real_sub_00411560();
        return;
    }
    uint32_t saved_esp = g_esp;
    uint32_t saved_cur = g_cur_func;
    uint32_t saved_ebx = g_ebx;
    uint32_t saved_ebp = g_ebp;
    uint32_t saved_esi = g_esi;
    uint32_t saved_edi = g_edi;

    uint32_t self  = g_ecx;
    uint32_t dsbuf = rd32(gptr(saved_esp + 4u));
    uint32_t src   = rd32(gptr(saved_esp + 8u));
    uint32_t bytes = rd32(gptr(saved_esp + 12u));

    if (rd32(gptr(self + 4u)) == 0u) {
        g_eax = 1u;
        g_esp = saved_esp + 16u;
        return;
    }
    if (!dsbuf || !src || bytes == 0u) {
        g_eax = 0u;
        g_esp = saved_esp + 16u;
        return;
    }

    uint32_t out_base = saved_esp - 16u;
    uint32_t p1_va = out_base + 0u;
    uint32_t n1_va = out_base + 4u;
    uint32_t p2_va = out_base + 8u;
    uint32_t n2_va = out_base + 12u;
    wr32(gptr(p1_va), 0u);
    wr32(gptr(n1_va), 0u);
    wr32(gptr(p2_va), 0u);
    wr32(gptr(n2_va), 0u);

    uint32_t vtbl = rd32(gptr(dsbuf));
    recomp_func_t lock_fn = vtbl ? resolve_guest_or_import(rd32(gptr(vtbl + 0x2Cu))) : NULL;
    if (!lock_fn) {
        g_esp = saved_esp;
        g_cur_func = saved_cur;
        __real_sub_00411560();
        return;
    }

    /* IDirectSoundBuffer::Lock(this, 0, bytes, &p1, &n1, &p2, &n2, 0) */
    uint32_t sp = out_base;
    sp -= 4u; wr32(gptr(sp), 0u);
    sp -= 4u; wr32(gptr(sp), n2_va);
    sp -= 4u; wr32(gptr(sp), p2_va);
    sp -= 4u; wr32(gptr(sp), n1_va);
    sp -= 4u; wr32(gptr(sp), p1_va);
    sp -= 4u; wr32(gptr(sp), bytes);
    sp -= 4u; wr32(gptr(sp), 0u);
    sp -= 4u; wr32(gptr(sp), dsbuf);
    sp -= 4u; wr32(gptr(sp), 0xDEAD0000u);
    g_esp = sp;
    lock_fn();
    uint32_t hr = g_eax;
    if ((int32_t)hr < 0) {
        g_ebx = saved_ebx;
        g_ebp = saved_ebp;
        g_esi = saved_esi;
        g_edi = saved_edi;
        g_cur_func = saved_cur;
        g_eax = hr;
        g_esp = saved_esp + 16u;
        return;
    }

    uint32_t p1 = rd32(gptr(p1_va));
    uint32_t n1 = rd32(gptr(n1_va));
    uint32_t p2 = rd32(gptr(p2_va));
    uint32_t n2 = rd32(gptr(n2_va));
    uint32_t c1 = (n1 < bytes) ? n1 : bytes;
    if (p1 && c1) memcpy(gptr(p1), gptr(src), c1);
    uint32_t c2 = 0u;
    if (c1 < bytes && p2 && n2) {
        c2 = bytes - c1;
        if (c2 > n2) c2 = n2;
        memcpy(gptr(p2), gptr(src + c1), c2);
    }

    vtbl = rd32(gptr(dsbuf));
    recomp_func_t unlock_fn = vtbl ? resolve_guest_or_import(rd32(gptr(vtbl + 0x4Cu))) : NULL;
    if (unlock_fn) {
        /* IDirectSoundBuffer::Unlock(this, p1, c1, p2, c2) */
        sp = out_base;
        sp -= 4u; wr32(gptr(sp), c2);
        sp -= 4u; wr32(gptr(sp), p2);
        sp -= 4u; wr32(gptr(sp), c1);
        sp -= 4u; wr32(gptr(sp), p1);
        sp -= 4u; wr32(gptr(sp), dsbuf);
        sp -= 4u; wr32(gptr(sp), 0xDEAD0000u);
        g_esp = sp;
        unlock_fn();
    }

    g_ebx = saved_ebx;
    g_ebp = saved_ebp;
    g_esi = saved_esi;
    g_edi = saved_edi;
    g_cur_func = saved_cur;
    g_eax = 0u;
    g_esp = saved_esp + 16u;
}

/* sub_00411670 allocates slots 0..99 (0x64); clamp error codes (e.g. 0x80004005) to -1. */
void __wrap_sub_004110F0(void) {
    __real_sub_004110F0();
    if (g_eax >= 0x64u && g_eax != 0xFFFFFFFFu) {
#if RE3_VITA_ENABLE_DIAG_LOG
        static uint32_t s_clamp_hits;
        if (++s_clamp_hits <= 16u || (s_clamp_hits & 63u) == 0u) {
            fprintf(stderr, "[snd-guard] sub_004110F0 returned 0x%08X -> clamped to -1 (hits=%u)\n",
                    g_eax, s_clamp_hits);
            fflush(stderr);
        }
#endif
        g_eax = 0xFFFFFFFFu;
    }
}

/* ---- Cheat 6: Eagle 6.0 100% Critical (Magnum Promotion) ---- */
extern void __real_sub_00453050(void);

void __wrap_sub_00453050(void) {
    if (!g_cheats[RE3_CHEAT_EAGLE_CRIT] || !g_mem_base) {
        __real_sub_00453050();
        return;
    }
    uint32_t arg_sp = g_esp;
    uint32_t tbl = rd32(gptr(arg_sp + 8u));
    uint32_t wid = rd32(gptr(arg_sp + 12u));
    if (wid != 0x0Du || !tbl) {
        __real_sub_00453050();
        return;
    }
    /* Preserve Eagle 6.0's horizontal hit-cone spread (1024 at +0x04) while
     * promoting weapon_id 0x0D -> 0x05 (Magnum, natively 0 at +0x04). */
    uint16_t orig_mag_spread = rdu16(gptr(tbl + 0x84u));
    uint16_t eagle_spread = rdu16(gptr(tbl + 0x184u));
    wr16(gptr(tbl + 0x84u), eagle_spread);
    wr32(gptr(arg_sp + 12u), 5u);
    __real_sub_00453050();
    wr16(gptr(tbl + 0x84u), orig_mag_spread);
}

/* ---- Return-to-Title: skip opening FMV (movie 0x0C) and go straight to Title Screen ---- */
extern void __real_sub_0042F220(void);

void __wrap_sub_0042F220(void) {
    if (g_skip_next_title_fmv && g_mem_base) {
        uint32_t movie_id = rd32(gptr(g_esp + 4u));
        g_skip_next_title_fmv = 0;
        if (movie_id == 0x0Cu) {
#if RE3_VITA_ENABLE_LOG
            fprintf(stderr, "[menu] skipping title opening FMV (movie 0x0C) -> title screen\n");
            fflush(stderr);
#endif
            /* cdecl: pop return address only; caller cleans up the 4-byte arg */
            g_esp += 4u;
            return;
        }
    }
    __real_sub_0042F220();
}
