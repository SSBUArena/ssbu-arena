/* runtime/r1_table.h: a sweep that comes while a thread is held inside bt_commit must find what another thread marked in that page.
 * One thread opens a page of the table and is stopped at place STOP (1..4); a second one marks in the same page; then the sweep looks as
 * r1_ring.c bt_fold does. Also bt_reset at that moment, and after it: a page opened later is found. test_table.py plants the faults. */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static volatile LONG g_stop, g_there, g_go;
static __declspec(thread) int t_first;
#define BT_TEST(n) do { if (t_first && g_stop == (n)) { g_there = 1; while (!g_go) Sleep(0); } } while (0)
#define R1_BT 0x10000000ull
#define R1_BT_MASK 0x1fffffffu
#define R1_BT_BYTES 0x20000000ull
#define R1_LOW 0x6000000000ull
#define R1_LOW_BYTES 0x2000000000ull
#define R1_BT_OF(a) ((uint8_t *)(uintptr_t)(R1_BT + (((uint64_t)(a) >> 8) & R1_BT_MASK)))
#define R1_PUT_SMALL 0
#define R1_PUT_GAME 1
#define R1_PUT_HEAP 2
#include "r1_table.h"
static uint64_t g_at;
static DWORD WINAPI first(void *x) { (void)x; t_first = 1; *R1_BT_OF(g_at) = 1; return 0; }              /* as the game's code: a fault, bt_veh */
static DWORD WINAPI second(void *x) { (void)x; *R1_BT_OF(g_at + 0x5000) = 1; return 0; }
static int look(uint64_t a) {                            /* 1 = the mark of address a is found, and all found ones cleared */
    int got = 0; long n = g_bt_n; uint8_t *want = R1_BT_OF(a);
    for (long i = 0; i < n; i++) { uint32_t p = g_bt_list[i]; if (!p) continue; uint8_t *t = (uint8_t *)(uintptr_t)(R1_BT + ((uint64_t)(p - 1) << 12));
        for (int k = 0; k < 4096; k++) if (t[k]) { t[k] = 0; if (t + k == want) got = 1; } }
    static uint32_t more[BT_PAGES]; long m = bt_missed(more, BT_PAGES);
    for (long i = 0; i < m; i++) { uint8_t *t = (uint8_t *)(uintptr_t)(R1_BT + ((uint64_t)more[i] << 12)); for (int k = 0; k < 4096; k++) if (t[k]) { t[k] = 0; if (t + k == want) got = 1; } }
    return got;
}
int main(void) {
    int bad = 0, runs = 0; setvbuf(stdout, NULL, _IONBF, 0); if (!r1_marks_start()) { printf("the table could not be put at its place\n"); return 2; }
    for (int stop = 1; stop <= 4; stop++) for (int reset = 0; reset < 2; reset++) for (int k = 0; k < 4; k++, runs++) {
        g_at = R1_LOW + ((uint64_t)(stop * 1000 + reset * 100 + k + 1) << 20); g_go = g_there = 0; g_stop = stop;
        HANDLE a = CreateThread(NULL, 0, first, NULL, 0, NULL); for (int t = 0; !g_there; t++) { if (t > 4000) { printf("place %d never reached\n", stop); return 3; } Sleep(1); }
        SuspendThread(a); CONTEXT c; c.ContextFlags = CONTEXT_CONTROL; GetThreadContext(a, &c);
        long more = 0; if (reset) { more = g_bt_n + 4; bt_reset(); }      /* (then so many other pages opened that the list comes again to the place the held thread has in it) */
        HANDLE b = CreateThread(NULL, 0, second, NULL, 0, NULL); if (WaitForSingleObject(b, 5000)) { printf("the second thread waits for the held one\n"); return 4; } CloseHandle(b);
        int f = look(g_at + 0x5000); if (!f) { bad++; if (k == 0) printf("stopped at %d%s: the second thread's mark is not found\n", stop, reset ? ", table reset" : ""); }
        for (long i = 0; i < more; i++) *R1_BT_OF(R1_LOW + ((uint64_t)(20000 + 400 * runs + i) << 20)) = 1;
        g_go = 1; ResumeThread(a); WaitForSingleObject(a, INFINITE); CloseHandle(a); g_stop = 0;
        if (!look(g_at)) { bad++; if (k == 0) printf("stopped at %d%s: the held thread's own mark is not found after it went on\n", stop, reset ? ", table reset" : ""); }
        int lost = 0; for (long i = 0; i < more; i++) *R1_BT_OF(R1_LOW + ((uint64_t)(20000 + 400 * runs + i) << 20)) = 1;
        for (long i = 0; i < more; i++) { uint64_t y = R1_LOW + ((uint64_t)(20000 + 400 * runs + i) << 20); lost += !look(y); *R1_BT_OF(y) = 0; for (long q = i + 1; q < more; q++) *R1_BT_OF(R1_LOW + ((uint64_t)(20000 + 400 * runs + q) << 20)) = 1; }
        if (lost) { bad++; if (k == 0) printf("stopped at %d, table reset: %d of the pages opened meanwhile are not looked at any more\n", stop, lost); }
        uint64_t x = R1_LOW + ((uint64_t)(50000 + runs) << 20); *R1_BT_OF(x) = 1; *R1_BT_OF(g_at) = 1;
        if (!look(x)) { bad++; if (k == 0) printf("a page opened later is not found\n"); }
        *R1_BT_OF(g_at) = 1; if (!look(g_at)) { bad++; if (k == 0) printf("stopped at %d%s: the page is not looked at any more\n", stop, reset ? ", table reset" : ""); }
        if (k == 2) bt_reset();
        *R1_BT_OF(g_at) = 1; if (!look(g_at)) { bad++; if (k == 2) printf("after a reset the page is not found\n"); }
    }
    printf("%d runs, %d marks lost\n", runs, bad); return bad != 0;
}
