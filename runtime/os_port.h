/* os_port.h - lets the Ranked-set sources written for OpenSmash's runtime (its host.h) compile on this one (os_port.c).
 * Guest addresses in those sources are 13.0.4 ones through GA(), as everywhere in this runtime. */
#ifndef OS_PORT_H
#define OS_PORT_H
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "runtime.h"
#include "hostrt.h"
#include "os_types.h"

typedef Ctx Cpu;                       /* x[0..30], v[] (.b .h .d .f as there; .s there is .w here) */
typedef void GuestFn(Cpu *);
#define CPU_SP(c) ((c)->x[31])         /* there: c->sp. No macro named sp: locals have that name */

/* Guest memory is at its real address. These writes mark their page for the rollback's state; a write through P() does not:
 * os_wrote(where, bytes) before it */
#define ld8  rd8
#define ld16 rd16
#define ld32 rd32
#define ld64 rd64
#define st8  wr8
#define st16 wr16
#define st32 wr32
#define st64 wr64
#define P(T, a) ((T *)(uintptr_t)(a))
#define G2H(a)  ((void *)(uintptr_t)(a))
#define H2G(p)  ((u64)(uintptr_t)(p))
static inline float ldf(u64 a) { u32 v = rd32(a); float f; memcpy(&f, &v, 4); return f; }
static inline void stf(u64 a, float f) { u32 v; memcpy(&v, &f, 4); wr32(a, v); }
void r1_wrote(uint64_t a, uint64_t n);                   /* r1_state.c */
#define os_wrote(a, n) r1_wrote((uint64_t)(a), (uint64_t)(n))

/* calls: a guest address (already through GA) or one that rt_hook_function gave */
static inline void rt_call(Cpu *c, u64 a) { call_guest(c, a); }
static inline u64 rt_symbol(const char *name) { return main_export(name); }   /* main's own exports only */

/* Hooks. A page's own are wraps: the body here, a line for each in os_port.c's table. They go in together, once, as the game
 * starts, and only with ranked_sets_on(): all of them, or none. (A function's first hook rewrites its first bytes: not while
 * its code may run.) os_sets_hooked: 1 in, 0 not yet, -1 not at all: no sets are played by this game then. */
#define HLE_WRAP(addr) ImportFn f_##addr##_orig; void hle_wrap_##addr(Cpu *c)
void os_pads_select(int ranked);   /* (the game's thread, each frame of a fighter select) whether it is Ranked's: its player plays with any controller */
int os_sets_hooked(void);
/* and one put in by hand. rt_native only carries the function to rt_hook_function: NOT an address the game can call */
static inline u64 rt_native(GuestFn *fn, const char *name) { (void)name; return (u64)(uintptr_t)fn; }
u64 rt_hook_function(u64 target, u64 replace);           /* a callable address of the original, or 0 */

u64 rt_now_ns(void);                                     /* a clock of the PC's */
u64 os_game_tick(void);                                  /* the game's own (nn::os::GetSystemTick), 19200000 a second */
u64 present_frames(void);                                /* the pictures shown so far (display.c) */
double rb_other_heard_ago(void);                         /* ms since the other game's rollback was heard; 1e12: never */
u64 os_hash40(const char *s);                            /* the game's: a name's CRC-32, its length over it */
static inline u64 fight_hash40(const char *s) { return os_hash40(s); }

/* This runtime's log is stdout, flushed line by line */
int os_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* (nnhid.c, at each poll of this PC's first controller, before a recording or the rollback has it) what the pages of a set take */
void os_pads(u32 id, u64 *buttons, int *lx, int *ly, int *rx, int *ry, unsigned *lt, unsigned *rt);
/* A set's fight whose other player isn't heard (rb_rollback.c, the game's thread; nothing without sets).
 * os_fight_waits: silent_ms: since their last pads (-1 not known, or no longer waited for); stands: the game's thread is held for them,
 * so the last picture is shown again and the window with OK gets the pad from here. os_fight_left: 1: they are waited for no longer */
void os_fight_waits(long long silent_ms, int stands);
int os_fight_left(void);
#endif
