/* vita_fastops.c - Reusable ARMv7 Cortex-A9 runtime accelerators & --wrap override template.
 *
 * 1. VFP Exact 32-bit Integer Division (-Wl,--wrap=__aeabi_uidiv,...):
 *    Cortex-A9 lacks hardware SDIV/UDIV (~367 ns libgcc software loop vs ~115 ns VFP double div).
 *    Compiled with no-fast-math so IEEE-754 double (53-bit mantissa) is exact for all 32-bit ints.
 *
 * 2. Small-Copy Fastmem Helpers:
 *    Inline unaligned/aligned fast copies for lifted CRT memcpy/memset wrappers (reduces call
 *    overhead on 8..64-byte struct copies common in Win9x engines).
 *
 * 3. Native Hotspot Override Pattern (-Wl,--wrap=sub_XXXXXXXX):
 *    See AGENT_PORTING_SPEC.md Section 4 for Ghidra MCP -> __wrap_sub_* replacement rules.
 *    CRITICAL: GCC --wrap only intercepts CROSS-TU calls. If a hotspot is called intra-TU,
 *    wrap its cross-TU caller instead.
 */
#pragma GCC optimize("O2,no-fast-math")
#include <stdint.h>
#include <string.h>

/* ---- 1. Exact VFP 32-bit integer division ---- */
unsigned __real___aeabi_uidiv(unsigned a, unsigned b);
int      __real___aeabi_idiv(int a, int b);
uint64_t __real___aeabi_uidivmod(unsigned a, unsigned b);
uint64_t __real___aeabi_idivmod(int a, int b);

static inline uint32_t fast_udiv(uint32_t a, uint32_t b) {
    uint32_t q = (uint32_t)((double)a / (double)b);
    if ((uint64_t)q * b > a) q--;
    return q;
}

static inline int32_t fast_sdiv(int32_t a, int32_t b) {
    int32_t q = (int32_t)((double)a / (double)b);
    const int64_t p = (int64_t)q * b;
    if (a >= 0 ? p > a : p < a)
        q += (a >= 0) == (b > 0) ? -1 : 1;
    return q;
}

unsigned __wrap___aeabi_uidiv(unsigned a, unsigned b) {
    if (!b) return __real___aeabi_uidiv(a, b);
    return fast_udiv(a, b);
}

int __wrap___aeabi_idiv(int a, int b) {
    if (!b || b == -1) return __real___aeabi_idiv(a, b);
    return fast_sdiv(a, b);
}

uint64_t __wrap___aeabi_uidivmod(unsigned a, unsigned b) {
    if (!b) return __real___aeabi_uidivmod(a, b);
    const uint32_t q = fast_udiv(a, b);
    return (uint64_t)q | ((uint64_t)(a - q * b) << 32);
}

uint64_t __wrap___aeabi_idivmod(int a, int b) {
    if (!b || b == -1) return __real___aeabi_idivmod(a, b);
    const int32_t q = fast_sdiv(a, b);
    return (uint64_t)(uint32_t)q | ((uint64_t)(uint32_t)(a - q * b) << 32);
}

/* ---- 2. Small-copy fastmem helpers for CRT memcpy/memset wrappers ---- */
void vita_fast_memcpy(void *dst, const void *src, uint32_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if (n <= 32u) {
        while (n >= 4u) {
            uint32_t v;
            memcpy(&v, s, 4u);
            memcpy(d, &v, 4u);
            d += 4; s += 4; n -= 4;
        }
        while (n--) *d++ = *s++;
        return;
    }
    memcpy(d, s, n);
}

void vita_fast_memset(void *dst, uint8_t val, uint32_t n) {
    uint8_t *d = (uint8_t *)dst;
    if (n <= 32u) {
        uint32_t v4 = (uint32_t)val * 0x01010101u;
        while (n >= 4u) {
            memcpy(d, &v4, 4u);
            d += 4; n -= 4;
        }
        while (n--) *d++ = val;
        return;
    }
    memset(d, val, n);
}

/* ---- 3. Template for game-specific __wrap_sub_XXXXXXXX CRT/hotspot overrides ----
 *
 * Example (cdecl guest memcpy at 0x004F0520):
 *
 * #include "recomp_types.h"
 * void __wrap_sub_004F0520(void) {
 *     uint32_t dst = MEM32(g_esp + 4);
 *     uint32_t src = MEM32(g_esp + 8);
 *     uint32_t len = MEM32(g_esp + 12);
 *     if (len) vita_fast_memcpy(g_mem_base + dst, g_mem_base + src, len);
 *     g_eax = dst;
 *     g_esp += 4; // pop return address (cdecl)
 * }
 *
 * Link with: -Wl,--wrap=sub_004F0520
 */
