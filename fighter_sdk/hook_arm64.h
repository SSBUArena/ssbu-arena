/* The arm64 half of the hook table (macOS on Apple silicon); #included by hook_host.c in place of its x86-64 half.
 *
 * MECHANISM, as there: the entry of a hooked function becomes a jump to its site; a function without a hook is untouched.
 *   function entry:  b site                              (4 bytes; the instruction they held is in the trampoline)
 *   site:            x16 = [head]; br x16
 *   trampoline:      the moved instruction (re-addressed); b back
 *   layer:           [calls]++; x1 = [user]; br [fn]
 * x16, x17 are free at a function's entry (the platform's rule for calls between images), x1 carries nothing there: a lifted
 * function takes its context in x0 and no more (what else a caller has in registers is the callee's to keep).
 * The code of a library is signed: its pages are not written. A changed copy of the page takes the page's place (mach_vm_remap),
 * in one step for the threads that run in it. The pools are the program's own (MAP_JIT: each thread writes or runs them).
 * A library has room for a pool within its functions' reach (gen_arena.py, occ_hook_pool); without it a free place near is looked for.
 * A program signed with the hardened runtime needs the entitlements allow-jit and allow-unsigned-executable-memory for it. */
#include <dlfcn.h>
#include <libkern/OSCacheControl.h>
#include <mach/mach.h>
#include <pthread.h>
#include <sys/mman.h>
kern_return_t mach_vm_remap(vm_map_t, mach_vm_address_t *, mach_vm_size_t, mach_vm_offset_t, int, vm_map_t, mach_vm_address_t, boolean_t, vm_prot_t *, vm_prot_t *, vm_inherit_t);
#undef HK_POOL_BYTES
#define HK_POOL_BYTES 0x80000                             /* half code, half data (pages of 16 KB) */
#define HK_REACH 0x7C00000ll                              /* what a b reaches (128 MB), less the pool */

static int hk_page_write(uint8_t *at, uint32_t word) {    /* one instruction of signed code */
    size_t pg = 0x4000;
    uint8_t *page = (uint8_t *)((uintptr_t)at & ~(uintptr_t)(pg - 1));
    void *copy = mmap(NULL, pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (copy == MAP_FAILED) return 0;
    memcpy(copy, page, pg);
    memcpy((uint8_t *)copy + (at - page), &word, 4);
    int ok = 0;
    if (!mprotect(copy, pg, PROT_READ | PROT_EXEC)) {
        mach_vm_address_t to = (mach_vm_address_t)(uintptr_t)page;
        vm_prot_t cur, max;
        sys_icache_invalidate(copy, pg);
        ok = mach_vm_remap(mach_task_self(), &to, pg, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(), (mach_vm_address_t)(uintptr_t)copy, FALSE, &cur, &max, VM_INHERIT_COPY) == KERN_SUCCESS;
        if (ok) sys_icache_invalidate(page, pg);
    }
    munmap(copy, pg);
    return ok;
}
static uint8_t *hk_pool_at(uintptr_t at) {
    uint8_t *p = mmap((void *)at, HK_POOL_BYTES / 2, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
    if (p == MAP_FAILED) return NULL;
    if ((uintptr_t)p == at && mmap(p + HK_POOL_BYTES / 2, HK_POOL_BYTES / 2, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0) == p + HK_POOL_BYTES / 2) return p;
    munmap(p, HK_POOL_BYTES / 2);
    return NULL;
}
/* `bytes` of code and `data` bytes of data within reach of a b from `near` */
static uint8_t *hk_alloc(const uint8_t *near, size_t bytes, size_t data, uint8_t **dp) {
    for (int i = g_hk_pools - 1; i >= 0; i--) {
        int64_t d = (int64_t)(g_hk_pool[i].base - near);
        if (d > -HK_REACH && d < HK_REACH && g_hk_pool[i].used + bytes <= HK_POOL_BYTES / 2 && g_hk_pool[i].data + data <= HK_POOL_BYTES / 2) {
            uint8_t *p = g_hk_pool[i].base + g_hk_pool[i].used;
            *dp = g_hk_pool[i].base + HK_POOL_BYTES / 2 + g_hk_pool[i].data;
            g_hk_pool[i].used += bytes; g_hk_pool[i].data += data;
            return p;
        }
    }
    if (g_hk_pools >= 1024) return NULL;
    Dl_info in;                                           /* the library's own room, once */
    void *lib = dladdr(near, &in) && in.dli_fname ? dlopen(in.dli_fname, RTLD_LAZY | RTLD_NOLOAD) : NULL;
    uint8_t *room = lib ? dlsym(lib, "occ_hook_pool") : NULL;
    if (lib) dlclose(lib);
    for (int i = 0; room && i < g_hk_pools; i++) if (g_hk_pool[i].base == room) room = NULL;
    if (room && !munmap(room, HK_POOL_BYTES) && hk_pool_at((uintptr_t)room)) {
        g_hk_pool[g_hk_pools].base = room; g_hk_pool[g_hk_pools].used = bytes; g_hk_pool[g_hk_pools].data = data; g_hk_pools++;
        *dp = room + HK_POOL_BYTES / 2;
        return room;
    }
    for (int up = 1; up >= 0; up--) {                     /* the free places above, then below, from the nearest on */
        mach_vm_address_t at = (mach_vm_address_t)(uintptr_t)near;
        uintptr_t lo = (uintptr_t)near - HK_REACH, hi = (uintptr_t)near + HK_REACH, best = 0, end = (uintptr_t)near;
        if (!up) at = lo;
        while (at < (up ? hi : (uintptr_t)near)) {
            mach_vm_address_t r = at;
            mach_vm_size_t size = 0;
            vm_region_basic_info_data_64_t info;
            mach_msg_type_number_t n = VM_REGION_BASIC_INFO_COUNT_64;
            mach_port_t obj;
            kern_return_t mach_vm_region(vm_map_read_t, mach_vm_address_t *, mach_vm_size_t *, vm_region_flavor_t, vm_region_info_t, mach_msg_type_number_t *, mach_port_t *);
            if (mach_vm_region(mach_task_self(), &r, &size, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&info, &n, &obj) != KERN_SUCCESS) r = ~0ull >> 1, size = 0;
            uintptr_t a = ((uintptr_t)at + 0x3fff) & ~(uintptr_t)0x3fff, b = (uintptr_t)r < (up ? hi : end) ? (uintptr_t)r : up ? hi : end;
            if (a + HK_POOL_BYTES <= b) { best = up ? a : (b - HK_POOL_BYTES) & ~(uintptr_t)0x3fff; if (up) break; }
            if (!size) break;
            at = r + size;
        }
        uint8_t *p = best ? hk_pool_at(best) : NULL;
        if (p) {
            g_hk_pool[g_hk_pools].base = p; g_hk_pool[g_hk_pools].used = bytes; g_hk_pool[g_hk_pools].data = data; g_hk_pools++;
            *dp = p + HK_POOL_BYTES / 2;
            return p;
        }
    }
    return NULL;
}
static uint32_t hk_adrp(int rd, const void *pc, const void *to) {
    int64_t d = ((int64_t)(uintptr_t)to >> 12) - ((int64_t)(uintptr_t)pc >> 12);
    return 0x90000000u | (uint32_t)(d & 3) << 29 | (uint32_t)(d >> 2 & 0x7FFFF) << 5 | (uint32_t)rd;
}
static uint32_t hk_b(const void *pc, const void *to) { return 0x14000000u | ((uint32_t)(((const uint8_t *)to - (const uint8_t *)pc) >> 2) & 0x3FFFFFFu); }
static int hk_b_ok(const void *pc, const void *to) { int64_t d = (const uint8_t *)to - (const uint8_t *)pc; return d >= -(128ll << 20) && d < 128ll << 20; }
/* The entry instruction of `src` for the place `dst`, re-addressed, and the way back behind it. Returns 4 (the bytes moved) and
 * sets *out to the bytes written (at most 40), or 0 with a reason. */
static int hk_move(const uint8_t *src, uint8_t *dst, int *out, const char **why, int dry) {
    uint32_t w, *o = (uint32_t *)(void *)dst;
    int n = 0;
    memcpy(&w, src, 4);
    const uint8_t *to = NULL;
    if ((w & 0x1F000000) == 0x10000000) {                  /* adr, adrp: the address itself */
        int64_t imm = (int64_t)((uint64_t)(w >> 5 & 0x7FFFF) << 45) >> 43 | (w >> 29 & 3);
        uint64_t v = w >> 31 ? ((uint64_t)(uintptr_t)src & ~0xFFFull) + (uint64_t)(imm * 4096) : (uint64_t)(uintptr_t)src + (uint64_t)imm;
        for (int k = 0; k < 3; k++) o[n++] = (k ? 0xF2800000u : 0xD2800000u) | (uint32_t)k << 21 | (uint32_t)(v >> 16 * k & 0xFFFF) << 5 | (w & 31);
    } else if ((w & 0xFC000000) == 0x14000000) {           /* b: the function is a jump to another one */
        to = src + ((int32_t)(w << 6) >> 4);
        o[n++] = 0x58000050; o[n++] = 0xD61F0200;          /* ldr x16, +8; br x16 */
        uint64_t v = (uint64_t)(uintptr_t)to;
        memcpy(o + n, &v, 8); n += 2;
        *out = 4 * n;
        return 4;
    } else if ((w & 0xFC000000) == 0x94000000 || (w & 0x3B000000) == 0x18000000) { *why = "entry instruction not known to the mover"; return 0; }
    else if ((w & 0x7E000000) == 0x34000000 || (w & 0xFF000000) == 0x54000000 || (w & 0x7E000000) == 0x36000000) {    /* a conditional jump: over the way back */
        int tb = (w & 0x7E000000) == 0x36000000;
        to = src + (tb ? (int32_t)(w << 13) >> 18 << 2 : (int32_t)(w << 8) >> 13 << 2);
        if (to == src) { *why = "branch into the moved entry bytes"; return 0; }
        o[n++] = (w & (tb ? ~(0x3FFFu << 5) : ~(0x7FFFFu << 5))) | 2u << 5;
        if (!dry && (!hk_b_ok(o + n, src + 4) || !hk_b_ok(o + n + 1, to))) { *why = "relative operand out of reach"; return 0; }
        o[n] = hk_b(o + n, src + 4); n++;
        o[n] = hk_b(o + n, to); n++;
        *out = 4 * n;
        return 4;
    } else o[n++] = w;
    if (!dry && !hk_b_ok(o + n, src + 4)) { *why = "relative operand out of reach"; return 0; }
    o[n] = hk_b(o + n, src + 4); n++;
    *out = 4 * n;
    return 4;
}
static HkSite **hk_site_slot(uint64_t addr);
static HkSite *hk_site_make(uint64_t addr, uint8_t *target) {
    const char *why = "";
    uint32_t dry[16];
    uint8_t *data = NULL;
    int w = 0, n = hk_move(target, (uint8_t *)dry, &w, &why, 1);
    uint8_t *mem = n ? hk_alloc(target, HK_SITE_BYTES, 8, &data) : NULL;
    if (n && !mem) { snprintf(g_hk_error, sizeof g_hk_error, "no executable memory near the function at %llx", (unsigned long long)addr); return NULL; }
    if (n) {
        uint32_t *o = (uint32_t *)(void *)mem;
        uint64_t head = (uint64_t)(uintptr_t)(mem + 16);   /* no layer yet: the site runs the original */
        memcpy(data, &head, 8);
        pthread_jit_write_protect_np(0);
        o[0] = hk_adrp(16, o, data); o[1] = 0xF9400210u | (uint32_t)((uintptr_t)data >> 3 & 0x1FF) << 10; o[2] = 0xD61F0200; o[3] = 0xD4200000;
        n = hk_move(target, mem + 16, &w, &why, 0);
        pthread_jit_write_protect_np(1);
        sys_icache_invalidate(mem, HK_SITE_BYTES);
    }
    if (n && !hk_b_ok(target, mem)) { n = 0; why = "the site is out of reach"; }
    if (!n) { snprintf(g_hk_error, sizeof g_hk_error, "function at %llx cannot be hooked: %s (first bytes %02x %02x %02x %02x)", (unsigned long long)addr, why, target[0], target[1], target[2], target[3]); return NULL; }
    HkSite *s = calloc(1, sizeof *s);
    s->addr = addr; s->target = target; s->mem = mem; s->head = data; s->moved = n;
    memcpy(s->saved, target, 8);
    s->tramp = (ImportFn)(void *)(mem + 16);
    if (!hk_page_write(target, hk_b(target, mem))) { snprintf(g_hk_error, sizeof g_hk_error, "cannot write the code page of %llx", (unsigned long long)addr); free(s); return NULL; }
    *hk_site_slot(addr) = s;
    return s;
}
static void hk_layer_code(uint8_t *m, uint8_t *d) {        /* data (32 bytes aligned): fn +0, user +8, calls +16 */
    uint32_t *o = (uint32_t *)(void *)m;
    pthread_jit_write_protect_np(0);
    o[0] = hk_adrp(16, o, d); o[1] = 0x91000210u | (uint32_t)((uintptr_t)d & 0xFFF) << 10;                    /* x16 = d */
    o[2] = 0xF9400A11; o[3] = 0x91000631; o[4] = 0xF9000A11;                                                  /* x17 = [x16, 16]; + 1; back */
    o[5] = 0xA9400611; o[6] = 0xD61F0220;                                                                     /* x17, x1 = [x16]; br x17 */
    pthread_jit_write_protect_np(1);
    sys_icache_invalidate(m, 28);
}
