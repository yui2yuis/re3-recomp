/* vita_fastgte.c - Bit-exact native C implementations of Bio3_PC.exe's hottest
 * pure-math routines, linked via -Wl,--wrap=sub_XXXXXXXX.
 *
 * Identified directly by the 500 Hz PS Vita hardware sampler in re3.log:
 *
 * 3D multi-enemy gameplay (~63-75% of every 3D frame):
 *   - sub_0041B140 (20-25%): PS1 GTE NCCT (3-vertex lighting)
 *   - sub_00419050 ( 9-17%): PS1 GTE RTPT (3-vertex transform & projection)
 *   - sub_0041AB50 ( 6- 8%): PS1 GTE NCCS (single-vertex lighting)
 *   - sub_00419E90 ( 3- 5%): PS1 GTE MVMVA(RT, IR)
 *   - sub_004F0550 ( 7-10%): MSVC CRT __allmul (64-bit multiply)
 *   - sub_004F0520 ( 5- 8%): MSVC CRT __allshr (64-bit arithmetic right shift)
 *
 * Room / camera transition JPEG decompression (~55-65% of every transition stall):
 *   - sub_004EFBDC (24-31%): MSVC CRT __ftol (x87 st0 -> int64 truncate + pop)
 *   - sub_005064D0 (19-24%): IJG libjpeg 6b jpeg_idct_float (8x8 AAN IDCT)
 *   - sub_00502FE0 ( 6- 7%): IJG libjpeg 6b ycc_rgb_convert
 */
#include <arm_neon.h>
#include <pthread.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <turbojpeg.h>
#include "recomp_types.h"
#include "ddraw_int.h"

static inline uint8_t *gptr(uint32_t va) {
    return (uint8_t *)((uintptr_t)va + (uintptr_t)g_mem_base);
}

static inline uint32_t rd32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static inline int32_t rds32(const uint8_t *p) {
    int32_t v;
    memcpy(&v, p, 4);
    return v;
}

static inline int16_t rds16(const uint8_t *p) {
    int16_t v;
    memcpy(&v, p, 2);
    return v;
}

static inline uint16_t rdu16(const uint8_t *p) {
    uint16_t v;
    memcpy(&v, p, 2);
    return v;
}

static inline void wr32(uint8_t *p, uint32_t v) {
    memcpy(p, &v, 4);
}

static inline void wrs32(uint8_t *p, int32_t v) {
    memcpy(p, &v, 4);
}

static inline void wr16(uint8_t *p, uint16_t v) {
    memcpy(p, &v, 2);
}

static inline void wrs16(uint8_t *p, int16_t v) {
    memcpy(p, &v, 2);
}

/* ---- MSVC CRT __allshr (0x004F0520): int64_t (edx:eax) >> cl ---- */
void __wrap_sub_004F0520(void) {
    uint8_t cl = (uint8_t)(g_ecx & 0xFFu);
    int64_t v = ((int64_t)(int32_t)g_edx << 32) | (uint64_t)g_eax;
    if (cl >= 64u) {
        v = (v < 0) ? -1LL : 0LL;
    } else {
        if (cl >= 32u) g_ecx = (g_ecx & 0xFFFFFF00u) | (uint32_t)(cl & 0x1Fu);
        v >>= cl;
    }
    g_eax = (uint32_t)v;
    g_edx = (uint32_t)((uint64_t)v >> 32);
    g_esp += 4u;
}


/* ---- MSVC CRT __allmul (0x004F0550): stdcall int64_t a * int64_t b (ret 0x10) ---- */
void __wrap_sub_004F0550(void) {
    const uint8_t *sp = gptr(g_esp);
    uint64_t a = (uint64_t)rd32(sp + 4)  | ((uint64_t)rd32(sp + 8)  << 32);
    uint64_t b = (uint64_t)rd32(sp + 12) | ((uint64_t)rd32(sp + 16) << 32);
    uint64_t r = a * b;
    g_eax = (uint32_t)r;
    g_edx = (uint32_t)(r >> 32);
    g_esp += 20u;
}

/* ---- MSVC CRT __ftol (0x004EFBDC): (int64_t)trunc(st0) + pop ---- */
void __wrap_sub_004EFBDC(void) {
#ifdef RECOMP_X87_RING
    double v0 = g_stp[0];
    int64_t sh = g_sti64p[0];
    (void)fp_pop_ring();
#else
    double v0 = g_st[0];
    int64_t sh = g_st_i64[0];
    (void)fp_pop_impl(g_st, &g_fp_top);
#endif
    int64_t q = (v0 == (double)sh) ? sh : (int64_t)v0;
    g_eax = (uint32_t)q;
    g_edx = (uint32_t)((uint64_t)q >> 32);
    g_esp += 4u;
}


/* ---- PS1 GTE helpers ---- */
static inline void gte_mat3_vec3(const uint8_t *mat, const int16_t v[3], int32_t out[3]) {
    int64_t v0 = v[0], v1 = v[1], v2 = v[2];
    out[0] = (int32_t)((rds16(mat +  0) * v0 + rds16(mat +  2) * v1 + rds16(mat +  4) * v2) >> 12);
    out[1] = (int32_t)((rds16(mat +  6) * v0 + rds16(mat +  8) * v1 + rds16(mat + 10) * v2) >> 12);
    out[2] = (int32_t)((rds16(mat + 12) * v0 + rds16(mat + 14) * v1 + rds16(mat + 16) * v2) >> 12);
}

static inline int16_t clamp_s16(int32_t v) {
    if (v < -32768) return -32768;
    if (v >  32767) return  32767;
    return (int16_t)v;
}

static inline int16_t clamp_s16_flag(int32_t v, uint32_t *flag, uint32_t bit) {
    if (v < -32768) { *flag |= bit; return -32768; }
    if (v >  32767) { *flag |= bit; return  32767; }
    *flag &= ~bit;
    return (int16_t)v;
}

static inline int16_t clamp_pos15(int32_t v) {
    if (v < 0) return 0;
    if (v > 0x7FFF) return 0x7FFF;
    return (int16_t)v;
}

static inline int16_t clamp_pos15_flag(int32_t v, uint32_t *flag, uint32_t bit) {
    if (v < 0)      { *flag |= bit; return 0; }
    if (v > 0x7FFF) { *flag |= bit; return 0x7FFF; }
    *flag &= ~bit;
    return (int16_t)v;
}

static inline uint8_t clamp_u8_plain(int32_t v) {
    if (v < 0) return 0;
    if (v > 255) return 255;
    return (uint8_t)v;
}

static inline uint8_t clamp_u8_flag(int32_t v, uint32_t *flag, uint32_t bit) {
    if (v < 0)   { *flag |= bit; return 0; }
    if (v > 255) { *flag |= bit; return 255; }
    *flag &= ~bit;
    return (uint8_t)v;
}

static inline int16_t clamp_1024(int32_t v) {
    if (v < -1024) return -1024;
    if (v >  1023) return  1023;
    return (int16_t)v;
}

static inline int16_t clamp_1024_flag(int32_t v, uint32_t *flag, uint32_t bit) {
    if (v < -1024) { *flag |= bit; return -1024; }
    if (v >  1023) { *flag |= bit; return  1023; }
    *flag &= ~bit;
    return (int16_t)v;
}

/* ---- PS1 GTE core inline helpers (shared by GTE methods, vtable thunks, and model renderer) ---- */
static inline void gte_rtpt_core(uint8_t *g) {
    const uint8_t *rt = g + 0x10;
    int64_t r00 = rds16(rt +  0), r01 = rds16(rt +  2), r02 = rds16(rt +  4);
    int64_t r10 = rds16(rt +  6), r11 = rds16(rt +  8), r12 = rds16(rt + 10);
    int64_t r20 = rds16(rt + 12), r21 = rds16(rt + 14), r22 = rds16(rt + 16);
    int32_t trx = rds32(g + 0x24);
    int32_t try_ = rds32(g + 0x28);
    int32_t trz = rds32(g + 0x2C);
    int32_t ofx = rds32(g + 0x70);
    int32_t ofy = rds32(g + 0x74);
    int32_t h   = (int32_t)rdu16(g + 0x78);

    /* Shift SZ3 -> SZ0 */
    wr16(g + 0xBC, rdu16(g + 0xC2));

    /* Vertices 0 and 1 (no FLAG updates; MAC1..3 / IR1..3 overwritten by vertex 2) */
    for (int i = 0; i < 2; i++) {
        const uint8_t *vp = g + 0x88 + 8 * i;
        int64_t vx = rds16(vp), vy = rds16(vp + 2), vz = rds16(vp + 4);
        int32_t m0 = (int32_t)((r00 * vx + r01 * vy + r02 * vz) >> 12) + trx;
        int32_t m1 = (int32_t)((r10 * vx + r11 * vy + r12 * vz) >> 12) + try_;
        int32_t m2 = (int32_t)((r20 * vx + r21 * vy + r22 * vz) >> 12) + trz;

        int32_t ir1 = clamp_s16(m0);
        int32_t ir2 = clamp_s16(m1);

        int32_t sz = m2 < 0 ? 0 : (m2 > 0xFFFF ? 0xFFFF : m2);
        wr16(g + 0xBE + 2 * i, (uint16_t)sz);
        int32_t div = sz ? sz : 1;

        /* Match original sub_00419050 exact truncating integer division */
        int16_t sx = clamp_1024((int32_t)((int64_t)ir1 * (int64_t)h / (int64_t)div) + ofx);
        int16_t sy = clamp_1024((int32_t)((int64_t)ir2 * (int64_t)h / (int64_t)div) + ofy);
        wrs16(g + 0xB0 + 4 * i, sx);
        wrs16(g + 0xB2 + 4 * i, sy);
    }

    /* Vertex 2 (updates MAC1..3, IR1..3, FLAG at g + 0x84, and depth cueing IR0/MAC0) */
    {
        const uint8_t *vp = g + 0x98;
        int64_t vx = rds16(vp), vy = rds16(vp + 2), vz = rds16(vp + 4);
        int32_t m0 = (int32_t)((r00 * vx + r01 * vy + r02 * vz) >> 12) + trx;
        int32_t m1 = (int32_t)((r10 * vx + r11 * vy + r12 * vz) >> 12) + try_;
        int32_t m2 = (int32_t)((r20 * vx + r21 * vy + r22 * vz) >> 12) + trz;
        wrs32(g + 0xD4, m0);
        wrs32(g + 0xD8, m1);
        wrs32(g + 0xDC, m2);

        uint32_t flag = rd32(g + 0x84);
        int16_t ir1 = clamp_s16_flag(m0, &flag, 0x01000000u);
        int16_t ir2 = clamp_s16_flag(m1, &flag, 0x00800000u);
        int16_t ir3 = clamp_s16_flag(m2, &flag, 0x00400000u);
        wrs16(g + 0xA8, ir1);
        wrs16(g + 0xAA, ir2);
        wrs16(g + 0xAC, ir3);

        int32_t sz;
        if (m2 < 0)          { flag |= 0x40000u; sz = 0; }
        else if (m2 > 0xFFFF){ flag |= 0x40000u; sz = 0xFFFF; }
        else                 { flag &= ~0x40000u; sz = m2; }
        wr16(g + 0xC2, (uint16_t)sz);
        int32_t div = sz ? sz : 1;

        int16_t sx = clamp_1024_flag((int32_t)((int64_t)ir1 * (int64_t)h / (int64_t)div) + ofx, &flag, 0x4000u);
        int16_t sy = clamp_1024_flag((int32_t)((int64_t)ir2 * (int64_t)h / (int64_t)div) + ofy, &flag, 0x2000u);
        wrs16(g + 0xB8, sx);
        wrs16(g + 0xBA, sy);

        int32_t dqa = (int32_t)rds16(g + 0x7A);
        uint16_t dqb = rdu16(g + 0x7C);
        uint32_t mac0 = (uint32_t)(uint16_t)((uint32_t)(int32_t)((int64_t)dqa * (int64_t)h / (int64_t)div) + (uint32_t)dqb);
        wr32(g + 0xD0, mac0);
        if (mac0 > 0xFFFu) {
            flag |= 0x1000u;
            wr16(g + 0xA6, 0x0FFFu);
        } else {
            flag &= ~0x1000u;
            wr16(g + 0xA6, (uint16_t)mac0);
        }
        wr32(g + 0x84, flag);
    }
}

static inline void gte_mvmva_core(uint8_t *g) {
    int16_t ir[3] = { rds16(g + 0xA8), rds16(g + 0xAA), rds16(g + 0xAC) };
    int32_t mac[3];
    gte_mat3_vec3(g + 0x10, ir, mac);
    wrs32(g + 0xD4, mac[0]);
    wrs32(g + 0xD8, mac[1]);
    wrs32(g + 0xDC, mac[2]);

    uint32_t flag = rd32(g + 0x84);
    wrs16(g + 0xA8, clamp_s16_flag(mac[0], &flag, 0x01000000u));
    wrs16(g + 0xAA, clamp_s16_flag(mac[1], &flag, 0x00800000u));
    wrs16(g + 0xAC, clamp_s16_flag(mac[2], &flag, 0x00400000u));
    wr32(g + 0x84, flag);
}

static inline void gte_nccs_core(uint8_t *g) {
    const uint8_t *lmat = g + 0x30;
    const uint8_t *cmat = g + 0x50;
    int32_t bkr = rds32(g + 0x44);
    int32_t bkg = rds32(g + 0x48);
    int32_t bkb = rds32(g + 0x4C);
    int32_t rgbr = (int32_t)g[0xA0];
    int32_t rgbg = (int32_t)g[0xA1];
    int32_t rgbb = (int32_t)g[0xA2];

    int16_t v[3] = { rds16(g + 0x88), rds16(g + 0x8A), rds16(g + 0x8C) };
    int32_t t[3];
    gte_mat3_vec3(lmat, v, t);
    int16_t l[3] = { clamp_pos15(t[0]), clamp_pos15(t[1]), clamp_pos15(t[2]) };

    int32_t c[3];
    gte_mat3_vec3(cmat, l, c);
    int32_t cr = (int32_t)(uint16_t)clamp_pos15(c[0] + bkr);
    int32_t cg = (int32_t)(uint16_t)clamp_pos15(c[1] + bkg);
    int32_t cb = (int32_t)(uint16_t)clamp_pos15(c[2] + bkb);

    int32_t m0 = (rgbr * cr) >> 12;
    int32_t m1 = (rgbg * cg) >> 12;
    int32_t m2 = (rgbb * cb) >> 12;
    wrs32(g + 0xD4, m0);
    wrs32(g + 0xD8, m1);
    wrs32(g + 0xDC, m2);

    uint32_t flag = rd32(g + 0x84);
    wrs16(g + 0xA8, clamp_pos15_flag(m0, &flag, 0x01000000u));
    wrs16(g + 0xAA, clamp_pos15_flag(m1, &flag, 0x00800000u));
    wrs16(g + 0xAC, clamp_pos15_flag(m2, &flag, 0x00400000u));

    /* Shift RGB FIFO */
    wr32(g + 0xC4, rd32(g + 0xC8));
    wr32(g + 0xC8, rd32(g + 0xCC));
    g[0xCF] = g[0xA3];
    g[0xCC] = clamp_u8_flag(m0, &flag, 0x00200000u);
    g[0xCD] = clamp_u8_flag(m1, &flag, 0x00100000u);
    g[0xCE] = clamp_u8_flag(m2, &flag, 0x00080000u);

    wr32(g + 0x84, flag);
}

static inline void gte_ncct_core(uint8_t *g) {
    const uint8_t *lmat = g + 0x30;
    const uint8_t *cmat = g + 0x50;
    int64_t l00 = rds16(lmat +  0), l01 = rds16(lmat +  2), l02 = rds16(lmat +  4);
    int64_t l10 = rds16(lmat +  6), l11 = rds16(lmat +  8), l12 = rds16(lmat + 10);
    int64_t l20 = rds16(lmat + 12), l21 = rds16(lmat + 14), l22 = rds16(lmat + 16);
    int64_t c00 = rds16(cmat +  0), c01 = rds16(cmat +  2), c02 = rds16(cmat +  4);
    int64_t c10 = rds16(cmat +  6), c11 = rds16(cmat +  8), c12 = rds16(cmat + 10);
    int64_t c20 = rds16(cmat + 12), c21 = rds16(cmat + 14), c22 = rds16(cmat + 16);
    int32_t bkr = rds32(g + 0x44);
    int32_t bkg = rds32(g + 0x48);
    int32_t bkb = rds32(g + 0x4C);
    int32_t rgbr = (int32_t)g[0xA0];
    int32_t rgbg = (int32_t)g[0xA1];
    int32_t rgbb = (int32_t)g[0xA2];
    uint8_t code = g[0xA3];

    g[0xC7] = code;
    g[0xCB] = code;
    g[0xCF] = code;

    /* Vertices 0 and 1 */
    for (int i = 0; i < 2; i++) {
        const uint8_t *vp = g + 0x88 + 8 * i;
        int64_t vx = rds16(vp), vy = rds16(vp + 2), vz = rds16(vp + 4);
        int64_t lv0 = clamp_pos15((int32_t)((l00 * vx + l01 * vy + l02 * vz) >> 12));
        int64_t lv1 = clamp_pos15((int32_t)((l10 * vx + l11 * vy + l12 * vz) >> 12));
        int64_t lv2 = clamp_pos15((int32_t)((l20 * vx + l21 * vy + l22 * vz) >> 12));

        int32_t cr = (int32_t)(uint16_t)clamp_pos15((int32_t)((c00 * lv0 + c01 * lv1 + c02 * lv2) >> 12) + bkr);
        int32_t cg = (int32_t)(uint16_t)clamp_pos15((int32_t)((c10 * lv0 + c11 * lv1 + c12 * lv2) >> 12) + bkg);
        int32_t cb = (int32_t)(uint16_t)clamp_pos15((int32_t)((c20 * lv0 + c21 * lv1 + c22 * lv2) >> 12) + bkb);

        uint8_t *rgb = g + 0xC4 + 4 * i;
        rgb[0] = clamp_u8_plain((rgbr * cr) >> 12);
        rgb[1] = clamp_u8_plain((rgbg * cg) >> 12);
        rgb[2] = clamp_u8_plain((rgbb * cb) >> 12);
    }

    /* Vertex 2 (also updates MAC1..3, IR1..3, and FLAG) */
    {
        const uint8_t *vp = g + 0x98;
        int64_t vx = rds16(vp), vy = rds16(vp + 2), vz = rds16(vp + 4);
        int64_t lv0 = clamp_pos15((int32_t)((l00 * vx + l01 * vy + l02 * vz) >> 12));
        int64_t lv1 = clamp_pos15((int32_t)((l10 * vx + l11 * vy + l12 * vz) >> 12));
        int64_t lv2 = clamp_pos15((int32_t)((l20 * vx + l21 * vy + l22 * vz) >> 12));

        int32_t cr = (int32_t)(uint16_t)clamp_pos15((int32_t)((c00 * lv0 + c01 * lv1 + c02 * lv2) >> 12) + bkr);
        int32_t cg = (int32_t)(uint16_t)clamp_pos15((int32_t)((c10 * lv0 + c11 * lv1 + c12 * lv2) >> 12) + bkg);
        int32_t cb = (int32_t)(uint16_t)clamp_pos15((int32_t)((c20 * lv0 + c21 * lv1 + c22 * lv2) >> 12) + bkb);

        int32_t m0 = (rgbr * cr) >> 12;
        int32_t m1 = (rgbg * cg) >> 12;
        int32_t m2 = (rgbb * cb) >> 12;
        wrs32(g + 0xD4, m0);
        wrs32(g + 0xD8, m1);
        wrs32(g + 0xDC, m2);

        uint32_t flag = rd32(g + 0x84);
        g[0xCC] = clamp_u8_flag(m0, &flag, 0x00200000u);
        g[0xCD] = clamp_u8_flag(m1, &flag, 0x00100000u);
        g[0xCE] = clamp_u8_flag(m2, &flag, 0x00080000u);
        wrs16(g + 0xA8, clamp_pos15_flag(m0, &flag, 0x01000000u));
        wrs16(g + 0xAA, clamp_pos15_flag(m1, &flag, 0x00800000u));
        wrs16(g + 0xAC, clamp_pos15_flag(m2, &flag, 0x00400000u));
        wr32(g + 0x84, flag);
    }
}

static inline int32_t gte_nclip_core(uint8_t *g) {
    int32_t x0 = (int32_t)rds16(g + 0xB0);
    int32_t y0 = (int32_t)rds16(g + 0xB2);
    int32_t x1 = (int32_t)rds16(g + 0xB4);
    int32_t y1 = (int32_t)rds16(g + 0xB6);
    int32_t x2 = (int32_t)rds16(g + 0xB8);
    int32_t y2 = (int32_t)rds16(g + 0xBA);
    int32_t mac0 = x0 * (y1 - y2) + x1 * (y2 - y0) + x2 * (y0 - y1);
    wrs32(g + 0xD0, mac0);
    return mac0;
}

/* ---- PS1 GTE RTPT (0x00419050): thiscall, 3-vertex transform & perspective projection ---- */
void __wrap_sub_00419050(void) {
    gte_rtpt_core(gptr(g_ecx));
    g_esp += 4u;
}


/* ---- PS1 GTE MVMVA(RT, IR) (0x00419E90): thiscall ---- */
void __wrap_sub_00419E90(void) {
    gte_mvmva_core(gptr(g_ecx));
    g_esp += 4u;
}


/* ---- PS1 GTE NCCS (0x0041AB50): thiscall, single-vertex lighting ---- */
void __wrap_sub_0041AB50(void) {
    gte_nccs_core(gptr(g_ecx));
    g_esp += 4u;
}


/* ---- PS1 GTE NCCT (0x0041B140): thiscall, 3-vertex lighting (#1 3D hotspot!) ---- */
void __wrap_sub_0041B140(void) {
    gte_ncct_core(gptr(g_ecx));
    g_esp += 4u;
}


/* ---- PS1 GTE NCLIP (0x0041BB50): thiscall ---- */
void __wrap_sub_0041BB50(void) {
    (void)gte_nclip_core(gptr(g_ecx));
    g_esp += 4u;
}


/* ---- PS1 GTE SetSXY012 (0x00418A30): thiscall, ret 0xc ---- */
void __wrap_sub_00418A30(void) {
    uint8_t *g = gptr(g_ecx);
    const uint8_t *sp = gptr(g_esp);
    wr32(g + 0xB0, rd32(sp + 4));
    wr32(g + 0xB4, rd32(sp + 8));
    wr32(g + 0xB8, rd32(sp + 12));
    g_esp += 16u;
}

/* ---- PS1 GTE GetMAC0 (0x0041C5C0): thiscall, ret 4 ---- */
void __wrap_sub_0041C5C0(void) {
    const uint8_t *g = gptr(g_ecx);
    uint32_t out_va = rd32(gptr(g_esp + 4u));
    uint32_t mac0 = rd32(g + 0xD0);
    wr32(gptr(out_va), mac0);
    g_eax = mac0;
    g_ecx = out_va;
    g_esp += 8u;
}

/* ---- Direct GTE vtable thunks (0x5339A8 -> vtable 0x00510A4C): bypass RECOMP_ICALL/ITAIL ---- */
#define GTE_VTBL_VA 0x00510A4Cu
extern void __real_sub_00507970(void);
extern void __real_sub_00507990(void);
extern void __real_sub_00507A20(void);
extern void __real_sub_00507BD0(void);
extern void __real_sub_00507DF0(void);
extern void __real_sub_00507E00(void);
extern void __real_sub_00415C40(void);
extern void __real_sub_004320F0(void);
extern void sub_00420350(void);

void __wrap_sub_00507970(void) { /* -> vtable[+0x138] = NCLIP (0x0041BB50), cdecl tail */
    uint32_t obj = rd32(gptr(0x5339A8u));
    uint8_t *g = gptr(obj);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_00507970(); return; }
    g_ecx = obj;
    (void)gte_nclip_core(g);
    g_esp += 4u;
}


void __wrap_sub_00507990(void) { /* -> vtable[+0x140] = RTPT (0x00419050), cdecl tail */
    uint32_t obj = rd32(gptr(0x5339A8u));
    uint8_t *g = gptr(obj);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_00507990(); return; }
    g_ecx = obj;
    gte_rtpt_core(g);
    g_esp += 4u;
}


void __wrap_sub_00507A20(void) { /* -> vtable[+0x164] = SetSXY012 (0x00418A30), cdecl 3 args */
    uint32_t obj = rd32(gptr(0x5339A8u));
    uint8_t *g = gptr(obj);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_00507A20(); return; }
    const uint8_t *sp = gptr(g_esp);
    wr32(g + 0xB0, rd32(sp + 4));
    wr32(g + 0xB4, rd32(sp + 8));
    wr32(g + 0xB8, rd32(sp + 12));
    g_ecx = obj;
    g_esp += 4u;
}


void __wrap_sub_00507BD0(void) { /* -> vtable[+0x1A0] = GetMAC0 (0x0041C5C0), cdecl 1 arg */
    uint32_t obj = rd32(gptr(0x5339A8u));
    uint8_t *g = gptr(obj);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_00507BD0(); return; }
    uint32_t out_va = rd32(gptr(g_esp + 4u));
    uint32_t mac0 = rd32(g + 0xD0);
    wr32(gptr(out_va), mac0);
    g_eax = mac0;
    g_ecx = out_va;
    g_esp += 4u;
}


void __wrap_sub_00507DF0(void) { /* -> vtable[+0x20C] = NCCS (0x0041AB50), cdecl tail */
    uint32_t obj = rd32(gptr(0x5339A8u));
    uint8_t *g = gptr(obj);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_00507DF0(); return; }
    g_ecx = obj;
    gte_nccs_core(g);
    g_esp += 4u;
}


void __wrap_sub_00507E00(void) { /* -> vtable[+0x210] = NCCT (0x0041B140), cdecl tail */
    uint32_t obj = rd32(gptr(0x5339A8u));
    uint8_t *g = gptr(obj);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_00507E00(); return; }
    g_ecx = obj;
    gte_ncct_core(g);
    g_esp += 4u;
}


/* ---- GTE 3x3 Matrix Multiply (0x00415C40): thiscall, ret 0xc ---- */
void __wrap_sub_00415C40(void) {
    uint8_t *g = gptr(g_ecx);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_00415C40(); return; }
    const uint8_t *sp = gptr(g_esp);
    uint32_t m0_va  = rd32(sp + 4);
    uint32_t m1_va  = rd32(sp + 8);
    uint32_t dst_va = rd32(sp + 12);

    /* vtable[+0x100]: copy 9 int16_t from m0 -> g + 0x10..0x20 */
    memcpy(g + 0x10, gptr(m0_va), 18);

    const uint8_t *m1 = gptr(m1_va);
    uint8_t *dst = gptr(dst_va);
    for (int col = 0; col < 3; col++) {
        int off = col * 2;
        /* vtable[+0x1DC]: IR1..3 = column col of m1 */
        wr16(g + 0xA8, rdu16(m1 + off + 0));
        wr16(g + 0xAA, rdu16(m1 + off + 6));
        wr16(g + 0xAC, rdu16(m1 + off + 12));
        /* vtable[+0x244]: MVMVA(RT, IR) */
        gte_mvmva_core(g);
        /* vtable[+0x1D8]: store IR1..3 -> column col of dst */
        wr16(dst + off + 0,  rdu16(g + 0xA8));
        wr16(dst + off + 6,  rdu16(g + 0xAA));
        wr16(dst + off + 12, rdu16(g + 0xAC));
    }

    g_eax = dst_va;
    g_esp += 16u;
}

/* ---- 3D Model Quad Render Loop (0x004320F0): cdecl, 4 args ---- */
void __wrap_sub_004320F0(void) {
    uint32_t obj_gte = rd32(gptr(0x5339A8u));
    uint8_t *g = gptr(obj_gte);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_004320F0(); return; }

    const uint8_t *sp = gptr(g_esp);
    uint32_t arg0   = rd32(sp + 4);
    uint32_t out_va = rd32(sp + 8);
    uint32_t sxy_va = rd32(sp + 12);
    uint32_t sz_va  = rd32(sp + 16);

    uint32_t mesh_va = rd32(gptr(arg0));
    uint32_t count   = rd32(gptr(mesh_va + 0x14u)) >> 16;
    if (count == 0) {
        g_eax = out_va;
        g_esp += 4u;
        return;
    }

    const uint8_t *normals = gptr(rd32(gptr(mesh_va + 0x04u)));
    const uint8_t *poly    = gptr(rd32(gptr(mesh_va + 0x10u)));
    uint32_t ot_va         = rd32(gptr(arg0 + 0x08u));
    const uint32_t *sxy    = (const uint32_t *)(const void *)gptr(sxy_va);
    const int16_t  *sz     = (const int16_t  *)(const void *)gptr(sz_va);

    /* sub_00507D70(arg0 + 4): SetRGBC */
    wr32(g + 0xA0, rd32(gptr(arg0 + 0x04u)));

    uint8_t *out = gptr(out_va);
    for (uint32_t k = 0; k < count; k++, poly += 16) {
        int32_t i0 = (int32_t)poly[10];
        int32_t i1 = (int32_t)(int8_t)poly[11];
        int32_t i2 = (int32_t)poly[14];
        int32_t i3 = (int32_t)(int8_t)poly[15];

        uint32_t s0 = sxy[i0];
        uint32_t s1 = sxy[i1];
        uint32_t s2 = sxy[i2];
        wr32(g + 0xB0, s0);
        wr32(g + 0xB4, s1);
        wr32(g + 0xB8, s2);

        int32_t mac0 = gte_nclip_core(g);
        if (mac0 <= 0) continue;

        /* Single-vertex lighting for vertex i3 (NCCS) */
        const uint8_t *n3 = normals + (ptrdiff_t)i3 * 8;
        wr32(g + 0x88, rd32(n3));
        wr32(g + 0x8C, rd32(n3 + 4));
        gte_nccs_core(g);

        int32_t zsum = (int32_t)sz[i3] + (int32_t)sz[i2] + (int32_t)sz[i1] + (int32_t)sz[i0];
        wr32(out + 0x2C, sxy[i3]);
        wr32(out + 0x08, s0);
        wr32(out + 0x14, s1);
        wr32(out + 0x20, s2);
        wr32(out + 0x28, rd32(g + 0xCC));

        /* 3-vertex lighting for vertices i0, i1, i2 (NCCT) */
        const uint8_t *n0 = normals + (ptrdiff_t)i0 * 8;
        const uint8_t *n1 = normals + (ptrdiff_t)i1 * 8;
        const uint8_t *n2 = normals + (ptrdiff_t)i2 * 8;
        wr32(g + 0x88, rd32(n0)); wr32(g + 0x8C, rd32(n0 + 4));
        wr32(g + 0x90, rd32(n1)); wr32(g + 0x94, rd32(n1 + 4));
        wr32(g + 0x98, rd32(n2)); wr32(g + 0x9C, rd32(n2 + 4));
        gte_ncct_core(g);

        /* Copy UVs/CLUT/TPAGE */
        wr32(out + 0x0C, rd32(poly + 0));
        wr32(out + 0x18, rd32(poly + 4));
        wr32(out + 0x24, rd32(poly + 8));
        wr32(out + 0x30, rd32(poly + 12));

        /* Link into Ordering Table */
        uint32_t ot_slot_va = ot_va + (uint32_t)((zsum >> 7) * 4);
        uint8_t *ot_slot = gptr(ot_slot_va);
        uint32_t prev = rd32(ot_slot);
        wr32(ot_slot, out_va & 0xFFFFFFFCu);
        wr32(out, prev | 3u);

        /* Store RGB0, RGB1, RGB2 */
        wr32(out + 0x04, rd32(g + 0xC4));
        wr32(out + 0x10, rd32(g + 0xC8));
        wr32(out + 0x1C, rd32(g + 0xCC));

        out_va += 0x68u;
        out += 0x68;
    }

    g_eax = out_va;
    g_esp += 4u;
}


/* ---- Command-Buffer Append (0x004203D0): thiscall, ret 8 ---- */
static inline uint32_t cmdbuf_append_host(uint32_t self_va, uint32_t sz, const void *src) {
    uint32_t aligned = (sz + 3u) & 0xFFFFFFFCu;
    uint8_t *self = gptr(self_va);

    while (rd32(self + 8) + aligned + 4u >= rd32(self + 4)) {
        g_esp -= 4u;
        wr32(gptr(g_esp), RECOMP_RETADDR);
        g_ecx = self_va;
        sub_00420350();
        if (g_eax == 0) return 0u;
    }

    uint32_t cur_va = rd32(self + 8);
    uint8_t *dst = gptr(cur_va);
    wr32(dst, aligned);
    if (aligned) memcpy(dst + 4, src, aligned);
    wr32(self + 8, cur_va + aligned + 4u);
    return 1u;
}

static inline uint32_t cmdbuf_004203D0_core(uint32_t self_va, uint32_t sz, uint32_t src_va) {
    return cmdbuf_append_host(self_va, sz, gptr(src_va));
}

void __wrap_sub_004203D0(void) {
    const uint8_t *sp = gptr(g_esp);
    uint32_t sz     = rd32(sp + 4);
    uint32_t src_va = rd32(sp + 8);
    g_eax = cmdbuf_004203D0_core(g_ecx, sz, src_va);
    g_esp += 12u;
}

/* ---- JPEG RGB24 -> 16-bit LUT Row Packer (0x004FA700): thiscall, ret 4 ---- */
void __wrap_sub_004FA700(void) {
    const uint8_t *self = gptr(g_ecx);
    uint32_t dst_va = rd32(gptr(g_esp + 4u));
    int32_t width = rds32(self + 0xF8);

    if (width > 0) {
        uint32_t rowptr_va = rd32(self + 0x268);
        const uint8_t *src = gptr(rd32(gptr(rowptr_va)));
        uint8_t *dst = gptr(dst_va);

        if (rd32(self + 0x270) != 0) {
            uint8_t bias = self[0xE90];
            for (int32_t i = 0; i < width; i++) {
                dst[i] = (uint8_t)(src[i] + bias);
            }
        } else {
            const uint32_t *lutR = (const uint32_t *)(const void *)(self + 0x28C);
            const uint32_t *lutG = (const uint32_t *)(const void *)(self + 0x68C);
            const uint32_t *lutB = (const uint32_t *)(const void *)(self + 0xA8C);
            uint32_t shR = rd32(self + 0x280) & 31u;
            uint32_t shG = rd32(self + 0x284) & 31u;
            uint32_t shB = rd32(self + 0x288) & 31u;
            int32_t nbytes = rds32(self + 0x274);
            uint32_t bit0  = rd32(self + 0x278);
            uint32_t step  = rd32(self + 0x27C);

            if (nbytes == 2 && bit0 == 0 && step == 8) {
                for (int32_t i = 0; i < width; i++) {
                    uint32_t pix = (lutR[src[0]] << shR) | (lutG[src[1]] << shG) | (lutB[src[2]] << shB);
                    dst[0] = (uint8_t)pix;
                    dst[1] = (uint8_t)(pix >> 8);
                    src += 3;
                    dst += 2;
                }
            } else {
                for (int32_t i = 0; i < width; i++) {
                    uint32_t pix = (lutR[src[0]] << shR) | (lutG[src[1]] << shG) | (lutB[src[2]] << shB);
                    src += 3;
                    uint32_t sh = bit0;
                    for (int32_t b = 0; b < nbytes; b++) {
                        *dst++ = (uint8_t)(pix >> (sh & 31u));
                        sh += step;
                    }
                }
            }
        }
    }

    g_esp += 8u;
}

/* ==== WAVE 3 (Ghidra-decompiled multi-enemy 3D & room-load bottlenecks) ==== */

static inline uint32_t gte_avsz3_core(uint8_t *g) {
    uint32_t sum = (uint32_t)rdu16(g + 0xBE) + (uint32_t)rdu16(g + 0xC0) + (uint32_t)rdu16(g + 0xC2);
    int64_t prod = (int64_t)(uint64_t)sum * (int64_t)rds16(g + 0x80);
    int32_t mac0 = (int32_t)(prod >> 12);
    wrs32(g + 0xD0, mac0);
    uint32_t flag = rd32(g + 0x84);
    uint16_t otz;
    if (mac0 < 0)          { flag |= 0x40000u; otz = 0; }
    else if (mac0 > 0xFFFF){ flag |= 0x40000u; otz = 0xFFFFu; }
    else                   { flag &= ~0x40000u; otz = (uint16_t)mac0; }
    wr16(g + 0xA4, otz);
    wr32(g + 0x84, flag);
    return (uint32_t)otz;
}

static inline void gte_mvmva_v0_tr_core(uint8_t *g) {
    int16_t v[3] = { rds16(g + 0x88), rds16(g + 0x8A), rds16(g + 0x8C) };
    int32_t mac[3];
    gte_mat3_vec3(g + 0x10, v, mac);
    mac[0] += rds32(g + 0x24);
    mac[1] += rds32(g + 0x28);
    mac[2] += rds32(g + 0x2C);
    wrs32(g + 0xD4, mac[0]);
    wrs32(g + 0xD8, mac[1]);
    wrs32(g + 0xDC, mac[2]);

    uint32_t flag = rd32(g + 0x84);
    wrs16(g + 0xA8, clamp_s16_flag(mac[0], &flag, 0x01000000u));
    wrs16(g + 0xAA, clamp_s16_flag(mac[1], &flag, 0x00800000u));
    wrs16(g + 0xAC, clamp_s16_flag(mac[2], &flag, 0x00400000u));
    wr32(g + 0x84, flag);
}

/* ---- PS1 GTE AVSZ3 (0x0041BBA0): thiscall ---- */
void __wrap_sub_0041BBA0(void) {
    (void)gte_avsz3_core(gptr(g_ecx));
    g_esp += 4u;
}


/* ---- PS1 GTE MVMVA(RT, V0, TR) (0x00419470): thiscall ---- */
void __wrap_sub_00419470(void) {
    gte_mvmva_v0_tr_core(gptr(g_ecx));
    g_esp += 4u;
}


/* ---- GTE CompMatrix (0x00415A20): thiscall, ret 0xc ---- */
static inline uint32_t gte_comp_matrix_00415A20_core(uint8_t *g, uint32_t m0_va, uint32_t m1_va, uint32_t dst_va) {
    const uint8_t *m0 = gptr(m0_va);
    const uint8_t *m1 = gptr(m1_va);
    uint8_t *dst = gptr(dst_va);

    /* Step 1: 3x3 multiply m0 * m1 -> dst (and leaves RT = m0[0..8]) */
    memcpy(g + 0x10, m0, 18);
    for (int col = 0; col < 3; col++) {
        int off = col * 2;
        wr16(g + 0xA8, rdu16(m1 + off + 0));
        wr16(g + 0xAA, rdu16(m1 + off + 6));
        wr16(g + 0xAC, rdu16(m1 + off + 12));
        gte_mvmva_core(g);
        wr16(dst + off + 0,  rdu16(g + 0xA8));
        wr16(dst + off + 6,  rdu16(g + 0xAA));
        wr16(dst + off + 12, rdu16(g + 0xAC));
    }

    /* Step 2: SetTransMatrix(m0), SetV0(m1.t), MVMVA(RT,V0,TR), GetMAC(dst.t) */
    memcpy(g + 0x24, m0 + 0x14, 12);
    wr16(g + 0x88, rdu16(m1 + 0x14));
    wr16(g + 0x8A, rdu16(m1 + 0x18));
    wr16(g + 0x8C, rdu16(m1 + 0x1C));
    gte_mvmva_v0_tr_core(g);
    memcpy(dst + 0x14, g + 0xD4, 12);

    return dst_va;
}

extern void __real_sub_00415A20(void);
void __wrap_sub_00415A20(void) {
    uint8_t *g = gptr(g_ecx);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_00415A20(); return; }
    const uint8_t *sp = gptr(g_esp);
    uint32_t m0_va  = rd32(sp + 4);
    uint32_t m1_va  = rd32(sp + 8);
    uint32_t dst_va = rd32(sp + 12);
    g_eax = gte_comp_matrix_00415A20_core(g, m0_va, m1_va, dst_va);
    g_esp += 16u;
}

/* ---- Extra PS1 GTE inline helpers for skinning/lighting/matrix loops ---- */
static inline void gte_set_rot_core(uint8_t *g, const uint8_t *m) {
    memcpy(g + 0x10, m, 18);
}
static inline void gte_set_trans_core(uint8_t *g, const uint8_t *m) {
    memcpy(g + 0x24, m + 0x14, 12);
}
static inline void gte_set_light_core(uint8_t *g, const uint8_t *m) {
    memcpy(g + 0x30, m, 18);
}
static inline void gte_set_v0_core(uint8_t *g, const uint8_t *v) {
    memcpy(g + 0x88, v, 8);
}
static inline void gte_set_v012_core(uint8_t *g, const uint8_t *v0, const uint8_t *v1, const uint8_t *v2) {
    memcpy(g + 0x88, v0, 8);
    memcpy(g + 0x90, v1, 8);
    memcpy(g + 0x98, v2, 8);
}
static inline void gte_set_v012_packed_core(uint8_t *g, const uint8_t *v) {
    memcpy(g + 0x88, v, 24);
}
static inline void gte_set_v0_i32_core(uint8_t *g, const uint8_t *v) {
    wrs16(g + 0x88, (int16_t)rds32(v + 0));
    wrs16(g + 0x8A, (int16_t)rds32(v + 4));
    wrs16(g + 0x8C, (int16_t)rds32(v + 8));
}
static inline void gte_set_ir123_sv_core(uint8_t *g, const uint8_t *v) {
    wr16(g + 0xA8, rdu16(v + 0));
    wr16(g + 0xAA, rdu16(v + 2));
    wr16(g + 0xAC, rdu16(v + 4));
}
static inline void gte_get_ir123_sv_core(const uint8_t *g, uint8_t *out) {
    wr16(out + 0, rdu16(g + 0xA8));
    wr16(out + 2, rdu16(g + 0xAA));
    wr16(out + 4, rdu16(g + 0xAC));
}
static inline void gte_set_ir123_col_core(uint8_t *g, const uint8_t *in) {
    wr16(g + 0xA8, rdu16(in + 0));
    wr16(g + 0xAA, rdu16(in + 6));
    wr16(g + 0xAC, rdu16(in + 12));
}
static inline void gte_get_ir123_col_core(const uint8_t *g, uint8_t *out) {
    wr16(out + 0,  rdu16(g + 0xA8));
    wr16(out + 6,  rdu16(g + 0xAA));
    wr16(out + 12, rdu16(g + 0xAC));
}
static inline void gte_get_mac123_core(const uint8_t *g, uint8_t *out) {
    memcpy(out, g + 0xD4, 12);
}
static inline void gte_set_rgb_core(uint8_t *g, const uint8_t *rgb) {
    wr32(g + 0xA0, rd32(rgb));
}
static inline void gte_get_rgb012_core(const uint8_t *g, uint8_t *o0, uint8_t *o1, uint8_t *o2) {
    wr32(o0, rd32(g + 0xC4));
    wr32(o1, rd32(g + 0xC8));
    wr32(o2, rd32(g + 0xCC));
}
static inline void gte_get_sxy012_core(const uint8_t *g, uint8_t *o0, uint8_t *o1, uint8_t *o2) {
    wr32(o0, rd32(g + 0xB0));
    wr32(o1, rd32(g + 0xB4));
    wr32(o2, rd32(g + 0xB8));
}
static inline void gte_get_sxy012_packed_core(const uint8_t *g, uint8_t *o) {
    memcpy(o, g + 0xB0, 12);
}
static inline void gte_get_sxy012_poly_core(const uint8_t *g, uint8_t *poly) {
    wr32(poly + 0x08, rd32(g + 0xB0));
    wr32(poly + 0x14, rd32(g + 0xB4));
    wr32(poly + 0x20, rd32(g + 0xB8));
}
static inline void gte_get_sz123_core(const uint8_t *g, uint8_t *o0, uint8_t *o1, uint8_t *o2) {
    wr32(o0, (uint32_t)rdu16(g + 0xBE));
    wr32(o1, (uint32_t)rdu16(g + 0xC0));
    wr32(o2, (uint32_t)rdu16(g + 0xC2));
}
static inline void gte_get_sz123_packed_core(const uint8_t *g, uint8_t *o) {
    wr32(o + 0, (uint32_t)rdu16(g + 0xBE));
    wr32(o + 4, (uint32_t)rdu16(g + 0xC0));
    wr32(o + 8, (uint32_t)rdu16(g + 0xC2));
}
static inline void gte_mvmva_vx_core(uint8_t *g, uint32_t v_off, int use_tr) {
    int16_t v[3] = { rds16(g + v_off), rds16(g + v_off + 2), rds16(g + v_off + 4) };
    int32_t mac[3];
    gte_mat3_vec3(g + 0x10, v, mac);
    if (use_tr) {
        mac[0] += rds32(g + 0x24);
        mac[1] += rds32(g + 0x28);
        mac[2] += rds32(g + 0x2C);
    }
    wrs32(g + 0xD4, mac[0]);
    wrs32(g + 0xD8, mac[1]);
    wrs32(g + 0xDC, mac[2]);
    uint32_t flag = rd32(g + 0x84);
    wrs16(g + 0xA8, clamp_s16_flag(mac[0], &flag, 0x01000000u));
    wrs16(g + 0xAA, clamp_s16_flag(mac[1], &flag, 0x00800000u));
    wrs16(g + 0xAC, clamp_s16_flag(mac[2], &flag, 0x00400000u));
    wr32(g + 0x84, flag);
}
static inline void gte_gpf_core(uint8_t *g) {
    int32_t ir0 = (int32_t)rds16(g + 0xA6);
    int32_t m0 = (rds16(g + 0xA8) * ir0) >> 12;
    int32_t m1 = (rds16(g + 0xAA) * ir0) >> 12;
    int32_t m2 = (rds16(g + 0xAC) * ir0) >> 12;
    wrs32(g + 0xD4, m0);
    wrs32(g + 0xD8, m1);
    wrs32(g + 0xDC, m2);
    uint32_t flag = rd32(g + 0x84);
    wrs16(g + 0xA8, clamp_s16_flag(m0, &flag, 0x01000000u));
    wrs16(g + 0xAA, clamp_s16_flag(m1, &flag, 0x00800000u));
    wrs16(g + 0xAC, clamp_s16_flag(m2, &flag, 0x00400000u));
    wr32(g + 0xC4, rd32(g + 0xC8));
    wr32(g + 0xC8, rd32(g + 0xCC));
    g[0xCF] = g[0xA3];
    g[0xCC] = clamp_u8_flag(m0, &flag, 0x00200000u);
    g[0xCD] = clamp_u8_flag(m1, &flag, 0x00100000u);
    g[0xCE] = clamp_u8_flag(m2, &flag, 0x00080000u);
    wr32(g + 0x84, flag);
}
static inline void gte_gpl_core(uint8_t *g) {
    int32_t ir0 = (int32_t)rds16(g + 0xA6);
    int32_t m0 = rds32(g + 0xD4) + ((rds16(g + 0xA8) * ir0) >> 12);
    int32_t m1 = rds32(g + 0xD8) + ((rds16(g + 0xAA) * ir0) >> 12);
    int32_t m2 = rds32(g + 0xDC) + ((rds16(g + 0xAC) * ir0) >> 12);
    wrs32(g + 0xD4, m0);
    wrs32(g + 0xD8, m1);
    wrs32(g + 0xDC, m2);
    uint32_t flag = rd32(g + 0x84);
    wrs16(g + 0xA8, clamp_s16_flag(m0, &flag, 0x01000000u));
    wrs16(g + 0xAA, clamp_s16_flag(m1, &flag, 0x00800000u));
    wrs16(g + 0xAC, clamp_s16_flag(m2, &flag, 0x00400000u));
    wr32(g + 0xC4, rd32(g + 0xC8));
    wr32(g + 0xC8, rd32(g + 0xCC));
    g[0xCF] = g[0xA3];
    g[0xCC] = clamp_u8_flag(m0, &flag, 0x00200000u);
    g[0xCD] = clamp_u8_flag(m1, &flag, 0x00100000u);
    g[0xCE] = clamp_u8_flag(m2, &flag, 0x00080000u);
    wr32(g + 0x84, flag);
}
static inline void gte_lerp_00418780_core(uint8_t *g, uint32_t v0_va, uint32_t v1_va,
                                          int16_t w0, int16_t w1, uint32_t out_va) {
    wrs16(g + 0xA6, w0);
    gte_set_ir123_sv_core(g, gptr(v0_va));
    gte_gpf_core(g);
    wrs16(g + 0xA6, w1);
    gte_set_ir123_sv_core(g, gptr(v1_va));
    gte_gpl_core(g);
    gte_get_ir123_sv_core(g, gptr(out_va));
}

/* ---- Native GTE Lerp (0x00418780): thiscall, ret 0x14 (replaces 7 RECOMP_ICALLs) ---- */
extern void __real_sub_00418780(void);
void __wrap_sub_00418780(void) {
    uint8_t *g = gptr(g_ecx);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_00418780(); return; }
    const uint8_t *sp = gptr(g_esp);
    gte_lerp_00418780_core(g, rd32(sp + 4), rd32(sp + 8),
                           (int16_t)rd32(sp + 12), (int16_t)rd32(sp + 16), rd32(sp + 20));
    g_esp += 24u;
}

/* ---- cdecl CompMatrix trampoline (0x00424FC0): cdecl, 3 args ---- */
extern void __real_sub_00424FC0(void);
void __wrap_sub_00424FC0(void) {
    uint32_t obj = rd32(gptr(0x5339A8u));
    uint8_t *g = gptr(obj);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_00424FC0(); return; }
    const uint8_t *sp = gptr(g_esp);
    g_ecx = obj;
    g_eax = gte_comp_matrix_00415A20_core(g, rd32(sp + 4), rd32(sp + 8), rd32(sp + 12));
    g_esp += 4u;
}

/* ---- Direct GTE vtable thunks (0x00507xxx) ---- */
extern void __real_sub_00507440(void);
extern void __real_sub_00507520(void);
extern void __real_sub_00507750(void);
extern void __real_sub_00507800(void);
extern void __real_sub_00507BF0(void);
extern void __real_sub_00507C50(void);
extern void __real_sub_00507C70(void);
extern void __real_sub_00507E30(void);
extern void __real_sub_00507E40(void);
extern void __real_sub_00507E50(void);
extern void __real_sub_00507E60(void);
extern void __real_sub_00507EA0(void);

void __wrap_sub_00507440(void) { /* SetRotMatrix (vtbl+0x100) */
    uint32_t obj = rd32(gptr(0x5339A8u));
    uint8_t *g = gptr(obj);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_00507440(); return; }
    g_ecx = obj;
    gte_set_rot_core(g, gptr(rd32(gptr(g_esp + 4u))));
    g_esp += 4u;
}
void __wrap_sub_00507520(void) { /* SetTrans (vtbl+0x0F0) */
    uint32_t obj = rd32(gptr(0x5339A8u));
    uint8_t *g = gptr(obj);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_00507520(); return; }
    g_ecx = obj;
    gte_set_trans_core(g, gptr(rd32(gptr(g_esp + 4u))));
    g_esp += 4u;
}
void __wrap_sub_00507750(void) { /* Lerp GPF+GPL (vtbl+0x114) */
    uint32_t obj = rd32(gptr(0x5339A8u));
    uint8_t *g = gptr(obj);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_00507750(); return; }
    const uint8_t *sp = gptr(g_esp);
    g_ecx = obj;
    gte_lerp_00418780_core(g, rd32(sp + 4), rd32(sp + 8),
                           (int16_t)rd32(sp + 12), (int16_t)rd32(sp + 16), rd32(sp + 20));
    g_esp += 4u;
}
void __wrap_sub_00507800(void) { /* CompMatrix (vtbl+0x0D0) */
    uint32_t obj = rd32(gptr(0x5339A8u));
    uint8_t *g = gptr(obj);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_00507800(); return; }
    const uint8_t *sp = gptr(g_esp);
    g_ecx = obj;
    g_eax = gte_comp_matrix_00415A20_core(g, rd32(sp + 4), rd32(sp + 8), rd32(sp + 12));
    g_esp += 4u;
}
void __wrap_sub_00507BF0(void) { /* GetIR123_sv (vtbl+0x1A8) */
    uint32_t obj = rd32(gptr(0x5339A8u));
    uint8_t *g = gptr(obj);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_00507BF0(); return; }
    g_ecx = obj;
    gte_get_ir123_sv_core(g, gptr(rd32(gptr(g_esp + 4u))));
    g_esp += 4u;
}
void __wrap_sub_00507C50(void) { /* SetV012 (vtbl+0x1BC) */
    uint32_t obj = rd32(gptr(0x5339A8u));
    uint8_t *g = gptr(obj);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_00507C50(); return; }
    const uint8_t *sp = gptr(g_esp);
    g_ecx = obj;
    gte_set_v012_core(g, gptr(rd32(sp + 4)), gptr(rd32(sp + 8)), gptr(rd32(sp + 12)));
    g_esp += 4u;
}
void __wrap_sub_00507C70(void) { /* SetV012 packed (vtbl+0x1C0) */
    uint32_t obj = rd32(gptr(0x5339A8u));
    uint8_t *g = gptr(obj);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_00507C70(); return; }
    g_ecx = obj;
    gte_set_v012_packed_core(g, gptr(rd32(gptr(g_esp + 4u))));
    g_esp += 4u;
}
void __wrap_sub_00507E30(void) { /* MVMVA(RT, V0, TR) (vtbl+0x224) */
    uint32_t obj = rd32(gptr(0x5339A8u));
    uint8_t *g = gptr(obj);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_00507E30(); return; }
    g_ecx = obj;
    gte_mvmva_vx_core(g, 0x88u, 1);
    g_esp += 4u;
}
void __wrap_sub_00507E40(void) { /* MVMVA(RT, V0, TR) (vtbl+0x228) */
    uint32_t obj = rd32(gptr(0x5339A8u));
    uint8_t *g = gptr(obj);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_00507E40(); return; }
    g_ecx = obj;
    gte_mvmva_vx_core(g, 0x88u, 1);
    g_esp += 4u;
}
void __wrap_sub_00507E50(void) { /* MVMVA(RT, V1, TR) (vtbl+0x22C) */
    uint32_t obj = rd32(gptr(0x5339A8u));
    uint8_t *g = gptr(obj);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_00507E50(); return; }
    g_ecx = obj;
    gte_mvmva_vx_core(g, 0x90u, 1);
    g_esp += 4u;
}
void __wrap_sub_00507E60(void) { /* MVMVA(RT, V2, TR) (vtbl+0x230) */
    uint32_t obj = rd32(gptr(0x5339A8u));
    uint8_t *g = gptr(obj);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_00507E60(); return; }
    g_ecx = obj;
    gte_mvmva_vx_core(g, 0x98u, 1);
    g_esp += 4u;
}
void __wrap_sub_00507EA0(void) { /* MVMVA(RT, IR, no TR) (vtbl+0x244) */
    uint32_t obj = rd32(gptr(0x5339A8u));
    uint8_t *g = gptr(obj);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_00507EA0(); return; }
    g_ecx = obj;
    gte_mvmva_vx_core(g, 0xA8u, 0);
    g_esp += 4u;
}

/* ---- 3D Ground-Clamped Vertex Transform / RTPT Loop (0x004337A0): cdecl, 4 args ---- */
extern void __real_sub_004337A0(void);
void __wrap_sub_004337A0(void) {
    uint32_t obj_gte = rd32(gptr(0x5339A8u));
    uint8_t *g = gptr(obj_gte);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_004337A0(); return; }

    const uint8_t *sp = gptr(g_esp);
    uint32_t sxy_va     = rd32(sp + 4);
    uint32_t sz_va      = rd32(sp + 8);
    uint32_t mesh_va    = rd32(sp + 12);
    uint32_t cam_mat_va = rd32(sp + 16);

    const uint8_t *verts   = gptr(rd32(gptr(mesh_va)));
    uint32_t count         = rd32(gptr(mesh_va + 8u)) >> 16;
    const uint8_t *cam_mat = gptr(cam_mat_va);
    const uint8_t *id_mat  = gptr(0x0051B648u);
    uint32_t sxy_ptr = sxy_va - 12u;
    uint32_t sz_ptr  = sz_va - 6u;
    int32_t prev_sz0 = 0, prev_sz1 = 0, prev_sz2 = 0;

    do {
        gte_set_v012_packed_core(g, verts);
        verts += 24;
        count--;
        gte_set_rot_core(g, cam_mat);
        gte_set_trans_core(g, cam_mat);
        uint8_t tmp[24] = {0};
        gte_mvmva_vx_core(g, 0x88u, 1); gte_get_ir123_sv_core(g, tmp + 0);
        gte_mvmva_vx_core(g, 0x90u, 1); gte_get_ir123_sv_core(g, tmp + 8);
        gte_mvmva_vx_core(g, 0x98u, 1); gte_get_ir123_sv_core(g, tmp + 16);
        if (rds16(tmp + 2)  > 0) wrs16(tmp + 2,  0);
        if (rds16(tmp + 10) > 0) wrs16(tmp + 10, 0);
        if (rds16(tmp + 18) > 0) wrs16(tmp + 18, 0);
        gte_set_v012_packed_core(g, tmp);
        gte_set_rot_core(g, id_mat);
        gte_set_trans_core(g, id_mat);
        gte_rtpt_core(g);
        if (prev_sz0 > 0x7FFF) wr16(gptr(sz_ptr + 0u), 0x7FFFu);
        if (prev_sz1 > 0x7FFF) wr16(gptr(sz_ptr + 2u), 0x7FFFu);
        if (prev_sz2 > 0x7FFF) wr16(gptr(sz_ptr + 4u), 0x7FFFu);
        sz_ptr  += 6u;
        sxy_ptr += 12u;
        gte_get_sxy012_packed_core(g, gptr(sxy_ptr));
        prev_sz0 = (int32_t)rdu16(g + 0xBE);
        prev_sz1 = (int32_t)rdu16(g + 0xC0);
        prev_sz2 = (int32_t)rdu16(g + 0xC2);
        wr16(gptr(sz_ptr + 0u), (uint16_t)prev_sz0);
        wr16(gptr(sz_ptr + 2u), (uint16_t)prev_sz1);
        wr16(gptr(sz_ptr + 4u), (uint16_t)prev_sz2);
    } while (count != 0u);

    if (prev_sz0 > 0x7FFF) wr16(gptr(sz_ptr + 0u), 0x7FFFu);
    if (prev_sz1 > 0x7FFF) wr16(gptr(sz_ptr + 2u), 0x7FFFu);
    if (prev_sz2 > 0x7FFF) wr16(gptr(sz_ptr + 4u), 0x7FFFu);
    g_esp += 4u;
}

/* ---- 3D Model Bone Vertex Transform Loop (0x00433C10): cdecl, 4 args ---- */
extern void __real_sub_00433C10(void);
void __wrap_sub_00433C10(void) {
    uint32_t obj_gte = rd32(gptr(0x5339A8u));
    uint8_t *g = gptr(obj_gte);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_00433C10(); return; }

    const uint8_t *sp = gptr(g_esp);
    uint32_t sxy_va    = rd32(sp + 4);
    uint32_t sz_va     = rd32(sp + 8);
    uint32_t ctx_va    = rd32(sp + 12);
    uint32_t stream_va = rd32(sp + 16);

    const uint8_t *ctx    = gptr(ctx_va);
    uint32_t model_va     = rd32(ctx + 0x00);
    uint32_t mesh_va      = rd32(ctx + 0x04);
    uint32_t cam_mat_va   = rd32(ctx + 0x08);
    uint32_t tmp_mat_va   = rd32(ctx + 0x0C);
    uint32_t tmp_vec_va   = rd32(ctx + 0x10);
    uint32_t bones_va     = rd32(gptr(model_va + 0x108u));
    uint32_t offsets_va   = rd32(gptr(model_va + 0x11Cu));
    const uint8_t *verts  = gptr(rd32(gptr(mesh_va)));
    uint8_t *sxy          = gptr(sxy_va);
    uint8_t *tmp_mat      = gptr(tmp_mat_va);
    uint8_t *tmp_vec      = gptr(tmp_vec_va);
    const uint8_t *stream = gptr(stream_va);

    int32_t prev_sz0 = 0, prev_sz1 = 0, prev_sz2 = 0;
    uint32_t prev_p0 = 0, prev_p1 = 0, prev_p2 = 0;

    do {
        uint32_t bone = stream[0];
        uint32_t bone_mat_va = bones_va + bone * 0xBCu + 0x40u;
        gte_comp_matrix_00415A20_core(g, cam_mat_va, bone_mat_va, tmp_mat_va);
        const uint8_t *off_p = gptr(offsets_va + bone * 6u);
        wrs32(tmp_vec + 0, (int32_t)rds16(off_p + 0));
        wrs32(tmp_vec + 4, (int32_t)rds16(off_p + 2));
        wrs32(tmp_vec + 8, (int32_t)rds16(off_p + 4));
        gte_set_rot_core(g, tmp_mat);
        gte_set_trans_core(g, tmp_mat);
        gte_set_v0_i32_core(g, tmp_vec);
        gte_mvmva_vx_core(g, 0x88u, 1);
        gte_get_mac123_core(g, tmp_mat + 0x14);
        gte_set_trans_core(g, tmp_mat);
        uint32_t n = stream[1];
        stream += 2;
        do {
            uint32_t i0 = stream[0], i1 = stream[1], i2 = stream[2];
            stream += 3;
            gte_set_v012_core(g, verts + i0 * 8u, verts + i1 * 8u, verts + i2 * 8u);
            gte_rtpt_core(g);
            if (prev_sz0 > 0x7FFF) wr16(gptr(prev_p0), 0x7FFFu);
            if (prev_sz1 > 0x7FFF) wr16(gptr(prev_p1), 0x7FFFu);
            if (prev_sz2 > 0x7FFF) wr16(gptr(prev_p2), 0x7FFFu);
            prev_p0 = sz_va + i0 * 2u;
            prev_p1 = sz_va + i1 * 2u;
            prev_p2 = sz_va + i2 * 2u;
            gte_get_sxy012_core(g, sxy + i0 * 4u, sxy + i1 * 4u, sxy + i2 * 4u);
            prev_sz0 = (int32_t)rdu16(g + 0xBE);
            prev_sz1 = (int32_t)rdu16(g + 0xC0);
            prev_sz2 = (int32_t)rdu16(g + 0xC2);
            wr16(gptr(prev_p0), (uint16_t)prev_sz0);
            wr16(gptr(prev_p1), (uint16_t)prev_sz1);
            wr16(gptr(prev_p2), (uint16_t)prev_sz2);
            n--;
        } while (n != 0u);
    } while (stream[0] != 0xFFu);

    if (prev_sz0 > 0x7FFF) wr16(gptr(prev_p0), 0x7FFFu);
    if (prev_sz1 > 0x7FFF) wr16(gptr(prev_p1), 0x7FFFu);
    if (prev_sz2 > 0x7FFF) wr16(gptr(prev_p2), 0x7FFFu);
    g_esp += 4u;
}

/* ---- 3D Model Bone-Blended Skinning Vertex Loop (0x00434070 / 0x004351A0): cdecl, 4 args ---- */
static inline void skin_blend_verts_core(uint8_t *g, uint32_t sxy_va, uint32_t sz_va,
                                         uint32_t ctx_va, uint32_t stream_va, int clamp_y0) {
    const uint8_t *ctx    = gptr(ctx_va);
    uint32_t model_va     = rd32(ctx + 0x00);
    uint32_t mesh_va      = rd32(ctx + 0x04);
    uint32_t cam_mat_va   = rd32(ctx + 0x08);
    uint32_t tmp_mat_va   = rd32(ctx + 0x0C);
    uint32_t tmp_vec_va   = rd32(ctx + 0x10);
    uint32_t bones_va     = rd32(gptr(model_va + 0x108u));
    uint32_t offsets_va   = rd32(gptr(model_va + 0x11Cu));
    const uint8_t *verts  = gptr(rd32(gptr(mesh_va)));
    const uint8_t *cam_mat = gptr(cam_mat_va);
    uint8_t *tmp_mat      = gptr(tmp_mat_va);
    uint8_t *tmp_vec      = gptr(tmp_vec_va);
    uint8_t *sxy          = gptr(sxy_va);
    uint8_t *sz           = gptr(sz_va);
    const uint8_t *stream = gptr(stream_va);

    do {
        uint32_t b0 = stream[0];
        const uint8_t *bm0 = gptr(bones_va + b0 * 0xBCu + 0x40u);
        gte_set_rot_core(g, bm0);
        gte_set_trans_core(g, bm0);
        const uint8_t *off0 = gptr(offsets_va + b0 * 6u);
        wrs32(tmp_vec + 0, (int32_t)rds16(off0 + 0));
        wrs32(tmp_vec + 4, (int32_t)rds16(off0 + 2));
        wrs32(tmp_vec + 8, (int32_t)rds16(off0 + 4));
        gte_set_v0_i32_core(g, tmp_vec);
        gte_mvmva_vx_core(g, 0x88u, 1);
        gte_get_mac123_core(g, tmp_mat + 0x14);
        gte_set_trans_core(g, tmp_mat);

        uint32_t i0 = stream[2], i1 = stream[4], i2 = stream[6];
        gte_set_v012_core(g, verts + i0 * 8u, verts + i1 * 8u, verts + i2 * 8u);
        gte_mvmva_vx_core(g, 0x88u, 1); gte_get_ir123_sv_core(g, gptr(0x00A4ABA0u));
        gte_mvmva_vx_core(g, 0x90u, 1); gte_get_ir123_sv_core(g, gptr(0x00A4ABA8u));
        gte_mvmva_vx_core(g, 0x98u, 1); gte_get_ir123_sv_core(g, gptr(0x00A4ABB0u));

        uint32_t b1 = stream[1];
        const uint8_t *bm1 = gptr(bones_va + b1 * 0xBCu + 0x40u);
        gte_set_rot_core(g, bm1);
        gte_set_trans_core(g, bm1);
        const uint8_t *off1 = gptr(offsets_va + b1 * 6u);
        wrs32(tmp_vec + 0, (int32_t)rds16(off1 + 0));
        wrs32(tmp_vec + 4, (int32_t)rds16(off1 + 2));
        wrs32(tmp_vec + 8, (int32_t)rds16(off1 + 4));
        gte_set_v0_i32_core(g, tmp_vec);
        gte_mvmva_vx_core(g, 0x88u, 1);
        gte_get_mac123_core(g, tmp_mat + 0x14);
        gte_set_trans_core(g, tmp_mat);

        int16_t w0 = (int16_t)((uint32_t)stream[3] << 5);
        int16_t w1 = (int16_t)((uint32_t)stream[5] << 5);
        int16_t w2 = (int16_t)((uint32_t)stream[7] << 5);
        /* SetV0 preserves V1/V2 already loaded from bm0 pass */
        gte_set_v0_core(g, verts + i0 * 8u);
        gte_mvmva_vx_core(g, 0x88u, 1); gte_get_ir123_sv_core(g, gptr(0x00A4ABB8u));
        gte_mvmva_vx_core(g, 0x90u, 1); gte_get_ir123_sv_core(g, gptr(0x00A4ABC0u));
        gte_mvmva_vx_core(g, 0x98u, 1); gte_get_ir123_sv_core(g, gptr(0x00A4ABC8u));

        gte_lerp_00418780_core(g, 0x00A4ABA0u, 0x00A4ABB8u, (int16_t)(0x1000 - w0), w0, 0x00A4ABA0u);
        gte_lerp_00418780_core(g, 0x00A4ABA8u, 0x00A4ABC0u, (int16_t)(0x1000 - w1), w1, 0x00A4ABA8u);
        gte_lerp_00418780_core(g, 0x00A4ABB0u, 0x00A4ABC8u, (int16_t)(0x1000 - w2), w2, 0x00A4ABB0u);

        if (clamp_y0) {
            if (rds16(gptr(0x00A4ABA2u)) > 0) wrs16(gptr(0x00A4ABA2u), 0);
            if (rds16(gptr(0x00A4ABAAu)) > 0) wrs16(gptr(0x00A4ABAAu), 0);
            if (rds16(gptr(0x00A4ABB2u)) > 0) wrs16(gptr(0x00A4ABB2u), 0);
        }

        gte_set_rot_core(g, cam_mat);
        gte_set_trans_core(g, cam_mat);
        gte_set_v012_packed_core(g, gptr(0x00A4ABA0u));
        gte_rtpt_core(g);
        stream += 8;
        gte_get_sxy012_core(g, sxy + i0 * 4u, sxy + i1 * 4u, sxy + i2 * 4u);
        uint16_t z0 = rdu16(g + 0xBE), z1 = rdu16(g + 0xC0), z2 = rdu16(g + 0xC2);
        wr16(sz + i0 * 2u, z0 > 0x7FFFu ? 0x7FFFu : z0);
        wr16(sz + i1 * 2u, z1 > 0x7FFFu ? 0x7FFFu : z1);
        wr16(sz + i2 * 2u, z2 > 0x7FFFu ? 0x7FFFu : z2);
    } while (stream[0] != 0xFFu);
}

extern void __real_sub_00434070(void);
void __wrap_sub_00434070(void) {
    uint32_t obj_gte = rd32(gptr(0x5339A8u));
    uint8_t *g = gptr(obj_gte);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_00434070(); return; }
    const uint8_t *sp = gptr(g_esp);
    skin_blend_verts_core(g, rd32(sp + 4), rd32(sp + 8), rd32(sp + 12), rd32(sp + 16), 0);
    g_esp += 4u;
}

extern void __real_sub_004351A0(void);
void __wrap_sub_004351A0(void) {
    uint32_t obj_gte = rd32(gptr(0x5339A8u));
    uint8_t *g = gptr(obj_gte);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_004351A0(); return; }
    const uint8_t *sp = gptr(g_esp);
    skin_blend_verts_core(g, rd32(sp + 4), rd32(sp + 8), rd32(sp + 12), rd32(sp + 16), 1);
    g_esp += 4u;
}

/* ---- 3D Model Bone Normal Lighting Loop (0x00434360): cdecl, 4 args ---- */
extern void __real_sub_00434360(void);
void __wrap_sub_00434360(void) {
    uint32_t obj_gte = rd32(gptr(0x5339A8u));
    uint8_t *g = gptr(obj_gte);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_00434360(); return; }

    const uint8_t *sp = gptr(g_esp);
    uint32_t rgb_va    = rd32(sp + 4);
    uint32_t mat_va    = rd32(sp + 8);
    uint32_t ctx_va    = rd32(sp + 12);
    uint32_t stream_va = rd32(sp + 16);

    const uint8_t *ctx     = gptr(ctx_va);
    uint32_t model_va      = rd32(ctx + 0x00);
    uint32_t mesh_va       = rd32(ctx + 0x04);
    uint32_t bones_va      = rd32(gptr(model_va + 0x108u));
    const uint8_t *normals = gptr(rd32(gptr(mesh_va + 0x04u)));
    uint8_t *rgb           = gptr(rgb_va);
    const uint8_t *stream  = gptr(stream_va);

    gte_set_rgb_core(g, gptr(mat_va + 0x68u));
    gte_set_rot_core(g, gptr(0x0051B608u));

    do {
        uint32_t bone = stream[0];
        const uint8_t *bm = gptr(bones_va + bone * 0xBCu + 0x40u);
        uint8_t lmat[18];
        gte_set_ir123_col_core(g, bm + 0); gte_mvmva_vx_core(g, 0xA8u, 0); gte_get_ir123_col_core(g, lmat + 0);
        gte_set_ir123_col_core(g, bm + 2); gte_mvmva_vx_core(g, 0xA8u, 0); gte_get_ir123_col_core(g, lmat + 2);
        gte_set_ir123_col_core(g, bm + 4); gte_mvmva_vx_core(g, 0xA8u, 0); gte_get_ir123_col_core(g, lmat + 4);
        gte_set_light_core(g, lmat);
        uint32_t n = stream[1];
        stream += 2;
        do {
            uint32_t i0 = stream[0], i1 = stream[1], i2 = stream[2];
            stream += 3;
            gte_set_v012_core(g, normals + i0 * 8u, normals + i1 * 8u, normals + i2 * 8u);
            gte_ncct_core(g);
            gte_get_rgb012_core(g, rgb + i0 * 4u, rgb + i1 * 4u, rgb + i2 * 4u);
            n--;
        } while (n != 0u);
    } while (stream[0] != 0xFFu);

    g_esp += 4u;
}

/* ---- 3D Model Bone-Blended Normal Lighting Loop (0x00434730): cdecl, 4 args ---- */
extern void __real_sub_00434730(void);
void __wrap_sub_00434730(void) {
    uint32_t obj_gte = rd32(gptr(0x5339A8u));
    uint8_t *g = gptr(obj_gte);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_00434730(); return; }

    const uint8_t *sp = gptr(g_esp);
    uint32_t rgb_va    = rd32(sp + 4);
    uint32_t ctx_va    = rd32(sp + 12);
    uint32_t stream_va = rd32(sp + 16);

    const uint8_t *ctx     = gptr(ctx_va);
    uint32_t model_va      = rd32(ctx + 0x00);
    uint32_t mesh_va       = rd32(ctx + 0x04);
    uint32_t bones_va      = rd32(gptr(model_va + 0x108u));
    const uint8_t *normals = gptr(rd32(gptr(mesh_va + 0x04u)));
    uint8_t *rgb           = gptr(rgb_va);
    const uint8_t *stream  = gptr(stream_va);

    gte_set_light_core(g, gptr(0x0051B608u));

    do {
        uint32_t b0 = stream[0], b1 = stream[1];
        uint32_t i0 = stream[2], i1 = stream[4], i2 = stream[6];
        int16_t w0 = (int16_t)((uint32_t)stream[3] << 5);
        int16_t w1 = (int16_t)((uint32_t)stream[5] << 5);
        int16_t w2 = (int16_t)((uint32_t)stream[7] << 5);

        gte_set_rot_core(g, gptr(bones_va + b0 * 0xBCu + 0x40u));
        gte_set_v012_core(g, normals + i0 * 8u, normals + i1 * 8u, normals + i2 * 8u);
        gte_mvmva_vx_core(g, 0x88u, 0); gte_get_ir123_sv_core(g, gptr(0x00A4ABA0u));
        gte_mvmva_vx_core(g, 0x90u, 0); gte_get_ir123_sv_core(g, gptr(0x00A4ABA8u));
        gte_mvmva_vx_core(g, 0x98u, 0); gte_get_ir123_sv_core(g, gptr(0x00A4ABB0u));

        gte_set_rot_core(g, gptr(bones_va + b1 * 0xBCu + 0x40u));
        /* SetV0 preserves V1/V2 already loaded from b0 pass */
        gte_set_v0_core(g, normals + i0 * 8u);
        gte_mvmva_vx_core(g, 0x88u, 0); gte_get_ir123_sv_core(g, gptr(0x00A4ABB8u));
        gte_mvmva_vx_core(g, 0x90u, 0); gte_get_ir123_sv_core(g, gptr(0x00A4ABC0u));
        gte_mvmva_vx_core(g, 0x98u, 0); gte_get_ir123_sv_core(g, gptr(0x00A4ABC8u));

        gte_lerp_00418780_core(g, 0x00A4ABA0u, 0x00A4ABB8u, (int16_t)(0x1000 - w0), w0, 0x00A4ABA0u);
        gte_lerp_00418780_core(g, 0x00A4ABA8u, 0x00A4ABC0u, (int16_t)(0x1000 - w1), w1, 0x00A4ABA8u);
        gte_lerp_00418780_core(g, 0x00A4ABB0u, 0x00A4ABC8u, (int16_t)(0x1000 - w2), w2, 0x00A4ABB0u);

        gte_set_v012_packed_core(g, gptr(0x00A4ABA0u));
        stream += 8;
        gte_ncct_core(g);
        gte_get_rgb012_core(g, rgb + i0 * 4u, rgb + i1 * 4u, rgb + i2 * 4u);
    } while (stream[0] != 0xFFu);

    g_esp += 4u;
}

/* ---- 3D Model Textured Quad Packet Builder (0x00434AA0): cdecl, 4 args ---- */
extern void __real_sub_00434AA0(void);
void __wrap_sub_00434AA0(void) {
    uint32_t obj_gte = rd32(gptr(0x5339A8u));
    uint8_t *g = gptr(obj_gte);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_00434AA0(); return; }

    const uint8_t *sp = gptr(g_esp);
    uint32_t arg0   = rd32(sp + 4);
    uint32_t out_va = rd32(sp + 8);
    uint32_t sxy_va = rd32(sp + 12);
    uint32_t sz_va  = rd32(sp + 16);

    const uint8_t *a0 = gptr(arg0);
    uint32_t mesh_va  = rd32(a0 + 0x00);
    uint32_t count    = rd32(gptr(mesh_va + 0x14u)) >> 16;
    if (count == 0u) {
        g_eax = out_va;
        g_esp += 4u;
        return;
    }

    const uint8_t *poly = gptr(rd32(gptr(mesh_va + 0x10u)));
    uint8_t *ot         = gptr(rd32(a0 + 0x08u));
    const uint32_t *rgb = (const uint32_t *)(const void *)gptr(rd32(a0 + 0x0Cu));
    const uint32_t *sxy = (const uint32_t *)(const void *)gptr(sxy_va);
    const int16_t  *sz  = (const int16_t  *)(const void *)gptr(sz_va);

    do {
        uint32_t w0 = rd32(poly + 0x08);
        uint32_t w1 = rd32(poly + 0x0C);
        int32_t i0 = (int32_t)((w0 >> 16) & 0xFFu);
        int32_t i1 = (int32_t)w0 >> 24;
        int32_t i2 = (int32_t)((w1 >> 16) & 0xFFu);
        int32_t i3 = (int32_t)w1 >> 24;

        wr32(g + 0xB0, sxy[i0]);
        wr32(g + 0xB4, sxy[i1]);
        wr32(g + 0xB8, sxy[i2]);

        if (gte_nclip_core(g) > 0) {
            int32_t zsum = (int32_t)sz[i3] + (int32_t)sz[i2] + (int32_t)sz[i1] + (int32_t)sz[i0];
            uint8_t *out = gptr(out_va);
            wr32(out + 0x2C, sxy[i3]);
            wr32(out + 0x04, rgb[i0] | 0x3C000000u);
            wr32(out + 0x10, rgb[i1]);
            wr32(out + 0x1C, rgb[i2]);
            wr32(out + 0x28, rgb[i3]);
            wr32(out + 0x0C, rd32(poly + 0x00));
            wr32(out + 0x18, rd32(poly + 0x04));
            wr32(out + 0x24, w0);
            wr32(out + 0x30, w1);
            gte_get_sxy012_poly_core(g, out);
            if ((int32_t)(zsum & 0xFFFFFF80u) > 0x20000) zsum = 0x1FF80;
            uint32_t ot_off = (uint32_t)(zsum >> 7) * 4u;
            uint32_t old = rd32(ot + ot_off);
            wr32(ot + ot_off, out_va & 0xFFFFFFFCu);
            wr32(out + 0x00, old | 3u);
            out_va += 0x68u;
        }
        poly += 0x10;
        count--;
    } while (count != 0u);

    g_eax = out_va;
    g_esp += 4u;
}

/* ---- 3D Model Ground-Clamped Bone Vertex Loop (0x00434C20): cdecl, 4 args ---- */
extern void __real_sub_00434C20(void);
void __wrap_sub_00434C20(void) {
    uint32_t obj_gte = rd32(gptr(0x5339A8u));
    uint8_t *g = gptr(obj_gte);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_00434C20(); return; }

    const uint8_t *sp = gptr(g_esp);
    uint32_t sxy_va    = rd32(sp + 4);
    uint32_t sz_va     = rd32(sp + 8);
    uint32_t ctx_va    = rd32(sp + 12);
    uint32_t stream_va = rd32(sp + 16);

    const uint8_t *ctx     = gptr(ctx_va);
    uint32_t model_va      = rd32(ctx + 0x00);
    uint32_t mesh_va       = rd32(ctx + 0x04);
    uint32_t cam_mat_va    = rd32(ctx + 0x08);
    uint32_t tmp_mat_va    = rd32(ctx + 0x0C);
    uint32_t tmp_vec_va    = rd32(ctx + 0x10);
    uint32_t bones_va      = rd32(gptr(model_va + 0x108u));
    uint32_t offsets_va    = rd32(gptr(model_va + 0x11Cu));
    const uint8_t *verts   = gptr(rd32(gptr(mesh_va)));
    const uint8_t *cam_mat = gptr(cam_mat_va);
    uint8_t *tmp_mat       = gptr(tmp_mat_va);
    uint8_t *tmp_vec       = gptr(tmp_vec_va);
    uint8_t *sxy           = gptr(sxy_va);
    const uint8_t *stream  = gptr(stream_va);

    int32_t prev_sz0 = 0, prev_sz1 = 0, prev_sz2 = 0;
    uint32_t prev_p0 = 0, prev_p1 = 0, prev_p2 = 0;

    do {
        uint32_t bone = stream[0];
        memcpy(tmp_mat, gptr(bones_va + bone * 0xBCu + 0x40u), 32);
        gte_set_rot_core(g, tmp_mat);
        gte_set_trans_core(g, tmp_mat);
        const uint8_t *off_p = gptr(offsets_va + bone * 6u);
        wrs32(tmp_vec + 0, (int32_t)rds16(off_p + 0));
        wrs32(tmp_vec + 4, (int32_t)rds16(off_p + 2));
        wrs32(tmp_vec + 8, (int32_t)rds16(off_p + 4));
        gte_set_v0_i32_core(g, tmp_vec);
        gte_mvmva_vx_core(g, 0x88u, 1);
        gte_get_mac123_core(g, tmp_mat + 0x14);
        uint32_t n = stream[1];
        stream += 2;
        do {
            uint32_t i0 = stream[0], i1 = stream[1], i2 = stream[2];
            stream += 3;
            gte_set_rot_core(g, tmp_mat);
            gte_set_trans_core(g, tmp_mat);
            gte_set_v012_core(g, verts + i0 * 8u, verts + i1 * 8u, verts + i2 * 8u);
            uint8_t tmp[24] = {0};
            gte_mvmva_vx_core(g, 0x88u, 1); gte_get_ir123_sv_core(g, tmp + 0);
            gte_mvmva_vx_core(g, 0x90u, 1); gte_get_ir123_sv_core(g, tmp + 8);
            gte_mvmva_vx_core(g, 0x98u, 1); gte_get_ir123_sv_core(g, tmp + 16);
            if (rds16(tmp + 2)  > 0) wrs16(tmp + 2,  0);
            if (rds16(tmp + 10) > 0) wrs16(tmp + 10, 0);
            if (rds16(tmp + 18) > 0) wrs16(tmp + 18, 0);
            gte_set_v012_packed_core(g, tmp);
            gte_set_rot_core(g, cam_mat);
            gte_set_trans_core(g, cam_mat);
            gte_rtpt_core(g);
            if (prev_sz0 > 0x7FFF) wr16(gptr(prev_p0), 0x7FFFu);
            if (prev_sz1 > 0x7FFF) wr16(gptr(prev_p1), 0x7FFFu);
            if (prev_sz2 > 0x7FFF) wr16(gptr(prev_p2), 0x7FFFu);
            prev_p0 = sz_va + i0 * 2u;
            prev_p1 = sz_va + i1 * 2u;
            prev_p2 = sz_va + i2 * 2u;
            gte_get_sxy012_core(g, sxy + i0 * 4u, sxy + i1 * 4u, sxy + i2 * 4u);
            prev_sz0 = (int32_t)rdu16(g + 0xBE);
            prev_sz1 = (int32_t)rdu16(g + 0xC0);
            prev_sz2 = (int32_t)rdu16(g + 0xC2);
            wr16(gptr(prev_p0), (uint16_t)prev_sz0);
            wr16(gptr(prev_p1), (uint16_t)prev_sz1);
            wr16(gptr(prev_p2), (uint16_t)prev_sz2);
            n--;
        } while (n != 0u);
    } while (stream[0] != 0xFFu);

    if (prev_sz0 > 0x7FFF) wr16(gptr(prev_p0), 0x7FFFu);
    if (prev_sz1 > 0x7FFF) wr16(gptr(prev_p1), 0x7FFFu);
    if (prev_sz2 > 0x7FFF) wr16(gptr(prev_p2), 0x7FFFu);
    g_esp += 4u;
}

/* ---- 3D Model Vertex Transform / RTPT Loop (0x00431800): cdecl, 3 args ---- */
extern void __real_sub_00431800(void);
void __wrap_sub_00431800(void) {
    uint32_t obj_gte = rd32(gptr(0x5339A8u));
    uint8_t *g = gptr(obj_gte);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_00431800(); return; }

    const uint8_t *sp = gptr(g_esp);
    uint32_t sxy_va  = rd32(sp + 4);
    uint32_t sz_va   = rd32(sp + 8);
    uint32_t mesh_va = rd32(sp + 12);

    const uint8_t *verts = gptr(rd32(gptr(mesh_va)));
    uint32_t count = rd32(gptr(mesh_va + 8u)) >> 16;
    uint32_t *sxy = (uint32_t *)(void *)gptr(sxy_va);
    uint16_t *sz  = (uint16_t *)(void *)gptr(sz_va);

    do {
        memcpy(g + 0x88, verts, 24);
        verts += 24;
        gte_rtpt_core(g);
        uint16_t z1 = rdu16(g + 0xBE);
        uint16_t z2 = rdu16(g + 0xC0);
        uint16_t z3 = rdu16(g + 0xC2);
        sz[0] = z1 > 0x7FFFu ? 0x7FFFu : z1;
        sz[1] = z2 > 0x7FFFu ? 0x7FFFu : z2;
        sz[2] = z3 > 0x7FFFu ? 0x7FFFu : z3;
        sz += 3;
        sxy[0] = rd32(g + 0xB0);
        sxy[1] = rd32(g + 0xB4);
        sxy[2] = rd32(g + 0xB8);
        sxy += 3;
        count--;
    } while (count != 0);

    g_esp += 4u;
}


/* ---- 3D Model Lit Triangle Loop (0x00431F60): cdecl, 4 args ---- */
extern void __real_sub_00431F60(void);
void __wrap_sub_00431F60(void) {
    uint32_t obj_gte = rd32(gptr(0x5339A8u));
    uint8_t *g = gptr(obj_gte);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_00431F60(); return; }

    const uint8_t *sp = gptr(g_esp);
    uint32_t arg0   = rd32(sp + 4);
    uint32_t out_va = rd32(sp + 8);
    uint32_t sxy_va = rd32(sp + 12);
    uint32_t sz_va  = rd32(sp + 16);

    uint32_t mesh_va = rd32(gptr(arg0));
    uint32_t count   = rd32(gptr(mesh_va + 0x14u)) & 0xFFFFu;
    if (count == 0) {
        g_eax = out_va;
        g_esp += 4u;
        return;
    }

    const uint8_t *normals = gptr(rd32(gptr(mesh_va + 0x04u)));
    const uint8_t *poly    = gptr(rd32(gptr(mesh_va + 0x0Cu)));
    uint32_t ot_va         = rd32(gptr(arg0 + 0x08u));
    const uint32_t *sxy    = (const uint32_t *)(const void *)gptr(sxy_va);
    const int16_t  *sz     = (const int16_t  *)(const void *)gptr(sz_va);

    wr32(g + 0xA0, rd32(gptr(arg0 + 0x04u)));

    uint8_t *out = gptr(out_va);
    for (uint32_t k = 0; k < count; k++, poly += 12) {
        uint32_t w0 = rd32(poly + 0);
        uint32_t w1 = rd32(poly + 4);
        uint32_t w2 = rd32(poly + 8);
        int32_t i0 = (int32_t)w1 >> 24;
        int32_t i1 = (int32_t)((w2 >> 16) & 0xFFu);
        int32_t i2 = (int32_t)w2 >> 24;

        uint32_t s0 = sxy[i0];
        uint32_t s1 = sxy[i1];
        uint32_t s2 = sxy[i2];
        wr32(g + 0xB0, s0);
        wr32(g + 0xB4, s1);
        wr32(g + 0xB8, s2);

        if (gte_nclip_core(g) <= 0) continue;

        wr16(g + 0xBE, (uint16_t)sz[i0]);
        wr16(g + 0xC0, (uint16_t)sz[i1]);
        wr16(g + 0xC2, (uint16_t)sz[i2]);
        uint32_t otz = gte_avsz3_core(g);

        wr32(out + 0x08, s0);
        wr32(out + 0x14, s1);
        wr32(out + 0x20, s2);

        const uint8_t *n0 = normals + (ptrdiff_t)i0 * 8;
        const uint8_t *n1 = normals + (ptrdiff_t)i1 * 8;
        const uint8_t *n2 = normals + (ptrdiff_t)i2 * 8;
        wr32(g + 0x88, rd32(n0)); wr32(g + 0x8C, rd32(n0 + 4));
        wr32(g + 0x90, rd32(n1)); wr32(g + 0x94, rd32(n1 + 4));
        wr32(g + 0x98, rd32(n2)); wr32(g + 0x9C, rd32(n2 + 4));
        gte_ncct_core(g);

        wr32(out + 0x0C, w0);
        wr32(out + 0x18, w1 & 0x00FFFFFFu);
        wr32(out + 0x24, w2);

        uint32_t ot_slot_va = ot_va + (otz >> 3) * 4u;
        uint8_t *ot_slot = gptr(ot_slot_va);
        uint32_t prev = rd32(ot_slot);
        wr32(ot_slot, out_va & 0xFFFFFFFCu);
        wr32(out, prev | 3u);

        wr32(out + 0x04, rd32(g + 0xC4));
        wr32(out + 0x10, rd32(g + 0xC8));
        wr32(out + 0x1C, rd32(g + 0xCC));

        out_va += 0x68u;
        out += 0x68;
    }

    g_eax = out_va;
    g_esp += 4u;
}


/* ---- 3D Model Pre-Lit Triangle Loop (0x00434940): cdecl, 4 args ---- */
extern void __real_sub_00434940(void);
void __wrap_sub_00434940(void) {
    uint32_t obj_gte = rd32(gptr(0x5339A8u));
    uint8_t *g = gptr(obj_gte);
    if (__builtin_expect(rd32(g) != GTE_VTBL_VA, 0)) { __real_sub_00434940(); return; }

    const uint8_t *sp = gptr(g_esp);
    uint32_t arg0   = rd32(sp + 4);
    uint32_t out_va = rd32(sp + 8);
    uint32_t sxy_va = rd32(sp + 12);
    uint32_t sz_va  = rd32(sp + 16);

    uint32_t mesh_va = rd32(gptr(arg0));
    uint32_t count   = rd32(gptr(mesh_va + 0x14u)) & 0xFFFFu;
    if (count == 0) {
        g_eax = out_va;
        g_esp += 4u;
        return;
    }

    const uint8_t  *poly = gptr(rd32(gptr(mesh_va + 0x0Cu)));
    uint32_t ot_va       = rd32(gptr(arg0 + 0x08u));
    const uint32_t *col  = (const uint32_t *)(const void *)gptr(rd32(gptr(arg0 + 0x0Cu)));
    const uint32_t *sxy  = (const uint32_t *)(const void *)gptr(sxy_va);
    const int16_t  *sz   = (const int16_t  *)(const void *)gptr(sz_va);

    uint8_t *out = gptr(out_va);
    for (uint32_t k = 0; k < count; k++, poly += 12) {
        uint32_t w0 = rd32(poly + 0);
        uint32_t w1 = rd32(poly + 4);
        uint32_t w2 = rd32(poly + 8);
        int32_t i0 = (int32_t)w1 >> 24;
        int32_t i1 = (int32_t)((w2 >> 16) & 0xFFu);
        int32_t i2 = (int32_t)w2 >> 24;

        uint32_t s0 = sxy[i0];
        uint32_t s1 = sxy[i1];
        uint32_t s2 = sxy[i2];
        wr32(g + 0xB0, s0);
        wr32(g + 0xB4, s1);
        wr32(g + 0xB8, s2);

        if (gte_nclip_core(g) <= 0) continue;

        wr16(g + 0xBE, (uint16_t)sz[i0]);
        wr16(g + 0xC0, (uint16_t)sz[i1]);
        wr16(g + 0xC2, (uint16_t)sz[i2]);
        uint32_t otz = gte_avsz3_core(g);
        if ((int32_t)(otz & 0xFFFFFFF8u) > 0x2000) otz = 0x1FF8u;

        wr32(out + 0x04, col[i0] | 0x34000000u);
        wr32(out + 0x10, col[i1]);
        wr32(out + 0x1C, col[i2]);
        wr32(out + 0x0C, w0);
        wr32(out + 0x18, w1 & 0x00FFFFFFu);
        wr32(out + 0x24, w2);
        wr32(out + 0x08, s0);
        wr32(out + 0x14, s1);
        wr32(out + 0x20, s2);

        uint32_t ot_slot_va = ot_va + (otz >> 3) * 4u;
        uint8_t *ot_slot = gptr(ot_slot_va);
        uint32_t prev = rd32(ot_slot);
        wr32(ot_slot, out_va & 0xFFFFFFFCu);
        wr32(out, prev | 3u);

        out_va += 0x68u;
        out += 0x68;
    }

    g_eax = out_va;
    g_esp += 4u;
}


/* ---- UV Atlas Coordinate Transform (0x00412010): thiscall, ret 0xc ---- */
static inline void uv_atlas_00412010_core(uint32_t self_va, int32_t page, uint32_t verts_va, int32_t count) {
    uint32_t ent_va = rd32(gptr(self_va + 4u + (uint32_t)(page * 4)));
    if (ent_va != 0 && count > 0) {
        const uint8_t *ent = gptr(ent_va);
        int32_t grid = rds32(ent + 0x9C);
        int32_t idx  = page - rds32(ent + 0x98);
        float bias;
        memcpy(&bias, gptr(self_va + 0x108u), 4);
        float inv_grid = 1.0f / (float)grid;
        float scale = (1.0f / 256.0f) * inv_grid;
        float off_u = (float)(idx % grid) * inv_grid;
        float off_v = (float)(idx / grid) * inv_grid;

        uint8_t *p = gptr(verts_va + 0x18u);
        for (int32_t i = 0; i < count; i++, p += 32) {
            float u, v;
            memcpy(&u, p, 4);
            memcpy(&v, p + 4, 4);
            u = (u + bias) * scale + off_u;
            v = (v + bias) * scale + off_v;
            memcpy(p, &u, 4);
            memcpy(p + 4, &v, 4);
        }
    }
}

void __wrap_sub_00412010(void) {
    const uint8_t *sp = gptr(g_esp);
    int32_t  page     = rds32(sp + 4);
    uint32_t verts_va = rd32(sp + 8);
    int32_t  count    = rds32(sp + 12);
    uv_atlas_00412010_core(g_ecx, page, verts_va, count);
    g_esp += 16u;
}

/* ---- D3D6 Fast State+Draw Flush (0x00412D50) & Hardware RevSub (0x00412DC0) ---- */
extern void hle_d3d_fast_set_rs(uint32_t dev_va, uint32_t s, uint32_t v);
extern void hle_d3d_fast_set_tex(uint32_t dev_va, uint32_t stage, uint32_t tex_va);
extern void hle_d3d_fast_set_tss(uint32_t dev_va, uint32_t stage, uint32_t ty, uint32_t v);
extern void hle_d3d_fast_draw_prim(uint32_t dev_va, uint32_t type, uint32_t fvf,
                                   const uint8_t *verts, uint32_t nverts);

static inline void d3d_apply_state_00412AC0(uint8_t *self) {
    uint32_t dev_va = rd32(self);
    uint32_t flags  = rd32(self + 0x8094);
    switch (flags & 0x70u) {
    case 0x00u: wr32(self + 0x80A0, 1u); wr32(self + 0x80A8, 1u); break;
    case 0x10u: wr32(self + 0x80A0, 2u); wr32(self + 0x80A8, 0u); break;
    case 0x20u: wr32(self + 0x80A0, 1u); wr32(self + 0x80A8, 2u); break;
    case 0x30u: wr32(self + 0x80A0, 1u); wr32(self + 0x80A8, 3u); break;
    case 0x40u: wr32(self + 0x80A0, 1u); wr32(self + 0x80A8, 4u); break;
    default: break;
    }

    uint32_t tex = rd32(self + 0x808C);
    uint32_t filt = ((flags & 1u) != 0u) ? 2u : 1u;
    wr32(self + 0x8098, filt);

    if (tex != rd32(self + 0x8090) && tex != 0u) {
        hle_d3d_fast_set_tex(dev_va, 0u, tex);
        wr32(self + 0x8090, tex);
    }

    if (filt != rd32(self + 0x809C)) {
        uint32_t fv = (filt == 1u) ? 2u : 1u;
        hle_d3d_fast_set_tss(dev_va, 0u, 0x11u, fv);
        hle_d3d_fast_set_tss(dev_va, 0u, 0x10u, fv);
        wr32(self + 0x809C, filt);
    }

    uint32_t b_en = rd32(self + 0x80A0);
    if (b_en != rd32(self + 0x80A4)) {
        if (b_en == 1u)      hle_d3d_fast_set_rs(dev_va, 0x1Bu, 1u);
        else if (b_en == 2u) hle_d3d_fast_set_rs(dev_va, 0x1Bu, 0u);
        wr32(self + 0x80A4, b_en);
    }

    uint32_t bmode = rd32(self + 0x80A8);
    if (bmode != rd32(self + 0x80AC)) {
        switch (bmode) {
        case 1u:
            hle_d3d_fast_set_rs(dev_va, 19u, 5u);
            hle_d3d_fast_set_rs(dev_va, 20u, 6u);
            hle_d3d_fast_set_rs(dev_va, 171u, 1u);
            break;
        case 2u:
            hle_d3d_fast_set_rs(dev_va, 19u, 5u);
            hle_d3d_fast_set_rs(dev_va, 20u, 2u);
            hle_d3d_fast_set_rs(dev_va, 171u, 1u);
            break;
        case 3u:
            hle_d3d_fast_set_rs(dev_va, 19u, 5u);
            hle_d3d_fast_set_rs(dev_va, 20u, 2u);
            hle_d3d_fast_set_rs(dev_va, 171u, 3u); /* hardware GL_FUNC_REVERSE_SUBTRACT */
            break;
        case 4u:
            hle_d3d_fast_set_rs(dev_va, 19u, 10u);
            hle_d3d_fast_set_rs(dev_va, 20u, 1u);
            hle_d3d_fast_set_rs(dev_va, 171u, 1u);
            break;
        default:
            hle_d3d_fast_set_rs(dev_va, 171u, 1u);
            break;
        }
        wr32(self + 0x80AC, bmode);
    }

    uint32_t spec = rd32(self + 0x80B0);
    if (spec != rd32(self + 0x80B4)) {
        if (spec == 1u)      hle_d3d_fast_set_rs(dev_va, 0x1Du, 0u);
        else if (spec == 2u) hle_d3d_fast_set_rs(dev_va, 0x1Du, 1u);
        wr32(self + 0x80B4, spec);
    }
}

static inline void d3d_flush_00412D50_core(uint32_t self_va) {
    uint8_t *self = gptr(self_va);
    if (rd32(self + 0x8084) == 0u) return;
    d3d_apply_state_00412AC0(self);
    uint32_t dev_va = rd32(self);
    uint32_t nverts = rd32(self + 0x8088);
    if (rd32(self + 0x80A8) == 3u) {
        /* 1-pass hardware GL_FUNC_REVERSE_SUBTRACT (dst - src * srcAlpha):
         * replaces D3D6's 3-pass AABB invert/add/invert + 4x floor() hack. */
        hle_d3d_fast_set_rs(dev_va, 19u, 5u);
        hle_d3d_fast_set_rs(dev_va, 20u, 2u);
        hle_d3d_fast_set_rs(dev_va, 171u, 3u);
        hle_d3d_fast_draw_prim(dev_va, 4u, 0x1C4u, self + 4, nverts);
        hle_d3d_fast_set_rs(dev_va, 171u, 1u);
        wr32(self + 0x80AC, 0u);
        wr32(self + 0x80B0, 1u);
        wr32(self + 0x8170, rd32(self + 0x8170) + 1u);
        return;
    }
    hle_d3d_fast_draw_prim(dev_va, 4u, 0x1C4u, self + 4, nverts);
    wr32(self + 0x80B0, 1u);
    wr32(self + 0x8170, rd32(self + 0x8170) + 1u);
}

void __wrap_sub_00412D50(void) {
    d3d_flush_00412D50_core(g_ecx);
    g_esp += 4u;
}

void __wrap_sub_00412DC0(void) {
    uint8_t *self = gptr(g_ecx);
    uint32_t dev_va = rd32(self);
    uint32_t tex = rd32(self + 0x808C);
    if (tex != 0u && tex != rd32(self + 0x8090)) {
        hle_d3d_fast_set_tex(dev_va, 0u, tex);
        wr32(self + 0x8090, tex);
    }
    hle_d3d_fast_set_rs(dev_va, 19u, 5u);
    hle_d3d_fast_set_rs(dev_va, 20u, 2u);
    hle_d3d_fast_set_rs(dev_va, 171u, 3u);
    hle_d3d_fast_draw_prim(dev_va, 4u, 0x1C4u, self + 4, rd32(self + 0x8088));
    hle_d3d_fast_set_rs(dev_va, 171u, 1u);
    wr32(self + 0x80AC, 0u);
    wr32(self + 0x8170, rd32(self + 0x8170) + 1u);
    g_esp += 4u;
}

/* ---- D3D6 Vertex Staging Buffer Append (0x00412940): thiscall, ret 0x10 ---- */
static inline void d3d_stage_00412940_core(uint32_t self_va, uint32_t verts_va,
                                           int32_t nverts, uint32_t tex_id, uint32_t flags) {
    uint8_t *self = gptr(self_va);
    /* vita_present.c forces GL_NEAREST on all textures, so canonicalizing filter bit 0
     * eliminates redundant staging flushes between 3D polys and 2D sprite masks. */
    flags |= 1u;
    if (rd32(self + 0x8154) != 0) {
        if ((flags & 0x70u) == 0) flags = (flags & 0xFFFFFF9Fu) | 0x10u;
        else if ((flags & 0x70u) != 0x10u) return;
    }

    int32_t ntris = nverts - 2;
    if (rd32(self + 0x8084) != 2u || rd32(self + 0x808C) != tex_id ||
        rd32(self + 0x8094) != flags || (int32_t)rd32(self + 0x8088) + ntris * 3 > 0x400) {
        d3d_flush_00412D50_core(self_va);
        wr32(self + 0x8084, 2u);
        wr32(self + 0x8088, 0u);
        wr32(self + 0x808C, tex_id);
        wr32(self + 0x8094, flags);
    }

    if (rd32(self + 0x80B0) == 1u && nverts > 0) {
        const uint8_t *vp = gptr(verts_va + 20u);
        for (int32_t i = 0; i < nverts; i++, vp += 32) {
            if (rd32(vp) != 0) {
                wr32(self + 0x80B0, 2u);
                break;
            }
        }
    }

    int keep_spec = (rd32(self + 0x80B0) == 2u);
    if (keep_spec && rd32(self + 0x815C) != 0 && (flags & 0x70u) != 0x10u)
        keep_spec = 0;

    if (ntris > 0) {
        uint32_t cur = rd32(self + 0x8088);
        const uint8_t *src = gptr(verts_va);
        for (int32_t t = 0; t < ntris; t++) {
            uint8_t *dst = self + 4 + cur * 32u;
            memcpy(dst, src, 96);
            if (!keep_spec) {
                wr32(dst + 0x14, 0u);
                wr32(dst + 0x34, 0u);
                wr32(dst + 0x54, 0u);
            }
            src += 32;
            cur += 3u;
        }
        wr32(self + 0x8088, cur);
        wr32(self + 0x816C, rd32(self + 0x816C) + (uint32_t)ntris);
    }
}

void __wrap_sub_00412940(void) {
    const uint8_t *sp = gptr(g_esp);
    uint32_t verts_va = rd32(sp + 4);
    int32_t  nverts   = rds32(sp + 8);
    uint32_t tex_id   = rd32(sp + 12);
    uint32_t flags    = rd32(sp + 16);
    d3d_stage_00412940_core(g_ecx, verts_va, nverts, tex_id, flags);
    g_esp += 20u;
}

/* ---- ROFS Archive XOR Decrypt (0x00422A10): stdcall, ret 0x10 ---- */
static uint32_t rofs_xor_00422A10_core(uint8_t *buf, uint32_t rng, int32_t start, int32_t end) {
    static const int32_t k_tbl[64] = {
        0x0e6, 0x1a4, 0x0e6, 0x1c5, 0x130, 0x0e8, 0x3db, 0x08b,
        0x141, 0x18e, 0x3ae, 0x139, 0x0f0, 0x27a, 0x2c9, 0x1b0,
        0x1f7, 0x081, 0x138, 0x285, 0x25a, 0x15b, 0x30f, 0x335,
        0x2e4, 0x1f6, 0x143, 0x0d1, 0x337, 0x385, 0x07b, 0x0c6,
        0x335, 0x141, 0x186, 0x2a1, 0x24d, 0x342, 0x1fb, 0x3e5,
        0x1b0, 0x06d, 0x140, 0x0c0, 0x386, 0x16b, 0x20b, 0x09a,
        0x241, 0x0de, 0x15e, 0x35a, 0x25b, 0x154, 0x068, 0x2e8,
        0x321, 0x071, 0x1b0, 0x232, 0x2d9, 0x263, 0x164, 0x290
    };

    rng = rng * 0x5D588B65u + 0x8000000Bu;
    uint32_t key = (rng >> 24) & 0xFFu;
    rng = rng * 0x5D588B65u + 0x8000000Bu;
    uint32_t idx = ((rng >> 24) & 0xFFu) % 0x3Fu;

    int32_t len = end - start;
    int32_t run = 0;
    for (int32_t i = 0; i < len; i++) {
        if (run > k_tbl[idx]) {
            rng = rng * 0x5D588B65u + 0x8000000Bu;
            idx = ((rng >> 24) & 0xFFu) % 0x3Fu;
            rng = rng * 0x5D588B65u + 0x8000000Bu;
            key = (rng >> 24) & 0xFFu;
            run = 0;
        }
        buf[i] ^= (uint8_t)key;
        run++;
    }
    return key;
}

void __wrap_sub_00422A10(void) {
    const uint8_t *sp = gptr(g_esp);
    g_eax = rofs_xor_00422A10_core(gptr(rd32(sp + 4)), rd32(sp + 8), rds32(sp + 12), rds32(sp + 16));
    g_esp += 20u;
}

/* ---- ROFS Archive LZSS Decompressor (0x004232A0): cdecl, 3 args ---- */
static void rofs_lzss_004232A0_core(uint8_t *dst, const uint8_t *src, uint32_t rem) {
    if (rem == 0) return;

    uint8_t win[4352];
    for (int i = 0; i < 256; i++) memset(win + i * 16, i, 16);
    memset(win + 4096, 0, 256);

    uint32_t bit = 0;
    uint32_t wpos = 0;
    while (rem != 0) {
        bit++;
        uint32_t u8 = ((uint32_t)src[0]) << bit;
        uint8_t  b2 = (uint8_t)(src[1] >> (8u - bit));
        uint8_t  b7 = (uint8_t)u8 | b2;
        if (bit == 8u) {
            bit = 0;
            src += 2;
        } else {
            src += 1;
        }
        if ((u8 & 0x100u) == 0) {
            *dst++ = b7;
            win[wpos++] = b7;
            rem--;
        } else {
            uint8_t b = (uint8_t)((src[0] << bit) | (src[1] >> (8u - bit)));
            src += 1;
            uint32_t mlen = (uint32_t)(b & 0x0Fu) + 2u;
            uint32_t moff = (uint32_t)(b >> 4) | ((uint32_t)b7 << 4);
            memcpy(dst, win + moff, mlen);
            memcpy(win + wpos, dst, mlen);
            dst += mlen;
            wpos += mlen;
            rem -= mlen;
        }
        if (wpos > 0xFFFu) wpos = 0;
    }
}

void __wrap_sub_004232A0(void) {
    const uint8_t *sp = gptr(g_esp);
    rofs_lzss_004232A0_core(gptr(rd32(sp + 4)), gptr(rd32(sp + 8)), rd32(sp + 12));
    g_esp += 4u;
}


/* ---- IJG libjpeg 6b jpeg_idct_float (0x005064D0): cdecl ---- */
static inline void idct_float_core(uint32_t cinfo_va, uint32_t compptr_va, uint32_t coef_va,
                                   uint32_t output_buf_va, uint32_t output_col) {
    const uint8_t *range_limit = gptr(rd32(gptr(cinfo_va + 0x140)) + 0x80u);
    const float *quantptr      = (const float *)(const void *)gptr(rd32(gptr(compptr_va + 0x50)));
    const int16_t *inptr       = (const int16_t *)(const void *)gptr(coef_va);
    const uint32_t *out_rows   = (const uint32_t *)(const void *)gptr(output_buf_va);

    float workspace[64];
    float *wsptr = workspace;

    /* Pass 1: process columns */
    for (int ctr = 0; ctr < 8; ctr++, inptr++, quantptr++, wsptr++) {
        if ((inptr[8] | inptr[16] | inptr[24] | inptr[32] | inptr[40] | inptr[48] | inptr[56]) == 0) {
            float dcval = (float)inptr[0] * quantptr[0];
            wsptr[0]  = dcval; wsptr[8]  = dcval; wsptr[16] = dcval; wsptr[24] = dcval;
            wsptr[32] = dcval; wsptr[40] = dcval; wsptr[48] = dcval; wsptr[56] = dcval;
            continue;
        }
        float tmp0 = (float)inptr[0]  * quantptr[0];
        float tmp1 = (float)inptr[16] * quantptr[16];
        float tmp2 = (float)inptr[32] * quantptr[32];
        float tmp3 = (float)inptr[48] * quantptr[48];

        float tmp10 = tmp0 + tmp2;
        float tmp11 = tmp0 - tmp2;
        float tmp13 = tmp1 + tmp3;
        float tmp12 = (tmp1 - tmp3) * 1.414213562f - tmp13;

        tmp0 = tmp10 + tmp13;
        tmp3 = tmp10 - tmp13;
        tmp1 = tmp11 + tmp12;
        tmp2 = tmp11 - tmp12;

        float tmp4 = (float)inptr[8]  * quantptr[8];
        float tmp5 = (float)inptr[24] * quantptr[24];
        float tmp6 = (float)inptr[40] * quantptr[40];
        float tmp7 = (float)inptr[56] * quantptr[56];

        float z13 = tmp6 + tmp5;
        float z10 = tmp6 - tmp5;
        float z11 = tmp4 + tmp7;
        float z12 = tmp4 - tmp7;

        tmp7 = z11 + z13;
        tmp11 = (z11 - z13) * 1.414213562f;

        float z5 = (z10 + z12) * 1.847759065f;
        tmp10 = 1.082392200f * z12 - z5;
        tmp12 = -2.613125930f * z10 + z5;

        tmp6 = tmp12 - tmp7;
        tmp5 = tmp11 - tmp6;
        tmp4 = tmp10 + tmp5;

        wsptr[0]  = tmp0 + tmp7;
        wsptr[56] = tmp0 - tmp7;
        wsptr[8]  = tmp1 + tmp6;
        wsptr[48] = tmp1 - tmp6;
        wsptr[16] = tmp2 + tmp5;
        wsptr[40] = tmp2 - tmp5;
        wsptr[32] = tmp3 + tmp4;
        wsptr[24] = tmp3 - tmp4;
    }

    /* Pass 2: process rows */
    wsptr = workspace;
    for (int ctr = 0; ctr < 8; ctr++, wsptr += 8) {
        uint8_t *outptr = gptr(out_rows[ctr] + output_col);
        float tmp10 = wsptr[0] + wsptr[4];
        float tmp11 = wsptr[0] - wsptr[4];
        float tmp13 = wsptr[2] + wsptr[6];
        float tmp12 = (wsptr[2] - wsptr[6]) * 1.414213562f - tmp13;

        float tmp0 = tmp10 + tmp13;
        float tmp3 = tmp10 - tmp13;
        float tmp1 = tmp11 + tmp12;
        float tmp2 = tmp11 - tmp12;

        float z13 = wsptr[5] + wsptr[3];
        float z10 = wsptr[5] - wsptr[3];
        float z11 = wsptr[1] + wsptr[7];
        float z12 = wsptr[1] - wsptr[7];

        float tmp7 = z11 + z13;
        tmp11 = (z11 - z13) * 1.414213562f;

        float z5 = (z10 + z12) * 1.847759065f;
        tmp10 = 1.082392200f * z12 - z5;
        tmp12 = -2.613125930f * z10 + z5;

        float tmp6 = tmp12 - tmp7;
        float tmp5 = tmp11 - tmp6;
        float tmp4 = tmp10 + tmp5;

        outptr[0] = range_limit[(((int32_t)(tmp0 + tmp7) + 4) >> 3) & 0x3FF];
        outptr[7] = range_limit[(((int32_t)(tmp0 - tmp7) + 4) >> 3) & 0x3FF];
        outptr[1] = range_limit[(((int32_t)(tmp1 + tmp6) + 4) >> 3) & 0x3FF];
        outptr[6] = range_limit[(((int32_t)(tmp1 - tmp6) + 4) >> 3) & 0x3FF];
        outptr[2] = range_limit[(((int32_t)(tmp2 + tmp5) + 4) >> 3) & 0x3FF];
        outptr[5] = range_limit[(((int32_t)(tmp2 - tmp5) + 4) >> 3) & 0x3FF];
        outptr[4] = range_limit[(((int32_t)(tmp3 + tmp4) + 4) >> 3) & 0x3FF];
        outptr[3] = range_limit[(((int32_t)(tmp3 - tmp4) + 4) >> 3) & 0x3FF];
    }
}

void __wrap_sub_005064D0(void) {
    const uint8_t *sp = gptr(g_esp);
    idct_float_core(rd32(sp + 4), rd32(sp + 8), rd32(sp + 12), rd32(sp + 16), rd32(sp + 20));
    g_esp += 4u;
}


/* ---- IJG libjpeg 6b ycc_rgb_convert (0x00502FE0): cdecl ---- */
static inline void ycc_rgb_convert_core(uint32_t cinfo_va, uint32_t input_buf_va,
                                        uint32_t input_row, uint32_t output_buf_va, int32_t num_rows) {
    if (num_rows <= 0) return;

    uint32_t width = rd32(gptr(cinfo_va + 0x70));
    const uint8_t *range_limit = gptr(rd32(gptr(cinfo_va + 0x140)));
    uint32_t cconv_va = rd32(gptr(cinfo_va + 0x1C4));
    const int32_t *Cr_r_tab = (const int32_t *)(const void *)gptr(rd32(gptr(cconv_va + 8)));
    const int32_t *Cb_b_tab = (const int32_t *)(const void *)gptr(rd32(gptr(cconv_va + 12)));
    const int32_t *Cr_g_tab = (const int32_t *)(const void *)gptr(rd32(gptr(cconv_va + 16)));
    const int32_t *Cb_g_tab = (const int32_t *)(const void *)gptr(rd32(gptr(cconv_va + 20)));

    const uint32_t *in_planes = (const uint32_t *)(const void *)gptr(input_buf_va);
    const uint32_t *p0_rows = (const uint32_t *)(const void *)gptr(in_planes[0]);
    const uint32_t *p1_rows = (const uint32_t *)(const void *)gptr(in_planes[1]);
    const uint32_t *p2_rows = (const uint32_t *)(const void *)gptr(in_planes[2]);
    const uint32_t *out_rows = (const uint32_t *)(const void *)gptr(output_buf_va);

    for (int32_t r = 0; r < num_rows; r++) {
        const uint8_t *in0 = gptr(p0_rows[input_row + (uint32_t)r]);
        const uint8_t *in1 = gptr(p1_rows[input_row + (uint32_t)r]);
        const uint8_t *in2 = gptr(p2_rows[input_row + (uint32_t)r]);
        uint8_t *out = gptr(out_rows[r]);
        for (uint32_t col = 0; col < width; col++) {
            int y  = in0[col];
            int cb = in1[col];
            int cr = in2[col];
            out[0] = range_limit[y + Cr_r_tab[cr]];
            out[1] = range_limit[y + ((Cb_g_tab[cb] + Cr_g_tab[cr]) >> 16)];
            out[2] = range_limit[y + Cb_b_tab[cb]];
            out += 3;
        }
    }
}

void __wrap_sub_00502FE0(void) {
    const uint8_t *sp = gptr(g_esp);
    ycc_rgb_convert_core(rd32(sp + 4), rd32(sp + 8), rd32(sp + 12), rd32(sp + 16), rds32(sp + 20));
    g_esp += 4u;
}

/* ==== WAVE 4 (OT->D3D6 Textured Quad/Tri + UV Inset + CmdBuf + libjpeg decode_mcu) ==== */

/* ---- UV Half-Texel Centroid Inset (0x0040C040): stdcall/thiscall, ret 8 ---- */
static inline void uv_inset_0040C040_core(uint8_t *verts, int32_t count) {
    if (count <= 0) return;
    float eps;
    memcpy(&eps, gptr(0x0050ABD8u), 4);
    float su = 0.0f, sv = 0.0f;
    uint8_t *p = verts + 0x18;
    for (int32_t i = 0; i < count; i++, p += 32) {
        float u, v;
        memcpy(&u, p, 4);
        memcpy(&v, p + 4, 4);
        su += u;
        sv += v;
    }
    float inv_n = 1.0f / (float)count;
    float au = su * inv_n;
    float av = sv * inv_n;
    p = verts + 0x18;
    for (int32_t i = 0; i < count; i++, p += 32) {
        float u, v;
        memcpy(&u, p, 4);
        memcpy(&v, p + 4, 4);
        if (u + eps < au)      u += eps;
        else if (u - eps > au) u -= eps;
        if (v + eps < av)      v += eps;
        else if (v - eps > av) v -= eps;
        memcpy(p, &u, 4);
        memcpy(p + 4, &v, 4);
    }
}

void __wrap_sub_0040C040(void) {
    const uint8_t *sp = gptr(g_esp);
    uint32_t verts_va = rd32(sp + 4);
    int32_t  count    = rds32(sp + 8);
    uv_inset_0040C040_core(gptr(verts_va), count);
    g_esp += 12u;
}

/* ---- Command-Buffer Wrapper (0x0040B6F0): thiscall, ret 8 ---- */
void __wrap_sub_0040B6F0(void) {
    const uint8_t *sp = gptr(g_esp);
    uint32_t src_va = rd32(sp + 4);
    uint32_t sz     = rd32(sp + 8);
    g_eax = cmdbuf_004203D0_core(g_ecx + 0x40u, sz, src_va);
    g_esp += 12u;
}

/* ---- Inline PS1 Texture Page/CLUT Hash Lookup (sub_0040B380 + 0040F300/0040F340) ---- */
static inline int tex_lookup_0040B380_core(const uint8_t *self, uint32_t tpage,
                                           uint32_t raw_clut, int32_t *page_out) {
    tpage &= 0x1FFu;
    uint32_t clut = ((tpage & 0x180u) == 0x100u) ? 0u : raw_clut;
    const uint8_t *bucket = self + 0x84DCu + (tpage & 0x1Fu) * 0x204u;
    int32_t cnt = rds32(bucket + 0x200u);
    if (cnt <= 0) return 0;

    uint32_t key = (tpage << 16) | clut;
    for (int32_t i = 0; i < cnt; i++) {
        if (rd32(bucket + i * 8) == key) {
            int32_t v = rds32(bucket + i * 8 + 4);
            if (v >= 0) { *page_out = v; return 1; }
            break;
        }
    }
    for (int32_t i = 0; i < cnt; i++) {
        if ((rds32(bucket + i * 8) >> 16) == (int32_t)tpage) {
            int32_t v = rds32(bucket + i * 8 + 4);
            if (v >= 0) { *page_out = v; return 1; }
            break;
        }
    }
    return 0;
}

/* ---- PS1 OT Textured Gouraud Quad (0x0040CB70) & Tri (0x0040C760) -> D3D6 ---- */
static inline void ot_tex_poly_core(uint32_t self_va, uint32_t pkt_va, int32_t nverts) {
    uint8_t *self = gptr(self_va);
    const uint8_t *pkt = gptr(pkt_va);
    uint8_t code = pkt[7];
    uint16_t tpage_raw = rdu16(pkt + 0x1A);
    uint32_t tpage = (code & 2u) ? (uint32_t)tpage_raw : (uint32_t)(tpage_raw & 0xFF9Fu);
    int32_t page = 0;
    if (!tex_lookup_0040B380_core(self, tpage, (uint32_t)rdu16(pkt + 0x0E), &page))
        return;

    float scale_x, scale_y;
    memcpy(&scale_x, self + 0x84D4, 4);
    memcpy(&scale_y, self + 0x84D8, 4);

    uint8_t *verts = self + 0x844C;
    for (int32_t k = 0; k < nverts; k++) {
        uint8_t *vp = verts + k * 32;
        const uint8_t *pp = pkt + k * 12;
        float x = (float)(int32_t)rds16(pp + 0x08) * scale_x;
        float y = (float)(int32_t)rds16(pp + 0x0A) * scale_y;
        float u = (float)pp[0x0C];
        float v = (float)pp[0x0D];
        memcpy(vp + 0x00, &x, 4);
        memcpy(vp + 0x04, &y, 4);
        memcpy(vp + 0x18, &u, 4);
        memcpy(vp + 0x1C, &v, 4);
    }

    uint32_t fn_uv = rd32(gptr(rd32(self) + 0x16Cu));
    if (__builtin_expect(fn_uv == 0x0040C040u, 1)) {
        uv_inset_0040C040_core(verts, nverts);
    } else {
        recomp_func_t f = recomp_resolve(fn_uv);
        if (f) {
            g_esp -= 12u;
            wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
            wr32(gptr(g_esp + 4u), self_va + 0x844Cu);
            wr32(gptr(g_esp + 8u), (uint32_t)nverts);
            g_ecx = self_va;
            f();
        }
    }

    uint32_t flags = 0u;
    uint32_t alpha = 0xFF000000u;
    if (code & 2u) {
        uint32_t abr = ((uint32_t)pkt[0x1A] & 0x60u) >> 5;
        if (abr == 0u)      { flags = 0x00u; alpha = 0x80000000u; }
        else if (abr == 1u) { flags = 0x20u; alpha = 0xFF000000u; }
        else if (abr == 2u) { flags = 0x30u; alpha = 0xFF000000u; }
        else                { flags = 0x20u; alpha = 0x40000000u; }
    }

    if ((code & 1u) == 0u) {
        for (int32_t k = 0; k < nverts; k++) {
            uint8_t *vp = verts + k * 32;
            const uint8_t *pp = pkt + k * 12;
            uint32_t r2 = (uint32_t)pp[0x04] * 2u;
            uint32_t g2 = (uint32_t)pp[0x05] * 2u;
            uint32_t b2 = (uint32_t)pp[0x06] * 2u;
            uint32_t rd = r2 > 0xFFu ? 0xFFu : r2;
            uint32_t gd = g2 > 0xFFu ? 0xFFu : g2;
            uint32_t bd = b2 > 0xFFu ? 0xFFu : b2;
            uint32_t rs = r2 > 0xFFu ? (r2 - 0x100u) : 0u;
            uint32_t gs = g2 > 0xFFu ? (g2 - 0x100u) : 0u;
            uint32_t bs = b2 > 0xFFu ? (b2 - 0x100u) : 0u;
            wr32(vp + 0x10, (rd << 16) | (gd << 8) | bd | alpha);
            wr32(vp + 0x14, (rs << 16) | (gs << 8) | bs);
        }
    } else {
        uint32_t col = alpha | 0x00FFFFFFu;
        for (int32_t k = 0; k < nverts; k++) {
            uint8_t *vp = verts + k * 32;
            wr32(vp + 0x10, col);
            wr32(vp + 0x14, 0u);
        }
    }

    uint32_t atlas_va = self_va + 0xC9F8u;
    uv_atlas_00412010_core(atlas_va, page, self_va + 0x844Cu, nverts);
    uint32_t ent_va = rd32(gptr(atlas_va + 4u + (uint32_t)(page * 4)));
    uint32_t tex_id = ent_va ? rd32(gptr(ent_va + 4u)) : 0u;
    d3d_stage_00412940_core(self_va + 0x84u, self_va + 0x844Cu, nverts, tex_id, flags);
}

void __wrap_sub_0040CB70(void) {
    uint32_t pkt_va = rd32(gptr(g_esp + 4u));
    ot_tex_poly_core(g_ecx, pkt_va, 4);
    g_esp += 8u;
}

void __wrap_sub_0040C760(void) {
    uint32_t pkt_va = rd32(gptr(g_esp + 4u));
    ot_tex_poly_core(g_ecx, pkt_va, 3);
    g_esp += 8u;
}

/* ---- PS1 OT Textured Flat Quad POLY_FT4 (0x0040C410): thiscall, ret 4 ---- */
static inline void ot_ft4_0040C410_core(uint32_t self_va, uint32_t pkt_va) {
    uint8_t *self = gptr(self_va);
    const uint8_t *pkt = gptr(pkt_va);
    uint8_t code = pkt[7];
    uint16_t tpage_raw = rdu16(pkt + 0x16);
    uint32_t tpage = (code & 2u) ? (uint32_t)tpage_raw : (uint32_t)(tpage_raw & 0xFF9Fu);
    int32_t page = 0;
    if (!tex_lookup_0040B380_core(self, tpage, (uint32_t)rdu16(pkt + 0x0E), &page))
        return;

    float scale_x, scale_y;
    memcpy(&scale_x, self + 0x84D4, 4);
    memcpy(&scale_y, self + 0x84D8, 4);

    uint8_t *verts = self + 0x844C;
    for (int32_t k = 0; k < 4; k++) {
        uint8_t *vp = verts + k * 32;
        const uint8_t *pp = pkt + k * 8;
        float x = (float)(int32_t)rds16(pp + 0x08) * scale_x;
        float y = (float)(int32_t)rds16(pp + 0x0A) * scale_y;
        float u = (float)pp[0x0C];
        float v = (float)pp[0x0D];
        memcpy(vp + 0x00, &x, 4);
        memcpy(vp + 0x04, &y, 4);
        memcpy(vp + 0x18, &u, 4);
        memcpy(vp + 0x1C, &v, 4);
    }

    uint32_t fn_uv = rd32(gptr(rd32(self) + 0x16Cu));
    if (__builtin_expect(fn_uv == 0x0040C040u, 1)) {
        uv_inset_0040C040_core(verts, 4);
    } else {
        recomp_func_t f = recomp_resolve(fn_uv);
        if (f) {
            g_esp -= 12u;
            wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
            wr32(gptr(g_esp + 4u), self_va + 0x844Cu);
            wr32(gptr(g_esp + 8u), 4u);
            g_ecx = self_va;
            f();
        }
    }

    uint32_t flags = 0u;
    uint32_t alpha = 0xFF000000u;
    if (code & 2u) {
        uint32_t abr = ((uint32_t)pkt[0x16] & 0x60u) >> 5;
        if (abr == 0u)      { flags = 0x00u; alpha = 0x80000000u; }
        else if (abr == 1u) { flags = 0x20u; alpha = 0xFF000000u; }
        else if (abr == 2u) { flags = 0x30u; alpha = 0xFF000000u; }
        else                { flags = 0x20u; alpha = 0x40000000u; }
    }

    uint32_t col, spec;
    if ((code & 1u) == 0u) {
        uint32_t r2 = (uint32_t)pkt[0x04] * 2u;
        uint32_t g2 = (uint32_t)pkt[0x05] * 2u;
        uint32_t b2 = (uint32_t)pkt[0x06] * 2u;
        uint32_t rd = r2 > 0xFFu ? 0xFFu : r2;
        uint32_t gd = g2 > 0xFFu ? 0xFFu : g2;
        uint32_t bd = b2 > 0xFFu ? 0xFFu : b2;
        uint32_t rs = r2 > 0xFFu ? (r2 - 0x100u) : 0u;
        uint32_t gs = g2 > 0xFFu ? (g2 - 0x100u) : 0u;
        uint32_t bs = b2 > 0xFFu ? (b2 - 0x100u) : 0u;
        col  = (rd << 16) | (gd << 8) | bd | alpha;
        spec = (rs << 16) | (gs << 8) | bs;
    } else {
        col  = alpha | 0x00FFFFFFu;
        spec = 0u;
    }
    for (int32_t k = 0; k < 4; k++) {
        uint8_t *vp = verts + k * 32;
        wr32(vp + 0x10, col);
        wr32(vp + 0x14, spec);
    }

    uint32_t atlas_va = self_va + 0xC9F8u;
    uv_atlas_00412010_core(atlas_va, page, self_va + 0x844Cu, 4);
    uint32_t ent_va = rd32(gptr(atlas_va + 4u + (uint32_t)(page * 4)));
    uint32_t tex_id = ent_va ? rd32(gptr(ent_va + 4u)) : 0u;
    d3d_stage_00412940_core(self_va + 0x84u, self_va + 0x844Cu, 4, tex_id, flags);
}

void __wrap_sub_0040C410(void) {
    uint32_t pkt_va = rd32(gptr(g_esp + 4u));
    ot_ft4_0040C410_core(g_ecx, pkt_va);
    g_esp += 8u;
}

/* ---- PS1 OT 2D Textured Sprite/Mask SPRT (0x0040D1D0): thiscall, ret 8 ---- */
static inline void ot_sprt_0040D1D0_core(uint32_t self_va, uint32_t pkt_va, uint32_t tpage_in) {
    uint8_t *self = gptr(self_va);
    const uint8_t *pkt = gptr(pkt_va);
    uint8_t code = pkt[7];
    uint32_t tpage = (code & 2u) ? tpage_in : (tpage_in & 0xFFFFFF9Fu);
    int32_t page = 0;
    if (!tex_lookup_0040B380_core(self, tpage, (uint32_t)rdu16(pkt + 0x0E), &page))
        return;

    float scale_x, scale_y;
    memcpy(&scale_x, self + 0x84D4, 4);
    memcpy(&scale_y, self + 0x84D8, 4);

    int32_t x0 = (int32_t)rds16(pkt + 0x08);
    int32_t y0 = (int32_t)rds16(pkt + 0x0A);
    int32_t w  = (int32_t)rds16(pkt + 0x10);
    int32_t h  = (int32_t)rds16(pkt + 0x12);

    float fx0 = (float)floor((double)((float)x0 * scale_x));
    float fy0 = (float)floor((double)((float)y0 * scale_y));
    float fx1 = (float)floor((double)((float)(x0 + w) * scale_x + 0.5f));
    float fy1 = (float)floor((double)((float)(y0 + h) * scale_y + 0.5f));

    float u0 = (float)pkt[0x0C] - 0.01f;
    float v0 = (float)pkt[0x0D] - 0.01f;
    float u1 = (float)(w + (int32_t)pkt[0x0C]) - 0.01f;
    float v1 = (float)(h + (int32_t)pkt[0x0D]) - 0.01f;

    uint8_t *verts = self + 0x844C;
    /* v0: (fx0, fy1, u0, v1), v1: (fx0, fy0, u0, v0),
     * v2: (fx1, fy1, u1, v1), v3: (fx1, fy0, u1, v0) */
    memcpy(verts + 0x00, &fx0, 4); memcpy(verts + 0x04, &fy1, 4);
    memcpy(verts + 0x18, &u0,  4); memcpy(verts + 0x1C, &v1,  4);
    memcpy(verts + 0x20, &fx0, 4); memcpy(verts + 0x24, &fy0, 4);
    memcpy(verts + 0x38, &u0,  4); memcpy(verts + 0x3C, &v0,  4);
    memcpy(verts + 0x40, &fx1, 4); memcpy(verts + 0x44, &fy1, 4);
    memcpy(verts + 0x58, &u1,  4); memcpy(verts + 0x5C, &v1,  4);
    memcpy(verts + 0x60, &fx1, 4); memcpy(verts + 0x64, &fy0, 4);
    memcpy(verts + 0x78, &u1,  4); memcpy(verts + 0x7C, &v0,  4);

    uint32_t flags = 0u;
    uint32_t alpha = 0xFF000000u;
    if (code & 2u) {
        uint32_t abr = (tpage_in >> 5) & 3u;
        if (abr == 0u)      { flags = 0x00u; alpha = 0x80000000u; }
        else if (abr == 1u) { flags = 0x20u; alpha = 0xFF000000u; }
        else if (abr == 2u) { flags = 0x30u; alpha = 0xFF000000u; }
        else                { flags = 0x20u; alpha = 0x40000000u; }
    }
    flags |= 1u;

    uint32_t col, spec;
    if ((code & 1u) == 0u) {
        uint32_t r2 = (uint32_t)pkt[0x04] * 2u;
        uint32_t g2 = (uint32_t)pkt[0x05] * 2u;
        uint32_t b2 = (uint32_t)pkt[0x06] * 2u;
        uint32_t rd = r2 > 0xFFu ? 0xFFu : r2;
        uint32_t gd = g2 > 0xFFu ? 0xFFu : g2;
        uint32_t bd = b2 > 0xFFu ? 0xFFu : b2;
        uint32_t rs = r2 > 0xFFu ? (r2 - 0x100u) : 0u;
        uint32_t gs = g2 > 0xFFu ? (g2 - 0x100u) : 0u;
        uint32_t bs = b2 > 0xFFu ? (b2 - 0x100u) : 0u;
        col  = (rd << 16) | (gd << 8) | bd | alpha;
        spec = (rs << 16) | (gs << 8) | bs;
    } else {
        col  = alpha | 0x00FFFFFFu;
        spec = 0u;
    }
    for (int32_t k = 0; k < 4; k++) {
        uint8_t *vp = verts + k * 32;
        wr32(vp + 0x10, col);
        wr32(vp + 0x14, spec);
    }

    uint32_t atlas_va = self_va + 0xC9F8u;
    uv_atlas_00412010_core(atlas_va, page, self_va + 0x844Cu, 4);
    uint32_t ent_va = rd32(gptr(atlas_va + 4u + (uint32_t)(page * 4)));
    uint32_t tex_id = ent_va ? rd32(gptr(ent_va + 4u)) : 0u;
    d3d_stage_00412940_core(self_va + 0x84u, self_va + 0x844Cu, 4, tex_id, flags);
}

void __wrap_sub_0040D1D0(void) {
    const uint8_t *sp = gptr(g_esp);
    ot_sprt_0040D1D0_core(g_ecx, rd32(sp + 4), rd32(sp + 8));
    g_esp += 12u;
}

/* ---- IJG libjpeg 6b decode_mcu (0x00500C90): cdecl, 2 args ---- */
extern void sub_005010E0(void);
extern void sub_00500900(void);
extern void sub_00500A00(void);

typedef struct {
    uint32_t next_va;
    const uint8_t *next_ptr;
    uint32_t bytes_left;
    uint32_t unread_marker;
    uint32_t get_buffer;
    int32_t  bits_left;
    uint32_t cinfo_va;
    uint32_t eod_va;
} jpg_br_t;

static int jpg_fill_slow(jpg_br_t *br, int32_t nbits) {
    uint32_t saved_esp = g_esp;
    uint32_t br_va = saved_esp - 28u;
    uint8_t *b = gptr(br_va);
    wr32(b + 0x00, br->next_va);
    wr32(b + 0x04, br->bytes_left);
    wr32(b + 0x08, br->unread_marker);
    wr32(b + 0x0C, br->get_buffer);
    wrs32(b + 0x10, br->bits_left);
    wr32(b + 0x14, br->cinfo_va);
    wr32(b + 0x18, br->eod_va);

    g_esp = br_va - 20u;
    wr32(gptr(g_esp + 0x00), RECOMP_RETADDR);
    wr32(gptr(g_esp + 0x04), br_va);
    wr32(gptr(g_esp + 0x08), br->get_buffer);
    wrs32(gptr(g_esp + 0x0C), br->bits_left);
    wrs32(gptr(g_esp + 0x10), nbits);
    sub_00500900();
    g_esp = saved_esp;

    if (g_eax == 0u) return 0;
    br->next_va       = rd32(b + 0x00);
    br->next_ptr      = gptr(br->next_va);
    br->bytes_left    = rd32(b + 0x04);
    br->unread_marker = rd32(b + 0x08);
    br->get_buffer    = rd32(b + 0x0C);
    br->bits_left     = rds32(b + 0x10);
    return 1;
}

static inline int jpg_fill(jpg_br_t *br, int32_t nbits) {
    if (__builtin_expect(br->unread_marker == 0u, 1)) {
        while (br->bits_left < 25 && br->bytes_left > 0u) {
            uint8_t c = br->next_ptr[0];
            if (__builtin_expect(c == 0xFFu, 0)) {
                if (br->bytes_left >= 2u && br->next_ptr[1] == 0x00u) {
                    br->next_ptr += 2;
                    br->next_va += 2u;
                    br->bytes_left -= 2u;
                    br->get_buffer = (br->get_buffer << 8) | 0xFFu;
                    br->bits_left += 8;
                    continue;
                }
                break;
            }
            br->next_ptr++;
            br->next_va++;
            br->bytes_left--;
            br->get_buffer = (br->get_buffer << 8) | (uint32_t)c;
            br->bits_left += 8;
        }
        if (__builtin_expect(br->bits_left >= 25, 1)) return 1;
    }
    return jpg_fill_slow(br, nbits);
}

static int32_t jpg_huff_slow(jpg_br_t *br, uint32_t htbl_va, int32_t l) {
    const uint8_t *htbl = gptr(htbl_va);
    if (br->bits_left < l) {
        if (!jpg_fill(br, l)) return -1;
    }
    br->bits_left -= l;
    int32_t code = (int32_t)((br->get_buffer >> (uint32_t)(br->bits_left & 31)) & ((1u << (uint32_t)(l & 31)) - 1u));
    while (code > rds32(htbl + 0x44 + l * 4)) {
        if (br->bits_left < 1) {
            if (!jpg_fill(br, 1)) return -1;
        }
        br->bits_left--;
        code = (code << 1) | (int32_t)((br->get_buffer >> (uint32_t)(br->bits_left & 31)) & 1u);
        l++;
    }
    if (__builtin_expect(l < 17, 1)) {
        const uint8_t *pub = gptr(rd32(htbl + 0xD0));
        int32_t idx = (rds32(htbl + 0x8C + l * 4) - rds32(htbl + l * 4)) + 0x11 + code;
        return (int32_t)pub[idx];
    }
    uint32_t err_va = rd32(gptr(br->cinfo_va));
    wr32(gptr(err_va + 0x14u), 0x72u);
    recomp_func_t f = recomp_resolve(rd32(gptr(err_va + 4u)));
    if (f) {
        uint32_t saved_esp = g_esp;
        g_esp -= 12u;
        wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
        wr32(gptr(g_esp + 4u), br->cinfo_va);
        wr32(gptr(g_esp + 8u), 0xFFFFFFFFu);
        f();
        g_esp = saved_esp;
    }
    return 0;
}

void __wrap_sub_00500A00(void) {
    const uint8_t *sp = gptr(g_esp);
    uint32_t br_va   = rd32(sp + 4);
    uint32_t get_buf = rd32(sp + 8);
    int32_t  bits_l  = rds32(sp + 12);
    uint32_t htbl_va = rd32(sp + 16);
    int32_t  min_b   = rds32(sp + 20);
    uint8_t *b = gptr(br_va);

    jpg_br_t br;
    br.next_va       = rd32(b + 0x00);
    br.next_ptr      = gptr(br.next_va);
    br.bytes_left    = rd32(b + 0x04);
    br.unread_marker = rd32(b + 0x08);
    br.get_buffer    = get_buf;
    br.bits_left     = bits_l;
    br.cinfo_va      = rd32(b + 0x14);
    br.eod_va        = rd32(b + 0x18);

    int32_t sym = jpg_huff_slow(&br, htbl_va, min_b);
    if (sym >= 0) {
        wr32(b + 0x00, br.next_va);
        wr32(b + 0x04, br.bytes_left);
        wr32(b + 0x08, br.unread_marker);
        wr32(b + 0x0C, br.get_buffer);
        wrs32(b + 0x10, br.bits_left);
    }
    g_eax = (uint32_t)sym;
    g_esp += 4u;
}

static inline int32_t jpg_huff_decode(jpg_br_t *br, uint32_t htbl_va, const uint8_t *htbl) {
    if (br->bits_left < 8) {
        if (!jpg_fill(br, 0)) return -1;
        if (br->bits_left < 8) return jpg_huff_slow(br, htbl_va, 1);
    }
    uint32_t look = (br->get_buffer >> (uint32_t)(br->bits_left - 8)) & 0xFFu;
    int32_t nb = rds32(htbl + 0xD4 + look * 4u);
    if (__builtin_expect(nb != 0, 1)) {
        br->bits_left -= nb;
        return (int32_t)htbl[0x4D4 + look];
    }
    return jpg_huff_slow(br, htbl_va, 9);
}

static int decode_mcu_00500C90_core(uint32_t cinfo_va, uint32_t mcu_va) {
    uint8_t *cinfo     = gptr(cinfo_va);
    uint32_t ent_va    = rd32(cinfo + 0x1B8);
    uint8_t *ent       = gptr(ent_va);

    if (rd32(cinfo + 0x114) != 0u && rd32(ent + 0x24) == 0u) {
        uint32_t saved_esp = g_esp;
        g_esp -= 8u;
        wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
        wr32(gptr(g_esp + 4u), cinfo_va);
        sub_005010E0();
        g_esp = saved_esp;
        if (g_eax == 0u) return 0;
    }

    uint32_t src_va = rd32(cinfo + 0x14);
    uint8_t *src    = gptr(src_va);
    jpg_br_t br;
    br.next_va       = rd32(src + 0x00);
    br.next_ptr      = gptr(br.next_va);
    br.bytes_left    = rd32(src + 0x04);
    br.unread_marker = rd32(cinfo + 0x19C);
    br.get_buffer    = rd32(ent + 0x08);
    br.bits_left     = rds32(ent + 0x0C);
    br.cinfo_va      = cinfo_va;
    br.eod_va        = ent_va + 0x10u;

    int32_t last_dc[4];
    last_dc[0] = rds32(ent + 0x14);
    last_dc[1] = rds32(ent + 0x18);
    last_dc[2] = rds32(ent + 0x1C);
    last_dc[3] = rds32(ent + 0x20);

    const int32_t *ext_test = (const int32_t *)(const void *)gptr(0x005120E8u);
    const int32_t *ext_off  = (const int32_t *)(const void *)gptr(0x00512128u);
    const int32_t *nat_ord  = (const int32_t *)(const void *)gptr(0x00511FA8u);

    int32_t blocks_in_mcu = rds32(cinfo + 0x160);
    const uint32_t *mcu_ptrs = (const uint32_t *)(const void *)gptr(mcu_va);

    for (int32_t blkn = 0; blkn < blocks_in_mcu; blkn++) {
        int16_t *block   = (int16_t *)(void *)gptr(mcu_ptrs[blkn]);
        int32_t ci       = rds32(cinfo + 0x164 + blkn * 4);
        const uint8_t *comp = gptr(rd32(cinfo + 0x148 + ci * 4));
        uint32_t dctbl_va   = rd32(ent + 0x28 + rd32(comp + 0x14) * 4u);
        uint32_t actbl_va   = rd32(ent + 0x38 + rd32(comp + 0x18) * 4u);
        const uint8_t *dctbl = gptr(dctbl_va);
        const uint8_t *actbl = gptr(actbl_va);

        int32_t s = jpg_huff_decode(&br, dctbl_va, dctbl);
        if (__builtin_expect(s < 0, 0)) return 0;

        int32_t val = 0;
        if (s != 0) {
            if (br.bits_left < s) {
                if (!jpg_fill(&br, s)) return 0;
            }
            br.bits_left -= s;
            int32_t r = (int32_t)((br.get_buffer >> (uint32_t)(br.bits_left & 31)) & ((1u << (uint32_t)(s & 31)) - 1u));
            if (r < ext_test[s]) r += ext_off[s];
            val = r;
        }

        if (rd32(comp + 0x30) != 0u) {
            val += last_dc[ci];
            last_dc[ci] = val;
            block[0] = (int16_t)val;

            if (rds32(comp + 0x24) >= 2) {
                for (int32_t k = 1; k < 64; k++) {
                    int32_t sym = jpg_huff_decode(&br, actbl_va, actbl);
                    if (__builtin_expect(sym < 0, 0)) return 0;
                    int32_t rs = sym & 0x0F;
                    int32_t run = sym >> 4;
                    if (rs != 0) {
                        k += run;
                        if (br.bits_left < rs) {
                            if (!jpg_fill(&br, rs)) return 0;
                        }
                        br.bits_left -= rs;
                        int32_t ac = (int32_t)((br.get_buffer >> (uint32_t)(br.bits_left & 31)) & ((1u << (uint32_t)rs) - 1u));
                        if (ac < ext_test[rs]) ac += ext_off[rs];
                        block[nat_ord[k]] = (int16_t)ac;
                    } else {
                        if (run != 15) break;
                        k += 15;
                    }
                }
                continue;
            }
        }

        /* Discard AC coefficients */
        for (int32_t k = 1; k < 64; k++) {
            int32_t sym = jpg_huff_decode(&br, actbl_va, actbl);
            if (__builtin_expect(sym < 0, 0)) return 0;
            int32_t rs = sym & 0x0F;
            int32_t run = sym >> 4;
            if (rs != 0) {
                k += run;
                if (br.bits_left < rs) {
                    if (!jpg_fill(&br, rs)) return 0;
                }
                br.bits_left -= rs;
            } else {
                if (run != 15) break;
                k += 15;
            }
        }
    }

    wr32(src + 0x00, br.next_va);
    wr32(src + 0x04, br.bytes_left);
    wr32(cinfo + 0x19C, br.unread_marker);
    wr32(ent + 0x08, br.get_buffer);
    wrs32(ent + 0x0C, br.bits_left);
    wrs32(ent + 0x14, last_dc[0]);
    wrs32(ent + 0x18, last_dc[1]);
    wrs32(ent + 0x1C, last_dc[2]);
    wrs32(ent + 0x20, last_dc[3]);
    wrs32(ent + 0x24, rds32(ent + 0x24) - 1);
    return 1;
}

void __wrap_sub_00500C90(void) {
    const uint8_t *sp = gptr(g_esp);
    g_eax = (uint32_t)decode_mcu_00500C90_core(rd32(sp + 4), rd32(sp + 8));
    g_esp += 4u;
}

/* ==== WAVE 5 (floor, OT Command Dispatcher, VAG ADPCM, libjpeg Camera-Cut Trio) ==== */

/* ---- MSVC CRT floor (0x004EFFC5): cdecl double floor(double), returns in st(0) ---- */
void __wrap_sub_004EFFC5(void) {
    double x;
    memcpy(&x, gptr(g_esp + 4u), 8);
    double r = floor(x);
#ifdef RECOMP_X87_RING
    fp_push_ring(r, 0);
#else
    fp_push_impl(g_st, &g_fp_top, r);
#endif
    g_esp += 4u;
}

/* ---- PS1 VAG/ADPCM Sound Effect Decoder (0x0040A5D0): stdcall, ret 8 ---- */
void __wrap_sub_0040A5D0(void) {
    static const double k_f0[5] = { 0.0, 60.0 / 64.0, 115.0 / 64.0,  98.0 / 64.0, 122.0 / 64.0 };
    static const double k_f1[5] = { 0.0,  0.0,        -52.0 / 64.0, -55.0 / 64.0, -60.0 / 64.0 };

    const uint8_t *sp = gptr(g_esp);
    uint32_t src_va = rd32(sp + 4);
    uint32_t dst_va = rd32(sp + 8);
    const uint8_t *p   = gptr(src_va + 0x10u);
    const uint8_t *end = gptr(src_va + 0x32000u);
    uint8_t *dst       = gptr(dst_va);

    double s1 = 0.0, s2 = 0.0;
    uint32_t total = 0u;

    for (;;) {
        uint8_t hdr = *p++;
        if (p >= end) break;
        uint8_t flags = *p++;
        if (p >= end || flags == 7u) break;

        uint32_t shift = hdr & 0x0Fu;
        uint32_t filt  = (uint32_t)hdr >> 4;
        double f0 = (filt < 5u) ? k_f0[filt] : 0.0;
        double f1 = (filt < 5u) ? k_f1[filt] : 0.0;

        double smp[28];
        int eof = 0;
        for (int i = 0; i < 28; i += 2) {
            uint8_t b = *p++;
            if (p >= end) { eof = 1; break; }
            int32_t lo = (int32_t)(int16_t)((uint16_t)(b & 0x0Fu) << 12) >> shift;
            int32_t hi = (int32_t)(int16_t)((uint16_t)(b & 0xF0u) << 8)  >> shift;
            smp[i + 0] = (double)lo;
            smp[i + 1] = (double)hi;
        }
        if (eof) break;

        for (int i = 0; i < 28; i++) {
            double v = smp[i] + s1 * f0 + s2 * f1;
            s2 = s1;
            s1 = v;
            int16_t q = (int16_t)(int64_t)v;
            wr16(dst, (uint16_t)q);
            dst += 2;
        }
        total += 0x38u;
    }

    g_eax = total;
    g_esp += 12u;
}

/* ---- PS1 Ordering Table Command-Buffer Renderer Loop (0x0040B710): thiscall ---- */
extern uint32_t g_cur_func;
extern void sub_0040B1A0(void);
extern void sub_00412650(void);
extern void sub_004126E0(void);
extern void sub_00412690(void);
extern void sub_00410D40(void);

/* ---- OT Entry Age Loop (0x0040F160): thiscall ---- */
static inline void ot_age_0040F160_core(uint32_t self_va) {
    uint8_t *self = gptr(self_va);
    int32_t n = rds32(self + 0x4518u);
    if (n <= 0) return;
    uint8_t *arr = gptr(rd32(self + 0x4514u));
    for (int32_t i = 0; i < n; i++) {
        uint8_t *p = arr + (uint32_t)i * 8u;
        wr32(p, rd32(p) + 1u);
    }
}

void __wrap_sub_0040F160(void) {
    ot_age_0040F160_core(g_ecx);
    g_esp += 4u;
}

/* ---- D3D6 Untextured Vertex Staging Buffer Append (0x004126E0): thiscall, ret 0xc ---- */
static inline void d3d_stage_untex_004126E0_core(uint32_t self_va, uint32_t verts_va,
                                                 int32_t nverts, uint32_t flags) {
    uint8_t *self = gptr(self_va);
    if (rd32(self + 0x8158u) != 0u) flags |= 1u;

    uint32_t mode = flags & 0x70u;
    if ((mode == 0x20u || mode == 0x30u) && nverts > 0) {
        uint8_t *verts = gptr(verts_va);
        uint32_t c0 = rd32(verts + 0x10u);
        uint32_t ch = c0 & 0xFFu;
        if (((c0 >> 16) & 0xFFu) == ch && ((c0 >> 8) & 0xFFu) == ch) {
            int same = 1;
            for (int32_t i = 1; i < nverts; i++) {
                if (rd32(verts + 0x10u + (uint32_t)i * 0x18u) != c0) { same = 0; break; }
            }
            if (same) {
                uint32_t a = ((c0 >> 24) * ch) / 255u;
                uint32_t nc = (mode == 0x20u) ? ((a << 24) | 0x00FFFFFFu) : (a << 24);
                for (int32_t i = 0; i < nverts; i++) {
                    wr32(verts + 0x10u + (uint32_t)i * 0x18u, nc);
                }
                flags &= 0xFFFFFF8Fu;
            }
        }
    }

    if (rd32(self + 0x8154u) != 0u) {
        uint32_t m = flags & 0x70u;
        if (m == 0u) flags = (flags & 0xFFFFFF9Fu) | 0x10u;
        else if (m != 0x10u) return;
    }

    int32_t ntris = nverts - 2;
    if (rd32(self + 0x8084u) != 1u || rd32(self + 0x8094u) != flags ||
        (int32_t)rd32(self + 0x8088u) + ntris * 3 > 0x400) {
        d3d_flush_00412D50_core(self_va);
        wr32(self + 0x8084u, 1u);
        wr32(self + 0x8088u, 0u);
        wr32(self + 0x8094u, flags);
        wr32(self + 0x808Cu, rd32(self + 0x80BCu));
    }

    if (rd32(self + 0x80B0u) == 1u) {
        const uint8_t *verts = gptr(verts_va);
        for (int32_t i = 0; i < nverts; i++) {
            if (rd32(verts + 0x14u + (uint32_t)i * 0x18u) != 0u) {
                wr32(self + 0x80B0u, 2u);
                break;
            }
        }
    }

    const uint8_t *src_base = gptr(verts_va);
    for (int32_t t = 0; t < ntris; t++) {
        uint32_t cur = rd32(self + 0x8088u);
        uint8_t *dst = self + 0x04u + (cur << 5);
        const uint8_t *src = src_base + (uint32_t)t * 0x18u;
        for (int k = 0; k < 3; k++) {
            wr32(dst + 0x00, rd32(src + 0x00));
            wr32(dst + 0x04, rd32(src + 0x04));
            wr32(dst + 0x08, rd32(src + 0x08));
            wr32(dst + 0x0C, rd32(src + 0x0C));
            wr32(dst + 0x10, rd32(src + 0x10));
            wr32(dst + 0x14, rd32(src + 0x14));
            wr32(dst + 0x18, 0x3F000000u);
            wr32(dst + 0x1C, 0x3F000000u);
            src += 0x18;
            dst += 0x20;
        }
        wr32(self + 0x8088u, cur + 3u);
        wr32(self + 0x816Cu, rd32(self + 0x816Cu) + 1u);
    }
}

/* ---- OT Line Geometry Builder (0x0040D760): thiscall, ret 0x1c ---- */
static void ot_line_0040D760_core(uint32_t self_va, int32_t ix0, int32_t iy0, uint32_t c0,
                                  int32_t ix1, int32_t iy1, uint32_t c1, uint32_t flags) {
    uint8_t *self = gptr(self_va);
    float sx, sy;
    memcpy(&sx, self + 0x84D4, 4);
    memcpy(&sy, self + 0x84D8, 4);

    float fx0, fy0, fx1, fy1;
    uint32_t col0, col1;
    if (ix0 <= ix1) {
        fx0 = (float)ix0 * sx; fy0 = (float)iy0 * sy; col0 = c0;
        fx1 = (float)ix1 * sx; fy1 = (float)iy1 * sy; col1 = c1;
    } else {
        fx0 = (float)ix1 * sx; fy0 = (float)iy1 * sy; col0 = c1;
        fx1 = (float)ix0 * sx; fy1 = (float)iy0 * sy; col1 = c0;
    }

    if (ix0 == ix1) {
        if (fy0 < fy1) fy1 += sy;
        else           fy0 += sy;
        float x1p = fx0 + sx;
        memcpy(self + 0x82CC, &fx0, 4); memcpy(self + 0x82D0, &fy1, 4); wr32(self + 0x82DC, col0);
        memcpy(self + 0x82E4, &x1p, 4); memcpy(self + 0x82E8, &fy1, 4); wr32(self + 0x82F4, col0);
        memcpy(self + 0x82FC, &fx0, 4); memcpy(self + 0x8300, &fy0, 4); wr32(self + 0x830C, col1);
        memcpy(self + 0x8314, &x1p, 4); memcpy(self + 0x8318, &fy0, 4); wr32(self + 0x8324, col1);
        d3d_stage_untex_004126E0_core(self_va + 0x84u, self_va + 0x82CCu, 4, flags);
        return;
    }

    if (iy0 == iy1) {
        float x1p = fx1 + sx;
        float y0p = fy0 + sy;
        memcpy(self + 0x82CC, &fx0, 4); memcpy(self + 0x82D0, &fy0, 4); wr32(self + 0x82DC, col0);
        memcpy(self + 0x82E4, &x1p, 4); memcpy(self + 0x82E8, &fy0, 4); wr32(self + 0x82F4, col1);
        memcpy(self + 0x82FC, &fx0, 4); memcpy(self + 0x8300, &y0p, 4); wr32(self + 0x830C, col0);
        memcpy(self + 0x8314, &x1p, 4); memcpy(self + 0x8318, &y0p, 4); wr32(self + 0x8324, col1);
        d3d_stage_untex_004126E0_core(self_va + 0x84u, self_va + 0x82CCu, 4, flags);
        return;
    }

    wr32(self + 0x82DC, col0); wr32(self + 0x82F4, col0); wr32(self + 0x830C, col0);
    wr32(self + 0x8324, col1); wr32(self + 0x833C, col1); wr32(self + 0x8354, col1);
    float x0p = fx0 + sx, y0p = fy0 + sy;
    float x1p = fx1 + sx, y1p = fy1 + sy;
    if (fy0 < fy1) {
        memcpy(self + 0x82CC, &fx0, 4); memcpy(self + 0x82D0, &fy0, 4);
        memcpy(self + 0x82E4, &x0p, 4); memcpy(self + 0x82E8, &fy0, 4);
        memcpy(self + 0x82FC, &fx0, 4); memcpy(self + 0x8300, &y0p, 4);
        memcpy(self + 0x8314, &x1p, 4); memcpy(self + 0x8318, &fy1, 4);
        memcpy(self + 0x832C, &fx1, 4); memcpy(self + 0x8330, &y1p, 4);
        memcpy(self + 0x8344, &x1p, 4); memcpy(self + 0x8348, &y1p, 4);
    } else {
        memcpy(self + 0x82CC, &fx0, 4); memcpy(self + 0x82D0, &y0p, 4);
        memcpy(self + 0x82E4, &fx0, 4); memcpy(self + 0x82E8, &fy0, 4);
        memcpy(self + 0x82FC, &x0p, 4); memcpy(self + 0x8300, &y0p, 4);
        memcpy(self + 0x8314, &fx1, 4); memcpy(self + 0x8318, &fy1, 4);
        memcpy(self + 0x832C, &x1p, 4); memcpy(self + 0x8330, &y1p, 4);
        memcpy(self + 0x8344, &x1p, 4); memcpy(self + 0x8348, &fy1, 4);
    }
    d3d_stage_untex_004126E0_core(self_va + 0x84u, self_va + 0x82CCu, 6, flags);
}

/* ---- OT Gouraud Line Packet Handler (0x0040DB10): thiscall, ret 8 ---- */
static void ot_line_pkt_0040DB10_core(uint32_t self_va, uint32_t pkt_va, uint32_t tpage) {
    const uint8_t *pkt = gptr(pkt_va);
    uint32_t flags = 0u, alpha = 0xFF000000u;
    if (pkt[7] & 2u) {
        switch ((tpage >> 5) & 3u) {
        case 1u: flags = 0x20u; break;
        case 2u: flags = 0x30u; break;
        case 3u: flags = 0x20u; alpha = 0x40000000u; break;
        default: alpha = 0x80000000u; break;
        }
    }
    uint32_t c0 = alpha | ((uint32_t)pkt[4] << 16) | ((uint32_t)pkt[5] << 8) | (uint32_t)pkt[6];
    uint32_t c1 = alpha | ((uint32_t)pkt[12] << 16) | ((uint32_t)pkt[13] << 8) | (uint32_t)pkt[14];
    int32_t x0 = (int32_t)rds16(pkt + 0x08);
    int32_t y0 = (int32_t)rds16(pkt + 0x0A);
    int32_t x1 = (int32_t)rds16(pkt + 0x10);
    int32_t y1 = (int32_t)rds16(pkt + 0x12);

    uint32_t vtbl = rd32(gptr(self_va));
    uint32_t fn = rd32(gptr(vtbl + 0x164u));
    if (__builtin_expect(fn == 0x0040D760u, 1)) {
        ot_line_0040D760_core(self_va, x0, y0, c0, x1, y1, c1, flags);
    } else {
        recomp_func_t f = recomp_resolve(fn);
        if (f) {
            g_esp -= 32u;
            wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
            wrs32(gptr(g_esp + 4u), x0);
            wrs32(gptr(g_esp + 8u), y0);
            wr32(gptr(g_esp + 12u), c0);
            wrs32(gptr(g_esp + 16u), x1);
            wrs32(gptr(g_esp + 20u), y1);
            wr32(gptr(g_esp + 24u), c1);
            wr32(gptr(g_esp + 28u), flags);
            g_ecx = self_va;
            f();
        }
    }
}

void __wrap_sub_0040DB10(void) {
    const uint8_t *sp = gptr(g_esp);
    ot_line_pkt_0040DB10_core(g_ecx, rd32(sp + 4), rd32(sp + 8));
    g_esp += 12u;
}

/* ---- OT Untextured Gouraud Quad POLY_G4 (0x0040BEB0): thiscall, ret 8 ---- */
static inline void ot_g4_0040BEB0_core(uint32_t self_va, uint32_t pkt_va, uint32_t tpage) {
    uint8_t *self = gptr(self_va);
    const uint8_t *pkt = gptr(pkt_va);
    float sx, sy;
    memcpy(&sx, self + 0x84D4, 4);
    memcpy(&sy, self + 0x84D8, 4);

    float x0 = (float)(int32_t)rds16(pkt + 0x08) * sx;
    float y0 = (float)(int32_t)rds16(pkt + 0x0A) * sy;
    float x1 = (float)(int32_t)rds16(pkt + 0x10) * sx;
    float y1 = (float)(int32_t)rds16(pkt + 0x12) * sy;
    float x2 = (float)(int32_t)rds16(pkt + 0x18) * sx;
    float y2 = (float)(int32_t)rds16(pkt + 0x1A) * sy;
    float x3 = (float)(int32_t)rds16(pkt + 0x20) * sx;
    float y3 = (float)(int32_t)rds16(pkt + 0x22) * sy;

    memcpy(self + 0x82CC, &x0, 4); memcpy(self + 0x82D0, &y0, 4);
    memcpy(self + 0x82E4, &x1, 4); memcpy(self + 0x82E8, &y1, 4);
    memcpy(self + 0x82FC, &x2, 4); memcpy(self + 0x8300, &y2, 4);
    memcpy(self + 0x8314, &x3, 4); memcpy(self + 0x8318, &y3, 4);

    uint32_t flags = 0u, alpha = 0xFF000000u;
    if (pkt[7] & 2u) {
        switch ((tpage >> 5) & 3u) {
        case 1u: flags = 0x20u; break;
        case 2u: flags = 0x30u; break;
        case 3u: flags = 0x20u; alpha = 0x40000000u; break;
        default: alpha = 0x80000000u; break;
        }
    }

    wr32(self + 0x82DC, alpha | ((uint32_t)pkt[4]  << 16) | ((uint32_t)pkt[5]  << 8) | (uint32_t)pkt[6]);
    wr32(self + 0x82F4, alpha | ((uint32_t)pkt[12] << 16) | ((uint32_t)pkt[13] << 8) | (uint32_t)pkt[14]);
    wr32(self + 0x830C, alpha | ((uint32_t)pkt[20] << 16) | ((uint32_t)pkt[21] << 8) | (uint32_t)pkt[22]);
    wr32(self + 0x8324, alpha | ((uint32_t)pkt[28] << 16) | ((uint32_t)pkt[29] << 8) | (uint32_t)pkt[30]);

    d3d_stage_untex_004126E0_core(self_va + 0x84u, self_va + 0x82CCu, 4, flags);
}

void __wrap_sub_0040BEB0(void) {
    const uint8_t *sp = gptr(g_esp);
    ot_g4_0040BEB0_core(g_ecx, rd32(sp + 4), rd32(sp + 8));
    g_esp += 12u;
}

/* ---- OT Untextured Rectangle TILE (0x0040D080): thiscall, ret 8 ---- */
static inline void ot_tile_0040D080_core(uint32_t self_va, uint32_t pkt_va, uint32_t tpage) {
    uint8_t *self = gptr(self_va);
    const uint8_t *pkt = gptr(pkt_va);
    float sx, sy;
    memcpy(&sx, self + 0x84D4, 4);
    memcpy(&sy, self + 0x84D8, 4);

    int32_t px = (int32_t)rds16(pkt + 0x08);
    int32_t py = (int32_t)rds16(pkt + 0x0A);
    int32_t pw = (int32_t)rds16(pkt + 0x0C);
    int32_t ph = (int32_t)rds16(pkt + 0x0E);

    float x0 = floorf((float)px * sx);
    float y1 = floorf((float)(ph + py) * sy + 0.5f);
    float y0 = floorf((float)py * sy);
    float x1 = floorf((float)(pw + px) * sx + 0.5f);

    memcpy(self + 0x82CC, &x0, 4); memcpy(self + 0x82D0, &y1, 4);
    memcpy(self + 0x82E4, &x0, 4); memcpy(self + 0x82E8, &y0, 4);
    memcpy(self + 0x82FC, &x1, 4); memcpy(self + 0x8300, &y1, 4);
    memcpy(self + 0x8314, &x1, 4); memcpy(self + 0x8318, &y0, 4);

    uint32_t flags = 0u, alpha = 0xFF000000u;
    if (pkt[7] & 2u) {
        switch ((tpage >> 5) & 3u) {
        case 1u: flags = 0x20u; break;
        case 2u: flags = 0x30u; break;
        case 3u: flags = 0x20u; alpha = 0x40000000u; break;
        default: alpha = 0x80000000u; break;
        }
    }

    uint32_t c = alpha | ((uint32_t)pkt[4] << 16) | ((uint32_t)pkt[5] << 8) | (uint32_t)pkt[6];
    wr32(self + 0x82DC, c);
    wr32(self + 0x82F4, c);
    wr32(self + 0x830C, c);
    wr32(self + 0x8324, c);

    d3d_stage_untex_004126E0_core(self_va + 0x84u, self_va + 0x82CCu, 4, flags);
}

void __wrap_sub_0040D080(void) {
    const uint8_t *sp = gptr(g_esp);
    ot_tile_0040D080_core(g_ecx, rd32(sp + 4), rd32(sp + 8));
    g_esp += 12u;
}

static inline void call_this0(uint32_t fn_va, uint32_t this_va) {
    recomp_func_t f = recomp_resolve(fn_va);
    if (!f) return;
    g_esp -= 4u;
    wr32(gptr(g_esp), RECOMP_RETADDR);
    g_ecx = this_va;
    f();
}

static inline void call_this1(uint32_t fn_va, uint32_t this_va, uint32_t a0) {
    recomp_func_t f = recomp_resolve(fn_va);
    if (!f) return;
    g_esp -= 8u;
    wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
    wr32(gptr(g_esp + 4u), a0);
    g_ecx = this_va;
    f();
}

static inline void call_this2(uint32_t fn_va, uint32_t this_va, uint32_t a0, uint32_t a1) {
    recomp_func_t f = recomp_resolve(fn_va);
    if (!f) return;
    g_esp -= 12u;
    wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
    wr32(gptr(g_esp + 4u), a0);
    wr32(gptr(g_esp + 8u), a1);
    g_ecx = this_va;
    f();
}

static void ot_bg_pkt_0040E4B0_core(uint32_t self_va, uint32_t pkt_va);
static void ot_bg_load_0040E7C0_core(uint32_t self_va, uint32_t pkt_va);

void __wrap_sub_0040B710(void) {
    uint32_t saved_cur_func = g_cur_func;
    g_cur_func = 0x0040B710u;
    uint32_t self_va = g_ecx;
    uint8_t *self    = gptr(self_va);
    wr32(self + 0x10CC08, 1u);

    float sx = (float)rds32(self + 0x84CC) / (float)(int32_t)rds16(self + 0x58);
    float sy = (float)rds32(self + 0x84D0) / (float)(int32_t)rds16(self + 0x5A);
    memcpy(self + 0x84D4, &sx, 4);
    memcpy(self + 0x84D8, &sy, 4);

    uint32_t vtbl = rd32(self);
    call_this0(rd32(gptr(vtbl + 0x110u)), self_va);
    uint32_t dev_ctx_va = rd32(gptr(g_eax + 0x80u));
    uint8_t *cb = self + 0x40;

    if (dev_ctx_va == 0u || rd32(gptr(dev_ctx_va + 0xE4u)) == 0u) {
        uint32_t base = rd32(cb);
        wr32(cb + 8, base);
        wr32(cb + 12, base);
        wr32(self + 0x10CC08, 0u);
        g_cur_func = saved_cur_func;
        g_esp += 4u;
        return;
    }

    uint32_t d3ddev_va = rd32(gptr(dev_ctx_va + 0xE4u));

    ot_age_0040F160_core(self_va + 0x84DCu);
    g_esp -= 4u; wr32(gptr(g_esp), RECOMP_RETADDR); g_ecx = self_va;           sub_0040B1A0();

    /* d3ddev->BeginScene() (vtable[+0x68], stdcall 1 arg) */
    {
        uint32_t fn_bs = rd32(gptr(rd32(gptr(d3ddev_va)) + 0x68u));
        recomp_func_t f = recomp_resolve(fn_bs);
        if (f) {
            g_esp -= 8u;
            wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
            wr32(gptr(g_esp + 4u), d3ddev_va);
            f();
        } else {
            g_eax = 0x80004005u;
        }
    }

    int err = 0;
    if (g_eax == 0u) {
        g_esp -= 8u;
        wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
        wr32(gptr(g_esp + 4u), rd32(gptr(dev_ctx_va + 0xF4u)));
        g_ecx = self_va + 0x84u;
        sub_00412650();
        g_cur_func = 0x0040B710u;

        if (g_eax != 0u) {
            if (rd32(self + 0x68) != 0u) {
                uint32_t col = ((rd32(self + 0x6C) | 0xFFFFFF00u) << 16)
                             | (rd32(self + 0x70) << 8)
                             |  rd32(self + 0x74);
                wr32(self + 0x82C4, col);
                wr32(self + 0x82AC, col);
                wr32(self + 0x8294, col);
                wr32(self + 0x827C, col);
                d3d_stage_untex_004126E0_core(self_va + 0x84u, self_va + 0x826Cu, 4, 0u);
            }

            /* Rewind command buffer & walk every OT packet natively */
            wr32(cb + 12, rd32(cb));
            uint32_t tpage = 0u;
            vtbl = rd32(self);
            uint32_t fn_g4   = rd32(gptr(vtbl + 0x134u));
            uint32_t fn_ft4  = rd32(gptr(vtbl + 0x13Cu));
            uint32_t fn_gt3  = rd32(gptr(vtbl + 0x140u));
            uint32_t fn_gt4  = rd32(gptr(vtbl + 0x144u));
            uint32_t fn_sprt = rd32(gptr(vtbl + 0x148u));
            uint32_t fn_tile = rd32(gptr(vtbl + 0x14Cu));
            uint32_t fn_line = rd32(gptr(vtbl + 0x154u));

            for (;;) {
                uint32_t cur = rd32(cb + 12);
                uint32_t end = rd32(cb + 8);
                if (cur >= end) break;
                uint32_t sz     = rd32(gptr(cur));
                uint32_t pkt_va = cur + 4u;
                wr32(cb + 12, cur + sz + 4u);

                const uint8_t *pkt = gptr(pkt_va);
                uint8_t cmd = pkt[7];
                switch (cmd & 0xFCu) {
                case 0x3Cu: /* GT4 textured quad (#1 3D packet) */
                    if (__builtin_expect(fn_gt4 == 0x0040CB70u, 1))
                        ot_tex_poly_core(self_va, pkt_va, 4);
                    else
                        call_this1(fn_gt4, self_va, pkt_va);
                    tpage = (uint32_t)rdu16(pkt + 0x1A);
                    break;
                case 0x34u: /* GT3 textured tri (#2 3D packet) */
                    if (__builtin_expect(fn_gt3 == 0x0040C760u, 1))
                        ot_tex_poly_core(self_va, pkt_va, 3);
                    else
                        call_this1(fn_gt3, self_va, pkt_va);
                    tpage = (uint32_t)rdu16(pkt + 0x1A);
                    break;
                case 0x2Cu: /* FT4 flat textured quad */
                    if (__builtin_expect(fn_ft4 == 0x0040C410u, 1))
                        ot_ft4_0040C410_core(self_va, pkt_va);
                    else
                        call_this1(fn_ft4, self_va, pkt_va);
                    tpage = (uint32_t)rdu16(pkt + 0x16);
                    break;
                case 0x64u: /* SPRT 2D textured sprite/mask */
                    if (__builtin_expect(fn_sprt == 0x0040D1D0u, 1))
                        ot_sprt_0040D1D0_core(self_va, pkt_va, tpage);
                    else
                        call_this2(fn_sprt, self_va, pkt_va, tpage);
                    break;
                case 0x10u: {
                    uint32_t fn_bg = rd32(gptr(vtbl + 0x118u));
                    if (__builtin_expect(fn_bg == 0x0040E4B0u, 1))
                        ot_bg_pkt_0040E4B0_core(self_va, pkt_va);
                    else
                        call_this1(fn_bg, self_va, pkt_va);
                    break;
                }
                case 0x14u: call_this1(rd32(gptr(vtbl + 0x11Cu)), self_va, pkt_va); break;
                case 0x18u: call_this1(rd32(gptr(vtbl + 0x120u)), self_va, pkt_va); break;
                case 0x1Cu: call_this1(rd32(gptr(vtbl + 0x124u)), self_va, pkt_va); break;
                case 0x20u: call_this2(rd32(gptr(vtbl + 0x128u)), self_va, pkt_va, tpage); break;
                case 0x24u:
                    call_this1(rd32(gptr(vtbl + 0x138u)), self_va, pkt_va);
                    tpage = (uint32_t)rdu16(pkt + 0x16);
                    break;
                case 0x28u: call_this2(rd32(gptr(vtbl + 0x12Cu)), self_va, pkt_va, tpage); break;
                case 0x30u: call_this2(rd32(gptr(vtbl + 0x130u)), self_va, pkt_va, tpage); break;
                case 0x38u:
                    if (__builtin_expect(fn_g4 == 0x0040BEB0u, 1))
                        ot_g4_0040BEB0_core(self_va, pkt_va, tpage);
                    else
                        call_this2(fn_g4, self_va, pkt_va, tpage);
                    break;
                case 0x40u: call_this2(rd32(gptr(vtbl + 0x150u)), self_va, pkt_va, tpage); break;
                case 0x48u:
                case 0x4Cu: call_this2(rd32(gptr(vtbl + 0x158u)), self_va, pkt_va, tpage); break;
                case 0x50u:
                    if (__builtin_expect(fn_line == 0x0040DB10u, 1))
                        ot_line_pkt_0040DB10_core(self_va, pkt_va, tpage);
                    else
                        call_this2(fn_line, self_va, pkt_va, tpage);
                    break;
                case 0x58u:
                case 0x5Cu: call_this2(rd32(gptr(vtbl + 0x15Cu)), self_va, pkt_va, tpage); break;
                case 0x60u:
                    if (__builtin_expect(fn_tile == 0x0040D080u, 1))
                        ot_tile_0040D080_core(self_va, pkt_va, tpage);
                    else
                        call_this2(fn_tile, self_va, pkt_va, tpage);
                    break;
                case 0x80u: break;
                default:
                    if (cmd == 0xE1u) tpage = rd32(pkt + 4) & 0x9FFu;
                    break;
                }
            }

            g_esp -= 4u; wr32(gptr(g_esp), RECOMP_RETADDR); g_ecx = self_va + 0x84u; sub_00412690();
            g_cur_func = 0x0040B710u;
            if (g_eax == 0u) err = 1;
        } else {
            err = 1;
        }
    } else if (g_eax != 0x8876024Bu) {
        uint32_t base = rd32(cb);
        wr32(cb + 8, base);
        wr32(cb + 12, base);
        wr32(self + 0x10CC08, 0u);
        g_cur_func = saved_cur_func;
        g_esp += 4u;
        return;
    } else {
        err = 1;
    }

    {
        uint32_t base = rd32(cb);
        wr32(cb + 8, base);
        wr32(cb + 12, base);
    }
    if (!err) {
        g_esp -= 8u;
        wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
        wr32(gptr(g_esp + 4u), 0u);
        g_ecx = dev_ctx_va;
        sub_00410D40();
        g_cur_func = 0x0040B710u;
        if (g_eax == 0u) err = 1;
    }
    wr32(self + 0x10CC08, 0u);
    if (err) {
        vtbl = rd32(self);
        call_this0(rd32(gptr(vtbl + 0x110u)), self_va);
    }
    g_cur_func = saved_cur_func;
    g_esp += 4u;
}

/* ---- IJG libjpeg 6b h2v2_fancy_upsample (0x00502C00): cdecl ---- */
static inline void h2v2_fancy_upsample_core(uint32_t cinfo_va, uint32_t comp_va,
                                            uint32_t in_rows_va, uint32_t out_ptr_va) {
    int32_t max_v = rds32(gptr(cinfo_va + 0x134u));
    if (max_v <= 0) return;
    int32_t dwidth = rds32(gptr(comp_va + 0x28u));
    uint32_t out_rows_va = rd32(gptr(out_ptr_va));
    const uint32_t *out_rows = (const uint32_t *)(const void *)gptr(out_rows_va);

    int32_t outrow = 0;
    int32_t inrow  = 0;
    while (outrow < max_v) {
        uint32_t in0_va = rd32(gptr(in_rows_va + (uint32_t)(inrow * 4)));
        for (int32_t v = 0; v < 2; v++) {
            uint32_t in1_va = rd32(gptr(in_rows_va + (uint32_t)((v == 0 ? inrow - 1 : inrow + 1) * 4)));
            const uint8_t *in0 = gptr(in0_va);
            const uint8_t *in1 = gptr(in1_va);
            uint8_t *out = gptr(out_rows[outrow++]);

            int32_t thiscol = (int32_t)in0[0] * 3 + (int32_t)in1[0];
            int32_t nextcol = (int32_t)in0[1] * 3 + (int32_t)in1[1];
            out[0] = (uint8_t)((thiscol * 4 + 8) >> 4);
            out[1] = (uint8_t)((thiscol * 3 + 7 + nextcol) >> 4);
            out += 2;
            in0 += 2;
            in1 += 2;

            for (int32_t col = dwidth - 2; col > 0; col--) {
                int32_t lastcol = thiscol;
                thiscol = nextcol;
                nextcol = (int32_t)(*in0++) * 3 + (int32_t)(*in1++);
                out[0] = (uint8_t)((thiscol * 3 + 8 + lastcol) >> 4);
                out[1] = (uint8_t)((thiscol * 3 + 7 + nextcol) >> 4);
                out += 2;
            }
            out[0] = (uint8_t)((nextcol * 3 + 8 + thiscol) >> 4);
            out[1] = (uint8_t)((nextcol * 4 + 7) >> 4);
        }
        inrow++;
    }
}

void __wrap_sub_00502C00(void) {
    const uint8_t *sp = gptr(g_esp);
    h2v2_fancy_upsample_core(rd32(sp + 4), rd32(sp + 8), rd32(sp + 12), rd32(sp + 16));
    g_esp += 4u;
}

/* ---- IJG libjpeg 6b decompress_onepass (0x004FF930): cdecl ---- */
extern void sub_004FF880(void);
static uint32_t decompress_onepass_core(uint32_t cinfo_va, uint32_t outbuf_va) {
    uint8_t *cinfo      = gptr(cinfo_va);
    uint32_t total_rows = rd32(cinfo + 0x13C);
    uint32_t coef_va    = rd32(cinfo + 0x1A8);
    uint8_t *coef       = gptr(coef_va);
    uint32_t last_col   = rd32(cinfo + 0x158) - 1u;
    int32_t yoffset     = rds32(coef + 0x18);
    int32_t ylimit      = rds32(coef + 0x1C);

    uint32_t ent_fn     = rd32(gptr(rd32(cinfo + 0x1B8) + 4u));
    uint32_t idct_tbl   = rd32(cinfo + 0x1BC) + 4u;
    int32_t  ncomps     = rds32(cinfo + 0x144);
    uint32_t mcu_bytes  = rd32(cinfo + 0x160) << 7;
    uint32_t mcu_arr_va = coef_va + 0x20u;
    uint32_t mcu_buf_va = rd32(coef + 0x20);
    uint8_t *mcu_buf    = gptr(mcu_buf_va);
    const uint32_t *out_planes = (const uint32_t *)(const void *)gptr(outbuf_va);

    while (yoffset < ylimit) {
        for (uint32_t col = rd32(coef + 0x14); col <= last_col; col++) {
            memset(mcu_buf, 0, mcu_bytes);

            int ok;
            if (__builtin_expect(ent_fn == 0x00500C90u, 1)) {
                ok = decode_mcu_00500C90_core(cinfo_va, mcu_arr_va);
            } else {
                recomp_func_t f = recomp_resolve(ent_fn);
                uint32_t saved_esp = g_esp;
                g_esp -= 12u;
                wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
                wr32(gptr(g_esp + 4u), cinfo_va);
                wr32(gptr(g_esp + 8u), mcu_arr_va);
                if (f) f(); else g_eax = 0u;
                g_esp = saved_esp;
                ok = (g_eax != 0u);
            }
            if (!ok) {
                wr32(coef + 0x14, col);
                wrs32(coef + 0x18, yoffset);
                return 0u;
            }

            int32_t blkn = 0;
            uint32_t cur_row = rd32(cinfo + 0x94);
            for (int32_t ci = 0; ci < ncomps; ci++) {
                uint32_t comp_va = rd32(cinfo + 0x148 + ci * 4);
                const uint8_t *comp = gptr(comp_va);
                if (rd32(comp + 0x30) == 0u) {
                    blkn += rds32(comp + 0x3C);
                    continue;
                }
                uint32_t idct_fn  = rd32(gptr(idct_tbl + rd32(comp + 4) * 4u));
                int32_t useful    = (col < last_col) ? rds32(comp + 0x34) : rds32(comp + 0x44);
                int32_t dct_sz    = rds32(comp + 0x24);
                int32_t mcu_w     = rds32(comp + 0x34);
                int32_t mcu_h     = rds32(comp + 0x38);
                int32_t start_col = rds32(comp + 0x40) * (int32_t)col;
                int32_t last_r    = rds32(comp + 0x48);
                uint32_t out_row_va = out_planes[ci] + (uint32_t)(dct_sz * yoffset * 4);

                for (int32_t yidx = 0; yidx < mcu_h; yidx++) {
                    if ((cur_row < total_rows - 1u || yoffset + yidx < last_r) && useful > 0) {
                        uint32_t ocol = (uint32_t)start_col;
                        for (int32_t xidx = 0; xidx < useful; xidx++) {
                            uint32_t blk_va = rd32(coef + 0x20 + (blkn + xidx) * 4);
                            if (__builtin_expect(idct_fn == 0x005064D0u, 1)) {
                                idct_float_core(cinfo_va, comp_va, blk_va, out_row_va, ocol);
                            } else {
                                recomp_func_t f = recomp_resolve(idct_fn);
                                if (f) {
                                    uint32_t saved_esp = g_esp;
                                    g_esp -= 24u;
                                    wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
                                    wr32(gptr(g_esp + 4u), cinfo_va);
                                    wr32(gptr(g_esp + 8u), comp_va);
                                    wr32(gptr(g_esp + 12u), blk_va);
                                    wr32(gptr(g_esp + 16u), out_row_va);
                                    wr32(gptr(g_esp + 20u), ocol);
                                    f();
                                    g_esp = saved_esp;
                                }
                            }
                            ocol += (uint32_t)dct_sz;
                        }
                    }
                    blkn += mcu_w;
                    out_row_va += (uint32_t)(dct_sz * 4);
                }
            }
        }
        yoffset++;
        wr32(coef + 0x14, 0u);
    }

    uint32_t next_row = rd32(cinfo + 0x94) + 1u;
    wr32(cinfo + 0x9C, rd32(cinfo + 0x9C) + 1u);
    wr32(cinfo + 0x94, next_row);
    if (next_row < total_rows) {
        uint32_t saved_esp = g_esp;
        g_esp -= 8u;
        wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
        wr32(gptr(g_esp + 4u), cinfo_va);
        sub_004FF880();
        g_esp = saved_esp;
        return 3u;
    } else {
        uint32_t fin_fn = rd32(gptr(rd32(cinfo + 0x1B0) + 0x0Cu));
        recomp_func_t f = recomp_resolve(fin_fn);
        if (f) {
            uint32_t saved_esp = g_esp;
            g_esp -= 8u;
            wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
            wr32(gptr(g_esp + 4u), cinfo_va);
            f();
            g_esp = saved_esp;
        }
        return 4u;
    }
}

void __wrap_sub_004FF930(void) {
    const uint8_t *sp = gptr(g_esp);
    g_eax = decompress_onepass_core(rd32(sp + 4), rd32(sp + 8));
    g_esp += 4u;
}

/* ---- IJG libjpeg 6b noop_upsample (0x00502900): cdecl ---- */
void __wrap_sub_00502900(void) {
    const uint8_t *sp = gptr(g_esp);
    wr32(gptr(rd32(sp + 16)), rd32(sp + 12));
    g_esp += 4u;
}

/* ---- IJG libjpeg 6b sep_upsample (0x00502800): cdecl ---- */
static void sep_upsample_core(uint32_t cinfo_va, uint32_t in_buf_va,
                              uint32_t in_row_grp_va, uint32_t out_buf_va,
                              uint32_t out_ctr_va, uint32_t out_avail) {
    const uint8_t *cinfo = gptr(cinfo_va);
    uint32_t up_va = rd32(cinfo + 0x1C0);
    uint8_t *up    = gptr(up_va);
    int32_t max_v  = rds32(cinfo + 0x134);

    if (rds32(up + 0x5C) >= max_v) {
        int32_t ncomps = rds32(cinfo + 0x20);
        uint32_t comp_va = rd32(cinfo + 0xD8);
        uint32_t row_grp = rd32(gptr(in_row_grp_va));
        for (int32_t ci = 0; ci < ncomps; ci++, comp_va += 0x54u) {
            uint32_t fn = rd32(up + 0x34 + ci * 4);
            uint32_t in_plane = rd32(gptr(in_buf_va + ci * 4u));
            int32_t row_h = rds32(up + 0x64 + ci * 4);
            uint32_t in_rows = in_plane + (uint32_t)(row_h * (int32_t)row_grp * 4);
            uint32_t dst_slot = up_va + 0x0Cu + (uint32_t)(ci * 4);
            if (fn == 0x00502C00u) {
                h2v2_fancy_upsample_core(cinfo_va, comp_va, in_rows, dst_slot);
            } else if (fn == 0x00502900u) {
                wr32(gptr(dst_slot), in_rows);
            } else {
                recomp_func_t f = recomp_resolve(fn);
                if (f) {
                    uint32_t saved_esp = g_esp;
                    g_esp -= 20u;
                    wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
                    wr32(gptr(g_esp + 4u), cinfo_va);
                    wr32(gptr(g_esp + 8u), comp_va);
                    wr32(gptr(g_esp + 12u), in_rows);
                    wr32(gptr(g_esp + 16u), dst_slot);
                    f();
                    g_esp = saved_esp;
                }
            }
        }
        wr32(up + 0x5C, 0u);
    }

    uint32_t num_rows = (uint32_t)(max_v - rds32(up + 0x5C));
    uint32_t rows_left = rd32(up + 0x60);
    if (num_rows > rows_left) num_rows = rows_left;
    uint32_t out_ctr = rd32(gptr(out_ctr_va));
    uint32_t avail = out_avail - out_ctr;
    if (num_rows > avail) num_rows = avail;

    uint32_t cc_fn = rd32(gptr(rd32(cinfo + 0x1C4) + 4u));
    uint32_t dst_va = out_buf_va + out_ctr * 4u;
    if (__builtin_expect(cc_fn == 0x00502FE0u, 1)) {
        ycc_rgb_convert_core(cinfo_va, up_va + 0x0Cu, rd32(up + 0x5C), dst_va, (int32_t)num_rows);
    } else {
        recomp_func_t f = recomp_resolve(cc_fn);
        if (f) {
            uint32_t saved_esp = g_esp;
            g_esp -= 24u;
            wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
            wr32(gptr(g_esp + 4u), cinfo_va);
            wr32(gptr(g_esp + 8u), up_va + 0x0Cu);
            wr32(gptr(g_esp + 12u), rd32(up + 0x5C));
            wr32(gptr(g_esp + 16u), dst_va);
            wr32(gptr(g_esp + 20u), num_rows);
            f();
            g_esp = saved_esp;
        }
    }

    wr32(gptr(out_ctr_va), out_ctr + num_rows);
    wr32(up + 0x60, rows_left - num_rows);
    int32_t next_row = rds32(up + 0x5C) + (int32_t)num_rows;
    wrs32(up + 0x5C, next_row);
    if (next_row >= max_v) {
        wr32(gptr(in_row_grp_va), rd32(gptr(in_row_grp_va)) + 1u);
    }
}

void __wrap_sub_00502800(void) {
    const uint8_t *sp = gptr(g_esp);
    sep_upsample_core(rd32(sp + 4), rd32(sp + 8), rd32(sp + 12),
                      rd32(sp + 20), rd32(sp + 24), rd32(sp + 28));
    g_esp += 4u;
}

/* ---- IJG libjpeg 6b process_data_context_main (0x004FF420): cdecl ---- */
extern void sub_004FF680(void);
extern void sub_004FF570(void);

static inline void jpeg_post_call(uint32_t cinfo_va, uint32_t xbuf_va, uint32_t row_grp_va,
                                  uint32_t row_avail, uint32_t out_buf_va,
                                  uint32_t out_ctr_va, uint32_t max_lines) {
    uint32_t post_fn = rd32(gptr(rd32(gptr(cinfo_va + 0x1ACu)) + 4u));
    if (__builtin_expect(post_fn == 0x00502800u, 1)) {
        sep_upsample_core(cinfo_va, xbuf_va, row_grp_va, out_buf_va, out_ctr_va, max_lines);
    } else {
        recomp_func_t f = recomp_resolve(post_fn);
        if (f) {
            uint32_t saved_esp = g_esp;
            g_esp -= 32u;
            wr32(gptr(g_esp + 0u),  RECOMP_RETADDR);
            wr32(gptr(g_esp + 4u),  cinfo_va);
            wr32(gptr(g_esp + 8u),  xbuf_va);
            wr32(gptr(g_esp + 12u), row_grp_va);
            wr32(gptr(g_esp + 16u), row_avail);
            wr32(gptr(g_esp + 20u), out_buf_va);
            wr32(gptr(g_esp + 24u), out_ctr_va);
            wr32(gptr(g_esp + 28u), max_lines);
            f();
            g_esp = saved_esp;
        }
    }
}

void __wrap_sub_004FF420(void) {
    const uint8_t *sp = gptr(g_esp);
    uint32_t cinfo_va   = rd32(sp + 4);
    uint32_t out_buf_va = rd32(sp + 8);
    uint32_t out_ctr_va = rd32(sp + 12);
    uint32_t max_lines  = rd32(sp + 16);

    const uint8_t *cinfo = gptr(cinfo_va);
    uint32_t main_va = rd32(cinfo + 0x1A4);
    uint8_t *mc      = gptr(main_va);

    if (rd32(mc + 0x30) == 0u) {
        uint32_t xbuf_va = rd32(mc + 0x38 + rd32(mc + 0x40) * 4u);
        uint32_t coef_fn = rd32(gptr(rd32(cinfo + 0x1A8) + 0x0Cu));
        uint32_t ok;
        if (__builtin_expect(coef_fn == 0x004FF930u, 1)) {
            ok = decompress_onepass_core(cinfo_va, xbuf_va);
        } else {
            recomp_func_t f = recomp_resolve(coef_fn);
            uint32_t saved_esp = g_esp;
            g_esp -= 12u;
            wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
            wr32(gptr(g_esp + 4u), cinfo_va);
            wr32(gptr(g_esp + 8u), xbuf_va);
            if (f) f(); else g_eax = 0u;
            g_esp = saved_esp;
            ok = g_eax;
        }
        if (ok == 0u) {
            g_esp += 4u;
            return;
        }
        wr32(mc + 0x30, 1u);
        wrs32(mc + 0x4C, rds32(mc + 0x4C) + 1);
    }

    int32_t ctx = rds32(mc + 0x44);
    if (ctx == 2) {
        uint32_t xbuf_va = rd32(mc + 0x38 + rd32(mc + 0x40) * 4u);
        jpeg_post_call(cinfo_va, xbuf_va, main_va + 0x34u, rd32(mc + 0x48),
                       out_buf_va, out_ctr_va, max_lines);
        if (rd32(mc + 0x34) < rd32(mc + 0x48)) {
            g_esp += 4u;
            return;
        }
        wr32(mc + 0x44, 0u);
        if (rd32(gptr(out_ctr_va)) >= max_lines) {
            g_esp += 4u;
            return;
        }
        ctx = 0;
    }

    if (ctx == 0) {
        wr32(mc + 0x34, 0u);
        wrs32(mc + 0x48, rds32(cinfo + 0x138) - 1);
        if (rds32(mc + 0x4C) == rds32(cinfo + 0x13C)) {
            uint32_t saved_esp = g_esp;
            g_esp -= 8u;
            wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
            wr32(gptr(g_esp + 4u), cinfo_va);
            sub_004FF680();
            g_esp = saved_esp;
        }
        wr32(mc + 0x44, 1u);
        ctx = 1;
    }

    if (ctx == 1) {
        uint32_t xbuf_va = rd32(mc + 0x38 + rd32(mc + 0x40) * 4u);
        jpeg_post_call(cinfo_va, xbuf_va, main_va + 0x34u, rd32(mc + 0x48),
                       out_buf_va, out_ctr_va, max_lines);
        if (rd32(mc + 0x34) >= rd32(mc + 0x48)) {
            if (rds32(mc + 0x4C) == 1) {
                uint32_t saved_esp = g_esp;
                g_esp -= 8u;
                wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
                wr32(gptr(g_esp + 4u), cinfo_va);
                sub_004FF570();
                g_esp = saved_esp;
            }
            wr32(mc + 0x30, 0u);
            wr32(mc + 0x40, rd32(mc + 0x40) ^ 1u);
            int32_t rgrps = rds32(cinfo + 0x138);
            wrs32(mc + 0x34, rgrps + 1);
            wr32(mc + 0x44, 2u);
            wrs32(mc + 0x48, rgrps + 2);
        }
    }

    g_esp += 4u;
}

/* ==== WAVE 7 (libjpeg-turbo + LRU BG Cache, PS1 Tile Decoder, OT Prepass, CRC32) ==== */

/* ---- ROFS Archive CRC32 (0x00423420): cdecl, 3 args ---- */
static uint32_t crc32_00423420_core(uint32_t crc, const uint8_t *p, int32_t len) {
    const uint32_t *tbl = (const uint32_t *)(const void *)gptr(0x00511098u);
    for (int32_t i = 0; i < len; i++) {
        crc = (crc >> 8) ^ tbl[(crc ^ p[i]) & 0xFFu];
    }
    return crc;
}

void __wrap_sub_00423420(void) {
    const uint8_t *sp = gptr(g_esp);
    g_eax = crc32_00423420_core(rd32(sp + 4), gptr(rd32(sp + 8)), rds32(sp + 12));
    g_esp += 4u;
}

/* ---- PS1 256x256 4bpp/8bpp/15bpp Texture Tile Decoder + Direct Atlas Upload (0x0040B3E0) ---- */
extern void sub_00411F90(void);
static void tex_upload_0040B3E0_core(uint32_t self_va, int32_t page, uint32_t tpage, uint32_t clut) {
    uint8_t *self = gptr(self_va);
    uint32_t atlas_va = self_va + 0xC9F8u;
    uint32_t ent_va = (page >= 0) ? rd32(gptr(atlas_va + 4u + (uint32_t)page * 4u)) : 0u;
    surf_t *ddsurf = NULL;
    uint32_t amask = 0u;
    int32_t tx = 0, ty = 0;

    if (ent_va != 0u) {
        const uint8_t *ent = gptr(ent_va);
        uint32_t ddsurf_va = rd32(ent);
        surf_t *s = ddsurf_va ? hle_dd_surf(ddsurf_va) : NULL;
        int32_t cols = rds32(ent + 0x9C);
        int32_t tidx = page - rds32(ent + 0x98);
        if (s && s->px && s->bpp == 16 && cols > 0 && tidx >= 0) {
            tx = (tidx % cols) * 256;
            ty = (tidx / cols) * 256;
            if (tx >= 0 && ty >= 0 && tx + 256 <= s->w && ty + 256 <= s->h) {
                ddsurf = s;
                amask = rd32(ent + 0x7C) & 0xFFFFu;
            }
        }
    }

    uint32_t clut_off = (((clut >> 6) * 64u) + (clut & 0x3Fu)) * 32u;
    const uint8_t *clut_src = self + 0xCC08u + clut_off;
    uint32_t tp_off = (((tpage & 0x10u) << 8) + (tpage & 0x0Fu)) * 128u;
    const uint8_t *vram = self + 0xCC08u + tp_off;
    uint32_t depth = (tpage >> 7) & 3u;

    uint8_t *dst_base;
    ptrdiff_t dst_pitch;
    if (ddsurf) {
        if (hle_dd_access_hook) hle_dd_access_hook();
        if (hle_dd_sync_hook) hle_dd_sync_hook(ddsurf);
        dst_base = ddsurf->px + (ptrdiff_t)ty * (ptrdiff_t)ddsurf->pitch + (ptrdiff_t)tx * 2;
        dst_pitch = (ptrdiff_t)ddsurf->pitch;
    } else {
        dst_base = gptr(rd32(self + 0x8258));
        dst_pitch = (ptrdiff_t)rds32(self + 0x8264) * 2;
        amask = 0u;
    }

    if (depth == 0u) { /* 4bpp paletted (16 colors) */
        uint16_t pal[16];
        const uint16_t *cs = (const uint16_t *)(const void *)clut_src;
        for (int i = 0; i < 16; i++) {
            uint16_t u = cs[i];
            uint16_t p = (uint16_t)(((u & 0x7C00u) >> 10) | ((u & 0x001Fu) << 10) | (u & 0x83E0u));
            pal[i] = (amask && p != 0u) ? (uint16_t)(p | amask) : p;
        }
        for (int y = 0; y < 256; y++) {
            const uint8_t *srow = vram + y * 0x800;
            uint16_t *drow = (uint16_t *)(void *)(dst_base + y * dst_pitch);
            for (int x = 0; x < 128; x++) {
                uint8_t b = srow[x];
                drow[x * 2 + 0] = pal[b & 0x0Fu];
                drow[x * 2 + 1] = pal[b >> 4];
            }
        }
    } else if (depth == 1u) { /* 8bpp paletted (256 colors) */
        uint16_t pal[256];
        const uint16_t *cs = (const uint16_t *)(const void *)clut_src;
        for (int i = 0; i < 256; i++) {
            uint16_t u = cs[i];
            uint16_t p = (uint16_t)(((u & 0x7C00u) >> 10) | ((u & 0x001Fu) << 10) | (u & 0x83E0u));
            pal[i] = (amask && p != 0u) ? (uint16_t)(p | amask) : p;
        }
        for (int y = 0; y < 256; y++) {
            const uint8_t *srow = vram + y * 0x800;
            uint16_t *drow = (uint16_t *)(void *)(dst_base + y * dst_pitch);
            for (int x = 0; x < 256; x++) {
                drow[x] = pal[srow[x]];
            }
        }
    } else if (depth == 2u) { /* 15bpp direct color */
        for (int y = 0; y < 256; y++) {
            const uint16_t *srow = (const uint16_t *)(const void *)(vram + y * 0x800);
            uint16_t *drow = (uint16_t *)(void *)(dst_base + y * dst_pitch);
            for (int x = 0; x < 256; x++) {
                uint16_t u = srow[x];
                uint16_t p = (uint16_t)(((u & 0x7C00u) >> 10) | ((u & 0x001Fu) << 10) | (u & 0x83E0u));
                drow[x] = (amask && p != 0u) ? (uint16_t)(p | amask) : p;
            }
        }
    }

    if (ddsurf) {
        hle_dd_mark_rect(ddsurf, tx, ty, tx + 256, ty + 256);
    } else {
        uint32_t saved_esp = g_esp;
        g_esp -= 12u;
        wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
        wr32(gptr(g_esp + 4u), self_va + 0x824Cu);
        wrs32(gptr(g_esp + 8u), page);
        g_ecx = atlas_va;
        sub_00411F90();
        g_esp = saved_esp;
    }
}

void __wrap_sub_0040B3E0(void) {
    const uint8_t *sp = gptr(g_esp);
    tex_upload_0040B3E0_core(g_ecx, rds32(sp + 4), rd32(sp + 8), rd32(sp + 12));
    g_esp += 16u;
}

/* ---- PS1 Ordering Table Texture Pre-Pass (0x0040B1A0): thiscall ---- */
extern void sub_0040E7C0(void);
extern void sub_0040EB70(void);
extern void sub_0040F370(void);
extern void sub_0040F3C0(void);

static inline void ot_touch_or_upload_0040B2F0(uint32_t self_va, uint8_t *self,
                                               uint32_t tpage_raw, uint32_t clut_raw, int abe) {
    uint32_t u = tpage_raw & (abe ? 0x1FFu : 0x19Fu);
    uint32_t c = ((u & 0x180u) == 0x100u) ? 0u : (clut_raw & 0xFFFFu);
    uint32_t mgr_va = self_va + 0x84DCu;
    const uint8_t *bucket = self + 0x84DCu + (u & 0x1Fu) * 0x204u;
    int32_t cnt = rds32(bucket + 0x200u);
    uint32_t key = (u << 16) | c;
    for (int32_t i = 0; i < cnt; i++) {
        if (rd32(bucket + i * 8) == key) {
            int32_t idx = rds32(bucket + i * 8 + 4);
            if (__builtin_expect(idx >= 0, 1)) {
                wr32(gptr(rd32(self + 0x84DCu + 0x4514u) + (uint32_t)idx * 8u), 0u);
                return;
            }
            break;
        }
    }
    /* Cache miss: allocate atlas slot via 0x0040F370, decode natively, register via 0x0040F3C0 */
    uint32_t saved_esp = g_esp;
    g_esp -= 4u;
    wr32(gptr(g_esp), RECOMP_RETADDR);
    g_ecx = mgr_va;
    sub_0040F370();
    g_esp = saved_esp;
    int32_t slot = (int32_t)g_eax;
    if (slot != -1) {
        tex_upload_0040B3E0_core(self_va, slot, u, c);
        g_esp -= 16u;
        wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
        wrs32(gptr(g_esp + 4u), slot);
        wr32(gptr(g_esp + 8u), u);
        wr32(gptr(g_esp + 12u), c);
        g_ecx = mgr_va;
        sub_0040F3C0();
        g_esp = saved_esp;
    }
}

static void ot_prepass_0040B1A0_core(uint32_t self_va) {
    uint8_t *self = gptr(self_va);
    uint8_t *cb = self + 0x40;
    uint32_t cur = rd32(cb);
    uint32_t end = rd32(cb + 8);
    wr32(cb + 12, cur);
    uint32_t tpage = 0u;

    while (cur < end) {
        uint32_t sz     = rd32(gptr(cur));
        uint32_t pkt_va = cur + 4u;
        cur += sz + 4u;
        wr32(cb + 12, cur);

        const uint8_t *pkt = gptr(pkt_va);
        uint8_t cmd = pkt[7];
        int abe = (cmd & 2u) != 0u;
        switch (cmd & 0xFCu) {
        case 0x3Cu: /* GT4 */
            tpage = (uint32_t)rdu16(pkt + 0x1A);
            ot_touch_or_upload_0040B2F0(self_va, self, tpage, (uint32_t)rdu16(pkt + 0x0E), abe);
            break;
        case 0x34u: /* GT3 */
            tpage = (uint32_t)rdu16(pkt + 0x1A);
            ot_touch_or_upload_0040B2F0(self_va, self, tpage, (uint32_t)rdu16(pkt + 0x0E), abe);
            break;
        case 0x2Cu: /* FT4 */
            tpage = (uint32_t)rdu16(pkt + 0x16);
            ot_touch_or_upload_0040B2F0(self_va, self, tpage, (uint32_t)rdu16(pkt + 0x0E), abe);
            break;
        case 0x64u: /* SPRT */
            ot_touch_or_upload_0040B2F0(self_va, self, tpage, (uint32_t)rdu16(pkt + 0x0E), abe);
            break;
        case 0x24u: /* FT3 */
            tpage = (uint32_t)rdu16(pkt + 0x16);
            ot_touch_or_upload_0040B2F0(self_va, self, tpage, (uint32_t)rdu16(pkt + 0x0E), abe);
            break;
        case 0x10u:
            ot_bg_load_0040E7C0_core(self_va, pkt_va);
            break;
        case 0x14u: {
            uint32_t saved_esp = g_esp;
            g_esp -= 8u;
            wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
            wr32(gptr(g_esp + 4u), pkt_va);
            g_ecx = self_va;
            sub_0040EB70();
            g_esp = saved_esp;
            break;
        }
        default:
            if (cmd == 0xE1u) tpage = rd32(pkt + 4) & 0x9FFu;
            break;
        }
    }
}

void __wrap_sub_0040B1A0(void) {
    ot_prepass_0040B1A0_core(g_ecx);
    g_esp += 4u;
}

/* ---- Room Background JPEG Decoder (0x004FAD80): libjpeg-turbo + NEON + 28-Slot LRU Cache ---- */
extern void __real_sub_004FAD80(void);
extern void sub_004FB0D0(void);

#define JPG_LRU_SLOTS 28
typedef struct {
    uint64_t hash;
    uint32_t src_len, w, h;
    uint8_t  head[32];
    uint8_t  tail[32];
    char     fname[256];
    uint32_t last_used;
    uint16_t *px;
    size_t   cap_px;
} jpg_lru_t;

static pthread_mutex_t g_jpg_mu = PTHREAD_MUTEX_INITIALIZER;
static jpg_lru_t g_jpg_lru[JPG_LRU_SLOTS];
static uint32_t g_jpg_tick;
static tjhandle g_tj;
static uint8_t *g_tj_rgb;
static size_t g_tj_rgb_cap;

static uint64_t jpg_fast_hash(const uint8_t *buf, uint32_t len, uint32_t w, uint32_t h) {
    uint64_t h64 = 14695981039346656037ull;
    h64 = (h64 ^ (uint64_t)len) * 1099511628211ull;
    h64 = (h64 ^ ((uint64_t)w << 16 | h)) * 1099511628211ull;
    uint32_t n0 = len < 256u ? len : 256u;
    for (uint32_t i = 0; i < n0; i++)
        h64 = (h64 ^ buf[i]) * 1099511628211ull;
    if (len > 512u) {
        uint32_t mid = (len >> 1) - 128u;
        for (uint32_t i = 0; i < 256u; i++)
            h64 = (h64 ^ buf[mid + i]) * 1099511628211ull;
    }
    if (len > 256u) {
        uint32_t tail = len - 256u;
        for (uint32_t i = 0; i < 256u; i++)
            h64 = (h64 ^ buf[tail + i]) * 1099511628211ull;
    }
    return h64;
}

static void rgb888_to_xrgb1555_neon(uint16_t *dst, const uint8_t *src, size_t npix) {
    size_t i = 0;
    for (; i + 16 <= npix; i += 16) {
        uint8x16x3_t rgb = vld3q_u8(src + i * 3);
        uint8x16_t r5 = vshrq_n_u8(rgb.val[0], 3);
        uint8x16_t g5 = vshrq_n_u8(rgb.val[1], 3);
        uint8x16_t b5 = vshrq_n_u8(rgb.val[2], 3);
        uint16x8_t lo = vorrq_u16(vorrq_u16(vshlq_n_u16(vmovl_u8(vget_low_u8(r5)), 10),
                                            vshlq_n_u16(vmovl_u8(vget_low_u8(g5)), 5)),
                                  vmovl_u8(vget_low_u8(b5)));
        uint16x8_t hi = vorrq_u16(vorrq_u16(vshlq_n_u16(vmovl_u8(vget_high_u8(r5)), 10),
                                            vshlq_n_u16(vmovl_u8(vget_high_u8(g5)), 5)),
                                  vmovl_u8(vget_high_u8(b5)));
        vst1q_u16(dst + i, lo);
        vst1q_u16(dst + i + 8, hi);
    }
    for (; i < npix; i++) {
        uint16_t r = (uint16_t)(src[i * 3 + 0] >> 3);
        uint16_t g = (uint16_t)(src[i * 3 + 1] >> 3);
        uint16_t b = (uint16_t)(src[i * 3 + 2] >> 3);
        dst[i] = (uint16_t)((r << 10) | (g << 5) | b);
    }
}

void __wrap_sub_004FAD80(void) {
    const uint8_t *sp = gptr(g_esp);
    uint32_t self_va = g_ecx;
    uint32_t obj_va  = rd32(gptr(self_va));
    if (!obj_va) { __real_sub_004FAD80(); return; }

    uint8_t *obj     = gptr(obj_va);
    uint32_t src_va  = rd32(obj + 0x258);
    uint32_t src_len = rd32(obj + 0x25C);
    uint32_t w       = rd32(obj + 0xF8);
    uint32_t h       = rd32(obj + 0xFC);

    /* Fast-path only memory-backed 16-bit XRGB1555 (RE3's standard background JPEG format) */
    if (!src_va || src_len < 32u || src_len > 1024u * 1024u ||
        w == 0u || h == 0u || w > 1024u || h > 1024u ||
        rd32(obj + 0x270) != 0u || rd32(obj + 0x274) != 2u || rd32(obj + 0x278) != 0u ||
        rd32(obj + 0x280) != 10u || rd32(obj + 0x284) != 5u || rd32(obj + 0x288) != 0u) {
        __real_sub_004FAD80();
        return;
    }

    uint32_t dst_va = rd32(sp + 4);
    int32_t  pitch  = rds32(sp + 8);
    int32_t  flip_y = rds32(sp + 12);
    const uint8_t *src = gptr(src_va);
    uint64_t hash = jpg_fast_hash(src, src_len, w, h);

    pthread_mutex_lock(&g_jpg_mu);
    jpg_lru_t *hit = NULL;
    jpg_lru_t *victim = &g_jpg_lru[0];
    for (int i = 0; i < JPG_LRU_SLOTS; i++) {
        jpg_lru_t *e = &g_jpg_lru[i];
        if (e->px && e->hash == hash && e->src_len == src_len && e->w == w && e->h == h &&
            memcmp(e->head, src, 32) == 0 && memcmp(e->tail, src + src_len - 32u, 32) == 0) {
            hit = e;
            break;
        }
        if (!e->px || (victim->px && e->last_used < victim->last_used)) {
            victim = e;
        }
    }

    if (!hit) {
        if (!g_tj) g_tj = tjInitDecompress();
        size_t npix = (size_t)w * (size_t)h;
        size_t need_rgb = npix * 3u;
        if (need_rgb > g_tj_rgb_cap) {
            uint8_t *nb = (uint8_t *)realloc(g_tj_rgb, need_rgb);
            if (nb) { g_tj_rgb = nb; g_tj_rgb_cap = need_rgb; }
        }
        if (!g_tj || !g_tj_rgb ||
            tjDecompress2(g_tj, src, (unsigned long)src_len, g_tj_rgb,
                          (int)w, (int)(w * 3u), (int)h, TJPF_RGB,
                          TJFLAG_FASTDCT | TJFLAG_FASTUPSAMPLE) != 0) {
            pthread_mutex_unlock(&g_jpg_mu);
            __real_sub_004FAD80();
            return;
        }
        if (npix > victim->cap_px) {
            uint16_t *np = (uint16_t *)realloc(victim->px, npix * 2u);
            if (!np) {
                pthread_mutex_unlock(&g_jpg_mu);
                __real_sub_004FAD80();
                return;
            }
            victim->px = np;
            victim->cap_px = npix;
        }
        rgb888_to_xrgb1555_neon(victim->px, g_tj_rgb, npix);
        victim->hash = hash;
        victim->src_len = src_len;
        victim->w = w;
        victim->h = h;
        victim->fname[0] = '\0';
        memcpy(victim->head, src, 32);
        memcpy(victim->tail, src + src_len - 32u, 32);
        hit = victim;
    }

    hit->last_used = ++g_jpg_tick;
    if (!flip_y && pitch == (int32_t)(w * 2u)) {
        memcpy(gptr(dst_va), hit->px, (size_t)w * (size_t)h * 2u);
    } else {
        uint8_t *dst = gptr(dst_va);
        int32_t row_step = pitch;
        if (flip_y) {
            dst += (ptrdiff_t)(h - 1u) * (ptrdiff_t)pitch;
            row_step = -pitch;
        }
        size_t row_bytes = (size_t)w * 2u;
        for (uint32_t y = 0; y < h; y++) {
            memcpy(dst, hit->px + (size_t)y * (size_t)w, row_bytes);
            dst += row_step;
        }
    }
    pthread_mutex_unlock(&g_jpg_mu);

    /* Destroy guest libjpeg decompression state & mark object finished */
    {
        uint32_t saved_esp = g_esp;
        g_esp -= 8u;
        wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
        wr32(gptr(g_esp + 4u), obj_va + 0x88u);
        sub_004FB0D0();
        g_esp = saved_esp;
    }
    wr32(obj, 0u);
    g_eax = 0u;
    g_esp += 16u;
}

/* ==== WAVE 8 (BG Loader + Filename LRU, BG Quad Emitter, OT Submitter, ROFS Reader) ==== */

/* ---- Helper: thiscall with 3 stack args ---- */
static inline void call_this3(uint32_t fn_va, uint32_t this_va, uint32_t a0, uint32_t a1, uint32_t a2) {
    recomp_func_t f = recomp_resolve(fn_va);
    if (!f) return;
    g_esp -= 16u;
    wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
    wr32(gptr(g_esp + 4u), a0);
    wr32(gptr(g_esp + 8u), a1);
    wr32(gptr(g_esp + 12u), a2);
    g_ecx = this_va;
    f();
}

/* ---- Background Quad Emitter (0x0040E0E0): thiscall, ret 0x1C ---- */
static void ot_bg_draw_0040E0E0_core(uint32_t self_va, uint32_t tiles_va,
                                     int32_t x, int32_t y, int32_t dw, int32_t dh,
                                     int32_t sw, int32_t sh) {
    uint8_t *self = gptr(self_va);
    float scale_x, scale_y;
    memcpy(&scale_x, self + 0x84D4, 4);
    memcpy(&scale_y, self + 0x84D8, 4);

    if (tiles_va == 0u || rd32(gptr(tiles_va + 0x40u)) == 0u) {
        float fx0 = (float)floor((double)((float)x * scale_x));
        float fy0 = (float)floor((double)((float)y * scale_y));
        float fx1 = (float)floor((double)((float)(x + dw) * scale_x + 0.5f));
        float fy1 = (float)floor((double)((float)(y + dh) * scale_y + 0.5f));
        memcpy(self + 0x82CC, &fx0, 4); memcpy(self + 0x82E4, &fx0, 4);
        memcpy(self + 0x82E8, &fy0, 4); memcpy(self + 0x8318, &fy0, 4);
        memcpy(self + 0x82FC, &fx1, 4); memcpy(self + 0x8314, &fx1, 4);
        memcpy(self + 0x82D0, &fy1, 4); memcpy(self + 0x8300, &fy1, 4);
        wr32(self + 0x82DC, 0xFF000000u);
        wr32(self + 0x82F4, 0xFF000000u);
        wr32(self + 0x830C, 0xFF000000u);
        wr32(self + 0x8324, 0xFF000000u);
        uint32_t saved_esp = g_esp;
        g_esp -= 16u;
        wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
        wr32(gptr(g_esp + 4u), self_va + 0x82CCu);
        wr32(gptr(g_esp + 8u), 4u);
        wr32(gptr(g_esp + 12u), 0u);
        g_ecx = self_va + 0x84u;
        sub_004126E0();
        g_esp = saved_esp;
        return;
    }

    wr32(self + 0x845C, 0xFFFFFFFFu);
    wr32(self + 0x847C, 0xFFFFFFFFu);
    wr32(self + 0x849C, 0xFFFFFFFFu);
    wr32(self + 0x84BC, 0xFFFFFFFFu);
    wr32(self + 0x8460, 0u);
    wr32(self + 0x8480, 0u);
    wr32(self + 0x84A0, 0u);
    wr32(self + 0x84C0, 0u);

    uint32_t flags = ((int32_t)((float)dw * scale_x) == sw &&
                      (int32_t)((float)dh * scale_y) == sh) ? 0x11u : 0x10u;

    uint32_t atlas_va = self_va + 0xC9F8u;
    uint32_t tile_idx = 0u;
    float one = 1.0f;
    float fdw = (float)dw, fdh = (float)dh;
    float fsw = (float)sw, fsh = (float)sh;
    float fx = (float)x, fy = (float)y;

    for (int32_t row = 0; row < sh; row += 254) {
        int32_t th = (sh - row < 254) ? (sh - row) : 254;
        float fy0 = (float)floor((double)((((float)row * fdh) / fsh + fy) * scale_y));
        float fy1 = (float)floor((double)((((float)(row + th) * fdh) / fsh + fy) * scale_y));
        float v1  = (float)th + 1.0f;

        for (int32_t col = 0; col < sw; col += 254) {
            int32_t tw = (sw - col < 254) ? (sw - col) : 254;
            float fx0 = (float)floor((double)((((float)col * fdw) / fsw + fx) * scale_x));
            float fx1 = (float)floor((double)((((float)(col + tw) * fdw) / fsw + fx) * scale_x));
            float u1  = (float)tw + 1.0f;

            memcpy(self + 0x844C, &fx0, 4); memcpy(self + 0x846C, &fx0, 4);
            memcpy(self + 0x8470, &fy0, 4); memcpy(self + 0x84B0, &fy0, 4);
            memcpy(self + 0x848C, &fx1, 4); memcpy(self + 0x84AC, &fx1, 4);
            memcpy(self + 0x8450, &fy1, 4); memcpy(self + 0x8490, &fy1, 4);
            memcpy(self + 0x8464, &one, 4); memcpy(self + 0x8484, &one, 4);
            memcpy(self + 0x8488, &one, 4); memcpy(self + 0x84C8, &one, 4);
            memcpy(self + 0x84A4, &u1,  4); memcpy(self + 0x84C4, &u1,  4);
            memcpy(self + 0x8468, &v1,  4); memcpy(self + 0x84A8, &v1,  4);

            int32_t page = rds32(gptr(tiles_va + tile_idx * 4u));
            tile_idx++;
            uv_atlas_00412010_core(atlas_va, page, self_va + 0x844Cu, 4);
            uint32_t ent_va = rd32(gptr(atlas_va + 4u + (uint32_t)page * 4u));
            uint32_t tex_id = ent_va ? rd32(gptr(ent_va + 4u)) : 0u;
            d3d_stage_00412940_core(self_va + 0x84u, self_va + 0x844Cu, 4, tex_id, flags);
        }
    }
}

void __wrap_sub_0040E0E0(void) {
    const uint8_t *sp = gptr(g_esp);
    ot_bg_draw_0040E0E0_core(g_ecx, rd32(sp + 4), rds32(sp + 8), rds32(sp + 12),
                             rds32(sp + 16), rds32(sp + 20), rds32(sp + 24), rds32(sp + 28));
    g_esp += 32u;
}

/* ---- Background Packet Dispatch (0x0040E4B0): thiscall, ret 4 ---- */
static void ot_bg_pkt_0040E4B0_core(uint32_t self_va, uint32_t pkt_va) {
    const uint8_t *pkt = gptr(pkt_va);
    const char *fname = (const char *)gptr(rd32(pkt + 8));
    uint32_t slot0_va = self_va + 0x84DCu + 0x4080u;
    uint32_t tiles_va = 0u;
    int32_t sw = 0, sh = 0;

    if (strcmp(fname, (const char *)gptr(slot0_va)) == 0) {
        tiles_va = slot0_va + 0x408u;
        sw = rds32(gptr(slot0_va + 0x400u));
        sh = rds32(gptr(slot0_va + 0x404u));
    }

    int32_t x  = rds32(pkt + 0x0C);
    int32_t y  = rds32(pkt + 0x10);
    int32_t dw = rds32(pkt + 0x14);
    int32_t dh = rds32(pkt + 0x18);

    uint32_t fn = rd32(gptr(rd32(gptr(self_va)) + 0x114u));
    if (__builtin_expect(fn == 0x0040E0E0u, 1)) {
        ot_bg_draw_0040E0E0_core(self_va, tiles_va, x, y, dw, dh, sw, sh);
    } else {
        recomp_func_t f = recomp_resolve(fn);
        if (f) {
            uint32_t saved_esp = g_esp;
            g_esp -= 32u;
            wr32(gptr(g_esp + 0u),  RECOMP_RETADDR);
            wr32(gptr(g_esp + 4u),  tiles_va);
            wrs32(gptr(g_esp + 8u),  x);
            wrs32(gptr(g_esp + 12u), y);
            wrs32(gptr(g_esp + 16u), dw);
            wrs32(gptr(g_esp + 20u), dh);
            wrs32(gptr(g_esp + 24u), sw);
            wrs32(gptr(g_esp + 28u), sh);
            g_ecx = self_va;
            f();
            g_esp = saved_esp;
        }
    }
}

void __wrap_sub_0040E4B0(void) {
    uint32_t pkt_va = rd32(gptr(g_esp + 4u));
    ot_bg_pkt_0040E4B0_core(g_ecx, pkt_va);
    g_esp += 8u;
}

/* ---- Room Background JPEG Loader (0x0040E7C0): Filename-Keyed LRU + Direct Atlas Upload ---- */
extern void __real_sub_0040E7C0(void);
extern void sub_0040F770(void);
extern void sub_0040F200(void);
extern void sub_0040ED50(void);
extern void sub_00413D10(void);
extern void sub_00413D70(void);

static void ot_bg_load_fallback(uint32_t self_va, uint32_t pkt_va) {
    uint32_t saved_esp = g_esp;
    g_esp -= 8u;
    wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
    wr32(gptr(g_esp + 4u), pkt_va);
    g_ecx = self_va;
    __real_sub_0040E7C0();
    g_esp = saved_esp;
}

static void ot_bg_load_0040E7C0_core(uint32_t self_va, uint32_t pkt_va) {
    uint32_t saved_cur = g_cur_func;
    uint8_t *self = gptr(self_va);
    uint32_t mgr_va = self_va + 0x84DCu;
    uint32_t fname_va = rd32(gptr(pkt_va + 8u));
    const char *fname = (const char *)gptr(fname_va);
    uint32_t slot0_va = mgr_va + 0x4080u;

    /* 1. Fast hit on the game's 1-slot active atlas cache (FUN_0040f680 + FUN_0040f2c0) */
    if (strcmp(fname, (const char *)gptr(slot0_va)) == 0) {
        int32_t cnt = rds32(gptr(slot0_va + 0x448u));
        uint32_t lru_arr = rd32(gptr(mgr_va + 0x4514u));
        for (int32_t i = 0; i < cnt; i++) {
            int32_t pg = rds32(gptr(slot0_va + 0x408u + (uint32_t)i * 4u));
            wr32(gptr(lru_arr + (uint32_t)pg * 8u), 0u);
        }
        return;
    }

    /* 2. Filename-keyed hit in our 12-slot decoded XRGB1555 LRU cache (ZERO disk I/O + ZERO decode!) */
    pthread_mutex_lock(&g_jpg_mu);
    jpg_lru_t *hit = NULL;
    for (int i = 0; i < JPG_LRU_SLOTS; i++) {
        jpg_lru_t *e = &g_jpg_lru[i];
        if (e->px && e->fname[0] && strcmp(e->fname, fname) == 0) {
            hit = e;
            break;
        }
    }

    if (!hit) {
        pthread_mutex_unlock(&g_jpg_mu);

        /* 3. Cache miss: read raw compressed JPEG via VFS into temporary guest buffer */
        uint32_t ctx_va = rd32(self + 4);
        uint32_t vfs_va = ctx_va ? rd32(gptr(ctx_va + 0x24u)) : 0u;
        if (!vfs_va) { ot_bg_load_fallback(self_va, pkt_va); g_cur_func = saved_cur; return; }
        uint32_t vtbl = rd32(gptr(vfs_va));

        call_this3(rd32(gptr(vtbl + 0x20u)), vfs_va, fname_va, 0u, 0u);
        int32_t fd = (int32_t)g_eax;
        if (fd == -1) { ot_bg_load_fallback(self_va, pkt_va); g_cur_func = saved_cur; return; }

        call_this3(rd32(gptr(vtbl + 0x30u)), vfs_va, (uint32_t)fd, 0u, 2u);
        int32_t fsize = (int32_t)g_eax;
        if (fsize < 32 || fsize > 1024 * 1024) {
            call_this1(rd32(gptr(vtbl + 0x24u)), vfs_va, (uint32_t)fd);
            g_cur_func = 0x0040E7C0u;
            ot_bg_load_fallback(self_va, pkt_va);
            g_cur_func = saved_cur;
            return;
        }

        uint32_t saved_esp = g_esp;
        g_esp -= 8u;
        wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
        wrs32(gptr(g_esp + 4u), fsize);
        g_ecx = ctx_va;
        sub_00413D10();
        g_esp = saved_esp;
        g_cur_func = 0x0040E7C0u;
        uint32_t buf_va = g_eax;
        if (!buf_va) {
            call_this1(rd32(gptr(vtbl + 0x24u)), vfs_va, (uint32_t)fd);
            g_cur_func = 0x0040E7C0u;
            ot_bg_load_fallback(self_va, pkt_va);
            g_cur_func = saved_cur;
            return;
        }

        call_this3(rd32(gptr(vtbl + 0x30u)), vfs_va, (uint32_t)fd, 0u, 0u);
        call_this3(rd32(gptr(vtbl + 0x28u)), vfs_va, (uint32_t)fd, buf_va, (uint32_t)fsize);
        int32_t nread = (int32_t)g_eax;
        call_this1(rd32(gptr(vtbl + 0x24u)), vfs_va, (uint32_t)fd);
        /* Restore g_cur_func immediately after VFS::Close (0x00414BD0) so subsequent
         * JPEG decode / NEON conversion / atlas copy is attributed to 0x0040E7C0. */
        g_cur_func = 0x0040E7C0u;

        if (nread != fsize) {
            g_esp -= 8u;
            wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
            wr32(gptr(g_esp + 4u), buf_va);
            g_ecx = ctx_va;
            sub_00413D70();
            g_esp = saved_esp;
            g_cur_func = 0x0040E7C0u;
            ot_bg_load_fallback(self_va, pkt_va);
            g_cur_func = saved_cur;
            return;
        }

        const uint8_t *src = gptr(buf_va);
        int jw = 0, jh = 0, subsamp = 0, cs = 0;

        pthread_mutex_lock(&g_jpg_mu);
        if (!g_tj) g_tj = tjInitDecompress();
        int hdr_ok = g_tj && (tjDecompressHeader3(g_tj, src, (unsigned long)fsize,
                                                  &jw, &jh, &subsamp, &cs) == 0) &&
                     jw > 0 && jh > 0 && jw <= 1024 && jh <= 1024;
        if (!hdr_ok) {
            pthread_mutex_unlock(&g_jpg_mu);
            g_esp -= 8u;
            wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
            wr32(gptr(g_esp + 4u), buf_va);
            g_ecx = ctx_va;
            sub_00413D70();
            g_esp = saved_esp;
            g_cur_func = 0x0040E7C0u;
            ot_bg_load_fallback(self_va, pkt_va);
            g_cur_func = saved_cur;
            return;
        }

        uint64_t hash = jpg_fast_hash(src, (uint32_t)fsize, (uint32_t)jw, (uint32_t)jh);
        jpg_lru_t *victim = &g_jpg_lru[0];
        for (int i = 0; i < JPG_LRU_SLOTS; i++) {
            jpg_lru_t *e = &g_jpg_lru[i];
            if (e->px && e->hash == hash && e->src_len == (uint32_t)fsize &&
                e->w == (uint32_t)jw && e->h == (uint32_t)jh &&
                memcmp(e->head, src, 32) == 0 && memcmp(e->tail, src + fsize - 32, 32) == 0) {
                hit = e;
                break;
            }
            if (!e->px || (victim->px && e->last_used < victim->last_used))
                victim = e;
        }

        if (!hit) {
            size_t npix = (size_t)jw * (size_t)jh;
            size_t need_rgb = npix * 3u;
            if (need_rgb > g_tj_rgb_cap) {
                uint8_t *nb = (uint8_t *)realloc(g_tj_rgb, need_rgb);
                if (nb) { g_tj_rgb = nb; g_tj_rgb_cap = need_rgb; }
            }
            if (!g_tj_rgb ||
                tjDecompress2(g_tj, src, (unsigned long)fsize, g_tj_rgb,
                              jw, jw * 3, jh, TJPF_RGB,
                              TJFLAG_FASTDCT | TJFLAG_FASTUPSAMPLE) != 0) {
                pthread_mutex_unlock(&g_jpg_mu);
                g_esp -= 8u;
                wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
                wr32(gptr(g_esp + 4u), buf_va);
                g_ecx = ctx_va;
                sub_00413D70();
                g_esp = saved_esp;
                g_cur_func = 0x0040E7C0u;
                ot_bg_load_fallback(self_va, pkt_va);
                g_cur_func = saved_cur;
                return;
            }
            if (npix > victim->cap_px) {
                uint16_t *np = (uint16_t *)realloc(victim->px, npix * 2u);
                if (!np) {
                    pthread_mutex_unlock(&g_jpg_mu);
                    g_esp -= 8u;
                    wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
                    wr32(gptr(g_esp + 4u), buf_va);
                    g_ecx = ctx_va;
                    sub_00413D70();
                    g_esp = saved_esp;
                    g_cur_func = 0x0040E7C0u;
                    ot_bg_load_fallback(self_va, pkt_va);
                    g_cur_func = saved_cur;
                    return;
                }
                victim->px = np;
                victim->cap_px = npix;
            }
            rgb888_to_xrgb1555_neon(victim->px, g_tj_rgb, npix);
            victim->hash = hash;
            victim->src_len = (uint32_t)fsize;
            victim->w = (uint32_t)jw;
            victim->h = (uint32_t)jh;
            memcpy(victim->head, src, 32);
            memcpy(victim->tail, src + fsize - 32, 32);
            hit = victim;
        }

        size_t flen = strlen(fname);
        if (flen < sizeof(hit->fname)) {
            memcpy(hit->fname, fname, flen + 1u);
        } else {
            hit->fname[0] = '\0';
        }

        /* Free compressed JPEG guest buffer immediately */
        g_esp -= 8u;
        wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
        wr32(gptr(g_esp + 4u), buf_va);
        g_ecx = ctx_va;
        sub_00413D70();
        g_esp = saved_esp;
        g_cur_func = 0x0040E7C0u;
    }

    hit->last_used = ++g_jpg_tick;
    const uint16_t *src_px = hit->px;
    uint32_t w = hit->w, h = hit->h;

    /* 4. Allocate 1-slot atlas record via sub_0040F770(mgr_va) */
    uint32_t saved_esp = g_esp;
    g_esp -= 4u;
    wr32(gptr(g_esp), RECOMP_RETADDR);
    g_ecx = mgr_va;
    sub_0040F770();
    g_esp = saved_esp;
    g_cur_func = 0x0040E7C0u;
    uint32_t slot_va = g_eax;
    if (!slot_va) {
        pthread_mutex_unlock(&g_jpg_mu);
        g_cur_func = saved_cur;
        return;
    }

    strncpy((char *)gptr(slot_va), fname, 0x400);
    wr32(gptr(slot_va + 0x400u), w);
    wr32(gptr(slot_va + 0x404u), h);

    /* 5. Direct tile copy + 1-px border clamp into atlas ddsurf->px (ZERO 614KB alloc, ZERO BitBlt!) */
    uint32_t atlas_va = self_va + 0xC9F8u;
    uint32_t lru_arr = rd32(gptr(mgr_va + 0x4514u));

    for (uint32_t y = 0; y < h; y += 254u) {
        uint32_t th = (h - y < 254u) ? (h - y) : 254u;
        for (uint32_t x = 0; x < w; x += 254u) {
            uint32_t tw = (w - x < 254u) ? (w - x) : 254u;

            g_esp -= 4u;
            wr32(gptr(g_esp), RECOMP_RETADDR);
            g_ecx = mgr_va;
            sub_0040F370();
            g_esp = saved_esp;
            g_cur_func = 0x0040E7C0u;
            int32_t page = (int32_t)g_eax;
            if (page == -1) {
                g_esp -= 8u;
                wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
                wr32(gptr(g_esp + 4u), slot_va + 0x408u);
                g_ecx = mgr_va;
                sub_0040F200();
                g_esp = saved_esp;
                pthread_mutex_unlock(&g_jpg_mu);
                g_cur_func = saved_cur;
                return;
            }

            uint32_t ent_va = rd32(gptr(atlas_va + 4u + (uint32_t)page * 4u));
            surf_t *ddsurf = NULL;
            int32_t tx = 0, ty = 0;
            if (ent_va != 0u) {
                const uint8_t *ent = gptr(ent_va);
                uint32_t ddsurf_va = rd32(ent);
                surf_t *s = ddsurf_va ? hle_dd_surf(ddsurf_va) : NULL;
                int32_t cols = rds32(ent + 0x9C);
                int32_t tidx = page - rds32(ent + 0x98);
                if (s && s->px && s->bpp == 16 && s->gmask == 0x03E0u && cols > 0 && tidx >= 0) {
                    tx = (tidx % cols) * 256;
                    ty = (tidx / cols) * 256;
                    if (tx >= 0 && ty >= 0 && tx + 256 <= s->w && ty + 256 <= s->h)
                        ddsurf = s;
                }
            }

            if (ddsurf) {
                if (hle_dd_access_hook) hle_dd_access_hook();
                if (hle_dd_sync_hook) hle_dd_sync_hook(ddsurf);
                uint8_t *base = ddsurf->px + (ptrdiff_t)ty * (ptrdiff_t)ddsurf->pitch + (ptrdiff_t)tx * 2;
                ptrdiff_t pitch = (ptrdiff_t)ddsurf->pitch;
                size_t row_bytes = (size_t)tw * 2u;

                for (uint32_t r = 0; r < th; r++) {
                    memcpy(base + (ptrdiff_t)(r + 1u) * pitch + 2,
                           src_px + (size_t)(y + r) * (size_t)w + x, row_bytes);
                }
                /* Bit-exact 1-px border clamp matching FUN_0040ed50 */
                memcpy(base + 2, base + pitch + 2, row_bytes);
                memcpy(base + (ptrdiff_t)(th + 1u) * pitch + 2,
                       base + (ptrdiff_t)th * pitch + 2, row_bytes);
                for (uint32_t r = 0; r < th + 2u; r++) {
                    uint16_t *dr = (uint16_t *)(void *)(base + (ptrdiff_t)r * pitch);
                    dr[0]      = dr[1];
                    dr[tw + 1] = dr[tw];
                }
                hle_dd_mark_rect(ddsurf, tx, ty, tx + 256, ty + 256);
            } else {
                uint8_t *tmp = gptr(rd32(self + 0x8258));
                ptrdiff_t tpitch = (ptrdiff_t)rds32(self + 0x8264) * 2;
                size_t row_bytes = (size_t)tw * 2u;
                for (uint32_t r = 0; r < th; r++) {
                    memcpy(tmp + (ptrdiff_t)(r + 1u) * tpitch + 2,
                           src_px + (size_t)(y + r) * (size_t)w + x, row_bytes);
                }
                g_esp -= 12u;
                wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
                wr32(gptr(g_esp + 4u), tw);
                wr32(gptr(g_esp + 8u), th);
                g_ecx = self_va;
                sub_0040ED50();
                g_esp = saved_esp;
                g_cur_func = 0x0040E7C0u;

                g_esp -= 12u;
                wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
                wr32(gptr(g_esp + 4u), self_va + 0x824Cu);
                wrs32(gptr(g_esp + 8u), page);
                g_ecx = atlas_va;
                sub_00411F90();
                g_esp = saved_esp;
                g_cur_func = 0x0040E7C0u;
            }

            /* Register tile in LRU & slot page list (FUN_0040f190 + FUN_0040f9a0) */
            wr32(gptr(lru_arr + (uint32_t)page * 8u), 0u);
            wr32(gptr(lru_arr + (uint32_t)page * 8u + 4u), 1u);
            uint32_t cnt = rd32(gptr(slot_va + 0x448u));
            wrs32(gptr(slot_va + 0x408u + cnt * 4u), page);
            wr32(gptr(slot_va + 0x448u), cnt + 1u);
        }
    }

    pthread_mutex_unlock(&g_jpg_mu);
    g_cur_func = saved_cur;
}

void __wrap_sub_0040E7C0(void) {
    uint32_t pkt_va = rd32(gptr(g_esp + 4u));
    ot_bg_load_0040E7C0_core(g_ecx, pkt_va);
    g_esp += 8u;
}

/* ---- PS1 Ordering Table Submission Walker (0x0041F6A0): thiscall, ret 4 ---- */
extern void sub_0041F950(void); extern void sub_0041F970(void); extern void sub_0041F990(void);
extern void sub_0041F9B0(void); extern void sub_0041F9D0(void); extern void sub_0041FA10(void);
extern void sub_0041FA70(void); extern void sub_0041FAB0(void); extern void sub_0041FB00(void);
extern void sub_0041FB40(void); extern void sub_0041FBA0(void); extern void sub_0041FBF0(void);
extern void sub_0041FC50(void); extern void sub_0041FC70(void); extern void sub_0041FCB0(void);
extern void sub_0041FCD0(void); extern void sub_0041FD10(void); extern void sub_0041FD30(void);
extern void sub_0041FD50(void); extern void sub_0041FDB0(void); extern void sub_0041FE10(void);
extern void sub_0041FE70(void); extern void sub_0041FED0(void); extern void sub_0041FF30(void);
extern void sub_0041FF50(void);

static inline int32_t ot_submit_call(void (*fn)(void), uint32_t self_va, uint32_t p_va) {
    uint32_t saved_esp = g_esp;
    g_esp -= 8u;
    wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
    wr32(gptr(g_esp + 4u), p_va);
    g_ecx = self_va;
    fn();
    g_esp = saved_esp;
    return (int32_t)g_eax;
}

void __wrap_sub_0041F6A0(void) {
    uint32_t self_va = g_ecx;
    uint32_t cur_va  = g_esp + 4u; /* exact match to LEA EBX,[ESP+0x1c] */
    uint8_t *self    = gptr(self_va);

    /* Emit initial 8-byte 0xE1 tpage state packet */
    uint32_t init_pkt[2] = { 0u, 0xE1000000u | rd32(self + 0x64) };
    if (cmdbuf_append_host(self_va + 0x40u, 8u, init_pkt) == 0u) {
        g_esp += 8u;
        return;
    }

    uint32_t vtbl = rd32(self);
    uint32_t fn_gt4  = rd32(gptr(vtbl + 0xC4u));
    uint32_t fn_gt3  = rd32(gptr(vtbl + 0xBCu));
    uint32_t fn_ft4  = rd32(gptr(vtbl + 0xB4u));
    uint32_t fn_ft3  = rd32(gptr(vtbl + 0xACu));
    uint32_t fn_sprt = rd32(gptr(vtbl + 0xDCu));
    uint32_t fn_bg   = rd32(gptr(vtbl + 0x98u));
    uint32_t fn_e1   = rd32(gptr(vtbl + 0xE4u));

    for (;;) {
        uint32_t tag = rd32(gptr(cur_va));
        uint32_t low = tag & 3u;
        int32_t cnt = (low == 3u) ? 1 : (low == 1u) ? 2 : 0;
        uint32_t p_va = cur_va;

        while (cnt > 0) {
            cnt--;
            const uint8_t *p = gptr(p_va);
            uint8_t cmd = p[7];
            int32_t adv = -1;

            switch (cmd & 0xFCu) {
            case 0x3Cu: /* GT4 (0x34 bytes) */
                if (__builtin_expect(fn_gt4 == 0x0040B6F0u, 1)) {
                    cmdbuf_004203D0_core(self_va + 0x40u, 0x34u, p_va);
                    wr32(self + 0x64, (uint32_t)rdu16(p + 0x1A));
                    adv = 0x34;
                } else {
                    adv = ot_submit_call(sub_0041FBF0, self_va, p_va);
                }
                break;
            case 0x34u: /* GT3 (0x28 bytes) */
                if (__builtin_expect(fn_gt3 == 0x0040B6F0u, 1)) {
                    cmdbuf_004203D0_core(self_va + 0x40u, 0x28u, p_va);
                    wr32(self + 0x64, (uint32_t)rdu16(p + 0x1A));
                    adv = 0x28;
                } else {
                    adv = ot_submit_call(sub_0041FB40, self_va, p_va);
                }
                break;
            case 0x2Cu: /* FT4 (0x28 bytes) */
                if (__builtin_expect(fn_ft4 == 0x0040B6F0u, 1)) {
                    cmdbuf_004203D0_core(self_va + 0x40u, 0x28u, p_va);
                    wr32(self + 0x64, (uint32_t)rdu16(p + 0x16));
                    adv = 0x28;
                } else {
                    adv = ot_submit_call(sub_0041FAB0, self_va, p_va);
                }
                break;
            case 0x64u: /* SPRT (0x14 bytes) */
                if (__builtin_expect(fn_sprt == 0x0040B6F0u, 1)) {
                    cmdbuf_004203D0_core(self_va + 0x40u, 0x14u, p_va);
                    adv = 0x14;
                } else {
                    adv = ot_submit_call(sub_0041FD30, self_va, p_va);
                }
                break;
            case 0x24u: /* FT3 (0x20 bytes) */
                if (__builtin_expect(fn_ft3 == 0x0040B6F0u, 1)) {
                    cmdbuf_004203D0_core(self_va + 0x40u, 0x20u, p_va);
                    wr32(self + 0x64, (uint32_t)rdu16(p + 0x16));
                    adv = 0x20;
                } else {
                    adv = ot_submit_call(sub_0041FA10, self_va, p_va);
                }
                break;
            case 0x10u: /* BG (0x1C bytes) */
                if (__builtin_expect(fn_bg == 0x0040B6F0u, 1)) {
                    cmdbuf_004203D0_core(self_va + 0x40u, 0x1Cu, p_va);
                    adv = 0x1C;
                } else {
                    adv = ot_submit_call(sub_0041F950, self_va, p_va);
                }
                break;
            case 0x14u: adv = ot_submit_call(sub_0041F970, self_va, p_va); break;
            case 0x18u: adv = ot_submit_call(sub_0041F990, self_va, p_va); break;
            case 0x1Cu: adv = ot_submit_call(sub_0041F9B0, self_va, p_va); break;
            case 0x20u: adv = ot_submit_call(sub_0041F9D0, self_va, p_va); break;
            case 0x28u: adv = ot_submit_call(sub_0041FA70, self_va, p_va); break;
            case 0x30u: adv = ot_submit_call(sub_0041FB00, self_va, p_va); break;
            case 0x38u: adv = ot_submit_call(sub_0041FBA0, self_va, p_va); break;
            case 0x40u: adv = ot_submit_call(sub_0041FC50, self_va, p_va); break;
            case 0x48u:
            case 0x4Cu: adv = ot_submit_call(sub_0041FC70, self_va, p_va); break;
            case 0x50u: adv = ot_submit_call(sub_0041FCB0, self_va, p_va); break;
            case 0x58u:
            case 0x5Cu: adv = ot_submit_call(sub_0041FCD0, self_va, p_va); break;
            case 0x60u: adv = ot_submit_call(sub_0041FD10, self_va, p_va); break;
            case 0x68u: adv = ot_submit_call(sub_0041FD50, self_va, p_va); break;
            case 0x70u: adv = ot_submit_call(sub_0041FDB0, self_va, p_va); break;
            case 0x74u: adv = ot_submit_call(sub_0041FE10, self_va, p_va); break;
            case 0x78u: adv = ot_submit_call(sub_0041FE70, self_va, p_va); break;
            case 0x7Cu: adv = ot_submit_call(sub_0041FED0, self_va, p_va); break;
            case 0x80u: adv = ot_submit_call(sub_0041FF30, self_va, p_va); break;
            default:
                if (cmd == 0xE1u) {
                    if (__builtin_expect(fn_e1 == 0x0040B6F0u, 1)) {
                        cmdbuf_004203D0_core(self_va + 0x40u, 8u, p_va);
                        wr32(self + 0x64, rd32(p + 4) & 0x9FFu);
                        adv = 8;
                    } else {
                        adv = ot_submit_call(sub_0041FF50, self_va, p_va);
                    }
                } else {
                    adv = -1;
                }
                break;
            }

            if (adv == -1) break;
            p_va += (uint32_t)(adv - 4);
        }

        cur_va = rd32(gptr(cur_va)) & 0xFFFFFFFCu;
        if (cur_va == 0u || cur_va < 0x1000u) break;
    }

    g_esp += 8u;
}

/* ---- ROFS Block Reader (0x004227C0) & Stream Reader (0x00422310): Native XOR + CRC32 + LZSS ---- */
extern void sub_004222B0(void);
extern void sub_00422470(void);
extern void sub_00422940(void);
extern void sub_004229A0(void);
extern void sub_004215A0(void);
extern void sub_00421530(void);
extern void sub_00421480(void);
extern void sub_00421610(void);

static uint32_t rofs_read_block_004227C0_core(uint32_t self_va, uint32_t file_va,
                                              uint32_t dst_va, int32_t blk) {
    const uint8_t *file = gptr(file_va);
    uint32_t off = 0u;
    for (int32_t i = 0; i < blk; i++)
        off += rd32(file + 0x524 + (uint32_t)i * 4u);

    uint32_t comp_sz = rd32(file + 0x524 + (uint32_t)blk * 4u);
    if (comp_sz > 0x8000u) return 0u;

    uint32_t saved_esp = g_esp;
    uint32_t raw_va = saved_esp - 0x8000u;

    /* Seek to block offset via sub_004222B0(file, hdr_sz + off, 0) */
    g_esp = raw_va - 16u;
    wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
    wr32(gptr(g_esp + 4u), file_va);
    wr32(gptr(g_esp + 8u), (uint32_t)rdu16(file + 0x10) + off);
    wr32(gptr(g_esp + 12u), 0u);
    g_ecx = self_va;
    sub_004222B0();

    /* Read compressed block via sub_00422470(file, raw_va, comp_sz) */
    g_esp = raw_va - 16u;
    wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
    wr32(gptr(g_esp + 4u), file_va);
    wr32(gptr(g_esp + 8u), raw_va);
    wr32(gptr(g_esp + 12u), comp_sz);
    g_ecx = self_va;
    sub_00422470();
    uint32_t nread = g_eax;

    uint8_t *raw = gptr(raw_va);
    uint8_t *dst = gptr(dst_va);
    uint32_t blk_crc = rd32(file + 0x124 + (uint32_t)blk * 4u);
    int is_hicomp  = (memcmp(file + 0x18, gptr(0x00514978u), 7) == 0);
    int is_notcomp = !is_hicomp && (memcmp(file + 0x18, gptr(0x00514970u), 7) == 0);
    int32_t last_blk = (int32_t)rdu16(file + 0x12) - 1;
    uint32_t out_sz = (blk == last_blk) ? (rd32(gptr(self_va + 4u)) - ((uint32_t)blk << 15)) : 0x8000u;

    uint32_t ret = 0u;
    rofs_xor_00422A10_core(raw, blk_crc, 0, (int32_t)nread);
    uint32_t crc = crc32_00423420_core(0xFFFFFFFFu, raw, (int32_t)nread);
    if (crc == 0u) crc = 1u;
    if (crc == blk_crc) {
        if (is_hicomp) {
            if (out_sz <= 0x8000u) {
                rofs_lzss_004232A0_core(dst, raw, out_sz);
                ret = out_sz;
            }
        } else if (is_notcomp) {
            memcpy(dst, raw, out_sz);
            ret = out_sz;
        }
    }

    g_esp = saved_esp;
    return ret;
}

void __wrap_sub_004227C0(void) {
    const uint8_t *sp = gptr(g_esp);
    uint32_t file_va = rd32(sp + 4);
    uint32_t dst_va  = rd32(sp + 8);
    int32_t  blk     = rds32(sp + 12);
    g_eax = rofs_read_block_004227C0_core(g_ecx, file_va, dst_va, blk);
    g_esp += 16u;
}

void __wrap_sub_00422310(void) {
    uint32_t self_va = g_ecx;
    const uint8_t *sp = gptr(g_esp);
    uint32_t file_va = rd32(sp + 4);
    uint32_t dst_va  = rd32(sp + 8);
    uint32_t len     = rd32(sp + 12);

    uint32_t saved_esp = g_esp;
    uint32_t tmp_va = saved_esp - 0x8000u;

    g_esp = tmp_va - 8u;
    wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
    wr32(gptr(g_esp + 4u), file_va);
    g_ecx = self_va;
    sub_00422940();
    int32_t start_blk = (int32_t)g_eax;

    g_esp = tmp_va - 12u;
    wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
    wr32(gptr(g_esp + 4u), file_va);
    wr32(gptr(g_esp + 8u), len);
    g_ecx = self_va;
    sub_004229A0();
    int32_t end_blk = (int32_t)g_eax;

    int32_t file_pos = rds32(gptr(file_va + 0x120u));
    uint32_t done = 0u;

    for (int32_t blk = start_blk; blk < end_blk; blk++) {
        uint32_t cache_va = rd32(gptr(self_va + 0x0Cu));

        g_esp = tmp_va - 12u;
        wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
        wr32(gptr(g_esp + 4u), file_va + 0x20u);
        wrs32(gptr(g_esp + 8u), blk);
        g_ecx = cache_va;
        sub_004215A0();
        int32_t cidx = (int32_t)g_eax;

        if (cidx == -1) {
            g_esp = tmp_va;
            uint32_t ok = rofs_read_block_004227C0_core(self_va, file_va, tmp_va, blk);
            if (ok == 0u) {
                g_esp = saved_esp + 16u;
                g_eax = 0u;
                return;
            }
            cache_va = rd32(gptr(self_va + 0x0Cu));
            g_esp = tmp_va - 8u;
            wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
            wr32(gptr(g_esp + 4u), tmp_va);
            g_ecx = cache_va;
            sub_00421480();
            uint32_t cslot = g_eax;

            g_esp = tmp_va - 16u;
            wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
            wr32(gptr(g_esp + 4u), file_va + 0x20u);
            wrs32(gptr(g_esp + 8u), blk);
            wr32(gptr(g_esp + 12u), cslot);
            g_ecx = rd32(gptr(self_va + 0x0Cu));
            sub_00421610();
        } else {
            g_esp = tmp_va - 12u;
            wr32(gptr(g_esp + 0u), RECOMP_RETADDR);
            wrs32(gptr(g_esp + 4u), cidx);
            wr32(gptr(g_esp + 8u), tmp_va);
            g_ecx = rd32(gptr(self_va + 0x0Cu));
            sub_00421530();
        }

        uint32_t src_off, copy_len;
        if (start_blk == end_blk - 1) {
            src_off = (uint32_t)(file_pos - (start_blk << 15));
            copy_len = len;
        } else if (blk == start_blk) {
            copy_len = (uint32_t)(((start_blk + 1) << 15) - file_pos);
            src_off = (uint32_t)(file_pos - (start_blk << 15));
        } else {
            copy_len = (blk == end_blk - 1) ? (len - done) : 0x8000u;
            src_off = 0u;
        }

        memcpy(gptr(dst_va + done), gptr(tmp_va + src_off), copy_len);
        done += copy_len;
    }

    g_esp = saved_esp + 16u;
    g_eax = done;
}

/* ---- Bio3 PC Frameskipper Disable (0x005071B0): cdecl, 1 arg ---- */
extern void __real_sub_005071B0(void);
void __wrap_sub_005071B0(void) {
    wr32(gptr(g_esp + 4u), 0u);
    __real_sub_005071B0();
}
