/* macOS on Apple silicon: what the code tools/mac/occ_arm.c makes calls in its own library (included by game_shim.c and
 * nro_shim.c). It is the lifted code's `call_indirect` and `guest_trap`, with the search in the library itself. */
#include <stdlib.h>
typedef struct { void (*fn)(Ctx *, uint64_t); uint64_t addr; } OccTarget;       /* x0, x1: the code calls fn(c, addr) */

static uint64_t *occ_hash;                    /* place - 1 in the function table << 32 | address - first; open addressing */
static uint64_t occ_first, occ_span;
static uint32_t occ_mask;
static const FnEntry *occ_fns;

static void occ_far(Ctx *c, uint64_t addr) { host.call_indirect(c, addr); }

static void occ_bind(const FnEntry *fns, int count) {
    uint32_t size = 64;
    if (count <= 0) return;
    while (size < (uint32_t)count * 2) size *= 2;
    uint64_t *h = calloc(size, sizeof *h);
    if (!h) abort();
    occ_fns = fns; occ_mask = size - 1; occ_first = fns[0].addr; occ_span = fns[count - 1].addr - occ_first + 1;
    for (int i = 0; i < count; i++) {
        uint32_t k = (uint32_t)(fns[i].addr - occ_first), at = (k >> 2) * 0x9E3779B1u >> 7;
        while (h[at & occ_mask]) at++;
        h[at & occ_mask] = (uint64_t)(i + 1) << 32 | k;
    }
    occ_hash = h;
}

__attribute__((visibility("hidden"))) OccTarget occ_lookup(uint64_t addr) {
    uint64_t k = addr - occ_first;
    if (k < occ_span && !(k & 3)) {
        uint32_t at = (uint32_t)(k >> 2) * 0x9E3779B1u >> 7;
        for (uint64_t v; (v = occ_hash[at & occ_mask]) != 0; at++)
            if ((uint32_t)v == (uint32_t)k) return (OccTarget){(void (*)(Ctx *, uint64_t))(void *)occ_fns[(v >> 32) - 1].fn, addr};
    }
    return (OccTarget){occ_far, addr};
}

__attribute__((visibility("hidden"), noreturn)) void occ_trap(Ctx *c, uint64_t pc, const char *why) {
    (void)c;
    host.guest_trap(why, pc);
    abort();
}
