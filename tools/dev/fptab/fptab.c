/* fptab: every floating point and vector instruction of the game, one at a time, on the same made-up inputs on every system.
 * Each instruction is a function of its own (one that reads the flags has a compare of x2 and x1 before it, one that sets them puts them
 * in x0 after it: at a return they need not be in the context), made by whatever makes the game's code there: our compiler or
 * clang. The inputs are the same everywhere: all triples of 20 special values (zeros, infinities, NaNs of both signs, subnormals) as
 * floats and as doubles, then sums next to a halfway point, halves, integers, any bits. Kept: a hash for every 64 inputs.
 *   fptab run <out>                 the hashes
 *   fptab cmp <out> <expected> <differences>      and compared; for each instruction that differs, up to 24 of the
 *                                                groups of 64 inputs that do, spread over them (a few MB in all, not 500)
 *   ... oldcpu (Windows)            as on a processor without FMA3 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "runtime.h"

extern const uint32_t tab_word[];
extern void (*const tab_fn[])(Ctx *);
extern const int tab_n;
extern const char tab_name[];

/* what the game's library has and the helpers use */
uint8_t *r1_m1, *r1_m2; uint64_t r1_lo1, r1_n1, r1_n2;
__declspec(dllexport) int r1_mcmp, r1_fmazero = 1, r1_fastneon;
__declspec(dllexport) int rt_cpu_fma, rt_cpu_ssse3;
__declspec(dllexport) uint8_t rt_rsqrte_tab[384], rt_recpe_tab[256];
static void no(const char *what) { printf("fptab: %s was called\n", what); fflush(stdout); exit(9); }
void guest_trap(const char *what, uint64_t a) { printf("fptab: trap %s at %llx\n", what, (unsigned long long)a); exit(9); }
void guest_unimpl(uint64_t pc, uint32_t w, const char *what) { printf("fptab: %08x is not known: %s\n", w, what); exit(9); }
void guest_svc(Ctx *c, uint32_t n) { no("guest_svc"); }
#undef call_indirect
void call_indirect(Ctx *c, uint64_t a) { no("call_indirect"); }
void host_import(Ctx *c, int s) { no("host_import"); }
void stx_diag(Ctx *c, uint64_t a, uint64_t e, uint64_t s, uint64_t v, int b) { no("stx_diag"); }

enum { STATES = 32768, BLOCK = 64, REGS = 9, KEEP = 24 };
typedef struct { V128 v[REGS]; uint64_t x[3], zero; } In;
typedef struct { uint64_t v[2], vd[2], x, other; } Out;     /* vd: the destination, when it is one of the sources; other: what changed in the other registers */
static In in_[STATES];

static uint64_t rs;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }
static const uint32_t s32[20] = { 0, 0x80000000u, 0x7f800000u, 0xff800000u, 0x7fc00000u, 0xffc00000u, 0x7f800001u, 0xffa54321u, 0x7fd12345u, 0xffeabcdeu,
    0x3f800000u, 0xbf800000u, 0x00000001u, 0x807fffffu, 0x00800000u, 0x7f7fffffu, 0xff7fffffu, 0x40000000u, 0x3fc00000u, 0xbf000000u };
static const uint64_t s64[20] = { 0, 0x8000000000000000ull, 0x7ff0000000000000ull, 0xfff0000000000000ull, 0x7ff8000000000000ull, 0xfff8000000000000ull,
    0x7ff0000000000001ull, 0xfff4321000054321ull, 0x7ffa234500001111ull, 0xfffd579b00002222ull, 0x3ff0000000000000ull, 0xbff0000000000000ull, 1,
    0x800fffffffffffffull, 0x0010000000000000ull, 0x7fefffffffffffffull, 0xffefffffffffffffull, 0x4000000000000000ull, 0x3ff8000000000000ull, 0xbfe0000000000000ull };
static const uint16_t s16[16] = { 0, 0x8000, 0x7c00, 0xfc00, 0x7e00, 0xfe00, 0x7c01, 0xfd23, 1, 0x83ff, 0x0400, 0x7bff, 0x3c00, 0xbc00, 0x3555, 0x4248 };
static const uint64_t sx[16] = { 0, 1, ~0ull, 0x7fffffffull, 0x80000000ull, 0xffffffffull, 0x7fffffffffffffffull, 0x8000000000000000ull, 0x7fffffbf, 0x7fffffc0,
    0x1000001, 0x3000001, 0x20000000000001ull, 0x60000000000003ull, 0x7ffffffffffffdffull, 0xfffffffffffffbffull };
static float bf(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static uint32_t fb(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static double bd(uint64_t u) { double f; memcpy(&f, &u, 8); return f; }
static uint64_t db(double f) { uint64_t u; memcpy(&u, &f, 8); return u; }

static void inputs(void) {
    rs = 0x9e3779b97f4a7c15ull;
    for (int s = 0; s < STATES; s++) {
        In *p = &in_[s];
        for (int r = 0; r < REGS; r++) { p->v[r].d[0] = rnd(); p->v[r].d[1] = rnd(); }
        p->x[0] = rnd(); p->x[1] = s & 1 ? sx[rnd() & 15] : rnd() >> (rnd() & 63); p->x[2] = s & 2 ? sx[rnd() & 15] : rnd(); if (s % 9 == 0) p->x[2] = p->x[1];
        if (s < 8000) {                                      /* every triple: v1, v6 and v0 = v7 (the addend); each lane another */
            for (int l = 0; l < 4; l++) { int t = (s + l * 2741) % 8000; p->v[1].w[l] = s32[t % 20]; p->v[6].w[l] = s32[t / 20 % 20]; p->v[0].w[l] = p->v[7].w[l] = s32[t / 400]; }
            for (int r = 2; r < 5; r++) for (int l = 0; l < 4; l++) p->v[r].w[l] = s32[rnd() % 20];
        } else if (s < 16000) {
            for (int l = 0; l < 2; l++) { int t = (s + l * 3821) % 8000; p->v[1].d[l] = s64[t % 20]; p->v[6].d[l] = s64[t / 20 % 20]; p->v[0].d[l] = p->v[7].d[l] = s64[t / 400]; }
        } else switch (s & 7) {
        case 0: case 1:                                      /* the sum next to 0 or to a halfway point */
            for (int l = 0; l < 4; l++) {
                uint32_t a = ((uint32_t)rnd() & 0x807fffffu) | (uint32_t)(0x60 + rnd() % 64) << 23, b = ((uint32_t)rnd() & 0x807fffffu) | (uint32_t)(0x60 + rnd() % 64) << 23;
                volatile float m = bf(a) * bf(b); uint32_t c = fb(m) + (uint32_t)(rnd() % 5) - 2;
                if (rnd() & 1) c ^= 0x80000000u;
                if (!(rnd() & 3)) c -= (uint32_t)(20 + rnd() % 8) << 23;
                p->v[1].w[l] = a; p->v[6].w[l] = b; p->v[0].w[l] = p->v[7].w[l] = c;
            }
            break;
        case 2:
            for (int l = 0; l < 2; l++) {
                uint64_t a = (rnd() & 0x800fffffffffffffull) | (uint64_t)(0x3c0 + rnd() % 128) << 52, b = (rnd() & 0x800fffffffffffffull) | (uint64_t)(0x3c0 + rnd() % 128) << 52;
                volatile double m = bd(a) * bd(b); uint64_t c = db(m) + rnd() % 5 - 2;
                if (rnd() & 1) c ^= 0x8000000000000000ull;
                p->v[1].d[l] = a; p->v[6].d[l] = b; p->v[0].d[l] = p->v[7].d[l] = c;
            }
            break;
        case 3: for (int r = 0; r < REGS; r++) for (int l = 0; l < 8; l++) if (rnd() & 3) p->v[r].h[l] = s16[rnd() & 15]; break;
        case 4:                                              /* near whole numbers and halves, the ends of the integers */
            for (int r = 0; r < REGS; r++) for (int l = 0; l < 4; l++) {
                float f = (float)((int)(rnd() % 4001) - 2000) * 0.25f; uint32_t u = fb(f) + (uint32_t)(rnd() % 3) - 1;
                if (!(rnd() & 7)) u = ((uint32_t)rnd() & 0x80000000u) | (0x4effffffu + (uint32_t)(rnd() % 3)) + ((uint32_t)(rnd() & 1) << 27);
                p->v[r].w[l] = u;
            }
            break;
        case 5:
            for (int r = 0; r < REGS; r++) for (int l = 0; l < 2; l++) {
                double f = (double)((int)(rnd() % 4001) - 2000) * 0.25; uint64_t u = db(f) + rnd() % 3 - 1;
                if (!(rnd() & 7)) u = (rnd() & 0x8000000000000000ull) | (0x41dfffffffbfffffull + rnd() % 3) + ((rnd() & 1) << 57);
                p->v[r].d[l] = u;
            }
            break;
        case 6:                                              /* floats of any size, among them subnormal results */
            for (int r = 0; r < REGS; r++) for (int l = 0; l < 4; l++) p->v[r].w[l] = ((uint32_t)rnd() & 0x807fffffu) | (uint32_t)(rnd() % 3 ? 0x20 + rnd() % 0xc0 : rnd() % 8) << 23;
            break;
        }                                                    /* 7: any bits */
    }
}

static void one(void (*fn)(Ctx *), int d, const In *p, Out *o) {
    static Ctx c;
    memcpy(c.v, p->v, sizeof p->v); memcpy(c.x, p->x, sizeof p->x);
    c.N = c.Z = c.C = c.V = 0; c.x[30] = 0;
    fn(&c);
    o->v[0] = c.v[0].d[0]; o->v[1] = c.v[0].d[1]; o->x = c.x[0];
    o->vd[0] = c.v[d].d[0]; o->vd[1] = c.v[d].d[1]; o->other = (c.x[1] ^ p->x[1]) + 3 * (c.x[2] ^ p->x[2]);     /* (umov x1, v1: x1 is its own) */
    for (int r = 1; r < REGS; r++) if (r != d && memcmp(&c.v[r], &p->v[r], 16)) o->other += 2;
}
static Out out_[STATES];
static void all(void (*fn)(Ctx *), int d) { for (int s = 0; s < STATES; s++) one(fn, d < REGS ? d : 0, &in_[s], &out_[s]); }
static uint64_t hash(const void *p, size_t n) { const uint8_t *b = p; uint64_t h = 0xcbf29ce484222325ull; while (n--) { h ^= *b++; h *= 0x100000001b3ull; } return h; }

int main(int argc, char **argv) {
    enum { B = STATES / BLOCK };
    int cmp = argc >= 5 && !strcmp(argv[1], "cmp"), old = argc > 2 && !strcmp(argv[argc - 1], "oldcpu");
    if (argc < 3) return 2;
    for (uint32_t a = 128; a < 512; a++) rt_rsqrte_tab[a - 128] = (uint8_t)recip_sqrt_estimate(a);
    for (uint32_t a = 256; a < 512; a++) rt_recpe_tab[a - 256] = (uint8_t)recip_estimate(a);
#if defined(__x86_64__) || defined(_M_X64)
    if (!old) {
        unsigned a = 1, b, c, d;
        __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d) : "c"(0));
        rt_cpu_fma = c >> 12 & 1; rt_cpu_ssse3 = c >> 9 & 1;
    }
#endif
#ifdef _WIN32
    { __declspec(dllimport) int __cdecl _set_FMA3_enable(int); if (old) _set_FMA3_enable(0); }
#endif
    inputs();
    uint64_t *h = malloc((size_t)tab_n * B * 8), *ref = NULL, ih = hash(in_, sizeof in_);
    uint64_t head[4] = { 0x3142415450460000ull, (uint64_t)tab_n, STATES, ih };
    printf("fptab: %s, %d instructions, %d inputs each (inputs %016llx), fma %d\n", tab_name, tab_n, STATES, (unsigned long long)ih, rt_cpu_fma);
    FILE *f, *df = NULL;
    if (cmp) {
        uint64_t rh[4]; f = fopen(argv[3], "rb");
        if (!f || fread(rh, 8, 4, f) != 4 || memcmp(rh, head, sizeof head)) { printf("fptab: %s is not of this table\n", argv[3]); return 3; }
        ref = malloc((size_t)tab_n * B * 8);
        if (fread(ref, 8, (size_t)tab_n * B, f) != (size_t)tab_n * B) return 3;
        fclose(f); df = fopen(argv[4], "wb");
    }
    int differ = 0;
    for (int i = 0; i < tab_n; i++) {
        all(tab_fn[i], tab_word[i] & 31);
        for (int b = 0; b < B; b++) h[(size_t)i * B + b] = hash(&out_[b * BLOCK], sizeof(Out) * BLOCK);
        if (cmp && memcmp(&h[(size_t)i * B], &ref[(size_t)i * B], B * 8)) {
            int n = 0; for (int b = 0; b < B; b++) n += h[(size_t)i * B + b] != ref[(size_t)i * B + b];
            if (++differ <= 60) printf("  %08x differs in %d of %d blocks\n", tab_word[i], n, B);
            uint32_t k[4] = { (uint32_t)i, tab_word[i], (uint32_t)(n < KEEP ? n : KEEP), (uint32_t)n }; fwrite(k, 4, 4, df);
            for (int b = 0, at = 0, put = 0; b < B; b++) if (h[(size_t)i * B + b] != ref[(size_t)i * B + b]) {
                if (at++ == (int)((int64_t)put * n / (int)k[2]) && put < (int)k[2]) { uint64_t g = (uint64_t)b; fwrite(&g, 8, 1, df); fwrite(&out_[b * BLOCK], sizeof(Out) * BLOCK, 1, df); put++; }
            }
        }
    }
    f = fopen(argv[2], "wb"); fwrite(head, 8, 4, f); fwrite(h, 8, (size_t)tab_n * B, f); fclose(f);
    if (df) fclose(df);
    if (cmp) printf("fptab: %s: %d of %d instructions differ from the expected\n", tab_name, differ, tab_n);
    return cmp && differ ? 1 : 0;
}
