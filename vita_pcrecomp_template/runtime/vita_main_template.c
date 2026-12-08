/* vita_main_template.c - Parameterized PS Vita entry point for pcrecomp Win32 ports.
 *
 * INVARIANTS ENFORCED:
 * 1. ZERO scePowerSet*ClockFrequency() calls: respects stock clocks (333/111 MHz) and PSVshell.
 * 2. hle_mem_init() MUST run BEFORE vita_present_open() (vglInitExtended) so the contiguous
 *    guest MemBlock reserves low-fragmentation LPDDR2 before vitaGL allocates GPU pools.
 * 3. vita_present_open() MUST run BEFORE vita_input_init() and BEFORE guest boot.
 * 4. When RECOMP_VITA_ENABLE_LOG == 0 (default release build), ZERO log files are created on ux0:
 *    and ZERO sceIoSync("ux0:", 0) calls are emitted.
 */
#include "vita_port_config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#define SDL_MAIN_HANDLED
#include <SDL2/SDL.h>
#include <psp2/ctrl.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#if RECOMP_VITA_ENABLE_LOG
#include <psp2/rtc.h>
#define VITA_LOG(...)   do { fprintf(stderr, __VA_ARGS__); fflush(stderr); } while (0)
#define VITA_LOG_SYNC() do { fflush(stderr); sceIoSync("ux0:", 0); } while (0)
#else
#define VITA_LOG(...)   do { } while (0)
#define VITA_LOG_SYNC() do { } while (0)
#endif
#include "win32hle.h"
#include "host.h"

unsigned int sceUserMainThreadStackSize = VITA_MAIN_STACK_SIZE;
unsigned int _newlib_heap_size_user     = VITA_NEWLIB_HEAP_SIZE;

/* Optional game-specific shim registration hook (override with strong symbol in game_shims.c) */
__attribute__((weak)) void vita_game_register_early_shims(void) {}
__attribute__((weak)) void vita_game_register_shims(void) {}
__attribute__((weak)) void vita_game_prepare_config(const char *game_dir) { (void)game_dir; }

static char g_dir[512];
static char g_exe[128];

static int file_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static void mkdir_p(const char *path) {
    sceIoMkdir(path, 0777);
}

/* Load optional KEY=VALUE overrides from <data_dir>/<tag>.env */
static void load_env(void) {
    char path[600], line[512];
    snprintf(path, sizeof path, "%s/%s.env", g_dir, VITA_GAME_TAG);
    FILE *f = fopen(path, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *eq = strchr(line, '=');
        if (line[0] == '#' || !eq) continue;
        *eq = 0;
        setenv(line, eq + 1, 1);
        VITA_LOG("[%s] env %s=%s\n", VITA_GAME_TAG, line, eq + 1);
    }
    fclose(f);
}

static int find_game(void) {
    static const char *const dirs[] = {
        VITA_DATA_DIR_UX0,
        VITA_DATA_DIR_UMA0,
        "app0:data",
        NULL
    };
    static const char *const exes[] = {
        VITA_PRIMARY_EXE,
        VITA_ALT_EXE,
        NULL
    };
    for (int d = 0; dirs[d]; d++) {
        for (int e = 0; exes[e]; e++) {
            char p[640];
            snprintf(p, sizeof p, "%s/%s", dirs[d], exes[e]);
            if (file_exists(p)) {
                snprintf(g_dir, sizeof g_dir, "%s", dirs[d]);
                snprintf(g_exe, sizeof g_exe, "%s", exes[e]);
                return 1;
            }
        }
    }
    return 0;
}

/* Minimal SDL2 fallback screen when user-supplied game data is missing */
static void show_missing_data_screen(void) {
    if (SDL_Init(SDL_INIT_VIDEO) != 0) return;
    SDL_Window *w = SDL_CreateWindow(VITA_GAME_TITLE, 0, 0, VITA_DISP_W, VITA_DISP_H, 0);
    SDL_Renderer *r = w ? SDL_CreateRenderer(w, -1, SDL_RENDERER_SOFTWARE) : NULL;
    if (!r) { SDL_Quit(); return; }
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
    for (int i = 0; i < 600; i++) {
        SDL_SetRenderDrawColor(r, 24, 10, 14, 255);
        SDL_RenderClear(r);
        SDL_Rect bar = { 80, 220, 800, 100 };
        SDL_SetRenderDrawColor(r, 180, 36, 36, 255);
        SDL_RenderFillRect(r, &bar);
        SDL_RenderPresent(r);
        SceCtrlData pad;
        memset(&pad, 0, sizeof pad);
        sceCtrlPeekBufferPositive(0, &pad, 1);
        if (pad.buttons & (SCE_CTRL_CROSS | SCE_CTRL_START)) break;
        SDL_Delay(16);
    }
    SDL_DestroyRenderer(r);
    SDL_DestroyWindow(w);
    SDL_Quit();
}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;

    /* Stock clock policy: NEVER call scePowerSetArmClockFrequency / scePowerSetGpuClockFrequency. */
    SDL_SetMainReady();

    mkdir_p("ux0:data");
    mkdir_p(VITA_DATA_DIR_UX0);
    {
        char saves[600];
        snprintf(saves, sizeof saves, "%s/%s", VITA_DATA_DIR_UX0, VITA_SAVES_SUBDIR);
        mkdir_p(saves);
    }

    if (!find_game()) {
        show_missing_data_screen();
        sceKernelExitProcess(1);
        return 1;
    }

#if RECOMP_VITA_ENABLE_LOG
    char log_path[600];
    SceDateTime dt;
    if (sceRtcGetCurrentClockLocalTime(&dt) >= 0) {
        snprintf(log_path, sizeof log_path, "%s/%s_%04u%02u%02u_%02u%02u%02u.log",
                 VITA_DATA_DIR_UX0, VITA_GAME_TAG,
                 (unsigned)dt.year, (unsigned)dt.month, (unsigned)dt.day,
                 (unsigned)dt.hour, (unsigned)dt.minute, (unsigned)dt.second);
    } else {
        snprintf(log_path, sizeof log_path, "%s/%s.log", VITA_DATA_DIR_UX0, VITA_GAME_TAG);
    }
    freopen(log_path, "w", stderr);
    setvbuf(stderr, NULL, _IONBF, 0);
    VITA_LOG("[%s] PS Vita debug build (log=%s)\n", VITA_GAME_TAG, log_path);
    VITA_LOG_SYNC();
#endif

    load_env();
    vita_game_prepare_config(g_dir);

    char exe[640], cmd[160];
    snprintf(exe, sizeof exe, "%s/%s", g_dir, g_exe);
    snprintf(cmd, sizeof cmd, "C:\\%s", g_exe);

    /* Step 1: Reserve contiguous guest MemBlock BEFORE vitaGL initializes. */
    hle_mem_init();

    /* Step 2: Register Win32 HLE + game shims. */
    vita_game_register_early_shims();
    recomp_host_init();
    vita_game_register_shims();
    hle_set_drive('c', g_dir);
    hle_set_command_line(cmd);

    /* Step 3: Initialize vitaGL presenter (sets up GPU pools + GC on Core 2). */
    vita_present_open();

    /* Step 4: Configure aspect ratio (default 4:3) and Vita pad + touch-mouse input. */
    const char *aspect = getenv("VITA_ASPECT");
    int fit = (aspect && !strcmp(aspect, "stretch")) ? 1
            : (aspect && !strcmp(aspect, "zoom"))    ? 2 : 0;
    vita_present_set_aspect(fit);
    vita_input_set_aspect(fit);
    vita_input_init();

    if (getenv("VITA_TRACE")) win32hle_trace = 1;

    VITA_LOG("[%s] booting %s...\n", VITA_GAME_TAG, exe);
    VITA_LOG_SYNC();
    if (recomp_host_boot_permissive(exe)) {
        VITA_LOG("[%s] boot failed: %s\n", VITA_GAME_TAG, exe);
        VITA_LOG_SYNC();
        sceKernelExitProcess(2);
        return 2;
    }

    VITA_LOG("[%s] entering game loop...\n", VITA_GAME_TAG);
    VITA_LOG_SYNC();
    int rc = (int)recomp_host_run();
    VITA_LOG("[%s] game returned %d\n", VITA_GAME_TAG, rc);
    sceKernelExitProcess(rc);
    return rc;
}
