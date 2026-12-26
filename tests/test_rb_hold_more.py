"""A hold of the rollback counts the guest threads once more before it is complete (r1_state.c th_more): a thread started by one that ran on
until its own hold is held too, one that is just starting is waited for, and a hold that cannot have it lets every thread go. At a load
such a thread is counted (born_late). The functions are the runtime's own; the threads are made up, no game."""
import unittest

import src_cut

HEAD = r'''
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define LOG(...) ((void)0)
typedef struct { uint64_t x[31], import_from; const char *in_import; } Ctx;
/* the made-up threads: 1 starts another (`starts`) when it is first held; `late` = that one takes its place only after so many asks */
static Ctx ctx[16]; static int nthr, susp[16], starts, late, starting, never;
static long let_go;
static int os_threads_starting(long *b) { if (starting && !never && --late <= 0) { starting = 0; nthr++; } *b = let_go; return starting; }
static int guest_thread_info(int i, Ctx **c, const char **name, HANDLE *h) { if (i >= nthr) return 0; *c = &ctx[i]; *name = "t"; *h = (HANDLE)(uintptr_t)(i + 1); return 1; }
static DWORD fake_suspend(HANDLE h) { int i = (int)(uintptr_t)h - 1; if (i == 1 && starts) { starts = 0; if (late || never) starting = 1; else nthr++; } return susp[i]++; }
static DWORD fake_resume(HANDLE h) { return susp[(int)(uintptr_t)h - 1]--; }
#define SuspendThread fake_suspend
#define ResumeThread fake_resume
#define GetThreadId(h) 7u
static DWORD guest_thread_tid(int i, HANDLE h) { return 7; }
static uint64_t *os_guest_tls(int i) { return NULL; }
static double now_ms(void) { LARGE_INTEGER t, f; QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f); return t.QuadPart * 1000.0 / f.QuadPart; }
static int g_audio_free, g_park_ms = 5, g_th_mismatch, g_hp_on, g_snd_keep, g_nsnd_kept, g_ra_skip_why[4], g_nborn; static double g_ra_park_ms = 5;
static long long g_hp_holds, g_hold_par_fast, g_hold_par_ok, g_hold_par_back, g_sockwait_holds; static uint64_t g_snd_rsp[4], g_snd_rip[4], g_tb_rsp, g_tb_rip;
static const char *g_ra_busy, *g_ra_busy_imp; static char g_born[2048];
static int waiting_import(const char *s) { return s != NULL; } static int sock_wait_mark(const char *s) { return 0; } static int th_blocked(HANDLE h) { return 1; }
static int rgs_wanted(void) { return 1; } static int ra_free(const char *n) { return 0; } static int ra_audio(const char *n) { return 0; } static int ra_peek(void) { return 0; }
static int snd_kept_at(HANDLE h) { return -1; } static void hp_add(const char *n, double a, int b) {}
'''
MAIN = r'''
#define CHECK(x) do { if (!(x)) { printf("failed: %s (line %d)\n", #x, __LINE__); return 1; } } while (0)
static void fresh(int s, int l, int nv) { memset(susp, 0, sizeof susp); nthr = 3; starts = s; late = l; never = nv; starting = 0; g_hold_more_n = g_hold_more_fail = 0; for (int i = 0; i < 16; i++) { ctx[i].in_import = "Wait"; ctx[i].import_from = i; } }
static int held(int n) { int k = 0; for (int i = 0; i < 16; i++) k += susp[i] == (i < n); return k == 16; }      /* the first n once, the others not */
int main(void) {
    int on = hold_more_on();
    for (int p = 0; p < 2; p++) {                                               /* the rollback's hold; the savestate's */
#define HOLD() (p ? (park(0), 1) : ra_hold_save())
        fresh(0, 0, 0); CHECK(HOLD() && held(3) && g_nth == 3 && g_ninfo == 3 && !g_hold_more_n);
        fresh(1, 0, 0); CHECK(HOLD());
        if (!on) { CHECK(nthr == 4 && held(3) && g_nth == 3); continue; }       /* (as before: the new one runs on) */
        CHECK(held(4) && g_nth == 4 && g_ninfo == 4 && g_th[3].held && g_th[3].from == 3 && g_hold_more_n == 1);
        fresh(1, 50, 0); CHECK(HOLD() && held(4) && g_ninfo == 4);              /* it had no place yet: waited for */
    }
    if (on) { fresh(1, 0, 1); CHECK(!ra_hold_save() && held(0) && g_hold_more_fail == 1); starting = 0;     /* never there: no hold, everybody goes on */
        for (int i = 0; i < g_nth; i++) CHECK(!g_th[i].held);
        /* one that is lost for good: the holds fail for 500 ms, and work again after that; a new one is waited for as before */
        double t0 = now_ms(); int bad = 0; g_th_wait0 = 0; fresh(0, 0, 1); starting = 1; while (!ra_hold_save()) { bad++; CHECK(held(0) && now_ms() - t0 < 900); }
        CHECK(bad > 10 && held(3) && g_th_lost == 1 && now_ms() - t0 > 450);
        memset(susp, 0, sizeof susp); CHECK(ra_hold_save() && held(3)); memset(susp, 0, sizeof susp); let_go++; starting = 2; CHECK(!ra_hold_save() && held(0));
        starting = 0; CHECK(ra_hold_save() && held(3) && g_th_lost == 0); }
    /* a load to a state with 3 threads: the 4th was made after it, the 5th while the others were held */
    fresh(0, 0, 0); nthr = 4; g_ninfo = 3; stop_born_threads(); CHECK(g_nborn == 1 && susp[3] == 1 && born_late(5) == 0);
    nthr = 5; CHECK(born_late(5) == on && susp[4] == 0);
    stop_born_more(); CHECK(g_nborn == 2 && susp[3] == 1 && susp[4] == 1 && born_late(5) == 0);
    printf("ok\n"); return 0;
}
'''


@unittest.skipUnless(src_cut.HAVE, 'Windows, with clang')
class HoldMore(unittest.TestCase):
    def test_hold(self):
        code = HEAD + src_cut.source('r1_state.c')[next(i for i, l in enumerate(src_cut.source('r1_state.c')) if l.startswith('typedef struct { HANDLE h; Ctx *c; const char *name;'))] + '\n'
        code += 'static Th g_th[256]; static int g_nth, g_ninfo;\nstatic int hf_same(Th *t) { return 0; } static void hf_note(Th *t) {}\n'
        code += src_cut.region('r1_state.c', 'static struct { HANDLE h; int timeouts; } g_tmo', 'static void slow_report(')
        code += src_cut.region('r1_state.c', 'static int g_born_o, g_born_to;', 'static void restore(Ctx *c)')
        code += src_cut.cut('r1_state.c', 'static int ra_hold_save(void)')
        self.assertEqual(src_cut.run(code + MAIN, *[((), {'SSBU_RB_HOLDMORE': m}) for m in ('1', '0')]), ['ok', 'ok'])


if __name__ == '__main__':
    unittest.main()
