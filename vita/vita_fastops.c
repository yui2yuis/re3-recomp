/* vita_fastops.c - Exact 32-bit VFP integer division for PS Vita Cortex-A9.
 *
 * Adapted from Sega_Rally_2_PC_Recomp platform/vita/speed/fastdiv.c:
 * Cortex-A9 has no hardware integer divider (~367 ns in libgcc vs ~115 ns via VFP).
 * Linked with -Wl,--wrap=__aeabi_uidiv,... so all lifted and runtime code benefits.
 */
#pragma GCC optimize("O2,no-fast-math")
#include <stdint.h>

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
