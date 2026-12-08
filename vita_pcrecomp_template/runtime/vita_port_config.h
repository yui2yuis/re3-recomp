/* vita_port_config.h - Parameterized compile-time configuration for a Win32 -> PS Vita pcrecomp port.
 *
 * AI-AGENT CONTRACT:
 *   Edit ONLY this header (or override via -D flags in build_vita.sh / CMakeLists.txt)
 *   before modifying any shared runtime C file.
 */
#ifndef VITA_PORT_CONFIG_H
#define VITA_PORT_CONFIG_H

/* Release builds MUST default to 0: no ux0: log file creation, no 500 Hz hot-PC sampler thread. */
#ifndef RECOMP_VITA_ENABLE_LOG
#define RECOMP_VITA_ENABLE_LOG 0
#endif

/* Application identity & user-supplied data layout on PS Vita */
#ifndef VITA_GAME_TITLE
#define VITA_GAME_TITLE         "Win32 Game"
#endif
#ifndef VITA_GAME_TAG
#define VITA_GAME_TAG           "game"
#endif
#ifndef VITA_DATA_DIR_UX0
#define VITA_DATA_DIR_UX0       "ux0:data/" VITA_GAME_TAG
#endif
#ifndef VITA_DATA_DIR_UMA0
#define VITA_DATA_DIR_UMA0      "uma0:data/" VITA_GAME_TAG
#endif
#ifndef VITA_PRIMARY_EXE
#define VITA_PRIMARY_EXE        "Game.exe"
#endif
#ifndef VITA_ALT_EXE
#define VITA_ALT_EXE            "Game_PC.exe"
#endif
#ifndef VITA_SAVES_SUBDIR
#define VITA_SAVES_SUBDIR       "saves"
#endif

/* Guest logical framebuffer & aspect defaults */
#ifndef VITA_GUEST_W
#define VITA_GUEST_W            640
#endif
#ifndef VITA_GUEST_H
#define VITA_GUEST_H            480
#endif

/* Native PS Vita display dimensions */
#define VITA_DISP_W             960
#define VITA_DISP_H             544

/* 4:3 pillarboxed viewport on 960x544: round(544 * 4 / 3) = 726, x = (960 - 726) / 2 = 117 */
#define VITA_VP_43_X            117
#define VITA_VP_43_Y            0
#define VITA_VP_43_W            726
#define VITA_VP_43_H            544

/* VBlank swap interval: 2 = 30 FPS cap (recommended for 30Hz Win9x/PS1-era ports), 1 = 60 FPS */
#ifndef VITA_SWAP_INTERVAL
#define VITA_SWAP_INTERVAL      2
#endif

/* Hardware MSAA mode: SCE_GXM_MULTISAMPLE_4X (on-chip PowerVR SGX543MP4+, near-zero cost) or _NONE */
#ifndef VITA_MSAA_MODE
#define VITA_MSAA_MODE          SCE_GXM_MULTISAMPLE_4X
#endif

/* vitaGL pool sizes (keep uncached default pools; NEVER enable vglUseCachedMem) */
#ifndef VITA_VGL_VERTEX_POOL
#define VITA_VGL_VERTEX_POOL    (2 * 1024 * 1024)
#endif
#ifndef VITA_VGL_VRAM_POOL
#define VITA_VGL_VRAM_POOL      (16 * 1024 * 1024)
#endif

/* Main-thread stack & newlib heap (leave room for eboot.bin + vitaGL + contiguous guest MemBlock) */
#ifndef VITA_MAIN_STACK_SIZE
#define VITA_MAIN_STACK_SIZE    (6 * 1024 * 1024)
#endif
#ifndef VITA_NEWLIB_HEAP_SIZE
#define VITA_NEWLIB_HEAP_SIZE   (48 * 1024 * 1024)
#endif

/* Touch-to-mouse support for mouse-driven Win9x RPG/SRPG/adventure titles (e.g. The Tempest) */
#ifndef VITA_ENABLE_TOUCH_MOUSE
#define VITA_ENABLE_TOUCH_MOUSE 1
#endif

/* Shared runtime entry points implemented across runtime/*.c */
int  vita_present_open(void);
void vita_present_set_aspect(int fit);
void vita_present_get_viewport(int *x, int *y, int *w, int *h);
void vita_input_init(void);
void vita_input_set_aspect(int fit);

#endif /* VITA_PORT_CONFIG_H */
