/* re3_shims.c - the Windows calls RE3 makes that pcrecomp's win32hle does not answer.
 *
 * MSACM: RE3 decodes its MS-ADPCM sounds through the Audio Compression Manager. It
 * enumerates drivers, keeps the one whose short name is "MS-ADPCM", asks for a 16-bit
 * PCM format, opens a stream and converts each sound in one call (0x409990). Only that
 * path is implemented: one driver, MS-ADPCM to 16-bit PCM.
 *
 * The rest are the options dialog (property sheet), COM start-up from GOG's dshow.dll
 * wrapper, and a GDI text call; they answer as "nothing done".
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#ifdef __vita__
#include <psp2/kernel/threadmgr.h>
#endif
#include "win32hle.h"

#define ACM_DRIVER_ID   0xACD00001u
#define ACM_DRIVER      0xACD00002u
#define MAX_STREAMS     64

typedef struct {
    int      used;
    uint16_t channels, block_align, samples_per_block, ncoef;
    int16_t  coef[32][2];
} acm_stream;

static acm_stream g_streams[MAX_STREAMS];

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v) { wr16(p, (uint16_t)v); wr16(p + 2, (uint16_t)(v >> 16)); }

/* acmDriverEnum(fnCallback, dwInstance, fdwEnum): one driver, MS-ADPCM. */
static void a_acmDriverEnum(void) {
    uint32_t cb = A32(0), inst = A32(1);
    uint32_t args[3] = { ACM_DRIVER_ID, inst, 1 /* ACMDRIVERDETAILS_SUPPORTF_CODEC */ };
    if (cb) hle_call_guest(cb, 3, args);
    RET(0, 3);
}

/* acmDriverDetailsA(hadid, padd, fdwDetails) */
static void a_acmDriverDetailsA(void) {
    uint8_t *d = APTR(1);
    if (!d) RET(11 /* MMSYSERR_INVALPARAM */, 3);
    uint32_t size = MEM32(A32(1));
    memset(d + 4, 0, size > 4 ? size - 4 : 0);
    memcpy(d + 4, "audc", 4);                       /* fccType */
    wr32(d + 0x18, 1);                              /* fdwSupport: codec */
    wr32(d + 0x1C, 1);                              /* cFormatTags */
    if (size >= 0x28 + 32) strcpy((char *)d + 0x28, "MS-ADPCM");
    if (size >= 0x48 + 128) strcpy((char *)d + 0x48, "Microsoft ADPCM CODEC");
    RET(0, 3);
}

/* acmDriverOpen(phad, hadid, fdwOpen) */
static void a_acmDriverOpen(void) {
    if (A32(0)) MEM32(A32(0)) = ACM_DRIVER;
    RET(0, 3);
}
static void a_acmDriverClose(void) { RET(0, 2); }

/* acmMetrics(hao, uMetric, pMetric) */
static void a_acmMetrics(void) {
    uint32_t metric = A32(1), out = A32(2);
    uint32_t v = 0;
    switch (metric) {
    case 0x32: v = 50; break;                       /* ACM_METRIC_MAX_SIZE_FORMAT: ADPCMWAVEFORMAT, 7 coefs */
    case 0x33: v = 0; break;
    default: fprintf(stderr, "[acm] acmMetrics %u\n", metric); v = 50; break;
    }
    if (out) MEM32(out) = v;
    RET(0, 3);
}

/* acmFormatSuggest(had, pwfxSrc, pwfxDst, cbwfxDst, fdwSuggest): 16-bit PCM of the source. */
static void a_acmFormatSuggest(void) {
    const uint8_t *s = APTR(1);
    uint8_t *d = APTR(2);
    if (!s || !d) RET(11, 5);
    uint16_t ch = rd16(s + 2);
    uint32_t rate = MEM32(A32(1) + 4);
    wr16(d, 1);                                     /* WAVE_FORMAT_PCM */
    wr16(d + 2, ch);
    wr32(d + 4, rate);
    wr32(d + 8, rate * ch * 2u);
    wr16(d + 12, (uint16_t)(ch * 2));
    wr16(d + 14, 16);
    if (A32(3) >= 18) wr16(d + 16, 0);
    RET(0, 5);
}

/* acmStreamOpen(phas, had, pwfxSrc, pwfxDst, pwfltr, dwCallback, dwInstance, fdwOpen) */
static void a_acmStreamOpen(void) {
    const uint8_t *s = APTR(2);
    if (!s || rd16(s) != 2) {
        fprintf(stderr, "[acm] acmStreamOpen: source format %u is not MS-ADPCM\n", s ? rd16(s) : 0);
        RET(512 /* ACMERR_NOTPOSSIBLE */, 8);
    }
    int i;
    for (i = 0; i < MAX_STREAMS && g_streams[i].used; i++) {}
    if (i == MAX_STREAMS) RET(4 /* MMSYSERR_ALLOCATED */, 8);
    acm_stream *st = &g_streams[i];
    memset(st, 0, sizeof *st);
    st->used = 1;
    st->channels = rd16(s + 2);
    st->block_align = rd16(s + 12);
    st->samples_per_block = rd16(s + 18);
    st->ncoef = rd16(s + 20);
    if (st->ncoef > 32) st->ncoef = 32;
    for (int k = 0; k < st->ncoef; k++) {
        st->coef[k][0] = (int16_t)rd16(s + 22 + 4 * k);
        st->coef[k][1] = (int16_t)rd16(s + 24 + 4 * k);
    }
    if (st->channels < 1 || st->channels > 2 || !st->block_align || !st->samples_per_block) {
        fprintf(stderr, "[acm] acmStreamOpen: odd ADPCM format ch %u align %u spb %u\n",
                st->channels, st->block_align, st->samples_per_block);
        st->used = 0;
        RET(512, 8);
    }
    if (A32(0)) MEM32(A32(0)) = 0xAC500000u + (uint32_t)i;
    RET(0, 8);
}

static acm_stream *stream_of(uint32_t has) {
    uint32_t i = has - 0xAC500000u;
    return i < MAX_STREAMS && g_streams[i].used ? &g_streams[i] : NULL;
}

static void a_acmStreamClose(void) {
    acm_stream *st = stream_of(A32(0));
    if (st) st->used = 0;
    RET(0, 2);
}

/* acmStreamSize(has, cbInput, pdwOutputBytes, fdwSize) */
static void a_acmStreamSize(void) {
    acm_stream *st = stream_of(A32(0));
    uint32_t in = A32(1), out = A32(2), flags = A32(3);
    if (!st || !out) RET(5 /* MMSYSERR_INVALHANDLE */, 4);
    uint32_t frame = 2u * st->channels;
    if ((flags & 0xF) == 0)                         /* ACM_STREAMSIZEF_SOURCE */
        MEM32(out) = (in / st->block_align) * st->samples_per_block * frame;
    else                                            /* ACM_STREAMSIZEF_DESTINATION */
        MEM32(out) = (in / (st->samples_per_block * frame)) * st->block_align;
    RET(0, 4);
}

/* ACMSTREAMHEADER: cbStruct, fdwStatus, dwUser, pbSrc, cbSrcLength, cbSrcLengthUsed,
 * dwSrcUser, pbDst, cbDstLength, cbDstLengthUsed, dwDstUser, reserved[10] */
#define H_STATUS  4
#define H_SRC     12
#define H_SRCLEN  16
#define H_SRCUSED 20
#define H_DST     28
#define H_DSTLEN  32
#define H_DSTUSED 36

static void a_acmStreamPrepareHeader(void) {
    uint32_t h = A32(1);
    if (h) MEM32(h + H_STATUS) |= 0x20000u;         /* ACMSTREAMHEADER_STATUSF_PREPARED */
    RET(0, 3);
}
static void a_acmStreamUnprepareHeader(void) {
    uint32_t h = A32(1);
    if (h) MEM32(h + H_STATUS) &= ~0x20000u;
    RET(0, 3);
}

static const int adapt[16] = { 230, 230, 230, 230, 307, 409, 512, 614, 768, 614, 512, 409, 307, 230, 230, 230 };

static inline int16_t clamp16(int v) {
#if defined(__ARM_ARCH) && __ARM_ARCH >= 7
    int r;
    __asm__("ssat %0, #16, %1" : "=r"(r) : "r"(v));
    return (int16_t)r;
#else
    if (v < -32768) return -32768;
    if (v >  32767) return  32767;
    return (int16_t)v;
#endif
}

/* Fast specialized MS-ADPCM block decoder (zero % ch division, writes directly to out). */
static int decode_block(const acm_stream *st, const uint8_t *in, int16_t *out) {
    int ch = st->channels, n = st->samples_per_block;
    const uint8_t *p = in;
    const uint8_t *end = in + st->block_align;

    if (__builtin_expect(ch == 1, 1)) {
        int k = *p++; if (k >= st->ncoef) k = 0;
        int c1 = st->coef[k][0], c2 = st->coef[k][1];
        int delta = (int16_t)rd16(p); p += 2;
        int s1    = (int16_t)rd16(p); p += 2;
        int s2    = (int16_t)rd16(p); p += 2;
        out[0] = (int16_t)s2;
        out[1] = (int16_t)s1;
        int written = 2;
        while (written + 2 <= n && p < end) {
            int b = *p++;
            int nib0 = b >> 4;
            int sn0 = (nib0 ^ 8) - 8;
            int v0 = clamp16(((s1 * c1 + s2 * c2) >> 8) + sn0 * delta);
            s2 = s1; s1 = v0;
            delta = (delta * adapt[nib0]) >> 8;
            if (delta < 16) delta = 16;
            out[written] = (int16_t)v0;

            int nib1 = b & 15;
            int sn1 = (nib1 ^ 8) - 8;
            int v1 = clamp16(((s1 * c1 + s2 * c2) >> 8) + sn1 * delta);
            s2 = s1; s1 = v1;
            delta = (delta * adapt[nib1]) >> 8;
            if (delta < 16) delta = 16;
            out[written + 1] = (int16_t)v1;
            written += 2;
        }
        if (written < n && p < end) {
            int nib0 = (*p++) >> 4;
            int sn0 = (nib0 ^ 8) - 8;
            out[written++] = clamp16(((s1 * c1 + s2 * c2) >> 8) + sn0 * delta);
        }
        return written;
    }

    if (ch == 2) {
        int k0 = *p++; if (k0 >= st->ncoef) k0 = 0;
        int k1 = *p++; if (k1 >= st->ncoef) k1 = 0;
        int c10 = st->coef[k0][0], c20 = st->coef[k0][1];
        int c11 = st->coef[k1][0], c21 = st->coef[k1][1];
        int d0  = (int16_t)rd16(p); p += 2;
        int d1  = (int16_t)rd16(p); p += 2;
        int s10 = (int16_t)rd16(p); p += 2;
        int s11 = (int16_t)rd16(p); p += 2;
        int s20 = (int16_t)rd16(p); p += 2;
        int s21 = (int16_t)rd16(p); p += 2;
        out[0] = (int16_t)s20; out[1] = (int16_t)s21;
        out[2] = (int16_t)s10; out[3] = (int16_t)s11;
        int written = 4, total = n * 2;
        while (written + 2 <= total && p < end) {
            int b = *p++;
            int nib0 = b >> 4;
            int sn0 = (nib0 ^ 8) - 8;
            int v0 = clamp16(((s10 * c10 + s20 * c20) >> 8) + sn0 * d0);
            s20 = s10; s10 = v0;
            d0 = (d0 * adapt[nib0]) >> 8;
            if (d0 < 16) d0 = 16;
            out[written] = (int16_t)v0;

            int nib1 = b & 15;
            int sn1 = (nib1 ^ 8) - 8;
            int v1 = clamp16(((s11 * c11 + s21 * c21) >> 8) + sn1 * d1);
            s21 = s11; s11 = v1;
            d1 = (d1 * adapt[nib1]) >> 8;
            if (d1 < 16) d1 = 16;
            out[written + 1] = (int16_t)v1;
            written += 2;
        }
        return written >> 1;
    }

    int c1[2], c2[2], delta[2], s1[2], s2[2];
    for (int c = 0; c < ch; c++) { int k = *p++; if (k >= st->ncoef) k = 0; c1[c] = st->coef[k][0]; c2[c] = st->coef[k][1]; }
    for (int c = 0; c < ch; c++) { delta[c] = (int16_t)rd16(p); p += 2; }
    for (int c = 0; c < ch; c++) { s1[c] = (int16_t)rd16(p); p += 2; }
    for (int c = 0; c < ch; c++) { s2[c] = (int16_t)rd16(p); p += 2; }
    for (int c = 0; c < ch; c++) out[c] = (int16_t)s2[c];
    for (int c = 0; c < ch; c++) out[ch + c] = (int16_t)s1[c];
    int written = 2 * ch, total = n * ch, c = 0;
    while (written < total && p < end) {
        int b = *p++;
        for (int half = 0; half < 2 && written < total; half++) {
            int nib = half == 0 ? b >> 4 : b & 15;
            int snib = (nib ^ 8) - 8;
            int pred = ((s1[c] * c1[c]) + (s2[c] * c2[c])) >> 8;
            int16_t v = clamp16(pred + snib * delta[c]);
            s2[c] = s1[c];
            s1[c] = v;
            delta[c] = (delta[c] * adapt[nib]) >> 8;
            if (delta[c] < 16) delta[c] = 16;
            out[written++] = v;
            if (++c == ch) c = 0;
        }
    }
    return written / ch;
}

/* ---- Persistent Core-1 MS-ADPCM parallel worker + 12-slot LRU audio cache ---- */
#define ACM_LRU_SLOTS 12
#define ACM_LRU_MAX_ONE (2u * 1024u * 1024u)
typedef struct {
    uint64_t hash;
    uint32_t srclen, used_in, used_out;
    uint16_t channels, block_align, samples_per_block;
    uint8_t  head[32], tail[32];
    uint32_t last_used;
    uint8_t *pcm;
    size_t   cap;
} acm_lru_t;

static acm_lru_t g_acm_lru[ACM_LRU_SLOTS];
static uint32_t g_acm_tick;

static uint64_t acm_fast_hash(const uint8_t *buf, uint32_t len, uint16_t ch, uint16_t ba, uint16_t spb) {
    uint64_t h = 14695981039346656037ull;
    h = (h ^ (uint64_t)len) * 1099511628211ull;
    h = (h ^ (((uint64_t)ch << 32) | ((uint64_t)ba << 16) | spb)) * 1099511628211ull;
    uint32_t n0 = len < 256u ? len : 256u;
    for (uint32_t i = 0; i < n0; i++) h = (h ^ buf[i]) * 1099511628211ull;
    if (len > 512u) {
        uint32_t mid = (len >> 1) - 128u;
        for (uint32_t i = 0; i < 256u; i++) h = (h ^ buf[mid + i]) * 1099511628211ull;
    }
    if (len > 256u) {
        uint32_t tail = len - 256u;
        for (uint32_t i = 0; i < 256u; i++) h = (h ^ buf[tail + i]) * 1099511628211ull;
    }
    return h;
}

typedef struct {
    pthread_mutex_t mu;
    pthread_cond_t  cv_go, cv_done;
    int started, busy;
    const acm_stream *st;
    const uint8_t *in;
    uint8_t *out;
    uint32_t nblocks, block_out;
    int aligned;
} acm_worker_t;

static acm_worker_t g_acm_w = {
    PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, PTHREAD_COND_INITIALIZER,
    0, 0, NULL, NULL, NULL, 0, 0, 0
};

static void acm_decode_range(const acm_stream *st, const uint8_t *in, uint8_t *out,
                             uint32_t nblocks, uint32_t block_out, int aligned) {
    uint32_t ba = st->block_align;
    if (aligned) {
        for (uint32_t b = 0; b < nblocks; b++) {
            decode_block(st, in + (size_t)b * ba, (int16_t *)(void *)(out + (size_t)b * block_out));
        }
    } else {
        int16_t *tmp = (int16_t *)malloc(block_out);
        if (!tmp) return;
        for (uint32_t b = 0; b < nblocks; b++) {
            decode_block(st, in + (size_t)b * ba, tmp);
            memcpy(out + (size_t)b * block_out, tmp, block_out);
        }
        free(tmp);
    }
}

static void *acm_worker_main(void *arg) {
    (void)arg;
#ifdef __vita__
    /* Pin strictly to Core 1 (never Core 2 which vitaGL uses for GPU commands!) */
    sceKernelChangeThreadCpuAffinityMask(0, SCE_KERNEL_CPU_MASK_USER_1);
#endif
    pthread_mutex_lock(&g_acm_w.mu);
    for (;;) {
        while (!g_acm_w.busy) pthread_cond_wait(&g_acm_w.cv_go, &g_acm_w.mu);
        const acm_stream *st = g_acm_w.st;
        const uint8_t *in    = g_acm_w.in;
        uint8_t *out         = g_acm_w.out;
        uint32_t nblocks     = g_acm_w.nblocks;
        uint32_t block_out   = g_acm_w.block_out;
        int aligned          = g_acm_w.aligned;
        pthread_mutex_unlock(&g_acm_w.mu);

        acm_decode_range(st, in, out, nblocks, block_out, aligned);

        pthread_mutex_lock(&g_acm_w.mu);
        g_acm_w.busy = 0;
        pthread_cond_signal(&g_acm_w.cv_done);
    }
    return NULL;
}

static void acm_worker_ensure(void) {
    if (g_acm_w.started) return;
    pthread_t th;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 64u * 1024u);
    if (pthread_create(&th, &attr, acm_worker_main, NULL) == 0) {
        pthread_detach(th);
        g_acm_w.started = 1;
    }
    pthread_attr_destroy(&attr);
}

/* acmStreamConvert(has, pash, fdwConvert) */
static void a_acmStreamConvert(void) {
    acm_stream *st = stream_of(A32(0));
    uint32_t h = A32(1);
    if (!st || !h) RET(5, 3);
    uint32_t src = MEM32(h + H_SRC), srclen = MEM32(h + H_SRCLEN);
    uint32_t dst = MEM32(h + H_DST), dstlen = MEM32(h + H_DSTLEN);
    uint32_t frame = 2u * st->channels, block_out = st->samples_per_block * frame;
    const uint8_t *in_base = (const uint8_t *)hle_ptr(src);
    uint8_t *out_base = (uint8_t *)hle_ptr(dst);
    if (!in_base || !out_base) RET(11, 3); /* MMSYSERR_INVALPARAM */

    uint32_t nblocks_in  = st->block_align ? (srclen / st->block_align) : 0u;
    uint32_t nblocks_out = block_out ? (dstlen / block_out) : 0u;
    uint32_t nblocks     = (nblocks_in < nblocks_out) ? nblocks_in : nblocks_out;
    uint32_t used_in     = nblocks * st->block_align;
    uint32_t used_out    = nblocks * block_out;

    /* 1. Check 12-slot LRU cache for revisited room BGM/SFX (instant memcpy!) */
    int cacheable = (used_in >= 64u && used_out > 0u && used_out <= ACM_LRU_MAX_ONE);
    uint64_t hash = 0;
    acm_lru_t *victim = &g_acm_lru[0];
    if (cacheable) {
        hash = acm_fast_hash(in_base, used_in, st->channels, st->block_align, st->samples_per_block);
        for (int i = 0; i < ACM_LRU_SLOTS; i++) {
            acm_lru_t *e = &g_acm_lru[i];
            if (e->pcm && e->hash == hash && e->srclen == used_in && e->used_out == used_out &&
                e->channels == st->channels && e->block_align == st->block_align &&
                e->samples_per_block == st->samples_per_block &&
                memcmp(e->head, in_base, 32) == 0 && memcmp(e->tail, in_base + used_in - 32u, 32) == 0) {
                e->last_used = ++g_acm_tick;
                memcpy(out_base, e->pcm, used_out);
                MEM32(h + H_SRCUSED) = e->used_in;
                MEM32(h + H_DSTUSED) = e->used_out;
                MEM32(h + H_STATUS) |= 0x10000u;
                RET(0, 3);
            }
            if (!e->pcm || (victim->pcm && e->last_used < victim->last_used)) victim = e;
        }
    }

    /* 2. Cache miss: decode in parallel across Core 0 + Core 1 for large room audio */
    int aligned = (((uintptr_t)out_base & 1u) == 0);
    if (nblocks >= 16u) {
        acm_worker_ensure();
        if (g_acm_w.started) {
            uint32_t mid = nblocks >> 1;
            pthread_mutex_lock(&g_acm_w.mu);
            g_acm_w.st        = st;
            g_acm_w.in        = in_base + (size_t)mid * st->block_align;
            g_acm_w.out       = out_base + (size_t)mid * block_out;
            g_acm_w.nblocks   = nblocks - mid;
            g_acm_w.block_out = block_out;
            g_acm_w.aligned   = aligned;
            g_acm_w.busy      = 1;
            pthread_cond_signal(&g_acm_w.cv_go);
            pthread_mutex_unlock(&g_acm_w.mu);

            acm_decode_range(st, in_base, out_base, mid, block_out, aligned);

            pthread_mutex_lock(&g_acm_w.mu);
            while (g_acm_w.busy) pthread_cond_wait(&g_acm_w.cv_done, &g_acm_w.mu);
            pthread_mutex_unlock(&g_acm_w.mu);
        } else {
            acm_decode_range(st, in_base, out_base, nblocks, block_out, aligned);
        }
    } else if (nblocks > 0u) {
        acm_decode_range(st, in_base, out_base, nblocks, block_out, aligned);
    }

    /* 3. Store in LRU cache for instant revisits */
    if (cacheable) {
        if (used_out > victim->cap) {
            uint8_t *nb = (uint8_t *)realloc(victim->pcm, used_out);
            if (nb) { victim->pcm = nb; victim->cap = used_out; }
        }
        if (victim->pcm && victim->cap >= used_out) {
            memcpy(victim->pcm, out_base, used_out);
            victim->hash = hash;
            victim->srclen = used_in;
            victim->used_in = used_in;
            victim->used_out = used_out;
            victim->channels = st->channels;
            victim->block_align = st->block_align;
            victim->samples_per_block = st->samples_per_block;
            memcpy(victim->head, in_base, 32);
            memcpy(victim->tail, in_base + used_in - 32u, 32);
            victim->last_used = ++g_acm_tick;
        }
    }

    MEM32(h + H_SRCUSED) = used_in;
    MEM32(h + H_DSTUSED) = used_out;
    MEM32(h + H_STATUS) |= 0x10000u;                /* ACMSTREAMHEADER_STATUSF_DONE */
    RET(0, 3);
}

/* ---- the rest: nothing to do on this host ---- */
static void s_CoInitializeEx(void)            { RET(0, 2); }             /* S_OK */
static void s_CheckRadioButton(void)          { RET(1, 4); }
static void s_TrackPopupMenuEx(void)          { RET(0, 6); }
static void s_CreatePropertySheetPageA(void)  { RET(0, 1); }             /* NULL: no options dialog */
static void s_PropertySheetA(void)            { RET(0xFFFFFFFFu, 1); }
static void s_ExtTextOutA(void)               { RET(1, 8); }

const win32hle_shim re3_shims[] = {
    { "acmDriverEnum", a_acmDriverEnum },
    { "acmDriverDetailsA", a_acmDriverDetailsA },
    { "acmDriverOpen", a_acmDriverOpen },
    { "acmDriverClose", a_acmDriverClose },
    { "acmMetrics", a_acmMetrics },
    { "acmFormatSuggest", a_acmFormatSuggest },
    { "acmStreamOpen", a_acmStreamOpen },
    { "acmStreamClose", a_acmStreamClose },
    { "acmStreamSize", a_acmStreamSize },
    { "acmStreamPrepareHeader", a_acmStreamPrepareHeader },
    { "acmStreamUnprepareHeader", a_acmStreamUnprepareHeader },
    { "acmStreamConvert", a_acmStreamConvert },
    { "CoInitializeEx", s_CoInitializeEx },
    { "CheckRadioButton", s_CheckRadioButton },
    { "TrackPopupMenuEx", s_TrackPopupMenuEx },
    { "CreatePropertySheetPageA", s_CreatePropertySheetPageA },
    { "PropertySheetA", s_PropertySheetA },
    { "ExtTextOutA", s_ExtTextOutA },
    { NULL, NULL },
};

/* ---- diagnostics (RE3_SLEEPTRACE=1 in re3.env): who keeps calling Sleep ----
 * Registered ahead of win32hle's own Sleep; logs the caller and the code
 * addresses on the guest stack (a rough call chain) for the first calls and then
 * every 500th, then sleeps the way win32hle does. */
#include <pthread.h>
#include <unistd.h>
#include <sched.h>
#ifdef __vita__
#include <psp2/kernel/threadmgr.h>
#define RE3_GETTID() ((int)sceKernelGetThreadId())
#else
#define RE3_GETTID() ((int)gettid())
#endif
static void d_Sleep(void) {
    static int n;
    uint32_t ms = A32(0);
    int k = __sync_fetch_and_add(&n, 1);
    if (k < 40 || k % 500 == 0) {
        char chain[256]; int len = 0, found = 0;
        for (uint32_t a = g_esp; a < g_esp + 0x800 && found < 10; a += 4) {
            uint32_t v = MEM32(a);
            if (v > 0x401000u && v < 0x50947Au) {
                len += snprintf(chain + len, sizeof chain - (size_t)len, " %06X", v);
                found++;
            }
        }
        fprintf(stderr, "[sleep] #%d tid %d ms %u in %06X <-%s\n", k, RE3_GETTID(), ms, g_cur_func, chain);
    }
    hle_block_begin();
    if (ms) usleep(ms * 1000u); else sched_yield();
    hle_block_end();
    RETV(1);
}
const win32hle_shim re3_diag_shims[] = {
    { "Sleep", d_Sleep },
    { NULL, NULL },
};

/* ---- registered ahead of win32hle's own (the first registered name wins) ----
 * LeaveCriticalSection as Windows does it: whoever calls it releases one level,
 * owner or not. RE3's task switcher (0x413540 -> 0x413670) enters lock 0x534998
 * on the thread that makes a task and leaves it on the task's new thread;
 * win32hle ignores a leave from a non-owner, so the next task deadlocks. */
static void e_LeaveCriticalSection(void) {
    uint32_t cs = A32(0);
    if (cs && MEM32(cs + 8)) {                       /* RecursionCount */
        MEM32(cs + 4)--;                             /* LockCount */
        if (--MEM32(cs + 8) == 0) MEM32(cs + 12) = 0;   /* OwningThread */
    }
    RETV(1);
}
/* IDirect3DDevice3::EnumTextureFormats(this, callback, ctx), with RGB 555.
 * RE3 makes its PS1-VRAM textures ARGB 1555 but converts PS1 colours with the
 * first opaque 16-bit format it is offered (the last of its five searches).
 * win32hle offers only RGB 565 there, so every texel got red and green shifted
 * one bit too far. Cards of the time listed RGB 555; offering it first makes
 * the two agree. */
static void e_EnumTextureFormats(void) {
    static const uint32_t f[][6] = {
        { 0x40, 16, 0x7C00, 0x03E0, 0x001F, 0 },           /* RGB 555 */
        { 0x41, 16, 0x7C00, 0x03E0, 0x001F, 0x8000 },      /* ARGB 1555 */
        { 0x40, 16, 0xF800, 0x07E0, 0x001F, 0 },           /* RGB 565 */
        { 0x41, 16, 0x0F00, 0x00F0, 0x000F, 0xF000 },      /* ARGB 4444 */
        { 0x41, 32, 0xFF0000, 0xFF00, 0xFF, 0xFF000000u }, /* ARGB 8888 */
    };
    int nf = (int)(sizeof f / sizeof f[0]);
    uint32_t cb = A32(1), ctx = A32(2);
    uint32_t mark = hle_scratch_mark(), pf = hle_scratch(32);
    for (int i = 0; i < nf; i++) {
        MEM32(pf) = 32, MEM32(pf + 4) = f[i][0], MEM32(pf + 8) = 0, MEM32(pf + 12) = f[i][1];
        MEM32(pf + 16) = f[i][2], MEM32(pf + 20) = f[i][3], MEM32(pf + 24) = f[i][4], MEM32(pf + 28) = f[i][5];
        uint32_t a[2] = { pf, A32(2) };
        uint32_t r = hle_call_guest(A32(1), 2, a);
        fprintf(stderr, "[re3] texture format cb %06X ctx %08X: %d bpp r%04X g%04X b%04X a%04X -> %u\n",
                cb, ctx, (int)f[i][1], f[i][2], f[i][3], f[i][4], f[i][5], r);
        if (!r) break;
    }
    hle_scratch_release(mark);
    RET(0, 3);
}
const win32hle_shim re3_early_shims[] = {
    { "LeaveCriticalSection", e_LeaveCriticalSection },
    { "IDirect3DDevice3::EnumTextureFormats", e_EnumTextureFormats },
    { NULL, NULL },
};
