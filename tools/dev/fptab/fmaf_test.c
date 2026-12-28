/* runtime.h rt_fmaf (the script modules' way, no library) against the processor's vfmadd: clang -O1 -mfma -I ../../../runtime fmaf_test.c */
#include <stdio.h>
#include <stdlib.h>
#include "runtime.h"
uint8_t *r1_m1, *r1_m2; uint64_t r1_lo1, r1_n1, r1_n2;
static uint64_t rs = 88172645463325252ull;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }
static float bf(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static uint32_t fb(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
/* (x the destination: with two NaNs y's comes out, as from Windows' library with FMA3: what the 735 instructions' table gives) */
static uint32_t hw(float x, float y, float z) { __asm__("vfmadd213ss %2, %1, %0" : "+x"(x) : "x"(y), "x"(z)); return fb(x); }
int main(int argc, char **argv) {
    static const uint32_t sp[16] = { 0, 0x80000000u, 1, 0x80000001u, 0x007fffffu, 0x00800000u, 0x7f7fffffu, 0xff7fffffu, 0x7f800000u, 0xff800000u, 0x7fc00001u, 0xff812345u, 0x3f800000u, 0xbf800000u, 0x3effffffu, 0x34000000u };
    long long n = argc > 1 ? atoll(argv[1]) : 100000000, bad = 0, nan = 0, slow = 0, zero = 0, sub = 0;
    if (argc > 2) rs ^= strtoull(argv[2], 0, 0) * 0x9e3779b97f4a7c15ull;
    for (long long i = 0; i < n; i++) {
        uint32_t a, b, c; int k = i & 7;
        if (k == 0) { a = (uint32_t)rnd(); b = (uint32_t)rnd(); c = (uint32_t)rnd(); }
        else if (k == 1) { a = sp[rnd() & 15]; b = rnd() & 1 ? sp[rnd() & 15] : (uint32_t)rnd(); c = sp[rnd() & 15]; }
        else {                                          /* the sum near 0, near a halfway point, or among the smallest numbers */
            int ex = k < 4 ? 0x60 + (int)(rnd() % 64) : 1 + (int)(rnd() % 0x50), ey = k < 4 ? 0x60 + (int)(rnd() % 64) : 0x7f - ex / 2 - (int)(rnd() % 0x40);
            uint32_t few = k == 5 || k == 7 ? 0xfff00000u : ~0u;      /* short factors: exact halfway points */
            if (ey < 0) ey = 0;
            a = (uint32_t)rnd() & 0x807fffffu & few | (uint32_t)ex << 23; b = (uint32_t)rnd() & 0x807fffffu & (k == 7 ? 0xffff0000u : ~0u) | (uint32_t)ey << 23;
            c = fb(bf(a) * bf(b)) + (uint32_t)(rnd() % 5) - 2;
            if (rnd() & 1) c ^= 0x80000000u;
            if (rnd() & 1) { uint32_t d = (uint32_t)(rnd() % 28) << 23; c = (c & 0x7fffffffu) > d ? c - d : c & 0x80000007u; }
        }
        float x = bf(a), y = bf(b), z = bf(c);
        uint32_t want = hw(x, y, z), got = fb(rt_fmaf(x, y, z)), got2 = fb(rt_fmaf_slow(x, y, z));
        zero += !(want << 1); sub += (want & 0x7f800000u) == 0 && want << 1;
        if ((got != want || got2 != want) && (want & 0x7fffffffu) > 0x7f800000u && got == got2 && (got & 0x7fffffffu) > 0x7f800000u) nan++;
        if ((got != want || got2 != want) && bad++ < 10) printf("%08x * %08x + %08x: %08x, slow way %08x, processor %08x\n", a, b, c, got, got2, want);
    }
    printf("%lld sums, %lld zeros, %lld subnormal: %lld differ, %lld of them only in which NaN\n", n, zero, sub, bad, nan);
    return bad != 0;
}
