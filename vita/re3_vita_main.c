/* re3_vita_main.c - PS Vita gameplay-only host for statically recompiled Resident Evil 3.
 *
 * Displays only the game screen on the PS Vita 960x544 display (no mobile HUD,
 * no dual-screen tracker, no touch overlays) with native PS Vita controller input.
 *
 * Game files (from the user's GOG Resident Evil 3 PC install):
 *   ux0:data/re3/
 *     Bio3_PC.exe (or ResidentEvil3.exe)
 *     Rofs1.dat .. Rofs15.dat
 *     bio3.ini
 *     zmovie/*.dat
 *     saves/
 */
#ifndef RE3_VITA_ENABLE_LOG
#define RE3_VITA_ENABLE_LOG 0
#endif
#ifndef RE3_VITA_ENABLE_DIAG_LOG
#define RE3_VITA_ENABLE_DIAG_LOG RE3_VITA_ENABLE_LOG
#endif
#ifndef RE3_VITA_ENABLE_SNAP
#define RE3_VITA_ENABLE_SNAP 0
#endif
#ifndef RE3_VITA_ENABLE_PERF
#define RE3_VITA_ENABLE_PERF RE3_VITA_ENABLE_LOG
#endif
#ifndef RE3_VITA_ENABLE_HOT
#define RE3_VITA_ENABLE_HOT RE3_VITA_ENABLE_LOG
#endif

#include <signal.h>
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
#if RE3_VITA_ENABLE_LOG
#include <psp2/rtc.h>
#endif
#if RE3_VITA_ENABLE_DIAG_LOG
#define VITA_LOG(...)      do { fprintf(stderr, __VA_ARGS__); fflush(stderr); } while (0)
#define VITA_LOG_SYNC()    do { fflush(stderr); sceIoSync("ux0:", 0); } while (0)
#else
#define VITA_LOG(...)      do { } while (0)
#define VITA_LOG_SYNC()    do { } while (0)
#endif
#include "win32hle.h"
#include "host.h"

/* Reserve generous stack for lifted code on the main thread, and 128 MB
 * newlib heap so DirectSound BGM PCM buffers fit on the host heap. */
unsigned int sceUserMainThreadStackSize = 6 * 1024 * 1024;
unsigned int _newlib_heap_size_user     = 128 * 1024 * 1024;

extern const win32hle_shim re3_shims[], re3_diag_shims[], re3_early_shims[]; /* re3_shims.c */
void re3_vita_pad_init(void);                                                /* re3_vita_pad.c */
void re3_vita_pad_set_aspect(int fit);                                       /* re3_vita_pad.c */
void re3_movie_init(void);                                                   /* re3_movie.c */
int  vita_present_open(void);                                                /* vita_present.c */
void vita_present_set_aspect(int fit);                                       /* vita_present.c */

static char g_dir[512];
static char g_exe[64];

extern ptrdiff_t g_mem_base;
extern uint32_t g_esp, g_cur_func;
extern const char *g_cur_import;
extern uint32_t g_call_ring[16];
extern uint32_t g_call_ring_idx;

static volatile sig_atomic_t g_in_fault_dump;

static void re3_format_room_name(char *buf, size_t sz) {
    if (!g_mem_base) {
        snprintf(buf, sz, "unmapped");
        return;
    }
    const uint8_t *base = (const uint8_t *)g_mem_base;
    int16_t stage = *(const int16_t *)(base + 0x00A61146u);
    int16_t room  = *(const int16_t *)(base + 0x00A61148u);
    if (stage >= 0 && stage < 15 && room >= 0 && room <= 0xFF) {
        const uint8_t *hex_lut = base + 0x0051AFD0u;
        char c0 = (char)hex_lut[1 + stage];
        char c1 = (char)hex_lut[(room >> 4) & 0xF];
        char c2 = (char)hex_lut[room & 0xF];
        snprintf(buf, sz, "R%c%c%c (stage=%d room=0x%02X)", c0, c1, c2, (int)stage, (unsigned)room);
    } else {
        snprintf(buf, sz, "stage=%d room=0x%04X", (int)stage, (unsigned)(uint16_t)room);
    }
}

void re3_dump_call_ring(const char *reason) {
    uint32_t idx = g_call_ring_idx;
    fprintf(stderr, "[call-ring] reason=%s g_cur_func=0x%08X g_cur_import=%s g_esp=0x%08X recent16(old->new):",
            reason ? reason : "?", g_cur_func, g_cur_import ? g_cur_import : "none", g_esp);
    for (uint32_t k = 0; k < 16u; k++) {
        uint32_t va = g_call_ring[(idx + k) & 15u];
        fprintf(stderr, " %08X", va);
    }
    fprintf(stderr, "\n");
    fflush(stderr);
    sceIoSync("ux0:", 0);
}

volatile uint32_t g_esp_drift_hits = 0;
const char *g_esp_drift_last_site = "none";
int32_t g_esp_drift_last_delta = 0;

void re3_log_esp_drift(const char *site, uint32_t saved_esp, uint32_t drifted_esp) {
    g_esp_drift_hits++;
    g_esp_drift_last_site = site ? site : "?";
    g_esp_drift_last_delta = (int32_t)(drifted_esp - saved_esp);
    char room_buf[64];
    re3_format_room_name(room_buf, sizeof room_buf);
    fprintf(stderr, "[esp-guard] DRIFT corrected at %s room=%s saved_esp=0x%08X drifted=0x%08X delta=%d\n",
            site ? site : "?", room_buf, saved_esp, drifted_esp, (int32_t)(drifted_esp - saved_esp));
    re3_dump_call_ring("esp_drift");
}

static void vita_on_alloc_fail(const char *what, uint32_t n) {
    static uint32_t s_oom_hits = 0;
    s_oom_hits++;
    hle_vm_stats_t st;
    hle_vm_get_stats(&st);
    char room_buf[64];
    re3_format_room_name(room_buf, sizeof room_buf);
    fprintf(stderr,
            "[oom] #%u what=%s req=%u room=%s g_cur_func=0x%08X arena_total=%u used=%u free=%u largest_free=%u ranges=%u/%u\n",
            s_oom_hits, what ? what : "?", n, room_buf, g_cur_func,
            st.total_bytes, st.used_bytes, st.free_bytes, st.largest_free,
            st.range_count, st.max_ranges);
    if (st.top_count > 0u) {
        fprintf(stderr, "[oom] top_ranges:");
        for (uint32_t i = 0u; i < st.top_count; i++) {
            fprintf(stderr, " 0x%08X(%u)", st.top[i].lo, st.top[i].size);
        }
        fprintf(stderr, "\n");
    }
    fflush(stderr);
    if (s_oom_hits <= 8u || (s_oom_hits & 63u) == 0u) {
        sceIoSync("ux0:", 0);
    }
}

static void fault_signal_handler(int sig) {
    signal(sig, SIG_DFL);
    if (g_in_fault_dump) {
        raise(sig);
        return;
    }
    g_in_fault_dump = 1;
    char room_buf[64];
    re3_format_room_name(room_buf, sizeof room_buf);
    fprintf(stderr, "[exception] signal=%d room=%s g_cur_func=0x%08X g_cur_import=%s g_esp=0x%08X\n",
            sig, room_buf, g_cur_func, g_cur_import ? g_cur_import : "none", g_esp);
    re3_dump_call_ring("exception");
    raise(sig);
}

static void install_fault_handlers(void) {
#ifdef SIGSEGV
    signal(SIGSEGV, fault_signal_handler);
#endif
#ifdef SIGBUS
    signal(SIGBUS, fault_signal_handler);
#endif
#ifdef SIGILL
    signal(SIGILL, fault_signal_handler);
#endif
#ifdef SIGFPE
    signal(SIGFPE, fault_signal_handler);
#endif
#ifdef SIGABRT
    signal(SIGABRT, fault_signal_handler);
#endif
}

static int file_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static void mkdir_p(const char *path) {
    sceIoMkdir(path, 0777);
}

/* Load optional KEY=VALUE switches from ux0:data/re3/re3.env */
static void load_env(void) {
    char path[600], line[512];
    snprintf(path, sizeof path, "%s/re3.env", g_dir);
    FILE *f = fopen(path, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *eq = strchr(line, '=');
        if (line[0] == '#' || !eq) continue;
        *eq = 0;
        setenv(line, eq + 1, 1);
        VITA_LOG("[re3] env %s=%s\n", line, eq + 1);
    }
    fclose(f);
}

/* Ensure bio3.ini exists and uses 640x480 for optimal PS Vita performance
 * (unless RE3_HIGHRES=1 is set in re3.env). */
static void ensure_bio3_ini(void) {
    char path[600];
    snprintf(path, sizeof path, "%s/bio3.ini", g_dir);
    if (!file_exists(path)) {
        FILE *f = fopen(path, "wb");
        if (!f) return;
        fprintf(f,
            "[General]\r\n"
            "Save=.\\saves\r\n"
            "Regist=.\\regist.txt\r\n"
            "Movie=.\\zmovie\r\n");
        for (int i = 1; i <= 15; i++)
            fprintf(f, "Rofs%d=.\\rofs%d.dat\r\n", i, i);
        fprintf(f,
            "\r\n[Keyboard]\r\n"
            "Key1=200,72\r\nKey2=208,80\r\nKey3=203,75\r\nKey4=205,77\r\nKey5=\r\n"
            "Key6=47\r\nKey7=50\r\nKey8=48\r\nKey9=31\r\nKeyA=45\r\n"
            "KeyB=16\r\nKeyC=44\r\nKeyD=57,46,28\r\nKeyE=\r\n"
            "\r\n[Video]\r\n"
            "DisableMovie=off\r\nDisableAlpha=off\r\nDisableLinear=on\r\n"
            "DisableSpecular=on\r\nTextureAdjust=off\r\nMode=Fullscreen\r\n"
            "\r\n[Fullscreen]\r\n"
            "Driver=NULL\r\nDevice=0ed36e48aa64fc1118f600000c0251e6\r\n"
            "Width=640\r\nHeight=480\r\nBPP=16\r\n"
            "\r\n[Sound]\r\nDevice=NULL\r\nSEvol=49150\r\nBGMvol=49150\r\n");
        fclose(f);
        VITA_LOG("[re3] created default Vita bio3.ini (640x480 RGB565)\n");
        return;
    }

    if (getenv("RE3_KEEP_INI")) return;

    /* Ensure 640x480 16-bit RGB565 and DisableLinear=on for PS Vita speed */
    FILE *in = fopen(path, "rb");
    if (!in) return;
    fseek(in, 0, SEEK_END);
    long sz = ftell(in);
    fseek(in, 0, SEEK_SET);
    if (sz <= 0 || sz > 65536) { fclose(in); return; }
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(in); return; }
    size_t n = fread(buf, 1, (size_t)sz, in);
    fclose(in);
    buf[n] = 0;

    char *out = (char *)malloc(n + 256);
    if (!out) { free(buf); return; }
    size_t o = 0;
    int in_fs = 0, in_vid = 0, changed = 0;
    char *p = buf;
    while (*p) {
        char *eol = p;
        while (*eol && *eol != '\r' && *eol != '\n') eol++;
        size_t len = (size_t)(eol - p);
        if (len > 0 && p[0] == '[') {
            in_fs = (len >= 12 && strncasecmp(p, "[Fullscreen]", 12) == 0);
            in_vid = (len >= 7 && strncasecmp(p, "[Video]", 7) == 0);
        }
        if (in_fs && len > 6 && strncasecmp(p, "Width=", 6) == 0 && atoi(p + 6) > 640) {
            o += (size_t)sprintf(out + o, "Width=640\r\n");
            changed = 1;
        } else if (in_fs && len > 7 && strncasecmp(p, "Height=", 7) == 0 && atoi(p + 7) > 480) {
            o += (size_t)sprintf(out + o, "Height=480\r\n");
            changed = 1;
        } else if (in_fs && len > 4 && strncasecmp(p, "BPP=", 4) == 0 && atoi(p + 4) != 16) {
            o += (size_t)sprintf(out + o, "BPP=16\r\n");
            changed = 1;
        } else if (in_vid && len >= 14 && strncasecmp(p, "DisableLinear=", 14) == 0 && strncasecmp(p + 14, "on", 2) != 0) {
            o += (size_t)sprintf(out + o, "DisableLinear=on\r\n");
            changed = 1;
        } else if (in_vid && len >= 16 && strncasecmp(p, "DisableSpecular=", 16) == 0 && strncasecmp(p + 16, "on", 2) != 0) {
            o += (size_t)sprintf(out + o, "DisableSpecular=on\r\n");
            changed = 1;
        } else {
            memcpy(out + o, p, len);
            o += len;
            out[o++] = '\r';
            out[o++] = '\n';
        }
        p = eol;
        while (*p == '\r' || *p == '\n') p++;
    }
    if (changed) {
        FILE *f = fopen(path, "wb");
        if (f) {
            fwrite(out, 1, o, f);
            fclose(f);
            VITA_LOG("[re3] updated bio3.ini to 640x480 16-bit RGB565 (DisableLinear=on)\n");
        }
    }
    free(out);
    free(buf);
}

/* Locate the game folder and executable (Bio3_PC.exe or ResidentEvil3.exe). */
static int find_game(void) {
    static const char *const dirs[] = {
        "ux0:data/re3",
        "uma0:data/re3",
        "app0:data",
    };
    static const char *const exes[] = {
        "Bio3_PC.exe",
        "ResidentEvil3.exe",
    };
    char probe[600];
    for (size_t d = 0; d < sizeof dirs / sizeof dirs[0]; d++) {
        for (size_t e = 0; e < sizeof exes / sizeof exes[0]; e++) {
            snprintf(probe, sizeof probe, "%s/%s", dirs[d], exes[e]);
            if (file_exists(probe)) {
                snprintf(g_dir, sizeof g_dir, "%s", dirs[d]);
                snprintf(g_exe, sizeof g_exe, "%s", exes[e]);
                return 1;
            }
        }
    }
    return 0;
}

/* Minimal 5x7 bitmap text renderer for a clean error screen if game data is missing. */
static const uint8_t k_font[][5] = {
    [' '-' '] = {0x00,0x00,0x00,0x00,0x00}, ['!'-' '] = {0x00,0x00,0x5F,0x00,0x00},
    ['('-' '] = {0x00,0x1C,0x22,0x41,0x00}, [')'-' '] = {0x00,0x41,0x22,0x1C,0x00},
    [','-' '] = {0x00,0x50,0x30,0x00,0x00}, ['-'-' '] = {0x08,0x08,0x08,0x08,0x08},
    ['.'-' '] = {0x00,0x60,0x60,0x00,0x00}, ['/'-' '] = {0x20,0x10,0x08,0x04,0x02},
    ['0'-' '] = {0x3E,0x51,0x49,0x45,0x3E}, ['1'-' '] = {0x00,0x42,0x7F,0x40,0x00},
    ['2'-' '] = {0x42,0x61,0x51,0x49,0x46}, ['3'-' '] = {0x21,0x41,0x45,0x4B,0x31},
    ['4'-' '] = {0x18,0x14,0x12,0x7F,0x10}, ['5'-' '] = {0x27,0x45,0x45,0x45,0x39},
    ['6'-' '] = {0x3C,0x4A,0x49,0x49,0x30}, ['7'-' '] = {0x01,0x71,0x09,0x05,0x03},
    ['8'-' '] = {0x36,0x49,0x49,0x49,0x36}, ['9'-' '] = {0x06,0x49,0x49,0x29,0x1E},
    [':'-' '] = {0x00,0x36,0x36,0x00,0x00}, ['_'-' '] = {0x40,0x40,0x40,0x40,0x40},
    ['A'-' '] = {0x7E,0x11,0x11,0x11,0x7E}, ['B'-' '] = {0x7F,0x49,0x49,0x49,0x36},
    ['C'-' '] = {0x3E,0x41,0x41,0x41,0x22}, ['D'-' '] = {0x7F,0x41,0x41,0x22,0x1C},
    ['E'-' '] = {0x7F,0x49,0x49,0x49,0x41}, ['F'-' '] = {0x7F,0x09,0x09,0x09,0x01},
    ['G'-' '] = {0x3E,0x41,0x49,0x49,0x7A}, ['H'-' '] = {0x7F,0x08,0x08,0x08,0x7F},
    ['I'-' '] = {0x00,0x41,0x7F,0x41,0x00}, ['J'-' '] = {0x20,0x40,0x41,0x3F,0x01},
    ['K'-' '] = {0x7F,0x08,0x14,0x22,0x41}, ['L'-' '] = {0x7F,0x40,0x40,0x40,0x40},
    ['M'-' '] = {0x7F,0x02,0x0C,0x02,0x7F}, ['N'-' '] = {0x7F,0x04,0x08,0x10,0x7F},
    ['O'-' '] = {0x3E,0x41,0x41,0x41,0x3E}, ['P'-' '] = {0x7F,0x09,0x09,0x09,0x06},
    ['Q'-' '] = {0x3E,0x41,0x51,0x21,0x5E}, ['R'-' '] = {0x7F,0x09,0x19,0x29,0x46},
    ['S'-' '] = {0x46,0x49,0x49,0x49,0x31}, ['T'-' '] = {0x01,0x01,0x7F,0x01,0x01},
    ['U'-' '] = {0x3F,0x40,0x40,0x40,0x3F}, ['V'-' '] = {0x1F,0x20,0x40,0x20,0x1F},
    ['W'-' '] = {0x3F,0x40,0x38,0x40,0x3F}, ['X'-' '] = {0x63,0x14,0x08,0x14,0x63},
    ['Y'-' '] = {0x07,0x08,0x70,0x08,0x07}, ['Z'-' '] = {0x61,0x51,0x49,0x45,0x43},
};

static void draw_str(SDL_Renderer *ren, int x, int y, int s, const char *str) {
    for (; *str; str++, x += 6 * s) {
        unsigned char c = (unsigned char)*str;
        if (c >= 'a' && c <= 'z') c = (unsigned char)(c - 32);
        if (c < ' ' || c > 'Z') continue;
        const uint8_t *g = k_font[c - ' '];
        for (int col = 0; col < 5; col++)
            for (int row = 0; row < 7; row++)
                if (g[col] & (1u << row)) {
                    SDL_Rect r = { x + col * s, y + row * s, s, s };
                    SDL_RenderFillRect(ren, &r);
                }
    }
}

static void show_error_screen(const char *title, const char *l1, const char *l2, const char *l3) {
    if (SDL_Init(SDL_INIT_VIDEO) != 0) return;
    SDL_Window *w = SDL_CreateWindow("RE3", 0, 0, 960, 544, SDL_WINDOW_SHOWN);
    SDL_Renderer *r = w ? SDL_CreateRenderer(w, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC) : NULL;
    if (!r) return;
    SceCtrlData pad;
    for (;;) {
        SDL_SetRenderDrawColor(r, 18, 12, 14, 255);
        SDL_RenderClear(r);
        SDL_SetRenderDrawColor(r, 220, 60, 60, 255);
        draw_str(r, 60, 90, 4, title);
        SDL_SetRenderDrawColor(r, 235, 235, 235, 255);
        draw_str(r, 60, 190, 3, l1);
        draw_str(r, 60, 240, 3, l2);
        draw_str(r, 60, 290, 3, l3);
        SDL_SetRenderDrawColor(r, 170, 170, 170, 255);
        draw_str(r, 60, 410, 3, "PRESS CROSS OR START TO EXIT");
        SDL_RenderPresent(r);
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

    /* Respect PS Vita default/stock clocks and external clock plugins (e.g. PSVshell). */
    SDL_SetMainReady();

    mkdir_p("ux0:data");
    mkdir_p("ux0:data/re3");
    mkdir_p("ux0:data/re3/saves");

    if (!find_game()) {
        show_error_screen(
            "RESIDENT EVIL 3 - DATA NOT FOUND",
            "COPY GOG PC GAME FILES TO UX0:DATA/RE3/",
            "REQUIRED: BIO3_PC.EXE, ROFS1-15.DAT,",
            "BIO3.INI, ZMOVIE/, SAVES/");
        sceKernelExitProcess(1);
        return 1;
    }

    /* Always open lightweight event-driven log with immediate flush; when RE3_VITA_ENABLE_LOG=1
     * use a timestamped file ux0:data/re3/re3_YYYYMMDD_HHMMSS.log. Sub-flags control overhead. */
    char log_path[128] = "ux0:data/re3/re3.log";
#if RE3_VITA_ENABLE_LOG
    {
        SceDateTime dt;
        if (sceRtcGetCurrentClockLocalTime(&dt) >= 0) {
            snprintf(log_path, sizeof log_path,
                     "ux0:data/re3/re3_%04u%02u%02u_%02u%02u%02u.log",
                     (unsigned)dt.year, (unsigned)dt.month, (unsigned)dt.day,
                     (unsigned)dt.hour, (unsigned)dt.minute, (unsigned)dt.second);
        }
    }
#endif
    freopen(log_path, "w", stderr);
    setvbuf(stderr, NULL, _IONBF, 0);
    install_fault_handlers();
    hle_on_alloc_fail = vita_on_alloc_fail;
    fprintf(stderr, "[re3] PS Vita event log ready (%s, diag_log=%d, snap=%d, perf=%d, hot=%d)\n",
            log_path, RE3_VITA_ENABLE_DIAG_LOG, RE3_VITA_ENABLE_SNAP,
            RE3_VITA_ENABLE_PERF, RE3_VITA_ENABLE_HOT);
    fflush(stderr);
    sceIoSync("ux0:", 0);

    load_env();
    ensure_bio3_ini();

    char saves_dir[600];
    snprintf(saves_dir, sizeof saves_dir, "%s/saves", g_dir);
    mkdir_p(saves_dir);

    VITA_LOG("[re3] game folder: %s, exe: %s\n", g_dir, g_exe);

    char exe[640], cmd[96];
    snprintf(exe, sizeof exe, "%s/%s", g_dir, g_exe);
    snprintf(cmd, sizeof cmd, "C:\\%s", g_exe);

    /* Allocate the contiguous Vita guest MemBlock BEFORE vitaGL initializes. */
    hle_mem_init();
#if RE3_VITA_ENABLE_DIAG_LOG
    fflush(stderr);
#endif

    if (getenv("RE3_SLEEPTRACE")) win32hle_register(re3_diag_shims);
    win32hle_register(re3_early_shims);
    recomp_host_init();
    win32hle_register(re3_shims);
    re3_movie_init();
    hle_set_drive('c', g_dir);
    hle_set_command_line(cmd);

    /* Minimal 2D vitaGL presenter: uploads 640x480 RGB565 onto 1 4:3 quad at 30fps */
    vita_present_open();

    /* Default to 4:3 ratio (726x544 centered on 960x544); Select+L cycles 4:3 / 16:9 / zoom */
    const char *aspect = getenv("RE3_ASPECT");
    int fit = (aspect && !strcmp(aspect, "stretch")) ? 1
            : (aspect && !strcmp(aspect, "zoom")) ? 2 : 0;
    vita_present_set_aspect(fit);
    re3_vita_pad_set_aspect(fit);
    re3_vita_pad_init();
#if RE3_VITA_ENABLE_DIAG_LOG
    fflush(stderr);
#endif

    if (getenv("RE3_TRACE")) win32hle_trace = 1;

    VITA_LOG("[re3] booting %s...\n", exe);
    VITA_LOG_SYNC();
    if (recomp_host_boot_permissive(exe)) {
        VITA_LOG("[re3] boot failed: %s\n", exe);
        VITA_LOG_SYNC();
        sceKernelExitProcess(2);
        return 2;
    }
    VITA_LOG("[re3] entering game loop...\n");
    VITA_LOG_SYNC();

    int rc = (int)recomp_host_run();
    VITA_LOG("[re3] game returned %d\n", rc);
    sceKernelExitProcess(rc);
    return rc;
}
