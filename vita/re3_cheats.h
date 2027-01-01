/* re3_cheats.h - PS Vita in-game cheat menu & runtime hooks for Resident Evil 3. */
#ifndef RE3_CHEATS_H
#define RE3_CHEATS_H

enum {
    RE3_CHEAT_INF_HP = 0,       /* 1. Infinite HP (keep at 200) */
    RE3_CHEAT_CLEAR_STATUS,     /* 2. Clear status ailment (cure poison) */
    RE3_CHEAT_CRAFT_ENHANCED,   /* 3. Max ammo crafting proficiency (keep normal/enhanced choice) */
    RE3_CHEAT_RANK_FREEZE,      /* 4. Rank: 0 saves & freeze clear time */
    RE3_CHEAT_DOOR_SKIP,        /* 5. Door skip On / Off */
    RE3_CHEAT_EAGLE_CRIT,       /* 6. Eagle 6.0 100% critical (Magnum) */
    RE3_CHEAT_COUNT
};

void re3_cheats_init(void);
int  re3_cheat_enabled(int id);
void re3_cheat_toggle(int id);
const char *re3_cheat_label(int id);
void re3_cheats_tick(void);
void re3_cheats_on_resume(void);
void re3_cheats_menu_run(int use_ext2);
void re3_game_menu_run(int use_ext2, int *aspect_mode_io);

/* Implemented in vita_present.c */
int  vita_present_can_pause_cheat(void);
void vita_present_cheat_prepare(void);
void vita_present_cheat_frame(int cursor, const int *enabled, int count);
void vita_present_game_menu_frame(int cursor, int aspect_mode, int can_reset,
                                  const char *reset_reason, int confirm_mode, int confirm_yes);

#endif /* RE3_CHEATS_H */
