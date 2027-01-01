/* re3_movie.c - the movies (zmovie/*.dat, MPEG-1 system streams) on pl_mpeg.
 *
 * The game plays them through DirectShow's multimedia streams (amstream.dll,
 * CLSID_AMMultiMediaStream), which this host has no Windows to borrow, so the
 * objects it uses are answered here (ResidentEvil3.exe 0x411DB0, 0x411BA0,
 * 0x411B30, 0x412010):
 *
 *   IAMMultiMediaStream  Initialize, AddMediaStream (video; audio with the default
 *                        renderer), OpenFile, GetFilterGraph, GetMediaStream,
 *                        SetState, GetTime, Seek
 *   filter graph         QueryInterface(IBasicAudio) -> put_Volume
 *   IDirectDrawMediaStream  GetFormat (the movie's size), CreateSample(surface, rect)
 *   IDirectDrawStreamSample Update: waits until the next frame is due (the stream
 *                        clock runs from SetState(RUN)), decodes it into the
 *                        game's system-memory surface; the game then blits it to
 *                        its texture.
 *
 * The sound is decoded a little ahead of the clock and pushed to the runtime's
 * mixer (hle_audio_stream_*, the same path pcrecomp's Bink player uses).
 * Objects keep their state host-side, found by the guest object's VA.
 */
#ifdef __vita__
#include <arm_neon.h>
#include <pthread.h>
#include <psp2/kernel/cpu.h>
#include <psp2/kernel/threadmgr.h>
#endif
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define PL_MPEG_IMPLEMENTATION
#include "pl_mpeg.h"

#include <string.h>
#include <time.h>
#include <unistd.h>
#include "win32hle.h"
#include "ddraw_int.h"

#define S_OK               0x00000000u
#define S_FALSE            0x00000001u
#define E_NOTIMPL          0x80004001u
#define E_NOINTERFACE      0x80004002u
#define E_POINTER          0x80004003u
#define E_FAIL             0x80004005u
#define MS_S_ENDOFSTREAM   0x00040003u
#define MS_E_NOSTREAM      0x80040401u
#define MS_E_NOTRUNNING    0x80040403u
#define VFW_E_NOT_FOUND    0x80040216u
#define STREAMSTATE_RUN    1
#define AUDIO_LEAD         0.40                          /* seconds of sound queued ahead of the clock */
#ifdef __vita__
#define MOVIE_RING_N       6                             /* Core-1 pre-decoded YUV420 frames */
#define MOVIE_IOBUF_SZ     (256 * 1024)                  /* 256 KB stdio read buffer for ux0: */
#endif

static int g_trace;
#ifdef __vita__
#ifndef RE3_VITA_ENABLE_DIAG_LOG
#ifdef RE3_VITA_ENABLE_LOG
#define RE3_VITA_ENABLE_DIAG_LOG RE3_VITA_ENABLE_LOG
#else
#define RE3_VITA_ENABLE_DIAG_LOG 0
#endif
#endif
#endif
#if !defined(__vita__) || RE3_VITA_ENABLE_DIAG_LOG
#define TRACE(...)      do { if (g_trace) fprintf(stderr, __VA_ARGS__); } while (0)
#define MOVIE_LOG(...)  do { fprintf(stderr, __VA_ARGS__); } while (0)
#else
#define TRACE(...)      do { } while (0)
#define MOVIE_LOG(...)  do { } while (0)
#endif

#ifdef __vita__
typedef struct {
    plm_frame_t frame;
    uint8_t *y_buf, *cb_buf, *cr_buf;
    size_t y_cap, c_cap;
} movie_slot_t;
#endif

typedef struct movie {
    uint32_t mms, graph, vstream, astream;                /* guest objects */
    plm_t *plm;
    int w, h, has_audio, want_audio;
    double fps;
    int state;                                           /* STREAMSTATE_STOP / RUN */
    double base;                                         /* stream time (s) when the clock last started */
    double started;                                      /* host clock (s) then */
    double audio_t;                                      /* stream time decoded up to */
    int stream;                                          /* mixer stream, -1 none */
    float gain;
    plm_frame_t *pending;                                /* decoded, not yet due */
    int ended;
    uint32_t frames_shown;
#ifdef __vita__
    char *io_buf;
    pthread_t worker;
    pthread_mutex_t mu;
    pthread_cond_t cv_prod;                              /* signaled when ring has space or stop */
    pthread_cond_t cv_cons;                              /* signaled when ring has frame or eof */
    int worker_active;
    volatile int worker_stop;
    int worker_eof;
    movie_slot_t ring[MOVIE_RING_N];
    int ring_r, ring_w, ring_cnt;
    movie_slot_t held;                                   /* current frame checked out by Core 0 */
    int has_held;
#endif
} movie;

/* A guest object -> its movie. Few movies are ever open at once (one, here). */
#define MAX_OBJS 32
static struct { uint32_t obj; movie *m; int kind; uint32_t surface; int32_t rect[4]; } g_obj[MAX_OBJS];
enum { K_MMS = 1, K_GRAPH, K_VSTREAM, K_ASTREAM, K_SAMPLE };

static void obj_add(uint32_t obj, movie *m, int kind) {
    for (int i = 0; i < MAX_OBJS; i++)
        if (!g_obj[i].obj) { g_obj[i].obj = obj, g_obj[i].m = m, g_obj[i].kind = kind; return; }
}
static int obj_find(uint32_t obj) {
    for (int i = 0; i < MAX_OBJS; i++) if (g_obj[i].obj == obj) return i;
    return -1;
}
static movie *M(uint32_t obj) { int i = obj_find(obj); return i >= 0 ? g_obj[i].m : NULL; }

int re3_movie_is_playing(void) {
    for (int i = 0; i < MAX_OBJS; i++) {
        if (g_obj[i].obj && g_obj[i].kind == K_MMS && g_obj[i].m)
            return 1;
    }
    return 0;
}

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec / 1e9;
}
static double stream_time(const movie *m) {
    return m->state == STREAMSTATE_RUN ? m->base + (now_s() - m->started) : m->base;
}
static void put64(uint32_t va, double seconds) {         /* REFERENCE_TIME, 100 ns */
    int64_t t = (int64_t)(seconds * 1e7);
    MEM32(va) = (uint32_t)t, MEM32(va + 4) = (uint32_t)((uint64_t)t >> 32);
}

/* ---- sound: decoded ahead of the clock, to the mixer ---- */
static void audio_fill(movie *m) {
    if (!m->has_audio || !m->want_audio || m->state != STREAMSTATE_RUN) return;
    if (m->stream < 0) {
        m->stream = hle_audio_stream_open(plm_get_samplerate(m->plm), 2);
        if (m->stream < 0) { m->has_audio = 0; return; }
        hle_audio_stream_gain(m->stream, m->gain);
    }
    double until = stream_time(m) + AUDIO_LEAD;
    int16_t pcm[PLM_AUDIO_SAMPLES_PER_FRAME * 2];
    while (m->audio_t < until) {
        plm_samples_t *s = plm_decode_audio(m->plm);
        if (!s) { m->audio_t = 1e9; break; }
        for (unsigned i = 0; i < s->count * 2; i++) {
            float v = s->interleaved[i] * 32767.0f;
            pcm[i] = (int16_t)(v > 32767.0f ? 32767 : v < -32768.0f ? -32768 : v);
        }
        hle_audio_stream_push(m->stream, pcm, (int)s->count);
        m->audio_t = s->time + (double)s->count / plm_get_samplerate(m->plm);
    }
}
static void audio_flush(movie *m) {
    if (m->stream >= 0) hle_audio_stream_close(m->stream);
    m->stream = -1;
}

#ifdef __vita__
static void slot_free(movie_slot_t *s) {
    free(s->y_buf);  s->y_buf = NULL;  s->y_cap = 0;
    free(s->cb_buf); s->cb_buf = NULL;
    free(s->cr_buf); s->cr_buf = NULL; s->c_cap = 0;
}

static int slot_copy_from(movie_slot_t *dst, const plm_frame_t *src) {
    size_t y_sz = (size_t)src->y.width  * (size_t)src->y.height;
    size_t c_sz = (size_t)src->cb.width * (size_t)src->cb.height;
    if (y_sz > dst->y_cap) {
        uint8_t *p = (uint8_t *)realloc(dst->y_buf, y_sz);
        if (!p) return 0;
        dst->y_buf = p; dst->y_cap = y_sz;
    }
    if (c_sz > dst->c_cap) {
        uint8_t *p1 = (uint8_t *)realloc(dst->cb_buf, c_sz);
        uint8_t *p2 = (uint8_t *)realloc(dst->cr_buf, c_sz);
        if (!p1 || !p2) { if (p1) dst->cb_buf = p1; if (p2) dst->cr_buf = p2; return 0; }
        dst->cb_buf = p1; dst->cr_buf = p2; dst->c_cap = c_sz;
    }
    memcpy(dst->y_buf,  src->y.data,  y_sz);
    memcpy(dst->cb_buf, src->cb.data, c_sz);
    memcpy(dst->cr_buf, src->cr.data, c_sz);
    dst->frame = *src;
    dst->frame.y.data  = dst->y_buf;
    dst->frame.cb.data = dst->cb_buf;
    dst->frame.cr.data = dst->cr_buf;
    return 1;
}

static void *movie_worker_fn(void *arg) {
    movie *m = (movie *)arg;
    /* Pin MPEG-1 video + MP2 audio + SD I/O to Core 1 so Core 0 (render) stays free */
    sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), SCE_KERNEL_CPU_MASK_USER_1);
    for (;;) {
        pthread_mutex_lock(&m->mu);
        if (m->worker_stop) { pthread_mutex_unlock(&m->mu); break; }
        int running   = (m->state == STREAMSTATE_RUN);
        int need_vid  = (!m->worker_eof && m->ring_cnt < MOVIE_RING_N);
        int write_idx = m->ring_w;
        pthread_mutex_unlock(&m->mu);

        int did_work = 0;
        if (running) {
            double prev_a = m->audio_t;
            audio_fill(m);
            if (m->audio_t != prev_a) did_work = 1;
        }
        if (need_vid) {
            plm_frame_t *f = plm_decode_video(m->plm);
            pthread_mutex_lock(&m->mu);
            if (!m->worker_stop) {
                if (f) {
                    if (slot_copy_from(&m->ring[write_idx], f)) {
                        m->ring_w = (write_idx + 1) % MOVIE_RING_N;
                        m->ring_cnt++;
                        pthread_cond_signal(&m->cv_cons);
                    }
                } else {
                    m->worker_eof = 1;
                    pthread_cond_signal(&m->cv_cons);
                }
            }
            pthread_mutex_unlock(&m->mu);
            did_work = 1;
        }
        if (!did_work) {
            pthread_mutex_lock(&m->mu);
            if (!m->worker_stop && (m->worker_eof || m->ring_cnt >= MOVIE_RING_N)) {
                struct timespec ts;
                clock_gettime(CLOCK_REALTIME, &ts);
                ts.tv_nsec += 8000000L; /* 8 ms audio-top-up cadence */
                if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
                pthread_cond_timedwait(&m->cv_prod, &m->mu, &ts);
            }
            pthread_mutex_unlock(&m->mu);
        }
    }
    return NULL;
}

static void movie_worker_start(movie *m) {
    if (!m || !m->plm || m->worker_active) return;
    m->worker_stop = 0;
    m->worker_eof = 0;
    m->ring_r = m->ring_w = m->ring_cnt = 0;
    m->has_held = 0;
    if (pthread_create(&m->worker, NULL, movie_worker_fn, m) == 0) {
        m->worker_active = 1;
    }
}

static void movie_worker_stop(movie *m) {
    if (!m || !m->worker_active) return;
    pthread_mutex_lock(&m->mu);
    m->worker_stop = 1;
    pthread_cond_signal(&m->cv_prod);
    pthread_cond_signal(&m->cv_cons);
    pthread_mutex_unlock(&m->mu);
    pthread_join(m->worker, NULL);
    m->worker_active = 0;
    m->ring_r = m->ring_w = m->ring_cnt = 0;
    m->has_held = 0;
}
#endif

static void movie_close(movie *m) {
    if (!m) return;
#ifdef __vita__
    movie_worker_stop(m);
    for (int i = 0; i < MOVIE_RING_N; i++) slot_free(&m->ring[i]);
    slot_free(&m->held);
#endif
    audio_flush(m);
    if (m->plm) plm_destroy(m->plm);
    m->plm = NULL;
#ifdef __vita__
    free(m->io_buf);
    m->io_buf = NULL;
#endif
}

/* ---- the frame into the game's surface, in its pixel format ---- */
static int shift_of(uint32_t mask) { int s = 0; if (!mask) return 0; while (!(mask & 1)) mask >>= 1, s++; return s; }
static int bits_of(uint32_t mask) { int n = 0; while (mask) n += mask & 1, mask >>= 1; return n; }

#ifdef __vita__
/* Fast ARM NEON BT.601 YUV420 -> 16-bit RGB565 or RGB555/ARGB1555 (8 pixels/iter, zero divisions). */
static void yuv420_row_to_16_neon(uint16_t *dst, const uint8_t *yp, const uint8_t *cbp, const uint8_t *crp,
                                  int w, int is555, uint16_t amask) {
    const int16x8_t c16  = vdupq_n_s16(16);
    const int16x8_t c128 = vdupq_n_s16(128);
    const uint16x8_t am  = vdupq_n_u16(amask);
    int x = 0;
    for (; x + 8 <= w; x += 8) {
        uint8x8_t y8 = vld1_u8(yp + x);
        /* Load 4 Cb and 4 Cr bytes and duplicate each pair via vzip_u8 -> 8 bytes */
        uint32_t cb4, cr4;
        memcpy(&cb4, cbp + (x >> 1), 4);
        memcpy(&cr4, crp + (x >> 1), 4);
        uint8x8_t cb_raw = vreinterpret_u8_u32(vdup_n_u32(cb4));
        uint8x8_t cr_raw = vreinterpret_u8_u32(vdup_n_u32(cr4));
        uint8x8_t cb8 = vzip_u8(cb_raw, cb_raw).val[0];
        uint8x8_t cr8 = vzip_u8(cr_raw, cr_raw).val[0];

        int16x8_t yv = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(y8)), c16);
        int16x8_t cb = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(cb8)), c128);
        int16x8_t cr = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(cr8)), c128);

        int16x8_t y74 = vmulq_n_s16(yv, 74);
        int16x8_t r16 = vqaddq_s16(y74, vmulq_n_s16(cr, 102));
        int16x8_t g16 = vqsubq_s16(vqsubq_s16(y74, vmulq_n_s16(cb, 25)), vmulq_n_s16(cr, 52));
        int16x8_t b16 = vqaddq_s16(y74, vmulq_n_s16(cb, 129));

        uint16x8_t r = vmovl_u8(vqrshrun_n_s16(r16, 6));
        uint16x8_t g = vmovl_u8(vqrshrun_n_s16(g16, 6));
        uint16x8_t b = vmovl_u8(vqrshrun_n_s16(b16, 6));

        uint16x8_t px;
        if (is555) {
            px = vorrq_u16(vorrq_u16(vshlq_n_u16(vshrq_n_u16(r, 3), 10),
                                     vshlq_n_u16(vshrq_n_u16(g, 3), 5)),
                           vorrq_u16(vshrq_n_u16(b, 3), am));
        } else {
            px = vorrq_u16(vorrq_u16(vshlq_n_u16(vshrq_n_u16(r, 3), 11),
                                     vshlq_n_u16(vshrq_n_u16(g, 2), 5)),
                           vshrq_n_u16(b, 3));
        }
        vst1q_u16(dst + x, px);
    }
    for (; x < w; x++) {
        int yv = (int)yp[x] - 16;
        int cb = (int)cbp[x >> 1] - 128;
        int cr = (int)crp[x >> 1] - 128;
        int r = (74 * yv + 102 * cr + 32) >> 6;
        int g = (74 * yv - 25 * cb - 52 * cr + 32) >> 6;
        int b = (74 * yv + 129 * cb + 32) >> 6;
        r = r < 0 ? 0 : r > 255 ? 255 : r;
        g = g < 0 ? 0 : g > 255 ? 255 : g;
        b = b < 0 ? 0 : b > 255 ? 255 : b;
        if (is555) dst[x] = (uint16_t)(((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3) | amask);
        else       dst[x] = (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
    }
}
#endif

static void blit_frame(plm_frame_t *f, uint32_t surface, const int32_t *rect) {
    surf_t *s = hle_dd_surf(surface);
    if (!s || !s->px) return;
    int x0 = rect[2] > rect[0] ? rect[0] : 0, y0 = rect[3] > rect[1] ? rect[1] : 0;
    int dw = rect[2] > rect[0] ? rect[2] - rect[0] : s->w, dh = rect[3] > rect[1] ? rect[3] - rect[1] : s->h;
    if (x0 + dw > s->w) dw = s->w - x0;
    if (y0 + dh > s->h) dh = s->h - y0;
    if (dw <= 0 || dh <= 0) return;

#ifdef __vita__
    if (s->bpp == 16 && (s->gmask == 0 || s->gmask == 0x07E0u || s->gmask == 0x03E0u)) {
        int fw = (int)f->width, fh = (int)f->height;
        int is555 = (s->gmask == 0x03E0u);
        uint16_t amask = (uint16_t)s->amask;
        if (dw == fw && dh == fh) {
            for (int y = 0; y < fh; y++) {
                uint16_t *dst = (uint16_t *)(s->px + (size_t)(y0 + y) * (size_t)s->pitch) + x0;
                const uint8_t *yp  = f->y.data  + (size_t)y * f->y.width;
                const uint8_t *cbp = f->cb.data + (size_t)(y >> 1) * f->cb.width;
                const uint8_t *crp = f->cr.data + (size_t)(y >> 1) * f->cr.width;
                yuv420_row_to_16_neon(dst, yp, cbp, crp, fw, is555, amask);
            }
            hle_dd_mark_rect(s, x0, y0, x0 + dw, y0 + dh);
            return;
        }
        /* Convert decoded frame once in NEON, then stretch with 16.16 fixed-point (zero inner divisions) */
        static uint16_t *tmp16;
        static size_t cap16;
        size_t need16 = (size_t)fw * (size_t)fh;
        if (need16 > cap16) { free(tmp16); tmp16 = (uint16_t *)malloc(need16 * 2); cap16 = tmp16 ? need16 : 0; }
        if (tmp16) {
            for (int y = 0; y < fh; y++) {
                const uint8_t *yp  = f->y.data  + (size_t)y * f->y.width;
                const uint8_t *cbp = f->cb.data + (size_t)(y >> 1) * f->cb.width;
                const uint8_t *crp = f->cr.data + (size_t)(y >> 1) * f->cr.width;
                yuv420_row_to_16_neon(tmp16 + (size_t)y * (size_t)fw, yp, cbp, crp, fw, is555, amask);
            }
            uint32_t step_x = ((uint32_t)fw << 16) / (uint32_t)dw;
            uint32_t step_y = ((uint32_t)fh << 16) / (uint32_t)dh;
            int prev_sy = -1;
            uint16_t *prev_dst = NULL;
            for (int y = 0; y < dh; y++) {
                int sy = (int)(((uint32_t)y * step_y) >> 16);
                if (sy >= fh) sy = fh - 1;
                uint16_t *dst = (uint16_t *)(s->px + (size_t)(y0 + y) * (size_t)s->pitch) + x0;
                if (sy == prev_sy && prev_dst) {
                    memcpy(dst, prev_dst, (size_t)dw * 2);
                    continue;
                }
                const uint16_t *src = tmp16 + (size_t)sy * (size_t)fw;
                if (dw == fw * 2) {
                    int x = 0;
                    for (; x + 8 <= fw; x += 8) {
                        uint16x8_t v = vld1q_u16(src + x);
                        uint16x8x2_t z = vzipq_u16(v, v);
                        vst1q_u16(dst + x * 2, z.val[0]);
                        vst1q_u16(dst + x * 2 + 8, z.val[1]);
                    }
                    for (; x < fw; x++) { dst[x * 2] = src[x]; dst[x * 2 + 1] = src[x]; }
                } else if (dw == fw) {
                    memcpy(dst, src, (size_t)dw * 2);
                } else {
                    uint32_t acc = 0;
                    for (int x = 0; x < dw; x++, acc += step_x) dst[x] = src[acc >> 16];
                }
                prev_sy = sy;
                prev_dst = dst;
            }
            hle_dd_mark_rect(s, x0, y0, x0 + dw, y0 + dh);
            return;
        }
    }
#endif

    static uint8_t *rgba;
    static size_t cap;
    size_t need = (size_t)f->width * f->height * 4;
    if (need > cap) { free(rgba); rgba = malloc(need); cap = rgba ? need : 0; if (!rgba) return; }
    plm_frame_to_rgba(f, rgba, (int)f->width * 4);
    uint32_t rm = s->rmask, gm = s->gmask, bm = s->bmask, am = s->amask;
    if (!rm && !gm && !bm) {                             /* no masks recorded: the usual ones */
        if (s->bpp == 16) rm = 0xF800, gm = 0x07E0, bm = 0x001F;
        else rm = 0xFF0000, gm = 0x00FF00, bm = 0x0000FF;
    }
    int rs = shift_of(rm), gs = shift_of(gm), bs = shift_of(bm);
    int rb = bits_of(rm), gb = bits_of(gm), bb = bits_of(bm);
    for (int y = 0; y < dh; y++) {
        const uint8_t *src = rgba + (size_t)((unsigned)y * f->height / (unsigned)dh) * f->width * 4;
        uint8_t *dst = s->px + (size_t)(y0 + y) * s->pitch;
        for (int x = 0; x < dw; x++) {
            const uint8_t *p = src + (size_t)((unsigned)x * f->width / (unsigned)dw) * 4;
            uint32_t v = ((uint32_t)(p[0] >> (8 - rb)) << rs) | ((uint32_t)(p[1] >> (8 - gb)) << gs)
                       | ((uint32_t)(p[2] >> (8 - bb)) << bs) | am;
            if (s->bpp == 16) ((uint16_t *)dst)[x0 + x] = (uint16_t)v;
            else if (s->bpp == 32) ((uint32_t *)dst)[x0 + x] = v;
            else if (s->bpp == 24) { uint8_t *q = dst + (x0 + x) * 3; q[0] = (uint8_t)v, q[1] = (uint8_t)(v >> 8), q[2] = (uint8_t)(v >> 16); }
        }
    }
    hle_dd_mark(s);
}

/* ===================== IAMMultiMediaStream ===================== */
static const uint8_t IID_IBasicAudio[16] = { 0xB3, 0x68, 0xA8, 0x56, 0xD4, 0x0A, 0xCE, 0x11,
                                             0xB0, 0x3A, 0x00, 0x20, 0xAF, 0x0B, 0xA7, 0x70 };
static const uint8_t MSPID_PrimaryVideo[16] = { 0x6A, 0xF5, 0x5F, 0xA3, 0xDA, 0x9F, 0xD0, 0x11,
                                                0x8F, 0xDF, 0x00, 0xC0, 0x4F, 0xD9, 0x18, 0x9D };
static const uint8_t MSPID_PrimaryAudio[16] = { 0x6B, 0xF5, 0x5F, 0xA3, 0xDA, 0x9F, 0xD0, 0x11,
                                                0x8F, 0xDF, 0x00, 0xC0, 0x4F, 0xD9, 0x18, 0x9D };
static uint32_t g_vt_mms, g_vt_graph, g_vt_vstream, g_vt_sample;

static void release_obj(uint32_t self) {
    uint32_t n = --MEM32(self + 4);
    if (n) { RET(n, 1); return; }
    int i = obj_find(self);
    if (i >= 0) {
        movie *m = g_obj[i].m;
        if (g_obj[i].kind == K_MMS) {                    /* the stream goes, and the movie with it */
            TRACE("[movie] closed after %u frames\n", m->frames_shown);
            movie_close(m);
#ifdef __vita__
            pthread_mutex_destroy(&m->mu);
            pthread_cond_destroy(&m->cv_prod);
            pthread_cond_destroy(&m->cv_cons);
#endif
            for (int j = 0; j < MAX_OBJS; j++) {         /* its graph and video stream: only ours hold them now */
                if (j == i || g_obj[j].m != m) continue;
                if (g_obj[j].kind == K_GRAPH || g_obj[j].kind == K_VSTREAM) hle_com_free(g_obj[j].obj), memset(&g_obj[j], 0, sizeof g_obj[j]);
                else g_obj[j].m = NULL;
            }
            free(m);
        }
        memset(&g_obj[i], 0, sizeof g_obj[i]);
    }
    hle_com_free(self);
    RET(0, 1);
}
static void addref(uint32_t obj) { MEM32(obj + 4)++; }

static void mms_QueryInterface(void) {                   /* (this, iid, &out): the stream's interfaces are all this one */
    if (!A32(2)) { RET(E_POINTER, 3); return; }
    MEM32(A32(2)) = A32(0), addref(A32(0));
    RET(S_OK, 3);
}
static void mms_Release(void) { release_obj(A32(0)); }
static void mms_GetInformation(void) {                   /* (this, &flags, &type) */
    if (A32(1)) MEM32(A32(1)) = 0;
    if (A32(2)) MEM32(A32(2)) = 0;                       /* STREAMTYPE_READ */
    RET(S_OK, 3);
}
static void mms_GetMediaStream(void) {                   /* (this, purpose, &stream) */
    movie *m = M(A32(0));
    const uint8_t *id = (const uint8_t *)APTR(1);
    if (A32(2)) MEM32(A32(2)) = 0;
    uint32_t s = !m || !id ? 0 : !memcmp(id, MSPID_PrimaryVideo, 16) ? m->vstream : 0;
    if (!s) { RET(MS_E_NOSTREAM, 3); return; }
    addref(s), MEM32(A32(2)) = s;
    RET(S_OK, 3);
}
static void mms_EnumMediaStreams(void) { if (A32(2)) MEM32(A32(2)) = 0; RET(S_FALSE, 3); }
static void mms_GetState(void) { movie *m = M(A32(0)); if (A32(1)) MEM32(A32(1)) = m ? (uint32_t)m->state : 0; RET(S_OK, 2); }
static void mms_SetState(void) {                         /* (this, state) */
    movie *m = M(A32(0));
    int st = (int)A32(1);
    if (!m) { RET(E_FAIL, 2); return; }
    if (st == STREAMSTATE_RUN && m->state != STREAMSTATE_RUN) {
#ifdef __vita__
        pthread_mutex_lock(&m->mu);
        m->started = now_s(), m->state = STREAMSTATE_RUN;
        pthread_cond_signal(&m->cv_prod);
        pthread_mutex_unlock(&m->mu);
        if (m->stream >= 0) hle_audio_stream_gain(m->stream, m->gain);
        if (!m->worker_active) movie_worker_start(m);
#else
        m->started = now_s(), m->state = STREAMSTATE_RUN;
        if (m->stream >= 0) hle_audio_stream_gain(m->stream, m->gain);
        audio_fill(m);
#endif
    } else if (st != STREAMSTATE_RUN && m->state == STREAMSTATE_RUN) {
#ifdef __vita__
        movie_worker_stop(m);
#endif
        m->base = stream_time(m), m->state = st;
        audio_flush(m);                                  /* queued sound would run on: drop it, decode again from here */
        if (m->plm && m->has_audio) plm_seek(m->plm, m->base, 0), m->pending = NULL, m->audio_t = m->base;
    }
    TRACE("[movie] state %d at %.2f s\n", st, m->base);
    RET(S_OK, 2);
}
static void mms_GetTime(void) {                          /* (this, &time) */
    movie *m = M(A32(0));
    if (!A32(1)) { RET(E_POINTER, 2); return; }
    put64(A32(1), m ? stream_time(m) : 0);
#ifndef __vita__
    if (m) audio_fill(m);
#endif
    RET(S_OK, 2);
}
static void mms_GetDuration(void) {
    movie *m = M(A32(0));
    if (!A32(1)) { RET(E_POINTER, 2); return; }
#ifdef __vita__
    int was_active = m && m->worker_active;
    if (was_active) movie_worker_stop(m);
    put64(A32(1), m && m->plm ? plm_get_duration(m->plm) : 0);
    if (was_active) movie_worker_start(m);
#else
    put64(A32(1), m && m->plm ? plm_get_duration(m->plm) : 0);
#endif
    RET(S_OK, 2);
}
static void mms_Seek(void) {                             /* (this, time lo, time hi) */
    movie *m = M(A32(0));
    double t = (double)(int64_t)((uint64_t)A32(1) | (uint64_t)A32(2) << 32) / 1e7;
    if (!m || !m->plm) { RET(E_FAIL, 3); return; }
#ifdef __vita__
    movie_worker_stop(m);
#endif
    audio_flush(m);
    if (t <= 0) plm_rewind(m->plm); else plm_seek(m->plm, t, 0);
    m->pending = NULL, m->ended = 0, m->base = t, m->started = now_s(), m->audio_t = t;
    TRACE("[movie] seek %.2f s\n", t);
#ifdef __vita__
    movie_worker_start(m);
#else
    audio_fill(m);
#endif
    RET(S_OK, 3);
}
static void mms_NotImpl1(void) { RET(E_NOTIMPL, 2); }
static void mms_NotImpl2(void) { RET(E_NOTIMPL, 3); }
static void mms_Initialize(void) { RET(S_OK, 4); }       /* (this, type, flags, graph) */
static void mms_GetFilterGraph(void) {                   /* (this, &graph) */
    movie *m = M(A32(0));
    if (!A32(1)) { RET(E_POINTER, 2); return; }
    MEM32(A32(1)) = m ? m->graph : 0;
    if (m) addref(m->graph);
    RET(m ? S_OK : E_FAIL, 2);
}
static void mms_AddMediaStream(void) {                   /* (this, object, purpose, flags, &new) */
    movie *m = M(A32(0));
    const uint8_t *id = (const uint8_t *)APTR(2);
    if (A32(4)) MEM32(A32(4)) = 0;
    if (m && id && !memcmp(id, MSPID_PrimaryAudio, 16)) m->want_audio = 1;
    RET(S_OK, 5);
}
static void mms_OpenFile(void) {                         /* (this, wide name, flags) */
    movie *m = M(A32(0));
    char guest[520], host[1100];
    size_t n = 0;
    for (uint32_t va = A32(1); va && n + 1 < sizeof guest; va += 2) {
        uint16_t c = MEM16(va);
        if (!c) break;
        guest[n++] = c < 128 ? (char)c : '?';
    }
    guest[n] = 0;
    if (!m) { RET(E_FAIL, 3); return; }
    if (!hle_host_path(guest, host, sizeof host)) {
        MOVIE_LOG("[movie] %s: not found\n", guest);
        RET(VFW_E_NOT_FOUND, 3);
        return;
    }
    movie_close(m);
#ifdef __vita__
    /* Use a 256 KB stdio buffer and fast 64 KB header probe (instead of scanning 5 MB + EOF
     * duration scan!) so movie open takes ~15 ms instead of ~870 ms on Vita's ux0: SD card. */
    FILE *fh = fopen(host, "rb");
    if (fh) {
        m->io_buf = (char *)malloc(MOVIE_IOBUF_SZ);
        if (m->io_buf) setvbuf(fh, m->io_buf, _IOFBF, MOVIE_IOBUF_SZ);
        m->plm = plm_create_with_file(fh, TRUE);
    }
    int ok = (m->plm != NULL) &&
             ((plm_probe(m->plm, 64 * 1024) && plm_get_num_video_streams(m->plm)) ||
              (plm_probe(m->plm, 256 * 1024) && plm_get_num_video_streams(m->plm)));
    if (!ok) {
#else
    m->plm = plm_create_with_filename(host);
    if (!m->plm || !plm_probe(m->plm, 5000 * 1024) || !plm_get_num_video_streams(m->plm)) {
#endif
        MOVIE_LOG("[movie] %s: not an MPEG-1 movie pl_mpeg reads\n", guest);
        movie_close(m);
        RET(E_FAIL, 3);
        return;
    }
    m->w = plm_get_width(m->plm), m->h = plm_get_height(m->plm);
    m->fps = plm_get_framerate(m->plm);
    if (m->fps <= 0.0) m->fps = 30.0;
    m->has_audio = plm_get_num_audio_streams(m->plm) > 0;
    m->has_audio = m->has_audio && m->want_audio;         /* sound only with an audio stream added */
    plm_set_audio_enabled(m->plm, m->has_audio);
    plm_set_loop(m->plm, 0);
    m->pending = NULL, m->ended = 0, m->base = 0, m->audio_t = 0, m->frames_shown = 0;
#ifdef __vita__
    MOVIE_LOG("[movie] %s: %dx%d, %.2f fps, %s (Core-1 async prefetch)\n", guest, m->w, m->h, m->fps,
              m->has_audio ? "sound" : "no sound");
    /* Start Core-1 prefetch immediately so the first 6 frames decode while DirectDraw sets up */
    movie_worker_start(m);
#else
    MOVIE_LOG("[movie] %s: %dx%d, %.2f fps, %s, %.1f s\n", guest, m->w, m->h, m->fps,
              m->has_audio ? "sound" : "no sound", plm_get_duration(m->plm));
#endif
    RET(S_OK, 3);
}

static const win32hle_shim k_mms[] = {
    { "re3mms::QueryInterface", mms_QueryInterface }, { "re3mms::AddRef", hle_com_AddRef },
    { "re3mms::Release", mms_Release }, { "re3mms::GetInformation", mms_GetInformation },
    { "re3mms::GetMediaStream", mms_GetMediaStream }, { "re3mms::EnumMediaStreams", mms_EnumMediaStreams },
    { "re3mms::GetState", mms_GetState }, { "re3mms::SetState", mms_SetState },
    { "re3mms::GetTime", mms_GetTime }, { "re3mms::GetDuration", mms_GetDuration },
    { "re3mms::Seek", mms_Seek }, { "re3mms::GetEndOfStreamEventHandle", mms_NotImpl1 },
    { "re3mms::Initialize", mms_Initialize }, { "re3mms::GetFilterGraph", mms_GetFilterGraph },
    { "re3mms::GetFilter", mms_NotImpl1 }, { "re3mms::AddMediaStream", mms_AddMediaStream },
    { "re3mms::OpenFile", mms_OpenFile }, { "re3mms::OpenMoniker", mms_NotImpl2 },
    { "re3mms::Render", mms_NotImpl1 }, { NULL, NULL },
};

/* ===================== the filter graph, as IBasicAudio ===================== */
static void graph_QueryInterface(void) {                 /* IBasicAudio (and IUnknown) only */
    const uint8_t *iid = (const uint8_t *)APTR(1);
    uint32_t d1 = iid ? *(const uint32_t *)iid : 1;
    if (!A32(2)) { RET(E_POINTER, 3); return; }
    if (d1 == 0 || (iid && !memcmp(iid, IID_IBasicAudio, 16))) {
        MEM32(A32(2)) = A32(0), addref(A32(0));
        RET(S_OK, 3);
        return;
    }
    MEM32(A32(2)) = 0;
    RET(E_NOINTERFACE, 3);
}
static void graph_Release(void) { release_obj(A32(0)); }
static void graph_NotImpl1(void) { RET(E_NOTIMPL, 2); }
static void graph_NotImpl3(void) { RET(E_NOTIMPL, 4); }
static void graph_NotImpl5(void) { RET(E_NOTIMPL, 6); }
static void graph_Invoke(void) { RET(E_NOTIMPL, 9); }
static void graph_put_Volume(void) {                     /* (this, hundredths of a dB, -10000..0) */
    movie *m = M(A32(0));
    int32_t v = (int32_t)A32(1);
    if (m) {
        m->gain = v <= -10000 ? 0.0f : v >= 0 ? 1.0f : powf(10.0f, (float)v / 2000.0f);
        if (m->stream >= 0) hle_audio_stream_gain(m->stream, m->gain);
    }
    RET(S_OK, 2);
}
static void graph_get_Volume(void) {
    movie *m = M(A32(0));
    if (A32(1)) MEM32(A32(1)) = (uint32_t)(int32_t)(m && m->gain > 0 ? 2000.0f * log10f(m->gain) : -10000);
    RET(S_OK, 2);
}
static void graph_put_Balance(void) { RET(S_OK, 2); }
static void graph_get_Balance(void) { if (A32(1)) MEM32(A32(1)) = 0; RET(S_OK, 2); }
static const win32hle_shim k_graph[] = {
    { "re3graph::QueryInterface", graph_QueryInterface }, { "re3graph::AddRef", hle_com_AddRef },
    { "re3graph::Release", graph_Release }, { "re3graph::GetTypeInfoCount", graph_NotImpl1 },
    { "re3graph::GetTypeInfo", graph_NotImpl3 }, { "re3graph::GetIDsOfNames", graph_NotImpl5 },
    { "re3graph::Invoke", graph_Invoke }, { "re3graph::put_Volume", graph_put_Volume },
    { "re3graph::get_Volume", graph_get_Volume }, { "re3graph::put_Balance", graph_put_Balance },
    { "re3graph::get_Balance", graph_get_Balance }, { NULL, NULL },
};

/* ===================== IDirectDrawMediaStream ===================== */
static void vs_QueryInterface(void) { mms_QueryInterface(); }   /* IMediaStream and IDirectDrawMediaStream: this one */
static void vs_Release(void) { release_obj(A32(0)); }
static void vs_GetMultiMediaStream(void) {
    movie *m = M(A32(0));
    if (!A32(1)) { RET(E_POINTER, 2); return; }
    MEM32(A32(1)) = m ? m->mms : 0;
    if (m) addref(m->mms);
    RET(S_OK, 2);
}
static void vs_GetInformation(void) {                    /* (this, &purpose, &type) */
    if (A32(1)) memcpy(hle_ptr(A32(1)), MSPID_PrimaryVideo, 16);
    if (A32(2)) MEM32(A32(2)) = 0;
    RET(S_OK, 3);
}
static void vs_NotImpl2(void) { RET(E_NOTIMPL, 3); }
static void vs_NotImpl3(void) { RET(E_NOTIMPL, 4); }
static void vs_SendEndOfStream(void) { RET(E_NOTIMPL, 2); }
/* DDSURFACEDESC: dwSize, dwFlags, dwHeight, dwWidth, ..., ddpfPixelFormat at 0x48, ddsCaps at 0x68 */
static void put_desc(uint32_t va, const movie *m) {
    if (!va) return;
    uint32_t size = MEM32(va);
    if (size < 0x6C) size = 0x6C;
    memset(hle_ptr(va), 0, size);
    MEM32(va) = size;
    MEM32(va + 4) = 0x1007;                              /* CAPS | HEIGHT | WIDTH | PIXELFORMAT */
    MEM32(va + 8) = (uint32_t)(m ? m->h : 0), MEM32(va + 12) = (uint32_t)(m ? m->w : 0);
    MEM32(va + 0x48) = 32, MEM32(va + 0x4C) = 0x40;      /* RGB, 32 bpp */
    MEM32(va + 0x54) = 32, MEM32(va + 0x58) = 0xFF0000, MEM32(va + 0x5C) = 0xFF00, MEM32(va + 0x60) = 0xFF;
    MEM32(va + 0x68) = 0x800;                            /* SYSTEMMEMORY */
}
static void vs_GetFormat(void) {                         /* (this, &current, &palette, &desired, &flags) */
    movie *m = M(A32(0));
    put_desc(A32(1), m);
    if (A32(2)) MEM32(A32(2)) = 0;
    put_desc(A32(3), m);
    if (A32(4)) MEM32(A32(4)) = 0;
    RET(m && m->plm ? S_OK : MS_E_NOSTREAM, 5);
}
static void vs_SetFormat(void) { RET(S_OK, 3); }
static void vs_GetDirectDraw(void) { if (A32(1)) MEM32(A32(1)) = 0; RET(E_NOTIMPL, 2); }
static void vs_SetDirectDraw(void) { RET(S_OK, 2); }
static void vs_CreateSample(void) {                      /* (this, surface, rect, flags, &sample) */
    movie *m = M(A32(0));
    if (!A32(4)) { RET(E_POINTER, 5); return; }
    MEM32(A32(4)) = 0;
    if (!m || !A32(1)) { RET(E_FAIL, 5); return; }
    uint32_t smp = hle_com_new(g_vt_sample, 8);
    obj_add(smp, m, K_SAMPLE);
    int i = obj_find(smp);
    g_obj[i].surface = A32(1);
    addref(A32(1));                                      /* the sample holds its surface */
    for (int k = 0; k < 4; k++) g_obj[i].rect[k] = A32(2) ? (int32_t)MEM32(A32(2) + 4u * (uint32_t)k) : 0;
    MEM32(A32(4)) = smp;
    TRACE("[movie] sample on surface %08X, rect %d,%d-%d,%d\n", A32(1), g_obj[i].rect[0], g_obj[i].rect[1],
          g_obj[i].rect[2], g_obj[i].rect[3]);
    RET(S_OK, 5);
}
static void vs_GetTimePerFrame(void) {
    movie *m = M(A32(0));
    if (!A32(1)) { RET(E_POINTER, 2); return; }
    put64(A32(1), m && m->fps > 0.0 ? 1.0 / m->fps : 0);
    RET(S_OK, 2);
}
static const win32hle_shim k_vstream[] = {
    { "re3ddms::QueryInterface", vs_QueryInterface }, { "re3ddms::AddRef", hle_com_AddRef },
    { "re3ddms::Release", vs_Release }, { "re3ddms::GetMultiMediaStream", vs_GetMultiMediaStream },
    { "re3ddms::GetInformation", vs_GetInformation }, { "re3ddms::SetSameFormat", vs_NotImpl2 },
    { "re3ddms::AllocateSample", vs_NotImpl2 }, { "re3ddms::CreateSharedSample", vs_NotImpl3 },
    { "re3ddms::SendEndOfStream", vs_SendEndOfStream }, { "re3ddms::GetFormat", vs_GetFormat },
    { "re3ddms::SetFormat", vs_SetFormat },
    { "re3ddms::GetDirectDraw", vs_GetDirectDraw }, { "re3ddms::SetDirectDraw", vs_SetDirectDraw },
    { "re3ddms::CreateSample", vs_CreateSample }, { "re3ddms::GetTimePerFrame", vs_GetTimePerFrame },
    { NULL, NULL },
};

/* ===================== IDirectDrawStreamSample ===================== */
static void smp_Release(void) {
    uint32_t self = A32(0);
    if (MEM32(self + 4) == 1) {                          /* the last one: let the surface go */
        int i = obj_find(self);
        uint32_t s = i >= 0 ? g_obj[i].surface : 0;
        if (s) {
            uint32_t a[1] = { s };
            hle_call_guest(MEM32(MEM32(s) + 8), 1, a);
        }
    }
    release_obj(self);
}
static void smp_GetMediaStream(void) {
    movie *m = M(A32(0));
    if (!A32(1)) { RET(E_POINTER, 2); return; }
    MEM32(A32(1)) = m ? m->vstream : 0;
    if (m) addref(m->vstream);
    RET(S_OK, 2);
}
static void smp_GetSampleTimes(void) { RET(E_NOTIMPL, 4); }
static void smp_SetSampleTimes(void) { RET(E_NOTIMPL, 3); }
/* Update(this, flags, event, apc, apc data): synchronous, as the game asks it
 * (flags 0): wait until the next frame is due on the stream clock, then put it in
 * the surface. A frame more than one frame late is dropped (a few in a row at
 * most), so the picture keeps time with the sound. */
static void smp_Update(void) {
    int i = obj_find(A32(0));
    movie *m = i >= 0 ? g_obj[i].m : NULL;
    if (!m || !m->plm) { RET(E_FAIL, 5); return; }
    if (m->state != STREAMSTATE_RUN) { RET(MS_E_NOTRUNNING, 5); return; }
    if (m->ended) { RET(MS_S_ENDOFSTREAM, 5); return; }
    double frame = 1.0 / (m->fps > 0.0 ? m->fps : 30.0);
    int dropped = 0;
#ifdef __vita__
    if (m->worker_active) {
        for (;;) {
            if (!m->has_held) {
                pthread_mutex_lock(&m->mu);
                while (m->ring_cnt == 0 && !m->worker_eof && !m->worker_stop) {
                    hle_block_begin();
                    pthread_cond_wait(&m->cv_cons, &m->mu);
                    hle_block_end();
                }
                if (m->ring_cnt == 0) {
                    pthread_mutex_unlock(&m->mu);
                    break; /* end of stream */
                }
                /* Swap buffers with m->held (zero memcpy!) so Core 1 can refill the slot immediately */
                movie_slot_t tmp = m->held;
                m->held = m->ring[m->ring_r];
                m->ring[m->ring_r] = tmp;
                m->ring_r = (m->ring_r + 1) % MOVIE_RING_N;
                m->ring_cnt--;
                m->has_held = 1;
                pthread_cond_signal(&m->cv_prod);
                pthread_mutex_unlock(&m->mu);
            }
            double due = m->held.frame.time, t = stream_time(m);
            /* Release 4 ms ahead of PTS so NEON blit + texture upload hit the 30 Hz VBlank cleanly */
            double target = due - 0.004;
            if (target > t) {
                double wait = target - t;
                if (wait > 0.012) wait = 0.012;
                hle_block_begin();
                usleep((useconds_t)(wait * 1e6));
                hle_block_end();
                continue;
            }
            if (t - due > frame * 1.5 && dropped < 4) {
                m->has_held = 0;
                dropped++;
                continue;
            }
            blit_frame(&m->held.frame, g_obj[i].surface, g_obj[i].rect);
            m->has_held = 0;
            m->frames_shown++;
            RET(S_OK, 5);
            return;
        }
        m->ended = 1;
        TRACE("[movie] end of stream after %u frames, %.2f s\n", m->frames_shown, stream_time(m));
        RET(MS_S_ENDOFSTREAM, 5);
        return;
    }
#endif
    for (;;) {
        if (!m->pending) m->pending = plm_decode_video(m->plm);
        if (!m->pending) break;                          /* the end */
        double due = m->pending->time, t = stream_time(m);
        if (due > t) {                                   /* not yet: wait, keeping the sound fed */
            double wait = due - t > 0.02 ? 0.02 : due - t;
            hle_block_begin();
            usleep((useconds_t)(wait * 1e6));
            hle_block_end();
            audio_fill(m);
            continue;
        }
        if (t - due > frame && dropped < 4) { m->pending = NULL, dropped++; continue; }
        blit_frame(m->pending, g_obj[i].surface, g_obj[i].rect);
        m->pending = NULL;
        m->frames_shown++;
        audio_fill(m);
        RET(S_OK, 5);
        return;
    }
    m->ended = 1;
    TRACE("[movie] end of stream after %u frames, %.2f s\n", m->frames_shown, stream_time(m));
    RET(MS_S_ENDOFSTREAM, 5);
}
static void smp_CompletionStatus(void) { RET(S_OK, 3); }
static void smp_GetSurface(void) {                       /* (this, &surface, &rect) */
    int i = obj_find(A32(0));
    if (i < 0) { RET(E_FAIL, 3); return; }
    if (A32(1)) MEM32(A32(1)) = g_obj[i].surface, addref(g_obj[i].surface);
    if (A32(2)) for (int k = 0; k < 4; k++) MEM32(A32(2) + 4u * (uint32_t)k) = (uint32_t)g_obj[i].rect[k];
    RET(S_OK, 3);
}
static void smp_SetRect(void) {
    int i = obj_find(A32(0));
    if (i >= 0 && A32(1)) for (int k = 0; k < 4; k++) g_obj[i].rect[k] = (int32_t)MEM32(A32(1) + 4u * (uint32_t)k);
    RET(S_OK, 2);
}
static const win32hle_shim k_sample[] = {
    { "re3ddss::QueryInterface", mms_QueryInterface }, { "re3ddss::AddRef", hle_com_AddRef },
    { "re3ddss::Release", smp_Release }, { "re3ddss::GetMediaStream", smp_GetMediaStream },
    { "re3ddss::GetSampleTimes", smp_GetSampleTimes }, { "re3ddss::SetSampleTimes", smp_SetSampleTimes },
    { "re3ddss::Update", smp_Update }, { "re3ddss::CompletionStatus", smp_CompletionStatus },
    { "re3ddss::GetSurface", smp_GetSurface }, { "re3ddss::SetRect", smp_SetRect },
    { NULL, NULL },
};

/* CoCreateInstance(CLSID_AMMultiMediaStream): a stream with its graph and video stream. */
static uint32_t create_mms(const uint8_t *iid, uint32_t *out) {
    (void)iid;
    movie *m = calloc(1, sizeof *m);
    if (!m) return E_FAIL;
#ifdef __vita__
    pthread_mutex_init(&m->mu, NULL);
    pthread_cond_init(&m->cv_prod, NULL);
    pthread_cond_init(&m->cv_cons, NULL);
#endif
    m->stream = -1, m->gain = 1.0f;
    m->mms = hle_com_new(g_vt_mms, 8);
    m->graph = hle_com_new(g_vt_graph, 8);
    m->vstream = hle_com_new(g_vt_vstream, 8);
    obj_add(m->mms, m, K_MMS), obj_add(m->graph, m, K_GRAPH), obj_add(m->vstream, m, K_VSTREAM);
    *out = m->mms;
    TRACE("[movie] stream %08X\n", m->mms);
    return S_OK;
}

void re3_movie_init(void) {
    static const uint8_t CLSID_AMMultiMediaStream[16] = { 0xE5, 0x7C, 0xC4, 0x49, 0xA4, 0x9B, 0xD0, 0x11,
                                                          0x82, 0x12, 0x00, 0xC0, 0x4F, 0xC3, 0x2C, 0x45 };
    g_trace = getenv("RE3_MOVIETRACE") != NULL;
    g_vt_mms = hle_com_vtable(k_mms);
    g_vt_graph = hle_com_vtable(k_graph);
    g_vt_vstream = hle_com_vtable(k_vstream);
    g_vt_sample = hle_com_vtable(k_sample);
    hle_com_register_class(CLSID_AMMultiMediaStream, create_mms);
}
