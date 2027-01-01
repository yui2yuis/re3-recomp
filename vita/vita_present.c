/* vita_present.c - Incremental 2D + 3D vitaGL GPU pipeline for Resident Evil 3 on PS Vita.
 *
 * Architecture:
 * 1. Safe vitaGL initialization via vglInitExtended(2MB, 960, 544, 16MB, NONE) with
 *    immediate fflush() + sceIoSync() logs before/after init and first swap.
 * 2. Keeps win32hle's proven Direct3D6 device enumeration untouched so Bio3_PC.exe
 *    always detects the HAL cleanly without hanging.
 * 3. GPU-accelerates 2D background blits: intercepts full-screen blits into the
 *    display surface (zero 640x480 CPU memcpy), uploads RGB565 via glTexSubImage2D
 *    ONLY when surface content (gen/ptr/size) changes, and draws a single 4:3
 *    pillarboxed quad (glViewport(117, 0, 726, 544)).
 * 4. Offloads screen-space projected triangles (D3DFVF_XYZRHW) from d3d.c into
 *    a 1280x960 (or 1024x768 fallback) offscreen FBO (keeping internal game
 *    logic at 640x480) and downscales cleanly to 726x544 / 16:9 / zoom via
 *    GL_LINEAR + 4-tap supersample shader, with 30 FPS VBlank pacing.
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

#ifndef RE3_USE_OFFSCREEN_FBO
#define RE3_USE_OFFSCREEN_FBO 0
#endif

#include <arm_neon.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/cpu.h>
#include <psp2/kernel/processmgr.h>
#include <vitaGL.h>
#include "win32hle.h"
#include "ddraw_int.h"
#include "d3d_raster.h"
#include "d3d_gpu.h"
#include "re3_cheats.h"

#define VITA_W 960
#define VITA_H 544
#if RE3_USE_OFFSCREEN_FBO
#define FBO_HI_W 1280
#define FBO_HI_H 960
#define FBO_LO_W 1024
#define FBO_LO_H 768
#define FBO_HI_MIN_VRAM (12u * 1024u * 1024u)
#define FBO_LO_MIN_VRAM (7u * 1024u * 1024u)
#endif

#define DDSCAPS_BACKBUFFER     0x00000004u
#define DDSCAPS_PRIMARYSURFACE 0x00000200u

#define MAX_BATCH_VERTS 12288 /* 4096 triangles per batch */

typedef struct {
    float x, y, z, w;     /* clip-space position: (nx*w, ny*w, nz*w, w) */
    float u, v;           /* texture coordinates */
    uint8_t r, g, b, a;   /* diffuse RGBA8 */
    uint32_t pad;         /* 32-byte aligned vertex stride */
} vita_vtx_t;

typedef struct {
    GLuint gl_tex[2];     /* [0] = non-colorkey, [1] = colorkey (no thrash when page toggles ckey) */
    uint32_t gen[2];
    int w[2], h[2];
    GLenum fmt[2];        /* GL_RGB or GL_RGBA */
    GLenum type[2];       /* GL_UNSIGNED_SHORT_5_6_5 / 5_5_5_1 / 4_4_4_4 / GL_UNSIGNED_BYTE */
    int wrap_u[2], wrap_v[2];
    int filter[2];        /* -1 = unset, 0 = GL_NEAREST, 1 = GL_LINEAR */
    uint16_t *stage16[2]; /* persistent converted 16-bit staging buffer for sub-rect dirty updates */
    int dirty_full[2], dirty_valid[2];
    int dx0[2], dy0[2], dx1[2], dy1[2];
    uint16_t dirty_tiles[2]; /* 4x4 bitmask of dirty 256x256 tiles for 1024x1024 atlases */
    GLuint tile_tex[2][16];  /* 16 independent 256x256 GL textures for 1024x1024 atlases (128KB/tile) */
    uint8_t tile_valid[2][16];
    int8_t tile_filter[2][16]; /* -1 = unset, 0 = GL_NEAREST, 1 = GL_LINEAR */
    const uint8_t *tile_px[2];
    int tile_w[2], tile_h[2];
    uint32_t stable_gen[2];
    uint32_t stable_frame[2];
    uint8_t  stable_count[2];
} vita_tex_t;

static uint32_t g_present_frame_seq;

/* Redundant GL state cache (modeled on Sega_Rally_2_PC_Recomp platform/gl/gfx_gl.c) */
typedef struct {
    int valid;
    int tex_on;
    GLuint tex_id;
    GLint tex_env;
    int ztest, zfunc, zmask;
    int atest, afunc;
    uint8_t aref;
    int blend, bsrc, bdst, bop;
    int cull;
    int vp_x, vp_y, vp_w, vp_h;
    int cs_col, cs_uv, ptr_uv;
} gl_cache_t;

static gl_cache_t g_gl;
static inline void gl_cache_invalidate(void) { g_gl.valid = 0; g_gl.ptr_uv = 0; }

typedef struct {
    surf_t *tex;
    int zenable, zwrite, zfunc;
    int blend, srcblend, dstblend, blendop;
    int alphatest, alphafunc;
    uint8_t alpharef;
    int colorkey;
    int cull;
    int wrap_u, wrap_v;
    int tex_env;          /* 0 = no tex, 1 = modulate, 2 = replace, 3 = add */
    int tile;             /* -1 = full texture, 0..15 = 256x256 tile of 1024x1024 atlas */
    int linear;           /* 0 = GL_NEAREST (2D/UI), 1 = GL_LINEAR (3D geometry) */
} batch_key_t;

static int g_inited;
static pthread_mutex_t g_gl_mu = PTHREAD_MUTEX_INITIALIZER;
#if RE3_VITA_ENABLE_DIAG_LOG
static int g_logged_blit, g_logged_clear, g_logged_tri, g_logged_flip;
#endif

/* 4:3 default viewport & matching hardware scissor rect (0 = 4:3, 1 = 16:9, 2 = zoom) */
static int g_aspect = 0;
static int g_vp_x = 117, g_vp_y = 0, g_vp_w = 726, g_vp_h = 544;
static int g_sc_x = 117, g_sc_y = 0, g_sc_w = 726, g_sc_h = 544;

#if RE3_USE_OFFSCREEN_FBO
/* Offscreen supersampled 3D FBO (1280x960 preferred, 1024x768 fallback) + downsample shader */
static GLuint g_fbo, g_fbo_tex, g_fbo_depth;
static int g_fbo_w, g_fbo_h, g_fbo_ready;
static GLuint g_ds_prog;
static GLint g_ds_u_tex = -1, g_ds_u_texel = -1;
#else
#define g_fbo 0
#define g_fbo_w 0
#define g_fbo_h 0
#define g_fbo_ready 0
#define g_ds_prog 0
#endif

/* Triple-buffered 2D background textures (prevents GPU/CPU overwrite glitches on moving 2D sprites) */
#define BG_RING_N 3
static GLuint g_bg_tex[BG_RING_N];
static int g_bg_tex_w[BG_RING_N], g_bg_tex_h[BG_RING_N];
static int g_bg_ring;
static const uint8_t *g_bg_px;
static uint32_t g_bg_gen;
static unsigned g_bg_seq;
static int g_bg_w, g_bg_h, g_bg_bpp;
static uint16_t *g_rgb565_stage;
static size_t g_rgb565_cap;

/* Deferred full-screen 2D background blit tracking (avoids 640x480 CPU memcpy) */
static surf_t *g_primary_surf;
static surf_t *g_back_surf;
static surf_t *g_deferred_bg_dst;
static surf_t *g_deferred_bg_src;

/* Reusable staging buffers for 3D texture conversion (16-bit fast path + 32-bit fallback) */
static uint16_t g_tile256_stage[256 * 256]; /* 128 KB single-tile conversion buffer (fits in L2) */
static uint16_t *g_tex16_stage;
static size_t g_tex16_cap;
static uint32_t *g_rgba_stage;
static size_t g_rgba_cap;

/* Deferred GL texture deletion list for surfaces freed off the main thread */
#define MAX_DEAD_TEX 1024
static GLuint g_dead_tex[MAX_DEAD_TEX];
static int g_dead_tex_n;

/* Per-frame GPU state */
static int g_frame_started;
static int g_frame_has_3d;
static int g_frame_has_color;
static int g_target_bg_drawn;
static uint32_t g_target_last_gen;
static uint32_t g_last_3d_ms;
static unsigned g_last_3d_dd_seq;
static unsigned g_last_3d_gdi_seq;
static uint32_t g_last_flip_back_gen;
static int g_flip_back_dirty;
static int g_sw_dirty;
static int g_last_presented_3d;

/* Triangle batch buffer */
static vita_vtx_t g_vtx[MAX_BATCH_VERTS];
static int g_vtx_count;
static batch_key_t g_batch_key;

/* Presentation pacing & 1-second profiling counters */
#if RE3_VITA_ENABLE_PERF
extern volatile unsigned hle_dbg_yields;
extern ptrdiff_t g_mem_base;
#elif RE3_VITA_ENABLE_SNAP
extern ptrdiff_t g_mem_base;
#endif
#if RE3_VITA_ENABLE_HOT
extern uint32_t g_cur_func;

/* Lightweight 500 Hz sampler of g_cur_func to pinpoint multi-enemy CPU hotspots */
#define HOT_SLOTS 512
static struct { uint32_t va; uint32_t hits; } g_hot[HOT_SLOTS];
static volatile uint32_t g_hot_total;
static volatile uint32_t g_hot_reset;

static void *hot_sampler_thread(void *arg) {
    (void)arg;
    for (;;) {
        usleep(2000); /* 500 Hz (~0.05% CPU) */
        if (g_hot_reset) {
            memset(g_hot, 0, sizeof g_hot);
            g_hot_total = 0;
            g_hot_reset = 0;
        }
        uint32_t va = g_cur_func;
        if (!va) continue;
        uint32_t h = (va ^ (va >> 12)) & (HOT_SLOTS - 1);
        for (int p = 0; p < 8; p++) {
            uint32_t idx = (h + (uint32_t)p) & (HOT_SLOTS - 1);
            if (g_hot[idx].va == va || g_hot[idx].va == 0) {
                g_hot[idx].va = va;
                g_hot[idx].hits++;
                g_hot_total++;
                break;
            }
        }
    }
    return NULL;
}

static void hot_sampler_log_and_reset(int do_log) {
    uint32_t tot = g_hot_total;
    if (do_log && tot >= 20) {
        uint32_t top_va[5] = {0}, top_h[5] = {0};
        for (int i = 0; i < HOT_SLOTS; i++) {
            uint32_t h = g_hot[i].hits, va = g_hot[i].va;
            if (!va || !h) continue;
            for (int k = 0; k < 5; k++) {
                if (h > top_h[k]) {
                    for (int m = 4; m > k; m--) { top_h[m] = top_h[m - 1]; top_va[m] = top_va[m - 1]; }
                    top_h[k] = h; top_va[k] = va;
                    break;
                }
            }
        }
        fprintf(stderr, "[hot] top5 (%u smp):", tot);
        for (int k = 0; k < 5 && top_h[k]; k++)
            fprintf(stderr, " 0x%08X:%.0f%%", top_va[k], 100.0f * (float)top_h[k] / (float)tot);
        fprintf(stderr, "\n");
        fflush(stderr);
    }
    g_hot_reset = 1;
}
#endif
static unsigned g_shown_seq = ~0u;
static uint32_t g_last_present_ms;
#if RE3_VITA_ENABLE_DIAG_LOG
static uint32_t g_frames_presented;
static uint32_t g_scenes_drawn;
static uint32_t g_tris_drawn;
static uint32_t g_bg_uploads;
#endif
#if RE3_VITA_ENABLE_PERF
static uint64_t g_perf_t0_us;
static uint32_t g_perf_frames, g_perf_scenes, g_perf_tris, g_perf_culled, g_perf_prims, g_perf_batches;
static uint32_t g_perf_tex_up, g_perf_bg_up, g_perf_gpu_blits, g_perf_sw_tris, g_perf_xyz_draws;
static unsigned g_perf_yields0;
static uint64_t g_perf_swap_us, g_perf_gl_us, g_perf_tex_us, g_perf_bg2d_us, g_perf_d3d_us, g_perf_d3d_sub_us;
#endif
#if RE3_VITA_ENABLE_SNAP
extern volatile uint32_t g_esp_drift_hits;
extern const char *g_esp_drift_last_site;
extern int32_t g_esp_drift_last_delta;

/* Minimal [snap] window counters (reset after each snapshot line) */
static uint32_t g_snap_draws3d, g_snap_tris_lin, g_snap_tris_2d, g_snap_cull3d;
static uint32_t g_snap_f3d, g_snap_f2d;
static int g_snap_clip_valid, g_snap_clip_l, g_snap_clip_t, g_snap_clip_r, g_snap_clip_b;
static int g_snap_lin_valid, g_snap_lin_zfunc, g_snap_lin_ztest, g_snap_lin_zwrite;
static int g_snap_lin_afunc, g_snap_lin_cull;
static uint8_t g_snap_lin_aref;
static float g_snap_lin_zmin, g_snap_lin_zmax;
#endif

static const float k_quad_pos[16] = {
    -1.0f,  1.0f, 0.0f, 1.0f,
     1.0f,  1.0f, 0.0f, 1.0f,
    -1.0f, -1.0f, 0.0f, 1.0f,
     1.0f, -1.0f, 0.0f, 1.0f,
};
static const float k_quad_uv[8] = {
    0.0f, 0.0f,
    1.0f, 0.0f,
    0.0f, 1.0f,
    1.0f, 1.0f,
};
#if RE3_USE_OFFSCREEN_FBO
/* vitaGL flips FBO rendering vertically to match OpenGL (top is v=1, bottom is v=0) */
static const float k_fbo_uv[8] = {
    0.0f, 1.0f,
    1.0f, 1.0f,
    0.0f, 0.0f,
    1.0f, 0.0f,
};
#endif

static const uint8_t k5[32] = {
      0,   8,  16,  25,  33,  41,  49,  58,  66,  74,  82,  90,  99, 107, 115, 123,
    132, 140, 148, 156, 165, 173, 181, 189, 197, 206, 214, 222, 230, 239, 247, 255,
};
static const uint8_t k6[64] = {
      0,   4,   8,  12,  16,  20,  24,  28,  32,  36,  40,  45,  49,  53,  57,  61,
     65,  69,  73,  77,  81,  85,  89,  93,  97, 101, 105, 109, 113, 117, 121, 125,
    130, 134, 138, 142, 146, 150, 154, 158, 162, 166, 170, 174, 178, 182, 186, 190,
    194, 198, 202, 206, 210, 215, 219, 223, 227, 231, 235, 239, 243, 247, 251, 255,
};

static void log_boot(const char *msg) {
#if RE3_VITA_ENABLE_DIAG_LOG
    fprintf(stderr, "%s", msg);
    fflush(stderr);
    sceIoSync("ux0:", 0);
#else
    (void)msg;
#endif
}

static inline int gl_ready(void) {
    return g_inited != 0;
}

static inline int is_display_surf(const surf_t *s) {
    if (!s) return 0;
    if (s->primary || s == g_primary_surf || s == g_back_surf) return 1;
    if (g_primary_surf && s == g_primary_surf->back) return 1;
    if (s->caps & (DDSCAPS_PRIMARYSURFACE | DDSCAPS_BACKBUFFER)) return 1;
    return 0;
}

static void update_viewport(void) {
    if (g_aspect == 1) {
        g_vp_x = 0; g_vp_y = 0; g_vp_w = VITA_W; g_vp_h = VITA_H;
    } else if (g_aspect == 2) {
        g_vp_w = VITA_W;
        g_vp_h = (VITA_W * 3) / 4; /* 720 */
        g_vp_x = 0;
        g_vp_y = (VITA_H - g_vp_h) / 2;
    } else {
        /* Exact 4:3 pillarboxed on 960x544 */
        g_vp_x = 117;
        g_vp_y = 0;
        g_vp_w = 726;
        g_vp_h = 544;
    }
    /* Strict scissor rect clamped to display bounds (prevents SGX543 guard-band
     * from rasterizing off-edge 3D geometry outside the 4:3 pillarboxes). */
    g_sc_x = g_vp_x < 0 ? 0 : g_vp_x;
    g_sc_y = g_vp_y < 0 ? 0 : g_vp_y;
    int rx = g_vp_x + g_vp_w; if (rx > VITA_W) rx = VITA_W;
    int ry = g_vp_y + g_vp_h; if (ry > VITA_H) ry = VITA_H;
    g_sc_w = rx > g_sc_x ? (rx - g_sc_x) : 0;
    g_sc_h = ry > g_sc_y ? (ry - g_sc_y) : 0;
}

void vita_present_set_aspect(int fit) {
    g_aspect = fit;
    update_viewport();
    g_shown_seq = ~0u;
}

static void drain_dead_textures(void) {
    if (g_dead_tex_n <= 0) return;
    glDeleteTextures(g_dead_tex_n, g_dead_tex);
    g_dead_tex_n = 0;
}

/* ---- 2D RGB565 surface upload (only when pixels changed) ---- */
static const uint16_t *prepare_rgb565(const uint8_t *px, int w, int h, int pitch, int bpp, const uint32_t *pal) {
    if (bpp == 16 && pitch == w * 2) {
        return (const uint16_t *)px;
    }
    size_t need = (size_t)w * (size_t)h;
    if (need > g_rgb565_cap) {
        free(g_rgb565_stage);
        g_rgb565_stage = (uint16_t *)malloc(need * 2);
        g_rgb565_cap = g_rgb565_stage ? need : 0;
    }
    if (!g_rgb565_stage) return NULL;

    if (bpp == 16) {
        for (int y = 0; y < h; y++)
            memcpy(g_rgb565_stage + (size_t)y * (size_t)w, px + (size_t)y * (size_t)pitch, (size_t)w * 2);
    } else if (bpp == 32) {
        for (int y = 0; y < h; y++) {
            const uint32_t *src = (const uint32_t *)(px + (size_t)y * (size_t)pitch);
            uint16_t *dst = g_rgb565_stage + (size_t)y * (size_t)w;
            for (int x = 0; x < w; x++) {
                uint32_t c = src[x];
                dst[x] = (uint16_t)(((c >> 8) & 0xF800u) | ((c >> 5) & 0x07E0u) | ((c >> 3) & 0x001Fu));
            }
        }
    } else if (bpp == 8) {
        for (int y = 0; y < h; y++) {
            const uint8_t *src = px + (size_t)y * (size_t)pitch;
            uint16_t *dst = g_rgb565_stage + (size_t)y * (size_t)w;
            for (int x = 0; x < w; x++) {
                uint32_t e = pal ? pal[src[x]] : 0;
                dst[x] = (uint16_t)(((e & 0xF8u) << 8) | ((e & 0xFC00u) >> 5) | ((e & 0xF80000u) >> 19));
            }
        }
    }
    return g_rgb565_stage;
}

static void upload_bg_if_changed(const uint8_t *px, int w, int h, int pitch, int bpp,
                                 const uint32_t *pal, uint32_t gen, unsigned seq) {
    if (!px || w <= 0 || h <= 0) return;
    if (px == g_bg_px && gen == g_bg_gen && seq == g_bg_seq &&
        w == g_bg_w && h == g_bg_h && bpp == g_bg_bpp) {
        return; /* Surface content unchanged: skip upload completely */
    }
#if RE3_VITA_ENABLE_PERF
    uint64_t tt0 = sceKernelGetProcessTimeWide();
#endif
    const uint16_t *rgb565 = prepare_rgb565(px, w, h, pitch, bpp, pal);
    if (!rgb565) return;

    /* Advance triple-buffer ring so we never overwrite a texture the GPU is still scanning */
    g_bg_ring = (g_bg_ring + 1) % BG_RING_N;
    GLuint tex = g_bg_tex[g_bg_ring];
    glBindTexture(GL_TEXTURE_2D, tex);
    if (g_bg_tex_w[g_bg_ring] != w || g_bg_tex_h[g_bg_ring] != h) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, w, h, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, rgb565);
        g_bg_tex_w[g_bg_ring] = w;
        g_bg_tex_h[g_bg_ring] = h;
    } else {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, rgb565);
    }
#if RE3_VITA_ENABLE_PERF
    g_perf_bg2d_us += sceKernelGetProcessTimeWide() - tt0;
#endif
    g_bg_px = px;
    g_bg_gen = gen;
    g_bg_seq = seq;
    g_bg_w = w;
    g_bg_h = h;
    g_bg_bpp = bpp;
#if RE3_VITA_ENABLE_DIAG_LOG
    g_bg_uploads++;
#endif
#if RE3_VITA_ENABLE_PERF
    g_perf_bg_up++;
#endif
    g_gl.tex_id = tex;
}

#if RE3_USE_OFFSCREEN_FBO
static void destroy_offscreen_fbo(void) {
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (g_fbo) { glDeleteFramebuffers(1, &g_fbo); g_fbo = 0; }
    if (g_fbo_depth) { glDeleteRenderbuffers(1, &g_fbo_depth); g_fbo_depth = 0; }
    if (g_fbo_tex) { glDeleteTextures(1, &g_fbo_tex); g_fbo_tex = 0; }
    g_fbo_w = 0;
    g_fbo_h = 0;
    g_fbo_ready = 0;
}

static int try_create_offscreen_fbo(int w, int h) {
    while (glGetError() != GL_NO_ERROR) {}
    glGenTextures(1, &g_fbo_tex);
    glBindTexture(GL_TEXTURE_2D, g_fbo_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    if (glGetError() != GL_NO_ERROR) {
        destroy_offscreen_fbo();
        return 0;
    }

    glGenFramebuffers(1, &g_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, g_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_fbo_tex, 0);

    glGenRenderbuffers(1, &g_fbo_depth);
    glBindRenderbuffer(GL_RENDERBUFFER, g_fbo_depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, w, h);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, g_fbo_depth);

    GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    GLenum err = glGetError();
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (status != GL_FRAMEBUFFER_COMPLETE || err != GL_NO_ERROR) {
        destroy_offscreen_fbo();
        return 0;
    }
    g_fbo_w = w;
    g_fbo_h = h;
    g_fbo_ready = 1;
    return 1;
}

static GLuint compile_glsl_shader(GLenum type, const char *src) {
    GLuint s = glCreateShader(type);
    if (!s) return 0;
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        glDeleteShader(s);
        return 0;
    }
    return s;
}

static void init_downsample_shader(void) {
    /* GLSL source required because vita_present_open enables use_glsl=GL_TRUE */
    static const char k_ds_vs[] =
        "attribute vec4 aPos;\n"
        "attribute vec2 aUV;\n"
        "varying vec2 vUV;\n"
        "void main() {\n"
        "    gl_Position = aPos;\n"
        "    vUV = aUV;\n"
        "}\n";
    /* 4-tap sub-texel bilinear box filter (samples 4 hardware GL_LINEAR neighborhoods) */
    static const char k_ds_fs[] =
        "uniform sampler2D uTex;\n"
        "uniform vec2 uTexel;\n"
        "varying vec2 vUV;\n"
        "void main() {\n"
        "    vec2 d = uTexel * 0.44;\n"
        "    vec4 c0 = texture2D(uTex, vUV + vec2(-d.x, -d.y));\n"
        "    vec4 c1 = texture2D(uTex, vUV + vec2( d.x, -d.y));\n"
        "    vec4 c2 = texture2D(uTex, vUV + vec2(-d.x,  d.y));\n"
        "    vec4 c3 = texture2D(uTex, vUV + vec2( d.x,  d.y));\n"
        "    gl_FragColor = (c0 + c1 + c2 + c3) * 0.25;\n"
        "}\n";
    GLuint vs = compile_glsl_shader(GL_VERTEX_SHADER, k_ds_vs);
    GLuint fs = compile_glsl_shader(GL_FRAGMENT_SHADER, k_ds_fs);
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return;
    }
    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glBindAttribLocation(prog, 0, "aPos");
    glBindAttribLocation(prog, 1, "aUV");
    glLinkProgram(prog);
    GLint ok = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    glDeleteShader(vs);
    glDeleteShader(fs);
    if (!ok) {
        glDeleteProgram(prog);
        return;
    }
    g_ds_prog = prog;
    g_ds_u_tex = glGetUniformLocation(prog, "uTex");
    g_ds_u_texel = glGetUniformLocation(prog, "uTexel");
}

static void init_offscreen_fbo(void) {
    size_t free_cdram = vglMemFree(VGL_MEM_VRAM);
    if (free_cdram >= FBO_HI_MIN_VRAM && try_create_offscreen_fbo(FBO_HI_W, FBO_HI_H)) {
        init_downsample_shader();
        fprintf(stderr, "[vita-fbo] init 1280x960 OK (cdram_before=%u bytes, cdram_after=%u bytes, shader=%s)\n",
                (unsigned)free_cdram, (unsigned)vglMemFree(VGL_MEM_VRAM),
                g_ds_prog ? "4tap-cg" : "gl_linear-ff");
        fflush(stderr);
        sceIoSync("ux0:", 0);
        return;
    }
    size_t free_after_hi = vglMemFree(VGL_MEM_VRAM);
    if (free_after_hi >= FBO_LO_MIN_VRAM && try_create_offscreen_fbo(FBO_LO_W, FBO_LO_H)) {
        init_downsample_shader();
        fprintf(stderr, "[vita-fbo] fallback 1024x768 OK (cdram_before=%u bytes, cdram_after=%u bytes, shader=%s)\n",
                (unsigned)free_after_hi, (unsigned)vglMemFree(VGL_MEM_VRAM),
                g_ds_prog ? "4tap-cg" : "gl_linear-ff");
        fflush(stderr);
        sceIoSync("ux0:", 0);
        return;
    }
    fprintf(stderr, "[vita-fbo] disabled -> direct 960x544 fallback (free_cdram=%u bytes)\n",
            (unsigned)vglMemFree(VGL_MEM_VRAM));
    fflush(stderr);
    sceIoSync("ux0:", 0);
}
#endif

static inline void get_scene_rect(int *vx, int *vy, int *vw, int *vh,
                                  int *sx, int *sy, int *sw, int *sh) {
    if (g_fbo_ready) {
        *vx = 0; *vy = 0; *vw = g_fbo_w; *vh = g_fbo_h;
        *sx = 0; *sy = 0; *sw = g_fbo_w; *sh = g_fbo_h;
    } else {
        *vx = g_vp_x; *vy = g_vp_y; *vw = g_vp_w; *vh = g_vp_h;
        *sx = g_sc_x; *sy = g_sc_y; *sw = g_sc_w; *sh = g_sc_h;
    }
}

static void draw_bg_quad_rect(int vx, int vy, int vw, int vh, int sx, int sy, int sw, int sh) {
#if RE3_VITA_ENABLE_PERF
    uint64_t t0 = sceKernelGetProcessTimeWide();
#endif
    gl_cache_invalidate();
    glViewport(vx, vy, vw, vh);
    glEnable(GL_SCISSOR_TEST);
    glScissor(sx, sy, sw, sh);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_BLEND);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_CULL_FACE);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, g_bg_tex[g_bg_ring]);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);

    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glDisableClientState(GL_COLOR_ARRAY);
    glVertexPointer(4, GL_FLOAT, 0, k_quad_pos);
    glTexCoordPointer(2, GL_FLOAT, 0, k_quad_uv);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
#if RE3_VITA_ENABLE_PERF
    g_perf_bg2d_us += sceKernelGetProcessTimeWide() - t0;
#endif
}

static void draw_bg_quad_scene(void) {
    int vx, vy, vw, vh, sx, sy, sw, sh;
    get_scene_rect(&vx, &vy, &vw, &vh, &sx, &sy, &sw, &sh);
    draw_bg_quad_rect(vx, vy, vw, vh, sx, sy, sw, sh);
}

static void draw_bg_quad_screen(void) {
    draw_bg_quad_rect(g_vp_x, g_vp_y, g_vp_w, g_vp_h, g_sc_x, g_sc_y, g_sc_w, g_sc_h);
}

/* ---- DirectDraw hooks for zero-copy 2D background blits ---- */
static void materialize_deferred_bg(void) {
    if (!g_deferred_bg_dst || !g_deferred_bg_src) return;
    surf_t *d = g_deferred_bg_dst;
    surf_t *s = g_deferred_bg_src;
    g_deferred_bg_dst = NULL;
    g_deferred_bg_src = NULL;
    if (!d->px || !s->px || d->w != s->w || d->h != s->h || d->bpp != s->bpp) return;
    int rows = d->h;
    size_t row_bytes = (size_t)d->w * (size_t)(d->bpp / 8);
    if (d->pitch == s->pitch && (size_t)d->pitch == row_bytes) {
        memcpy(d->px, s->px, row_bytes * (size_t)rows);
    } else {
        for (int y = 0; y < rows; y++)
            memcpy(d->px + (size_t)y * (size_t)d->pitch, s->px + (size_t)y * (size_t)s->pitch, row_bytes);
    }
}

static int on_surf_blit(surf_t *d, int dl, int dt, int dr, int db,
                        surf_t *s, int sl, int st, int sr, int sb,
                        int keyed, uint32_t klo, uint32_t khi) {
    (void)klo; (void)khi;
    if (!g_inited || !d || !s || s == d) return 0;
    if (!keyed && is_display_surf(d) &&
        dl == 0 && dt == 0 && dr == d->w && db == d->h &&
        sl == 0 && st == 0 && sr == s->w && sb == s->h &&
        s->w == d->w && s->h == d->h && s->bpp == d->bpp) {
        g_deferred_bg_dst = d;
        g_deferred_bg_src = s;
#if RE3_VITA_ENABLE_PERF
        g_perf_gpu_blits++;
#endif
#if RE3_VITA_ENABLE_DIAG_LOG
        if (!g_logged_blit) {
            g_logged_blit = 1;
            fprintf(stderr, "[vita] first GPU 2D blit intercepted (%dx%d %dbpp primary=%d)\n",
                    d->w, d->h, d->bpp, d->primary);
            fflush(stderr);
            sceIoSync("ux0:", 0);
        }
#endif
        if (d->primary) {
            g_primary_surf = d;
            g_back_surf = d->back;
            hle_dd_mark(d);
        } else {
            d->gen++;
        }
        return 1; /* Handled on GPU without 640x480 CPU memcpy */
    }
    return 0;
}

static void on_surf_sync(surf_t *s) {
    if (!s) return;
    if (s == g_deferred_bg_dst || s == g_deferred_bg_src) {
        materialize_deferred_bg();
    }
}

static void on_surf_flip(surf_t *front, surf_t *back) {
    g_primary_surf = front;
    g_back_surf = back;
    /* Note whether 2D actually wrote to the back buffer since the last Flip. */
    g_flip_back_dirty = (back && back->gen != g_last_flip_back_gen) || (g_deferred_bg_dst == back);
    if (back) g_last_flip_back_gen = back->gen;
    if (g_deferred_bg_dst == back) {
        g_deferred_bg_dst = front;
    } else if (g_deferred_bg_dst == front) {
        g_deferred_bg_dst = back;
    }
}

static void on_surf_dirty(surf_t *s, int x0, int y0, int x1, int y1) {
    if (!s || !s->gpu) return;
    vita_tex_t *vt = (vita_tex_t *)s->gpu;
    int tiled1k = (s->w == 1024 && s->h == 1024);
    for (int slot = 0; slot < 2; slot++) {
        vt->stable_count[slot] = 0;
        if (x0 < 0 || y0 < 0 || x1 <= x0 || y1 <= y0) {
            vt->dirty_full[slot] = 1;
            vt->dirty_tiles[slot] = 0xFFFFu;
            memset(vt->tile_valid[slot], 0, 16);
            continue;
        }
        if (tiled1k) {
            int tx0 = x0 >> 8; if (tx0 < 0) tx0 = 0;
            int ty0 = y0 >> 8; if (ty0 < 0) ty0 = 0;
            int tx1 = (x1 - 1) >> 8; if (tx1 > 3) tx1 = 3;
            int ty1 = (y1 - 1) >> 8; if (ty1 > 3) ty1 = 3;
            for (int ty = ty0; ty <= ty1; ty++)
                for (int tx = tx0; tx <= tx1; tx++) {
                    int ti = ty * 4 + tx;
                    vt->dirty_tiles[slot] |= (uint16_t)(1u << ti);
                    vt->tile_valid[slot][ti] = 0;
                }
        } else {
            memset(vt->tile_valid[slot], 0, 16);
        }
        if (vt->dirty_full[slot]) continue;
        if (!vt->dirty_valid[slot]) {
            vt->dirty_valid[slot] = 1;
            vt->dx0[slot] = x0; vt->dy0[slot] = y0;
            vt->dx1[slot] = x1; vt->dy1[slot] = y1;
        } else {
            if (x0 < vt->dx0[slot]) vt->dx0[slot] = x0;
            if (y0 < vt->dy0[slot]) vt->dy0[slot] = y0;
            if (x1 > vt->dx1[slot]) vt->dx1[slot] = x1;
            if (y1 > vt->dy1[slot]) vt->dy1[slot] = y1;
        }
    }
}

static void on_surf_free(surf_t *s) {
    if (!s) return;
    if (g_deferred_bg_dst == s || g_deferred_bg_src == s) {
        g_deferred_bg_dst = NULL;
        g_deferred_bg_src = NULL;
    }
    if (g_primary_surf == s) g_primary_surf = NULL;
    if (g_back_surf == s) g_back_surf = NULL;
    if (g_bg_px == s->px) g_bg_px = NULL;
    if (s->gpu) {
        vita_tex_t *vt = (vita_tex_t *)s->gpu;
        int locked = g_inited && (pthread_mutex_trylock(&g_gl_mu) == 0);
        for (int slot = 0; slot < 2; slot++) {
            free(vt->stage16[slot]);
            vt->stage16[slot] = NULL;
            if (vt->gl_tex[slot]) {
                if (locked) glDeleteTextures(1, &vt->gl_tex[slot]);
                else if (g_dead_tex_n < MAX_DEAD_TEX) g_dead_tex[g_dead_tex_n++] = vt->gl_tex[slot];
            }
            for (int t = 0; t < 16; t++) {
                if (!vt->tile_tex[slot][t]) continue;
                if (locked) glDeleteTextures(1, &vt->tile_tex[slot][t]);
                else if (g_dead_tex_n < MAX_DEAD_TEX) g_dead_tex[g_dead_tex_n++] = vt->tile_tex[slot][t];
            }
        }
        if (locked) pthread_mutex_unlock(&g_gl_mu);
        free(vt);
        s->gpu = NULL;
    }
}

/* ---- NEON-accelerated 16-bit texture conversion for instant room transitions ---- */
static void conv_1555_to_5551_neon(uint16_t *dst, const uint16_t *src, size_t n, int has_a) {
    size_t x = 0;
    if (has_a) {
        for (; x + 32 <= n; x += 32) {
            __builtin_prefetch(src + x + 64, 0, 0);
            uint16x8_t v0 = vld1q_u16(src + x);
            uint16x8_t v1 = vld1q_u16(src + x + 8);
            uint16x8_t v2 = vld1q_u16(src + x + 16);
            uint16x8_t v3 = vld1q_u16(src + x + 24);
            vst1q_u16(dst + x,      vorrq_u16(vshlq_n_u16(v0, 1), vshrq_n_u16(v0, 15)));
            vst1q_u16(dst + x + 8,  vorrq_u16(vshlq_n_u16(v1, 1), vshrq_n_u16(v1, 15)));
            vst1q_u16(dst + x + 16, vorrq_u16(vshlq_n_u16(v2, 1), vshrq_n_u16(v2, 15)));
            vst1q_u16(dst + x + 24, vorrq_u16(vshlq_n_u16(v3, 1), vshrq_n_u16(v3, 15)));
        }
        for (; x + 8 <= n; x += 8) {
            uint16x8_t v = vld1q_u16(src + x);
            vst1q_u16(dst + x, vorrq_u16(vshlq_n_u16(v, 1), vshrq_n_u16(v, 15)));
        }
        for (; x < n; x++) {
            uint16_t v = src[x];
            dst[x] = (uint16_t)((v << 1) | (v >> 15));
        }
    } else {
        uint16x8_t one = vdupq_n_u16(1);
        for (; x + 32 <= n; x += 32) {
            __builtin_prefetch(src + x + 64, 0, 0);
            uint16x8_t v0 = vld1q_u16(src + x);
            uint16x8_t v1 = vld1q_u16(src + x + 8);
            uint16x8_t v2 = vld1q_u16(src + x + 16);
            uint16x8_t v3 = vld1q_u16(src + x + 24);
            vst1q_u16(dst + x,      vorrq_u16(vshlq_n_u16(v0, 1), one));
            vst1q_u16(dst + x + 8,  vorrq_u16(vshlq_n_u16(v1, 1), one));
            vst1q_u16(dst + x + 16, vorrq_u16(vshlq_n_u16(v2, 1), one));
            vst1q_u16(dst + x + 24, vorrq_u16(vshlq_n_u16(v3, 1), one));
        }
        for (; x + 8 <= n; x += 8) {
            uint16x8_t v = vld1q_u16(src + x);
            vst1q_u16(dst + x, vorrq_u16(vshlq_n_u16(v, 1), one));
        }
        for (; x < n; x++) {
            dst[x] = (uint16_t)((src[x] << 1) | 1u);
        }
    }
}

static void conv_4444_to_4444gl_neon(uint16_t *dst, const uint16_t *src, size_t n, int has_a) {
    size_t x = 0;
    if (has_a) {
        for (; x + 32 <= n; x += 32) {
            __builtin_prefetch(src + x + 64, 0, 0);
            uint16x8_t v0 = vld1q_u16(src + x);
            uint16x8_t v1 = vld1q_u16(src + x + 8);
            uint16x8_t v2 = vld1q_u16(src + x + 16);
            uint16x8_t v3 = vld1q_u16(src + x + 24);
            vst1q_u16(dst + x,      vorrq_u16(vshlq_n_u16(v0, 4), vshrq_n_u16(v0, 12)));
            vst1q_u16(dst + x + 8,  vorrq_u16(vshlq_n_u16(v1, 4), vshrq_n_u16(v1, 12)));
            vst1q_u16(dst + x + 16, vorrq_u16(vshlq_n_u16(v2, 4), vshrq_n_u16(v2, 12)));
            vst1q_u16(dst + x + 24, vorrq_u16(vshlq_n_u16(v3, 4), vshrq_n_u16(v3, 12)));
        }
        for (; x + 8 <= n; x += 8) {
            uint16x8_t v = vld1q_u16(src + x);
            vst1q_u16(dst + x, vorrq_u16(vshlq_n_u16(v, 4), vshrq_n_u16(v, 12)));
        }
        for (; x < n; x++) {
            uint16_t v = src[x];
            dst[x] = (uint16_t)((v << 4) | (v >> 12));
        }
    } else {
        uint16x8_t f = vdupq_n_u16(0x000Fu);
        for (; x + 32 <= n; x += 32) {
            __builtin_prefetch(src + x + 64, 0, 0);
            uint16x8_t v0 = vld1q_u16(src + x);
            uint16x8_t v1 = vld1q_u16(src + x + 8);
            uint16x8_t v2 = vld1q_u16(src + x + 16);
            uint16x8_t v3 = vld1q_u16(src + x + 24);
            vst1q_u16(dst + x,      vorrq_u16(vshlq_n_u16(v0, 4), f));
            vst1q_u16(dst + x + 8,  vorrq_u16(vshlq_n_u16(v1, 4), f));
            vst1q_u16(dst + x + 16, vorrq_u16(vshlq_n_u16(v2, 4), f));
            vst1q_u16(dst + x + 24, vorrq_u16(vshlq_n_u16(v3, 4), f));
        }
        for (; x + 8 <= n; x += 8) {
            uint16x8_t v = vld1q_u16(src + x);
            vst1q_u16(dst + x, vorrq_u16(vshlq_n_u16(v, 4), f));
        }
        for (; x < n; x++) {
            dst[x] = (uint16_t)((src[x] << 4) | 0x000Fu);
        }
    }
}

/* ---- 3D texture cache in Vita VRAM (dual slots: [0]=opaque, [1]=colorkeyed) ---- */
static vita_tex_t *get_or_alloc_vita_tex(surf_t *s) {
    vita_tex_t *vt = (vita_tex_t *)s->gpu;
    if (!vt) {
        vt = (vita_tex_t *)calloc(1, sizeof *vt);
        if (!vt) return NULL;
        vt->wrap_u[0] = vt->wrap_u[1] = -1;
        vt->wrap_v[0] = vt->wrap_v[1] = -1;
        vt->filter[0] = vt->filter[1] = -1;
        memset(vt->tile_filter, -1, sizeof vt->tile_filter);
        s->gpu = vt;
    }
    return vt;
}

static GLuint get_gl_texture(surf_t *s, int colorkey, int wrap_u, int wrap_v, int linear) {
    if (!s || !s->px || s->w <= 0 || s->h <= 0) return 0;
    vita_tex_t *vt = get_or_alloc_vita_tex(s);
    if (!vt) return 0;

    int slot = (colorkey && s->ck_src) ? 1 : 0;
    if (!vt->gl_tex[slot]) {
        glGenTextures(1, &vt->gl_tex[slot]);
        vt->wrap_u[slot] = vt->wrap_v[slot] = vt->filter[slot] = -1;
    }
    GLuint tid = vt->gl_tex[slot];

    if (!g_gl.valid || g_gl.tex_id != tid) {
        glBindTexture(GL_TEXTURE_2D, tid);
        g_gl.tex_id = tid;
    }

    if (vt->gen[slot] != s->gen || vt->w[slot] != s->w || vt->h[slot] != s->h) {
#if RE3_VITA_ENABLE_PERF
        uint64_t tt0 = sceKernelGetProcessTimeWide();
        g_perf_tex_up++;
#endif
        size_t n = (size_t)s->w * (size_t)s->h;
        uint32_t ck_lo = s->ck_lo;
        uint32_t ck_hi = s->ck_hi < s->ck_lo ? s->ck_lo : s->ck_hi;

        GLenum fmt = GL_RGBA, type = GL_UNSIGNED_BYTE;
        const void *pixels = NULL;

        /* 1. Direct zero-copy RGB565 */
        if (!slot && s->bpp == 16 && (s->gmask == 0x07E0u || !s->gmask) && s->amask == 0 && s->pitch == s->w * 2) {
            fmt = GL_RGB; type = GL_UNSIGNED_SHORT_5_6_5;
            pixels = s->px;
        }
        /* 2. Fast native 16-bit ARGB1555 / RGB555 -> GL_UNSIGNED_SHORT_5_5_5_1 (RE3's primary texture format!) */
        else if (s->bpp == 16 && s->gmask == 0x03E0u) {
            int resized = (!vt->stage16[slot] || vt->w[slot] != s->w || vt->h[slot] != s->h);
            if (resized) {
                free(vt->stage16[slot]);
                vt->stage16[slot] = (uint16_t *)malloc(n * 2);
                vt->dirty_full[slot] = 1;
                vt->dirty_tiles[slot] = 0xFFFFu;
            }
            uint16_t *dst16 = vt->stage16[slot];
            if (!dst16) return 0;
            int has_a = (s->amask == 0x8000u);
            uint16_t tmask = vt->dirty_tiles[slot];
            if (!vt->dirty_full[slot] && s->w == 1024 && s->h == 1024 && tmask != 0 && tmask != 0xFFFFu) {
                /* Per-tile 4x4 dirty update: only convert the exact 256x256 tiles modified */
                for (int t = 0; t < 16; t++) {
                    if (!(tmask & (1u << t))) continue;
                    int tx = (t & 3) * 256;
                    int ty = (t >> 2) * 256;
                    if (!slot) {
                        for (int y = ty; y < ty + 256; y++) {
                            const uint16_t *src = (const uint16_t *)(s->px + (size_t)y * (size_t)s->pitch) + tx;
                            conv_1555_to_5551_neon(dst16 + (size_t)y * 1024u + tx, src, 256u, has_a);
                        }
                    } else {
                        for (int y = ty; y < ty + 256; y++) {
                            const uint16_t *src = (const uint16_t *)(s->px + (size_t)y * (size_t)s->pitch) + tx;
                            uint16_t *dst = dst16 + (size_t)y * 1024u + tx;
                            for (int x = 0; x < 256; x++) {
                                uint16_t v = src[x];
                                if ((uint32_t)v >= ck_lo && (uint32_t)v <= ck_hi)
                                    dst[x] = 0u;
                                else
                                    dst[x] = (uint16_t)((v << 1) | (has_a ? (v >> 15) : 1u));
                            }
                        }
                    }
                }
            } else {
                int rx0 = 0, ry0 = 0, rx1 = s->w, ry1 = s->h;
                int sub = 0;
                if (!vt->dirty_full[slot] && vt->dirty_valid[slot]) {
                    rx0 = vt->dx0[slot] < 0 ? 0 : vt->dx0[slot];
                    ry0 = vt->dy0[slot] < 0 ? 0 : vt->dy0[slot];
                    rx1 = vt->dx1[slot] > s->w ? s->w : vt->dx1[slot];
                    ry1 = vt->dy1[slot] > s->h ? s->h : vt->dy1[slot];
                    if (rx0 < rx1 && ry0 < ry1 && (rx0 > 0 || ry0 > 0 || rx1 < s->w || ry1 < s->h))
                        sub = 1;
                }
                if (!slot) {
                    if (!sub && s->pitch == s->w * 2) {
                        conv_1555_to_5551_neon(dst16, (const uint16_t *)s->px, n, has_a);
                    } else {
                        size_t rw = (size_t)(rx1 - rx0);
                        for (int y = ry0; y < ry1; y++) {
                            const uint16_t *src = (const uint16_t *)(s->px + (size_t)y * (size_t)s->pitch) + rx0;
                            conv_1555_to_5551_neon(dst16 + (size_t)y * (size_t)s->w + rx0, src, rw, has_a);
                        }
                    }
                } else {
                    for (int y = ry0; y < ry1; y++) {
                        const uint16_t *src = (const uint16_t *)(s->px + (size_t)y * (size_t)s->pitch) + rx0;
                        uint16_t *dst = dst16 + (size_t)y * (size_t)s->w + rx0;
                        int rw = rx1 - rx0;
                        for (int x = 0; x < rw; x++) {
                            uint16_t v = src[x];
                            if ((uint32_t)v >= ck_lo && (uint32_t)v <= ck_hi)
                                dst[x] = 0u;
                            else
                                dst[x] = (uint16_t)((v << 1) | (has_a ? (v >> 15) : 1u));
                        }
                    }
                }
            }
            vt->dirty_full[slot] = 0;
            vt->dirty_valid[slot] = 0;
            vt->dirty_tiles[slot] = 0;
            fmt = GL_RGBA; type = GL_UNSIGNED_SHORT_5_5_5_1;
            pixels = dst16;
        }
        /* 3. Fast native 16-bit ARGB4444 -> GL_UNSIGNED_SHORT_4_4_4_4 */
        else if (s->bpp == 16 && s->gmask == 0x00F0u) {
            int resized = (!vt->stage16[slot] || vt->w[slot] != s->w || vt->h[slot] != s->h);
            if (resized) {
                free(vt->stage16[slot]);
                vt->stage16[slot] = (uint16_t *)malloc(n * 2);
                vt->dirty_full[slot] = 1;
                vt->dirty_tiles[slot] = 0xFFFFu;
            }
            uint16_t *dst16 = vt->stage16[slot];
            if (!dst16) return 0;
            int has_a = (s->amask == 0xF000u);
            uint16_t tmask = vt->dirty_tiles[slot];
            if (!vt->dirty_full[slot] && s->w == 1024 && s->h == 1024 && tmask != 0 && tmask != 0xFFFFu) {
                for (int t = 0; t < 16; t++) {
                    if (!(tmask & (1u << t))) continue;
                    int tx = (t & 3) * 256;
                    int ty = (t >> 2) * 256;
                    if (!slot) {
                        for (int y = ty; y < ty + 256; y++) {
                            const uint16_t *src = (const uint16_t *)(s->px + (size_t)y * (size_t)s->pitch) + tx;
                            conv_4444_to_4444gl_neon(dst16 + (size_t)y * 1024u + tx, src, 256u, has_a);
                        }
                    } else {
                        for (int y = ty; y < ty + 256; y++) {
                            const uint16_t *src = (const uint16_t *)(s->px + (size_t)y * (size_t)s->pitch) + tx;
                            uint16_t *dst = dst16 + (size_t)y * 1024u + tx;
                            for (int x = 0; x < 256; x++) {
                                uint16_t v = src[x];
                                if ((uint32_t)v >= ck_lo && (uint32_t)v <= ck_hi)
                                    dst[x] = 0u;
                                else
                                    dst[x] = (uint16_t)((v << 4) | (has_a ? (v >> 12) : 0x000Fu));
                            }
                        }
                    }
                }
            } else {
                int rx0 = 0, ry0 = 0, rx1 = s->w, ry1 = s->h;
                int sub = 0;
                if (!vt->dirty_full[slot] && vt->dirty_valid[slot]) {
                    rx0 = vt->dx0[slot] < 0 ? 0 : vt->dx0[slot];
                    ry0 = vt->dy0[slot] < 0 ? 0 : vt->dy0[slot];
                    rx1 = vt->dx1[slot] > s->w ? s->w : vt->dx1[slot];
                    ry1 = vt->dy1[slot] > s->h ? s->h : vt->dy1[slot];
                    if (rx0 < rx1 && ry0 < ry1 && (rx0 > 0 || ry0 > 0 || rx1 < s->w || ry1 < s->h))
                        sub = 1;
                }
                if (!slot) {
                    if (!sub && s->pitch == s->w * 2) {
                        conv_4444_to_4444gl_neon(dst16, (const uint16_t *)s->px, n, has_a);
                    } else {
                        size_t rw = (size_t)(rx1 - rx0);
                        for (int y = ry0; y < ry1; y++) {
                            const uint16_t *src = (const uint16_t *)(s->px + (size_t)y * (size_t)s->pitch) + rx0;
                            conv_4444_to_4444gl_neon(dst16 + (size_t)y * (size_t)s->w + rx0, src, rw, has_a);
                        }
                    }
                } else {
                    for (int y = ry0; y < ry1; y++) {
                        const uint16_t *src = (const uint16_t *)(s->px + (size_t)y * (size_t)s->pitch) + rx0;
                        uint16_t *dst = dst16 + (size_t)y * (size_t)s->w + rx0;
                        int rw = rx1 - rx0;
                        for (int x = 0; x < rw; x++) {
                            uint16_t v = src[x];
                            if ((uint32_t)v >= ck_lo && (uint32_t)v <= ck_hi)
                                dst[x] = 0u;
                            else
                                dst[x] = (uint16_t)((v << 4) | (has_a ? (v >> 12) : 0x000Fu));
                        }
                    }
                }
            }
            vt->dirty_full[slot] = 0;
            vt->dirty_valid[slot] = 0;
            vt->dirty_tiles[slot] = 0;
            fmt = GL_RGBA; type = GL_UNSIGNED_SHORT_4_4_4_4;
            pixels = dst16;
        }
        /* 4. Fast colorkeyed or padded RGB565 -> 16-bit RGBA5551 (half bandwidth of RGBA8888) */
        else if (s->bpp == 16 && (s->gmask == 0x07E0u || !s->gmask)) {
            if (n > g_tex16_cap) {
                free(g_tex16_stage);
                g_tex16_stage = (uint16_t *)malloc(n * 2);
                g_tex16_cap = g_tex16_stage ? n : 0;
            }
            if (!g_tex16_stage) return 0;
            if (!slot) {
                for (int y = 0; y < s->h; y++)
                    memcpy(g_tex16_stage + (size_t)y * (size_t)s->w, s->px + (size_t)y * (size_t)s->pitch, (size_t)s->w * 2);
                fmt = GL_RGB; type = GL_UNSIGNED_SHORT_5_6_5;
            } else {
                for (int y = 0; y < s->h; y++) {
                    const uint16_t *src = (const uint16_t *)(s->px + (size_t)y * (size_t)s->pitch);
                    uint16_t *dst = g_tex16_stage + (size_t)y * (size_t)s->w;
                    for (int x = 0; x < s->w; x++) {
                        uint16_t v = src[x];
                        if ((uint32_t)v >= ck_lo && (uint32_t)v <= ck_hi)
                            dst[x] = 0u;
                        else
                            dst[x] = (uint16_t)((v & 0xF800u) | ((v & 0x07C0u) >> 0) | ((v & 0x001Fu) << 1) | 1u);
                    }
                }
                fmt = GL_RGBA; type = GL_UNSIGNED_SHORT_5_5_5_1;
            }
            pixels = g_tex16_stage;
        }
        /* 5. 32-bit or generic fallback (8-bit paletted) */
        else {
            if (n > g_rgba_cap) {
                free(g_rgba_stage);
                g_rgba_stage = (uint32_t *)malloc(n * 4);
                g_rgba_cap = g_rgba_stage ? n : 0;
            }
            if (!g_rgba_stage) return 0;
            if (s->bpp == 32 && (s->gmask == 0xFF00u || !s->gmask)) {
                int has_a = (s->amask != 0);
                for (int y = 0; y < s->h; y++) {
                    const uint32_t *src = (const uint32_t *)(s->px + (size_t)y * (size_t)s->pitch);
                    uint32_t *dst = g_rgba_stage + (size_t)y * (size_t)s->w;
                    for (int x = 0; x < s->w; x++) {
                        uint32_t v = src[x];
                        uint32_t a = (slot && v >= ck_lo && v <= ck_hi) ? 0u
                                   : has_a ? (v >> 24) : 255u;
                        dst[x] = (a << 24) | ((v & 0xFFu) << 16) | (v & 0xFF00u) | ((v >> 16) & 0xFFu);
                    }
                }
            } else if (s->bpp == 8) {
                /* Fast 256-entry palette LUT (avoids 65,536+ float d3d_texel calls: 67 ms -> 0.3 ms) */
                uint32_t lut[256];
                uint32_t pal_base = s->palette ? MEM32(s->palette + 8) : 0;
                for (uint32_t i = 0; i < 256u; i++) {
                    if (slot && i >= ck_lo && i <= ck_hi) {
                        lut[i] = 0u;
                    } else {
                        uint32_t e = pal_base ? MEM32(pal_base + 4u * i) : (i * 0x010101u);
                        lut[i] = 0xFF000000u | (e & 0x00FFFFFFu);
                    }
                }
                for (int y = 0; y < s->h; y++) {
                    const uint8_t *src = s->px + (size_t)y * (size_t)s->pitch;
                    uint32_t *dst = g_rgba_stage + (size_t)y * (size_t)s->w;
                    for (int x = 0; x < s->w; x++) dst[x] = lut[src[x]];
                }
            } else {
                for (int y = 0; y < s->h; y++) {
                    uint32_t *dst = g_rgba_stage + (size_t)y * (size_t)s->w;
                    for (int x = 0; x < s->w; x++) {
                        float c[4];
                        int k = 0;
                        d3d_texel(s, x, y, c, &k);
                        uint32_t r = (uint32_t)(c[0] * 255.0f + 0.5f);
                        uint32_t g = (uint32_t)(c[1] * 255.0f + 0.5f);
                        uint32_t b = (uint32_t)(c[2] * 255.0f + 0.5f);
                        uint32_t a = (slot && k) ? 0u : (uint32_t)(c[3] * 255.0f + 0.5f);
                        dst[x] = (a << 24) | (b << 16) | (g << 8) | r;
                    }
                }
            }
            fmt = GL_RGBA; type = GL_UNSIGNED_BYTE;
            pixels = g_rgba_stage;
        }

#if RE3_VITA_ENABLE_PERF && RE3_VITA_ENABLE_DIAG_LOG
        uint64_t tt1 = sceKernelGetProcessTimeWide();
#endif
        /* Always use glTexImage2D so vitaGL orphans in-flight VRAM textures to its Core-2 GC
         * instead of stalling the render thread in glTexSubImage2D waiting for the GPU. */
        glTexImage2D(GL_TEXTURE_2D, 0, fmt, s->w, s->h, 0, fmt, type, pixels);
        vt->gen[slot] = s->gen;
        vt->w[slot] = s->w;
        vt->h[slot] = s->h;
        vt->fmt[slot] = fmt;
        vt->type[slot] = type;
        vt->wrap_u[slot] = -1;
        vt->wrap_v[slot] = -1;
        vt->filter[slot] = -1;
#if RE3_VITA_ENABLE_PERF
        uint64_t tt2 = sceKernelGetProcessTimeWide();
        g_perf_tex_us += tt2 - tt0;
#if RE3_VITA_ENABLE_DIAG_LOG
        if (tt2 - tt0 > 12000ull) {
            static int s_slow_tex_logs;
            if (s_slow_tex_logs < 10) {
                s_slow_tex_logs++;
                fprintf(stderr, "[vita] slow texup %dx%d bpp=%d gmask=0x%X slot=%d: conv=%.1fms gl=%.1fms\n",
                        s->w, s->h, s->bpp, s->gmask, slot,
                        (float)(tt1 - tt0) * 0.001f, (float)(tt2 - tt1) * 0.001f);
                fflush(stderr);
            }
        }
#endif
#endif
    }

    if (vt->filter[slot] != linear) {
        GLint f = linear ? GL_LINEAR : GL_NEAREST;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, f);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, f);
        vt->filter[slot] = linear;
    }
    if (vt->wrap_u[slot] != wrap_u) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap_u ? GL_REPEAT : GL_CLAMP_TO_EDGE);
        vt->wrap_u[slot] = wrap_u;
    }
    if (vt->wrap_v[slot] != wrap_v) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap_v ? GL_REPEAT : GL_CLAMP_TO_EDGE);
        vt->wrap_v[slot] = wrap_v;
    }
    return tid;
}

static int atlas_use_unified(surf_t *s, int colorkey) {
    if (!s) return 0;
    vita_tex_t *vt = get_or_alloc_vita_tex(s);
    if (!vt) return 0;
    int slot = (colorkey && s->ck_src) ? 1 : 0;
    if (vt->stable_gen[slot] != s->gen) {
        vt->stable_gen[slot] = s->gen;
        vt->stable_frame[slot] = g_present_frame_seq;
        vt->stable_count[slot] = 0;
    } else if (vt->stable_frame[slot] != g_present_frame_seq) {
        vt->stable_frame[slot] = g_present_frame_seq;
        if (vt->stable_count[slot] < 255u) vt->stable_count[slot]++;
    }
    return vt->stable_count[slot] >= 2u;
}

static inline void clamp_uv_to_tile_inset(vita_vtx_t *o0, vita_vtx_t *o1, vita_vtx_t *o2, int tile) {
    float tx0 = (float)(tile & 3) * 0.25f + (0.5f / 1024.0f);
    float tx1 = (float)((tile & 3) + 1) * 0.25f - (0.5f / 1024.0f);
    float ty0 = (float)(tile >> 2) * 0.25f + (0.5f / 1024.0f);
    float ty1 = (float)((tile >> 2) + 1) * 0.25f - (0.5f / 1024.0f);
    vita_vtx_t *vs[3] = { o0, o1, o2 };
    for (int k = 0; k < 3; k++) {
        if (vs[k]->u < tx0) vs[k]->u = tx0;
        else if (vs[k]->u > tx1) vs[k]->u = tx1;
        if (vs[k]->v < ty0) vs[k]->v = ty0;
        else if (vs[k]->v > ty1) vs[k]->v = ty1;
    }
}

static inline int is_tiled_atlas(const surf_t *s) {
    return s && s->w == 1024 && s->h == 1024 && s->bpp == 16 &&
           (s->gmask == 0x03E0u || s->gmask == 0x00F0u);
}

static inline int pick_atlas_tile(const surf_t *s,
                                  float u0, float v0, float u1, float v1, float u2, float v2) {
    if (!is_tiled_atlas(s)) return -1;
    float uc = (u0 + u1 + u2) * (1.0f / 3.0f);
    float vc = (v0 + v1 + v2) * (1.0f / 3.0f);
    int tx = (int)(uc * 4.0f);
    int ty = (int)(vc * 4.0f);
    if ((unsigned)tx >= 4u || (unsigned)ty >= 4u) return -1;
    float xlo = (float)tx * 0.25f - 0.0005f;
    float xhi = (float)(tx + 1) * 0.25f + 0.0005f;
    float ylo = (float)ty * 0.25f - 0.0005f;
    float yhi = (float)(ty + 1) * 0.25f + 0.0005f;
    if (u0 < xlo || u0 > xhi || u1 < xlo || u1 > xhi || u2 < xlo || u2 > xhi ||
        v0 < ylo || v0 > yhi || v1 < ylo || v1 > yhi || v2 < ylo || v2 > yhi)
        return -1;
    return ty * 4 + tx;
}

/* ---- Independent 256x256 tile upload for 1024x1024 atlases (128KB vs 2MB!) ---- */
static GLuint get_gl_tile_texture(surf_t *s, int colorkey, int tile, int linear) {
    if (!s || !s->px || (unsigned)tile >= 16u) return 0;
    vita_tex_t *vt = get_or_alloc_vita_tex(s);
    if (!vt) return 0;

    int slot = (colorkey && s->ck_src) ? 1 : 0;
    if (vt->tile_px[slot] != s->px || vt->tile_w[slot] != s->w || vt->tile_h[slot] != s->h) {
        memset(vt->tile_valid[slot], 0, 16);
        vt->tile_px[slot] = s->px;
        vt->tile_w[slot] = s->w;
        vt->tile_h[slot] = s->h;
    }
    if (!vt->tile_tex[slot][tile]) {
        glGenTextures(1, &vt->tile_tex[slot][tile]);
        vt->tile_filter[slot][tile] = -1;
    }
    GLuint tid = vt->tile_tex[slot][tile];
    if (!g_gl.valid || g_gl.tex_id != tid) {
        glBindTexture(GL_TEXTURE_2D, tid);
        g_gl.tex_id = tid;
    }

    if (!vt->tile_valid[slot][tile]) {
#if RE3_VITA_ENABLE_PERF
        uint64_t tt0 = sceKernelGetProcessTimeWide();
        g_perf_tex_up++;
#endif
        int tx = (tile & 3) * 256;
        int ty = (tile >> 2) * 256;
        uint32_t ck_lo = s->ck_lo;
        uint32_t ck_hi = s->ck_hi < s->ck_lo ? s->ck_lo : s->ck_hi;
        GLenum type;

        if (s->gmask == 0x03E0u) {
            int has_a = (s->amask == 0x8000u);
            if (!slot) {
                for (int y = 0; y < 256; y++) {
                    const uint16_t *src = (const uint16_t *)(s->px + (size_t)(ty + y) * (size_t)s->pitch) + tx;
                    conv_1555_to_5551_neon(g_tile256_stage + (size_t)y * 256u, src, 256u, has_a);
                }
            } else {
                for (int y = 0; y < 256; y++) {
                    const uint16_t *src = (const uint16_t *)(s->px + (size_t)(ty + y) * (size_t)s->pitch) + tx;
                    uint16_t *dst = g_tile256_stage + (size_t)y * 256u;
                    for (int x = 0; x < 256; x++) {
                        uint16_t v = src[x];
                        if ((uint32_t)v >= ck_lo && (uint32_t)v <= ck_hi)
                            dst[x] = 0u;
                        else
                            dst[x] = (uint16_t)((v << 1) | (has_a ? (v >> 15) : 1u));
                    }
                }
            }
            type = GL_UNSIGNED_SHORT_5_5_5_1;
        } else {
            int has_a = (s->amask == 0xF000u);
            if (!slot) {
                for (int y = 0; y < 256; y++) {
                    const uint16_t *src = (const uint16_t *)(s->px + (size_t)(ty + y) * (size_t)s->pitch) + tx;
                    conv_4444_to_4444gl_neon(g_tile256_stage + (size_t)y * 256u, src, 256u, has_a);
                }
            } else {
                for (int y = 0; y < 256; y++) {
                    const uint16_t *src = (const uint16_t *)(s->px + (size_t)(ty + y) * (size_t)s->pitch) + tx;
                    uint16_t *dst = g_tile256_stage + (size_t)y * 256u;
                    for (int x = 0; x < 256; x++) {
                        uint16_t v = src[x];
                        if ((uint32_t)v >= ck_lo && (uint32_t)v <= ck_hi)
                            dst[x] = 0u;
                        else
                            dst[x] = (uint16_t)((v << 4) | (has_a ? (v >> 12) : 0x000Fu));
                    }
                }
            }
            type = GL_UNSIGNED_SHORT_4_4_4_4;
        }

        /* Orphan-safe 128 KB upload (16x smaller than 2 MB full atlas, zero blink/tearing) */
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 256, 0, GL_RGBA, type, g_tile256_stage);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        vt->tile_valid[slot][tile] = 1;
        vt->tile_filter[slot][tile] = -1;
#if RE3_VITA_ENABLE_PERF
        g_perf_tex_us += sceKernelGetProcessTimeWide() - tt0;
#endif
    }
    if (vt->tile_filter[slot][tile] != linear) {
        GLint f = linear ? GL_LINEAR : GL_NEAREST;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, f);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, f);
        vt->tile_filter[slot][tile] = (int8_t)linear;
    }
    return tid;
}

/* ---- D3D6 state -> OpenGL state translation ---- */
static GLenum d3d_cmp(int f) {
    switch (f) {
    case 1: return GL_NEVER;
    case 2: return GL_LESS;
    case 3: return GL_EQUAL;
    case 4: return GL_LEQUAL;
    case 5: return GL_GREATER;
    case 6: return GL_NOTEQUAL;
    case 7: return GL_GEQUAL;
    default: return GL_ALWAYS;
    }
}

static GLenum d3d_blend(int b) {
    switch (b) {
    case 1:  return GL_ZERO;
    case 2:  return GL_ONE;
    case 3:  return GL_SRC_COLOR;
    case 4:  return GL_ONE_MINUS_SRC_COLOR;
    case 5:  return GL_SRC_ALPHA;
    case 6:  return GL_ONE_MINUS_SRC_ALPHA;
    case 7:  return GL_DST_ALPHA;
    case 8:  return GL_ONE_MINUS_DST_ALPHA;
    case 9:  return GL_DST_COLOR;
    case 10: return GL_ONE_MINUS_DST_COLOR;
    case 11: return GL_SRC_ALPHA_SATURATE;
    case 12: return GL_SRC_ALPHA;
    case 13: return GL_ONE_MINUS_SRC_ALPHA;
    default: return GL_ONE;
    }
}

static void begin_gpu_frame(void) {
    if (g_frame_started) return;
    drain_dead_textures();

    if (g_fbo_ready) {
        glBindFramebuffer(GL_FRAMEBUFFER, g_fbo);
        glDisable(GL_SCISSOR_TEST);
        glViewport(0, 0, g_fbo_w, g_fbo_h);
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        glDepthMask(GL_TRUE);
        glClearDepthf(1.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glEnable(GL_SCISSOR_TEST);
        glScissor(0, 0, g_fbo_w, g_fbo_h);
    } else {
        /* Clear full 960x544 display (clean black pillarboxes) and reset depth buffer */
        glDisable(GL_SCISSOR_TEST);
        glViewport(0, 0, VITA_W, VITA_H);
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        glDepthMask(GL_TRUE);
        glClearDepthf(1.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

        glViewport(g_vp_x, g_vp_y, g_vp_w, g_vp_h);
        glEnable(GL_SCISSOR_TEST);
        glScissor(g_sc_x, g_sc_y, g_sc_w, g_sc_h);
    }
    gl_cache_invalidate();
    g_frame_started = 1;
    g_target_bg_drawn = 0;
}

static void flush_batch(void) {
    if (g_vtx_count <= 0) return;
#if RE3_VITA_ENABLE_PERF
    uint64_t gl_t0 = sceKernelGetProcessTimeWide();
    uint64_t tex_us0 = g_perf_tex_us;
#endif

    const batch_key_t *k = &g_batch_key;
    int full = !g_gl.valid;
    int vx, vy, vw, vh, sx, sy, sw, sh;
    get_scene_rect(&vx, &vy, &vw, &vh, &sx, &sy, &sw, &sh);

    if (full || g_gl.vp_x != vx || g_gl.vp_y != vy || g_gl.vp_w != vw || g_gl.vp_h != vh) {
        glViewport(vx, vy, vw, vh);
        glEnable(GL_SCISSOR_TEST);
        glScissor(sx, sy, sw, sh);
        g_gl.vp_x = vx; g_gl.vp_y = vy; g_gl.vp_w = vw; g_gl.vp_h = vh;
    }

    int want_tex = 0;
    if (k->tex && k->tex_env != 0) {
        GLuint tid = (k->tile >= 0)
            ? get_gl_tile_texture(k->tex, k->colorkey, k->tile, k->linear)
            : get_gl_texture(k->tex, k->colorkey, k->wrap_u, k->wrap_v, k->linear);
        if (tid) {
            want_tex = 1;
            if (full || !g_gl.tex_on) {
                glEnable(GL_TEXTURE_2D);
                g_gl.tex_on = 1;
            }
            GLint mode = (k->tex_env == 2) ? GL_REPLACE : (k->tex_env == 3) ? GL_ADD : GL_MODULATE;
            if (full || g_gl.tex_env != mode) {
                glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, mode);
                g_gl.tex_env = mode;
            }
        }
    }
    if (!want_tex && (full || g_gl.tex_on)) {
        glDisable(GL_TEXTURE_2D);
        g_gl.tex_on = 0;
    }

    if (full || g_gl.ztest != k->zenable) {
        if (k->zenable) glEnable(GL_DEPTH_TEST);
        else glDisable(GL_DEPTH_TEST);
        g_gl.ztest = k->zenable;
        g_gl.zfunc = -1;
    }
    if (k->zenable && g_gl.zfunc != k->zfunc) {
        glDepthFunc(d3d_cmp(k->zfunc));
        g_gl.zfunc = k->zfunc;
    }
    int want_zmask = k->zenable ? k->zwrite : 0;
    if (full || g_gl.zmask != want_zmask) {
        glDepthMask(want_zmask ? GL_TRUE : GL_FALSE);
        g_gl.zmask = want_zmask;
    }

    int want_atest = 0, want_afunc = 8;
    uint8_t want_aref = 0;
    if (k->alphatest) {
        want_atest = 1; want_afunc = k->alphafunc; want_aref = k->alpharef;
    } else if (k->colorkey && k->tex && k->tex->ck_src) {
        want_atest = 1; want_afunc = 5; want_aref = 128; /* GL_GREATER, 0.5 */
    }
    if (full || g_gl.atest != want_atest) {
        if (want_atest) glEnable(GL_ALPHA_TEST);
        else glDisable(GL_ALPHA_TEST);
        g_gl.atest = want_atest;
        g_gl.afunc = -1;
    }
    if (want_atest && (g_gl.afunc != want_afunc || g_gl.aref != want_aref)) {
        glAlphaFunc(d3d_cmp(want_afunc), (float)want_aref * (1.0f / 255.0f));
        g_gl.afunc = want_afunc;
        g_gl.aref = want_aref;
    }

    if (full || g_gl.blend != k->blend) {
        if (k->blend) glEnable(GL_BLEND);
        else glDisable(GL_BLEND);
        g_gl.blend = k->blend;
        g_gl.bsrc = -1; g_gl.bdst = -1; g_gl.bop = -1;
    }
    if (k->blend && (g_gl.bsrc != k->srcblend || g_gl.bdst != k->dstblend)) {
        glBlendFunc(d3d_blend(k->srcblend), d3d_blend(k->dstblend));
        g_gl.bsrc = k->srcblend; g_gl.bdst = k->dstblend;
    }
    if (k->blend && (full || g_gl.bop != k->blendop)) {
        glBlendEquation(k->blendop ? GL_FUNC_REVERSE_SUBTRACT : GL_FUNC_ADD);
        g_gl.bop = k->blendop;
    }

    int want_cull = (k->cull == 2 || k->cull == 3) ? k->cull : 0;
    if (full || g_gl.cull != want_cull) {
        if (want_cull == 2) {
            glEnable(GL_CULL_FACE);
            glFrontFace(GL_CCW);
            glCullFace(GL_BACK);
        } else if (want_cull == 3) {
            glEnable(GL_CULL_FACE);
            glFrontFace(GL_CW);
            glCullFace(GL_BACK);
        } else {
            glDisable(GL_CULL_FACE);
        }
        g_gl.cull = want_cull;
    }

    if (full) {
        glEnableClientState(GL_VERTEX_ARRAY);
        glEnableClientState(GL_COLOR_ARRAY);
        glVertexPointer(4, GL_FLOAT, sizeof(vita_vtx_t), &g_vtx[0].x);
        glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(vita_vtx_t), &g_vtx[0].r);
        g_gl.cs_col = 1;
        g_gl.ptr_uv = 0;
    } else if (!g_gl.cs_col) {
        glEnableClientState(GL_COLOR_ARRAY);
        glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(vita_vtx_t), &g_vtx[0].r);
        g_gl.cs_col = 1;
    }
    if (full || g_gl.cs_uv != want_tex) {
        if (want_tex) glEnableClientState(GL_TEXTURE_COORD_ARRAY);
        else glDisableClientState(GL_TEXTURE_COORD_ARRAY);
        g_gl.cs_uv = want_tex;
    }
    if (want_tex && !g_gl.ptr_uv) {
        glTexCoordPointer(2, GL_FLOAT, sizeof(vita_vtx_t), &g_vtx[0].u);
        g_gl.ptr_uv = 1;
    }
    g_gl.valid = 1;

#if RE3_VITA_ENABLE_SNAP
    if (k->linear && g_vtx_count > 0) {
        float zmin = 1.0f, zmax = 0.0f;
        for (int vi = 0; vi < g_vtx_count; vi++) {
            float vw = g_vtx[vi].w;
            float zd = (vw != 0.0f ? (g_vtx[vi].z / vw) : g_vtx[vi].z) * 0.5f + 0.5f;
            if (vi == 0 || zd < zmin) zmin = zd;
            if (vi == 0 || zd > zmax) zmax = zd;
        }
        g_snap_lin_valid = 1;
        g_snap_lin_zfunc = k->zfunc;
        g_snap_lin_ztest = k->zenable;
        g_snap_lin_zwrite = k->zwrite;
        g_snap_lin_afunc = k->alphafunc;
        g_snap_lin_aref = k->alpharef;
        g_snap_lin_cull = k->cull;
        g_snap_lin_zmin = zmin;
        g_snap_lin_zmax = zmax;
    }
#endif

    glDrawArrays(GL_TRIANGLES, 0, g_vtx_count);
#if RE3_VITA_ENABLE_DIAG_LOG
    g_tris_drawn += (uint32_t)(g_vtx_count / 3);
#endif
#if RE3_VITA_ENABLE_PERF
    {
        uint64_t gl_dt = sceKernelGetProcessTimeWide() - gl_t0;
        uint64_t tex_dt = g_perf_tex_us - tex_us0;
        if (gl_dt > tex_dt) g_perf_gl_us += gl_dt - tex_dt;
        uint32_t tris = (uint32_t)(g_vtx_count / 3);
        g_perf_tris += tris;
        g_perf_batches++;
    }
#endif
    g_vtx_count = 0;
}

/* Classify axis-aligned 2D sprite/UI/HUD quad triangles (uniform RHW, one horizontal edge,
 * one vertical edge) vs perspective 3D mesh triangles. Used both to keep 2D/UI crisp at
 * GL_NEAREST while enabling GL_LINEAR for 3D geometry, and to apply half-texel UV inset. */
static inline int is_2d_sprite_tri_uv(float x0, float y0, float rhw0, float u0, float v0,
                                      float x1, float y1, float rhw1, float u1, float v1,
                                      float x2, float y2, float rhw2, float u2, float v2) {
    if (rhw0 != rhw1 || rhw0 != rhw2) {
        float tol = 1e-4f * fabsf(rhw0);
        if (tol < 1e-6f) tol = 1e-6f;
        if (fabsf(rhw0 - rhw1) > tol || fabsf(rhw0 - rhw2) > tol) return 0;
    }
    int has_h = (fabsf(y0 - y1) < 0.05f || fabsf(y1 - y2) < 0.05f || fabsf(y0 - y2) < 0.05f);
    int has_v = (fabsf(x0 - x1) < 0.05f || fabsf(x1 - x2) < 0.05f || fabsf(x0 - x2) < 0.05f);
    if (!has_h || !has_v) return 0;
    int uv_h = (fabsf(v0 - v1) < 1e-4f || fabsf(v1 - v2) < 1e-4f || fabsf(v0 - v2) < 1e-4f);
    int uv_v = (fabsf(u0 - u1) < 1e-4f || fabsf(u1 - u2) < 1e-4f || fabsf(u0 - u2) < 1e-4f);
    return uv_h && uv_v;
}

/* Inset UVs by half a texel (0.5 / tex_size) for axis-aligned 2D sprite/UI/background
 * triangles so non-integer 640x480 -> 726x544 scaling never samples neighboring atlas
 * transparent/black border texels (eliminates black seam lines between connected sprites). */
static inline void inset_2d_sprite_uv_only(vita_vtx_t *v0, vita_vtx_t *v1, vita_vtx_t *v2,
                                           const surf_t *tex) {
    if (!tex || tex->w <= 0 || tex->h <= 0) return;

    float umin = v0->u, umax = v0->u;
    if (v1->u < umin) umin = v1->u; else if (v1->u > umax) umax = v1->u;
    if (v2->u < umin) umin = v2->u; else if (v2->u > umax) umax = v2->u;

    float vmin = v0->v, vmax = v0->v;
    if (v1->v < vmin) vmin = v1->v; else if (v1->v > vmax) vmax = v1->v;
    if (v2->v < vmin) vmin = v2->v; else if (v2->v > vmax) vmax = v2->v;

    if (umin < -0.002f || umax > 1.002f || vmin < -0.002f || vmax > 1.002f) return;

    float du = 0.5f / (float)tex->w;
    float dv = 0.5f / (float)tex->h;
    float uspan = umax - umin;
    if (uspan > 2.0f * du) {
        float ulo = umin + du;
        float s = (uspan - 2.0f * du) / uspan;
        v0->u = ulo + (v0->u - umin) * s;
        v1->u = ulo + (v1->u - umin) * s;
        v2->u = ulo + (v2->u - umin) * s;
    }
    float vspan = vmax - vmin;
    if (vspan > 2.0f * dv) {
        float vlo = vmin + dv;
        float s = (vspan - 2.0f * dv) / vspan;
        v0->v = vlo + (v0->v - vmin) * s;
        v1->v = vlo + (v1->v - vmin) * s;
        v2->v = vlo + (v2->v - vmin) * s;
    }
}

static inline uint8_t clamp_u8(float v) {
    if (v <= 0.0f) return 0;
    if (v >= 1.0f) return 255;
    return (uint8_t)(v * 255.0f + 0.5f);
}

static inline void emit_vtx(vita_vtx_t *out, const rvert_t *v, const rvert_t *col_src,
                            float inv_w, float inv_h, int force_alpha_opaque,
                            int use_tfactor_rgb, int use_tfactor_a, const float tfactor[4]) {
    float nx = v->x * inv_w * 2.0f - 1.0f;
    float ny = 1.0f - v->y * inv_h * 2.0f;
    float zd = v->z;
    if (zd < 0.0f) zd = 0.0f;
    else if (zd > 1.0f) zd = 1.0f;
    float nz = zd * 2.0f - 1.0f;

    /* 4D clip-space coordinates give SGX543 hardware perspective-correct texturing */
    float w = (v->rhw > 1e-5f && v->rhw < 1e5f) ? (1.0f / v->rhw) : 1.0f;
    out->x = nx * w;
    out->y = ny * w;
    out->z = nz * w;
    out->w = w;
    out->u = v->u;
    out->v = v->v;

    if (use_tfactor_rgb) {
        out->r = clamp_u8(tfactor[0]);
        out->g = clamp_u8(tfactor[1]);
        out->b = clamp_u8(tfactor[2]);
    } else {
        out->r = clamp_u8(col_src->r);
        out->g = clamp_u8(col_src->g);
        out->b = clamp_u8(col_src->b);
    }

    if (use_tfactor_a) {
        out->a = clamp_u8(tfactor[3]);
    } else if (force_alpha_opaque) {
        out->a = 255;
    } else {
        out->a = clamp_u8(col_src->a);
    }
    out->pad = 0;
}

static void ensure_target_bg_underlay(surf_t *target) {
    if (g_target_bg_drawn) return;
    g_target_bg_drawn = 1;

    if (g_deferred_bg_dst == target && g_deferred_bg_src && g_deferred_bg_src->px) {
        surf_t *src = g_deferred_bg_src;
        upload_bg_if_changed(src->px, src->w, src->h, src->pitch, src->bpp, NULL, src->gen, 0);
        draw_bg_quad_scene();
        g_target_last_gen = target->gen;
    } else if (target->px && target->gen != g_target_last_gen) {
        upload_bg_if_changed(target->px, target->w, target->h, target->pitch, target->bpp, NULL, target->gen, 0);
        draw_bg_quad_scene();
        g_target_last_gen = target->gen;
    }
}

static void make_batch_key(const rstate_t *st, batch_key_t *k,
                           int *force_a_opaque, int *use_tf_rgb, int *use_tf_a) {
    memset(k, 0, sizeof *k);
    *force_a_opaque = 0;
    *use_tf_rgb = 0;
    *use_tf_a = 0;

    int tex_env = 0;
    if (st->tex && st->colorop != 1) {
        int a1 = st->colorarg1 & 0xF;
        if (st->colorop == 2 && a1 != 2) {
            /* SELECTARG1 = diffuse/current/tfactor (ignore texture color) */
            tex_env = 0;
            if (a1 == 3) *use_tf_rgb = 1;
        } else if (st->colorop == 2 && a1 == 2) {
            tex_env = 2; /* GL_REPLACE */
        } else if (st->colorop == 7) {
            tex_env = 3; /* GL_ADD */
        } else {
            tex_env = 1; /* GL_MODULATE */
            if ((st->colorarg1 & 0xF) == 3 || (st->colorarg2 & 0xF) == 3) *use_tf_rgb = 1;
        }
    } else if (st->colorop == 2 && (st->colorarg1 & 0xF) == 3) {
        *use_tf_rgb = 1;
    }

    /* Match D3D6 stage-0 alphaop: default SELECTARG1(TEXTURE) ignores vertex diffuse alpha */
    if (st->tex && tex_env != 0) {
        if (st->alphaop == 2 && (st->alphaarg1 & 0xF) == 2) {
            *force_a_opaque = 1;
        } else if (st->alphaop == 2 && (st->alphaarg1 & 0xF) == 3) {
            *use_tf_a = 1;
        }
    } else if (st->alphaop == 2 && (st->alphaarg1 & 0xF) == 3) {
        *use_tf_a = 1;
    }

    /* Normalize inactive state fields so irrelevant D3D state churn never splits GPU batches */
    k->tex = (tex_env != 0) ? st->tex : NULL;
    k->tex_env = tex_env;
    k->zenable = (st->zenable && st->zbuf) ? 1 : 0;
    k->zwrite = k->zenable ? (st->zwrite ? 1 : 0) : 0;
    k->zfunc = k->zenable ? st->zfunc : 0;
    k->blend = (st->blend && !(st->srcblend == 2 && st->dstblend == 1 && !st->blendop)) ? 1 : 0;
    k->srcblend = k->blend ? st->srcblend : 0;
    k->dstblend = k->blend ? st->dstblend : 0;
    k->blendop = k->blend ? st->blendop : 0;
    k->alphatest = (st->alphatest && st->alphafunc != 8) ? 1 : 0;
    k->alphafunc = k->alphatest ? st->alphafunc : 0;
    k->alpharef = k->alphatest ? (uint8_t)(st->alpharef < 0 ? 0 : st->alpharef > 255 ? 255 : (int)st->alpharef) : 0;
    k->colorkey = (k->tex && st->colorkey && k->tex->ck_src) ? 1 : 0;
    k->cull = (st->cull == 2 || st->cull == 3) ? st->cull : 0;
    k->wrap_u = k->tex ? (st->wrap_u ? 1 : 0) : 0;
    k->wrap_v = k->tex ? (st->wrap_v ? 1 : 0) : 0;
    k->tile = -1;
}

/* Reject triangles completely outside the 640x480 target clip rect or zero-area degenerate */
static inline int tri_culled(float x0, float y0, float x1, float y1, float x2, float y2,
                             float cl, float ct, float cr, float cb) {
    if ((x0 < cl && x1 < cl && x2 < cl) || (x0 > cr && x1 > cr && x2 > cr) ||
        (y0 < ct && y1 < ct && y2 < ct) || (y0 > cb && y1 > cb && y2 > cb))
        return 1;
    if ((x0 == x1 && y0 == y1) || (x1 == x2 && y1 == y2) || (x0 == x2 && y0 == y2))
        return 1;
    return 0;
}

/* ---- d3d_gpu_t callbacks ---- */
static inline void emit_raw_xyzrhw(vita_vtx_t *out, const uint8_t *vp, const uint8_t *col_vp,
                                   int off_dif, int off_uv, float sx, float sy,
                                   int force_a_opaque, int use_tf_rgb, int use_tf_a,
                                   uint8_t tf_r, uint8_t tf_g, uint8_t tf_b, uint8_t tf_a) {
    const float *f = (const float *)(const void *)vp;
    float nx = f[0] * sx - 1.0f;
    float ny = 1.0f - f[1] * sy;
    float zd = f[2];
    if (zd < 0.0f) zd = 0.0f;
    else if (zd > 1.0f) zd = 1.0f;
    float nz = zd * 2.0f - 1.0f;
    float rhw = f[3];
    if (__builtin_expect(rhw == 1.0f, 1)) {
        out->x = nx;
        out->y = ny;
        out->z = nz;
        out->w = 1.0f;
    } else {
        float w = (rhw > 1e-5f && rhw < 1e5f) ? (1.0f / rhw) : 1.0f;
        out->x = nx * w;
        out->y = ny * w;
        out->z = nz * w;
        out->w = w;
    }
    if (off_uv >= 0) {
        const float *uv = (const float *)(const void *)(vp + off_uv);
        out->u = uv[0];
        out->v = uv[1];
    } else {
        out->u = 0.0f;
        out->v = 0.0f;
    }
    uint32_t dif = 0xFFFFFFFFu;
    if (off_dif >= 0) memcpy(&dif, col_vp + off_dif, 4);
    if (use_tf_rgb) {
        out->r = tf_r; out->g = tf_g; out->b = tf_b;
    } else {
        out->r = (uint8_t)((dif >> 16) & 0xFFu);
        out->g = (uint8_t)((dif >> 8) & 0xFFu);
        out->b = (uint8_t)(dif & 0xFFu);
    }
    if (use_tf_a) out->a = tf_a;
    else if (force_a_opaque) out->a = 255;
    else out->a = (uint8_t)(dif >> 24);
    out->pad = 0;
}

static int gpu_draw_prim(const rstate_t *st, uint32_t type, uint32_t fvf,
                         const uint8_t *verts, uint32_t stride, uint32_t nverts,
                         const uint16_t *idx, uint32_t nidx) {
    if (!st || !st->target || !gl_ready() || !is_display_surf(st->target)) return -1;
    uint32_t n = idx ? nidx : nverts;
    if (n < 3) return 0;

    int off = 16;
    if (fvf & 0x010) off += 12;
    if (fvf & 0x020) off += 4;
    int off_dif = -1, off_uv = -1;
    if (fvf & 0x040) { off_dif = off; off += 4; }
    if (fvf & 0x080) off += 4;
    if ((fvf >> 8) & 0xF) off_uv = off;

    pthread_mutex_lock(&g_gl_mu);
#if RE3_VITA_ENABLE_SNAP
    g_snap_draws3d++;
    g_snap_clip_valid = 1;
    g_snap_clip_l = st->clip_l;
    g_snap_clip_t = st->clip_t;
    g_snap_clip_r = st->clip_r;
    g_snap_clip_b = st->clip_b;
#endif
#if RE3_VITA_ENABLE_PERF
    uint64_t sub0 = g_perf_gl_us + g_perf_tex_us + g_perf_bg2d_us;
#endif
#if RE3_VITA_ENABLE_DIAG_LOG
    if (!g_logged_tri) {
        g_logged_tri = 1;
        fprintf(stderr, "[vita] first 3D GPU primitive (%dx%d tex=%d z=%d)\n",
                st->target->w, st->target->h, st->tex != NULL, st->zenable);
        fflush(stderr);
        sceIoSync("ux0:", 0);
    }
#endif
    begin_gpu_frame();
    ensure_target_bg_underlay(st->target);

    batch_key_t key;
    int force_a_opaque = 0, use_tf_rgb = 0, use_tf_a = 0;
    make_batch_key(st, &key, &force_a_opaque, &use_tf_rgb, &use_tf_a);

    /* Force GL_CLAMP_TO_EDGE on non-tiling 2D/UI/background/atlas primitives (UVs in [0,1]) */
    if (key.tex && off_uv >= 0 && (key.wrap_u || key.wrap_v)) {
        int any_wrap = 0;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t vi = idx ? idx[i] : i;
            const float *uv = (const float *)(const void *)(verts + (size_t)stride * (size_t)vi + off_uv);
            if (uv[0] < -0.01f || uv[0] > 1.01f || uv[1] < -0.01f || uv[1] > 1.01f) {
                any_wrap = 1;
                break;
            }
        }
        if (!any_wrap) {
            key.wrap_u = 0;
            key.wrap_v = 0;
        }
    }

    int tiled = (key.tex && off_uv >= 0 && is_tiled_atlas(key.tex));
    int unified = (tiled && atlas_use_unified(key.tex, key.colorkey));
    int tile_split = (tiled && !unified);
    if (g_vtx_count > 0) {
        batch_key_t cmp_key = key;
        cmp_key.linear = g_batch_key.linear;
        if (tile_split) {
            cmp_key.tile = g_batch_key.tile;
            if (g_batch_key.tile >= 0) { cmp_key.wrap_u = 0; cmp_key.wrap_v = 0; }
        }
        if (memcmp(&cmp_key, &g_batch_key, sizeof cmp_key) != 0) flush_batch();
    }

    float cl = (float)st->clip_l, ct = (float)st->clip_t;
    float cr = (float)st->clip_r, cb = (float)st->clip_b;
    float sx = 2.0f / (float)st->target->w;
    float sy = 2.0f / (float)st->target->h;
    uint8_t tf_r = clamp_u8(st->tfactor[0]), tf_g = clamp_u8(st->tfactor[1]);
    uint8_t tf_b = clamp_u8(st->tfactor[2]), tf_a = clamp_u8(st->tfactor[3]);
    int flat = st->flat;
    const surf_t *tex = key.tex;
    int tris = 0;

    uint32_t step = (type == 4) ? 3u : 1u;
    uint32_t i0_start = (type == 6) ? 1u : 0u;
    uint32_t limit = (type == 6) ? (n - 1u) : (n - 2u);
    for (uint32_t i = i0_start; i < limit; i += step) {
        uint32_t ia, ib, ic;
        if (type == 4) {
            ia = idx ? idx[i] : i;
            ib = idx ? idx[i + 1] : (i + 1);
            ic = idx ? idx[i + 2] : (i + 2);
        } else if (type == 5) {
            if (i & 1u) {
                ia = idx ? idx[i + 1] : (i + 1);
                ib = idx ? idx[i] : i;
            } else {
                ia = idx ? idx[i] : i;
                ib = idx ? idx[i + 1] : (i + 1);
            }
            ic = idx ? idx[i + 2] : (i + 2);
        } else {
            ia = idx ? idx[0] : 0;
            ib = idx ? idx[i] : i;
            ic = idx ? idx[i + 1] : (i + 1);
        }
        const uint8_t *va = verts + (size_t)stride * (size_t)ia;
        const uint8_t *vb = verts + (size_t)stride * (size_t)ib;
        const uint8_t *vc = verts + (size_t)stride * (size_t)ic;
        const float *fa = (const float *)(const void *)va;
        const float *fb = (const float *)(const void *)vb;
        const float *fc = (const float *)(const void *)vc;
        if (tri_culled(fa[0], fa[1], fb[0], fb[1], fc[0], fc[1], cl, ct, cr, cb)) {
#if RE3_VITA_ENABLE_PERF
            g_perf_culled++;
#endif
#if RE3_VITA_ENABLE_SNAP
            g_snap_cull3d++;
#endif
            continue;
        }
        const float *uva = (off_uv >= 0) ? (const float *)(const void *)(va + off_uv) : NULL;
        const float *uvb = (off_uv >= 0) ? (const float *)(const void *)(vb + off_uv) : NULL;
        const float *uvc = (off_uv >= 0) ? (const float *)(const void *)(vc + off_uv) : NULL;
        int is_2d = (tex && uva)
            ? is_2d_sprite_tri_uv(fa[0], fa[1], fa[3], uva[0], uva[1],
                                  fb[0], fb[1], fb[3], uvb[0], uvb[1],
                                  fc[0], fc[1], fc[3], uvc[0], uvc[1])
            : 1;
        int tri_linear = (tex && !is_2d) ? 1 : 0;
        if (tile_split) {
            int tile = pick_atlas_tile(tex, uva[0], uva[1], uvb[0], uvb[1], uvc[0], uvc[1]);
            if (g_vtx_count > 0 && (g_vtx_count + 3 > MAX_BATCH_VERTS || g_batch_key.tile != tile || g_batch_key.linear != tri_linear)) {
                flush_batch();
            }
            if (g_vtx_count == 0) {
                g_batch_key = key;
                g_batch_key.tile = tile;
                g_batch_key.linear = tri_linear;
                if (tile >= 0) { g_batch_key.wrap_u = 0; g_batch_key.wrap_v = 0; }
            }
            vita_vtx_t *o0 = &g_vtx[g_vtx_count + 0];
            vita_vtx_t *o1 = &g_vtx[g_vtx_count + 1];
            vita_vtx_t *o2 = &g_vtx[g_vtx_count + 2];
            emit_raw_xyzrhw(o0, va, va, off_dif, off_uv, sx, sy, force_a_opaque, use_tf_rgb, use_tf_a, tf_r, tf_g, tf_b, tf_a);
            emit_raw_xyzrhw(o1, vb, flat ? va : vb, off_dif, off_uv, sx, sy, force_a_opaque, use_tf_rgb, use_tf_a, tf_r, tf_g, tf_b, tf_a);
            emit_raw_xyzrhw(o2, vc, flat ? va : vc, off_dif, off_uv, sx, sy, force_a_opaque, use_tf_rgb, use_tf_a, tf_r, tf_g, tf_b, tf_a);
            if (is_2d) inset_2d_sprite_uv_only(o0, o1, o2, tex);
            if (tile >= 0) {
                float ox = (float)(tile & 3);
                float oy = (float)(tile >> 2);
                o0->u = o0->u * 4.0f - ox; o0->v = o0->v * 4.0f - oy;
                o1->u = o1->u * 4.0f - ox; o1->v = o1->v * 4.0f - oy;
                o2->u = o2->u * 4.0f - ox; o2->v = o2->v * 4.0f - oy;
            }
        } else {
            if (g_vtx_count > 0 && (g_vtx_count + 3 > MAX_BATCH_VERTS || g_batch_key.linear != tri_linear)) {
                flush_batch();
            }
            if (g_vtx_count == 0) {
                g_batch_key = key;
                g_batch_key.linear = tri_linear;
            }
            vita_vtx_t *o0 = &g_vtx[g_vtx_count + 0];
            vita_vtx_t *o1 = &g_vtx[g_vtx_count + 1];
            vita_vtx_t *o2 = &g_vtx[g_vtx_count + 2];
            emit_raw_xyzrhw(o0, va, va, off_dif, off_uv, sx, sy, force_a_opaque, use_tf_rgb, use_tf_a, tf_r, tf_g, tf_b, tf_a);
            emit_raw_xyzrhw(o1, vb, flat ? va : vb, off_dif, off_uv, sx, sy, force_a_opaque, use_tf_rgb, use_tf_a, tf_r, tf_g, tf_b, tf_a);
            emit_raw_xyzrhw(o2, vc, flat ? va : vc, off_dif, off_uv, sx, sy, force_a_opaque, use_tf_rgb, use_tf_a, tf_r, tf_g, tf_b, tf_a);
            if (is_2d && tex && off_uv >= 0) {
                inset_2d_sprite_uv_only(o0, o1, o2, tex);
            } else if (unified && tri_linear && uva) {
                int tile = pick_atlas_tile(tex, uva[0], uva[1], uvb[0], uvb[1], uvc[0], uvc[1]);
                if (tile >= 0) clamp_uv_to_tile_inset(o0, o1, o2, tile);
            }
        }
        g_vtx_count += 3;
#if RE3_VITA_ENABLE_SNAP
        if (tri_linear) g_snap_tris_lin++;
        else            g_snap_tris_2d++;
#endif
        tris++;
    }
    if (tris > 0) {
        g_frame_has_3d = 1;
        g_frame_has_color = 1;
    }
#if RE3_VITA_ENABLE_PERF
    g_perf_d3d_sub_us += (g_perf_gl_us + g_perf_tex_us + g_perf_bg2d_us) - sub0;
#endif
    pthread_mutex_unlock(&g_gl_mu);
    return tris;
}

static void gpu_record_draw(uint64_t draw_us, int is_xyz) {
#if RE3_VITA_ENABLE_PERF
    g_perf_d3d_us += draw_us;
    g_perf_prims++;
    if (is_xyz) g_perf_xyz_draws++;
#else
    (void)draw_us; (void)is_xyz;
#endif
}

static void gpu_triangle(const rstate_t *st, const rvert_t *a, const rvert_t *b, const rvert_t *c) {
    if (!st || !st->target) return;
    if (!gl_ready() || !is_display_surf(st->target)) {
        d3d_raster_prepare((rstate_t *)st);
        d3d_raster_submit_triangle(st, a, b, c);
        g_sw_dirty = 1;
#if RE3_VITA_ENABLE_PERF
        g_perf_sw_tris++;
#endif
        return;
    }

    if (tri_culled(a->x, a->y, b->x, b->y, c->x, c->y,
                   (float)st->clip_l, (float)st->clip_t, (float)st->clip_r, (float)st->clip_b)) {
#if RE3_VITA_ENABLE_PERF
        g_perf_culled++;
#endif
#if RE3_VITA_ENABLE_SNAP
        g_snap_cull3d++;
#endif
        return;
    }

    pthread_mutex_lock(&g_gl_mu);
#if RE3_VITA_ENABLE_SNAP
    g_snap_draws3d++;
    g_snap_clip_valid = 1;
    g_snap_clip_l = st->clip_l;
    g_snap_clip_t = st->clip_t;
    g_snap_clip_r = st->clip_r;
    g_snap_clip_b = st->clip_b;
#endif
#if RE3_VITA_ENABLE_PERF
    uint64_t sub0 = g_perf_gl_us + g_perf_tex_us + g_perf_bg2d_us;
#endif
#if RE3_VITA_ENABLE_DIAG_LOG
    if (!g_logged_tri) {
        g_logged_tri = 1;
        fprintf(stderr, "[vita] first 3D GPU triangle (%dx%d tex=%d z=%d)\n",
                st->target->w, st->target->h, st->tex != NULL, st->zenable);
        fflush(stderr);
        sceIoSync("ux0:", 0);
    }
#endif
    begin_gpu_frame();
    ensure_target_bg_underlay(st->target);

    batch_key_t key;
    int force_a_opaque = 0, use_tf_rgb = 0, use_tf_a = 0;
    make_batch_key(st, &key, &force_a_opaque, &use_tf_rgb, &use_tf_a);
    if (key.tex && (key.wrap_u || key.wrap_v) &&
        a->u >= -0.01f && a->u <= 1.01f && b->u >= -0.01f && b->u <= 1.01f && c->u >= -0.01f && c->u <= 1.01f &&
        a->v >= -0.01f && a->v <= 1.01f && b->v >= -0.01f && b->v <= 1.01f && c->v >= -0.01f && c->v <= 1.01f) {
        key.wrap_u = 0;
        key.wrap_v = 0;
    }

    float inv_w = 1.0f / (float)st->target->w;
    float inv_h = 1.0f / (float)st->target->h;
    const rvert_t *cb = st->flat ? a : b;
    const rvert_t *cc = st->flat ? a : c;

    vita_vtx_t tv[3];
    emit_vtx(&tv[0], a, a,  inv_w, inv_h, force_a_opaque, use_tf_rgb, use_tf_a, st->tfactor);
    emit_vtx(&tv[1], b, cb, inv_w, inv_h, force_a_opaque, use_tf_rgb, use_tf_a, st->tfactor);
    emit_vtx(&tv[2], c, cc, inv_w, inv_h, force_a_opaque, use_tf_rgb, use_tf_a, st->tfactor);
    if (key.tex) {
        int is_2d = is_2d_sprite_tri_uv(a->x, a->y, a->rhw, a->u, a->v,
                                        b->x, b->y, b->rhw, b->u, b->v,
                                        c->x, c->y, c->rhw, c->u, c->v);
        key.linear = is_2d ? 0 : 1;
        if (is_2d) inset_2d_sprite_uv_only(&tv[0], &tv[1], &tv[2], key.tex);
        int tiled = is_tiled_atlas(key.tex);
        int unified = (tiled && atlas_use_unified(key.tex, key.colorkey));
        int tile = tiled ? pick_atlas_tile(key.tex, tv[0].u, tv[0].v, tv[1].u, tv[1].v, tv[2].u, tv[2].v) : -1;
        if (tile >= 0 && !unified) {
            key.tile = tile;
            key.wrap_u = 0;
            key.wrap_v = 0;
            float ox = (float)(tile & 3);
            float oy = (float)(tile >> 2);
            tv[0].u = tv[0].u * 4.0f - ox; tv[0].v = tv[0].v * 4.0f - oy;
            tv[1].u = tv[1].u * 4.0f - ox; tv[1].v = tv[1].v * 4.0f - oy;
            tv[2].u = tv[2].u * 4.0f - ox; tv[2].v = tv[2].v * 4.0f - oy;
        } else if (unified && key.linear && tile >= 0) {
            clamp_uv_to_tile_inset(&tv[0], &tv[1], &tv[2], tile);
        }
    }

    if (g_vtx_count > 0 && (g_vtx_count + 3 > MAX_BATCH_VERTS || memcmp(&key, &g_batch_key, sizeof key) != 0)) {
        flush_batch();
    }
    if (g_vtx_count == 0) g_batch_key = key;

    g_vtx[g_vtx_count + 0] = tv[0];
    g_vtx[g_vtx_count + 1] = tv[1];
    g_vtx[g_vtx_count + 2] = tv[2];
    g_vtx_count += 3;
#if RE3_VITA_ENABLE_SNAP
    if (key.linear) g_snap_tris_lin++;
    else            g_snap_tris_2d++;
#endif
    g_frame_has_3d = 1;
    g_frame_has_color = 1;
#if RE3_VITA_ENABLE_PERF
    g_perf_d3d_sub_us += (g_perf_gl_us + g_perf_tex_us + g_perf_bg2d_us) - sub0;
#endif
    pthread_mutex_unlock(&g_gl_mu);
}

static void gpu_line(const rstate_t *st, const rvert_t *a, const rvert_t *b) {
    if (!st || !st->target) return;
    if (!gl_ready() || !is_display_surf(st->target)) {
        d3d_raster_prepare((rstate_t *)st);
        d3d_raster_submit_line(st, a, b);
        g_sw_dirty = 1;
        return;
    }
    /* Expand 1px screen-space line to 2 triangles so it shares the triangle batch */
    float dx = b->x - a->x, dy = b->y - a->y;
    float len = sqrtf(dx * dx + dy * dy);
    float ox = (len > 1e-4f) ? (-dy / len * 0.5f) : 0.5f;
    float oy = (len > 1e-4f) ? ( dx / len * 0.5f) : 0.5f;
    rvert_t v0 = *a, v1 = *a, v2 = *b, v3 = *b;
    v0.x += ox; v0.y += oy;
    v1.x -= ox; v1.y -= oy;
    v2.x += ox; v2.y += oy;
    v3.x -= ox; v3.y -= oy;
    gpu_triangle(st, &v0, &v1, &v2);
    gpu_triangle(st, &v1, &v3, &v2);
}

static void gpu_clear(surf_t *target, int l, int t, int r, int b, uint32_t flags, uint32_t argb, float z) {
    if (!target || !flags) return;
    if (!gl_ready() || !is_display_surf(target)) {
        if ((flags & 1) && target->px) {
            uint32_t c = d3d_pack(target, (float)((argb >> 16) & 0xFF) / 255.f,
                                  (float)((argb >> 8) & 0xFF) / 255.f,
                                  (float)(argb & 0xFF) / 255.f, (float)(argb >> 24) / 255.f);
            for (int y = t; y < b; y++) {
                uint8_t *p = target->px + (size_t)y * (size_t)target->pitch;
                for (int x = l; x < r; x++) {
                    if (target->bpp == 16) ((uint16_t *)p)[x] = (uint16_t)c;
                    else if (target->bpp == 32) ((uint32_t *)p)[x] = c;
                }
            }
        }
        if ((flags & 2) && target->zbuf && target->zbuf->px) {
            surf_t *zb = target->zbuf;
            uint16_t zv = (uint16_t)((z < 0 ? 0 : z > 1 ? 1 : z) * 65535.f);
            for (int y = t; y < b && y < zb->h; y++)
                for (int x = l; x < r && x < zb->w; x++)
                    ((uint16_t *)(zb->px + (size_t)y * (size_t)zb->pitch))[x] = zv;
        }
        return;
    }

    pthread_mutex_lock(&g_gl_mu);
#if RE3_VITA_ENABLE_DIAG_LOG
    if (!g_logged_clear) {
        g_logged_clear = 1;
        fprintf(stderr, "[vita] first GPU clear (%dx%d flags=0x%X)\n", target->w, target->h, flags);
        fflush(stderr);
        sceIoSync("ux0:", 0);
    }
#endif
    flush_batch();
    begin_gpu_frame();

    int vx, vy, vw, vh, sc_x, sc_y, sc_w, sc_h;
    get_scene_rect(&vx, &vy, &vw, &vh, &sc_x, &sc_y, &sc_w, &sc_h);
    int bound_w = g_fbo_ready ? g_fbo_w : VITA_W;
    int bound_h = g_fbo_ready ? g_fbo_h : VITA_H;
    int full = (l <= 0 && t <= 0 && r >= target->w && b >= target->h);
    int sx0, sx1, sy_top, sy_bot;
    if (!full) {
        sx0 = vx + (l * vw) / target->w;
        sx1 = vx + (r * vw + target->w - 1) / target->w;
        sy_top = vy + (t * vh) / target->h;
        sy_bot = vy + (b * vh + target->h - 1) / target->h;
    } else {
        sx0 = vx; sx1 = vx + vw;
        sy_top = vy; sy_bot = vy + vh;
    }
    if (sx0 < 0) sx0 = 0;
    if (sx1 > bound_w) sx1 = bound_w;
    if (sy_top < 0) sy_top = 0;
    if (sy_bot > bound_h) sy_bot = bound_h;
    int gl_w = sx1 - sx0;
    int gl_h = sy_bot - sy_top;
    int gl_y = bound_h - sy_bot;
    if (gl_w <= 0 || gl_h <= 0) { pthread_mutex_unlock(&g_gl_mu); return; }
    glEnable(GL_SCISSOR_TEST);
    glScissor(sx0, gl_y, gl_w, gl_h);

    GLbitfield mask = 0;
    if (flags & 1) {
        glClearColor((float)((argb >> 16) & 0xFF) * (1.0f / 255.0f),
                     (float)((argb >> 8) & 0xFF) * (1.0f / 255.0f),
                     (float)(argb & 0xFF) * (1.0f / 255.0f), 1.0f);
        mask |= GL_COLOR_BUFFER_BIT;
        g_frame_has_color = 1;
        if (full) {
            if (g_deferred_bg_dst == target) {
                g_deferred_bg_dst = NULL;
                g_deferred_bg_src = NULL;
            }
            g_target_bg_drawn = 1;
            g_target_last_gen = target->gen;
        }
    }
    if (flags & 2) {
        float zc = z < 0.0f ? 0.0f : z > 1.0f ? 1.0f : z;
        glDepthMask(GL_TRUE);
        glClearDepthf(zc);
        mask |= GL_DEPTH_BUFFER_BIT;
    }
    if (mask) {
        glClear(mask);
    }
    glScissor(sc_x, sc_y, sc_w, sc_h);
    gl_cache_invalidate();
    g_frame_has_3d = 1;
    pthread_mutex_unlock(&g_gl_mu);
}

/* Solid black 4:3 pillarbox masks drawn right before SwapBuffers as an absolute
 * hardware guarantee that no guard-band or off-edge 3D geometry can ever appear
 * outside [g_sc_x .. g_sc_x + g_sc_w] in 4:3 mode. */
static void draw_43_pillarbox_masks(void) {
    if (g_aspect != 0 || g_sc_x <= 0) return;
    static float bars[12 * 4];
    float lx = -1.0f + 2.0f * (float)g_sc_x / (float)VITA_W;
    float rx = -1.0f + 2.0f * (float)(g_sc_x + g_sc_w) / (float)VITA_W;
    const float tmp[12 * 4] = {
        /* Left pillarbox [0 .. g_sc_x] */
        -1.0f,  1.0f, 0.0f, 1.0f,
           lx,  1.0f, 0.0f, 1.0f,
        -1.0f, -1.0f, 0.0f, 1.0f,
           lx,  1.0f, 0.0f, 1.0f,
           lx, -1.0f, 0.0f, 1.0f,
        -1.0f, -1.0f, 0.0f, 1.0f,
        /* Right pillarbox [g_sc_x + g_sc_w .. VITA_W] */
           rx,  1.0f, 0.0f, 1.0f,
         1.0f,  1.0f, 0.0f, 1.0f,
           rx, -1.0f, 0.0f, 1.0f,
         1.0f,  1.0f, 0.0f, 1.0f,
         1.0f, -1.0f, 0.0f, 1.0f,
           rx, -1.0f, 0.0f, 1.0f,
    };
    memcpy(bars, tmp, sizeof bars);
    gl_cache_invalidate();
    glDisable(GL_SCISSOR_TEST);
    glViewport(0, 0, VITA_W, VITA_H);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_BLEND);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_TEXTURE_2D);
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glDisableClientState(GL_COLOR_ARRAY);
    glEnableClientState(GL_VERTEX_ARRAY);
    glColor4ub(0, 0, 0, 255);
    glVertexPointer(4, GL_FLOAT, 0, bars);
    glDrawArrays(GL_TRIANGLES, 0, 12);
    glColor4ub(255, 255, 255, 255);
    glViewport(g_vp_x, g_vp_y, g_vp_w, g_vp_h);
    glEnable(GL_SCISSOR_TEST);
    glScissor(g_sc_x, g_sc_y, g_sc_w, g_sc_h);
}

#if RE3_USE_OFFSCREEN_FBO
static void present_fbo_to_screen(void) {
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    gl_cache_invalidate();
    glDisable(GL_SCISSOR_TEST);
    glViewport(0, 0, VITA_W, VITA_H);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glDepthMask(GL_FALSE);
    glDisable(GL_DEPTH_TEST);
    glClear(GL_COLOR_BUFFER_BIT);

    glViewport(g_vp_x, g_vp_y, g_vp_w, g_vp_h);
    glEnable(GL_SCISSOR_TEST);
    glScissor(g_sc_x, g_sc_y, g_sc_w, g_sc_h);
    glDisable(GL_BLEND);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_CULL_FACE);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, g_fbo_tex);

    if (g_ds_prog) {
        glDisableClientState(GL_VERTEX_ARRAY);
        glDisableClientState(GL_TEXTURE_COORD_ARRAY);
        glDisableClientState(GL_COLOR_ARRAY);
        glUseProgram(g_ds_prog);
        if (g_ds_u_tex >= 0) glUniform1i(g_ds_u_tex, 0);
        if (g_ds_u_texel >= 0) glUniform2f(g_ds_u_texel, 1.0f / (float)g_fbo_w, 1.0f / (float)g_fbo_h);
        glEnableVertexAttribArray(0);
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, k_quad_pos);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 0, k_fbo_uv);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glDisableVertexAttribArray(0);
        glDisableVertexAttribArray(1);
        glUseProgram(0);
    } else {
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
        glEnableClientState(GL_VERTEX_ARRAY);
        glEnableClientState(GL_TEXTURE_COORD_ARRAY);
        glDisableClientState(GL_COLOR_ARRAY);
        glVertexPointer(4, GL_FLOAT, 0, k_quad_pos);
        glTexCoordPointer(2, GL_FLOAT, 0, k_fbo_uv);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
}
#endif

#if RE3_VITA_ENABLE_SNAP
static void snap_tick(void);
#else
static inline void snap_tick(void) {}
#endif
#if RE3_VITA_ENABLE_PERF
static void perf_tick(void);
#else
static inline void perf_tick(void) {}
#endif

static void gpu_end_scene(surf_t *target) {
    if (g_sw_dirty) {
        d3d_raster_flush();
        g_sw_dirty = 0;
    }
    if (!gl_ready() || !is_display_surf(target)) return;
    pthread_mutex_lock(&g_gl_mu);
    flush_batch();
#if RE3_VITA_ENABLE_PERF
    g_perf_scenes++;
#endif
#if RE3_VITA_ENABLE_DIAG_LOG
    if (++g_scenes_drawn == 1) {
        fprintf(stderr, "[vita] first 3D GPU scene submitted (%u tris)\n", g_tris_drawn);
        fflush(stderr);
        sceIoSync("ux0:", 0);
    }
#endif
    /* Windowed / single-buffered primary render target: present immediately */
    if (target->primary && !target->back && g_frame_has_3d) {
        if (!g_frame_has_color) {
            if (g_fbo_ready) glBindFramebuffer(GL_FRAMEBUFFER, 0);
            g_frame_started = 0;
            g_frame_has_3d = 0;
            g_target_bg_drawn = 0;
            pthread_mutex_unlock(&g_gl_mu);
            return;
        }
#if RE3_USE_OFFSCREEN_FBO
        if (g_fbo_ready) present_fbo_to_screen();
        else             draw_43_pillarbox_masks();
#else
        draw_43_pillarbox_masks();
#endif
#if RE3_VITA_ENABLE_PERF
        uint64_t ts = sceKernelGetProcessTimeWide();
#endif
        hle_block_begin();
        vglSwapBuffers(GL_FALSE);
#if RE3_VITA_ENABLE_PERF
        g_perf_swap_us += sceKernelGetProcessTimeWide() - ts;
        g_perf_frames++;
#endif
        g_present_frame_seq++;
#if RE3_VITA_ENABLE_SNAP
        g_snap_f3d++;
#endif
        g_frame_started = 0;
        g_frame_has_3d = 0;
        g_frame_has_color = 0;
        g_target_bg_drawn = 0;
        g_last_present_ms = hle_ticks_ms();
        g_last_3d_ms = g_last_present_ms;
        g_last_presented_3d = 1;
        {
            const uint8_t *dpx = NULL; const uint32_t *dpal = NULL;
            int dw = 0, dh = 0, dp = 0, db = 0; unsigned ds = 0;
            if (hle_dd_frame(&dpx, &dw, &dh, &dp, &db, &dpal, &ds)) g_last_3d_dd_seq = ds;
            if (hle_gdi_window_frame(&dpx, &dw, &dh, &dp, &db, &ds)) g_last_3d_gdi_seq = ds;
        }
        pthread_mutex_unlock(&g_gl_mu);
        hle_block_end();
        perf_tick();
        snap_tick();
        return;
    }
    pthread_mutex_unlock(&g_gl_mu);
}

static void gpu_sync(void) {
    if (g_sw_dirty) {
        d3d_raster_flush();
        g_sw_dirty = 0;
    }
    if (gl_ready()) {
        pthread_mutex_lock(&g_gl_mu);
        flush_batch();
        pthread_mutex_unlock(&g_gl_mu);
    }
}

static const d3d_gpu_t g_vita_gpu = {
    .name        = "vitaGL",
    .triangle    = gpu_triangle,
    .line        = gpu_line,
    .clear       = gpu_clear,
    .end_scene   = gpu_end_scene,
    .sync        = gpu_sync,
    .draw_prim   = gpu_draw_prim,
    .record_draw = gpu_record_draw,
};

#if RE3_VITA_ENABLE_PERF
static void perf_tick(void) {
    uint64_t now_us = sceKernelGetProcessTimeWide();
    if (!g_perf_t0_us) {
        g_perf_t0_us = now_us;
        g_perf_yields0 = hle_dbg_yields;
        return;
    }
    uint64_t dt_us = now_us - g_perf_t0_us;
    if (dt_us < 1000000ull || g_perf_frames == 0) return;

    float sec = (float)dt_us * 1e-6f;
    float f = (float)g_perf_frames;
    float frame_ms = (float)dt_us * 0.001f / f;
    uint64_t d3d_only_us = (g_perf_d3d_us > g_perf_d3d_sub_us) ? (g_perf_d3d_us - g_perf_d3d_sub_us) : 0;
    float bg2d_ms = (float)g_perf_bg2d_us * 0.001f / f;
    float d3d_ms = (float)d3d_only_us * 0.001f / f;
    float gl_ms = (float)g_perf_gl_us * 0.001f / f;
    float tex_ms = (float)g_perf_tex_us * 0.001f / f;
    float swap_ms = (float)g_perf_swap_us * 0.001f / f;
    float logic_ms = frame_ms - bg2d_ms - d3d_ms - gl_ms - tex_ms - swap_ms;
    if (logic_ms < 0.0f) logic_ms = 0.0f;
    unsigned dyields = hle_dbg_yields - g_perf_yields0;

    char room_tag[24] = "init";
    if (g_mem_base) {
        static const char k_hex[] = "0123456789ABCDEF";
        const uint8_t *base = (const uint8_t *)g_mem_base;
        int16_t stage, room, cam;
        memcpy(&stage, base + 0x00A61146u, sizeof stage);
        memcpy(&room,  base + 0x00A61148u, sizeof room);
        memcpy(&cam,   base + 0x00A6114Au, sizeof cam);
        if (stage >= 0 && stage < 15 && room >= 0 && room <= 0xFF) {
            snprintf(room_tag, sizeof room_tag, "R%c%c%c/c%d",
                     k_hex[(stage + 1) & 0xF],
                     k_hex[(room >> 4) & 0xF],
                     k_hex[room & 0xF],
                     (int)cam);
        }
    }

    float fps = f / sec;
    fprintf(stderr,
            "[perf] [%s] %.1f fps (%.1f ms/f: logic %.1f, bg2d %.1f, d3d %.1f, gl3d %.1f, tex %.1f, swap %.1f) | "
            "%.0f tris/f (%.0f cull), %.0f prims/f, %.0f batches/f, %.1f texup/f, %.0f sw/f, %.0f yld/f\n",
            room_tag, fps, frame_ms, logic_ms, bg2d_ms, d3d_ms, gl_ms, tex_ms, swap_ms,
            (float)g_perf_tris / f, (float)g_perf_culled / f, (float)g_perf_prims / f,
            (float)g_perf_batches / f, (float)g_perf_tex_up / f, (float)g_perf_sw_tris / f,
            (float)dyields / f);
    fflush(stderr);
#if RE3_VITA_ENABLE_HOT
    hot_sampler_log_and_reset(fps < 22.0f);
#endif

    g_perf_t0_us = now_us;
    g_perf_yields0 = hle_dbg_yields;
    g_perf_frames = g_perf_scenes = g_perf_tris = g_perf_culled = g_perf_prims = g_perf_batches = 0;
    g_perf_tex_up = g_perf_bg_up = g_perf_gpu_blits = g_perf_sw_tris = g_perf_xyz_draws = 0;
    g_perf_swap_us = g_perf_gl_us = g_perf_tex_us = g_perf_bg2d_us = g_perf_d3d_us = g_perf_d3d_sub_us = 0;
}
#endif

#if RE3_VITA_ENABLE_SNAP
static inline uint8_t snap_u8(uint32_t va) {
    return *(const uint8_t *)((uintptr_t)g_mem_base + (uintptr_t)va);
}
static inline uint16_t snap_u16(uint32_t va) {
    uint16_t v; memcpy(&v, (const uint8_t *)((uintptr_t)g_mem_base + (uintptr_t)va), 2); return v;
}
static inline int16_t snap_s16(uint32_t va) {
    int16_t v; memcpy(&v, (const uint8_t *)((uintptr_t)g_mem_base + (uintptr_t)va), 2); return v;
}
static inline uint32_t snap_u32(uint32_t va) {
    uint32_t v; memcpy(&v, (const uint8_t *)((uintptr_t)g_mem_base + (uintptr_t)va), 4); return v;
}
static inline int32_t snap_s32(uint32_t va) {
    int32_t v; memcpy(&v, (const uint8_t *)((uintptr_t)g_mem_base + (uintptr_t)va), 4); return v;
}

static void snap_tick(void) {
    if (!g_mem_base) return;
    static int s_prev_stage = -1;
    static int s_prev_room = -1;
    static uint8_t s_prev_mode = 0xFFu;
    static uint64_t s_last_1s_us;

    int stage = (int)snap_s16(0x00A61146u);
    int room  = (int)snap_s16(0x00A61148u);
    uint8_t mode = snap_u8(0x00A61A54u);
    if (stage < 0 || stage >= 15 || room < 0 || room > 0xFF) return;

    uint64_t now_us = sceKernelGetProcessTimeWide();
    int room_changed = (stage != s_prev_stage || room != s_prev_room);
    int room_ready   = (mode == 2u && s_prev_mode != 2u);
    int in_watch     = (stage == 0 && (room == 0x0A || room == 0x10));
    int periodic_1s  = in_watch && (s_last_1s_us == 0 || now_us - s_last_1s_us >= 1000000ull);

    if (!room_changed && !room_ready && !periodic_1s) {
        s_prev_mode = mode;
        return;
    }

    const char *trig = room_changed ? "room_change"
                     : room_ready   ? "room_ready"
                                    : "1s";
    int do_sync = (room_changed || room_ready);
    s_prev_stage = stage;
    s_prev_room  = room;
    s_prev_mode  = mode;
    if (periodic_1s || room_changed || room_ready) s_last_1s_us = now_us;

    int cam       = (int)snap_s16(0x00A6114Au);
    uint16_t prev = snap_u16(0x00A6114Cu);
    uint16_t v1f  = snap_u16(0x00A61154u);
    uint32_t gst  = snap_u32(0x00A5BA20u);
    uint32_t stat = snap_u32(0x00A5BD70u);
    uint32_t sys  = snap_u32(0x00A610FCu);
    uint32_t scn0 = snap_u32(0x00A61170u);
    uint32_t scn4 = snap_u32(0x00A61180u);
    uint32_t k2   = snap_u32(0x00A611A0u);
    unsigned b68  = (k2 >> 4) & 1u;
    uint32_t cases = snap_u32(0x00A61728u);
    uint32_t be   = snap_u32(0x00A5BD94u);
    uint32_t rtn  = snap_u32(0x00A5BD98u);
    int32_t px    = snap_s32(0x00A5BDC8u);
    int32_t py    = snap_s32(0x00A5BDCCu);
    int32_t pz    = snap_s32(0x00A5BDD0u);
    uint32_t a0   = snap_u32(0x00A5BF64u);
    uint32_t a1   = snap_u32(0x00A5BF68u);
    uint32_t a2   = snap_u32(0x00A5BF6Cu);
    uint32_t a3   = snap_u32(0x00A5BF70u);
    uint32_t aend = snap_u32(0x00A5C00Cu);

    uint32_t drift_n = g_esp_drift_hits;
    const char *drift_site = g_esp_drift_last_site;
    int32_t drift_delta = g_esp_drift_last_delta;

    char case_buf[256];
    int cpos = 0, cshown = 0;
    case_buf[0] = '\0';
    for (uint32_t i = 0; i < 8u && cshown < 4; i++) {
        uint32_t base = 0x00A616C8u + i * 0x0Cu;
        if (!snap_u8(base)) continue;
        uint8_t it = snap_u8(base + 1u);
        uint16_t crm = snap_u16(base + 4u);
        int cx = (int)snap_s16(base + 6u);
        int cy = (int)snap_s16(base + 8u);
        int cz = (int)snap_s16(base + 10u);
        int n = snprintf(case_buf + cpos, sizeof(case_buf) - (size_t)cpos,
                         " case[%u]=(it=0x%02X,rm=0x%04X,xyz=%d,%d,%d)",
                         i, it, crm, cx, cy, cz);
        if (n > 0 && cpos + n < (int)sizeof(case_buf)) cpos += n;
        cshown++;
    }

    uint32_t draws3d, tris_lin, tris_2d, cull3d, f3d, f2d;
    int clip_v, cl, ct, cr, cb;
    int lin_v, zf, zt, zw, af, cull;
    uint8_t ar;
    float zmin, zmax;

    pthread_mutex_lock(&g_gl_mu);
    draws3d = g_snap_draws3d; tris_lin = g_snap_tris_lin;
    tris_2d = g_snap_tris_2d; cull3d = g_snap_cull3d;
    f3d = g_snap_f3d; f2d = g_snap_f2d;
    clip_v = g_snap_clip_valid;
    cl = g_snap_clip_l; ct = g_snap_clip_t; cr = g_snap_clip_r; cb = g_snap_clip_b;
    lin_v = g_snap_lin_valid;
    zf = g_snap_lin_zfunc; zt = g_snap_lin_ztest; zw = g_snap_lin_zwrite;
    af = g_snap_lin_afunc; ar = g_snap_lin_aref; cull = g_snap_lin_cull;
    zmin = g_snap_lin_zmin; zmax = g_snap_lin_zmax;
    g_snap_draws3d = g_snap_tris_lin = g_snap_tris_2d = g_snap_cull3d = 0;
    g_snap_f3d = g_snap_f2d = 0;
    g_snap_clip_valid = 0;
    g_snap_lin_valid = 0;
    pthread_mutex_unlock(&g_gl_mu);

    char drift_buf[96];
    if (drift_n > 0)
        snprintf(drift_buf, sizeof drift_buf, "%u(%s:%d)", drift_n, drift_site ? drift_site : "?", (int)drift_delta);
    else
        snprintf(drift_buf, sizeof drift_buf, "0");

    char clip_buf[64];
    if (clip_v) snprintf(clip_buf, sizeof clip_buf, "%d,%d,%d,%d", cl, ct, cr, cb);
    else        snprintf(clip_buf, sizeof clip_buf, "none");

    char lin_buf[96];
    if (lin_v)
        snprintf(lin_buf, sizeof lin_buf, "(zf=%d zt=%d zw=%d af=%d ar=%u cull=%d z=%.3f..%.3f)",
                 zf, zt, zw, af, (unsigned)ar, cull, zmin, zmax);
    else
        snprintf(lin_buf, sizeof lin_buf, "none");

    char arena_buf[96];
    arena_buf[0] = '\0';
    if (room_changed || room_ready) {
        hle_vm_stats_t vm_st;
        hle_vm_get_stats(&vm_st);
        snprintf(arena_buf, sizeof arena_buf,
                 " arena_used=%u arena_free=%u ranges=%u",
                 vm_st.used_bytes, vm_st.free_bytes, vm_st.range_count);
    }

    fprintf(stderr,
            "[snap] trig=%s st=%d rm=0x%02X cam=%d prev=0x%04X v1F=0x%04X "
            "mode=%u gstate=0x%08X stat=0x%08X sys=0x%08X "
            "scn0=0x%08X scn4=0x%08X kill2=0x%08X b68=%u "
            "cases=%u%s "
            "be=0x%08X rtn=0x%08X xyz=(%d,%d,%d) "
            "act=[%08X,%08X,%08X,%08X] act_end=%08X "
            "esp_drift=%s "
            "gpu=(draws=%u lin=%u 2d=%u cull=%u f3d=%u f2d=%u clip=%s) "
            "lin=%s%s\n",
            trig, stage, (unsigned)room, cam, (unsigned)prev, (unsigned)v1f,
            (unsigned)mode, gst, stat, sys,
            scn0, scn4, k2, b68,
            (unsigned)cases, case_buf,
            be, rtn, (int)px, (int)py, (int)pz,
            a0, a1, a2, a3, aend,
            drift_buf,
            draws3d, tris_lin, tris_2d, cull3d, f3d, f2d, clip_buf,
            lin_buf, arena_buf);
    fflush(stderr);
    if (do_sync) sceIoSync("ux0:", 0);
}
#endif

/* ---- Frame presentation ---- */
static void present_frame(int flip) {
    if (!gl_ready()) return;
    if (!flip) {
        if (pthread_mutex_trylock(&g_gl_mu) != 0) return;
    } else {
        pthread_mutex_lock(&g_gl_mu);
    }

    if (g_frame_has_3d && flip) {
        /* If only a Z-buffer clear occurred (zero color clear and zero triangles),
         * keep the previous scene on screen instead of flashing the cleared black buffer! */
        if (!g_frame_has_color) {
            if (g_fbo_ready) glBindFramebuffer(GL_FRAMEBUFFER, 0);
            g_frame_started = 0;
            g_frame_has_3d = 0;
            g_target_bg_drawn = 0;
            g_last_3d_ms = hle_ticks_ms();
            {
                const uint8_t *dpx = NULL; const uint32_t *dpal = NULL;
                int dw = 0, dh = 0, dp = 0, db = 0; unsigned ds = 0;
                if (hle_dd_frame(&dpx, &dw, &dh, &dp, &db, &dpal, &ds)) g_last_3d_dd_seq = ds;
                if (hle_gdi_window_frame(&dpx, &dw, &dh, &dp, &db, &ds)) g_last_3d_gdi_seq = ds;
            }
            pthread_mutex_unlock(&g_gl_mu);
            return;
        }
        flush_batch();
#if RE3_USE_OFFSCREEN_FBO
        if (g_fbo_ready) present_fbo_to_screen();
        else             draw_43_pillarbox_masks();
#else
        draw_43_pillarbox_masks();
#endif
#if RE3_VITA_ENABLE_PERF
        uint64_t ts = sceKernelGetProcessTimeWide();
#endif
        hle_block_begin();
        vglSwapBuffers(GL_FALSE);
#if RE3_VITA_ENABLE_PERF
        g_perf_swap_us += sceKernelGetProcessTimeWide() - ts;
        g_perf_frames++;
#endif
        g_present_frame_seq++;
#if RE3_VITA_ENABLE_SNAP
        g_snap_f3d++;
#endif

        g_frame_started = 0;
        g_frame_has_3d = 0;
        g_frame_has_color = 0;
        g_target_bg_drawn = 0;
        g_last_present_ms = hle_ticks_ms();
        g_last_3d_ms = g_last_present_ms;
        g_last_presented_3d = 1;
        {
            const uint8_t *dpx = NULL; const uint32_t *dpal = NULL;
            int dw = 0, dh = 0, dp = 0, db = 0; unsigned ds = 0;
            if (hle_dd_frame(&dpx, &dw, &dh, &dp, &db, &dpal, &ds)) g_last_3d_dd_seq = ds;
            if (hle_gdi_window_frame(&dpx, &dw, &dh, &dp, &db, &ds)) g_last_3d_gdi_seq = ds;
        }
#if RE3_VITA_ENABLE_DIAG_LOG
        g_frames_presented++;
        int do_log = !g_logged_flip;
        if (do_log) g_logged_flip = 1;
#endif
        pthread_mutex_unlock(&g_gl_mu);
        hle_block_end();
        perf_tick();
        snap_tick();
#if RE3_VITA_ENABLE_DIAG_LOG
        if (do_log) {
            fprintf(stderr, "[vita] first Flip presented (3D GPU path, viewport %d,%d %dx%d)\n",
                    g_vp_x, g_vp_y, g_vp_w, g_vp_h);
            fflush(stderr);
            sceIoSync("ux0:", 0);
        }
#endif
        return;
    }

    /* Never allow message-pump (!flip) 2D presents to overwrite active 3D rendering! */
    if (!flip && g_frame_has_3d) {
        pthread_mutex_unlock(&g_gl_mu);
        return;
    }

    /* In 3D gameplay mode, suppress empty scene-transition Flips where neither 3D
     * nor 2D wrote to the back buffer (prevents single-frame black blinks on cuts). */
    if (flip && !g_frame_has_3d && g_last_3d_ms != 0 &&
        !g_flip_back_dirty && g_deferred_bg_dst != g_primary_surf) {
        const uint8_t *dpx = NULL; const uint32_t *dpal = NULL;
        int dw = 0, dh = 0, dp = 0, db = 0; unsigned ds = 0;
        if (hle_dd_frame(&dpx, &dw, &dh, &dp, &db, &dpal, &ds)) g_last_3d_dd_seq = ds;
        pthread_mutex_unlock(&g_gl_mu);
        return;
    }

    const uint8_t *px = NULL;
    const uint32_t *pal = NULL;
    int w = 0, h = 0, pitch = 0, bpp = 0;
    unsigned seq = 0;
    uint32_t gen = 0;
    int is_gdi = 0;

    if (g_deferred_bg_dst && g_deferred_bg_dst == g_primary_surf && g_deferred_bg_src && g_deferred_bg_src->px) {
        surf_t *s = g_deferred_bg_src;
        px = s->px;
        w = s->w;
        h = s->h;
        pitch = s->pitch;
        bpp = s->bpp;
        gen = s->gen;
        seq = 0; /* Tracked strictly by (s->px, s->gen) so unchanged backgrounds never re-upload */
    } else if (hle_dd_frame(&px, &w, &h, &pitch, &bpp, &pal, &seq)) {
        gen = g_primary_surf ? g_primary_surf->gen : seq;
    } else if (hle_gdi_window_frame(&px, &w, &h, &pitch, &bpp, &seq)) {
        gen = seq;
        is_gdi = 1;
    } else {
        pthread_mutex_unlock(&g_gl_mu);
        return;
    }
    if (!px || w <= 0 || h <= 0) { pthread_mutex_unlock(&g_gl_mu); return; }

    /* Once 3D rendering has been active, NEVER let pump_hook (!flip) present a stale/blank
     * 2D primary surface during room/camera load stalls (>250ms): only present if the game
     * actually wrote new 2D content into DirectDraw/GDI since the last 3D frame! */
    if (!flip && g_last_3d_ms != 0) {
        int has_new_2d = (g_deferred_bg_dst == g_primary_surf)
                      || (!is_gdi && seq != 0 && seq != g_last_3d_dd_seq)
                      || ( is_gdi && seq != 0 && seq != g_last_3d_gdi_seq);
        if (!has_new_2d) {
            pthread_mutex_unlock(&g_gl_mu);
            return;
        }
    }

    uint32_t now = hle_ticks_ms();
    if (!flip && seq != 0 && seq == g_shown_seq && now - g_last_present_ms < 250) { pthread_mutex_unlock(&g_gl_mu); return; }
    if (!flip && now - g_last_present_ms < 30) { pthread_mutex_unlock(&g_gl_mu); return; }
    if (seq != 0) g_shown_seq = seq;
    g_last_present_ms = now;

    drain_dead_textures();
    upload_bg_if_changed(px, w, h, pitch, bpp, pal, gen, seq);

    /* Clear full 960x544 display (black pillarboxes) and draw single 4:3 quad */
    if (g_fbo_ready) glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST);
    glViewport(0, 0, VITA_W, VITA_H);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    draw_bg_quad_screen();

#if RE3_VITA_ENABLE_PERF
    uint64_t ts = sceKernelGetProcessTimeWide();
#endif
    hle_block_begin();
    vglSwapBuffers(GL_FALSE);
#if RE3_VITA_ENABLE_PERF
    g_perf_swap_us += sceKernelGetProcessTimeWide() - ts;
    g_perf_frames++;
#endif
    g_present_frame_seq++;
#if RE3_VITA_ENABLE_SNAP
    g_snap_f2d++;
#endif

    g_frame_started = 0;
    g_frame_has_3d = 0;
    g_target_bg_drawn = 0;
    g_last_presented_3d = 0;

#if RE3_VITA_ENABLE_DIAG_LOG
    int do_log = (++g_frames_presented == 1 || (flip && !g_logged_flip));
    if (flip && !g_logged_flip) g_logged_flip = 1;
#endif
    pthread_mutex_unlock(&g_gl_mu);
    hle_block_end();
    perf_tick();
    snap_tick();

#if RE3_VITA_ENABLE_DIAG_LOG
    if (do_log) {
        fprintf(stderr, "[vita] %s presented (2D %dx%d %dbpp -> viewport %d,%d %dx%d)\n",
                flip ? "first Flip" : "first frame", w, h, bpp, g_vp_x, g_vp_y, g_vp_w, g_vp_h);
        fflush(stderr);
        sceIoSync("ux0:", 0);
    }
#endif
}

static void primary_changed(void) {
    if (!gl_ready()) return;
    present_frame(hle_dd_flipping());
}

static void present_gdi(void) {
    present_frame(0);
}

/* ---- Translucent Cheat Menu Overlay ---- */
static const uint8_t *cheat_glyph(unsigned char c) {
    static const uint8_t g_space[5]  = {0x00,0x00,0x00,0x00,0x00};
    static const uint8_t g_amp[5]    = {0x36,0x49,0x55,0x22,0x50};
    static const uint8_t g_lparen[5] = {0x00,0x1C,0x22,0x41,0x00};
    static const uint8_t g_rparen[5] = {0x00,0x41,0x22,0x1C,0x00};
    static const uint8_t g_plus[5]   = {0x08,0x08,0x3E,0x08,0x08};
    static const uint8_t g_minus[5]  = {0x08,0x08,0x08,0x08,0x08};
    static const uint8_t g_slash[5]  = {0x20,0x10,0x08,0x04,0x02};
    static const uint8_t g_colon[5]  = {0x00,0x36,0x36,0x00,0x00};
    static const uint8_t g_lt[5]     = {0x08,0x14,0x22,0x41,0x00};
    static const uint8_t g_gt[5]     = {0x41,0x22,0x14,0x08,0x00};
    static const uint8_t g_quest[5]  = {0x02,0x01,0x51,0x09,0x06};
    static const uint8_t g_lbr[5]    = {0x00,0x7F,0x41,0x41,0x00};
    static const uint8_t g_rbr[5]    = {0x00,0x41,0x41,0x7F,0x00};
    static const uint8_t g_dot[5]    = {0x00,0x60,0x60,0x00,0x00};
    static const uint8_t g_pct[5]    = {0x23,0x13,0x08,0x64,0x62};
    static const uint8_t g_digits[10][5] = {
        {0x3E,0x51,0x49,0x45,0x3E}, {0x00,0x42,0x7F,0x40,0x00},
        {0x42,0x61,0x51,0x49,0x46}, {0x21,0x41,0x45,0x4B,0x31},
        {0x18,0x14,0x12,0x7F,0x10}, {0x27,0x45,0x45,0x45,0x39},
        {0x3C,0x4A,0x49,0x49,0x30}, {0x01,0x71,0x09,0x05,0x03},
        {0x36,0x49,0x49,0x49,0x36}, {0x06,0x49,0x49,0x29,0x1E},
    };
    static const uint8_t g_alpha[26][5] = {
        {0x7E,0x11,0x11,0x11,0x7E}, {0x7F,0x49,0x49,0x49,0x36},
        {0x3E,0x41,0x41,0x41,0x22}, {0x7F,0x41,0x41,0x22,0x1C},
        {0x7F,0x49,0x49,0x49,0x41}, {0x7F,0x09,0x09,0x09,0x01},
        {0x3E,0x41,0x49,0x49,0x7A}, {0x7F,0x08,0x08,0x08,0x7F},
        {0x00,0x41,0x7F,0x41,0x00}, {0x20,0x40,0x41,0x3F,0x01},
        {0x7F,0x08,0x14,0x22,0x41}, {0x7F,0x40,0x40,0x40,0x40},
        {0x7F,0x02,0x0C,0x02,0x7F}, {0x7F,0x04,0x08,0x10,0x7F},
        {0x3E,0x41,0x41,0x41,0x3E}, {0x7F,0x09,0x09,0x09,0x06},
        {0x3E,0x41,0x51,0x21,0x5E}, {0x7F,0x09,0x19,0x29,0x46},
        {0x46,0x49,0x49,0x49,0x31}, {0x01,0x01,0x7F,0x01,0x01},
        {0x3F,0x40,0x40,0x40,0x3F}, {0x1F,0x20,0x40,0x20,0x1F},
        {0x3F,0x40,0x38,0x40,0x3F}, {0x63,0x14,0x08,0x14,0x63},
        {0x07,0x08,0x70,0x08,0x07}, {0x61,0x51,0x49,0x45,0x43},
    };
    if (c >= 'a' && c <= 'z') c = (unsigned char)(c - 32);
    if (c >= '0' && c <= '9') return g_digits[c - '0'];
    if (c >= 'A' && c <= 'Z') return g_alpha[c - 'A'];
    switch (c) {
    case '&': return g_amp;
    case '(': return g_lparen;
    case ')': return g_rparen;
    case '+': return g_plus;
    case '-': return g_minus;
    case '/': return g_slash;
    case ':': return g_colon;
    case '<': return g_lt;
    case '>': return g_gt;
    case '?': return g_quest;
    case '[': return g_lbr;
    case ']': return g_rbr;
    case '.': return g_dot;
    case '%': return g_pct;
    default:  return g_space;
    }
}

static void ov_flush(void) {
    if (g_vtx_count <= 0) return;
    glVertexPointer(4, GL_FLOAT, sizeof(vita_vtx_t), &g_vtx[0].x);
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(vita_vtx_t), &g_vtx[0].r);
    glDrawArrays(GL_TRIANGLES, 0, g_vtx_count);
    g_vtx_count = 0;
}

static void ov_rect(float x, float y, float w, float h, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    if (g_vtx_count + 6 > MAX_BATCH_VERTS) ov_flush();
    float x0 = (2.0f * x / (float)VITA_W) - 1.0f;
    float x1 = (2.0f * (x + w) / (float)VITA_W) - 1.0f;
    float y0 = 1.0f - (2.0f * y / (float)VITA_H);
    float y1 = 1.0f - (2.0f * (y + h) / (float)VITA_H);
    vita_vtx_t *v = &g_vtx[g_vtx_count];
    v[0] = (vita_vtx_t){ x0, y0, 0.0f, 1.0f, 0.0f, 0.0f, r, g, b, a, 0 };
    v[1] = (vita_vtx_t){ x1, y0, 0.0f, 1.0f, 0.0f, 0.0f, r, g, b, a, 0 };
    v[2] = (vita_vtx_t){ x0, y1, 0.0f, 1.0f, 0.0f, 0.0f, r, g, b, a, 0 };
    v[3] = (vita_vtx_t){ x1, y0, 0.0f, 1.0f, 0.0f, 0.0f, r, g, b, a, 0 };
    v[4] = (vita_vtx_t){ x1, y1, 0.0f, 1.0f, 0.0f, 0.0f, r, g, b, a, 0 };
    v[5] = (vita_vtx_t){ x0, y1, 0.0f, 1.0f, 0.0f, 0.0f, r, g, b, a, 0 };
    g_vtx_count += 6;
}

static void ov_text(float x, float y, float s, const char *str,
                    uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    for (; *str; str++, x += 6.0f * s) {
        const uint8_t *glyph = cheat_glyph((unsigned char)*str);
        for (int col = 0; col < 5; col++) {
            uint8_t bits = glyph[col];
            if (!bits) continue;
            for (int row = 0; row < 7; row++) {
                if (bits & (1u << row)) {
                    ov_rect(x + (float)col * s, y + (float)row * s, s, s, r, g, b, a);
                }
            }
        }
    }
}

int vita_present_can_pause_cheat(void) {
    return g_inited != 0 && !g_frame_has_3d;
}

void vita_present_cheat_prepare(void) {
    if (!gl_ready() || g_last_presented_3d) return;
    pthread_mutex_lock(&g_gl_mu);
    const uint8_t *px = NULL;
    const uint32_t *pal = NULL;
    int w = 0, h = 0, pitch = 0, bpp = 0;
    unsigned seq = 0;
    uint32_t gen = 0;
    if (g_deferred_bg_dst && g_deferred_bg_dst == g_primary_surf && g_deferred_bg_src && g_deferred_bg_src->px) {
        surf_t *s = g_deferred_bg_src;
        px = s->px; w = s->w; h = s->h; pitch = s->pitch; bpp = s->bpp; gen = s->gen; seq = 0;
    } else if (hle_dd_frame(&px, &w, &h, &pitch, &bpp, &pal, &seq)) {
        gen = g_primary_surf ? g_primary_surf->gen : seq;
    } else if (hle_gdi_window_frame(&px, &w, &h, &pitch, &bpp, &seq)) {
        gen = seq;
    }
    if (px && w > 0 && h > 0) {
        upload_bg_if_changed(px, w, h, pitch, bpp, pal, gen, seq);
    }
    pthread_mutex_unlock(&g_gl_mu);
}

void vita_present_cheat_frame(int cursor, const int *enabled, int count) {
    if (!gl_ready()) return;
    pthread_mutex_lock(&g_gl_mu);

#if RE3_USE_OFFSCREEN_FBO
    if (g_fbo_ready && g_last_presented_3d) {
        present_fbo_to_screen();
    } else
#endif
    if (g_bg_tex_w[g_bg_ring] > 0 && g_bg_tex_h[g_bg_ring] > 0) {
        if (g_fbo_ready) glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glDisable(GL_SCISSOR_TEST);
        glViewport(0, 0, VITA_W, VITA_H);
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        draw_bg_quad_screen();
    } else {
        if (g_fbo_ready) glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glDisable(GL_SCISSOR_TEST);
        glViewport(0, 0, VITA_W, VITA_H);
        glClearColor(0.05f, 0.05f, 0.07f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
    }

    gl_cache_invalidate();
    glDisable(GL_SCISSOR_TEST);
    glViewport(0, 0, VITA_W, VITA_H);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_TEXTURE_2D);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glBlendEquation(GL_FUNC_ADD);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);

    g_vtx_count = 0;

    /* Translucent full-screen dim + centered modal panel */
    const float px = 140.0f, py = 66.0f, pw = 680.0f, ph = 412.0f;
    ov_rect(0.0f, 0.0f, (float)VITA_W, (float)VITA_H, 0, 0, 0, 125);
    ov_rect(px, py, pw, ph, 12, 16, 24, 212);
    /* Red border (2 px) */
    ov_rect(px, py, pw, 2.0f, 195, 42, 42, 235);
    ov_rect(px, py + ph - 2.0f, pw, 2.0f, 195, 42, 42, 235);
    ov_rect(px, py, 2.0f, ph, 195, 42, 42, 235);
    ov_rect(px + pw - 2.0f, py, 2.0f, ph, 195, 42, 42, 235);

    ov_text(px + 28.0f, py + 22.0f, 3.0f, "CHEAT MENU  [PAUSED]", 245, 225, 225, 255);
    ov_rect(px + 20.0f, py + 58.0f, pw - 40.0f, 2.0f, 120, 40, 45, 210);

    for (int i = 0; i < count; i++) {
        float ry = py + 76.0f + (float)i * 44.0f;
        int sel = (i == cursor);
        int on = enabled ? enabled[i] : 0;
        if (sel) {
            ov_rect(px + 20.0f, ry - 6.0f, pw - 40.0f, 34.0f, 175, 38, 42, 145);
            ov_text(px + 30.0f, ry + 4.0f, 2.0f, ">", 255, 235, 120, 255);
        }
        char row_txt[64];
        snprintf(row_txt, sizeof row_txt, "%d. %s", i + 1, re3_cheat_label(i));
        ov_text(px + 54.0f, ry + 4.0f, 2.0f, row_txt,
                sel ? 255 : 220, sel ? 255 : 220, sel ? 255 : 228, 255);

        if (on) {
            ov_rect(px + pw - 104.0f, ry - 2.0f, 74.0f, 26.0f, 35, 130, 60, 210);
            ov_text(px + pw - 90.0f, ry + 4.0f, 2.0f, "[ON]", 165, 255, 180, 255);
        } else {
            ov_rect(px + pw - 104.0f, ry - 2.0f, 74.0f, 26.0f, 52, 56, 68, 195);
            ov_text(px + pw - 96.0f, ry + 4.0f, 2.0f, "[OFF]", 175, 180, 192, 255);
        }
    }

    ov_rect(px + 20.0f, py + ph - 58.0f, pw - 40.0f, 2.0f, 90, 96, 115, 190);
    ov_text(px + 34.0f, py + ph - 40.0f, 2.0f,
            "UP/DOWN: MOVE   X: ON/OFF   SELECT+R: RESUME", 205, 210, 222, 255);

    ov_flush();

    glDisable(GL_BLEND);
    glDisableClientState(GL_COLOR_ARRAY);
    glColor4ub(255, 255, 255, 255);
    gl_cache_invalidate();

    vglSwapBuffers(GL_FALSE);
    pthread_mutex_unlock(&g_gl_mu);
}

void vita_present_game_menu_frame(int cursor, int aspect_mode, int can_reset,
                                  const char *reset_reason, int confirm_mode, int confirm_yes) {
    if (!gl_ready()) return;
    pthread_mutex_lock(&g_gl_mu);

#if RE3_USE_OFFSCREEN_FBO
    if (g_fbo_ready && g_last_presented_3d) {
        present_fbo_to_screen();
    } else
#endif
    if (g_bg_tex_w[g_bg_ring] > 0 && g_bg_tex_h[g_bg_ring] > 0) {
        if (g_fbo_ready) glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glDisable(GL_SCISSOR_TEST);
        glViewport(0, 0, VITA_W, VITA_H);
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        draw_bg_quad_screen();
    } else {
        if (g_fbo_ready) glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glDisable(GL_SCISSOR_TEST);
        glViewport(0, 0, VITA_W, VITA_H);
        glClearColor(0.05f, 0.05f, 0.07f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
    }

    gl_cache_invalidate();
    glDisable(GL_SCISSOR_TEST);
    glViewport(0, 0, VITA_W, VITA_H);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_TEXTURE_2D);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glBlendEquation(GL_FUNC_ADD);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);

    g_vtx_count = 0;

    /* Translucent full-screen dim + centered modal panel */
    const float px = 140.0f, py = 76.0f, pw = 680.0f, ph = 392.0f;
    ov_rect(0.0f, 0.0f, (float)VITA_W, (float)VITA_H, 0, 0, 0, 125);
    ov_rect(px, py, pw, ph, 12, 16, 24, 212);
    /* Red border (2 px) */
    ov_rect(px, py, pw, 2.0f, 195, 42, 42, 235);
    ov_rect(px, py + ph - 2.0f, pw, 2.0f, 195, 42, 42, 235);
    ov_rect(px, py, 2.0f, ph, 195, 42, 42, 235);
    ov_rect(px + pw - 2.0f, py, 2.0f, ph, 195, 42, 42, 235);

    ov_text(px + 28.0f, py + 22.0f, 3.0f, "GAME MENU  [PAUSED]", 245, 225, 225, 255);
    ov_rect(px + 20.0f, py + 58.0f, pw - 40.0f, 2.0f, 120, 40, 45, 210);

    if (confirm_mode) {
        ov_text(px + 132.0f, py + 114.0f, 3.0f, "RETURN TO TITLE SCREEN?", 255, 235, 195, 255);
        ov_text(px + 166.0f, py + 158.0f, 2.0f, "UNSAVED PROGRESS WILL BE LOST", 220, 165, 165, 255);

        /* Side-by-side [  NO  ] / [  YES  ] buttons */
        float bx_no = px + 146.0f, bx_yes = px + 382.0f, by = py + 224.0f, bw = 152.0f, bh = 50.0f;
        if (!confirm_yes) {
            ov_rect(bx_no, by, bw, bh, 175, 38, 42, 210);
            ov_rect(bx_no, by, bw, 2.0f, 255, 235, 120, 255);
            ov_rect(bx_no, by + bh - 2.0f, bw, 2.0f, 255, 235, 120, 255);
            ov_rect(bx_no, by, 2.0f, bh, 255, 235, 120, 255);
            ov_rect(bx_no + bw - 2.0f, by, 2.0f, bh, 255, 235, 120, 255);
            ov_text(bx_no + 28.0f, by + 18.0f, 2.0f, "[  NO  ]", 255, 255, 255, 255);
        } else {
            ov_rect(bx_no, by, bw, bh, 52, 56, 68, 195);
            ov_text(bx_no + 28.0f, by + 18.0f, 2.0f, "[  NO  ]", 175, 180, 192, 255);
        }

        if (confirm_yes) {
            ov_rect(bx_yes, by, bw, bh, 175, 38, 42, 210);
            ov_rect(bx_yes, by, bw, 2.0f, 255, 235, 120, 255);
            ov_rect(bx_yes, by + bh - 2.0f, bw, 2.0f, 255, 235, 120, 255);
            ov_rect(bx_yes, by, 2.0f, bh, 255, 235, 120, 255);
            ov_rect(bx_yes + bw - 2.0f, by, 2.0f, bh, 255, 235, 120, 255);
            ov_text(bx_yes + 22.0f, by + 18.0f, 2.0f, "[  YES  ]", 255, 255, 255, 255);
        } else {
            ov_rect(bx_yes, by, bw, bh, 52, 56, 68, 195);
            ov_text(bx_yes + 22.0f, by + 18.0f, 2.0f, "[  YES  ]", 175, 180, 192, 255);
        }

        ov_rect(px + 20.0f, py + ph - 58.0f, pw - 40.0f, 2.0f, 90, 96, 115, 190);
        ov_text(px + 82.0f, py + ph - 40.0f, 2.0f,
                "LEFT/RIGHT: SELECT   X: CONFIRM   O: CANCEL", 205, 210, 222, 255);
    } else {
        static const char *const k_rows[4] = {
            "1. RESUME GAME",
            "2. RETURN TO TITLE",
            "3. ASPECT RATIO",
            "4. CHEAT MENU",
        };
        const char *aspect_txt = (aspect_mode == 1) ? "[16:9]"
                               : (aspect_mode == 2) ? "[ZOOM]" : "[4:3]";

        for (int i = 0; i < 4; i++) {
            float ry = py + 86.0f + (float)i * 58.0f;
            int sel = (i == cursor);
            int locked = (i == 1 && !can_reset);
            if (sel) {
                ov_rect(px + 20.0f, ry - 10.0f, pw - 40.0f, 42.0f,
                        locked ? 86 : 175, locked ? 42 : 38, locked ? 46 : 42, 145);
                ov_text(px + 30.0f, ry + 4.0f, 2.0f, ">", 255, 235, 120, 255);
            }
            if (locked) {
                ov_text(px + 54.0f, ry + 4.0f, 2.0f, k_rows[i], 145, 148, 158, 255);
                if (reset_reason && reset_reason[0]) {
                    ov_text(px + 292.0f, ry + 6.0f, 1.5f, reset_reason, 235, 165, 120, 255);
                }
                ov_rect(px + pw - 134.0f, ry - 2.0f, 108.0f, 26.0f, 64, 46, 50, 200);
                ov_text(px + pw - 128.0f, ry + 4.0f, 2.0f, "[LOCKED]", 210, 150, 150, 255);
            } else {
                ov_text(px + 54.0f, ry + 4.0f, 2.0f, k_rows[i],
                        sel ? 255 : 220, sel ? 255 : 220, sel ? 255 : 228, 255);
            }

            if (i == 2) {
                ov_rect(px + pw - 122.0f, ry - 2.0f, 96.0f, 26.0f, 42, 72, 118, 210);
                ov_text(px + pw - 110.0f, ry + 4.0f, 2.0f, aspect_txt, 190, 225, 255, 255);
            } else if (i == 3) {
                ov_rect(px + pw - 122.0f, ry - 2.0f, 96.0f, 26.0f, 52, 56, 68, 195);
                ov_text(px + pw - 110.0f, ry + 4.0f, 2.0f, "[OPEN]", 205, 210, 222, 255);
            }
        }

        ov_rect(px + 20.0f, py + ph - 58.0f, pw - 40.0f, 2.0f, 90, 96, 115, 190);
        ov_text(px + 82.0f, py + ph - 40.0f, 2.0f,
                "UP/DOWN: MOVE   X: SELECT   O/START: RESUME", 205, 210, 222, 255);
    }

    ov_flush();

    glDisable(GL_BLEND);
    glDisableClientState(GL_COLOR_ARRAY);
    glColor4ub(255, 255, 255, 255);
    gl_cache_invalidate();

    vglSwapBuffers(GL_FALSE);
    pthread_mutex_unlock(&g_gl_mu);
}

static void pump_hook(void) {
    static uint64_t last_pump_us;
    uint64_t now_us = sceKernelGetProcessTimeWide();
    if (now_us - last_pump_us < 8000ull) return;
    last_pump_us = now_us;
    if (hle_screen_poll_hook) hle_screen_poll_hook();
    if (!g_frame_has_3d) present_frame(0);
}

int vita_present_open(void) {
    if (g_inited) return 0;

#if RE3_USE_OFFSCREEN_FBO
    log_boot("[vita] before vglInitExtended(2MB, 960, 544, 16MB, NONE)\n");

    /* Keep default uncached GPU pools (no vglUseCachedMem, which thrashes L2),
     * give vitaGL a 2 MB circular vertex pool (eliminates per-draw heap alloc/GC),
     * disable swapchain MSAA in favor of offscreen 1280x960 (or 1024x768) FBO
     * supersampling downscaled via GL_LINEAR, and pin GC thread to Core 2. */
    vglSetupRuntimeShaderCompiler(SHARK_OPT_UNSAFE, GL_TRUE, GL_TRUE, GL_TRUE);
    vglSetupGarbageCollector(0x10000100, SCE_KERNEL_CPU_MASK_USER_2);
    vglWaitVblankStart(GL_TRUE);
    (void)vglInitExtended(2 * 1024 * 1024, VITA_W, VITA_H, 16 * 1024 * 1024, SCE_GXM_MULTISAMPLE_NONE);
#else
    log_boot("[vita] before vglInitExtended(2MB, 960, 544, 16MB, MSAA_4X)\n");

    /* Keep default uncached GPU pools (no vglUseCachedMem, which thrashes L2),
     * give vitaGL a 2 MB circular vertex pool (eliminates per-draw heap alloc/GC),
     * enable PowerVR SGX543MP4+ on-chip hardware 4x MSAA, and pin GC thread to Core 2. */
    vglSetupRuntimeShaderCompiler(SHARK_OPT_UNSAFE, GL_TRUE, GL_TRUE, GL_TRUE);
    vglSetupGarbageCollector(0x10000100, SCE_KERNEL_CPU_MASK_USER_2);
    vglWaitVblankStart(GL_TRUE);
    (void)vglInitExtended(2 * 1024 * 1024, VITA_W, VITA_H, 16 * 1024 * 1024, SCE_GXM_MULTISAMPLE_4X);
#endif

    log_boot("[vita] after vglInitExtended\n");

    /* Cap frame pacing at 30 FPS via hardware VBlank interval 2 (no spinlocks) */
    eglSwapInterval(EGL_NO_DISPLAY, 2);

    update_viewport();
#if RE3_USE_OFFSCREEN_FBO
    init_offscreen_fbo();
#endif

    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glDepthRangef(0.0f, 1.0f);
    glDisable(GL_LIGHTING);
    glDisable(GL_FOG);

    glGenTextures(BG_RING_N, g_bg_tex);
    for (int i = 0; i < BG_RING_N; i++) {
        glBindTexture(GL_TEXTURE_2D, g_bg_tex[i]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }

    /* Clear & swap once immediately to dismiss the vitaGL bootstrap screen */
    glViewport(0, 0, VITA_W, VITA_H);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glDepthMask(GL_TRUE);
    glClearDepthf(1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    vglSwapBuffers(GL_FALSE);

    log_boot("[vita] after first vglSwapBuffers (bootstrap dismissed)\n");

    g_inited = 1;

#if RE3_VITA_ENABLE_HOT
    {
        pthread_t st;
        if (pthread_create(&st, NULL, hot_sampler_thread, NULL) == 0)
            pthread_detach(st);
    }
#endif

    /* Hook 3D XYZRHW GPU offload + zero-copy 2D blit + frame presentation.
     * Keep d3d.c's proven Direct3D6 HAL device enumeration completely unchanged. */
    hle_d3d_gpu         = &g_vita_gpu;
    hle_dd_free_hook    = on_surf_free;
    hle_dd_flip_hook    = on_surf_flip;
    hle_dd_dirty_hook   = on_surf_dirty;
    hle_dd_sync_hook    = on_surf_sync;
    hle_dd_blit_hook    = on_surf_blit;
    hle_dd_primary_hook = primary_changed;
    hle_gdi_window_hook = present_gdi;
    hle_set_pump_hook(pump_hook);

#if RE3_VITA_ENABLE_DIAG_LOG
#if RE3_USE_OFFSCREEN_FBO
    fprintf(stderr, "[vita] incremental vitaGL 2D+3D pipeline ready (4:3 viewport %d,%d %dx%d, offscreen %dx%d fbo=%d ds=%d, 30fps cap)\n",
            g_vp_x, g_vp_y, g_vp_w, g_vp_h, g_fbo_w, g_fbo_h, g_fbo_ready, g_ds_prog != 0);
#else
    fprintf(stderr, "[vita] incremental vitaGL 2D+3D pipeline ready (4:3 viewport %d,%d %dx%d, 4x MSAA, 30fps cap)\n",
            g_vp_x, g_vp_y, g_vp_w, g_vp_h);
#endif
    fflush(stderr);
    sceIoSync("ux0:", 0);
#endif
    return 0;
}
