/* The native side of occsweep.py: every function occ_opt.c compiled (g_<address>), run beside an interpreter of the same guest
 * code from the same states, in one process. The interpreter runs an instruction at a time: Arena's own C statement for it
 * (sweep_fn: recomp.py's text, runtime.h, compiled by clang with the game's flags), branches, calls and pc-relative words
 * here. Compared: every register, every byte written, what each callee and each trap is given, the flags where another
 * function goes on with them - and the MARKS of what was written: the game's table of 256-byte blocks (R1_GAMEDLL), a script
 * module's two page maps; a missing mark and one too many alike.
 * What is not run is known: for each instruction, whether a run that agreed to its end executed it, and its branch's ways.
 * Usage: occsweep <image> <base, hex> <folder> <first> <last> <states> <seed> <code file> <coverage out>
 * Memory: a page appears where a pointer goes, filled from its address alone; the image is copy-on-write. A callee is a stub
 * that mixes the registers. (After OpenSmash's tools/dev/occsweep.c, occtest_calls.c.) */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <malloc.h>
#include "runtime.h"
typedef uint8_t u8; typedef uint32_t u32; typedef uint64_t u64; typedef int64_t i64; typedef int32_t i32; typedef int8_t i8;
typedef void Guest(Ctx *c, u64 rp);
typedef void Stmt(Ctx *c, const u64 *p);
extern Stmt *const sweep_fn[];
extern const u64 sweep_abort;                  /* the module's stub of the C library's abort (0: none) */
extern Guest *const sweep_code[];              /* occ's functions, in the order of fns.bin (0: left to clang) */

/* what runtime.h's stores and the mark routines work with (the game's shim defines them there) */
uint8_t *r1_m1, *r1_m2;
uint64_t r1_lo1, r1_n1, r1_n2;
__declspec(dllexport) int rt_cpu_fma, rt_cpu_ssse3;             /* as game_shim.c sets them: the build's own vector code is the reference */
__declspec(dllexport) uint8_t rt_rsqrte_tab[384], rt_recpe_tab[256];
int r1_mcmp, r1_fmazero = 1, r1_sh = 12;       /* r1_sh: what one mark stands for: a page (the game: 256 bytes), or (fine rounds: OCCSWEEP_FINE) one byte */

#define HEAP_MASK 0x7FFF0ull
#define HEAPS 0x7E00000000ull
#define HEAP (HEAPS + ((u64)rich << 24))
#define HEAP_SIZE (HEAP_MASK + 0x10)
#define PAGE 4096ull
#define TRAP 0xE0000001u
#define TOO_MANY 0xE0000004u
#define HANG 0xE0000005u
#define TOO_LONG 0xE0000006u
typedef struct { u32 start, size, two; } Fn;
typedef struct { u32 fn, lp; } Pad;
typedef struct { u32 pc, first, n, pad_; } Tab;
typedef struct { u32 stmt, args; } Word;
static const Fn *fns; static const Pad *pads; static const Tab *tabs; static const u32 *targets; static const u32 *word_of, *word_eq, *code, *enter; static const Word *words;
static const u64 *args; static const u8 *entry, *todo; static u64 npads, ntabs, nenter, base, image_size;
static u8 *pristine_image;
static u64 calls, trace, budget, lastflags; static int rich, dump;

static u64 mix(u64 h) { h ^= h >> 31; h *= 0x7FB5D329728EA185ull; h ^= h >> 27; h *= 0x81DADEF4BC2DD44Dull; return h ^ h >> 33; }
static u64 pattern(u64 a) {                                    /* the 8-byte slot at a, before anything wrote it */
    u64 h = mix(a);
    if (rich && (h & 31) < 29) return HEAP + (h >> 8 & HEAP_MASK);
    switch (h & 15) {
    case 0: case 1: case 2: case 3: case 4: case 5: case 6: case 7: return HEAP + (h >> 8 & HEAP_MASK);
    case 8: case 9: return (h >> 8 & 15) | (h >> 16 & 15) << 32;
    case 10: case 11: { float f[2] = {(float)(i32)(h >> 8 & 255) / 16 - 8, (float)(i32)(h >> 16 & 255) / 16 - 8}; u64 v; memcpy(&v, f, 8); return v; }
    case 12: { double d = (double)(i32)(h >> 8 & 1023) / 8 - 64; u64 v; memcpy(&v, &d, 8); return v; }
    case 13: return h >> 8 & 1 ? h : h >> 9 & 1 ? 0x7FF8000000000321ull ^ (h >> 10 & 1) << 63 : 0x7FC000057FA00006ull ^ (h >> 10 & 1) << 31;
    default: return 0;
    }
}

/* ------------------------------------------------------------------ inputs that get further
   A run of the reference alone (`planning`) keeps, for each register, the place its value came from: a word of memory, a register
   at the start, one a callee gave back; through moves and additions. Where the run stops at an address that cannot be, or a compare
   never saw equal values, or a branch went one way only, that place is given another value (a `patch`) and the run is made again.
   The two that are compared then both start with the same patches: they are inputs like the others. */
enum { F_NONE, F_MEM, F_X, F_V, F_CALLX, F_CALLV };
typedef struct { u8 kind, size, sh; u64 a, add; } From;        /* value = (what is there << sh) + add; a: address, register, or call << 8 | register */
static From fx[32], fv[32]; static int planning;
static struct { u8 kind, size; u64 a, v; } patches[40]; static int npatches;
static struct { From f; u64 want; int n; } wish;
static u8 got[1 << 20];
static u64 usable(u64 v) { return (v >= HEAPS && v < HEAPS + 0x3000000) || (v >= base && v < base + image_size); }
static void put(void *at, u64 v, int size) { memcpy(at, &v, size > 8 ? 8 : size); }
static void patch_call(Ctx *c) {
    for (int i = 0; i < npatches; i++) if (patches[i].kind >= F_CALLX && patches[i].a >> 8 == calls) {
        if (patches[i].kind == F_CALLX) c->x[patches[i].a & 31] = patches[i].v; else put(&c->v[patches[i].a & 31], patches[i].v, patches[i].size);
    }
}
static int give(From f, u64 want) {                            /* this place, so that the value becomes `want` */
    if (!f.kind || npatches == 40) return 0;
    u64 v = (want - f.add) >> f.sh;
    if ((v << f.sh) + f.add != want) return 0;
    if (f.size == 4 && v != (u32)v && v != (u64)(i64)(i32)v) return 0;
    if (f.size < 4 && v >> (8 * f.size) && ~v >> (8 * f.size)) return 0;
    int i = 0; while (i < npatches && (patches[i].kind != f.kind || patches[i].a != f.a)) i++;
    if (i < npatches && patches[i].v == v) return 0;
    if (i == npatches) npatches++;
    patches[i].kind = f.kind; patches[i].size = f.size; patches[i].a = f.a; patches[i].v = v; return 1;
}
static i64 sxt(u64 v, int bits) { return (i64)(v << (64 - bits)) >> (64 - bits); }
static u64 indexed(u32 w, const Ctx *c) { u64 m = (w >> 16 & 31) == 31 ? 0 : c->x[w >> 16 & 31]; int o = w >> 13 & 7; return o == 2 ? (u32)m : o == 6 ? (u64)(i64)(i32)m : m; }
/* The address a load or store goes to, and how many bytes a register gets there; 0: another instruction. */
static int access_of(u32 w, const Ctx *c, u64 *a, int *isload) {
    int v = w >> 26 & 1, opc = w >> 22 & 3, sc = v && opc & 2 ? 4 : w >> 30; u64 b = c->x[w >> 5 & 31];
    if ((w & 0x3A000000) == 0x28000000) {
        int z = v ? 4 << (w >> 30) : w >> 31 ? 8 : 4;
        *a = b + ((w >> 23 & 3) == 1 ? 0 : (u64)(sxt(w >> 15 & 127, 7) * z)); *isload = w >> 22 & 1; return z;
    }
    if ((w & 0x3A000000) != 0x38000000) return 0;
    *isload = v ? opc & 1 : opc != 0;
    if (w >> 24 & 1) *a = b + ((u64)(w >> 10 & 0xFFF) << sc);
    else if (!(w >> 21 & 1)) *a = b + ((w >> 10 & 3) == 1 ? 0 : (u64)sxt(w >> 12 & 0x1FF, 9));
    else if ((w >> 10 & 3) == 2) *a = b + (indexed(w, c) << (w >> 12 & 1 ? sc : 0));
    else return 0;
    return 1 << sc;
}
static int compares(u32 w) {                                   /* an instruction that sets the flags from a difference, a sum or an `and` */
    return (w & 0x3F000000) == 0x31000000 || (w & 0x3F000000) == 0x2B000000 || (w & 0x7F800000) == 0x72000000 || (w & 0x7F000000) == 0x6A000000
        || (w & 0x3FE00410) == 0x3A400000 || (w & 0xFF20FC07) == 0x1E202000 || (w & 0xFF200C00) == 0x1E200400;
}
/* Arithmetic on floats: how many registers it reads (rn, rm), 0: another instruction. What x86 and Arm do with a NaN operand is not the
   same: of each such instruction a run with x86's own NaN (0xFFC00000, 0xFFF8...) among its operands is wanted, and one with a signalling one. */
static int floats(u32 w) {
    if ((w & 0xFF200C00) == 0x1E200800 || (w & 0xFF000000) == 0x1F000000) return 2;                              /* scalar, two and three operands */
    if ((w & 0xFF3E7C00) == 0x1E204000 || (w & 0xFF3E7C00) == 0x1E224000) return 1;                              /* fmov, fabs, fneg, fsqrt, fcvt */
    if ((w & 0x9F20C400) == 0x0E20C400 || (w & 0xDF20C400) == 0x5E20C400) return 2;                              /* vectors of a kind */
    if ((w & 0x8F803400) == 0x0F801000) return 2;                                                                /* by element */
    if ((w & 0x8F3E0C00) == 0x0E200800 && (w >> 15 & 3) != 0) return 1;                                          /* one operand */
    return 0;
}
static int nan_in(const V128 *v, int dbl, int quiet) {
    for (int i = 0; i < (dbl ? 2 : 4); i++) {
        if (dbl ? quiet ? v->d[i] == 0xFFF8000000000000ull : (v->d[i] & 0x7FF8000000000000ull) == 0x7FF0000000000000ull && v->d[i] << 12
                : quiet ? v->w[i] == 0xFFC00000u : (v->w[i] & 0x7FC00000u) == 0x7F800000u && v->w[i] << 9) return 1;
    }
    return 0;
}
static int nans(u32 w, const Ctx *c) {                         /* TOOK: x86's own among the operands, PASSED: a signalling one */
    int n = floats(w), dbl = w >> 22 & 1, r = 0; if (!n) return 0;
    const V128 *a = &c->v[w >> 5 & 31], *b = &c->v[w >> 16 & 31];
    if (nan_in(a, dbl, 1) || (n > 1 && nan_in(b, dbl, 1))) r |= 2;
    if (nan_in(a, dbl, 0) || (n > 1 && nan_in(b, dbl, 0))) r |= 4;
    return r;
}
static void wanted(From f, u64 v) { if (f.kind && mix(++wish.n * 77 + calls + v) % (u64)wish.n == 0) wish.f = f, wish.want = v; }   /* (one of all the wishes of a run) */
static void note(u32 w, const Ctx *b, const Ctx *c) {          /* after w: where the registers it wrote come from */
    int rd = w & 31, rn = w >> 5 & 31, rm = w >> 16 & 31, z, isload = 0; u64 a; From n = {0}, n2 = {0}; int isv = 0, two = -1;
    if ((z = access_of(w, b, &a, &isload)) != 0) {
        if (rn != 31 && c->x[rn] != b->x[rn]) fx[rn].add += c->x[rn] - b->x[rn];
        if (!isload) return;
        isv = w >> 26 & 1; n.kind = n2.kind = F_MEM; n.size = n2.size = (u8)z; n.a = a; n2.a = a + (u64)z;
        if ((w & 0x3A000000) == 0x28000000) two = w >> 10 & 31;
        if (isv) { fv[rd] = n; if (two >= 0) fv[two] = n2; } else { fx[rd] = n; if (two >= 0) fx[two] = n2; }
        fx[31].kind = 0; return;
    }
    if ((w & 0x7FE0FFE0) == 0x2A0003E0) n = fx[rm];
    else if ((w & 0x1F000000) == 0x11000000 || (w & 0x5F200000) == 0x4B000000) { if (rn != 31) n = fx[rn], n.add += c->x[rd] - b->x[rn]; }
    else if ((w & 0x5F000000) == 0x0B000000) {
        int ext = w >> 21 & 1, sh = ext ? w >> 10 & 7 : w >> 10 & 63; u64 vn = rn == 31 ? 0 : b->x[rn];
        if (rm != 31 && fx[rm].kind && (usable(vn) || rn == 31 || !fx[rn].kind) && (ext || !(w >> 22 & 3)) && !fx[rm].add) n = fx[rm], n.sh = (u8)(n.sh + sh), n.add = vn;
        else if (rn != 31) n = fx[rn], n.add += c->x[rd] - vn;
    }
    else if ((w & 0xFFBFFC00) == 0x1E204000) { fv[rd] = fv[rn]; return; }
    else if ((w & 0xFFFFFC00) == 0x1E270000 || (w & 0xFFFFFC00) == 0x9E670000) { fv[rd] = rn == 31 ? n : fx[rn]; return; }
    else if ((w & 0xFFFFFC00) == 0x1E260000 || (w & 0xFFFFFC00) == 0x9E660000) n = fv[rn];
    else if ((w >> 25 & 7) == 7) { fv[rd].kind = 0; for (int i = 0; i < 31; i++) if (c->x[i] != b->x[i]) fx[i].kind = 0; return; }
    else { for (int i = 0; i < 31; i++) if (c->x[i] != b->x[i]) fx[i].kind = 0; }
    if (rd != 31) fx[rd] = n;
}
static void wishes(u32 w, const Ctx *c, u32 i) {               /* before w: what would show the way, or the equal values, not seen yet */
    int rn = w >> 5 & 31, rm = w >> 16 & 31, rt = w & 31, seen = got[i] | got[i] >> 4;
    if ((w >> 25 & 63) == 0x1A && rt != 31) { if ((seen & 6) != 6) { u64 v = w >> 31 ? c->x[rt] : (u32)c->x[rt]; wanted(fx[rt], v ? 0 : 1); } return; }
    if ((w >> 25 & 63) == 0x1B && rt != 31) { if ((seen & 6) != 6) wanted(fx[rt], c->x[rt] ^ 1ull << (w >> 31 << 5 | (w >> 19 & 31))); return; }
    if (floats(w) && (seen & 6) != 6) {
        static const u64 v[2][2] = {{0xFFC00000FFC00000ull, 0xFFF8000000000000ull}, {0x7FA000017FA00001ull, 0x7FF4000000000001ull}};
        From f = fv[floats(w) > 1 && mix(calls * 77 + i + wish.n) & 1 ? rm : rn]; u64 x = v[seen >> 1 & 1][w >> 22 & 1];
        if (f.kind) wanted(f, f.size == 4 ? (u32)x : x);
        return;
    }
    if (!compares(w) || seen & 8) return;
    u64 cut = w >> 31 ? ~0ull : 0xFFFFFFFFull;
    if ((w & 0x3F000000) == 0x31000000) { u64 m = (u64)(w >> 10 & 0xFFF) << (w >> 22 & 1 ? 12 : 0); if (rn != 31) wanted(fx[rn], (w >> 30 & 1 ? m : 0 - m) & cut); }
    else if ((w & 0x3FE00410) == 0x3A400000) { u64 m = w >> 11 & 1 ? (u64)rm : rm == 31 ? 0 : c->x[rm]; if (rn != 31) wanted(fx[rn], (w >> 30 & 1 ? m : 0 - m) & cut); }
    else if ((w & 0x7F800000) == 0x72000000 || (w & 0x7F000000) == 0x6A000000) { if (rn != 31) wanted(fx[rn], 0); }
    else if ((w & 0x3F000000) == 0x2B000000) {
        int s = w >> 10 & 63; u64 vn = rn == 31 ? 0 : c->x[rn], vm = rm == 31 ? 0 : c->x[rm];
        if (w >> 21 & 1) { int o = w >> 13 & 7; vm = (o == 2 ? (u32)vm : o == 6 ? (u64)(i64)(i32)vm : vm) << (w >> 10 & 7); s = 0; } else if (w >> 22 & 3) return; else vm <<= s & 63;
        if (rn != 31 && fx[rn].kind) wanted(fx[rn], (w >> 30 & 1 ? vm : 0 - vm) & cut); else if (rm != 31 && !s) wanted(fx[rm], (w >> 30 & 1 ? vn : 0 - vn) & cut);
    } else if ((w & 0xFF20FC07) == 0x1E202000 || (w & 0xFF200C00) == 0x1E200400) {
        int zero = (w & 0xFF20FC07) == 0x1E202000 && w >> 3 & 1; u64 m = zero ? 0 : c->v[rm].d[0], q = c->v[rn].d[0]; if (!(w >> 22 & 1)) m = (u32)m, q = (u32)q;
        if (fv[rn].kind) wanted(fv[rn], m); else if (!zero) wanted(fv[rm], q);
    }
}
/* ------------------------------------------------------------------ what the code calls */
void guest_trap(const char *what, u64 addr) { (void)what; trace = mix(trace ^ addr ^ 0x99); if (dump) printf("guest_trap %s %llx\n", what, (unsigned long long)addr); RaiseException(TRAP, 0, 0, NULL); abort(); }
void guest_unimpl(u64 pc, u32 w, const char *what) { (void)what; trace = mix(trace ^ pc ^ (u64)w << 32); if (dump) printf("guest_unimpl %llx %08x\n", (unsigned long long)pc, w); RaiseException(TRAP, 0, 0, NULL); abort(); }
void stx_diag(Ctx *c, u64 a, u64 e, u64 s, u64 v, int b) { (void)c; trace = mix(trace ^ a ^ e * 3 ^ s * 5 ^ v * 7 ^ (u64)(i64)b << 50); }
/* Every callee sees every register and may change any: the unwinder reads them all, a script's outlined helpers too. */
static int aborted;                                            /* the run came back from abort(), which the game never does */
static int ruin;                                               /* a callee changes registers it should keep: half of the states */
void occt_stub(Ctx *c, u64 addr) {
    if (dump) {
        printf("call %llu to %llx sp %llx nzcv %u%u%u%u\n", (unsigned long long)calls, (unsigned long long)addr, (unsigned long long)c->x[31], c->N, c->Z, c->C, c->V);
        for (int i = 0; i < 31; i++) printf(" x%d %llx", i, (unsigned long long)c->x[i]);
        for (int i = 0; i < 32; i++) printf(" v%d %llx:%llx", i, (unsigned long long)c->v[i].d[1], (unsigned long long)c->v[i].d[0]);
        printf("\n");
    }
    if (addr == sweep_abort) aborted = 1;
    u64 h = mix(addr ^ calls << 48 ^ c->fn);
    for (int i = 0; i < 32; i++) h = mix(h ^ c->x[i]);
    for (int i = 0; i < 32; i++) h = mix(h ^ c->v[i].d[0] ^ c->v[i].d[1] * 3);
    h = mix(h ^ c->tpidr ^ c->ex_addr * 3 ^ c->ex_val * 5 ^ c->ex_val2 * 7);
    lastflags = c->N | c->Z << 8 | c->C << 16 | (u64)c->V << 24;
    calls++; trace = mix(trace ^ h);
    if (calls > budget) RaiseException(TOO_MANY, 0, 0, NULL);
    for (int i = 0; i < 18; i++) c->x[i] = pattern(h + 8 * (u64)i);
    for (int i = 0; i < 10; i++) if (ruin && !(mix(h + (u64)i) & 3)) c->x[19 + i] = pattern(h + 2400 + 8 * (u64)i);
    for (int i = 0; i < 8; i++) { c->v[i].d[0] = pattern(h + 800 + 8 * (u64)i); c->v[i].d[1] = pattern(h + 1600 + 8 * (u64)i); }
    if (ruin && !(h >> 9 & 7)) c->v[8 + (h >> 12 & 23)].d[0] = pattern(h + 3000);
    c->N = h >> 20 & 1; c->Z = h >> 21 & 1; c->C = h >> 22 & 1; c->V = h >> 23 & 1;
    if (npatches) patch_call(c);
    if (planning) for (int i = 0; i < 31; i++) {
        From f = {F_CALLX, 8, 0, calls << 8 | (u64)i, 0};
        if (i < 18 || ruin) fx[i] = f;
        if (i < 8) f.kind = F_CALLV, fv[i] = f;
    }
}
void call_indirect(Ctx *c, u64 addr) { occt_stub(c, addr ^ 0x5555); }
void rt_ic_miss(Ctx *c, u64 addr, u64 *slot) { if (*slot) abort(); occt_stub(c, addr ^ 0x5555); }

/* ------------------------------------------------------------------ the reference */
static u32 here;                                               /* the instruction the reference is at */
static u32 from; static int tailed, padded;                            /* where this run starts; it ended in another function */
enum { RAN = 1, TOOK = 2, PASSED = 4, EQUAL = 8 };        /* EQUAL: a compare that left Z set */
static Fn cur; static u8 now[1 << 20]; static u64 steps;
/* An address that is none of its jump table's: with the compare before it turned round, a start after it, a table's address
   that a callee left in ruins (occt_stub, unless this run's keep x19..x28 as real ones do), or after an abort() that the stub came
   back from (the table may stand right behind it), the code traps (guest_trap) where the C calls it. In the game's own code, from the start, the two must be alike. */
static int beside_table(u32 pc, u64 v) {
    u64 lo = 0, hi = ntabs;
    while (lo < hi) { u64 m = (lo + hi) / 2; if (tabs[m].pc < pc) lo = m + 1; else hi = m; }
    if (lo == ntabs || tabs[lo].pc != pc || (from == cur.start && !aborted && (!calls || !ruin) && !memcmp(code + cur.start / 4, (const void *)(base + cur.start), cur.size))) return 0;
    for (u32 k = 0; k < tabs[lo].n; k++) if (base + targets[tabs[lo].first + k] == v) return 0;
    return 1;
}
#define R(n) ((n) == 31 ? 0 : c->x[n])
static void interpret(Ctx *c, u64 rp) {
    u32 pc = from, end = cur.start + cur.size; steps = 0; tailed = 0;
    c->fn = base + cur.start;
    if (rp && cur.two) {
        const Pad *p = pads, *end_ = pads + npads; pc = (u32)(rp - base);
        while (p < end_ && !(p->fn == cur.start && p->lp == pc)) p++;
        if (p == end_ && padded) guest_trap("", rp);
        if (p == end_) pc = from;
    }
    for (;;) {
        if (pc >= end) { tailed = 1; occt_stub(c, base + end); return; }
        if (++steps > 60000) RaiseException(TOO_LONG, 0, 0, NULL);
        here = pc;
        u32 w = code[pc >> 2]; u8 *mark = &now[(pc - cur.start) >> 2]; *mark |= RAN;
        if (w == 0xD503201F) { pc += 4; continue; }
        int rn = w >> 5 & 31, rt = w & 31, take = -1; i64 to = 0;
        if (planning) wishes(w, c, (pc - cur.start) >> 2);
        if ((w >> 26 & 31) == 5) {
            to = (i64)pc + (sxt(w & 0x3FFFFFF, 26) << 2);
            if (w >> 31) { c->x[30] = base + pc + 4; occt_stub(c, base + (u64)to); pc += 4; continue; }
            take = 2;
        } else if ((w >> 25 & 63) == 0x1A) { to = (i64)pc + (sxt(w >> 5 & 0x7FFFF, 19) << 2); take = ((w >> 31 ? R(rt) : (u32)R(rt)) == 0) ^ (w >> 24 & 1); }
        else if ((w >> 25 & 63) == 0x1B) { to = (i64)pc + (sxt(w >> 5 & 0x3FFF, 14) << 2); take = !(R(rt) >> (w >> 31 << 5 | (w >> 19 & 31)) & 1) ^ (w >> 24 & 1); }
        else if (w >> 24 == 0x54) { to = (i64)pc + (sxt(w >> 5 & 0x7FFFF, 19) << 2); take = (w & 15) >= 14 ? 2 : cond(c, w & 15) != 0; }
        if (take >= 0) {
            *mark |= take ? TOOK : PASSED;
            if (!take) { pc += 4; continue; }
            if (to >= cur.start && to < end) { pc = (u32)to; continue; }
            tailed = 1; occt_stub(c, base + (u64)to); return;
        }
        if ((w & 0xFFFFFC1F) == 0xD63F0000) { u64 t = R(rn); c->x[30] = base + pc + 4; call_indirect(c, t); pc += 4; continue; }
        if ((w & 0xFFFFFC1F) == 0xD65F0000) return;
        if ((w & 0xFFFFFC1F) == 0xD61F0000) {                  /* { jt = x; goto L_dispatch; }: any instruction of the function */
            u64 v = R(rn);
            if (beside_table(pc, v)) guest_trap("", v);
            if (v >= base + cur.start && v < base + end && !(v & 3)) { pc = (u32)(v - base); continue; }
            tailed = 1; call_indirect(c, v); return;
        }
        if ((w & 0x1F000000) == 0x10000000) {                  /* adr, adrp */
            i64 imm = sxt((u64)(w >> 5 & 0x7FFFF) << 2 | (w >> 29 & 3), 21);
            if (rt != 31) c->x[rt] = w >> 31 ? ((base + pc) & ~0xFFFull) + (u64)(imm * 4096) : base + pc + (u64)imm, fx[rt].kind = 0;
            pc += 4; continue;
        }
        if ((w & 0x3B000000) == 0x18000000 && !(w >> 26 & 1 && w >> 30 == 3)) {   /* a literal */
            u64 a = base + pc + (u64)(sxt(w >> 5 & 0x7FFFF, 19) << 2); int size = w >> 30;
            if (w >> 26 & 1) c->v[rt] = rdv(a, 4 << size);
            else if (size != 3 && rt != 31) fx[rt].kind = 0, c->x[rt] = size == 0 ? rd32(a) : size == 1 ? rd64(a) : (u64)(i64)(i32)rd32(a);
            pc += 4; continue;
        }
        *mark |= (u8)nans(w, c);
        const Word *q = &words[(w == *(const u32 *)(pristine_image + pc) ? word_of : word_eq)[pc >> 2]];   /* (another word than the game's: its compare of equals) */
        if (q->stmt == ~0u) guest_unimpl(base + pc, w, "");
        if (q->stmt == ~1u) guest_trap("brk", base + pc);
        if (planning) { Ctx was = *c; sweep_fn[q->stmt](c, args + q->args); note(w, &was, c); }
        else sweep_fn[q->stmt](c, args + q->args);
        if (c->Z && compares(w)) *mark |= EQUAL;
        pc += 4;
    }
}

/* ------------------------------------------------------------------ memory */
static u8 *shadows[2]; static u64 fault_at;
#define shadow shadows[rich]
static u64 regions[512], extra[2048], pages[256]; static int nregions, nextra, npages;
/* An address that cannot be (bits 47-63 not all the same) is reported as ~0, but as 0 where rbp or rsp is the base: for a 0,
 * the address the instruction really made, from its bytes and the registers. */
static u64 address_made(const CONTEXT *x) {
    const u8 *p = (const u8 *)x->Rip; const u64 *g = (const u64 *)&x->Rax; int rex = 0;
    while (*p == 0x66 || *p == 0xF2 || *p == 0xF3 || *p == 0xF0) p++;
    if ((*p & 0xF0) == 0x40) rex = *p++;
    if (*p == 0x0F) { p++; if (*p == 0x38 || *p == 0x3A) p++; }
    p++;
    int mod = *p >> 6, rm = *p++ & 7; u64 a = 0; i32 d = 0;
    if (mod == 3 || (mod == 0 && rm == 5)) return 0;
    if (rm == 4) {
        int sib = *p++, i = (sib >> 3 & 7) | (rex & 2) << 2, b = (sib & 7) | (rex & 1) << 3;
        if (i != 4) a = g[i] << (sib >> 6);
        if (mod == 0 && (sib & 7) == 5) return 0;
        a += g[b];
    } else a = g[rm | (rex & 1) << 3];
    if (mod == 1) d = (i8)*p; else if (mod == 2) memcpy(&d, p, 4);
    return a + (u64)(i64)d;
}
static u8 *fine1, *fine2;                                      /* fine rounds: a map byte for every byte of the two windows */
#ifdef R1_GAMEDLL
/* The game's table (runtime.h R1_BT), in the fine rounds with a byte for every byte of an address's low 29 bits (occsweep.py `finer`):
   reserved whole, a page appears at the first mark in it and is in the list, so every mark a run left is found, wherever it is. */
static const u64 tab = R1_BT, tab_bytes = R1_BT_BYTES; static u64 tabbed[8192]; static u32 ntabbed;
static int tab_page(u64 p) { if (ntabbed == 8192 || !VirtualAlloc((void *)p, PAGE, MEM_COMMIT, PAGE_READWRITE)) return 0; tabbed[ntabbed++] = p; return 1; }
static u64 tab_marks(u64 *n) {
    u64 h = 0;
    for (u32 j = 0; j < ntabbed; j++) {
        u8 *m = (u8 *)tabbed[j]; u64 at = tabbed[j] - tab;
        for (u64 i = 0; i < PAGE; i += 64) {
            const u64 *v = (const u64 *)(m + i);
            if (!(v[0] | v[1] | v[2] | v[3] | v[4] | v[5] | v[6] | v[7])) continue;
            for (u64 k = i; k < i + 64; k++) if (m[k]) { h += mix(at + k) * m[k]; ++*n; if (dump) printf("marked %llx\n", (unsigned long long)((at + k) << r1_sh)); m[k] = 0; }
        }
    }
    if (ntabbed > 64) { for (u32 j = 0; j < ntabbed; j++) VirtualFree((void *)tabbed[j], PAGE, MEM_DECOMMIT); ntabbed = 0; }
    return h;
}
#endif
static LONG CALLBACK on_page(EXCEPTION_POINTERS *e) {
    EXCEPTION_RECORD *r = e->ExceptionRecord;
    if (r->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    u64 a = r->ExceptionInformation[1], p = a & ~(PAGE - 1), g = a & ~0xFFFFull;
    if (!a && r->ExceptionInformation[0] != 8) { u64 m = address_made(e->ContextRecord); if ((u64)((i64)(m << 16) >> 16) != m) a = ~0ull; }
    fault_at = a;
    if (r->ExceptionInformation[0] == 8 || a < 0x10000 || a >= 0x7FFFFFFE0000ull) return EXCEPTION_CONTINUE_SEARCH;
#ifdef R1_GAMEDLL
    if (a - tab < tab_bytes) return tab_page(p) ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
#endif
    if (fine1 && (a - (u64)fine1 < r1_n1 || a - (u64)fine2 < r1_n2)) return VirtualAlloc((void *)p, PAGE, MEM_COMMIT, PAGE_READWRITE) ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
    if (a >= base && a < base + image_size) {
        DWORD old;
        if (r->ExceptionInformation[0] != 1 || npages == 256 || !VirtualProtect((void *)p, PAGE, PAGE_WRITECOPY, &old)) return EXCEPTION_CONTINUE_SEARCH;
        pages[npages++] = p; return EXCEPTION_CONTINUE_EXECUTION;
    }
    int k = 0; while (k < nregions && regions[k] != g) k++;
    if (k == nregions) {
        if (nregions == 512 || !VirtualAlloc((void *)g, 0x10000, MEM_RESERVE, PAGE_READWRITE)) return EXCEPTION_CONTINUE_SEARCH;
        regions[nregions++] = g;
    }
    if (nextra == 2048 || !VirtualAlloc((void *)p, PAGE, MEM_COMMIT, PAGE_READWRITE)) return EXCEPTION_CONTINUE_SEARCH;
    for (u64 i = 0; i < PAGE; i += 8) *(u64 *)(p + i) = pattern(p + i);
    extra[nextra++] = p;
    return EXCEPTION_CONTINUE_EXECUTION;
}
/* Warm runs: one from the memory the same run left behind, so that most of its stores change nothing (a store that compares
   first then makes no mark, an ordered one does). The first run's writes are kept, and made again before each of the others. */
static struct { u64 a, v; } left_[4096]; static int nleft, taking;
static void leaves(u64 a, u64 v) { if (taking && nleft < 4096) left_[nleft].a = a, left_[nleft++].v = v; }
/* The pages of a block that were written since `forget` (Windows keeps count, MEM_WRITE_WATCH): reading the whole heap after every
   run took most of the sweep's time. */
static ULONG_PTR touched(void *at, u64 bytes, void **page) {
    ULONG_PTR n = HEAP_SIZE / PAGE + 1; ULONG grain;
    if (GetWriteWatch(0, at, bytes, page, &n, &grain) || grain != PAGE) { fprintf(stderr, "no write watch\n"); exit(2); }
    return n;
}
static void forget(void *at, u64 bytes) { if (ResetWriteWatch(at, bytes)) { fprintf(stderr, "no write watch\n"); exit(2); } }
static void settle(u64 *written, u64 *writes) {                /* what the run wrote, and all put back */
    u64 n = 0, h = 0; static void *page[HEAP_SIZE / PAGE + 1]; ULONG_PTR np = touched((void *)HEAP, HEAP_SIZE, page);
    for (ULONG_PTR j = 0; j < np; j++) { u64 p = (u64)page[j] - HEAP; if (memcmp((void *)(HEAP + p), shadow + p, PAGE)) for (u64 i = p; i < p + PAGE; i += 8) {
        u64 *a = (u64 *)(HEAP + i), was_ = *(u64 *)(shadow + i);
        if (*a != was_) { n++; h += mix(mix(HEAP + i) ^ *a); leaves(HEAP + i, *a); *a = was_; }
    } }
    forget((void *)HEAP, HEAP_SIZE);
    for (int k = 0; k < nextra; k++) for (u64 a = extra[k]; a < extra[k] + PAGE; a += 8) { u64 v = *(u64 *)a; if (v != pattern(a)) { n++; h += mix(mix(a) ^ v); leaves(a, v); } }
    for (int k = 0; k < nregions; k++) VirtualFree((void *)regions[k], 0, MEM_RELEASE);
    for (int k = 0; k < npages; k++) {
        DWORD old; u64 stop = pages[k] + PAGE < base + image_size ? pages[k] + PAGE : base + image_size;
        for (u64 a = pages[k]; a + 8 <= stop; a += 8) { u64 was_ = *(u64 *)(pristine_image + (a - base)); if (*(u64 *)a != was_) { n++; h += mix(mix(a) ^ *(u64 *)a); leaves(a, *(u64 *)a); *(u64 *)a = was_; } }
        VirtualProtect((void *)pages[k], PAGE, PAGE_READONLY, &old);
    }
    nregions = nextra = npages = 0; *written = n; *writes = h;
}
/* The page marks a run left, taken away: window 1 is all the memory at HEAPS, window 2 from 0x7100000000 to the image's end, but for
 * its last page (so a store there, and any elsewhere, is outside both). Read whole: a mark on a page nobody wrote shows too. */
static u8 *map1, *map2; static u64 z1, z2, s2;                 /* s2: where the image's own pages begin; those before are looked at once a function */
static u64 marks_of(u8 *m, u64 at, u64 z, u64 salt, u64 *n) {
    u64 h = 0;
    for (u64 i = at; i < z; i += 64) {
        const u64 *q = (const u64 *)(m + i);
        if (!(q[0] | q[1] | q[2] | q[3] | q[4] | q[5] | q[6] | q[7])) continue;
        for (u64 k = i; k < i + 64; k++) if (m[k]) { h += mix(salt + k) * m[k]; ++*n; if (dump) printf("marked %llx\n", (unsigned long long)(salt + (k << 12) - 0x40000)); m[k] = 0; }
    }
    return h;
}

/* Fine rounds: every byte has its own mark, so each store leaves its own (first and last byte: R1M) and no other store of the run
   can hide that one is missing. Looked at where memory was there to be written: the heap, the pages that appeared, the image's. */
static u64 fine_of(u64 a, u64 bytes, u64 *n) {
    u64 h = 0; u8 *m = a - r1_lo1 < r1_n1 ? fine1 + (a - r1_lo1) : a - 0x7100000000ull < r1_n2 ? fine2 + (a - 0x7100000000ull) : NULL;
    if (!m || a - r1_lo1 < r1_n1 && a - r1_lo1 + bytes > r1_n1) return 0;
    MEMORY_BASIC_INFORMATION q; static void *page[HEAP_SIZE / PAGE + 1];
    ULONG_PTR np = bytes == PAGE ? 1 : touched(m, bytes, page);
    for (ULONG_PTR j = 0; j < np; j++) {
        u64 at = bytes == PAGE ? 0 : (u64)((u8 *)page[j] - m);
        if (bytes == PAGE && (!VirtualQuery(m + at, &q, sizeof q) || q.State != MEM_COMMIT)) continue;   /* (no mark was ever made there) */
        for (u64 i = at; i < at + PAGE; i += 64) {
            const u64 *v = (const u64 *)(m + i);
            if (!(v[0] | v[1] | v[2] | v[3] | v[4] | v[5] | v[6] | v[7])) continue;
            for (u64 k = i; k < i + 64; k++) if (m[k]) { h += mix(a + k) * m[k]; ++*n; if (dump) printf("marked byte %llx\n", (unsigned long long)(a + k)); m[k] = 0; }
        }
    }
    if (bytes != PAGE) forget(m, bytes);
    return h;
}
static u64 fine_marks(u64 *n) {
    u64 h = fine_of(HEAP, HEAP_SIZE, n);
    for (int k = 0; k < nextra; k++) h += fine_of(extra[k], PAGE, n);
    for (int k = 0; k < npages; k++) h += fine_of(pages[k], PAGE, n);
    return h;
}

/* ------------------------------------------------------------------ runs */
static CONTEXT home; static volatile LONG64 started, serial; static volatile int hung; static HANDLE runner;
static ULONGLONG spent(void) {                                 /* the runner's own CPU time in ms: on a busy PC a run may stand still for long */
    FILETIME a, b, k, u; GetThreadTimes(runner, &a, &b, &k, &u);
    return (((ULONGLONG)k.dwHighDateTime << 32 | k.dwLowDateTime) + ((ULONGLONG)u.dwHighDateTime << 32 | u.dwLowDateTime)) / 10000 + 1;
}
static DWORD WINAPI watch(void *arg) {
    (void)arg;
    for (;;) {
        Sleep(30);
        LONG64 s = serial, t = started;
        if (!t || (LONG64)spent() - t < 2000) continue;
        SuspendThread(runner);
        CONTEXT x = {.ContextFlags = CONTEXT_CONTROL}; GetThreadContext(runner, &x);
        if (serial == s && started == t) { hung = 1; started = 0; SetThreadContext(runner, &home); }
        ResumeThread(runner);
    }
}
static u64 call(Guest *fn, Ctx *c, u64 rp) {
    __try { for (int i = 0; i < nleft; i++) *(volatile u64 *)left_[i].a = left_[i].v;
        for (int i = 0; i < npatches; i++) if (patches[i].kind == F_MEM) put((void *)patches[i].a, patches[i].v, patches[i].size);
        fn(c, rp); }
    __except (EXCEPTION_EXECUTE_HANDLER) { u64 x = GetExceptionCode(); if (x == EXCEPTION_STACK_OVERFLOW) _resetstkoflw(); return x; }
    return 0;
}
static __declspec(noinline) u64 run(Guest *fn, Ctx *c, u64 rp) {
    volatile u64 r = HANG; hung = 0;
    RtlCaptureContext(&home);
    if (!hung) { serial++; started = (LONG64)spent(); r = call(fn, c, rp); started = 0; }
    return hung ? HANG : r;
}
struct End { Ctx c; u64 fault, at, calls, trace, written, writes, marked, marks, flags; };
static int heaps;
static void start_state(Ctx *c, u64 seed) {
    memset(c, 0, sizeof *c);
    int few = (int)(mix(seed ^ 77) % 3);                       /* (a third of the states nearly all pointers, a third mostly small numbers) */
    for (int i = 0; i < 31; i++) {
        u64 h = mix(seed * 64 + (u64)i), k = h % 100, p = HEAP + (h >> 8 & HEAP_MASK);
        u64 odd[8] = {h, ~0ull, 0, 1ull << 31, 0xFFFFFFFFull, 1ull << 63, h >> 40, (u64)(i64)(i32)(h >> 9)};
        c->x[i] = k < (few == 0 ? 90u : few == 1 ? 60u : 35u) ? p + (h >> 45 & 7 ? 0 : h >> 48 & 4095) : k < (few == 2 ? 85u : 95u) ? h >> 20 & 15 : odd[h >> 30 & 7];   /* (some pointers to odd addresses: over a page's end) */
    }
    c->x[31] = HEAP + HEAP_SIZE / 2;
    int odd_ = mix(seed ^ 21) % 5 == 0;                        /* (a fifth of the states: NaNs, quiet and signalling, in half of the vector registers) */
    for (int i = 0; i < 64; i++) {
        u64 h = mix(seed * 64 + 0x5000 + (u64)i), v = pattern(h);
        if ((h >> 40 & 15) == 0) v = 0x7FC000007F800000ull; else if ((h >> 40 & 15) == 1) v = h;
        if (odd_ && h >> 50 & 1) v = h >> 52 & 1 ? 0x7FF8000000000123ull ^ (h >> 53 & 1) << 63 : 0x7FA000017FC00002ull ^ (h >> 53 & 1) << 31;
        if (odd_ && (h >> 54 & 7) == 0) v = h >> 57 & 1 ? 0xFFF8000000000000ull : 0xFFC00000FFC00000ull;   /* (x86's own NaN: fnan) */
        c->v[i / 2].d[i & 1] = v;
    }
    u64 f = mix(seed ^ 11); c->N = f & 1; c->Z = f >> 1 & 1; c->C = f >> 2 & 1; c->V = f >> 3 & 1;
    c->tpidr = HEAP + 0x1000; c->ex_addr = c->x[f >> 8 & 15]; c->ex_val = f >> 20 & 1 ? pattern(c->ex_addr & ~7ull) : f;
    r1_mcmp = (int)(f >> 5 & 1); ruin = (int)(f >> 6 & 1);
}
static void one(Guest *fn, u64 seed, u32 way, u64 rp, struct End *e) {   /* (way: 0 from the start, or from the way-th of the function's `enter`; rp: a landing pad) */
    int r = (int)(mix(seed ^ 9) & 1);
    if (r != rich || !heaps) {                                 /* (only the run's own heap can be got at) */
        DWORD old; rich = !r; VirtualProtect((void *)HEAP, HEAP_SIZE, PAGE_NOACCESS, &old);
        rich = r; VirtualProtect((void *)HEAP, HEAP_SIZE, PAGE_READWRITE, &old); heaps = 1;
    }
    start_state(&e->c, seed);
    e->c.import_from = way; if (nleft || taking) r1_mcmp = 1;
    for (int i = 0; i < npatches; i++) if (patches[i].kind == F_X) e->c.x[patches[i].a] = patches[i].v; else if (patches[i].kind == F_V) put(&e->c.v[patches[i].a], patches[i].v, patches[i].size);
    if (planning) for (int i = 0; i < 32; i++) { From f = {(u8)(i < 31 ? F_X : F_NONE), 8, 0, (u64)i, 0}; fx[i] = f; f.kind = F_V; fv[i] = f; }
    calls = trace = 0; aborted = 0; budget = 120; fault_at = 0;
    if (dump) printf("-- %s\n", planning ? "planned" : fn == interpret ? "reference" : "compiled");
    /* Half of the runs have their registers at an address that ends in 8: all Ctx's type promises, and what a copy of one on the
       runtime's stack may get. */
    static _Alignas(16) u8 room[sizeof(Ctx) + 16]; Ctx *c = (Ctx *)(room + (mix(seed ^ 31) & 8)); *c = e->c;
    e->fault = run(fn, c, rp); e->c = *c;
    e->at = e->fault == EXCEPTION_ACCESS_VIOLATION ? fault_at : 0;
    if (dump) printf("-- ends %llx@%llx, %llu calls, at %llx (the reference's last)\n", (unsigned long long)e->fault, (unsigned long long)e->at, (unsigned long long)calls, (unsigned long long)(base + here));
    e->calls = calls; e->trace = trace; e->flags = tailed && !e->fault ? lastflags : 0;
    e->marked = 0;
#ifdef R1_GAMEDLL
    e->marks = tab_marks(&e->marked); if (0)
#endif
    e->marks = fine1 ? fine_marks(&e->marked) : marks_of(map1, 0, z1, HEAPS, &e->marked) + marks_of(map2, s2, z2, 0x7100000000ull, &e->marked);
    settle(&e->written, &e->writes);
}
static int same_end(const struct End *a, const struct End *b) {
    return !memcmp(a->c.x, b->c.x, sizeof a->c.x) && !memcmp(a->c.v, b->c.v, sizeof a->c.v) && a->c.tpidr == b->c.tpidr && a->c.ex_addr == b->c.ex_addr
        && a->c.ex_val == b->c.ex_val && a->c.ex_val2 == b->c.ex_val2 && a->c.ex_fail == b->c.ex_fail && a->c.fn == b->c.fn && a->flags == b->flags;
}
static int same_way(const struct End *a, const struct End *b) { return a->calls == b->calls && a->trace == b->trace && a->written == b->written && a->writes == b->writes && a->marked == b->marked && a->marks == b->marks; }
/* A load into the zero register, which occ does not make (nor does clang): the one bad access of the reference that may be missing. */
static int no_load(u32 pc) {
    u32 w = code[pc >> 2]; int rt = (w & 31) == 31, rt2 = (w >> 10 & 31) == 31;
    if ((w & 0x3A000000) == 0x28000000 && !(w >> 26 & 1)) return w >> 22 & 1 && (rt || rt2);   /* ldp */
    if ((w & 0x3A000000) == 0x38000000 && !(w >> 26 & 1)) return w >> 22 & 3 && rt;            /* ldr */
    return 0;
}
/* The run's inputs: made again until it ends without a bad address, then once more for a value it has not seen. */
static u64 planned;
static void plan(u64 seed, u32 way, u64 rp, int tries, int hopes) {
    static struct End e; planning = 1; npatches = 0;
    while (tries-- > 0) {
        wish.n = 0; wish.f.kind = 0; one(interpret, seed, way, rp, &e); planned++;
        u32 w = code[here >> 2]; int rn = w >> 5 & 31, rm = w >> 16 & 31, l;
        if (e.fault == EXCEPTION_ACCESS_VIOLATION) {
            u64 a, want = HEAP + (mix(seed + here + (u64)npatches) & HEAP_MASK & ~15ull);
            if (rn == 31 && !((w & 0x3B200C00) == 0x38200800)) break;
            int z = access_of(w, &e.c, &a, &l), byindex = z && (w & 0x3B200C00) == 0x38200800;
            if (byindex && (rn == 31 || usable(e.c.x[rn])) && rm != 31) { From f = fx[rm]; if (!give(f, 0) && !give(f, f.add)) break; }
            else if (!give(fx[rn], want)) break;
            continue;
        }
        if (e.fault == TOO_LONG || e.fault == HANG) { if (hopes <= 0 || !give(wish.f, wish.want)) break; hopes--; continue; }
        if (hopes-- <= 0 || !give(wish.f, wish.want)) break;
    }
    planning = 0;
}
/* 0 agrees to the end, 1 agrees to a bad access both make, 2 no verdict, 3 differs */
static int verdict(const struct End *r, const struct End *o, u32 pc) {
    if (r->fault == TOO_LONG || r->fault == HANG || r->fault == EXCEPTION_STACK_OVERFLOW) return 2;
    if (r->fault == EXCEPTION_ACCESS_VIOLATION) {
        if (o->fault == EXCEPTION_ACCESS_VIOLATION && o->at == r->at && o->calls == r->calls) return same_way(r, o) ? 1 : 3;
        return no_load(pc) ? 2 : 3;
    }
    if (r->fault != o->fault || !same_way(r, o)) return 3;
    return r->fault || same_end(r, o) ? 0 : 3;
}
static const void *load(const char *dir, const char *name, u64 *bytes) {
    char p[600]; snprintf(p, sizeof p, dir ? "%s/%s" : "%s%s", dir ? dir : "", name);
    HANDLE f = CreateFileA(p, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL); LARGE_INTEGER z = {0};
    if (f == INVALID_HANDLE_VALUE || !GetFileSizeEx(f, &z)) { fprintf(stderr, "cannot read %s\n", p); exit(2); }
    if (bytes) *bytes = (u64)z.QuadPart;
    if (!z.QuadPart) return "";
    HANDLE m = CreateFileMappingA(f, NULL, PAGE_READONLY, 0, 0, NULL); const void *v = m ? MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0) : NULL;
    if (!v) { fprintf(stderr, "cannot map %s\n", p); exit(2); }
    return v;
}
#define LL(x) ((unsigned long long)(x))
int main(int argc, char **argv) {
    if (argc < 10) return 2;
    dump = getenv("OCCSWEEP_DUMP") != NULL;
    base = _strtoui64(argv[2], NULL, 16); const char *dir = argv[3];
    u32 first = (u32)atoi(argv[4]), last = (u32)atoi(argv[5]), states = (u32)atoi(argv[6]); u64 seed0 = _strtoui64(argv[7], NULL, 10);
    int only = getenv("OCCSWEEP_STATE") ? atoi(getenv("OCCSWEEP_STATE")) : -1;
    HANDLE file = CreateFileA(argv[1], GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL); LARGE_INTEGER size = {0};
    HANDLE map = file == INVALID_HANDLE_VALUE ? NULL : CreateFileMappingA(file, NULL, PAGE_WRITECOPY, 0, 0, NULL);
    if (!map || !GetFileSizeEx(file, &size) || MapViewOfFileEx(map, FILE_MAP_COPY, 0, 0, 0, (void *)base) != (void *)base) { fprintf(stderr, "cannot map the image\n"); return 2; }
    image_size = (u64)size.QuadPart; pristine_image = MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0);
    DWORD old; VirtualProtect((void *)base, image_size, PAGE_READONLY, &old);
    fns = load(dir, "fns.bin", NULL); pads = load(dir, "pads.bin", &npads); npads /= sizeof(Pad); tabs = load(dir, "tabs.bin", &ntabs); ntabs /= sizeof(Tab); targets = load(dir, "targets.bin", NULL);
    word_of = load(dir, "word_of.bin", NULL); word_eq = load(dir, "word_eq.bin", NULL); words = load(dir, "words.bin", NULL); args = load(dir, "args.bin", NULL);
    entry = load(dir, "entry.bin", NULL); code = load(NULL, argv[8], NULL);
    { static char t[600]; snprintf(t, sizeof t, "%s.todo", argv[8]); todo = load(NULL, t, NULL); }
    { static char t[600]; snprintf(t, sizeof t, "%s.enter", argv[8]); enter = load(NULL, t, &nenter); nenter /= 4; }
    for (rich = 0; rich < 2; rich++) {
        if (VirtualAlloc((void *)HEAP, HEAP_SIZE, MEM_RESERVE | MEM_COMMIT | MEM_WRITE_WATCH, PAGE_READWRITE) != (void *)HEAP) { fprintf(stderr, "no heap at %llx\n", LL(HEAP)); return 2; }
        shadow = malloc(HEAP_SIZE);
        for (u64 i = 0; i < HEAP_SIZE; i += 8) *(u64 *)(HEAP + i) = *(u64 *)(shadow + i) = pattern(HEAP + i);
    }
    /* the windows start on a page as the game's do; a page before and one after each are watched too */
    z1 = 0x3000 + 128; z2 = ((((base + image_size + 0xFFF) >> 12) - 0x7100000) + 128 + 63) & ~63ull;
    s2 = (base - 0x7100000000ull) >> 12 & ~63ull; map1 = calloc(z1, 1); map2 = calloc(z2, 1); r1_m1 = map1 + 64; r1_m2 = map2 + 64;
    r1_lo1 = HEAPS; r1_n1 = 0x3000000; r1_n2 = ((base + image_size) & ~0xFFFull) - 0x7100000000ull;
#ifdef R1_GAMEDLL
    r1_sh = getenv("OCCSWEEP_FINE") ? 0 : 8;
    if (VirtualAlloc((void *)tab, tab_bytes, MEM_RESERVE, PAGE_READWRITE) != (void *)tab) { fprintf(stderr, "no room for the marks at %llx\n", LL(tab)); return 2; }
#else
    if (getenv("OCCSWEEP_FINE")) {
        r1_sh = 0; fine1 = VirtualAlloc(NULL, r1_n1 + PAGE, MEM_RESERVE | MEM_WRITE_WATCH, PAGE_READWRITE); fine2 = VirtualAlloc(NULL, r1_n2 + PAGE, MEM_RESERVE, PAGE_READWRITE);
        if (!fine1 || !fine2) { fprintf(stderr, "no room for the fine maps\n"); return 2; }
        for (rich = 0; rich < 2; rich++) if (!VirtualAlloc(fine1 + (HEAP - HEAPS), HEAP_SIZE, MEM_COMMIT, PAGE_READWRITE)) return 2;
        r1_m1 = fine1; r1_m2 = fine2;
    }
#endif
    for (u32 a = 128; a < 512; a++) rt_rsqrte_tab[a - 128] = (u8)recip_sqrt_estimate(a);
    for (u32 a = 256; a < 512; a++) rt_recpe_tab[a - 256] = (u8)recip_estimate(a);
    rt_cpu_fma = IsProcessorFeaturePresent(39) != 0; rt_cpu_ssse3 = IsProcessorFeaturePresent(36) != 0;   /* (AVX: every PC of ours with it has FMA3) */
    AddVectoredExceptionHandler(1, on_page);
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &runner, 0, FALSE, DUPLICATE_SAME_ACCESS);
    CloseHandle(CreateThread(NULL, 0, watch, NULL, 0, NULL));
    FILE *cov = fopen(argv[9], "wb"); if (!cov) return 2;
    u64 kinds[4] = {0}, runs = 0, own = 0, nmarks = 0;
    for (u32 k = first; k < last; k++) {
        cur = fns[k]; u32 n = cur.size / 4; memset(got, 0, n < sizeof got ? n : sizeof got);
        if (!todo[k] || !sweep_code[k] || n > sizeof got) { for (u32 i = 0; i < n; i++) fputc(0, cov); continue; }
        fprintf(stderr, "%u\n", k);                            /* (where it was, if the process ends here) */
        u64 e0 = 0, e1 = nenter, p0 = 0, p1 = npads;
        while (e0 < e1) { u64 m = (e0 + e1) / 2; if (enter[m] < cur.start) e0 = m + 1; else e1 = m; }
        while (e1 < nenter && enter[e1] < cur.start + cur.size) e1++;
        while (p0 < p1) { u64 m = (p0 + p1) / 2; if (pads[m].fn < cur.start) p0 = m + 1; else p1 = m; }
        while (p1 < npads && pads[p1].fn == cur.start) p1++;
        padded = p1 > p0;
        u32 ne = (u32)(e1 - e0), ways = ne + (u32)(p1 - p0), all = ways ? 2 + (states <= 16 ? 3 : states / 5) * ways : states;
        if (all < states) all = states;
        for (u32 s = 0; s < all; s++) {
            if (only >= 0 && s != (u32)only) continue;
            u32 q = ways && s > 1 ? (s - 2) % ways + 1 : 0, way = q <= ne ? q : 0; from = way ? enter[e0 + way - 1] : cur.start;
            u64 rp = q > ne ? base + pads[p0 + q - ne - 1].lp : s == 1 && padded ? base + cur.start + 2 : 0;   /* (and one that is no landing pad) */
            static struct End r, o, x; u64 seed = mix(seed0 * 1000003 + ((u64)cur.start << 20) + s);
            nleft = npatches = 0;
            if (s % 4 != 1) { if (padded && s == 1) ; else plan(seed, way, rp, s < 8 ? 24 : 40, s % 4 == 0 ? 0 : 1 + (int)(s % 3)); }   /* (a quarter of the runs with nothing repaired) */
            if (s % 3 == 2) {
                taking = 1; one(interpret, seed, way, rp, &r); taking = 0;
                if (r.fault == TOO_LONG) { runs++; kinds[2]++; goto next; }
            }
            memset(now, 0, n);
            one(interpret, seed, way, rp, &r); runs++; nmarks += r.marked;
            if (r.fault == TOO_LONG) { kinds[2]++; goto next; }
            u32 pc = here;
            one(sweep_code[k], seed, way, rp, &o);
            int v = verdict(&r, &o, pc);
            if (v == 3) {                                      /* (a stray pointer into this process: only what differs again counts) */
                one(interpret, seed, way, rp, &x); int again = same_way(&r, &x) && r.fault == x.fault && same_end(&r, &x);
                one(sweep_code[k], seed, way, rp, &x);
                if (!again) { own++; printf("SELF %u %u %llx from %llx\n", k, s, LL(base + cur.start), LL(rp ? rp : base + from)); goto next; }
                printf("%s %u %u %llx from %llx at %llx mcmp %d ref fault %llx@%llx calls %llu trace %llx written %llu/%llx marks %llu/%llx | occ fault %llx@%llx calls %llu trace %llx written %llu/%llx marks %llu/%llx |", verdict(&r, &x, pc) == 3 ? "DIFF" : "ONCE", k, s, LL(base + cur.start), LL(rp ? rp : base + from), LL(base + pc), r1_mcmp,
                       LL(r.fault), LL(r.at), LL(r.calls), LL(r.trace), LL(r.written), LL(r.writes), LL(r.marked), LL(r.marks), LL(o.fault), LL(o.at), LL(o.calls), LL(o.trace), LL(o.written), LL(o.writes), LL(o.marked), LL(o.marks));
                if (!r.fault && !o.fault) {
                    int m = 0;
                    for (int i = 0; i < 32 && m < 4; i++) if (r.c.x[i] != o.c.x[i]) printf(" x%d %llx/%llx", i, LL(r.c.x[i]), LL(o.c.x[i])), m++;
                    for (int i = 0; i < 64 && m < 4; i++) if (r.c.v[i / 2].d[i & 1] != o.c.v[i / 2].d[i & 1]) printf(" v%d.%d %llx/%llx", i / 2, i & 1, LL(r.c.v[i / 2].d[i & 1]), LL(o.c.v[i / 2].d[i & 1])), m++;
                    if (r.flags != o.flags) printf(" flags %llx/%llx", LL(r.flags), LL(o.flags));
                }
                printf("\n"); fflush(stdout);
                if (getenv("OCCSWEEP_FIRST")) { kinds[3]++; break; }
            }
            kinds[v]++;
            if (v < 2) for (u32 i = 0; i < n; i++) got[i] |= v ? now[i] << 4 : now[i];
        next:
            if (s >= 3 && s % 4 == 3 && states <= 16) {        /* (every instruction, both ways: no more to see here) */
                u32 i = 0;
                for (; i < n; i++) { u32 w = code[(cur.start >> 2) + i]; int two = floats(w) || (w >> 25 & 63) == 0x1A || (w >> 25 & 63) == 0x1B || (w >> 24 == 0x54 && (w & 15) < 14); if (!(got[i] & RAN) || (two && (got[i] & 6) != 6) || (compares(w) && !(got[i] & EQUAL))) break; }
                if (i == n) break;
            }
        }
        if (!fine1) { u64 m = 0; marks_of(map2, 0, s2, 0x7100000000ull, &m); if (m) printf("STRAY %u 0 %llx: %llu pages far from the module marked\n", k, LL(base + cur.start), LL(m)); }
        fwrite(got, 1, n, cov); fflush(cov);
    }
    fclose(cov);
    printf("PLANNED %llu\n", LL(planned)); printf("RUNS %llu end %llu access %llu none %llu differ %llu own %llu marks %llu\n", LL(runs), LL(kinds[0]), LL(kinds[1]), LL(kinds[2]), LL(kinds[3]), LL(own), LL(nmarks));
    return 0;
}
