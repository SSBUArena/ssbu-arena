/* nn::os threading and synchronisation on top of Win32.
 *
 * Guest synchronisation objects (MutexType, EventType, ...) are opaque here:
 * each one is identified by its guest address and backed by a host object
 * kept in a side table, so the guest layout never has to be known. */
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <malloc.h>
#include <windows.h>
#include "runtime.h"
#include "hostrt.h"
#include "r1_limits.h"
/* L1 round 3, TEST ONLY: guest sync calls during the SSBU_L1_TRACE window (display.c) */
#ifdef _WIN32
int display_l1_trace(void); double display_l1_ms(void); const char *guest_thread_name_of(unsigned long tid);
#else
int display_l1_trace(void); double display_l1_ms(void); const char *guest_thread_name_of(DWORD tid);
#endif
#define L1O(what, key) do { if (display_l1_trace()) { const char *n_ = guest_thread_name_of(GetCurrentThreadId()); printf("l1-trace: %+8.2f %-26s lr %09llx %s %llx%c", display_l1_ms(), n_ ? n_ : "?", (unsigned long long)c->x[30], what, (unsigned long long)(key), 10); } } while (0)

#define A0 (c->x[0])
#define A1 (c->x[1])
#define A2 (c->x[2])
#define A3 (c->x[3])
#define A4 (c->x[4])
#define RET(v) (c->x[0] = (uint64_t)(v))
#define TICK_HZ 19200000ULL

typedef struct Obj {
    uint64_t key;
    struct Obj *next;
    char fc_in;                              /* (rollback 8 ms) in the list of objects with a host fiber (os_r1_fibers) */
    char fin;                                /* (stability phase) a guest fiber finalized with the ring on: left out of os_r1_fibers */
    CRITICAL_SECTION cs;
    CONDITION_VARIABLE cv;
    int signaled, autoclear;                 /* events */
    int count, max;                          /* semaphores */
    uint64_t *buf, cap, len, head;           /* message queues */
    HANDLE thread;                           /* threads */
    uint64_t fn, arg, stack, stack_size, name;
    int priority, finished;
    void *fiber;                             /* fibers */
    uint64_t tp;                             /* fibers: thread block (tpidr) of the host thread that runs the fiber now */
    int ideal_core, core_set;                /* threads: nn::os ideal core and affinity mask as the game set them */
    uint64_t core_mask;
    uint64_t target, user;                   /* multi-wait holders */
    struct Obj *holders[64];                 /* multi-wait */
    int holder_count;
    Ctx *fctx;                               /* fibers: the guest context of the fiber (R1 save / restore) */
    volatile DWORD run_tid;                  /* fibers: host thread running it now, 0 = switched away (R1) */
    void *fls_fiber;                         /* (R2) the host fiber that was switched away when `fls` was noted */
    void *fls;                               /* fibers: the fighter runtime's per-fiber block (FLS slot g_r1_fls_idx) when it last switched away (R1) */
    int is_pthread, detached;                /* pthread_create threads: joinable / detached */
    uint64_t retval;                         /* pthread_create threads: start routine's result, for pthread_join */
    DWORD rw_owner;                          /* reader/writer locks: host thread holding the write lock, 0 = none */
    int rw_readers, rw_wcount, rw_wreads;    /* reader/writer locks: readers, write recursion, reads taken by the writer */
    volatile LONG64 nsig, nreset;            /* events / condition variables: signals and re-inits so far (os_wait_report) */
    volatile ULONGLONG sig_ms;               /* GetTickCount64 of the last signal */
    volatile DWORD sig_tid; uint64_t sig_lr; /* who gave it: host thread, guest return address (0 = host code) */
} Obj;

#define BUCKETS 65536
static Obj *g_table[BUCKETS];
extern int g_r1_keep_fibers;                           /* R1 (r1_state.c): set only with SSBU_R1 */
DWORD g_r1_fls_idx = 0xFFFFFFFF;                       /* R1: FLS slot of fighter_host.c's per-fiber block (from the map) */
static SRWLOCK g_table_lock = SRWLOCK_INIT;
volatile LONG g_obj_in;                                /* (crash phase) threads inside obj()'s locked part (r1_state.c unpark) */

/* Round 17 (P3 section 16): every lock / unlock / event call of every guest thread came through this look-up, which
 * took ONE process-wide lock exclusively. Records are never removed and a record's key and next pointer never change
 * once it is in the table, so a look-up can walk the bucket without the lock; only a miss takes the lock (and looks
 * again under it). SSBU_OBJ_LOCKFREE=0: the lock at every look-up, as before. */
/* (rb-8ms round 8, 14/11) default 1: the PMC profile of the main thread (r8_pmc_tc4) had obj() + the SRW lock at ~3% of the real pass
 * (every guest mutex lock / unlock of every thread through one exclusive lock and g_obj_in); TaC n3 (r8_hm) 7.98 -> 7.88 */
#define OBJ_LOCKFREE_DEFAULT 1
static int g_obj_lf = -1;
static Obj *obj(uint64_t key) {
    unsigned h = (unsigned)((key >> 3) * 2654435761u) & (BUCKETS - 1);
    if (g_obj_lf < 0) { const char *e = getenv("SSBU_OBJ_LOCKFREE"); g_obj_lf = e && e[0] ? atoi(e) != 0 : OBJ_LOCKFREE_DEFAULT; }
    if (g_obj_lf) {
        Obj *f = *(Obj *volatile *)&g_table[h];
        while (f && f->key != key) f = f->next;
        if (f) return f;
    }
    InterlockedIncrement(&g_obj_in);                  /* (crash phase) r1_state.c unpark: a thread suspended in here owns the lock */
    AcquireSRWLockExclusive(&g_table_lock);
    Obj *o = g_table[h];
    while (o && o->key != key) o = o->next;
    if (!o) {
        o = calloc(1, sizeof *o);
        o->key = key;
        InitializeCriticalSection(&o->cs);
        InitializeConditionVariable(&o->cv);
        o->next = g_table[h];
        InterlockedExchangePointer((void *volatile *)&g_table[h], o);      /* published complete */
    }
    ReleaseSRWLockExclusive(&g_table_lock);
    InterlockedDecrement(&g_obj_in);
    return o;
}
/* Forget an object so a new one created at the same address starts clean. */
static void obj_reset(uint64_t key) {
    Obj *o = obj(key);
    EnterCriticalSection(&o->cs);
    o->nreset++;
    o->signaled = o->autoclear = o->count = o->max = 0;
    o->len = o->head = 0;
    o->holder_count = 0;
    o->rw_owner = 0; o->rw_readers = o->rw_wcount = o->rw_wreads = 0;
    LeaveCriticalSection(&o->cs);
}

static DWORD ns_to_ms(int64_t ns) { return ns <= 0 ? 0 : (DWORD)((ns + 999999) / 1000000); }

/* nn::os::SleepThread takes nanoseconds and the console's timer is good to a few microseconds. Sleep() counts whole
 * milliseconds on a 1 ms (or 15.6 ms) grid, so the wait runs on a high-resolution waitable timer (100 ns units,
 * Windows 10 1803 and later); Sleep() is only the fallback. A zero or negative span yields, as on the console. */
static __declspec(thread) HANDLE timer;               /* (file scope: thread_handles_cleanup closes it when the guest thread ends) */
static __declspec(thread) int no_timer;
static void sleep_ns(int64_t ns) {
    LARGE_INTEGER due;
    if (ns <= 0) { SwitchToThread(); return; }
    if (!timer && !no_timer) {
        timer = CreateWaitableTimerExW(NULL, NULL, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
        if (!timer) no_timer = 1;
    }
    due.QuadPart = -((ns + 99) / 100);
    /* Session 8 (track V), SSBU_SLEEP_LOG=1: a line for every sleep that lasted 2 ms longer than asked (first 200). */
    static int lg = -1; static LONG nl;
    if (lg < 0) lg = getenv("SSBU_SLEEP_LOG") && atoi(getenv("SSBU_SLEEP_LOG"));
    LARGE_INTEGER q0, q1, fq;
    if (lg) QueryPerformanceCounter(&q0);
    if (!timer || !SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) Sleep(ns_to_ms(ns));
    else WaitForSingleObject(timer, INFINITE);
    if (lg) {
        extern long long nvn_front_frame_next(void);
        QueryPerformanceCounter(&q1); QueryPerformanceFrequency(&fq);
        double ms = (double)(q1.QuadPart - q0.QuadPart) * 1000.0 / (double)fq.QuadPart, asked = (double)ns / 1e6;
        {   /* per thread and frame: how many sleeps, asked and slept in all; a line when a frame after 1900 had over 8 ms of them */
            static __declspec(thread) long long fr0, cnt, zero; static __declspec(thread) double a_sum, s_sum, a_max; static LONG nf;
            long long fr = nvn_front_frame_next();
            if (fr != fr0) {
                if (fr0 > 1900 && s_sum > 8.0 && InterlockedIncrement(&nf) <= 300) printf("sleep_log: frame %lld, thread %lu: %lld sleeps in the frame, asked %.3f ms in all (longest asked %.3f), slept %.3f ms\n", fr0, GetCurrentThreadId(), cnt, a_sum, a_max, s_sum);
                fr0 = fr; cnt = 0; a_sum = s_sum = a_max = 0;
            }
            cnt++; a_sum += asked; s_sum += ms; if (asked > a_max) a_max = asked;
        }
        if (ms > asked + 2.0 && InterlockedIncrement(&nl) <= 600) { printf("sleep_log: frame %lld, thread %lu: asked %.3f ms, slept %.3f ms (%s)\n", nvn_front_frame_next(), GetCurrentThreadId(), asked, ms, timer ? "high-resolution timer" : "Sleep"); fflush(stdout); }
    }
}

/* nn::os thread priorities run from 0 (highest) to 31 (lowest), 16 is the default; the application's main thread
 * starts at the priority of its NPDM (44 - 28 = 16 in nn::os terms). Windows has seven levels per process class:
 * the order is kept, the spacing is not. */
#define OS_DEFAULT_PRIORITY 16
#define OS_DEFAULT_CORE 0                    /* main.npdm: default core id 0 */
/* Console scheduling model, OPT-IN: SSBU_OS_CONSOLE_CORES=1 (bounded round 2026-10-09). What the game asks of nn::os in a
 * match (os_thread_report, the list at the end of every run): every thread is created on ONE core of the console's
 * three (mask 1, 2 or 4) except four with mask 7, at the priorities 1, 8, 9, 15, 16, 23 and 31, and the console runs on
 * each core only the highest-priority ready thread of that core. With the switch on:
 *   - three host processors stand for the console's cores 0..2 and every guest thread's affinity is its nn::os core mask
 *     mapped onto them (set at StartThread and at every SetThreadCoreMask), so two threads the console keeps on one core
 *     never run at the same time here either;
 *   - six priority levels instead of five (<= 4, 5..8, 9..15, 16, 17..27, 28..31), Windows' dynamic priority boost off:
 *     the order of the seven values the game uses is kept except 9 against 15;
 *   - GetCurrentCoreNumber / GetCurrentProcessorNumber answer the core the thread is really on.
 * NOT the console's scheduler all the same: Windows time-slices equal priorities, other processes of the PC take the
 * three processors too, and host-side threads (graphics driver, audio device, movie decoding) are not part of it.
 * Off by default: three pinned processors on a busy PC cost frame rate (measured in the round: see R6_fake_audit.md). */
static int g_cc = -1;
static DWORD_PTR g_cc_core[3];
static int console_cores(void) {
    if (g_cc < 0) {
        int n = 0, on = 0;
        if (getenv("SSBU_OS_CONSOLE_CORES")) {
            DWORD_PTR proc = 0, sys = 0;
            GetProcessAffinityMask(GetCurrentProcess(), &proc, &sys);
            for (int b = (int)(sizeof(DWORD_PTR) * 8) - 1; b >= 0 && n < 3; b--)      /* from the top, every second processor: not two hardware threads of one core */
                if (proc >> b & 1) { g_cc_core[n++] = (DWORD_PTR)1 << b; b--; }
            on = n == 3;
            printf("nn::os: console core model %s (SSBU_OS_CONSOLE_CORES): host processor masks %llx %llx %llx for cores 0 1 2\n", on ? "ON" : "NOT possible (fewer than 3 usable processors)",
                   (unsigned long long)g_cc_core[0], (unsigned long long)g_cc_core[1], (unsigned long long)g_cc_core[2]);
        }
        g_cc = on;
    }
    return g_cc;
}
static void apply_sched(HANDLE h, uint64_t core_mask) {
    DWORD_PTR m = 0;
    if (!console_cores() || !h) return;
    for (int i = 0; i < 3; i++) if (core_mask >> i & 1) m |= g_cc_core[i];
    SetThreadAffinityMask(h, m ? m : g_cc_core[0]);
    SetThreadPriorityBoost(h, TRUE);
}
static int host_priority(int prio) {
    if (console_cores()) {
        if (prio <= 4) return THREAD_PRIORITY_TIME_CRITICAL;
        if (prio <= 8) return THREAD_PRIORITY_HIGHEST;
    }
    if (prio <= 4) return THREAD_PRIORITY_HIGHEST;
    if (prio <= 15) return THREAD_PRIORITY_ABOVE_NORMAL;
    if (prio == 16) return THREAD_PRIORITY_NORMAL;
    if (prio <= 27) return THREAD_PRIORITY_BELOW_NORMAL;
    return THREAD_PRIORITY_LOWEST;
}

/* ---------------------------------------------------------------- threads */
static __declspec(thread) uint64_t t_thread;          /* guest ThreadType* of the running thread */
/* (2026-12-23, rollback crash in the game's allocator) each guest thread's nn::os TLS slots. A slot can hold a pointer into game memory:
 * the allocator keeps each thread's block cache in one, made at the thread's first allocation. A rollback to a state from before that
 * took the cache away and left the pointer (nu::GraphicsDevice::Update: c0000005 in f_7103929760 at its next free). So the ring saves and
 * restores the slots (r1_state.c tls_save / tls_load), and they are not thread-local themselves: another thread reaches them by the
 * thread's place in g_threads (os_guest_tls), also after that thread ended. A thread without a place has its own, not restored. */
static uint64_t g_tls_tab[GT_MAX][64];
static __declspec(thread) uint64_t *t_tlsp;           /* this thread's slots */
static volatile LONG g_tls_top;                       /* slots ever handed out: the highest + 1 */
static __attribute__((noinline)) uint64_t *tls_mine(void) {      /* (not inlined: as fiber_cur, below) */
    __asm__ volatile("" ::: "memory");
    if (!t_tlsp && !(t_tlsp = calloc(64, sizeof *t_tlsp))) guest_trap("nn::os TLS: no memory for a thread's slots", 0);
    return t_tlsp;
}
uint64_t *os_guest_tls(int i) { return i < 0 ? tls_mine() : i < GT_MAX ? g_tls_tab[i] : NULL; }      /* of guest thread i (guest_thread_info), -1: of the calling thread */
int os_tls_top(void) { return (int)g_tls_top; }
static volatile LONG g_threads_n;
int os_guest_threads_made(void) { return (int)g_threads_n; }      /* in this session, also those that ended (rb_rollback.c rbg_desync_facts) */
static uint64_t g_tls_dtor[64];                       /* guest destructor of each slot, 0 = none */
static volatile LONG g_tls_used[64];
static void tls_run_destructors(Ctx *c);
static void pkey_run_destructors(Ctx *c);
static __declspec(thread) uint64_t t_fiber;           /* guest FiberType* currently running, 0 if none */
static __declspec(thread) void *t_thread_fiber;       /* host fiber of the thread itself */
/* A fiber can be resumed by another host thread than the one it left. The compiler computes the address of a thread
 * variable once per function and keeps it across calls, so after a SwitchToFiber or a guest call (which can switch)
 * the old thread's variables would be read and written: fiber_main then switched to the OLD thread's own fiber, whose
 * stack continued on the wrong thread until its thread function returned there - a TaskWorker "finished" and the game
 * waited for it forever (Linux build, frozen after 15 minutes of play, 2026-10-14). These accessors are not inlined
 * and the empty asm keeps the compiler from treating them as pure, so every use reads the running thread's own copy. */
static __attribute__((noinline)) uint64_t fiber_cur(void) { __asm__ volatile("" ::: "memory"); return t_fiber; }
static __attribute__((noinline)) void fiber_set_cur(uint64_t f) { __asm__ volatile("" ::: "memory"); t_fiber = f; }
static __attribute__((noinline)) void *thread_fiber(void) {
    __asm__ volatile("" ::: "memory");
    if (!t_thread_fiber) t_thread_fiber = ConvertThreadToFiber(NULL);
    return t_thread_fiber;
}
static uint8_t g_main_thread[0x400];
uint64_t os_main_thread_type(void) { return (uint64_t)(uintptr_t)g_main_thread; }   /* boot.c: stored at thread block +0x1f8, as [sdk 0x3349dc] does */
uint64_t g_main_stack_base, g_main_stack_size;        /* set by boot.c */
static volatile LONG g_thread_count;

/* (Arena perf) guest stacks and TLS blocks made here are write-watched on Windows: they are extras of the rollback ring
 * (r1_ring.c rgx_each: only the pages written since the last capture are compared) */
#ifdef _WIN32
#define OS_WW MEM_WRITE_WATCH
#else
#define OS_WW 0
#endif
static Ctx *new_ctx(uint64_t stack_top) {
    Ctx *c = _aligned_malloc(sizeof *c, 16);
    memset(c, 0, sizeof *c);
    c->x[31] = stack_top & ~15ull;
    c->tpidr = (uint64_t)r1_low_alloc(R1_PUT_SMALL, 0x10000, MEM_RESERVE | MEM_COMMIT | OS_WW, PAGE_READWRITE);      /* (Arena perf) OS_WW: the rollback ring asks which pages were written */
    return c;
}

/* Every guest thread's context, so a report can say where each one is. */
static struct { Obj *o; Ctx *c; int stale; volatile DWORD tid; } g_threads[GT_MAX];      /* (R3 lwr) stale: an older run of the same thread object (started again); (round 9) tid: the host thread id of this run */
static volatile LONG g_threads_n;

void dump_guest_threads(FILE *out) {
    fprintf(out, "\nguest threads (last function entered, link register):\n");
    for (int i = 0; i < g_threads_n && i < GT_MAX; i++) {
        Obj *o = g_threads[i].o;
        Ctx *c = g_threads[i].c;
        fprintf(out, "  %-20s %s  f_%llx  lr=%llx  %s%s (from %llx)\n", o->name ? (const char *)(uintptr_t)o->name : "?",
                o->finished ? "finished" : "running ", (unsigned long long)c->fn, (unsigned long long)c->x[30],
                c->in_import ? "in " : "", c->in_import ? c->in_import : "guest code", (unsigned long long)c->import_from);
    }
}

#ifndef _WIN32
/* Freeze report (nvn_vk_wd.c): every guest thread, the host import it is blocked in, and the state of the nn::os object
 * its first argument names (looked up without creating one). A worker thread listed as "finished" that should run
 * forever, or a wait on an object that is signaled, points at the cause. */
static Obj *obj_peek(uint64_t key);                   /* below (R1): a look-up without the table lock */
void os_wait_report(FILE *out) {
    fprintf(out, "  guest threads (blocking import, its first argument, the state of that nn::os object):\n");
    for (int i = 0; i < g_threads_n && i < GT_MAX; i++) {
        Obj *o = g_threads[i].o;
        Ctx *c = g_threads[i].c;
        if (!o || !c) continue;
        fprintf(out, "    %-28s %s f_%llx lr=%llx %s x0=%llx", o->name ? (const char *)(uintptr_t)o->name : "?", o->finished ? "FINISHED" : "running ",
                (unsigned long long)c->fn, (unsigned long long)c->x[30], c->in_import ? c->in_import : "(guest code)", (unsigned long long)c->x[0]);
        Obj *w = !o->finished && c->in_import && c->x[0] > 0x10000 ? obj_peek(c->x[0]) : NULL;
        if (w) fprintf(out, " -> signaled %d autoclear %d count %d", w->signaled, w->autoclear, w->count);
        fputc('\n', out);
    }
}
#endif

/* (R3 lwr, runs lwr5..lwr13: "NetSystem" never at a wait for the rollback ring's base state) a ThreadType started again (the
 * game's NetSystem thread, each time a Local Wireless session starts) is the same object: its older slot kept the finished
 * run's context with the NEW run's thread handle, a context that never changes again (guest code, no import) paired with a
 * live thread. The older slots of the object are stale from then on: no handle is given out for them. */
static void thread_slots_stale(Obj *o, LONG slot) { for (LONG j = 0; j < slot && j < GT_MAX; j++) if (g_threads[j].o == o) g_threads[j].stale = 1; }
/* (26/12) threads let go (os_StartThread / pthread_create) and threads that took their place: between the two a new thread runs and no list
 * shows it. The rollback's hold waits for it (r1_state.c th_more); a thread at a wait is never between the two for another one. */
static volatile LONG g_th_began, g_th_there;
int os_threads_starting(long *began) { LONG b = g_th_began; if (began) *began = b; return (int)(b - g_th_there); }      /* how many are between the two; *began: let go so far */
/* a guest thread that starts takes the next place (on that thread) */
static void thread_register(Obj *o, Ctx *c) {
    LONG slot = InterlockedIncrement(&g_threads_n) - 1;
    if (slot < GT_MAX) { t_tlsp = g_tls_tab[slot]; g_threads[slot].tid = GetCurrentThreadId(); _ReadWriteBarrier(); g_threads[slot].o = o; g_threads[slot].c = c; }
    if (slot == GT_MAX * 3 / 4) printf("guest threads: %d made in this session, places for %d: restart the game before long\n", (int)slot, GT_MAX);
    if (slot == GT_MAX) printf("guest threads: all %d places are used: the threads made from now on are NOT held by the rollback: restart the game\n", GT_MAX);
    thread_slots_stale(o, slot);
    InterlockedIncrement(&g_th_there);
}
/* hitch.c (SSBU_HITCH): guest thread i -> context, name, host handle; 0 past the end. */
int guest_thread_info(int i, Ctx **c, const char **name, HANDLE *h) {
    if (i < 0 || i >= g_threads_n || i >= GT_MAX || !g_threads[i].o || !g_threads[i].c) return 0;
    *c = g_threads[i].c; *name = g_threads[i].o->name ? (const char *)(uintptr_t)g_threads[i].o->name : NULL; *h = g_threads[i].o->finished || g_threads[i].stale ? NULL : g_threads[i].o->thread;
    return 1;
}
/* (round 9) SSBU_TIDCACHE (default 1, 0 = off): the host thread id of guest thread i (the one guest_thread_info just gave handle h for)
 * without a system call: GetThreadId is NtQueryInformationThread (~0.4 us in the kernel), and the holds / captures / loads asked it
 * for every guest thread each time (~25 per hold, ~100 per load: rb8ms/sysstack.py). Each run records its own id when it starts
 * (thread_main / pthread_main); a handle guest_thread_info gives (not finished, not stale) is that run's thread. 0 id: asked. */
static int g_tidcache = -1;
DWORD guest_thread_tid(int i, HANDLE h) {
    if (g_tidcache < 0) { const char *e = getenv("SSBU_TIDCACHE"); g_tidcache = !(e && e[0] == '0'); }
    if (g_tidcache && i >= 0 && i < GT_MAX && i < g_threads_n && g_threads[i].tid && g_threads[i].o && h == g_threads[i].o->thread) return g_threads[i].tid;
    return h ? GetThreadId(h) : 0;
}
void hitch_cur_ctx(Ctx *c);
/* Name of the guest thread running on host thread `tid`, or NULL (nvn_gl.c: CPU time per thread, P3). */
const char *guest_thread_name_of(DWORD tid) {
    if (g_tidcache < 0) { const char *e = getenv("SSBU_TIDCACHE"); g_tidcache = !(e && e[0] == '0'); }
    if (g_tidcache) {                                 /* (round 9) the ids each run recorded: a live run's id is unique (its handle is open) */
        for (int i = 0; i < g_threads_n && i < GT_MAX; i++) {
            Obj *o = g_threads[i].o;
            if (o && o->thread && !g_threads[i].stale && g_threads[i].tid == tid) return o->name ? (const char *)(uintptr_t)o->name : "?";
        }
        for (int i = 0; i < g_threads_n && i < GT_MAX; i++) if (!g_threads[i].tid) { Obj *o = g_threads[i].o;      /* (a run not recorded yet: asked) */
            if (o && o->thread && GetThreadId(o->thread) == tid) return o->name ? (const char *)(uintptr_t)o->name : "?"; }
        return NULL;
    }
    for (int i = 0; i < g_threads_n && i < GT_MAX; i++) {
        Obj *o = g_threads[i].o;
        if (o && o->thread && GetThreadId(o->thread) == tid) return o->name ? (const char *)(uintptr_t)o->name : "?";
    }
    return NULL;
}

/* (0.2.65) the per-thread Windows handles a guest thread made for itself (sleep_ns's high-resolution timer, nvn_gl.c gl_run's
 * done-event) are closed when it ends: before, each thread that came and went left them open (a room restarts the NetSystem
 * thread). Called last on that host thread, after the TLS destructors (guest code: it may still sleep or wait for the render
 * thread); nothing on it uses them after. Both are reset, so a later use would only make them again, as on first use.
 * The rollback ring never brings an ended thread back (r1_state.c restores a thread only while it is held at a wait; once its
 * host thread ended there is nothing to restore), and these are host handles outside the guest memory the ring saves.
 * SSBU_THREAD_HANDLE_CLEANUP=0: left open, as before. */
static int g_th_cleanup = -1;
void nvn_gl_thread_cleanup(void);
static void thread_handles_cleanup(void) {
    if (g_th_cleanup < 0) { const char *e = getenv("SSBU_THREAD_HANDLE_CLEANUP"); g_th_cleanup = !(e && e[0] == '0'); }
    if (!g_th_cleanup) return;
    if (timer) { CloseHandle(timer); timer = NULL; }
    no_timer = 0;
    nvn_gl_thread_cleanup();
}

static DWORD WINAPI thread_main(LPVOID arg) {
    Obj *o = arg;
    t_thread = o->key;
    { void display_perf_thread(void); display_perf_thread(); }      /* track V session 14: the game's threads on the performance cores of a hybrid CPU (display.c; SSBU_PCORES=0 off) */
    Ctx *c = new_ctx(o->stack + o->stack_size);
    wr64(c->tpidr + 0x1f8, o->key);                   /* Horizon thread-local region: the ThreadType pointer lives at +0x1f8 */
    thread_register(o, c);
    c->x[0] = o->arg;
    trace_printf("--- thread %llx started (entry %llx, name %s)\n", (unsigned long long)o->key, (unsigned long long)o->fn,
                 o->name ? (const char *)(uintptr_t)o->name : "?");
    fp_look("its start");                             /* (hostrt.c) a new thread: Windows gives the usual mode, Linux its maker's */
    call_guest(c, o->fn);
    pkey_run_destructors(c);                          /* pthread keys a plugin's Rust std made on this game thread */
    tls_run_destructors(c);
    thread_handles_cleanup();                         /* (0.2.65) last on this host thread: its own timer / event closed */
    trace_printf("--- thread %llx finished\n", (unsigned long long)o->key);
    EnterCriticalSection(&o->cs);
    o->finished = 1;
    WakeAllConditionVariable(&o->cv);
    LeaveCriticalSection(&o->cs);
    return 0;
}

/* (Arena perf) every guest stack handed to a thread or a fiber (r1_ring.c write-watches them: stores relative to the SP
 * carry no page mark). Kept for good (a stack's memory may be reused: asking about it then is harmless). */
static struct { uint64_t lo, n, key; } g_r1_stk[R1_STK_MAX]; static int g_r1_nstk; static SRWLOCK g_r1_stk_lock = SRWLOCK_INIT;      /* key: the thread whose own stack it is (0: a fibre's) */
static void r1_stack_note_k(uint64_t lo, uint64_t n, uint64_t key);
static void r1_stack_note(uint64_t lo, uint64_t n) { r1_stack_note_k(lo, n, 0); }
static void r1_stack_note_k(uint64_t lo, uint64_t n, uint64_t key) {
    if (!lo || !n) return;
    AcquireSRWLockExclusive(&g_r1_stk_lock);
    int i; for (i = 0; i < g_r1_nstk; i++) if (g_r1_stk[i].lo == lo) { if (n > g_r1_stk[i].n) g_r1_stk[i].n = n; g_r1_stk[i].key = key; break; }
    if (i == g_r1_nstk && g_r1_nstk == R1_STK_MAX) { static int said; if (!said++) printf("r1: more than %d guest stacks: the stores to the new ones are NOT tracked by the rollback\n", R1_STK_MAX); }
    if (i == g_r1_nstk && g_r1_nstk < R1_STK_MAX) { g_r1_stk[i].lo = lo; g_r1_stk[i].n = n; g_r1_stk[i].key = key; g_r1_nstk++; }
    ReleaseSRWLockExclusive(&g_r1_stk_lock);
}
void os_r1_stacks(void (*cb)(uint64_t lo, uint64_t n)) {
    AcquireSRWLockShared(&g_r1_stk_lock); for (int i = 0; i < g_r1_nstk; i++) cb(g_r1_stk[i].lo, g_r1_stk[i].n); ReleaseSRWLockShared(&g_r1_stk_lock);
}
/* (round 15) the same list with each stack's place in it (stable: entries are only added or updated) and, for a thread's own stack, that
 * thread's handle while it runs (NULL for a fibre's stack or a thread not started / finished): r1_ring.c SSBU_RB_STKSKIP */
static Obj *obj_peek(uint64_t key);
void os_r1_stacks_ex(void (*cb)(int idx, uint64_t lo, uint64_t n, HANDLE h)) {
    AcquireSRWLockShared(&g_r1_stk_lock);
    for (int i = 0; i < g_r1_nstk; i++) { HANDLE h = NULL; if (g_r1_stk[i].key) { Obj *o = obj_peek(g_r1_stk[i].key); if (o && o->thread && !o->finished && o->stack == g_r1_stk[i].lo) h = o->thread; }
        cb(i, g_r1_stk[i].lo, g_r1_stk[i].n, h); }
    ReleaseSRWLockShared(&g_r1_stk_lock);
}
static void os_CreateThread(Ctx *c) {                 /* (ThreadType*, fn, arg, stack, stackSize, priority[, core]) */
    Obj *o = obj(A0);
    r1_stack_note_k(A3, A4, A0);
    o->fn = A1; o->arg = A2; o->stack = A3; o->stack_size = A4; o->priority = (int)c->x[5];
    o->finished = 0; o->thread = NULL; o->name = 0;
    o->ideal_core = OS_DEFAULT_CORE; o->core_mask = 1ull << OS_DEFAULT_CORE; o->core_set = 1;
    RET(0);
}
static void os_CreateThreadOnCore(Ctx *c) {           /* (ThreadType*, fn, arg, stack, stackSize, priority, idealCore) */
    uint64_t t = A0;
    int core = (int)c->x[6];
    os_CreateThread(c);
    if (core >= 0 && core < 64) { Obj *o = obj(t); o->ideal_core = core; o->core_mask = 1ull << core; }
}
/* Evidence for the audit rows "nn::os objects" / "thread scheduling" (bounded round 2026-10-09): every thread the game
 * starts, with the nn::os arguments it was given, and every later change of priority or core mask. Printed at the end
 * of a run by os_thread_report (hostrt.c report_and_exit). */
static char g_oslog[24000];
static volatile LONG g_oslog_n, g_oslog_lock;
static void oslog(const char *fmt, ...) {
    char line[320];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    if (n >= (int)sizeof line) n = (int)sizeof line - 1;
    while (InterlockedCompareExchange(&g_oslog_lock, 1, 0)) YieldProcessor();
    if (g_oslog_n + n < (LONG)sizeof g_oslog - 1) { memcpy(g_oslog + g_oslog_n, line, (size_t)n); g_oslog_n += n; }
    g_oslog_lock = 0;
}
/* Track R1 (r1_state.c, SSBU_R1 only): every emulated object's waitable state (event flag, semaphore count, queue
 * length), to compare a save point with a restore point. Reads without the objects' locks (diagnostic). */
void os_r1_objs(void (*cb)(uint64_t key, int signaled, int count, uint64_t len, uint64_t thread, uint64_t stack, uint64_t stack_size)) {
    for (int h = 0; h < BUCKETS; h++)
        for (Obj *o = g_table[h]; o; o = o->next)
            cb(o->key, o->signaled, o->count, o->len, (uint64_t)(uintptr_t)o->thread | (uint64_t)(uintptr_t)o->fiber, o->thread ? o->stack : 0, o->thread ? o->stack_size : 0);
}
/* R1: every fiber that has run: its guest context and stack */
/* (R2 round 3) the objects that have a host fiber are cached in table order: the full walk of the 65,536 buckets cost
 * ~0.15 ms per call, 3 calls per ring capture. The cache is rebuilt when a fiber is made or handed back (g_fib_gen). */
static volatile LONG g_fib_gen = 1; static LONG g_fib_cgen; static Obj **g_fib_c; static int g_fib_cn, g_fib_ccap;
/* (rollback 8 ms) the list kept up to date instead of rebuilt: the game makes a fiber in most frames, so each frame's first call
 * walked the 65,536 buckets. An object once in the list stays (the callers skip those without a fiber); an old array is never freed:
 * a held thread may be inside fib_note while main reads. SSBU_RB_FIBLIST=0: the rebuild. */
static volatile LONG g_fib_clock; static int g_fib_cinc;
static void fib_note(Obj *o) {
    if (!g_fib_cinc || o->fc_in) { InterlockedIncrement(&g_fib_gen); return; }
    while (InterlockedCompareExchange(&g_fib_clock, 1, 0)) YieldProcessor();
    if (!o->fc_in) {
        if (g_fib_cn >= g_fib_ccap) { int nc = g_fib_ccap ? g_fib_ccap * 2 : 4096; Obj **na = malloc((size_t)nc * sizeof *na); if (g_fib_cn) memcpy(na, g_fib_c, (size_t)g_fib_cn * sizeof *na); MemoryBarrier(); g_fib_c = na; g_fib_ccap = nc; }
        g_fib_c[g_fib_cn] = o; MemoryBarrier(); g_fib_cn++; o->fc_in = 1;
    }
    g_fib_clock = 0;
}
void os_r1_fibers_inc_on(void) {                        /* r1_state.c, at the ring's start (threads held): the list as it is, kept from now on */
    if (g_fib_cinc) return;
    { const char *e = getenv("SSBU_RB_FIBLIST"); if (e && e[0] == '0') return; }
    while (InterlockedCompareExchange(&g_fib_clock, 1, 0)) YieldProcessor();
    g_fib_cn = 0;
    for (int h = 0; h < BUCKETS; h++)
        for (Obj *o = g_table[h]; o; o = o->next)
            if (o->fiber) { if (g_fib_cn >= g_fib_ccap) { int nc = g_fib_ccap ? g_fib_ccap * 2 : 4096; Obj **na = malloc((size_t)nc * sizeof *na); if (g_fib_cn) memcpy(na, g_fib_c, (size_t)g_fib_cn * sizeof *na); g_fib_c = na; g_fib_ccap = nc; } g_fib_c[g_fib_cn++] = o; o->fc_in = 1; }
    g_fib_cinc = 1;
    g_fib_clock = 0;
}
void os_r1_fibers(void (*cb)(uint64_t key, Ctx *c, uint64_t stack, uint64_t stack_size, void *fiber)) {
    if (!g_fib_cinc && g_fib_cgen != g_fib_gen) {
        LONG gen = g_fib_gen; g_fib_cn = 0;
        for (int h = 0; h < BUCKETS; h++)
            for (Obj *o = g_table[h]; o; o = o->next)
                if (o->fiber) { if (g_fib_cn >= g_fib_ccap) { g_fib_ccap = g_fib_ccap ? g_fib_ccap * 2 : 256; g_fib_c = realloc(g_fib_c, (size_t)g_fib_ccap * sizeof *g_fib_c); } g_fib_c[g_fib_cn++] = o; }
        g_fib_cgen = gen;
    }
    for (int i = 0; i < g_fib_cn; i++) { Obj *o = g_fib_c[i]; if (o->fiber && !o->fin) cb(o->key, o->fctx, o->stack, o->stack_size, o->fiber); }
}
/* (0.2.51, field crashes 17/11: DeleteFiber of a fiber deleted before) r1_ring.c fib_reap_pick, threads held: the ring's reaper is
 * about to delete host fiber f. A fiber object finalized inside a rollback session keeps its host fiber pointer (fin 1: left out of
 * os_r1_fibers, so the reaper is free to take it), and after the session fib_init / fib_finalize handed that dead pointer to the
 * out-of-session deleter (0.2.50): deleted twice. Such objects forget the pointer here. Returns how many did. */
int os_r1_fiber_reaped(void *f) {
    int n = 0;
    if (g_fib_cinc) { Obj **a = g_fib_c; int cn = g_fib_cn; for (int i = 0; i < cn; i++) { Obj *o = a[i]; if (o->fin && o->fiber == f) { o->fiber = NULL; n++; } } }
    else for (int h = 0; h < BUCKETS; h++) for (Obj *o = *(Obj *volatile *)&g_table[h]; o; o = o->next) if (o->fin && o->fiber == f) { o->fiber = NULL; n++; }
    if (n) InterlockedIncrement(&g_fib_gen);
    return n;
}
void os_thread_report(FILE *out) {
    if (!g_oslog_n) return;
    fprintf(out, "nn::os threads of this run (priority 0 highest .. 31 lowest; cores 0..2 exist on the console):\n%.*s", (int)g_oslog_n, g_oslog);
}
static void os_StartThread(Ctx *c) {
    Obj *o = obj(A0);
    oslog("  start  %-28s entry %llx priority %2d ideal core %d mask %llx stack 0x%llx (called from %llx)\n", o->name ? (const char *)(uintptr_t)o->name : "?",
          (unsigned long long)o->fn, o->priority, o->ideal_core, (unsigned long long)o->core_mask, (unsigned long long)o->stack_size, (unsigned long long)c->x[30]);
    InterlockedIncrement(&g_thread_count);
    o->thread = CreateThread(NULL, (SIZE_T)256 << 20, thread_main, o, STACK_SIZE_PARAM_IS_A_RESERVATION | CREATE_SUSPENDED, NULL);
    if (o->thread) { SetThreadPriority(o->thread, host_priority(o->priority)); apply_sched(o->thread, o->core_mask); InterlockedIncrement(&g_th_began); ResumeThread(o->thread); }
}
/* boot.c, on the main guest thread before the game starts: main.npdm gives it core 0 and priority 44 - 28 = 16 */
void os_apply_main_sched(void) {
    if (!console_cores()) return;
    apply_sched(GetCurrentThread(), 1ull << OS_DEFAULT_CORE);
    SetThreadPriority(GetCurrentThread(), host_priority(OS_DEFAULT_PRIORITY));
}
static void os_WaitThread(Ctx *c) { Obj *o = obj(A0); if (o->thread) WaitForSingleObject(o->thread, INFINITE); }
static void os_DestroyThread(Ctx *c) { Obj *o = obj(A0); if (o->thread) { CloseHandle(o->thread); o->thread = NULL; } }
static void os_SetThreadName(Ctx *c) {               /* the guest string may be a temporary: keep a copy */
    char *copy = _strdup((const char *)(uintptr_t)A1);
    obj(A0)->name = (uint64_t)(uintptr_t)copy;
}
static void os_GetCurrentThread(Ctx *c) { RET(t_thread ? t_thread : (uint64_t)g_main_thread); }
static Obj *thread_obj(uint64_t key);
static void os_GetThreadPriority(Ctx *c) { RET((int64_t)thread_obj(A0 == (uint64_t)(uintptr_t)g_main_thread ? 0 : A0)->priority); }
static void os_ChangeThreadPriority(Ctx *c) {
    Obj *o = obj(A0);
    int old = o->priority;
    oslog("  change priority of %s: %d -> %d (called from %llx)\n", A0 == (uint64_t)(uintptr_t)g_main_thread ? "the main thread" : o->name ? (const char *)(uintptr_t)o->name : "?", old, (int)A1, (unsigned long long)c->x[30]);
    o->priority = (int)A1;
    if (o->thread) SetThreadPriority(o->thread, host_priority(o->priority));
    else if (A0 == (uint64_t)(uintptr_t)g_main_thread || A0 == t_thread) SetThreadPriority(GetCurrentThread(), host_priority(o->priority));
    RET((int64_t)old);
}
static void os_GetThreadId(Ctx *c) { Obj *o = obj(A0); RET(o->thread ? GetThreadId(o->thread) : GetCurrentThreadId()); }
void r1_unstick(double spun_ms, uint64_t lr, Ctx *c);      /* (rb-8ms) r1_ring.c */
uint64_t g_sub_obj;      /* (rb-8ms 13/11, SSBU_RB_JOBLOG) the render submission object (x19 of f_710384f460) seen while main waits in it */
static void os_YieldThread(Ctx *c) {
    static __declspec(thread) uint64_t y_lr; static __declspec(thread) ULONGLONG y_t0, y_last; static __declspec(thread) ULONGLONG y_done;
    ULONGLONG now = GetTickCount64();
    if (c->x[30] != y_lr || now - y_last > 20) { y_lr = c->x[30]; y_t0 = now; y_done = 0; }      /* a new streak of yields from one place */
    y_last = now;
    static uint64_t sub_lr; if (!sub_lr && g_game_build >= 0) sub_lr = GA(0x710384f4c8ull);      /* (issue #10: was a raw 13.0.4 address, never met on 13.0.2 / 13.0.5) */
    if (c->x[30] == sub_lr) g_sub_obj = c->x[19];
    if (now - y_t0 >= 50 && (!y_done || now - y_done >= 1000)) { y_done = now; r1_unstick((double)(now - y_t0), y_lr, c); }      /* (and again each second while it lasts) */
    SwitchToThread();
}
/* SSBU_MOVIE_LOG: the movie player's pre-roll loop [game 0x71036f27b4] sleeps 10 ms up to 125 times until its video
 * renderer holds more than 1 frame (+0xb0) and its audio renderer has filled more than 8 / 16 buffers (+0x110). */
static void movie_preroll_diag(Ctx *c) {
    static int on = -1, n;
    if (on < 0) on = getenv("SSBU_MOVIE_LOG") != NULL;
    if (!on || c->import_from != GA(0x71036f2814ULL) || (n++ % 25)) return;
    uint64_t p = c->x[21], vr = rd64(p + 0x58) ? rd64(rd64(p + 0x58)) : 0, ar = rd64(p + 0x68) ? rd64(rd64(p + 0x68)) : 0;
    printf("movie: pre-roll sleep %d (loop count %u of %u): video frames queued %lld", n, (unsigned)c->x[24], (unsigned)c->x[25], vr ? (long long)rd64(vr + 0xb0) : -1LL);
    if (ar) printf("; audio: filled %lld, accumulate %u, pool %d buffers of %d bytes (flush at %d), free %lld, pending outputs %lld, +0x40 %d", (long long)rd64(ar + 0x110), rd8(ar + 0x50), (int)rd32(ar + 0x44), (int)rd32(ar + 0x48), (int)rd32(ar + 0x4c),
        (long long)((rd64(ar + 0x78) - rd64(ar + 0x70)) / 0x40), (long long)((rd64(ar + 0x60) - rd64(ar + 0x58)) / 0x18), (int)rd32(ar + 0x40));
    printf("%c", 10);
}
/* (OpenSmash phase, from Rsoto95 ec9e39e) the game's network threads (NetSystem, Pia) waking from a sleep in a rollback match go on only
 * once the frame now on is final (rb_rollback.c rbg_net_thread_may_run), at most 100 ms: their work after a capture was undone by a load
 * while the packets they had taken were not given back. SSBU_RB_NET_GATE=0: off.
 * (25/11) SSBU_RB_NET_GATE_NEX=1 (option, default 0): NEX's transport threads ("TransportBufferThread(recv)" / "(send)") too. Not
 * needed with SSBU_ONLINE_NEX_REPLAY=1 (nnldn.c gives a NEX stream's bytes back after a load); a test of the other way. */
long long g_net_gate_n, g_net_gate_us, g_net_gate_to;
/* (29/12, SSBU_RB_GATE_OPEN, default 1; 0 = as before) A load brings each thread back to where its capture found it. When that was not this
 * sleep, the load waited for the thread and the thread, here, for a frame that cannot become final while the game stands in the load: both
 * until the 100 ms were over (72-89 ms, eight times in two matches Linux-Mac). r1_state.c ra_hold_restore opens the gate for that one thread:
 * what followed at the limit follows at once. */
static struct { void *volatile c; volatile LONG open; } g_net_gate_at[4]; long long g_net_gate_opened;
int os_net_gate_open(Ctx *c) {                     /* does this thread stand in the gate? Then it may go on */
    for (int i = 0; i < 4; i++) if (g_net_gate_at[i].c == (void *)c) { InterlockedExchange(&g_net_gate_at[i].open, 1); return 1; }
    return 0;
}
static Obj *obj_peek(uint64_t key);
static void net_thread_gate(Ctx *c) {
    static int on = -1; if (on < 0) { const char *e = getenv("SSBU_RB_NET_GATE"); on = !(e && e[0] == '0'); }
    static __declspec(thread) int is = -1;
    if (!on) return;
    if (is < 0) { Obj *o = t_thread ? obj_peek(t_thread) : NULL; const char *n = o && o->name ? (const char *)(uintptr_t)o->name : NULL; if (!n) return; is = strstr(n, "NetSystem") || strstr(n, "Pia");
        if (!is) { const char *e = getenv("SSBU_RB_NET_GATE_NEX"); is = e && e[0] == '1' && strstr(n, "TransportBuffer"); } }
    if (!is) return;
    int rbg_net_thread_may_run(void);
    if (rbg_net_thread_may_run()) return;
    LARGE_INTEGER f, t0, t1; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0); double ms = 0;
    int s = 0; while (s < 4 && InterlockedCompareExchangePointer((void *volatile *)&g_net_gate_at[s].c, (void *)c, NULL) != NULL) s++; if (s < 4) InterlockedExchange(&g_net_gate_at[s].open, 0);
    while (!rbg_net_thread_may_run()) { if (s < 4 && g_net_gate_at[s].open) { InterlockedIncrement64(&g_net_gate_opened); break; } Sleep(1); QueryPerformanceCounter(&t1); ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)f.QuadPart; if (ms >= 100.0) break; }
    if (s < 4) InterlockedExchangePointer((void *volatile *)&g_net_gate_at[s].c, NULL);
    InterlockedIncrement64(&g_net_gate_n); InterlockedAdd64(&g_net_gate_us, (LONG64)(ms * 1000.0)); if (ms >= 100.0) InterlockedIncrement64(&g_net_gate_to);
}
int nnldn_pause_skip(void);                         /* nnldn.c (29/12, SSBU_RB_NEXPAUSE) */
static void os_SleepThread(Ctx *c) {
    movie_preroll_diag(c);
    if ((int64_t)A0 > 0 && (int64_t)A0 <= 5000000 && nnldn_pause_skip()) {      /* NEX's receive thread, in a rollback match: no pause. Its import's name is not a wait's here: a hold does not take it at this place */
        const char *imp = c->in_import; c->in_import = "a pause left out"; net_thread_gate(c); c->in_import = imp; return; }
    sleep_ns((int64_t)A0); net_thread_gate(c);
}
static void os_GetCurrentStackInfo(Ctx *c) {
    Obj *o = t_thread ? obj(t_thread) : NULL;
    if (A0) wr64(A0, o ? o->stack : g_main_stack_base);
    if (A1) wr64(A1, o ? o->stack_size : g_main_stack_size);
}
/* Core numbers and affinity masks. The console runs the application on cores 0..2 (GetThreadAvailableCoreMask = 7);
 * a thread is created on one core (the NPDM default core 0, or the one given to CreateThread) and stays there until
 * SetThreadCoreMask widens its mask. The values are kept per thread and returned as set; the Windows scheduler is
 * not told to pin anything (a PC has more than three cores and the game's threads would pile up on host CPU 0). */
static Obj *thread_obj(uint64_t key) {
    Obj *o = obj(key ? key : (uint64_t)(uintptr_t)g_main_thread);
    if (!o->core_set) { o->core_set = 1; o->ideal_core = OS_DEFAULT_CORE; o->core_mask = 1ull << OS_DEFAULT_CORE; if (!o->priority) o->priority = OS_DEFAULT_PRIORITY; }
    return o;
}
static void os_SetThreadCoreMask(Ctx *c) {            /* (ThreadType*, int idealCore, Bit64 affinityMask) */
    Obj *o = thread_obj(A0);
    int ideal = (int)A1;
    uint64_t mask = A2;
    oslog("  core mask of %s: ideal %d mask %llx (was ideal %d mask %llx; %s; called from %llx)\n", A0 == (uint64_t)(uintptr_t)g_main_thread || !A0 ? "the main thread" : o->name ? (const char *)(uintptr_t)o->name : "?",
          ideal, (unsigned long long)mask, o->ideal_core, (unsigned long long)o->core_mask, o->thread ? "running" : "not started", (unsigned long long)c->x[30]);
    int is_self = t_thread ? A0 == t_thread : (!A0 || A0 == (uint64_t)(uintptr_t)g_main_thread);      /* the calling thread names itself */
    HANDLE h = o->thread ? o->thread : is_self ? GetCurrentThread() : NULL;                             /* NULL: not started yet (applied at StartThread) */
    if (ideal == -2) { o->ideal_core = OS_DEFAULT_CORE; o->core_mask = 1ull << OS_DEFAULT_CORE; apply_sched(h, o->core_mask); return; }   /* IdealCoreUseDefaultValue: mask is ignored */
    if (ideal == -3) { o->core_mask = mask; apply_sched(h, o->core_mask); return; }                           /* IdealCoreNoUpdate */
    o->core_mask = mask;
    if (ideal == -1) { if (!(mask >> (o->ideal_core & 63) & 1)) o->ideal_core = mask ? (int)__builtin_ctzll(mask) : OS_DEFAULT_CORE; }   /* IdealCoreDontCare */
    else o->ideal_core = ideal;
    apply_sched(h, o->core_mask);
}
static void os_GetThreadCoreMask(Ctx *c) {            /* (int *outIdealCore, Bit64 *outMask, const ThreadType*) */
    Obj *o = thread_obj(A2);
    if (A0) wr32(A0, (uint32_t)o->ideal_core);
    if (A1) wr64(A1, o->core_mask);
}
static void os_GetCurrentCoreNumber(Ctx *c) {
    if (console_cores()) {                                /* the core the thread is on now, as the console answers */
        DWORD_PTR here = (DWORD_PTR)1 << GetCurrentProcessorNumber();
        for (int i = 0; i < 3; i++) if (g_cc_core[i] == here) { RET(i); return; }
    }
    RET((int64_t)thread_obj(t_thread)->ideal_core);
}
static void os_AvailableCoreMask(Ctx *c) { RET(7); }
static void nothing(Ctx *c) { (void)c; }
static void ret0(Ctx *c) { RET(0); }

/* thread-local storage slots */
static volatile LONG g_tls_next;
/* (TlsSlot *out, void (*destructor)(uintptr_t value)) -> Result. The destructor of a slot runs when a thread ends
 * with a non-zero value in it; FreeTlsSlot makes the slot available again. */
static void os_AllocateTlsSlot(Ctx *c) {
    (void)g_tls_next;
    for (int i = 0; i < 64; i++)
        if (InterlockedCompareExchange(&g_tls_used[i], 1, 0) == 0) { g_tls_dtor[i] = A1; for (LONG t; (t = g_tls_top) <= i;) InterlockedCompareExchange(&g_tls_top, i + 1, t); wr32(A0, (uint32_t)i); RET(0); return; }
    guest_trap("nn::os::AllocateTlsSlot: all 64 slots are in use (the console has 32)", c->x[30] - 4);
}
static void os_FreeTlsSlot(Ctx *c) { uint32_t i = (uint32_t)A0 & 63; g_tls_dtor[i] = 0; InterlockedExchange(&g_tls_used[i], 0); }
static void tls_run_destructors(Ctx *c) {
    for (int i = 0; i < 64; i++) {
        uint64_t *t = tls_mine(), v = t[i], fn = g_tls_dtor[i];
        t[i] = 0;
        if (v && fn && g_tls_used[i]) { c->x[0] = v; call_guest(c, fn); }
    }
}
static void os_GetTlsValue(Ctx *c) { RET(tls_mine()[A0 & 63]); }
static void os_SetTlsValue(Ctx *c) { tls_mine()[A0 & 63] = A1; }

/* ---------------------------------------------------------------- mutexes */
static void mtx_init(Ctx *c) { (void)obj(A0); }
/* Round 17, MEASUREMENT (SSBU_MUTEXSTAT=1; nothing runs without it): calls of the libc++ / nn::os mutex lock import, the
 * time in the table look-up and in the lock itself, and how many calls found the mutex taken, for the thread that
 * queues the presents (the game's main thread) and for all other threads; a line every 200,000 calls of the main thread. */
unsigned long nvn_front_present_tid(void);                 /* nvn_gl.c */
static int g_mstat = -1;
static volatile LONG64 g_ms_calls[2], g_ms_look[2], g_ms_enter[2], g_ms_cont[2], g_ms_cont_tk[2];
static void mtx_lock_stat(Ctx *c) {
    LARGE_INTEGER t0, t1, t2;
    int k = GetCurrentThreadId() == nvn_front_present_tid() ? 0 : 1, cont;
    QueryPerformanceCounter(&t0);
    Obj *o = obj(A0);
    QueryPerformanceCounter(&t1);
    cont = !TryEnterCriticalSection(&o->cs);
    if (cont) EnterCriticalSection(&o->cs);
    QueryPerformanceCounter(&t2);
    InterlockedAdd64(&g_ms_look[k], t1.QuadPart - t0.QuadPart); InterlockedAdd64(&g_ms_enter[k], t2.QuadPart - t1.QuadPart);
    if (cont) { InterlockedIncrement64(&g_ms_cont[k]); InterlockedAdd64(&g_ms_cont_tk[k], t2.QuadPart - t1.QuadPart); }
    LONG64 n = InterlockedIncrement64(&g_ms_calls[k]);
    if (k == 0 && n % 200000 == 0) {
        static LONG64 last_t, last[2][5];
        LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
        double ns = 1e9 / (double)fq.QuadPart, secs = last_t ? (double)(t2.QuadPart - last_t) / (double)fq.QuadPart : 0;
        for (int i = 0; i < 2; i++) {
            LONG64 v[5] = {g_ms_calls[i], g_ms_look[i], g_ms_enter[i], g_ms_cont[i], g_ms_cont_tk[i]}, d[5];
            for (int q = 0; q < 5; q++) { d[q] = v[q] - last[i][q]; last[i][q] = v[q]; }
            if (secs > 0 && d[0] > 0)
                printf("os_mutexstat: %s: %lld lock calls in %.1f s (%.0f per 1/60 s), table look-up %.0f ns per call, the lock itself %.0f ns per call (%.3f ms per 1/60 s both together), found taken %lld times (%.2f %%), waited %.3f ms per 1/60 s for those, %.1f us each | look-up %s\n",
                       i ? "other threads" : "main thread", (long long)d[0], secs, (double)d[0] / secs / 60.0, (double)d[1] * ns / (double)d[0], (double)d[2] * ns / (double)d[0], (double)(d[1] + d[2]) * ns / 1e6 / secs / 60.0,
                       (long long)d[3], 100.0 * (double)d[3] / (double)d[0], (double)d[4] * ns / 1e6 / secs / 60.0, d[3] ? (double)d[4] * ns / 1e3 / (double)d[3] : 0.0, g_obj_lf ? "without the table lock" : "under the table lock");
        }
        last_t = t2.QuadPart;
        fflush(stdout);
    }
}
static void mtx_lock(Ctx *c) {
    if (g_mstat < 0) g_mstat = getenv("SSBU_MUTEXSTAT") != NULL;
    if (g_mstat) { mtx_lock_stat(c); return; }
    EnterCriticalSection(&obj(A0)->cs);
}
static void mtx_unlock(Ctx *c) { LeaveCriticalSection(&obj(A0)->cs); }
static void mtx_trylock(Ctx *c) { RET(TryEnterCriticalSection(&obj(A0)->cs) ? 1 : 0); }
/* hitch.c (SSBU_HITCH): host thread id that owns the guest mutex `key` now, 0 = nobody. Diagnostics only. */
#ifdef _WIN32
DWORD os_mutex_owner(uint64_t key) { return key ? (DWORD)(uintptr_t)obj(key)->cs.OwningThread : 0; }
#elif defined(__APPLE__)
DWORD os_mutex_owner(uint64_t key) { (void)key; return 0; }       /* macOS: a pthread mutex does not show its owner */
#else
DWORD os_mutex_owner(uint64_t key) { return key ? (DWORD)obj(key)->cs.__data.__owner : 0; }     /* glibc: the owner's tid */
#endif
static void pmtx_lock(Ctx *c) { EnterCriticalSection(&obj(A0)->cs); RET(0); }
static void pmtx_unlock(Ctx *c) { LeaveCriticalSection(&obj(A0)->cs); RET(0); }
static void pmtx_trylock(Ctx *c) { RET(TryEnterCriticalSection(&obj(A0)->cs) ? 0 : 16); }   /* EBUSY */

/* ---------------------------------------------------------------- events (Event, LightEvent, SystemEvent) */
/* nn::os::EventClearMode: 0 = ManualClear, 1 = AutoClear */
static void ev_init(Ctx *c) { obj_reset(A0); Obj *o = obj(A0); o->signaled = (int)(A1 & 1); o->autoclear = A2 == 1; }
/* (boot stall at game frame 2, 2026-10-21) every guest thread's current wait on an event / condition variable, and each
 * object's last signal: nvn_vk_wd.c prints them in its NO FRAME PRESENTED report (os_wait_report), so a stall names the
 * object everybody waits on and who signalled it last. A slot per host thread, taken at its first wait. */
typedef struct { volatile DWORD tid; volatile uint64_t key, lr; volatile ULONGLONG since; const char *volatile what; } OsWait;
static OsWait g_osw[512];
static volatile LONG g_osw_n;
static __declspec(thread) int t_osw = -1;
static void osw_enter(const char *what, uint64_t key, uint64_t lr) {
    if (t_osw < 0) { LONG k = InterlockedIncrement(&g_osw_n) - 1; if (k >= 512) { t_osw = 9999; return; } t_osw = (int)k; g_osw[k].tid = GetCurrentThreadId(); }
    if (t_osw >= 512) return;
    OsWait *w = &g_osw[t_osw];
    w->what = what; w->lr = lr; w->since = GetTickCount64(); w->key = key;
}
static void osw_leave(void) { if (t_osw >= 0 && t_osw < 512) g_osw[t_osw].key = 0; }
static void obj_note_signal(Obj *o, uint64_t lr) { o->nsig++; o->sig_ms = GetTickCount64(); o->sig_tid = GetCurrentThreadId(); o->sig_lr = lr; }
static Obj *obj_peek(uint64_t key);                   /* below: a look-up without the table lock */
void (*g_os_wait_extra)(void (*pr)(const char *fmt, ...));
void os_wait_print(void (*pr)(const char *fmt, ...)) {      /* (the Linux freeze report has its own os_wait_report below) */
    ULONGLONG now = GetTickCount64();
    int n = g_osw_n < 512 ? (int)g_osw_n : 512, any = 0;
    for (int i = 0; i < n; i++) {
        OsWait w = g_osw[i];
        if (!w.key) continue;
        Obj *o = obj_peek(w.key);
        if (!o) { pr("    thread %lu %s %llx (object not listed yet)\n", (unsigned long)w.tid, w.what ? w.what : "?", (unsigned long long)w.key); any = 1; continue; }
        const char *tn = guest_thread_name_of(w.tid), *sn = o->sig_tid ? guest_thread_name_of(o->sig_tid) : NULL;
        if (!any) pr("  guest waits (os_threads.c): thread, what, object, called from, for how long; the object's state and its last signal\n");
        any = 1;
        pr("    thread %lu (%s) %s %llx from %llx for %.1f s | signaled %d autoclear %d, %lld signals, %lld re-inits, last signal %s%.1f s ago by thread %lu (%s) from %llx\n",
           (unsigned long)w.tid, tn ? tn : "?", w.what ? w.what : "?", (unsigned long long)w.key, (unsigned long long)w.lr, (double)(now - w.since) / 1000.0,
           o->signaled, o->autoclear, (long long)o->nsig, (long long)o->nreset, o->sig_ms ? "" : "(never) ", o->sig_ms ? (double)(now - o->sig_ms) / 1000.0 : 0.0,
           (unsigned long)o->sig_tid, sn ? sn : "host", (unsigned long long)o->sig_lr);
    }
    if (!any) pr("  guest waits (os_threads.c): no guest thread in an event or condition-variable wait\n");
    if (g_os_wait_extra) g_os_wait_extra(pr);              /* (r1_ring.c rg_loader_print: the resource service's hand-shake) */
}
static void ev_signal(Ctx *c) {
    L1O("event SIGNAL", A0);
    Obj *o = obj(A0);
    EnterCriticalSection(&o->cs);
    obj_note_signal(o, c->x[30]);
    o->signaled = 1;
    WakeAllConditionVariable(&o->cv);
    LeaveCriticalSection(&o->cs);
}
/* Host-side access to guest events (used for the display's vsync event). */
void os_init_event(uint64_t key, int autoclear) { obj_reset(key); Obj *o = obj(key); o->signaled = 0; o->autoclear = autoclear; }
void os_signal_event(uint64_t key) {
    Obj *o = obj(key);
    EnterCriticalSection(&o->cs);
    obj_note_signal(o, 0);
    o->signaled = 1;
    WakeAllConditionVariable(&o->cv);
    LeaveCriticalSection(&o->cs);
}
/* (R1, Arena: the 6700K hang) events are host objects a rollback load does not put back: a task worker that consumed
 * its wake-up after the saved state leaves "jobs queued, nobody woken" after the load (main then polls forever). The
 * load signals again every event a guest thread waits on from `lr` (an extra wake-up is harmless: the worker finds the
 * queue as it is and waits again). Returns how many. */
/* (crash phase 2026-11-03) the guest threads are still SUSPENDED here (r1_ring_load), anywhere: one inside obj() owns g_table_lock, one
 * inside an event call owns that event's lock. Taking either froze the game for good (1 run in 4-8 with trembling sticks: nus3::audio
 * update suspended inside obj(), main waiting in r1_ring_load). Now the look-up takes no lock and the event's lock is taken only if free;
 * when it is not, the flag is set and the waiters woken without it (an extra wake-up is harmless, see above). SSBU_RB_WAKEPEEK=0: the old way. */
static Obj *obj_peek(uint64_t key);
long long g_wake_nolock;
int os_r1_wake_waits_from(uint64_t lr) {
    static int pk = -1; if (pk < 0) { const char *e = getenv("SSBU_RB_WAKEPEEK"); pk = !(e && e[0] == '0'); }
    int n = g_osw_n < 512 ? (int)g_osw_n : 512, k = 0;
    for (int i = 0; i < n; i++) {
        uint64_t key = g_osw[i].key; const char *w = g_osw[i].what;
        if (!key || g_osw[i].lr != lr || !w || strncmp(w, "event", 5)) continue;
        if (!pk) { os_signal_event(key); k++; continue; }
        Obj *o = obj_peek(key);
        if (!o) continue;
        if (TryEnterCriticalSection(&o->cs)) { obj_note_signal(o, 0); o->signaled = 1; WakeAllConditionVariable(&o->cv); LeaveCriticalSection(&o->cs); }
        else { *(volatile int *)&o->signaled = 1; WakeAllConditionVariable(&o->cv); g_wake_nolock++; }
        k++;
    }
    return k;
}
/* (rb-8ms 2026-11-12, Smashville freezes r8_svt_3_1 / r8_svs2) the same for CONDITION VARIABLES: the render dispatch threads wait on a
 * condition variable (75004b1184) for the main thread's submissions (f_710384f460: main then spins with YieldThread until the
 * dispatch's done counter reaches its submitted counter). A state captured while a dispatch thread had been signalled but not yet
 * left its wait holds "work pending"; loaded later, the thread sleeps in the wait with no signal coming: main spins for good. The
 * load wakes those waiters again (a condition variable may always wake spuriously: the guest re-checks its predicate and waits
 * again). mode 1: the threads named "render dispatch"; 2: every guest thread in a condition wait. Returns how many. */
const char *guest_thread_name_of(DWORD tid);
int os_r1_wake_cv_waits(int mode) {
    int n = g_osw_n < 512 ? (int)g_osw_n : 512, k = 0;
    for (int i = 0; i < n; i++) {
        uint64_t key = g_osw[i].key; const char *w = g_osw[i].what;
        if (!key || !w || strcmp(w, "condition wait")) continue;
        if (mode == 1) { const char *nm = guest_thread_name_of(g_osw[i].tid); if (!nm || !strstr(nm, "render dispatch")) continue; }
        Obj *o = obj_peek(key);
        if (!o) continue;
        WakeAllConditionVariable(&o->cv); k++;
    }
    return k;
}
/* (Battle Arena squad, run csh2: main waited for good on a file load) a guest thread in an event wait called from `lr` (the
 * resource loader's or inflater's idle wait): its event's key, 0 when none; *sig = that event is signalled already. No lock. */
uint64_t os_r1_event_waiter(uint64_t lr, int *sig) {
    int n = g_osw_n < 512 ? (int)g_osw_n : 512;
    for (int i = 0; i < n; i++) {
        uint64_t key = g_osw[i].key; const char *w = g_osw[i].what;
        if (!key || g_osw[i].lr != lr || !w || strncmp(w, "event", 5)) continue;
        Obj *o = obj_peek(key);
        if (sig) *sig = o ? *(volatile int *)&o->signaled : 0;
        return key;
    }
    return 0;
}
static void ev_clear(Ctx *c) { Obj *o = obj(A0); EnterCriticalSection(&o->cs); o->signaled = 0; LeaveCriticalSection(&o->cs); }
/* (rb-8ms 2026-11-12, Smashville freezes r8_svt_3_1 / r8_svs2 / r8_fx27) the freeze reports show a TaskWorker asleep in its event wait for
 * seconds with the event SIGNALLED ("signaled 1"): a wake-up lost on the way (the rollback suspends and resumes threads that sleep in
 * these waits), main then spins for good in the submission. SSBU_OS_WAITSLICE=<ms> (default 50; 0 = off): an untimed event or
 * condition wait sleeps in slices of that length; an event wait looks at its flag again after each slice (a lost wake-up costs at most
 * one slice, counted: os_lost_wakeups), a condition wait returns after a slice as a spurious wake-up (allowed: the guest checks its
 * condition again and waits again). */
static int g_os_slice = -1; volatile LONG64 g_os_lost_ev, g_os_cv_slices;
static DWORD os_slice(void) { if (g_os_slice < 0) { const char *e = getenv("SSBU_OS_WAITSLICE"); g_os_slice = e ? atoi(e) : 50; if (g_os_slice < 0) g_os_slice = 0; } return (DWORD)g_os_slice; }
long long os_lost_wakeups(long long *cv_slices) { if (cv_slices) *cv_slices = g_os_cv_slices; return g_os_lost_ev; }
static int ev_wait_ms(Obj *o, DWORD ms) {
    int ok = 1;
    DWORD sl = ms == INFINITE ? os_slice() : 0;
    EnterCriticalSection(&o->cs);
    while (!o->signaled) {
        if (sl) { if (!SleepConditionVariableCS(&o->cv, &o->cs, sl) && o->signaled) InterlockedIncrement64(&g_os_lost_ev); continue; }      /* (a slice ended with the flag set: that wake-up was lost) */
        if (!SleepConditionVariableCS(&o->cv, &o->cs, ms)) { ok = o->signaled; break; }
    }
    if (ok && o->autoclear) o->signaled = 0;
    LeaveCriticalSection(&o->cs);
    return ok;
}
static void ev_wait(Ctx *c) { L1O("event wait >", A0); osw_enter("event wait", A0, c->x[30]); ev_wait_ms(obj(A0), INFINITE); osw_leave(); L1O("event wait <", A0); }
static void ev_trywait(Ctx *c) { RET(ev_wait_ms(obj(A0), 0)); }
static void ev_timedwait(Ctx *c) { uint64_t k_ = A0; L1O("event timedwait >", k_); osw_enter("event timed wait", k_, c->x[30]); RET(ev_wait_ms(obj(A0), ns_to_ms((int64_t)A1))); osw_leave(); L1O("event timedwait <", k_); }

/* ---------------------------------------------------------------- condition variables */
static int g_os_slice_cv = -1;      /* (rb-8ms) SSBU_OS_WAITSLICE_CV=1: condition waits in slices too (off: a spurious return of nn::os::WaitConditionVariable ended in an SDK system_error at a match end, pair r8_g27) */
static void cv_wait(Ctx *c) { uint64_t k_ = A0; L1O("cv wait >", k_); osw_enter("condition wait", k_, c->x[30]); if (g_os_slice_cv < 0) { const char *e = getenv("SSBU_OS_WAITSLICE_CV"); g_os_slice_cv = e && atoi(e) > 0; } DWORD sl = g_os_slice_cv ? os_slice() : 0; if (!SleepConditionVariableCS(&obj(A0)->cv, &obj(A1)->cs, sl ? sl : INFINITE)) InterlockedIncrement64(&g_os_cv_slices); osw_leave(); L1O("cv wait <", k_); }
static void cv_timedwait(Ctx *c) {                    /* returns ConditionVariableStatus: 0 timeout, 1 signalled */
    RET(SleepConditionVariableCS(&obj(A0)->cv, &obj(A1)->cs, ns_to_ms((int64_t)A2)) ? 1 : 0);
}
static void cv_signal(Ctx *c) { L1O("cv SIGNAL", A0); Obj *o = obj(A0); obj_note_signal(o, c->x[30]); WakeConditionVariable(&o->cv); }
static void cv_broadcast(Ctx *c) { L1O("cv BROADCAST", A0); Obj *o = obj(A0); obj_note_signal(o, c->x[30]); WakeAllConditionVariable(&o->cv); }
/* std::condition_variable: the argument is a unique_lock<mutex> whose first word is the mutex pointer */
static void std_cv_wait(Ctx *c) { uint64_t k_ = A0; L1O("std cv wait >", k_); SleepConditionVariableCS(&obj(A0)->cv, &obj(rd64(A1))->cs, INFINITE); L1O("std cv wait <", k_); }
static void std_cv_timedwait(Ctx *c) {                /* deadline: system_clock nanoseconds since 1970 */
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    int64_t now = (int64_t)(((((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime) - 116444736000000000ULL) * 100);
    SleepConditionVariableCS(&obj(A0)->cv, &obj(rd64(A1))->cs, ns_to_ms((int64_t)A2 - now));
}

/* ---------------------------------------------------------------- semaphores */
static void sem_init(Ctx *c) { obj_reset(A0); Obj *o = obj(A0); o->count = (int)A1; o->max = (int)A2; }
static void sem_acquire(Ctx *c) {
    L1O("semaphore acquire", A0);
    Obj *o = obj(A0);
    EnterCriticalSection(&o->cs);
    while (o->count <= 0) SleepConditionVariableCS(&o->cv, &o->cs, INFINITE);
    o->count--;
    LeaveCriticalSection(&o->cs);
}
static void sem_release(Ctx *c) {
    L1O("semaphore RELEASE", A0);
    Obj *o = obj(A0);
    EnterCriticalSection(&o->cs);
    if (o->count < o->max) o->count++;               /* nn::os semaphores saturate at their maximum */
    WakeConditionVariable(&o->cv);
    LeaveCriticalSection(&o->cs);
}

/* ---------------------------------------------------------------- message queues (of 64-bit values) */
static void mq_init(Ctx *c) {                         /* (queue, buffer, count): host-side storage is used */
    obj_reset(A0);
    Obj *o = obj(A0);
    free(o->buf);
    o->cap = A2 ? A2 : 1;
    o->buf = calloc((size_t)o->cap, 8);
}
static int mq_put(Obj *o, uint64_t v, int front, DWORD ms) {
    int ok = 1;
    EnterCriticalSection(&o->cs);
    while (o->len == o->cap) {
        if (!SleepConditionVariableCS(&o->cv, &o->cs, ms)) { ok = o->len < o->cap; break; }
    }
    if (ok) {
        if (front) { o->head = (o->head + o->cap - 1) % o->cap; o->buf[o->head] = v; }
        else o->buf[(o->head + o->len) % o->cap] = v;
        o->len++;
        WakeAllConditionVariable(&o->cv);
    }
    LeaveCriticalSection(&o->cs);
    return ok;
}
static int mq_get(Obj *o, uint64_t out, DWORD ms) {
    int ok = 1;
    EnterCriticalSection(&o->cs);
    while (o->len == 0) {
        if (!SleepConditionVariableCS(&o->cv, &o->cs, ms)) { ok = o->len > 0; break; }
    }
    if (ok) {
        wr64(out, o->buf[o->head]);
        o->head = (o->head + 1) % o->cap;
        o->len--;
        WakeAllConditionVariable(&o->cv);
    }
    LeaveCriticalSection(&o->cs);
    return ok;
}
static void mq_send(Ctx *c) { L1O("queue SEND", A0); mq_put(obj(A0), A1, 0, INFINITE); }
static void mq_trysend(Ctx *c) { RET(mq_put(obj(A0), A1, 0, 0)); }
static void mq_jam(Ctx *c) { mq_put(obj(A0), A1, 1, INFINITE); }
static void mq_tryjam(Ctx *c) { RET(mq_put(obj(A0), A1, 1, 0)); }
static void mq_receive(Ctx *c) { uint64_t k_ = A1; L1O("queue receive >", k_); mq_get(obj(A1), A0, INFINITE); L1O("queue receive <", k_); }
static void mq_tryreceive(Ctx *c) { RET(mq_get(obj(A1), A0, 0)); }
static void mq_timedreceive(Ctx *c) { RET(mq_get(obj(A1), A0, ns_to_ms((int64_t)A2))); }

/* ---------------------------------------------------------------- multi-wait (polling implementation) */
static void mw_init(Ctx *c) { obj_reset(A0); }
static void mw_holder_init(Ctx *c) { Obj *h = obj(A0); h->target = A1; h->user = 0; }
static void mw_link(Ctx *c) { Obj *m = obj(A0); if (m->holder_count < 64) m->holders[m->holder_count++] = obj(A1); }
static void mw_unlink(Ctx *c) {
    Obj *h = obj(A0);
    AcquireSRWLockExclusive(&g_table_lock);
    for (int b = 0; b < BUCKETS; b++)
        for (Obj *m = g_table[b]; m; m = m->next)
            for (int i = 0; i < m->holder_count; i++)
                if (m->holders[i] == h) { m->holders[i] = m->holders[--m->holder_count]; i--; }
    ReleaseSRWLockExclusive(&g_table_lock);
}
static void mw_set_user(Ctx *c) { obj(A0)->user = A1; }
static void mw_get_user(Ctx *c) { RET(obj(A0)->user); }
static uint64_t mw_poll(Obj *m) {
    for (int i = 0; i < m->holder_count; i++) {
        Obj *t = obj(m->holders[i]->target);
        if (t->signaled || t->finished) return m->holders[i]->key;
    }
    return 0;
}
static void mw_waitany(Ctx *c) { Obj *m = obj(A0); uint64_t r; while (!(r = mw_poll(m))) Sleep(1); RET(r); }
static void mw_trywaitany(Ctx *c) { RET(mw_poll(obj(A0))); }

/* ---------------------------------------------------------------- fibers */
long long g_fib_made[4];                               /* (memory phase) host fibers made: fib_init, of which replacing; at a restore, of which replacing */
void (*g_r1_fiber_born)(void *fiber);                 /* r1_state.c (R3 hs13): a new host fiber's stack is left out of the guest windows' state */
/* (0.2.50, field crashes 11/11 and 15/11: commit exhausted after 40-50 min of local play) r1_ring.c fib_reap_out: outside a rollback
 * session (no ring state kept, no run-ahead pass) a host fiber that no guest fiber object uses any more (finalized, or replaced by
 * a new initialisation) goes to r1's deleter (main thread, frame end, never one a thread runs), as the ring's own reaper does in
 * online rollback matches. Before, with R1 on (every Arena game) such fibers were kept for good outside the ring: ~1 MB of commit
 * each, ~37 a second in fights. SSBU_FIB_REAP_OUT=0: as before. Both null without R1. */
int (*g_r1_fiber_out)(void);
void (*g_r1_fiber_dead)(void *fiber);
/* (0.2.72, field crash 24/11 417eae60: commit exhausted, 11 308 host fibers) every host fiber made for a guest fiber and every one
 * deleted, counted (any thread, any path): r1_ring.c fib_reap_out says live = made - deleted once a minute (SSBU_FIB_LOG) */
volatile LONG64 g_fib_host_made, g_fib_host_deleted;
static void CALLBACK fiber_main(void *arg);
static int g_fib_lazy = -1; static volatile LONG g_fib_fail_said;
static void *fib_make(Obj *o) {                        /* (field crash) a host fiber for o, tried again while the system refuses it */
    void *f = NULL;
    for (int t = 0; t < 400 && !f; t++) {
        f = CreateFiberEx(1 << 20, (SIZE_T)256 << 20, 0, fiber_main, o);
        if (f) InterlockedIncrement64(&g_fib_host_made);
        if (!f) { if (InterlockedIncrement(&g_fib_fail_said) <= 10) { printf("nn::os: a host fiber could not be made (error %lu, try %d)\n", (unsigned long)GetLastError(), t + 1); fflush(stdout); }
                  if (g_fib_lazy == 0) break; Sleep(5); }
    }
    return f;
}
/* (field crash) the host fiber to switch to for guest fiber `next` (0 = the thread's own): made now if it has none */
static void *fib_target(uint64_t next, void *own) {
    if (!next) return own;
    Obj *n = obj(next);
    if (n->fiber || g_fib_lazy == 0) return n->fiber;
    if (n->fn) {
        n->fiber = fib_make(n);
        if (n->fiber) { if (g_r1_fiber_born) g_r1_fiber_born(n->fiber); if (g_r1_keep_fibers) { n->fctx = NULL; n->fls = NULL; n->fls_fiber = NULL; } }
        static volatile LONG said; if (InterlockedIncrement(&said) <= 20) { printf("nn::os: guest fiber %llx had no host fiber at a switch: %s\n", (unsigned long long)next, n->fiber ? "made now" : "could not be made: back to the thread's own context"); fflush(stdout); }
    }
    return n->fiber ? n->fiber : own;
}
static void CALLBACK fiber_main(void *arg) {
    Obj *o = arg;
    Ctx *c = new_ctx(o->stack + o->stack_size);
    o->fctx = c;
    { void r1_mem_note(void *p, size_t n, int kind); r1_mem_note((void *)(uintptr_t)c->tpidr, 0x10000, 2); }      /* (stability phase) noted for a crash */
    VirtualFree((void *)(uintptr_t)c->tpidr, 0, MEM_RELEASE);   /* a fiber has no thread block of its own: it uses the one of the thread running it */
    for (;;) {
        c->tpidr = o->tp;
        c->x[0] = o->arg;
        hitch_cur_ctx(c);
        fp_look("a fiber's start");
        call_guest(c, o->fn);                         /* returns the fiber to switch to next, or null */
        uint64_t next = c->x[0];
        if (next) obj(next)->tp = c->tpidr;
        fiber_set_cur(next);
        if (g_r1_keep_fibers) { o->run_tid = 0; if (g_r1_fls_idx != 0xFFFFFFFF) { o->fls = FlsGetValue(g_r1_fls_idx); o->fls_fiber = GetCurrentFiber(); } if (next) obj(next)->run_tid = GetCurrentThreadId(); }
        if (g_fib_lazy < 0) { const char *e = getenv("SSBU_FIB_LAZY"); g_fib_lazy = !(e && e[0] == '0'); }
        SwitchToFiber(g_fib_lazy ? fib_target(next, thread_fiber()) : next ? obj(next)->fiber : thread_fiber());
    }
}
static void fib_init(Ctx *c) {                        /* (FiberType*, fn, arg, stack, stackSize, flags) */
    Obj *o = obj(A0);
    /* (0.2.50) the host fiber this object had (finalized and kept, or initialised again without a finalize): outside a rollback
     * session it goes to r1's deleter (never the one this thread runs on; the deleter also skips any a thread runs) */
    if (o->fiber && g_r1_keep_fibers && g_r1_fiber_out && g_r1_fiber_out() && o->fiber != GetCurrentFiber()) { g_r1_fiber_dead(o->fiber); o->fiber = NULL; }
    o->fn = A1; o->arg = A2; o->stack = A3; o->stack_size = A4; r1_stack_note(A3, A4); o->fin = 0;
    g_fib_made[0]++; if (o->fiber) g_fib_made[1]++;      /* (memory phase, diagnosis) made / replacing one that was there */
    {   static long long ff = -1; if (ff < 0) { const char *e = getenv("SSBU_TEST_FIBFAIL"); ff = e ? atoll(e) : 0; }      /* (TEST ONLY) every Nth one fails, as when commit runs out */
        if (ff > 0 && g_fib_made[0] % ff == 0) { o->fiber = NULL; fib_note(o); RET(0); return; } }
    if (g_fib_lazy < 0) { const char *e = getenv("SSBU_FIB_LAZY"); g_fib_lazy = !(e && e[0] == '0'); }
    o->fiber = g_fib_lazy ? fib_make(o) : CreateFiberEx(1 << 20, (SIZE_T)256 << 20, 0, fiber_main, o);
    if (o->fiber && !g_fib_lazy) InterlockedIncrement64(&g_fib_host_made);      /* (fib_make counts its own) */
    fib_note(o);
    if (g_r1_fiber_born) g_r1_fiber_born(o->fiber);
    if (g_r1_keep_fibers) { o->fctx = NULL; o->fls = NULL; o->fls_fiber = NULL; o->run_tid = 0; }      /* (R2) a new host fiber: no context, no block yet */
    RET(0);
}
static void fib_switch(Ctx *c) {
    void *own = thread_fiber();
    uint64_t next = A0, self = fiber_cur();
    DWORD tid = GetCurrentThreadId();
    if (next) obj(next)->tp = c->tpidr;               /* the thread block (errno, ...) belongs to the host thread, not to the fiber */
    fiber_set_cur(next);
    /* (0.2.23) crash reports: a job's fiber object with no host fiber (SwitchToFiber(NULL)). A wrong object: said, and no switch */
    if (g_fib_lazy < 0) { const char *e = getenv("SSBU_FIB_LAZY"); g_fib_lazy = !(e && e[0] == '0'); }
    if (next && !obj(next)->fiber && g_fib_lazy) fib_target(next, own);      /* (field crash) made now if it can be */
    if (next && !obj(next)->fiber) {
        static volatile LONG said;
        if (InterlockedIncrement(&said) <= 20) { printf("nn::os: SwitchToFiber to %llx, which has no host fiber (from %llx, caller %llx): stays on this one\n", (unsigned long long)next, (unsigned long long)self, (unsigned long long)c->x[30]); fflush(stdout); }
        fiber_set_cur(self);
        return;
    }
    if (g_r1_keep_fibers) { if (self) { obj(self)->run_tid = 0; if (g_r1_fls_idx != 0xFFFFFFFF) { obj(self)->fls = FlsGetValue(g_r1_fls_idx); obj(self)->fls_fiber = GetCurrentFiber(); } } if (next) obj(next)->run_tid = GetCurrentThreadId(); }
    SwitchToFiber(next ? obj(next)->fiber : own);
    if (!self && GetCurrentThreadId() != tid) {        /* a thread's own context must come back on its own thread (see fiber_cur) */
        static volatile LONG said;
        if (!InterlockedExchange(&said, 1)) { printf("nn::os: BUG: a thread's own context resumed on another host thread (%lu, left on %lu)\n", (unsigned long)GetCurrentThreadId(), (unsigned long)tid); fflush(stdout); }
    }
    if (self) c->tpidr = obj(self)->tp;               /* resumed, possibly by another thread */
    hitch_cur_ctx(c);
}
/* R1: a fiber object's host-side fields (fiber, context, entry, argument, stack, size): read at the save, written back at the restore */
/* R1: look-up without the table lock (R1 holds threads that may be inside obj(); records are never removed) */
static Obj *obj_peek(uint64_t key) {
    unsigned h = (unsigned)((key >> 3) * 2654435761u) & (BUCKETS - 1);
    Obj *f = *(Obj *volatile *)&g_table[h];
    while (f && f->key != key) f = f->next;
    return f;
}
DWORD os_r1_fiber_tid(uint64_t key) { Obj *o = obj_peek(key); return o ? o->run_tid : 0; }
long long g_r1_fls_stale;                              /* (R2) notes of a block that belong to another host fiber than the Obj's now */
void *os_r1_fiber_fls(uint64_t key) { Obj *o = obj_peek(key); if (!o) return NULL; if (o->fls && o->fls_fiber != o->fiber) { g_r1_fls_stale++; return NULL; } return o->fls; }
void os_r1_fiber_put_fls(uint64_t key, void *fiber, void *fls) { Obj *o = obj_peek(key); if (o) { o->fls = fls; o->fls_fiber = fls ? fiber : NULL; } }      /* (R2) ring load: the note goes back with the host fiber */
void os_r1_fiber_get(uint64_t key, uint64_t v[6]) { Obj *o = obj_peek(key); if (!o) return; v[0] = (uint64_t)(uintptr_t)o->fiber; v[1] = (uint64_t)(uintptr_t)o->fctx; v[2] = o->fn; v[3] = o->arg; v[4] = o->stack; v[5] = o->stack_size; }
void os_r1_fiber_put(uint64_t key, const uint64_t v[6]) { Obj *o = obj_peek(key); if (!o) return; o->fin = 0; o->fiber = (void *)(uintptr_t)v[0]; o->fctx = (Ctx *)(uintptr_t)v[1]; o->fn = v[2]; o->arg = v[3]; o->stack = v[4]; o->stack_size = v[5]; r1_stack_note(v[4], v[5]); InterlockedIncrement(&g_fib_gen); }
/* R1 restore: give a guest fiber back the host fiber it had at the save (kept alive by g_r1_keep_fibers), or a fresh one */
void os_r1_fiber_set(uint64_t key, void *fiber, Ctx *fctx, int fresh) {
    Obj *o = obj_peek(key); if (!o) return;
    if (fresh) { g_fib_made[2]++; if (o->fiber) g_fib_made[3]++; o->fiber = CreateFiberEx(1 << 20, (SIZE_T)256 << 20, 0, fiber_main, o); o->fctx = NULL; if (o->fiber) InterlockedIncrement64(&g_fib_host_made); if (g_r1_fiber_born) g_r1_fiber_born(o->fiber); }
    else { o->fiber = fiber; o->fctx = fctx; }
    fib_note(o);
}
static void fib_current(Ctx *c) { RET(fiber_cur()); }
int g_r1_keep_fibers;                                  /* R1 (r1_state.c, SSBU_R1 only): a finalized fiber's host fiber is kept, so a
                                                        * restore that brings the guest fiber back finds it (resumed, it starts over) */
long long g_fib_fin_n;                                 /* (stability phase) fibers finalized with the ring on (left out of the list) */
static void fib_finalize(Ctx *c) {
    Obj *o = obj(A0);
    if (o->fiber && !g_r1_keep_fibers) { DeleteFiber(o->fiber); InterlockedIncrement64(&g_fib_host_deleted); o->fiber = NULL; InterlockedIncrement(&g_fib_gen); }
    else if (o->fiber && g_r1_fiber_out && g_r1_fiber_out() && o->fiber != GetCurrentFiber()) {      /* (0.2.50) outside a rollback session: as without R1, deleted by r1 (frame end) */
        void *f = o->fiber; o->fin = 1; o->fiber = NULL; InterlockedIncrement(&g_fib_gen); g_r1_fiber_dead(f);
    }
    else if (o->fiber && g_r1_keep_fibers) { static int on = -1; if (on < 0) { const char *e = getenv("SSBU_RB_FIBFIN"); on = !(e && e[0] == '0'); } if (on) { o->fin = 1; g_fib_fin_n++; } }
}

/* ---------------------------------------------------------------- reader/writer locks (nn::os::ReaderWriterLockType)
 * The plugins (smashline, stage_alts) only acquire / release / finalize: their locks are statically initialised (all zero
 * = free), so the object is found by address like every other one here. nn::os semantics: the write lock is recursive for
 * its owner, and the owner may also take read locks while it holds the write lock. A reader only waits while ANOTHER
 * thread holds the write lock (a waiting writer does not stop new readers: a thread that re-enters a read lock while a
 * writer waits cannot deadlock). */
static void rw_init(Ctx *c) { obj_reset(A0); }
static int rw_try_read(Obj *o, DWORD self) {
    if (o->rw_owner == self) { o->rw_wreads++; return 1; }
    if (o->rw_owner) return 0;
    o->rw_readers++;
    return 1;
}
static int rw_try_write(Obj *o, DWORD self) {
    if (o->rw_owner == self) { o->rw_wcount++; return 1; }
    if (o->rw_owner || o->rw_readers) return 0;
    o->rw_owner = self; o->rw_wcount = 1;
    return 1;
}
static void rw_acquire_read(Ctx *c) {
    Obj *o = obj(A0);
    DWORD self = GetCurrentThreadId();
    EnterCriticalSection(&o->cs);
    while (!rw_try_read(o, self)) SleepConditionVariableCS(&o->cv, &o->cs, INFINITE);
    LeaveCriticalSection(&o->cs);
}
static void rw_acquire_write(Ctx *c) {
    Obj *o = obj(A0);
    DWORD self = GetCurrentThreadId();
    EnterCriticalSection(&o->cs);
    while (!rw_try_write(o, self)) SleepConditionVariableCS(&o->cv, &o->cs, INFINITE);
    LeaveCriticalSection(&o->cs);
}
static void rw_tryacquire_read(Ctx *c) { Obj *o = obj(A0); EnterCriticalSection(&o->cs); int ok = rw_try_read(o, GetCurrentThreadId()); LeaveCriticalSection(&o->cs); RET(ok); }
static void rw_tryacquire_write(Ctx *c) { Obj *o = obj(A0); EnterCriticalSection(&o->cs); int ok = rw_try_write(o, GetCurrentThreadId()); LeaveCriticalSection(&o->cs); RET(ok); }
static void rw_release_read(Ctx *c) {
    Obj *o = obj(A0);
    EnterCriticalSection(&o->cs);
    if (o->rw_owner == GetCurrentThreadId() && o->rw_wreads > 0) o->rw_wreads--;
    else if (o->rw_readers > 0 && --o->rw_readers == 0) WakeAllConditionVariable(&o->cv);
    LeaveCriticalSection(&o->cs);
}
static void rw_release_write(Ctx *c) {
    Obj *o = obj(A0);
    EnterCriticalSection(&o->cs);
    if (o->rw_owner == GetCurrentThreadId() && --o->rw_wcount <= 0) { o->rw_owner = 0; o->rw_wcount = 0; o->rw_readers += o->rw_wreads; o->rw_wreads = 0; WakeAllConditionVariable(&o->cv); }
    LeaveCriticalSection(&o->cs);
}
static void rw_is_read_held(Ctx *c) { Obj *o = obj(A0); RET(o->rw_readers > 0 || o->rw_wreads > 0); }
static void rw_is_write_held_by_me(Ctx *c) { RET(obj(A0)->rw_owner == GetCurrentThreadId()); }
/* nn::os::CreateSystemEvent(SystemEventType *, EventClearMode, bool interProcess) -> Result: a fresh, unsignalled event */
static void sev_create(Ctx *c) { obj_reset(A0); Obj *o = obj(A0); o->signaled = 0; o->autoclear = A1 == 1; RET(0); }

/* ---------------------------------------------------------------- POSIX threads (the Skyline plugins' Rust std)
 * nnSdk's musl implements pthreads on nn::os; the plugins (has-elf-tls false) reach it for every std::thread, Mutex,
 * Condvar and thread_local. Errno values are musl's (Linux numbering): ESRCH 3, EAGAIN 11, ENOMEM 12, EBUSY 16, EINVAL 22,
 * EDEADLK 35, ETIMEDOUT 110.
 * pthread_t is the address of the thread's nn::os ThreadType: for pthread_create a zeroed block made here (nn::os::
 * GetCurrentThread on the new thread returns it, ChangeThreadPriority / SetThreadName work on it), for every other thread
 * the ThreadType it already has. Each new thread runs on its own guest stack (attr size, at least 256 KB, default 1 MB)
 * with its own thread block (ThreadType pointer at +0x1f8). */
#define P_ESRCH 3
#define P_EAGAIN 11
#define P_ENOMEM 12
#define P_EINVAL 22
#define P_EDEADLK 35
#define P_ETIMEDOUT 110
static __declspec(thread) int t_errno;
static void musl_errno_location(Ctx *c) { RET(&t_errno); }      /* __nnmusl_ErrnoLocation: errno of the calling thread */

/* thread-specific data: keys 1..PKEY_MAX-1 (0 is never handed out: Rust's StaticKey takes 0 for "not created yet").
 * Values live per host thread; a generation per key makes the values of a deleted key read as null once it is reused,
 * as musl's pthread_key_delete clears them in every thread. Destructors run at thread exit, up to 4 rounds. */
#define PKEY_MAX 1024
static uint64_t g_pkey_dtor[PKEY_MAX];
static volatile LONG g_pkey_used[PKEY_MAX];
static volatile LONG g_pkey_gen[PKEY_MAX];
typedef struct { uint64_t value[PKEY_MAX]; LONG gen[PKEY_MAX]; } PkeyValues;
static __declspec(thread) PkeyValues *t_pkey;
static void pt_key_create(Ctx *c) {                   /* (pthread_key_t *key, void (*destructor)(void *)) */
    for (int i = 1; i < PKEY_MAX; i++)
        if (InterlockedCompareExchange(&g_pkey_used[i], 1, 0) == 0) {
            g_pkey_dtor[i] = A1;
            InterlockedIncrement(&g_pkey_gen[i]);
            wr32(A0, (uint32_t)i);
            RET(0);
            return;
        }
    RET(P_EAGAIN);
}
static void pt_key_delete(Ctx *c) {
    uint32_t k = (uint32_t)A0;
    if (k == 0 || k >= PKEY_MAX || !g_pkey_used[k]) { RET(P_EINVAL); return; }
    g_pkey_dtor[k] = 0;
    InterlockedIncrement(&g_pkey_gen[k]);
    InterlockedExchange(&g_pkey_used[k], 0);
    RET(0);
}
static void pt_getspecific(Ctx *c) {
    uint32_t k = (uint32_t)A0;
    RET(k < PKEY_MAX && t_pkey && t_pkey->gen[k] == g_pkey_gen[k] ? t_pkey->value[k] : 0);
}
static void pt_setspecific(Ctx *c) {
    uint32_t k = (uint32_t)A0;
    if (k == 0 || k >= PKEY_MAX || !g_pkey_used[k]) { RET(P_EINVAL); return; }
    if (!t_pkey && !(t_pkey = calloc(1, sizeof *t_pkey))) { RET(P_ENOMEM); return; }
    t_pkey->value[k] = A1;
    t_pkey->gen[k] = g_pkey_gen[k];
    RET(0);
}
static void pkey_run_destructors(Ctx *c) {
    if (!t_pkey) return;
    for (int round = 0; round < 4; round++) {
        int any = 0;
        for (int k = 1; k < PKEY_MAX; k++) {
            uint64_t v = t_pkey->value[k], fn = g_pkey_dtor[k];
            if (!v || t_pkey->gen[k] != g_pkey_gen[k]) continue;
            t_pkey->value[k] = 0;
            if (fn && g_pkey_used[k]) { c->x[0] = v; call_guest(c, fn); any = 1; }
        }
        if (!any) break;
    }
    free(t_pkey);
    t_pkey = NULL;
}

/* attributes: only the stack size is used, kept host-side by the attribute's address */
static void pt_attr_init(Ctx *c) { obj(A0)->stack_size = 0; RET(0); }
static void pt_attr_setstacksize(Ctx *c) { obj(A0)->stack_size = A1; RET(0); }
static void pt_attr_getstacksize(Ctx *c) { Obj *o = obj(A0); wr64(A1, o->stack_size ? o->stack_size : 1u << 20); RET(0); }

static void pthread_release(Obj *o) {                 /* after the thread ended and was joined or detached */
    if (o->stack) { VirtualFree((void *)(uintptr_t)o->stack, 0, MEM_RELEASE); o->stack = 0; }
    if (o->thread) { CloseHandle(o->thread); o->thread = NULL; }
}
static DWORD WINAPI pthread_main(LPVOID arg) {
    Obj *o = arg;
    t_thread = o->key;
    Ctx *c = new_ctx(o->stack + o->stack_size);
    wr64(c->tpidr + 0x1f8, o->key);                   /* the ThreadType pointer, as for nn::os threads */
    thread_register(o, c);
    c->x[0] = o->arg;
    trace_printf("--- pthread %llx started (entry %llx)\n", (unsigned long long)o->key, (unsigned long long)o->fn);
    fp_look("its start");
    call_guest(c, o->fn);
    uint64_t ret = c->x[0];
    pkey_run_destructors(c);
    tls_run_destructors(c);
    thread_handles_cleanup();
    trace_printf("--- pthread %llx finished\n", (unsigned long long)o->key);
    EnterCriticalSection(&o->cs);
    o->retval = ret;
    o->finished = 1;
    int detached = o->detached;
    WakeAllConditionVariable(&o->cv);
    if (detached) pthread_release(o);
    LeaveCriticalSection(&o->cs);
    return 0;
}
/* (pthread_t *out, const pthread_attr_t *attr, void *(*start)(void *), void *arg) */
static void pt_create(Ctx *c) {
    uint64_t size = A1 ? obj(A1)->stack_size : 0;
    if (!size) size = 1u << 20;
    if (size < (256u << 10)) size = 256u << 10;
    size = (size + 0xffff) & ~0xffffull;
    uint8_t *tt = calloc(1, 0x400);                   /* the thread's ThreadType: never freed (pthread_t values stay unique) */
    void *stack = VirtualAlloc(NULL, (SIZE_T)size, MEM_RESERVE | MEM_COMMIT | OS_WW, PAGE_READWRITE);
    if (!tt || !stack) { free(tt); if (stack) VirtualFree(stack, 0, MEM_RELEASE); RET(P_EAGAIN); return; }
    rt_memtag("guest_pthread_stack", stack, size);
    Obj *o = obj((uint64_t)(uintptr_t)tt);
    o->fn = A2; o->arg = A3; o->stack = (uint64_t)(uintptr_t)stack; o->stack_size = size;
    o->priority = OS_DEFAULT_PRIORITY; o->ideal_core = OS_DEFAULT_CORE; o->core_mask = 1ull << OS_DEFAULT_CORE; o->core_set = 1;
    o->is_pthread = 1; o->detached = 0; o->finished = 0; o->name = 0;
    oslog("  pthread  entry %llx stack 0x%llx (called from %llx)\n", (unsigned long long)o->fn, (unsigned long long)size, (unsigned long long)c->x[30]);
    InterlockedIncrement(&g_thread_count);
    EnterCriticalSection(&o->cs);                     /* a detach before CreateThread returns must see o->thread */
    o->thread = CreateThread(NULL, (SIZE_T)256 << 20, pthread_main, o, STACK_SIZE_PARAM_IS_A_RESERVATION | CREATE_SUSPENDED, NULL);
    LeaveCriticalSection(&o->cs);
    if (!o->thread) { VirtualFree(stack, 0, MEM_RELEASE); o->stack = 0; o->is_pthread = 0; RET(P_EAGAIN); return; }
    SetThreadPriority(o->thread, host_priority(o->priority));
    apply_sched(o->thread, o->core_mask);
    wr64(A0, o->key);
    InterlockedIncrement(&g_th_began);
    ResumeThread(o->thread);
    RET(0);
}
static uint64_t pt_self_id(void) { return t_thread ? t_thread : (uint64_t)(uintptr_t)g_main_thread; }
static void pt_self(Ctx *c) { RET(pt_self_id()); }
static void pt_equal(Ctx *c) { RET(A0 == A1); }
/* pthread_join for nnlibc2.c too (the game's own pthread_join import): errno, or -1 when `t` is not a pthread_create thread */
int os_pthread_join(uint64_t t, uint64_t retval_out) {
    if (!t) return P_ESRCH;
    Obj *o = obj_peek(t);                             /* not obj(): no record is made for a handle that is no pthread */
    if (!o || !o->is_pthread) return -1;
    if (t == pt_self_id()) return P_EDEADLK;
    EnterCriticalSection(&o->cs);
    if (o->detached) { LeaveCriticalSection(&o->cs); return P_EINVAL; }
    while (!o->finished) SleepConditionVariableCS(&o->cv, &o->cs, INFINITE);
    if (retval_out) wr64(retval_out, o->retval);
    o->detached = 1;                                  /* joined: a second join or a detach is refused */
    LeaveCriticalSection(&o->cs);
    if (o->thread) WaitForSingleObject(o->thread, INFINITE);     /* the host thread has left pthread_main */
    EnterCriticalSection(&o->cs);
    pthread_release(o);
    LeaveCriticalSection(&o->cs);
    return 0;
}
static void pt_join(Ctx *c) { int r = os_pthread_join(A0, A1); RET(r < 0 ? P_ESRCH : r); }
static void pt_detach(Ctx *c) {
    Obj *o = A0 ? obj(A0) : NULL;
    if (!o || !o->is_pthread) { RET(P_ESRCH); return; }
    EnterCriticalSection(&o->cs);
    int r = o->detached ? P_EINVAL : 0;
    if (!r) { o->detached = 1; if (o->finished) pthread_release(o); }
    LeaveCriticalSection(&o->cs);
    RET(r);
}
/* (pthread_t, const char *name): kept like nn::os::SetThreadName, and given to Windows for debuggers */
static void pt_setname(Ctx *c) {
    const char *name = (const char *)(uintptr_t)A1;
    if (!A0 || !name) { RET(P_EINVAL); return; }
    Obj *o = obj(A0);
    o->name = (uint64_t)(uintptr_t)_strdup(name);
#ifdef _WIN32                                       /* (the debugger name is a Windows thing; POSIX builds keep only the name above) */
    typedef HRESULT (WINAPI *SetDesc)(HANDLE, PCWSTR);
    static SetDesc set_desc;
    static int looked;
    if (!looked) { set_desc = (SetDesc)(void *)GetProcAddress(GetModuleHandleA("kernel32.dll"), "SetThreadDescription"); looked = 1; }
    HANDLE h = o->thread ? o->thread : A0 == pt_self_id() ? GetCurrentThread() : NULL;
    if (set_desc && h) { wchar_t w[64]; MultiByteToWideChar(CP_UTF8, 0, name, -1, w, 64); w[63] = 0; set_desc(h, w); }
#endif
    RET(0);
}
static void pt_sched_yield(Ctx *c) { SwitchToThread(); RET(0); }

/* condition variables (statically initialised ones are all zero: found by address like the mutexes above) */
static void pcv_wait(Ctx *c) { SleepConditionVariableCS(&obj(A0)->cv, &obj(A1)->cs, INFINITE); RET(0); }
static void pcv_timedwait(Ctx *c) {                   /* (cond, mutex, const struct timespec *abstime): CLOCK_REALTIME deadline */
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    int64_t now = (int64_t)(((((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime) - 116444736000000000ULL) * 100);
    int64_t deadline = (int64_t)rd64(A2) * 1000000000LL + (int64_t)rd64(A2 + 8);
    if (!SleepConditionVariableCS(&obj(A0)->cv, &obj(A1)->cs, ns_to_ms(deadline - now))) { RET(GetLastError() == ERROR_TIMEOUT ? P_ETIMEDOUT : P_EINVAL); return; }
    RET(0);
}
static void pcv_signal(Ctx *c) { WakeConditionVariable(&obj(A0)->cv); RET(0); }
static void pcv_init(Ctx *c) { (void)obj(A0); RET(0); }

/* ---------------------------------------------------------------- misc */
static void os_ConvertToTick(Ctx *c) { RET((uint64_t)((double)(int64_t)A0 * (double)TICK_HZ / 1e9)); }
static void os_ConvertToTimeSpan(Ctx *c) { RET((uint64_t)((double)(int64_t)A0 * 1e9 / (double)TICK_HZ)); }
/* The console fills the buffer from a generator seeded with kernel entropy: unpredictable bytes. Same here, from the
 * system generator (RtlGenRandom). */
BOOLEAN NTAPI SystemFunction036(PVOID buffer, ULONG length);
/* Test switch SSBU_FIXED_SEED=<n> (track V, session 4): the bytes come from a splitmix64 stream seeded with n instead, so
 * that a scripted match meets the same random stage / CPU fighter in every run. Each call is logged (first 16). */
static int g_fr_mode = -1;
static volatile LONG g_fr_lock, g_fr_calls, g_fr_after;
static uint64_t g_fr_state;
/* R3 (rb_net.c, SSBU_RB_NET only): the seed both games agreed in the match handshake: from then on the bytes come from
 * it (the same stream on both PCs whatever each did in the menus); the first 16 calls after it are logged */
void host_fixed_random_reseed(uint64_t seed) {
    while (InterlockedExchange(&g_fr_lock, 1)) YieldProcessor();
    g_fr_state = seed * 0x9E3779B97F4A7C15ull + 1; g_fr_mode = 2; g_fr_after = 0;
    InterlockedExchange(&g_fr_lock, 0);
    printf("fixed seed: nn::os::GenerateRandomBytes from the agreed match seed on (%ld calls before)\n", (long)g_fr_calls);
}
int host_fixed_random(void *buffer, uint64_t size, const char *who, uint64_t lr) {
    if (g_fr_mode < 0) { const char *e = getenv("SSBU_FIXED_SEED"); if (e && *e) { g_fr_state = strtoull(e, NULL, 0) * 0x9E3779B97F4A7C15ull + 1; g_fr_mode = 1; } else g_fr_mode = 0; }
    if (!g_fr_mode) return 0;
    while (InterlockedExchange(&g_fr_lock, 1)) YieldProcessor();
    for (uint64_t i = 0; i < size; i += 8) {
        uint64_t z = (g_fr_state += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull; z = (z ^ (z >> 27)) * 0x94D049BB133111EBull; z ^= z >> 31;
        memcpy((uint8_t *)buffer + i, &z, size - i < 8 ? (size_t)(size - i) : 8);
    }
    LONG n = ++g_fr_calls;
    int after = g_fr_mode == 2 ? (int)++g_fr_after : 0;
    InterlockedExchange(&g_fr_lock, 0);
    if (n <= 16) printf("fixed seed: %s call %ld, %llu bytes, caller %llx\n", who, n, (unsigned long long)size, (unsigned long long)lr);
    if (after && after <= 16) printf("fixed seed: after the match seed: %s call %ld, %llu bytes, caller %llx\n", who, n, (unsigned long long)size, (unsigned long long)lr);
    return 1;
}
static void os_GenerateRandomBytes(Ctx *c) {
    uint8_t *p = (uint8_t *)(uintptr_t)A0;
    if (host_fixed_random(p, A1, "nn::os::GenerateRandomBytes", c->x[30] - 4)) return;
    for (uint64_t done = 0; done < A1;) {
        ULONG n = A1 - done > 0x10000000 ? 0x10000000 : (ULONG)(A1 - done);
        if (!SystemFunction036(p + done, n)) guest_trap("nn::os::GenerateRandomBytes: the system random generator failed", c->x[30] - 4);
        done += n;
    }
}

#define OS(n) "_ZN2nn2os" n
static const ImportDef thread_imports[] = {
    {OS("12CreateThreadEPNS0_10ThreadTypeEPFvPvES3_S3_mi"), os_CreateThread},
    {OS("12CreateThreadEPNS0_10ThreadTypeEPFvPvES3_S3_mii"), os_CreateThreadOnCore},
    {OS("25GetCurrentProcessorNumberEv"), os_GetCurrentCoreNumber}, {OS("20GetCurrentCoreNumberEv"), os_GetCurrentCoreNumber},
    {OS("11StartThreadEPNS0_10ThreadTypeE"), os_StartThread}, {OS("10WaitThreadEPNS0_10ThreadTypeE"), os_WaitThread},
    {OS("13DestroyThreadEPNS0_10ThreadTypeE"), os_DestroyThread}, {OS("13SetThreadNameEPNS0_10ThreadTypeEPKc"), os_SetThreadName},
    {OS("17SetThreadCoreMaskEPNS0_10ThreadTypeEim"), os_SetThreadCoreMask}, {OS("17GetThreadCoreMaskEPiPmPKNS0_10ThreadTypeE"), os_GetThreadCoreMask},
    {OS("26GetThreadAvailableCoreMaskEv"), os_AvailableCoreMask},
    {OS("16GetCurrentThreadEv"), os_GetCurrentThread}, {OS("17GetThreadPriorityEPKNS0_10ThreadTypeE"), os_GetThreadPriority},
    {OS("24GetThreadCurrentPriorityEPKNS0_10ThreadTypeE"), os_GetThreadPriority},
    {OS("20ChangeThreadPriorityEPNS0_10ThreadTypeEi"), os_ChangeThreadPriority}, {OS("11GetThreadIdEPKNS0_10ThreadTypeE"), os_GetThreadId},
    {OS("11YieldThreadEv"), os_YieldThread}, {OS("11SleepThreadENS_8TimeSpanE"), os_SleepThread},
    {OS("19GetCurrentStackInfoEPmS1_"), os_GetCurrentStackInfo},
    {OS("15AllocateTlsSlotEPNS0_7TlsSlotEPFvmE"), os_AllocateTlsSlot}, {OS("18SdkAllocateTlsSlotEPNS0_7TlsSlotEPFvmE"), os_AllocateTlsSlot},
    {OS("11FreeTlsSlotENS0_7TlsSlotE"), os_FreeTlsSlot}, {OS("11GetTlsValueENS0_7TlsSlotE"), os_GetTlsValue}, {OS("11SetTlsValueENS0_7TlsSlotEm"), os_SetTlsValue},
    {OS("15InitializeMutexEPNS0_9MutexTypeEbi"), mtx_init}, {OS("13FinalizeMutexEPNS0_9MutexTypeE"), nothing},
    {OS("9LockMutexEPNS0_9MutexTypeE"), mtx_lock}, {OS("11UnlockMutexEPNS0_9MutexTypeE"), mtx_unlock}, {OS("12TryLockMutexEPNS0_9MutexTypeE"), mtx_trylock},
    {"pthread_mutex_init", ret0}, {"pthread_mutex_destroy", ret0}, {"pthread_mutex_lock", pmtx_lock}, {"pthread_mutex_unlock", pmtx_unlock},
    {"pthread_mutex_trylock", pmtx_trylock},
    {"_ZNSt3__15mutex4lockEv", mtx_lock}, {"_ZNSt3__15mutex6unlockEv", mtx_unlock}, {"_ZNSt3__15mutex8try_lockEv", mtx_trylock},
    {"_ZNSt3__115recursive_mutex4lockEv", mtx_lock}, {"_ZNSt3__115recursive_mutex6unlockEv", mtx_unlock},
    {"_ZNSt3__115recursive_mutex8try_lockEv", mtx_trylock},
    {OS("15InitializeEventEPNS0_9EventTypeEbNS0_14EventClearModeE"), ev_init}, {OS("13FinalizeEventEPNS0_9EventTypeE"), nothing},
    {OS("11SignalEventEPNS0_9EventTypeE"), ev_signal}, {OS("10ClearEventEPNS0_9EventTypeE"), ev_clear}, {OS("9WaitEventEPNS0_9EventTypeE"), ev_wait},
    {OS("14TimedWaitEventEPNS0_9EventTypeENS_8TimeSpanE"), ev_timedwait},
    {OS("20InitializeLightEventEPNS0_14LightEventTypeEbNS0_14EventClearModeE"), ev_init}, {OS("18FinalizeLightEventEPNS0_14LightEventTypeE"), nothing},
    {OS("16SignalLightEventEPNS0_14LightEventTypeE"), ev_signal}, {OS("15ClearLightEventEPNS0_14LightEventTypeE"), ev_clear},
    {OS("14WaitLightEventEPNS0_14LightEventTypeE"), ev_wait},
    {OS("18DestroySystemEventEPNS0_15SystemEventTypeE"), nothing}, {OS("16ClearSystemEventEPNS0_15SystemEventTypeE"), ev_clear},
    {OS("18TryWaitSystemEventEPNS0_15SystemEventTypeE"), ev_trywait}, {OS("15WaitSystemEventEPNS0_15SystemEventTypeE"), ev_wait},
    {OS("20TimedWaitSystemEventEPNS0_15SystemEventTypeENS_8TimeSpanE"), ev_timedwait},
    {OS("27InitializeConditionVariableEPNS0_21ConditionVariableTypeE"), mtx_init}, {OS("25FinalizeConditionVariableEPNS0_21ConditionVariableTypeE"), nothing},
    {OS("21WaitConditionVariableEPNS0_21ConditionVariableTypeEPNS0_9MutexTypeE"), cv_wait},
    {OS("26TimedWaitConditionVariableEPNS0_21ConditionVariableTypeEPNS0_9MutexTypeENS_8TimeSpanE"), cv_timedwait},
    {OS("23SignalConditionVariableEPNS0_21ConditionVariableTypeE"), cv_signal}, {OS("26BroadcastConditionVariableEPNS0_21ConditionVariableTypeE"), cv_broadcast},
    {"_ZNSt3__118condition_variable4waitERNS_11unique_lockINS_5mutexEEE", std_cv_wait},
    {"_ZNSt3__118condition_variable15__do_timed_waitERNS_11unique_lockINS_5mutexEEENS_6chrono10time_pointINS5_12system_clockENS5_8durationIxNS_5ratioILl1ELl1000000000EEEEEEE", std_cv_timedwait},
    {"_ZNSt3__118condition_variable10notify_oneEv", cv_signal}, {"_ZNSt3__118condition_variable10notify_allEv", cv_broadcast},
    {"pthread_cond_broadcast", cv_broadcast}, {"pthread_cond_destroy", ret0},
    {OS("19InitializeSemaphoreEPNS0_13SemaphoreTypeEii"), sem_init}, {OS("17FinalizeSemaphoreEPNS0_13SemaphoreTypeE"), nothing},
    {OS("16AcquireSemaphoreEPNS0_13SemaphoreTypeE"), sem_acquire}, {OS("16ReleaseSemaphoreEPNS0_13SemaphoreTypeE"), sem_release},
    {OS("22InitializeMessageQueueEPNS0_16MessageQueueTypeEPmm"), mq_init}, {OS("20FinalizeMessageQueueEPNS0_16MessageQueueTypeE"), nothing},
    {OS("16SendMessageQueueEPNS0_16MessageQueueTypeEm"), mq_send}, {OS("19TrySendMessageQueueEPNS0_16MessageQueueTypeEm"), mq_trysend},
    {OS("15JamMessageQueueEPNS0_16MessageQueueTypeEm"), mq_jam}, {OS("18TryJamMessageQueueEPNS0_16MessageQueueTypeEm"), mq_tryjam},
    {OS("19ReceiveMessageQueueEPmPNS0_16MessageQueueTypeE"), mq_receive}, {OS("22TryReceiveMessageQueueEPmPNS0_16MessageQueueTypeE"), mq_tryreceive},
    {OS("24TimedReceiveMessageQueueEPmPNS0_16MessageQueueTypeENS_8TimeSpanE"), mq_timedreceive},
    {OS("19InitializeMultiWaitEPNS0_13MultiWaitTypeE"), mw_init}, {OS("17FinalizeMultiWaitEPNS0_13MultiWaitTypeE"), nothing},
    {OS("25InitializeMultiWaitHolderEPNS0_19MultiWaitHolderTypeEPNS0_10ThreadTypeE"), mw_holder_init},
    {OS("25InitializeMultiWaitHolderEPNS0_19MultiWaitHolderTypeEPNS0_9EventTypeE"), mw_holder_init},
    {OS("23FinalizeMultiWaitHolderEPNS0_19MultiWaitHolderTypeE"), nothing},
    {OS("19LinkMultiWaitHolderEPNS0_13MultiWaitTypeEPNS0_19MultiWaitHolderTypeE"), mw_link},
    {OS("21UnlinkMultiWaitHolderEPNS0_19MultiWaitHolderTypeE"), mw_unlink},
    {OS("26SetMultiWaitHolderUserDataEPNS0_19MultiWaitHolderTypeEm"), mw_set_user},
    {OS("26GetMultiWaitHolderUserDataEPKNS0_19MultiWaitHolderTypeE"), mw_get_user},
    {OS("7WaitAnyEPNS0_13MultiWaitTypeE"), mw_waitany}, {OS("10TryWaitAnyEPNS0_13MultiWaitTypeE"), mw_trywaitany},
    {OS("15InitializeFiberEPNS0_9FiberTypeEPFS2_PvES3_S3_mi"), fib_init}, {OS("13FinalizeFiberEPNS0_9FiberTypeE"), fib_finalize},
    {OS("13SwitchToFiberEPNS0_9FiberTypeE"), fib_switch}, {OS("15GetCurrentFiberEv"), fib_current},
    {OS("13ConvertToTickENS_8TimeSpanE"), os_ConvertToTick}, {OS("17ConvertToTimeSpanENS0_4TickE"), os_ConvertToTimeSpan},
    {OS("19GenerateRandomBytesEPvm"), os_GenerateRandomBytes},
    /* names only the Skyline plugins import (hostrt.c keeps them for nnro.c's binding) */
    {OS("26InitializeReaderWriterLockEPNS0_20ReaderWriterLockTypeE"), rw_init}, {OS("24FinalizeReaderWriterLockEPNS0_20ReaderWriterLockTypeE"), nothing},
    {OS("15AcquireReadLockEPNS0_20ReaderWriterLockTypeE"), rw_acquire_read}, {OS("15ReleaseReadLockEPNS0_20ReaderWriterLockTypeE"), rw_release_read},
    {OS("16AcquireWriteLockEPNS0_20ReaderWriterLockTypeE"), rw_acquire_write}, {OS("16ReleaseWriteLockEPNS0_20ReaderWriterLockTypeE"), rw_release_write},
    {OS("18TryAcquireReadLockEPNS0_20ReaderWriterLockTypeE"), rw_tryacquire_read}, {OS("19TryAcquireWriteLockEPNS0_20ReaderWriterLockTypeE"), rw_tryacquire_write},
    {OS("14IsReadLockHeldEPKNS0_20ReaderWriterLockTypeE"), rw_is_read_held},
    {OS("30IsWriteLockHeldByCurrentThreadEPKNS0_20ReaderWriterLockTypeE"), rw_is_write_held_by_me},
    {OS("29IsReaderWriterLockOwnerThreadEPKNS0_20ReaderWriterLockTypeE"), rw_is_write_held_by_me},
    {OS("17CreateSystemEventEPNS0_15SystemEventTypeENS0_14EventClearModeEb"), sev_create},
    {OS("17SignalSystemEventEPNS0_15SystemEventTypeE"), ev_signal},
    {"__nnmusl_ErrnoLocation", musl_errno_location},
    {"pthread_create", pt_create}, {"__pthread_join", pt_join}, {"pthread_detach", pt_detach},      /* pthread_join: nnlibc2.c (main imports it) */
    {"pthread_self", pt_self}, {"pthread_equal", pt_equal}, {"pthread_setname_np", pt_setname}, {"sched_yield", pt_sched_yield},
    {"pthread_attr_init", pt_attr_init}, {"pthread_attr_destroy", ret0}, {"pthread_attr_setstacksize", pt_attr_setstacksize},
    {"pthread_attr_getstacksize", pt_attr_getstacksize},
    {"pthread_key_create", pt_key_create}, {"pthread_key_delete", pt_key_delete},
    {"pthread_getspecific", pt_getspecific}, {"pthread_setspecific", pt_setspecific},
    {"pthread_cond_init", pcv_init}, {"pthread_cond_wait", pcv_wait}, {"pthread_cond_timedwait", pcv_timedwait},
    {"pthread_cond_signal", pcv_signal}, {"pthread_condattr_init", ret0}, {"pthread_condattr_destroy", ret0},
    {"pthread_condattr_setclock", ret0},
};

void register_thread_imports(void) {
    register_imports(thread_imports, (int)(sizeof thread_imports / sizeof thread_imports[0]));
}
int guest_thread_count(void) { return (int)g_thread_count; }

/* (rb-8ms round 15, 2026-11-15) SSBU_JOB_WORKERS=<n> (default 0 = off, the game's own 3): n MORE task workers in the game's first job pool.
 * The game's job system (pool init 0x7103549620, called twice at start-up from 0x7103750890 / 0x7103750904; pool table 0x7105332f58) makes
 * one worker per console core 0..2 whose bit is in the pool's core mask (a loop to 2 written in the code): pool 0 has mask 6 (TaskWorker1
 * and TaskWorker2, priority 8; core 0 is the main thread itself, its worker struct at pool + 0x48), pool 1 mask 7 (TaskWorker0..2, priority
 * 23, almost idle in a match). Everything else of the pool is sized at run time: the per-core worker list (pool + 0x30, vector of worker
 * structs, read by the kick 0x7103549170: a job for core i goes to entry i, a job for any core into the shared queue and EVERY entry's event
 * is signalled), the thread list (pool + 0x18); a worker (0x7103549e20) makes its own struct, stores it at list[index], and runs the job loop
 * 0x710354a120 (its own queue, the shared queue, its parked fibres) on a fibre. The game's code asks the core number in five places (an
 * allocator's arena choice, 0x7103760d50, among them): the extra workers say they are on console core 1 / 2 (as TaskWorker1 / 2) so no
 * per-core table is read past its 3 entries. Bench profile (round 14, r14_pmc_bf1): in the start of a real pass main runs ~58% of the
 * render preparation jobs while TaskWorker1 is busy with its own and TaskWorker2 wakes late. Here, after the game's init of pool 0 (its two
 * workers registered first: the list is grown while nobody else can read it, the pool is not published yet), the list is grown to 3 + n
 * and n more threads "TaskWorker3".. are made exactly as the game's loop makes them (same closure, thread object, priority, stack size). The
 * rollback runtime treats them like the others (held / placed / moved by the name "TaskWorker"). Both games of a room must use the same
 * n (the heap at start-up differs). SSBU_JOB_WORKERS_CORE=<1|2|0>: the console core they claim (0 = alternate 1 / 2, default).
 * RESULT (round 15, standard bench, r15m1): the workers run and take jobs (0.6-0.8 ms per frame each), 0 crashes in 3 benches, but the
 * six-stage mean is WORSE: n=2 7.243 (n2) and n=4 7.157 against 7.048 (n2): every TaskWorker more is held / asked at every hold (pre
 * +0.08..0.1 ms) and the re-run passes got slower; main's real-pass cycles did not fall (JOBSTAT: of main's job kicks ~40% are for core 0,
 * i.e. main's own queue, and those are kicked and waited for one at a time). Kept as an option, OFF; not paired, no picture check. */
int hook_install(uint64_t addr, void (*repl)(Ctx *, void *), void *user, ImportFn *orig);
static ImportFn g_jw_orig; static int g_jw_n, g_jw_core, g_jw_made;
static uint64_t jw_alloc(Ctx *c, uint64_t size) { c->x[0] = 0x10; c->x[1] = size; call_guest(c, GA(0x710392dce0ull)); return c->x[0]; }
static int jw_vec_push(Ctx *c, uint64_t v, uint64_t val) {          /* libc++ vector<T *> at v: begin, end, capacity */
    uint64_t b = rd64(v), e = rd64(v + 8), cap = rd64(v + 16);
    if (e < cap) { wr64(e, val); wr64(v + 8, e + 8); return 1; }
    uint64_t n = (e - b) / 8, nc = 2 * ((cap - b) / 8); if (nc < n + 1) nc = n + 1;
    uint64_t nb = jw_alloc(c, nc * 8); if (!nb) return 0;
    for (uint64_t i = 0; i < n; i++) wr64(nb + 8 * i, rd64(b + 8 * i));
    wr64(nb + 8 * n, val); wr64(v, nb); wr64(v + 8, nb + 8 * (n + 1)); wr64(v + 16, nb + 8 * nc);
    if (b) { c->x[0] = b; call_guest(c, GA(0x710392e590ull)); }
    return 1;
}
static void jw_pool_init(Ctx *c, void *user) {
    (void)user;
    uint64_t pool = c->x[0], cfg = c->x[2]; uint32_t id = (uint32_t)c->x[1];
    uint32_t mask = rd32(cfg); uint8_t pc = rd8(cfg + 4); uint32_t ss = rd32(cfg + 8);
    g_jw_orig(c);
    printf("job workers: pool %u at %llx: core mask %x, priority class %u, stack 0x%x\n", id, (unsigned long long)pool, mask, pc, ss);
    if (id != 0 || g_jw_n <= 0 || g_jw_made) return;
    uint64_t save[32]; memcpy(save, c->x, sizeof save);
    ULONGLONG t0 = GetTickCount64(); int ok = 1;
    for (int i = 0; i < 3; i++) {                                 /* the game's workers have stored their struct in the list */
        if (!(mask >> i & 1)) continue;
        while (!rd64(rd64(pool + 0x30) + 8 * (uint64_t)i)) { if (GetTickCount64() - t0 > 3000) { ok = 0; break; } Sleep(1); }
    }
    if (ok && (rd64(pool + 0x38) - rd64(pool + 0x30)) / 8 != 3) ok = 0;
    for (int k = 0; ok && k < g_jw_n; k++) ok = jw_vec_push(c, pool + 0x30, 0);      /* every slot first: the new workers store into it */
    uint64_t P = (c->x[31] - 0x200) & ~15ull; c->x[31] = P;        /* the parameter block on the guest stack, below the caller's frame */
    for (int k = 0; ok && k < g_jw_n; k++) {
        int i = 3 + k, core = g_jw_core ? g_jw_core : 1 + (k & 1);
        for (int b = 0; b < 0x100; b += 8) wr64(P + b, 0);
        wr64(P + 0x00, GA(0x710522ec50ull)); wr64(P + 0x08, pool); wr64(P + 0x10, (uint64_t)i); wr64(P + 0x20, P);   /* std::function of the worker body 0x7103549e20 (pool, index) */
        wr32(P + 0x30, pc <= 2 ? pc + 2u : 3u); wr64(P + 0x38, 1ull << core);
        const char nm[] = "TaskWorker"; for (int j = 0; j < 10; j++) wr8(P + 0x40 + j, (uint8_t)nm[j]);
        wr8(P + 0x4a, (uint8_t)('0' + i)); wr8(P + 0x4b, 0); wr8(P + 0x81, 11); wr8(P + 0x82, 0); wr64(P + 0x88, ss);
        uint64_t t = jw_alloc(c, 0x260); if (!t) { ok = 0; break; }
        for (int b = 0; b < 0x260; b += 8) wr64(t + b, 0);
        wr64(t, GA(0x71052410c8ull)); wr32(t + 0x40, 3);
        c->x[0] = t; c->x[1] = P; c->x[8] = P + 0xf0; call_guest(c, GA(0x71037cc810ull));
        ok = jw_vec_push(c, pool + 0x18, t);
        if (ok) g_jw_made++;
    }
    memcpy(c->x, save, sizeof save);
    printf("job workers: SSBU_JOB_WORKERS=%d: %d more task workers made in pool 0 (%s; console core %s)\n", g_jw_n, g_jw_made, ok ? "ok" : "STOPPED", g_jw_core ? (g_jw_core == 1 ? "1" : "2") : "1 / 2");
    fflush(stdout);
}
int job_workers_extra(void) { return g_jw_made; }
void job_workers_init(void) {                                      /* boot.c, before nnMain */
    const char *e = getenv("SSBU_JOB_WORKERS"); g_jw_n = e ? atoi(e) : 0; if (g_jw_n > 6) g_jw_n = 6;
    const char *k = getenv("SSBU_JOB_WORKERS_CORE"); g_jw_core = k ? atoi(k) : 0; if (g_jw_core < 0 || g_jw_core > 2) g_jw_core = 0;
    if (g_jw_n <= 0) return;
    if (!hook_install(GA(0x7103549620ull), jw_pool_init, NULL, &g_jw_orig)) { printf("job workers: hook on the pool init FAILED\n"); g_jw_n = 0; }
}
