/* Host display: a real window, 60 Hz pacing and the guest's vsync event.
 * The window's contents are drawn by nvn_gl.c, whose render thread owns the OpenGL context. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <math.h>
#include "runtime.h"
#include "hostrt.h"
#include "gfx_options.h"
#include "pace_auto.h"                              /* what vsync = auto locks to, and when it leaves the lock */

#define A0 (c->x[0])
#define A1 (c->x[1])
#define RET(v) (c->x[0] = (uint64_t)(v))
#define WIDTH 1280
#define HEIGHT 720
#define FRAME_NS 16666667LL

void os_init_event(uint64_t key, int autoclear);      /* os_threads.c */
void os_signal_event(uint64_t key);

static HWND g_hwnd;
#ifdef _WIN32
static HICON g_icon_small, g_icon_big;                /* Arena's multi-resolution window/taskbar icon */
#endif
static volatile LONG g_ready;
static volatile LONG64 g_frames;
uint64_t present_frames(void) { return (uint64_t)g_frames; }      /* (Ranked sets, os_port.h) the pictures shown so far */
static int title_stats(void) {
    const char *stats = getenv("SSBU_TITLE_STATS");
    return gfx_options()->overlay || (stats && atoi(stats));
}
volatile LONG64 g_prof15_frame;                       /* presented frames, read by prof15.c (SSBU_PROF15, test only; included by boot.c) */
void nvn_gl_start(void *hwnd);                        /* nvn_gl.c */
void nvn_gl_report(FILE *out);
static uint64_t g_vsync_event;
static LARGE_INTEGER g_freq;

/* P3 round 3: ONE refresh clock. The game counts the signals of the vsync event on a thread of its own ("VSync Count
 * Thread", 0x7103810a40: window object + 0x138) and, at every present (0x710386fc30), advances its frame counter
 * (0x710593a440) by the number of refreshes counted since the previous present. So the refresh count IS the game's
 * time. Before this, the event came from a Sleep() loop and presentation was held by a second, independent 60 Hz
 * clock that restarted its phase after every late frame: between two presents the game counted 0, 1 or 2 refreshes,
 * and "0" counts as one step while "2" counts as two, so the match clock gained (10.77 s per 600 frames).
 * Now: refresh n happens at t0 + n/60 s; at each one the vsync event is signalled and then the frames waiting to be
 * shown are released. A frame queued between refresh n and n+1 is shown at n+1, and no sooner than `interval`
 * refreshes after the frame before it (nvnWindowSetPresentInterval); the game is held in its wait for the window
 * texture (nvnSyncWait on the sync of nvnWindowAcquireTexture), which is AFTER it has read the refresh count, as on
 * the console. SSBU_OLD_PACING=1: the two clocks as before. SSBU_CLOCKSTAT=1: one line every 600 presented frames. */
static int g_old_pacing = -1, g_clockstat;
static volatile LONG64 g_vsync_n;            /* refreshes passed (published after the event was signalled) */
static volatile LONG64 g_vsync_signals, g_vsync_late;
static SRWLOCK g_vsync_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE g_vsync_cv = CONDITION_VARIABLE_INIT;
static LONG64 g_latch;                       /* refresh at which the last queued frame is shown */
static volatile LONG g_latch_pending;        /* a frame was queued and nobody has waited for its refresh yet */
static volatile LONG64 g_tick_at[16];        /* L1: QPC time at which tick n was published (index n & 15) */
static int old_pacing(void) {
    if (g_old_pacing < 0) { const char *e = getenv("SSBU_OLD_PACING"); g_old_pacing = e && atoi(e) != 0; g_clockstat = getenv("SSBU_CLOCKSTAT") && atoi(getenv("SSBU_CLOCKSTAT")) != 0; }
    return g_old_pacing;
}
static void vsync_test_key(void);

/* ---- Track V session 14: frame pacing against the DISPLAY.
 * (1) The display's vertical blanks are timed on a thread of their own (D3DKMTWaitForVerticalBlankEvent on the output of
 *     the monitor the window is on: the kernel's own vblank interrupt, no swapchain involved): refresh period, a count.
 * (2) PRESENT AT THE TICK: the frame the game finished is handed to the window at the next tick of the refresh clock
 *     (display_present_plan on the game's thread decides the tick, display_hold_present on the render thread waits for
 *     it just before vkQueuePresentKHR), not "tick + the time the frame took". A frame that is LATE (queued after the
 *     tick it was due at) is presented at once, as before. The game is released at the same tick as before: its own
 *     timing does not change. SSBU_PACE_HOLD=0: presents as before (when ready).
 * (3) DISPLAY LOCK (vsync = display | auto in graphics.ini, SSBU_PACE=display|clock): when the measured refresh rate is
 *     within 1.1 % of k x 60 Hz (60, 119.88, 120, 240 ...), the tick is every k-th vblank + half a refresh (the present
 *     then lands in the middle between two vblanks: as far from the compositor's latch as it can be), so every game
 *     frame is on screen for exactly k refreshes. The game then runs at refresh / k frames per second (59.94 on a
 *     119.88 Hz panel: 0.1 % slow). Any other panel (75, 100, 144, 165 Hz): our own 60.000 Hz clock, presents at the tick.
 *     vsync = auto locks at 60 / 120 Hz only, and goes back to our clock when the lock runs slow (pace_auto.h: a 360 Hz
 *     G-Sync panel ran the game at 47-50 frames per second locked). vsync = display locks at any k x 60 Hz, as before.
 * (4) What the screen got: for every present, the vblank that follows it; a frame's time on screen = the vblanks between
 *     its present and the next frame's (0 = replaced before it was shown). Histogram in the report and per 600 frames
 *     with SSBU_PACESTAT=1. This is the compositor model "the last picture presented before a vblank is what the next
 *     refresh shows" on MEASURED vblank times; it is not a camera. */
#ifdef _WIN32
typedef struct { HDC hDc; UINT hAdapter; LUID AdapterLuid; UINT VidPnSourceId; } KmtOpenAdapterFromHdc;
typedef struct { UINT hAdapter; UINT hDevice; UINT VidPnSourceId; } KmtWaitVblank;
#endif
static SRWLOCK g_vb_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE g_vb_cv = CONDITION_VARIABLE_INIT;
static volatile LONG64 g_vb_count, g_vb_qpc;           /* vblanks seen, time of the last one (under g_vb_lock for a consistent pair) */
static double g_vb_period;                             /* QPC ticks per refresh, smoothed; 0 = not measured yet */
static volatile LONG g_vb_state;                       /* 0 not started, 1 measuring, 2 measured, -1 no vblank source */
static int g_pace_want = -1;                           /* 0 clock, 1 display lock when the refresh rate allows */
static int g_pace_auto;                                /* vsync = auto: lock at 60 / 120 Hz only, leave the lock when it runs slow (pace_auto.h) */
static int g_hold_on = -1;                             /* present at the tick */
static volatile LONG g_lock_k;                         /* display lock: refreshes per game frame, 0 = our own clock */
static double g_lock_phase = 0.5;                      /* the tick's place between two vblanks */
static volatile LONG64 g_hold_target;                  /* tick the planned present waits for, 0 = present at once */
static volatile LONG64 g_defer_target;                 /* a finished frame is kept on the render thread for this tick (display_present_defer) */
#define TQ_FLAG (1LL << 62)                             /* (0.2.38) a kept frame's target that is a QPC time, not one of our ticks */
void nvn_front_post_present_flush(void);               /* nvn_gl.c: the kept present, as a job of the render thread */
static volatile LONG g_planned;
volatile LONG g_display_close;                         /* the window was closed (WM_CLOSE): nvn_vk_m4.c ends its first-run hold */
volatile LONG g_pcache_saving;                         /* (amd-fixes) nvn_vk_m4.c: the driver's pipeline cache is being read out or written (display_exit_wait_cache) */
volatile LONG g_display_holding;                      /* hitch.c: the render thread is holding a finished frame for its tick = pacing */
static volatile LONG64 g_hold_ticks, g_hold_n, g_hold_late;
/* what the screen got */
#define PS_HIST 6
static struct { LONG64 n, hist[PS_HIST]; double sum, sum2, mn, mx; } g_ps[2], g_ps_last[2];      /* [0] all frames, [1] fight frames */
static LONG64 g_ps_prev_vb, g_ps_prev_qpc;
static LONG64 g_ps_phase[10];                          /* where in the refresh the presents landed (tenths of a period after a vblank) */

/* ---- Session 14: PERFORMANCE CORES. Found with the four-player timing runs on this PC (Core i9-13950HX: 8 performance
 * + 16 efficiency cores, power plan "balanced"): the same fight cost 8 ms of the main thread per frame in one run and
 * 11-12 ms in the next four (every game thread 40 % slower, 57.5-59.3 fps instead of 60.0): the scheduler had the game's
 * threads on efficiency cores. Now: the process says it is not to be throttled (ProcessPowerThrottling: execution speed
 * off = high quality of service) and the threads that make a frame (the game's main thread, the render thread, the
 * refresh clock) are restricted to the CPU sets of the highest efficiency class. SSBU_PCORES=0: as before.
 * The report says on which class of core the game's thread was seen at each present. */
static ULONG g_pc_ids[128];
static int g_pc_n = -1, g_pc_on = 1;
static uint8_t g_cpu_class[256], g_class_max;
static volatile LONG64 g_pc_frames, g_pc_frames_slow;
#ifdef _WIN32
static void pcore_init(void) {
    ULONG len = 0;
    const char *e = getenv("SSBU_PCORES");
    g_pc_n = 0;
    if (e && !atoi(e)) g_pc_on = 0;
    GetSystemCpuSetInformation(NULL, 0, &len, GetCurrentProcess(), 0);
    uint8_t *buf = len ? malloc(len) : NULL;
    if (!buf || !GetSystemCpuSetInformation((PSYSTEM_CPU_SET_INFORMATION)buf, len, &len, GetCurrentProcess(), 0)) { free(buf); return; }
    int ncpu = 0, nslow = 0;
    for (int pass = 0; pass < 2; pass++)
        for (ULONG at = 0; at + sizeof(SYSTEM_CPU_SET_INFORMATION) <= len; ) {
            PSYSTEM_CPU_SET_INFORMATION s = (PSYSTEM_CPU_SET_INFORMATION)(buf + at);
            if (!s->Size) break;
            if (s->Type == CpuSetInformation) {
                if (!pass) { if (s->CpuSet.EfficiencyClass > g_class_max) g_class_max = s->CpuSet.EfficiencyClass; g_cpu_class[s->CpuSet.LogicalProcessorIndex] = s->CpuSet.EfficiencyClass; ncpu++; }
                else if (s->CpuSet.EfficiencyClass == g_class_max) { if (g_pc_n < 128) g_pc_ids[g_pc_n++] = s->CpuSet.Id; }
                else nslow++;
            }
            at += s->Size;
        }
    free(buf);
    if (!nslow) { g_pc_n = 0; printf("display: CPU: %d logical processors of one class: nothing to choose%c", ncpu, 10); return; }
    printf("display: CPU: %d logical processors, %d of the performance class, %d of an efficiency class: %s%c", ncpu, g_pc_n, nslow,
           g_pc_on ? "the game's main thread, the render thread and the refresh clock run on the performance class only; the process asks not to be throttled (SSBU_PCORES=0: left to the system)" : "left to the system (SSBU_PCORES=0)", 10);
    if (g_pc_on) {
        PROCESS_POWER_THROTTLING_STATE st;
        memset(&st, 0, sizeof st);
        st.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION; st.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED; st.StateMask = 0;
        SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &st, sizeof st);
    }
}
#else
/* Linux build: CPU sets and ProcessPowerThrottling are Windows calls; the scheduler is left to choose the cores */
static void pcore_init(void) { g_pc_n = 0; printf("display: CPU: the cores are left to the system (performance-core pinning is a Windows feature of this build)%c", 10); }
#endif
/* the calling thread: performance cores only (once per thread is enough; cheap to repeat) */
void display_perf_thread(void) {
    if (g_pc_n < 0) pcore_init();
#ifdef _WIN32
    if (g_pc_on && g_pc_n > 0) SetThreadSelectedCpuSets(GetCurrentThread(), g_pc_ids, (ULONG)g_pc_n);
#endif
}
#ifdef __APPLE__
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
/* macOS coalesces nanosleep() by ~4 ms (and up to 25-80 ms under load) for threads without a time-constraint policy,
 * which starved vsync_thread and dropped solo/menu play to ~25-28 fps. Ask the kernel for a 60 Hz real-time schedule
 * (no privileges required; vsync_thread runs well under 0.1 ms per tick). */
static void mac_realtime_60hz(void) {
    mach_timebase_info_data_t tb;
    if (mach_timebase_info(&tb) != KERN_SUCCESS || !tb.numer) return;
    thread_time_constraint_policy_data_t p;
    p.period = (uint32_t)((16666667ULL * tb.denom) / tb.numer);
    p.computation = (uint32_t)((1000000ULL * tb.denom) / tb.numer);
    p.constraint = (uint32_t)((3000000ULL * tb.denom) / tb.numer);
    p.preemptible = 1;
    kern_return_t kr = thread_policy_set(mach_thread_self(), THREAD_TIME_CONSTRAINT_POLICY, (thread_policy_t)&p, THREAD_TIME_CONSTRAINT_POLICY_COUNT);
    if (kr != KERN_SUCCESS) printf("display: macOS real-time pacing policy refused (%d)\n", (int)kr);
}
#endif
static void precise_wait_until(LONGLONG target, HANDLE timer) {
    LARGE_INTEGER now, due;
    QueryPerformanceCounter(&now);
    LONGLONG left = target - now.QuadPart;
    if (left <= 0) return;
    due.QuadPart = -((left - g_freq.QuadPart / 2000) * 10000000 / g_freq.QuadPart);
    if (due.QuadPart < 0) { if (timer && SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) WaitForSingleObject(timer, 100); else Sleep((DWORD)(left * 1000 / g_freq.QuadPart)); }
    for (QueryPerformanceCounter(&now); now.QuadPart < target; QueryPerformanceCounter(&now)) YieldProcessor();
}
#ifndef _WIN32
/* Linux build: no vblank source yet (D3DKMT is Windows); vsync = auto / display then run on our own 60 Hz clock, as on a
 * Windows PC without one */
static DWORD WINAPI vblank_thread(LPVOID arg) {
    (void)arg;
    printf("display: no vblank source in the Linux build: the refresh clock stays our own 60 Hz clock, on-screen times are not measured%c", 10);
    InterlockedExchange(&g_vb_state, -1);
    return 0;
}
#else
/* (0.2.40, from Rsoto95/ssbu-recomp 8d4878d) a screen that is not k x 60 Hz (144, 165, 175 Hz: a 60 fps game there shows a mix
 * of frames held 2 and 3 refreshes, 25 % / 75 % on 165 Hz: uneven motion) is set to the highest k x 60 Hz mode of the same size
 * (240 / 180 / 120 / 60) while the game runs. CDS_FULLSCREEN makes it temporary: Windows puts the old mode back when the process
 * ends, a crash too. OFF by default (owner, 2026-11-06): graphics.ini refresh_switch = on or SSBU_REFRESH_SWITCH=1 turns it on. */
int gfx_refresh_switch(void);
static int g_rs_from, g_rs_to;
static int rs_k60(DWORD f) { int k = (int)((f + 30) / 60); return k >= 1 && k <= 8 && fabs((double)f - 60.0 * k) <= 60.0 * k * 0.011; }
static int refresh_switch(const char *dev) {
    const char *e = getenv("SSBU_REFRESH_SWITCH");
    if (e ? atoi(e) == 0 : !gfx_refresh_switch()) return 0;
    DEVMODEA cur, m, best; memset(&cur, 0, sizeof cur); cur.dmSize = sizeof cur; memset(&best, 0, sizeof best);
    if (!EnumDisplaySettingsA(dev, ENUM_CURRENT_SETTINGS, &cur) || cur.dmDisplayFrequency <= 1 || rs_k60(cur.dmDisplayFrequency)) return 0;
    int have = 0;
    for (DWORD i = 0;; i++) {
        memset(&m, 0, sizeof m); m.dmSize = sizeof m;
        if (!EnumDisplaySettingsA(dev, i, &m)) break;
        if (m.dmPelsWidth != cur.dmPelsWidth || m.dmPelsHeight != cur.dmPelsHeight || m.dmBitsPerPel != cur.dmBitsPerPel || (m.dmDisplayFlags & DM_INTERLACED)) continue;
        if (!rs_k60(m.dmDisplayFrequency) || m.dmDisplayFrequency > 250) continue;
        if (!have || m.dmDisplayFrequency > best.dmDisplayFrequency) { best = m; have = 1; }
    }
    if (!have) { printf("display: the screen runs at %lu Hz (not k x 60) and lists no k x 60 Hz mode at %lux%lu: left as it is%c", cur.dmDisplayFrequency, cur.dmPelsWidth, cur.dmPelsHeight, 10); return 0; }
    best.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL | DM_DISPLAYFREQUENCY;
    LONG r = ChangeDisplaySettingsExA(dev, &best, NULL, CDS_FULLSCREEN, NULL);
    if (r != DISP_CHANGE_SUCCESSFUL) { printf("display: setting the screen from %lu Hz to %lu Hz failed (%ld): left as it is%c", cur.dmDisplayFrequency, best.dmDisplayFrequency, r, 10); return 0; }
    g_rs_from = (int)cur.dmDisplayFrequency; g_rs_to = (int)best.dmDisplayFrequency;
    printf("display: REFRESH SWITCH: the screen %s set from %d Hz to %d Hz while the game runs (every frame equally long; the old rate comes back when the game closes; graphics.ini refresh_switch = off: never)%c", dev, g_rs_from, g_rs_to, 10);
    return 1;
}
static DWORD WINAPI vblank_thread(LPVOID arg) {
    (void)arg;
    HMODULE gdi = LoadLibraryA("gdi32.dll");
    LONG (WINAPI *open_adapter)(KmtOpenAdapterFromHdc *) = gdi ? (void *)GetProcAddress(gdi, "D3DKMTOpenAdapterFromHdc") : NULL;
    LONG (WINAPI *wait_vblank)(const KmtWaitVblank *) = gdi ? (void *)GetProcAddress(gdi, "D3DKMTWaitForVerticalBlankEvent") : NULL;
    MONITORINFOEXA mi;
    KmtOpenAdapterFromHdc oa;
    KmtWaitVblank wv;
    HDC dc = NULL;
    memset(&mi, 0, sizeof mi); mi.cbSize = sizeof mi;
    memset(&oa, 0, sizeof oa);
    if (GetMonitorInfoA(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTOPRIMARY), (MONITORINFO *)&mi) && refresh_switch(mi.szDevice))
        Sleep(1500);                                                   /* the screen settles on its new mode before the refresh is measured */
    if (open_adapter && wait_vblank && mi.szDevice[0]) dc = CreateDCA(NULL, mi.szDevice, NULL, NULL);
    oa.hDc = dc;
    if (!dc || open_adapter(&oa) != 0) { printf("display: no vblank source (D3DKMT): the refresh clock stays our own 60 Hz clock, on-screen times are not measured%c", 10); InterlockedExchange(&g_vb_state, -1); return 0; }
    wv.hAdapter = oa.hAdapter; wv.hDevice = 0; wv.VidPnSourceId = oa.VidPnSourceId;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    InterlockedExchange(&g_vb_state, 1);
    LARGE_INTEGER now;
    LONGLONG prev = 0, first[24];
    int nfirst = 0, fails = 0;
    for (;;) {
        LONG st = wait_vblank(&wv);
        QueryPerformanceCounter(&now);
        if (st != 0) { if (++fails == 20) { printf("display: the vblank wait fails (status 0x%lx): display lock off%c", (unsigned long)st, 10); InterlockedExchange(&g_vb_state, -1); return 0; } Sleep(50); prev = 0; continue; }
        fails = 0;
        LONGLONG dt = prev ? now.QuadPart - prev : 0;
        prev = now.QuadPart;
        LONG64 steps = 1;
        if (g_vb_state == 1) {                                         /* the first 24 intervals: their median is the refresh period */
            if (dt > 0 && dt < g_freq.QuadPart / 20) first[nfirst++] = dt;
            if (nfirst == 24) {
                for (int i = 1; i < 24; i++) { LONGLONG v = first[i]; int k = i; while (k > 0 && first[k - 1] > v) { first[k] = first[k - 1]; k--; } first[k] = v; }
                AcquireSRWLockExclusive(&g_vb_lock);
                g_vb_period = (double)(first[11] + first[12]) / 2.0;
                ReleaseSRWLockExclusive(&g_vb_lock);
                printf("display: monitor %s: refresh measured %.3f Hz (median of 24 vblank intervals: %.3f ms, shortest %.3f, longest %.3f)%c", mi.szDevice, (double)g_freq.QuadPart / g_vb_period,
                       g_vb_period * 1000.0 / (double)g_freq.QuadPart, (double)first[0] * 1000.0 / (double)g_freq.QuadPart, (double)first[23] * 1000.0 / (double)g_freq.QuadPart, 10);
                InterlockedExchange(&g_vb_state, 2);
            }
        } else if (dt > 0) {
            double r = (double)dt / g_vb_period;
            steps = (LONG64)(r + 0.5);
            if (steps < 1) steps = 1;
            if (steps <= 4 && r / (double)steps > 0.9 && r / (double)steps < 1.1) g_vb_period += ((double)dt / (double)steps - g_vb_period) * 0.01;      /* slow average: the long-run period */
        }
        AcquireSRWLockExclusive(&g_vb_lock);
        g_vb_count += steps;
        g_vb_qpc = now.QuadPart;
        ReleaseSRWLockExclusive(&g_vb_lock);
        WakeAllConditionVariable(&g_vb_cv);
    }
}
#endif
static void pace_options(void) {
    if (g_pace_want >= 0) return;
    const char *e = getenv("SSBU_PACE"), *h = getenv("SSBU_PACE_HOLD"), *p = getenv("SSBU_PACE_PHASE");
    int opt = gfx_options()->present;                                  /* 0 clock, 1 on (fifo), 2 off, 3 mailbox, 4 display, 5 auto */
    g_pace_want = e ? !_stricmp(e, "display") || !_stricmp(e, "auto") : opt == 4 || opt == 5;
    g_pace_auto = e ? !_stricmp(e, "auto") : opt == 5;
    g_hold_on = h ? atoi(h) != 0 : opt != 1 && opt != 2;               /* fifo: the swapchain holds the presents itself; off: at once, by request */
    { int latency_mode(void); if (!h && latency_mode() >= 2) g_hold_on = 0; }      /* L1: latency = lowest: the frame goes to the window as soon as it is ready */
    if (p && atof(p) > 0.02 && atof(p) < 0.98) g_lock_phase = atof(p);
    printf("display: pacing: %s; a finished frame is presented %s%c", g_pace_want ? "locked to the display when its refresh rate is k x 60 Hz within 1.1 % (vsync = display / auto)" : "our own 60.000 Hz clock (vsync = clock)",
           g_hold_on ? "at the next tick (steady cadence)" : "as soon as it is ready", 10);
}
/* vsync thread, once the refresh is measured: lock or not */
static int pace_try_lock(void) {
    double hz = (double)g_freq.QuadPart / g_vb_period;
    int k = pace_lock_k(hz);
    double per = k ? hz / k : 0, off = k ? (per - 60.0) / 60.0 : 1;
    if (k && g_pace_auto && !pace_auto_may_lock(k)) {
        printf("display: %.3f Hz = %d x 60 Hz, vsync = auto: our own 60.000 Hz clock paces the game (auto locks to the display at 60 / 120 Hz only; vsync = display locks here)%c", hz, k, 10);
        return 0;
    }
    if (k) {
        printf("display: DISPLAY LOCK: %.3f Hz = %d refresh%s per game frame: the game runs at %.3f frames per second (%+.2f %% against 60), tick %.0f %% of a refresh after every %s vblank%c", hz, k, k > 1 ? "es" : "", per, off * 100.0,
               g_lock_phase * 100.0, k == 1 ? "" : k == 2 ? "second" : "k-th", 10);
        return k;
    }
    printf("display: %.3f Hz is not k x 60 Hz within 1.1 %%: our own 60.000 Hz clock paces the game (a frame is on screen %.2f refreshes on average: they cannot all be equal)%c", hz, hz / 60.0, 10);
    return 0;
}

/* TEST ONLY, SSBU_SPEED=<n> (debug_mode.c, tests\DEBUG_MODE.md): 2, 4 (any number > 0) = the refresh clock runs n times
 * faster; 0 = uncapped. Not set or 1 = nothing changes. In this mode there is no free-running vsync thread: the refresh is
 * given when the frame the game queued is due, ONE refresh per queued frame (interval 1), the event is signalled and the
 * wait goes on until the game's VSync Count Thread has counted it (window object + 0x138), so the game steps one frame per
 * presented frame whatever the host speed; the wall-clock gap between refreshes is 1/60/n s (none when uncapped). */
static double g_speed = 1.0;
static int g_lockstep;
static volatile uint64_t g_wnd_count_addr;           /* guest address of the window object's refresh count, once known */
static void speed_init(void) {
    const char *e = getenv("SSBU_SPEED");
    if (!e || !e[0]) return;
    g_speed = atof(e);
    if (g_speed < 0) g_speed = 0;
    g_lockstep = g_speed != 1.0;
    if (g_lockstep) printf("display: SSBU_SPEED=%s: %s, one refresh per presented frame\n", e, g_speed > 0 ? "paced at n x 60 Hz" : "uncapped");
}

/* The loading screen: the game presents its first frame 30-60 s after the start (longer on a first run), and until then
 * nothing draws the window (it showed white). Until the first present the window is painted here with GDI: dark
 * background, the name, "Caricamento" and a moving bar; a 50 ms timer animates it and stops at the first frame. */
#ifdef _WIN32
static DWORD g_splash_t0;
/* The first-run shader preparation (nvn_vk_draw.c prep_first_hold) holds the game before its first frame: while this
 * screen is up it shows the preparation here (percentage, the bar, time left) instead of presenting its own screen,
 * which drawn over this one put the two texts on top of each other. */
static volatile int g_splash_prep_pct = -1, g_splash_prep_eta = -1, g_splash_prep_load;
static void la_hold(int on);                           /* loading_anim.c: Kirby again during the shader hold of the first present */
int display_splash_prep(int pct, int eta_s, int loading) {      /* 1: the loading screen shows it (the caller presents nothing); pct < 0 ends it; loading: the shaders are loaded at start (not the first-run preparation) */
    g_splash_prep_pct = pct; g_splash_prep_eta = eta_s; g_splash_prep_load = loading;
    la_hold(pct >= 0 && g_frames == 0);
    if (pct >= 0 && g_hwnd && g_frames == 0) { InvalidateRect(g_hwnd, NULL, FALSE); return 1; }
    return 0;
}
static void splash_paint(HWND h) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(h, &ps);
    RECT rc; GetClientRect(h, &rc);
    int w = rc.right, ht = rc.bottom;
    if (w > 0 && ht > 0) {
        HDC m = CreateCompatibleDC(dc);
        HBITMAP bm = CreateCompatibleBitmap(dc, w, ht), old = SelectObject(m, bm);
        for (int y = 0; y < ht; y += 4) {                                  /* vertical gradient, dark red to almost black */
            double t = (double)y / ht;
            HBRUSH b = CreateSolidBrush(RGB((int)(48 * (1 - t) + 10 * t), (int)(8 * (1 - t) + 10 * t), (int)(14 * (1 - t) + 14 * t)));
            RECT s = {0, y, w, y + 4}; FillRect(m, &s, b); DeleteObject(b);
        }
        SetBkMode(m, TRANSPARENT);
        int big = ht / 11 > 18 ? ht / 11 : 18, sm = big * 2 / 5 > 12 ? big * 2 / 5 : 12;
        HFONT fb = CreateFontA(-big, 0, 0, 0, FW_BLACK, TRUE, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
        HFONT fs = CreateFontA(-sm, 0, 0, 0, FW_SEMIBOLD, FALSE, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
        HFONT of = SelectObject(m, fb);
        int cy = ht / 2 - big;
        RECT r1 = {0, cy - big / 2, w, cy + big};
        SetTextColor(m, RGB(0, 0, 0)); OffsetRect(&r1, 3, 3); DrawTextA(m, "SUPER SMASH BROS.", -1, &r1, DT_CENTER | DT_SINGLELINE | DT_VCENTER); OffsetRect(&r1, -3, -3);
        SetTextColor(m, RGB(255, 255, 255)); DrawTextA(m, "SUPER SMASH BROS.", -1, &r1, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
        RECT r2 = {0, cy + big / 2, w, cy + big * 2};
        SetTextColor(m, RGB(0, 0, 0)); OffsetRect(&r2, 3, 3); DrawTextA(m, "ULTIMATE", -1, &r2, DT_CENTER | DT_SINGLELINE | DT_VCENTER); OffsetRect(&r2, -3, -3);
        SetTextColor(m, RGB(232, 40, 40)); DrawTextA(m, "ULTIMATE", -1, &r2, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
        SelectObject(m, fs);
        const char *c = getenv("SSBU_COMPETITIVE");
        int by = cy + big * 2 + sm * 2;
        if (c && c[0] == '1') {
            RECT r3 = {0, cy + big * 2, w, cy + big * 2 + sm * 2};
            SetTextColor(m, RGB(255, 200, 60)); DrawTextA(m, "1 vs 1  -  Competitivo", -1, &r3, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
            by += sm;
        }
        DWORD el = GetTickCount() - g_splash_t0;
        int prep = g_splash_prep_pct >= 0;
        char txt[64], right[48] = "";
        if (prep) {
            snprintf(txt, sizeof txt, "%s%.*s", g_splash_prep_load ? "Loading shaders" : "Preparing shaders", (int)(el / 400 % 4), "...");
            snprintf(right, sizeof right, "%d %%", g_splash_prep_pct);
        } else snprintf(txt, sizeof txt, "Loading%.*s", (int)(el / 400 % 4), "...");
        int bw = w / 3, bx = (w - bw) / 2, bh = sm / 3 > 3 ? sm / 3 : 3;
        RECT r4 = {bx, by, bx + bw, by + sm * 2};
        SetTextColor(m, RGB(200, 200, 205)); DrawTextA(m, txt, -1, &r4, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
        if (right[0]) DrawTextA(m, right, -1, &r4, DT_RIGHT | DT_SINGLELINE | DT_VCENTER);
        RECT track = {bx, by + sm * 2 + sm / 2, bx + bw, by + sm * 2 + sm / 2 + bh};
        HBRUSH tb = CreateSolidBrush(RGB(60, 60, 66)); FillRect(m, &track, tb); DeleteObject(tb);
        RECT run;
        if (prep) { RECT r = {bx, track.top, bx + bw * g_splash_prep_pct / 100, track.bottom}; run = r; }      /* the preparation: how much is done */
        else {
            int seg = bw / 4, pos = (int)(el / 4 % (unsigned)(bw + seg)) - seg;      /* a segment that runs along the track */
            RECT r = {bx + (pos < 0 ? 0 : pos), track.top, bx + (pos + seg > bw ? bw : pos + seg), track.bottom}; run = r;
        }
        if (run.right > run.left) { HBRUSH rb = CreateSolidBrush(RGB(232, 40, 40)); FillRect(m, &run, rb); DeleteObject(rb); }
        if (prep) {                                                       /* under the bar: rounded time left, and that it happens once */
            char l2[96];
            const char *why = g_splash_prep_load ? "no waits before a match" : "first start only";
            if (!g_splash_prep_load && g_splash_prep_eta == 30) snprintf(l2, sizeof l2, "less than a minute left  -  %s", why);
            else if (!g_splash_prep_load && g_splash_prep_eta >= 60) snprintf(l2, sizeof l2, "about %d min left  -  %s", g_splash_prep_eta / 60, why);
            else snprintf(l2, sizeof l2, "%s", why);
            RECT r5 = {0, track.bottom + sm / 2, w, track.bottom + sm / 2 + sm * 2};
            SetTextColor(m, RGB(140, 140, 150)); DrawTextA(m, l2, -1, &r5, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
        }
        BitBlt(dc, 0, 0, w, ht, m, 0, 0, SRCCOPY);
        SelectObject(m, of); DeleteObject(fb); DeleteObject(fs);
        SelectObject(m, old); DeleteObject(bm); DeleteDC(m);
    }
    EndPaint(h, &ps);
}

/* The window's place (windowed mode, the copies a person plays): config\window.ini beside graphics.ini, x / y of the
 * top-left corner and maximized, written when a move or resize ends and when the window closes, used at the next
 * start when that spot is still on a monitor. The size stays the launcher's (graphics.ini width / height). */
static int g_place_save;
static void place_path(char *out, size_t n) {
    const char *p = gfx_options()->path, *s = strrchr(p, '\\');
    if (s) snprintf(out, n, "%.*s\\window.ini", (int)(s - p), p); else snprintf(out, n, "window.ini");
}
static void place_save(HWND h) {
    if (!g_place_save) return;
    WINDOWPLACEMENT wp; memset(&wp, 0, sizeof wp); wp.length = sizeof wp;
    if (!GetWindowPlacement(h, &wp) || wp.showCmd == SW_SHOWMINIMIZED || IsIconic(h)) return;
    char path[MAX_PATH]; place_path(path, sizeof path);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "; window.ini: where the game window was last (written by the game)\r\nx = %ld\r\ny = %ld\r\nmaximized = %d\r\n",
            wp.rcNormalPosition.left, wp.rcNormalPosition.top, IsZoomed(h) ? 1 : 0);
    fclose(f);
}
static int place_load(int *x, int *y, int *maxed) {
    char path[MAX_PATH], ln[128]; place_path(path, sizeof path);
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    int got = 0; long v;
    while (fgets(ln, sizeof ln, f)) {
        if (sscanf(ln, " x = %ld", &v) == 1) { *x = (int)v; got |= 1; }
        else if (sscanf(ln, " y = %ld", &v) == 1) { *y = (int)v; got |= 2; }
        else if (sscanf(ln, " maximized = %ld", &v) == 1) *maxed = v != 0;
    }
    fclose(f);
    return got == 3;
}
#else                                                   /* no splash here: the caller shows the progress */
int display_splash_prep(int pct, int eta_s, int loading) { (void)pct; (void)eta_s; (void)loading; return 0; }
#endif

int oe_exit_request(void);                            /* nnmisc.c */
/* PR #24 (v1Ta44): the game's picture is 16:9 (its window texture is 1920x1080). The renderers place it with display_fit;
 * the windowed frame keeps that shape while it is dragged (WM_SIZING), and F11 switches between the window and a
 * borderless window over the whole monitor it is on. */
#define ASPECT_W 16
#define ASPECT_H 9
void display_fit(int sw, int sh, int dw, int dh, int out[4]) {      /* the largest rectangle of sw:sh in dw x dh, centred: x, y, w, h */
    out[0] = 0; out[1] = 0; out[2] = dw; out[3] = dh;
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    if ((long long)dw * sh > (long long)dh * sw) { out[2] = (int)((long long)dh * sw / sh); out[0] = (dw - out[2]) / 2; }      /* wider: bars left and right */
    else if ((long long)dw * sh < (long long)dh * sw) { out[3] = (int)((long long)dw * sh / sw); out[1] = (dh - out[3]) / 2; }  /* taller: bars above and below */
    if (dw - out[2] <= 2 && dh - out[3] <= 2) { out[0] = 0; out[1] = 0; out[2] = dw; out[3] = dh; }   /* within 2 px of 16:9 (1366x768): fill, no bars */
    {   static int last[4] = {-1, -1, -1, -1}, said;
        if (memcmp(last, out, sizeof last) && said++ < 20) { memcpy(last, out, sizeof last); printf("display: picture %dx%d at %d,%d in %dx%d\n", out[2], out[3], out[0], out[1], dw, dh); fflush(stdout); }
    }
}
/* (rb-8ms 13/11, OpenSmash survey 2 N7) SSBU_KEEP_AWAKE (default 1, 0 = as before): the display and the PC stay awake while the
 * calling thread (the game window's, for the process's life) runs: a long fight played with a controller only gave Windows no
 * input and the screen went dark. An application request (it ends with the thread), no system setting is changed. Called by
 * both window threads (Win32 below, SDL on Linux / macOS); it was first only in the SDL one, so Windows never asked. */
static void keep_awake_request(void) {
    const char *e = getenv("SSBU_KEEP_AWAKE");
    int on = !(e && e[0] == '0');
    if (on) SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
    printf("display: keep awake %s (SSBU_KEEP_AWAKE)\n", on ? "on" : "off"); fflush(stdout);
}
#ifdef _WIN32
static void sizing_keep_aspect(HWND h, WPARAM edge, RECT *r) {
    RECT frame = {0, 0, 0, 0};
    AdjustWindowRectEx(&frame, (DWORD)GetWindowLongPtrA(h, GWL_STYLE), FALSE, (DWORD)GetWindowLongPtrA(h, GWL_EXSTYLE));
    int fw = frame.right - frame.left, fh = frame.bottom - frame.top;
    int cw = r->right - r->left - fw, ch = r->bottom - r->top - fh;
    if (edge == WMSZ_TOP || edge == WMSZ_BOTTOM) cw = ch * ASPECT_W / ASPECT_H;      /* the edge dragged decides; corners follow the width */
    else ch = cw * ASPECT_H / ASPECT_W;
    if (edge == WMSZ_TOP || edge == WMSZ_BOTTOM || edge == WMSZ_RIGHT || edge == WMSZ_LEFT) {
        if (edge == WMSZ_TOP || edge == WMSZ_BOTTOM) r->right = r->left + cw + fw;
        else r->bottom = r->top + ch + fh;
    } else {
        if (edge == WMSZ_TOPLEFT || edge == WMSZ_TOPRIGHT) r->top = r->bottom - ch - fh; else r->bottom = r->top + ch + fh;
    }
}
/* (OpenSmash #409, Inawordyes) borderless / fullscreen: WS_POPUP alone could not be minimised (its taskbar button and Win+Down did
 * nothing). WS_MINIMIZEBOX | WS_SYSMENU let the shell minimise and restore it; a WS_POPUP window has no title bar, so nothing new is
 * drawn. A minimised window's swapchain has a zero-sized surface: its presents are skipped and the game goes on (nvn_vk.c, nnmisc.c).
 * SSBU_BORDERLESS_MIN=0: the old style (WS_POPUP only). */
static DWORD borderless_style(void) {
    static int on = -1; if (on < 0) { const char *e = getenv("SSBU_BORDERLESS_MIN"); on = !(e && e[0] == '0'); }
    return WS_POPUP | (on ? WS_MINIMIZEBOX | WS_SYSMENU : 0);
}
static int g_full;                                    /* F11 state: 1 = borderless over the monitor */
static volatile LONG g_topmost;                       /* U1: window = fullscreen (borderless and topmost) */
static WINDOWPLACEMENT g_windowed;
static int g_have_windowed;
static void toggle_fullscreen(HWND h) {
    if (!g_full) {
        MONITORINFO mi;
        memset(&mi, 0, sizeof mi); mi.cbSize = sizeof mi;
        if (!GetMonitorInfoA(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi)) return;
        g_windowed.length = sizeof g_windowed;
        g_have_windowed = GetWindowPlacement(h, &g_windowed);
        SetWindowLongPtrA(h, GWL_STYLE, (LONG_PTR)(borderless_style() | WS_VISIBLE));
        SetWindowPos(h, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
                     SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
    } else {
        SetWindowLongPtrA(h, GWL_STYLE, (LONG_PTR)(WS_OVERLAPPEDWINDOW | WS_VISIBLE));
        SetWindowPos(h, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED | SWP_NOOWNERZORDER);      /* window = fullscreen in graphics.ini made it topmost */
        if (g_have_windowed) SetWindowPlacement(h, &g_windowed);
        else {                                        /* started borderless / fullscreen: the configured client size, centred */
            const GfxOptions *go = gfx_options();
            RECT r = {0, 0, go->width, go->width * ASPECT_H / ASPECT_W};
            MONITORINFO mi;
            memset(&mi, 0, sizeof mi); mi.cbSize = sizeof mi;
            GetMonitorInfoA(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi);
            AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
            int w = r.right - r.left, wh = r.bottom - r.top;
            SetWindowPos(h, NULL, mi.rcWork.left + (mi.rcWork.right - mi.rcWork.left - w) / 2, mi.rcWork.top + (mi.rcWork.bottom - mi.rcWork.top - wh) / 2, w, wh,
                         SWP_NOZORDER | SWP_NOOWNERZORDER);
        }
    }
    g_full = !g_full;
    if (!g_full) g_topmost = 0;                      /* U1: back to the window = not topmost (set above) */
    printf("display: F11: %s\n", g_full ? "borderless over the monitor" : "window"); fflush(stdout);
}
/* U1, the settings menu (menu.cpp, render thread) asks; the window thread does it (WM_APP + 0x51 / 0x52 posted to the window).
 * mode: 0 windowed, 1 borderless over the monitor, 2 the same and topmost (graphics.ini window = windowed | borderless | fullscreen). */
static void window_mode_set(HWND h, int mode) {
    if ((mode != 0) != (g_full != 0)) toggle_fullscreen(h);
    SetWindowPos(h, mode == 2 ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOOWNERZORDER);
    InterlockedExchange(&g_topmost, mode == 2);
    printf("display: window mode %s (settings menu)\n", mode == 2 ? "fullscreen (borderless, topmost)" : mode ? "borderless" : "windowed"); fflush(stdout);
}
static void window_size_set(HWND h, int cw, int ch) {
    if (g_full) { g_have_windowed = 0; printf("display: window size %dx%d kept for the windowed mode (settings menu)\n", cw, ch); fflush(stdout); return; }
    RECT r = {0, 0, cw, ch}, cur;
    AdjustWindowRectEx(&r, (DWORD)GetWindowLongPtrA(h, GWL_STYLE), FALSE, (DWORD)GetWindowLongPtrA(h, GWL_EXSTYLE));
    GetWindowRect(h, &cur);
    SetWindowPos(h, NULL, cur.left, cur.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOOWNERZORDER);
    printf("display: window client %dx%d (settings menu)\n", cw, ch); fflush(stdout);
}
static HWND g_hwnd_menu;                               /* g_hwnd, for the functions below (set by window_thread) */
void display_set_window_mode(int mode) { if (g_hwnd_menu) PostMessageA(g_hwnd_menu, WM_APP + 0x51, (WPARAM)mode, 0); }
void display_set_client_size(int w, int h) { if (g_hwnd_menu) PostMessageA(g_hwnd_menu, WM_APP + 0x52, (WPARAM)w, (LPARAM)h); }
int display_window_mode(void) { return g_full ? (g_topmost ? 2 : 1) : 0; }
#include "loading_anim.c"                            /* U3: the loading animation until the game's first present */
#endif
/* (amd-fixes) the hard end of the game (close_watchdog below, menu.cpp exit_game) first waits for a save of the pipeline cache
 * in progress (nvn_vk_m4.c pcache_save_live / the exit path), at most SSBU_VK_PCSAVE_EXITWAIT seconds (default 30; 0 = no
 * wait, as before), with the window hidden: a cache cut off there was lost, and the next start made its pipelines again. */
void display_exit_wait_cache(void) {
    if (!g_pcache_saving) return;
    const char *e = getenv("SSBU_VK_PCSAVE_EXITWAIT");
    int cap = e && e[0] ? atoi(e) : 30;
    if (cap <= 0) return;
#ifdef _WIN32
    if (g_hwnd_menu) ShowWindowAsync(g_hwnd_menu, SW_HIDE);
#endif
    ULONGLONG t0 = GetTickCount64();
    printf("\nthe game is ending: the pipeline cache is being saved, the end waits for it (at most %d s, SSBU_VK_PCSAVE_EXITWAIT)\n", cap);
    fflush(stdout);
    while (g_pcache_saving && GetTickCount64() - t0 < (ULONGLONG)cap * 1000) Sleep(50);
    printf("the pipeline cache save %s after %.1f s of waiting\n", g_pcache_saving ? "was NOT finished" : "finished", (double)(GetTickCount64() - t0) / 1000.0);
    fflush(stdout);
}
#ifdef _WIN32
/* closing the window: a game that does not end within 4 s (an exit handler or a thread that never returns: testers saw the
 * window freeze after the X while closing the console window worked) is ended here, its log flushed first */
static DWORD WINAPI close_watchdog(LPVOID arg) {
    (void)arg;
    Sleep(4000);
    display_exit_wait_cache();
    printf("\nwindow closed but the game did not end within 4 s: ended now\n");
    { void net_closing(void); net_closing(); }              /* (Ranked sets) */
    { void log_drain(void); log_drain(); }
    TerminateProcess(GetCurrentProcess(), 0);
    return 0;
}
static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (la_wndproc(h, m, w)) return 0;
    if (m == WM_EXITSIZEMOVE && !g_full) place_save(h);      /* F11 borderless: not a window place */
    if (m == WM_CLOSE) {                             /* the exit request: nn::oe decides (nnmisc.c oe_exit_request) whether the game ends now or after its exit-request handling section */
        if (!g_full) place_save(h);
        { static LONG once; if (!InterlockedExchange(&once, 1)) CloseHandle(CreateThread(NULL, 0, close_watchdog, NULL, 0, NULL)); }
        printf("\nwindow closed by the user after %lld frames\n", (long long)g_frames);
        { extern volatile LONG g_display_close; InterlockedExchange(&g_display_close, 1); }      /* session 14: a hold of ours (the first-run shader preparation) ends at once */
        { extern volatile LONG g_host_exiting; InterlockedExchange(&g_host_exiting, 1); }      /* (0.2.47) a fault while the game ends is not reported (hostrt.c crash_filter; crash report of 2026-11-09, 0.2.45: a host thread after the window was closed) */
        if (!oe_exit_request()) report_and_exit(0);
        return 0;
    }
    if (m == WM_ERASEBKGND) {
        /* 2026-10-16: black, not white, until the game's first frame reaches the window (the boot and the shader loading);
         * from then on the swapchain owns every pixel and nothing is erased (no flicker) */
        if (!g_frames) { RECT rc; GetClientRect(h, &rc); FillRect((HDC)w, &rc, (HBRUSH)GetStockObject(BLACK_BRUSH)); }
        return 1;
    }
    {   /* M103: borderless / fullscreen: as in OpenSmash, the mouse cursor hides after 2 s without moving over the game and
         * comes back when the mouse moves; the settings menu (F1) always keeps it. SSBU_CURSOR_HIDE=0: never hidden */
        extern int menu_is_open(void);
        static int hide = -1, hidden, timer; static POINT last; static ULONGLONG moved_at;
        if (hide < 0) { const char *e = getenv("SSBU_CURSOR_HIDE"); hide = !(e && e[0] == '0'); }
        if (hide && !timer) { timer = 1; SetTimer(h, 0x4352, 250, NULL); }
        if (m == WM_MOUSEMOVE) {
            POINT p = {(short)LOWORD(l), (short)HIWORD(l)};
            if (p.x != last.x || p.y != last.y) { last = p; moved_at = GetTickCount64(); if (hidden) { hidden = 0; SetCursor(LoadCursor(NULL, IDC_ARROW)); } }
        }
        if (m == WM_TIMER && w == 0x4352) {
            if (menu_is_open() && hidden) { hidden = 0; SetCursor(LoadCursor(NULL, IDC_ARROW)); }
            if (g_full && !hidden && !menu_is_open() && GetTickCount64() - moved_at > 2000 && GetForegroundWindow() == h) {
                POINT p, q; RECT c; GetCursorPos(&p); q = p; ScreenToClient(h, &p); GetClientRect(h, &c);
                if (PtInRect(&c, p) && WindowFromPoint(q) == h) { hidden = 1; SetCursor(NULL); }
            }
            return 0;
        }
        if (m == WM_SETCURSOR && LOWORD(l) == HTCLIENT && g_full && hide && hidden && !menu_is_open()) { SetCursor(NULL); return TRUE; }
    }
    if (m == WM_SIZING && !g_full && gfx_options()->aspect) {      /* aspect = stretch (launcher "Stirata"): any shape */ sizing_keep_aspect(h, w, (RECT *)l); return TRUE; }
    if (m == WM_KEYDOWN && w == VK_F11 && !(l & (1 << 30))) { toggle_fullscreen(h); return 0; }      /* bit 30: auto-repeat of a held key */
    if (m == WM_APP + 0x51) { window_mode_set(h, (int)w); return 0; }                                 /* U1: the settings menu (menu.cpp) */
    if (m == WM_APP + 0x52) { window_size_set(h, (int)w, (int)l); return 0; }
    {   int menu_wndproc(void *hwnd, unsigned msg, uintptr_t w, intptr_t l);      /* U1 (menu.cpp): F1 opens / closes; the menu takes the mouse and keys while open */
        if (menu_wndproc(h, m, (uintptr_t)w, (intptr_t)l)) return 0; }
    {   /* the on-screen keyboard (osk.c) takes the PC keyboard while it is open; this window is an ANSI one: its WM_CHAR
         * carries a character of the system code page, made UTF-16 here */
        int osk_key(UINT msg, WPARAM w);
        if (m == WM_CHAR) {
            char a = (char)w;
            wchar_t u = 0;
            if (w < 0x80 || MultiByteToWideChar(CP_ACP, 0, &a, 1, &u, 1) != 1) u = (wchar_t)w;
            if (osk_key(WM_CHAR, (WPARAM)u)) return 0;
        } else if (m == WM_KEYDOWN && osk_key(WM_KEYDOWN, w)) return 0;
    }
    return DefWindowProcA(h, m, w, l);
}

static char g_title[96];

static DWORD WINAPI window_thread(LPVOID arg) {
    (void)arg;
    keep_awake_request();
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "ssbu_native_window";
    wc.style = CS_OWNDC;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    {   /* Arena's logo (media/arena.ico), shared with the launcher */
        char ico[MAX_PATH]; DWORD n = GetModuleFileNameA(NULL, ico, MAX_PATH);
        while (n && ico[n - 1] != '\\' && ico[n - 1] != '/') n--;
        if (n && n + 16 < MAX_PATH) {
            strcpy(ico + n, "arena.ico");
            wc.hIcon = (HICON)LoadImageA(NULL, ico, IMAGE_ICON, 0, 0, LR_LOADFROMFILE | LR_DEFAULTSIZE);
            g_icon_small = (HICON)LoadImageA(NULL, ico, IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_LOADFROMFILE);
            g_icon_big = (HICON)LoadImageA(NULL, ico, IMAGE_ICON, 256, 256, LR_LOADFROMFILE);
        }
    }
    RegisterClassA(&wc);
    /* Track O: window mode and size from config\graphics.ini (gfx_options.c). borderless / fullscreen: a frameless window
     * over the primary monitor (fullscreen: also topmost). */
    const GfxOptions *go = gfx_options();
    DWORD style = go->window_mode ? borderless_style() : WS_OVERLAPPEDWINDOW;
    g_full = go->window_mode != 0;
    int cw = go->width, ch = go->height, px = CW_USEDEFAULT, py = CW_USEDEFAULT;
    if (go->window_mode) {
        MONITORINFO mi;
        POINT origin = {0, 0};
        memset(&mi, 0, sizeof mi); mi.cbSize = sizeof mi;
        if (GetMonitorInfoA(MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY), &mi)) { cw = mi.rcMonitor.right - mi.rcMonitor.left; ch = mi.rcMonitor.bottom - mi.rcMonitor.top; px = mi.rcMonitor.left; py = mi.rcMonitor.top; }
    }
    RECT r = {0, 0, cw, ch};
    AdjustWindowRect(&r, style, FALSE);
    printf("display: window %s, client %dx%d (graphics.ini)\n", go->window_mode == 2 ? "fullscreen (borderless, topmost)" : go->window_mode ? "borderless" : "windowed", cw, ch);
    /* Only the copies a person plays (ssbu_native.exe, ssbu_user.exe, or SSBU_SHOW=1) get a window on screen;
     * test copies started under any other name keep theirs off-screen and out of the taskbar, so automated
     * runs do not cover the desktop. SSBU_TITLE names the window. */
    char exe[MAX_PATH] = "";
    GetModuleFileNameA(NULL, exe, sizeof exe);
    const char *base = strrchr(exe, '\\') ? strrchr(exe, '\\') + 1 : exe, *show = getenv("SSBU_SHOW");
    int visible = show ? atoi(show) != 0 : (!_stricmp(base, "ssbu_native.exe") || !_stricmp(base, "ssbu_user.exe") || !_stricmp(base, "ssbu_native_rb.exe") ||
                                          !_stricmp(base, "ssbu_ui_native.exe"));      /* (_rb: the rollback pair a player starts; _ui: the Arena menu's host) */
    snprintf(g_title, sizeof g_title, "%s", getenv("SSBU_TITLE") ? getenv("SSBU_TITLE") : "SSBU Arena");
    int maxed = 0;
    if (visible && !go->window_mode) {
        /* windowed: the last place (window.ini) when its title bar is still on a monitor; else centred on the primary
         * monitor's work area, the top-left corner kept on screen when the window is bigger than it */
        int sx = 0, sy = 0, ww = r.right - r.left, wh = r.bottom - r.top;
        POINT bar;
        if (place_load(&sx, &sy, &maxed)) {
            bar.x = sx + ww / 2; bar.y = sy + 10;
            if (MonitorFromPoint(bar, MONITOR_DEFAULTTONULL)) { px = sx; py = sy; }
            else maxed = 0;
        }
        if (px == CW_USEDEFAULT) {
            MONITORINFO mi; POINT origin = {0, 0};
            memset(&mi, 0, sizeof mi); mi.cbSize = sizeof mi;
            if (GetMonitorInfoA(MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY), &mi)) {
                RECT wa = mi.rcWork;
                px = wa.left + ((wa.right - wa.left) - ww) / 2; py = wa.top + ((wa.bottom - wa.top) - wh) / 2;
                if (px < wa.left) px = wa.left;
                if (py < wa.top) py = wa.top;
            }
        }
        g_place_save = 1;
    }
    g_splash_t0 = GetTickCount();
    if (visible) {
        g_hwnd = CreateWindowExA(go->window_mode == 2 ? WS_EX_TOPMOST : 0, wc.lpszClassName, g_title, style | (maxed ? 0 : WS_VISIBLE), px, py, r.right - r.left,
                                 r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
        if (maxed) ShowWindow(g_hwnd, SW_SHOWMAXIMIZED);
        if (g_hwnd && g_icon_small) SendMessageA(g_hwnd, WM_SETICON, ICON_SMALL, (LPARAM)g_icon_small);
        if (g_hwnd && g_icon_big) SendMessageA(g_hwnd, WM_SETICON, ICON_BIG, (LPARAM)g_icon_big);      /* the 256 px image: the taskbar / Alt+Tab scale it down sharp (the class icon is only 32 px: blurry on a high-DPI screen) */
    } else {
        g_hwnd = CreateWindowExA(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, g_title, style, -32000, -32000,
                                 r.right - r.left, r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
        ShowWindow(g_hwnd, SW_SHOWNOACTIVATE);
    }
    g_hwnd_menu = g_hwnd; g_topmost = go->window_mode == 2;      /* U1 (settings menu) */
    la_start(g_hwnd, visible);                                   /* U3: the loading animation (loading_anim.c) */
    InterlockedExchange(&g_ready, 1);
    MSG msg;
    while (GetMessageA(&msg, NULL, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageA(&msg); }
    return 0;
}

#else
/* Linux build: an SDL3 window (X11 or Wayland) made and serviced by its own thread, as the Win32 one is. Vulkan draws
 * into it (nvn_vk.c makes the surface with SDL). The keyboard state that nnhid.c reads (GetAsyncKeyState, plat_posix.c)
 * is SDL's, which this thread's event pumping keeps current; nnpad_sdl.c flushes the queue on its own thread, so the
 * close request is caught by an event watch rather than read from the queue. */
#include <SDL3/SDL.h>
#include <signal.h>
#include "plat/mac_main.h"
/* U3: the loading animation of the SDL window is drawn by the render thread (nvn_vk_draw.c nvn_vk_boot_paint); from here it takes the
 * percent of the note, as the Windows one does (loading_anim.c la_paint), and when the window was made. */
static volatile LONG g_la_first = 1;
static volatile LONG g_la_pct = -1;                   /* percent, + 256 when shaders are loaded (not prepared); -1: none */
static LONG64 g_la_t_window;
static void la_stop(void) {}
static void la_note(const char *note) {
    int a = 0, b = 0;                                 /* "loading the shaders, a of b" or "first start: preparing the shaders, a of b" */
    const char *n = note ? strstr(note, "shaders, ") : NULL;
    LONG v = -1;
    if (n && sscanf(n + 9, "%d of %d", &a, &b) == 2 && b > 0) { v = (LONG)((double)a * 100.0 / b); v = (v < 0 ? 0 : v > 100 ? 100 : v) + (strstr(note, "oading") ? 256 : 0); }
    InterlockedExchange(&g_la_pct, v);
}
int display_load_pct(int *loading) { LONG v = g_la_pct; *loading = v >= 256; return v < 0 ? -1 : (int)(v & 255); }
long long display_window_made(void) { return g_la_t_window; }
int oe_exit_request(void);                            /* nnmisc.c */
static char g_title[96];
static bool SDLCALL close_watch(void *user, SDL_Event *e) {
    (void)user;
    if (e->type == SDL_EVENT_WINDOW_CLOSE_REQUESTED || e->type == SDL_EVENT_QUIT) {
        static volatile LONG once;
        if (InterlockedExchange(&once, 1)) return true;
        printf("\nwindow closed by the user after %lld frames\n", (long long)g_frames);
        if (!oe_exit_request()) report_and_exit(0);
    }
    return true;
}
/* U2, the settings menu (menu.cpp, render thread) asks; the window thread does it (window_mode_service), as WM_APP + 0x51 /
 * 0x52 on Windows. mode: 0 windowed, 1 borderless over the screen, 2 the desktop's fullscreen (graphics.ini window). */
static volatile LONG g_mode_req = -1, g_size_req, g_size_w, g_size_h, g_mode_now;
static int g_win_w, g_win_h;                          /* the windowed size, for the way back from borderless / fullscreen */
void display_set_window_mode(int mode) { InterlockedExchange(&g_mode_req, mode < 0 ? 0 : mode > 2 ? 2 : mode); }
void display_set_client_size(int w, int h) { InterlockedExchange(&g_size_w, w); InterlockedExchange(&g_size_h, h); InterlockedExchange(&g_size_req, 1); }
int display_window_mode(void) { return g_mode_now; }
/* SSBU_SHOW=0 (the launcher's hidden starts: the shader preparation, the first save): on Windows that window stays outside the
 * screen; here SDL's window is never shown, the Mac gets no Dock icon, and nothing is presented (a window that is not shown may
 * never give a picture back: nvn_vk.c swapchain_create). */
int display_hidden(void) {
    static int h = -1;
    if (h < 0) { const char *e = getenv("SSBU_SHOW"); h = e && *e && !atoi(e); }
    return h;
}
int display_loading_on(void) { const char *e = getenv("SSBU_LOADING_ANIM"); return !(e && *e && !atoi(e)) && !display_hidden() && !getenv("SSBU_VK_SELFTEST"); }      /* (nvn_vk_draw.c boot_black) */
/* The preparation is ended with SIGTERM (Cancel, or the launcher gone): the hold ends (nvn_vk_draw.c prep_first_hold) and saves
 * what was made. A second SIGTERM, or 60 s, end it at once. */
static void prep_term(int sig) { (void)sig; InterlockedExchange(&g_display_close, 1); alarm(60); }
/* Wayland: a program cannot place its window, and a window without a frame stays as large as it was: borderless over the screen
 * is the desktop's fullscreen there (nothing is topmost, no mode change). */
static int mode_is_full(LONG m) {
    const char *d = SDL_GetCurrentVideoDriver();
    return m == 2 || (m == 1 && d && !strcmp(d, "wayland"));
}
static void window_mode_service(SDL_Window *w) {
    LONG m = InterlockedExchange(&g_mode_req, -1);
    if (m >= 0) {
        if (mode_is_full(m)) { SDL_SetWindowFullscreenMode(w, NULL); SDL_SetWindowFullscreen(w, true); }      /* NULL: the desktop's mode, no mode change */
        else {
            SDL_SetWindowFullscreen(w, false);
            SDL_SetWindowBordered(w, m == 0);
            SDL_Rect r;
            if (m == 1 && SDL_GetDisplayBounds(SDL_GetDisplayForWindow(w), &r)) { SDL_SetWindowPosition(w, r.x, r.y); SDL_SetWindowSize(w, r.w, r.h); }
            else if (m == 0) { SDL_SetWindowSize(w, g_win_w, g_win_h); SDL_SetWindowPosition(w, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED); }
        }
        InterlockedExchange(&g_mode_now, m);
        printf("display: window mode %s (settings menu)\n", m == 2 ? "fullscreen" : m ? "borderless" : "windowed"); fflush(stdout);
    }
    if (InterlockedExchange(&g_size_req, 0)) {
        g_win_w = g_size_w; g_win_h = g_size_h;
        if (g_mode_now) printf("display: window size %dx%d kept for the windowed mode (settings menu)\n", g_win_w, g_win_h);
        else { SDL_SetWindowSize(w, g_win_w, g_win_h); printf("display: window client %dx%d (settings menu)\n", g_win_w, g_win_h); }
        fflush(stdout);
    }
}
void menu_sdl_attach(void *window); void menu_sdl_service(void);      /* menu.cpp (or menu_stub.c): the settings menu's input */
#ifdef __APPLE__
extern void objc_msgSend(void);
extern void *objc_getClass(const char *name);
extern void *sel_registerName(const char *name);
static void mac_no_dock(void) {                       /* NSApplicationActivationPolicyProhibited: no Dock icon, no menu bar, also when started from the .app */
    typedef void *(*fn_o)(void *, void *);
    typedef signed char (*fn_l)(void *, void *, long);
    void *cls = objc_getClass("NSApplication"), *app = cls ? ((fn_o)objc_msgSend)(cls, sel_registerName("sharedApplication")) : NULL;
    if (app) ((fn_l)objc_msgSend)(app, sel_registerName("setActivationPolicy:"), 2);
}
static void mac_set_app_icon(void) {
    char ico[MAX_PATH];
    DWORD n = GetModuleFileNameA(NULL, ico, MAX_PATH);
    while (n && ico[n - 1] != '\\' && ico[n - 1] != '/') n--;
    if (!n || n + 16 >= MAX_PATH) return;
    strcpy(ico + n, "arena.ico");
    for (char *p = ico; *p; p++) if (*p == '\\') *p = '/';
    if (access(ico, R_OK) != 0) return;
    typedef void *(*fn_s)(void *, void *, const char *);
    typedef void *(*fn_o)(void *, void *);
    typedef void *(*fn_oo)(void *, void *, void *);
    typedef void (*fn_v)(void *, void *);
    typedef void (*fn_vo)(void *, void *, void *);
    void *str_cls = objc_getClass("NSString"), *img_cls = objc_getClass("NSImage"), *app_cls = objc_getClass("NSApplication");
    if (!str_cls || !img_cls || !app_cls) return;
    void *path = ((fn_s)objc_msgSend)(str_cls, sel_registerName("stringWithUTF8String:"), ico);
    if (!path) return;
    void *img = ((fn_oo)objc_msgSend)(((fn_o)objc_msgSend)(img_cls, sel_registerName("alloc")), sel_registerName("initWithContentsOfFile:"), path);
    if (!img) return;
    void *app = ((fn_o)objc_msgSend)(app_cls, sel_registerName("sharedApplication"));
    if (app) ((fn_vo)objc_msgSend)(app, sel_registerName("setApplicationIconImage:"), img);
    ((fn_v)objc_msgSend)(img, sel_registerName("release"));
    printf("display: macOS app icon loaded (%s)\n", ico);
}
#endif
#ifdef __linux__
/* The window's icon: every size of arena.ico beside the program (PNG images in it), the largest first, as X11's and Wayland's window
 * managers want them. On a Wayland desktop that takes no icon from a program, and in a task bar's list, the entry named after the
 * application id gives it (app_identity: <id>.desktop). */
static void window_icon(SDL_Window *w) {
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%sarena.ico", SDL_GetBasePath() ? SDL_GetBasePath() : "");
    size_t n = 0;
    uint8_t *d = SDL_LoadFile(path, &n);
    SDL_Surface *best = NULL;
    int count = d && n > 6 ? d[4] | d[5] << 8 : 0, used = 0;
    for (int pass = 0; pass < 2; pass++) for (int i = 0, big = -1, wide = 0; i < count && 6 + 16 * (size_t)(i + 1) <= n; i++) {
        const uint8_t *e = d + 6 + 16 * i;
        int size = e[0] ? e[0] : 256;
        if (!pass) {                                       /* the largest */
            if (size > wide) { wide = size; big = i; }
            if (i + 1 < count && 6 + 16 * (size_t)(i + 2) <= n) continue;
            e = d + 6 + 16 * big;
        } else if (best && size == best->w) continue;
        size_t len = e[8] | e[9] << 8 | e[10] << 16 | (size_t)e[11] << 24, at = e[12] | e[13] << 8 | e[14] << 16 | (size_t)e[15] << 24;
        if (at > n || len > n - at) continue;
        SDL_IOStream *io = SDL_IOFromConstMem(d + at, len);
        SDL_Surface *s = io ? SDL_LoadPNG_IO(io, true) : NULL;
        if (!s) continue;
        used++;
        if (!pass) best = s;
        else { if (best) SDL_AddSurfaceAlternateImage(best, s); SDL_DestroySurface(s); }
    }
    bool ok = best && SDL_SetWindowIcon(w, best);
    printf("display: window icon: %s (%d sizes)%s%s\n", ok ? "arena.ico" : "none", used, ok ? "" : ": ", ok ? "" : SDL_GetError());
    SDL_DestroySurface(best);
    SDL_free(d);
}
/* The application's name and id for the desktop: SSBU_APP_ID (the launcher's own id: launcher and game are then one entry), else ssbu-arena */
static void app_identity(void) {
    const char *id = getenv("SSBU_APP_ID");
    SDL_SetAppMetadata("SSBU Arena", NULL, id && *id ? id : "ssbu-arena");
}
#endif
static DWORD WINAPI window_thread(LPVOID arg) {
    (void)arg;
    snprintf(g_title, sizeof g_title, "%s", getenv("SSBU_TITLE") ? getenv("SSBU_TITLE") : "SSBU Arena");
#ifdef __linux__
    app_identity();
#endif
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "1");
#ifdef __APPLE__                                        /* the loader beside the exe (the prebuilt runtime), else Homebrew's: SDL looks for neither by itself */
    SDL_SetHint(SDL_HINT_APP_NAME, g_title);            /* Dock & menu bar name even when launched outside an .app bundle */
    char own[MAX_PATH];
    snprintf(own, sizeof own, "%slibvulkan.1.dylib", SDL_GetBasePath() ? SDL_GetBasePath() : "");
    if (!access(own, R_OK)) SDL_SetHint(SDL_HINT_VULKAN_LIBRARY, own);
    else if (!access("/opt/homebrew/lib/libvulkan.1.dylib", R_OK)) SDL_SetHint(SDL_HINT_VULKAN_LIBRARY, "/opt/homebrew/lib/libvulkan.1.dylib");
#endif
    const char *only = getenv("SSBU_PREPARE_ONLY");
    if (display_hidden() && only && atoi(only)) {
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = prep_term; sa.sa_flags = (int)(SA_RESTART | SA_RESETHAND | SA_ONSTACK);
        sigemptyset(&sa.sa_mask);
        sigaction(SIGTERM, &sa, NULL);
    }
#ifdef __APPLE__
    if (display_hidden()) SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");
#endif
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) { printf("display: SDL video cannot start: %s\n", SDL_GetError()); fflush(stdout); ExitProcess(5); }
#ifdef __APPLE__
    if (display_hidden()) mac_no_dock();                /* after SDL made its own NSApplication */
#endif
    keep_awake_request();      /* after video starts: the posix shim calls SDL_DisableScreenSaver, which fails before it */
    const GfxOptions *go = gfx_options();
    int cw = go->width, ch = go->height;
    SDL_WindowFlags flags = SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE;
    if (display_hidden()) flags |= SDL_WINDOW_HIDDEN;
    else if (go->window_mode) {
        const SDL_DisplayMode *dm = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay());
        if (dm) { cw = dm->w; ch = dm->h; }
        flags |= mode_is_full(go->window_mode) ? SDL_WINDOW_FULLSCREEN : SDL_WINDOW_BORDERLESS;
    }
    printf("display: window %s, client %dx%d (graphics.ini), SDL video driver %s\n", display_hidden() ? "not shown (SSBU_SHOW=0)" : go->window_mode == 2 ? "fullscreen" : go->window_mode ? "borderless" : "windowed", cw, ch, SDL_GetCurrentVideoDriver());
    SDL_Window *w = SDL_CreateWindow(g_title, cw, ch, flags);
    if (!w) { printf("display: SDL_CreateWindow failed: %s\n", SDL_GetError()); fflush(stdout); ExitProcess(5); }
#ifdef __APPLE__
    if (!display_hidden()) mac_set_app_icon();
#endif
#ifdef __linux__
    if (!display_hidden()) window_icon(w);
#endif
    { LARGE_INTEGER t; QueryPerformanceCounter(&t); g_la_t_window = t.QuadPart; }
    SDL_AddEventWatch(close_watch, NULL);
    g_win_w = go->width; g_win_h = go->height; g_mode_now = go->window_mode;
    menu_sdl_attach(w);
    g_hwnd = (HWND)w;
    plat_game_window = (HWND)w;
    InterlockedExchange(&g_ready, 1);
    for (;;) {
        SDL_Event e;
        if (SDL_WaitEventTimeout(&e, 8)) { while (SDL_PollEvent(&e)) {} }       /* the watch saw them; the keyboard state is current */
        plat_window_service();
        if (!display_hidden()) window_mode_service(w);
        menu_sdl_service();
    }
    return 0;
}
#endif
/* Signals the guest's vsync event 60 times per second. */
static DWORD WINAPI vsync_thread(LPVOID arg) {
    (void)arg;
    LARGE_INTEGER next;
    QueryPerformanceCounter(&next);
    if (!old_pacing()) {
        LARGE_INTEGER t0 = next, now;
        LONG64 n = 0;
        HANDLE timer = CreateWaitableTimerExW(NULL, NULL, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        int lock_tried = 0;
        LONG64 vb_last = 0;
        LONGLONG auto_t0 = 0;                                                     /* vsync = auto: the start of the window of locked ticks (pace_auto_slow) */
        int auto_n = 0;
        pace_options();
        display_perf_thread();
#ifdef __APPLE__
        mac_realtime_60hz();
#endif
        for (;;) {
            if (g_pace_want && !lock_tried && g_vb_state == 2) {                  /* session 14: the refresh is measured: lock to it or not */
                lock_tried = 1;
                int k = pace_try_lock();
                if (k) { vb_last = g_vb_count; InterlockedExchange(&g_lock_k, k); }
            }
            if (g_pace_want && !lock_tried && g_vb_state == -1) { lock_tried = 1; printf("display: no vblank source: our own 60 Hz clock%c", 10); }
            if (g_lock_k) {
                LONG64 k = g_lock_k, vb_target = vb_last + k, vc, vq;
                int timeouts = 0;
                double period;
                AcquireSRWLockExclusive(&g_vb_lock);
                while (g_vb_count < vb_target && timeouts < 5) if (!SleepConditionVariableSRW(&g_vb_cv, &g_vb_lock, 20, 0)) timeouts++;
                vc = g_vb_count; vq = g_vb_qpc; period = g_vb_period;
                ReleaseSRWLockExclusive(&g_vb_lock);
                if (vc < vb_target) {                                              /* no vblank for 100 ms (display off, mode change): our clock goes on from here */
                    printf("display: no vblank for 100 ms: display lock off, our own 60 Hz clock goes on%c", 10);
                    InterlockedExchange(&g_lock_k, 0);
                    QueryPerformanceCounter(&now);
                    t0.QuadPart = now.QuadPart - n * g_freq.QuadPart / 60;
                    continue;
                }
                LONG64 extra = (vc - vb_target) / k;                               /* whole game frames this thread slept through */
                vb_last = vb_target + extra * k;
                precise_wait_until(vq - (LONGLONG)((double)(vc - vb_last) * period) + (LONGLONG)(period * g_lock_phase), timer);
                if (extra) InterlockedExchangeAdd64(&g_vsync_late, extra);
                if (g_pace_auto) {                                                 /* auto: a lock that runs slow (variable refresh) goes back to our clock */
                    QueryPerformanceCounter(&now);
                    if (!auto_t0) auto_t0 = now.QuadPart;
                    else if ((auto_n += 1 + (int)extra) >= PACE_AUTO_WINDOW) {
                        double ms = (double)(now.QuadPart - auto_t0) * 1000.0 / (double)g_freq.QuadPart;
                        if (pace_auto_slow(ms, auto_n)) {
                            printf("display: vsync = auto: display lock gave %d ticks in %.1f ms (%.2f frames per second): display lock off, our own 60 Hz clock goes on%c", auto_n, ms, auto_n * 1000.0 / ms, 10);
                            InterlockedExchange(&g_lock_k, 0);
                        }
                        auto_t0 = now.QuadPart; auto_n = 0;
                    }
                }
                n += 1 + extra;
                t0.QuadPart = 0;
            } else {
            if (!t0.QuadPart) { QueryPerformanceCounter(&now); t0.QuadPart = now.QuadPart - n * g_freq.QuadPart / 60; }
            LONGLONG target = t0.QuadPart + (n + 1) * g_freq.QuadPart / 60;       /* no accumulated rounding */
            precise_wait_until(target, timer);
            QueryPerformanceCounter(&now);
            LONG64 passed = (now.QuadPart - t0.QuadPart) * 60 / g_freq.QuadPart;   /* >= n + 1; more when this thread was kept off the CPU */
            if (passed < n + 1) passed = n + 1;
            if (passed > n + 1) InterlockedExchangeAdd64(&g_vsync_late, passed - (n + 1));
            n = passed;
            }
            if (g_vsync_event) { os_signal_event(g_vsync_event); InterlockedIncrement64(&g_vsync_signals); }
            AcquireSRWLockExclusive(&g_vsync_lock);
            { LARGE_INTEGER tq; QueryPerformanceCounter(&tq); g_tick_at[n & 15] = tq.QuadPart; }      /* L1: when this tick was given */
            InterlockedExchange64(&g_vsync_n, n);
            ReleaseSRWLockExclusive(&g_vsync_lock);
            { LONG64 dt = g_defer_target; if (dt && !(dt & TQ_FLAG) && n >= dt) nvn_front_post_present_flush(); }      /* session 14: the frame kept for this tick goes to the window now */
            { void set_between_tick(void); set_between_tick(); }      /* (Ranked sets, nvn_gl.c) returns at once unless the picture between two games is held */
            WakeAllConditionVariable(&g_vsync_cv);
            vsync_test_key();
        }
    }
    for (;;) {
        next.QuadPart += g_freq.QuadPart / 60;
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        LONGLONG ms = (next.QuadPart - now.QuadPart) * 1000 / g_freq.QuadPart;
        if (ms > 0) Sleep((DWORD)ms); else next = now;
        if (g_vsync_event) { os_signal_event(g_vsync_event); InterlockedIncrement64(&g_vsync_signals); }
        vsync_test_key();
    }
}
static void vsync_test_key(void) {
#ifndef _WIN32
    {   static int said; if (!said && getenv("SSBU_AUTOKEY")) { said = 1; printf("display: SSBU_AUTOKEY is not available in the Linux build (use SSBU_SEQ)\n"); } }
    return;
#endif
    {
        /* Test aid: SSBU_AUTOKEY=<letter>,<first second>,<every n seconds> presses a key now and then, so a run without a person can get
         * past "press any button". Only while this window is the foreground window, so the key never reaches another program. */
        static int key = -1, first, every, tick, down;
        if (key == -1) {
            const char *e = getenv("SSBU_AUTOKEY");
            key = 0;
            if (e && e[0]) { key = e[0]; first = 30; every = 5; sscanf(e + 1, ",%d,%d", &first, &every); if (every < 1) every = 1; }
        }
        tick++;
        if (key && down && tick - down >= 8) { keybd_event((BYTE)key, 0, KEYEVENTF_KEYUP, 0); down = 0; }
        else if (key && !down && tick >= first * 60 && (tick - first * 60) % (every * 60) == 0 && ((tick % 600 == 0 ? (void)printf("display: test key wanted, window foreground: %d%c", GetForegroundWindow() == g_hwnd, 10) : (void)0), 1) && (GetForegroundWindow() == g_hwnd || (SetForegroundWindow(g_hwnd), GetForegroundWindow() == g_hwnd))) { keybd_event((BYTE)key, 0, 0, 0); down = tick; printf("display: test key %c pressed at frame tick %d%c", key, tick, 10); }
    }
}

void hitch_init(void); void hitch_pacing(int on);      /* hitch.c: SSBU_HITCH */
void display_init(void) {
    QueryPerformanceFrequency(&g_freq);
    /* P3 round 3: the console's waits with a time-out (nn::os::TimedWaitEvent, TimedReceiveMessageQueue, timed condition
     * variables: os_threads.c, SleepConditionVariableCS with whole milliseconds) end at the time asked for. At the
     * default Windows timer period they ended at the next 15.6 ms tick, so a thread that polls with a 1 ms time-out ran
     * 64 times per second: the movie player's two feed threads delivered one sample per tick and its pre-roll loop
     * [game 0x71036f27b4, 125 x 10 ms, holding the player's mutex] ran out every time (1.3 s, main thread blocked).
     * SSBU_TIMER_PERIOD=<ms> (default 1; 0 = leave the system default). */
    { const char *e = getenv("SSBU_TIMER_PERIOD"); int ms = e ? atoi(e) : 1; if (ms > 0) { MMRESULT r = timeBeginPeriod((UINT)ms); printf("display: system timer period %d ms requested (%s)%c", ms, r == TIMERR_NOERROR ? "ok" : "refused", 10); } }
    hitch_init();
#ifdef __APPLE__
    mac_main_window(window_thread);                     /* the process's first thread (plat/mac_main.h) */
#else
    CreateThread(NULL, 0, window_thread, NULL, 0, NULL);
#endif
    while (!g_ready) Sleep(1);
    nvn_gl_start(g_hwnd);
    speed_init();
    if (!g_lockstep && !old_pacing()) CreateThread(NULL, 0, vblank_thread, NULL, 0, NULL);      /* session 14: the display's vblanks, timed */
    if (!g_lockstep) CreateThread(NULL, 0, vsync_thread, NULL, 0, NULL);
    { void nvn_vk_selftest_hook(void); nvn_vk_selftest_hook(); }      /* nvn_vk.c: SSBU_RENDERER=vk SSBU_VK_SELFTEST=<frames>, then exit (plan\phases\V1_vulkan.md, M1) */
}

/* Called after every presented frame (nvn_gl.c has already put it in the window): holds the caller to 60 Hz. */
static volatile LONG g_interval = 1;         /* nvnWindowSetPresentInterval: display refreshes per presented frame (0 = do not wait) */
void display_set_interval(int n) { InterlockedExchange(&g_interval, n < 0 ? 0 : n > 5 ? 5 : n); }
void nvn_pf_pace(LONG64 ticks);            /* nvn_gl.c: timing scopes */
/* SSBU_CLOCKSTAT=1: per 600 presented frames, the real time, the vsync signals sent, the refreshes the game counted
 * (its frame counter at 0x710593a440: 600 = one step per presented frame) and the refreshes this thread slept through. */
static LONG64 g_cs_steps, g_cs_hist[4];      /* game steps (1 + refreshes skipped) and the histogram of "refreshes counted since the last present" 0, 1, 2, 3+ */
/* nvn_gl.c, at nvnWindowAcquireTexture: the game's window object is the index pointer - 0x30; + 0x138 = refreshes its
 * VSync Count Thread has counted, + 0x140 = the count at its previous present. Right after this call the game computes
 * steps = max(count - last, 1) (0x710386fc30) and then stores last = count. */
uint64_t display_wnd_count_addr(void) { return g_wnd_count_addr; }      /* track R1 round 5 (r1_state.c run-ahead): the refresh count is wall time, not rolled back */
void display_clock_sample(uint64_t index_ptr) {
    if (index_ptr) g_wnd_count_addr = index_ptr - 0x30 + 0x138;      /* session 13 (track V): known at normal speed too, for the wait below */
    if (!g_clockstat || !index_ptr) return;
    uint64_t count = rd64(index_ptr - 0x30 + 0x138), last = rd64(index_ptr - 0x30 + 0x140);
    LONG64 d = (LONG64)(count - last);
    g_cs_steps += d > 1 ? d : 1;
    g_cs_hist[d <= 0 ? 0 : d >= 3 ? 3 : d]++;
}
static void clock_stat(LONG64 n, LARGE_INTEGER now) {
    static LARGE_INTEGER t_last; static LONG64 sig_last, late_last, steps_last, h_last[4];
    if (!g_clockstat || n % 600) return;
    LONG64 sig = g_vsync_signals, late = g_vsync_late;
    if (t_last.QuadPart) printf("clock: frames %lld-%lld real %.3f s, vsync signals %lld (%.2f Hz), game steps %lld = %.2f s of match time, refreshes counted between presents 0:%lld 1:%lld 2:%lld 3+:%lld, slept through by the vsync thread %lld%c", (long long)(n - 600), (long long)n,
        (double)(now.QuadPart - t_last.QuadPart) / (double)g_freq.QuadPart, (long long)(sig - sig_last), (double)(sig - sig_last) * (double)g_freq.QuadPart / (double)(now.QuadPart - t_last.QuadPart), (long long)(g_cs_steps - steps_last), (double)(g_cs_steps - steps_last) / 60.0,
        (long long)(g_cs_hist[0] - h_last[0]), (long long)(g_cs_hist[1] - h_last[1]), (long long)(g_cs_hist[2] - h_last[2]), (long long)(g_cs_hist[3] - h_last[3]), (long long)(late - late_last), 10);
    t_last = now; sig_last = sig; late_last = late; steps_last = g_cs_steps; memcpy(h_last, g_cs_hist, sizeof h_last);
}
static void pb_present(LARGE_INTEGER now);             /* (0.2.58) perf_bench.c (end of this file): the player benchmark, SSBU_BENCH_OUT */
static void lt_poll(LONG64 qpc); static void lat_trace_report(FILE *out); int lat_trace_on(void);      /* lat_trace.c (end of this file): SSBU_LAT_TRACE, test only */
/* (M121) SSBU_GO_TRACE=<n> (default 0: off): present-to-present times around each online match's GO! (the base state, rb_rollback.c
 * go_trace_mark 3) and its entrance hold (marks 1 / 2). n presents after the base one line per match: the entrance + countdown
 * (the frames between the hold's end and the base), the hold's frame, the GO! frame and the frames after it, and every frame over
 * 20 ms by its place (H = the hold's frame, G = the GO! frame). A mark names the present the work lands in (the next one). */
#define GT_N 4096
static double g_gt_ms[GT_N]; static LONG64 g_gt_at[4]; static int g_gt_on = -1, g_gt_after = 120; static LARGE_INTEGER g_gt_last;
int go_trace_on(void) { if (g_gt_on < 0) { const char *e = getenv("SSBU_GO_TRACE"); g_gt_on = e && atoi(e) > 0; if (g_gt_on) g_gt_after = atoi(e) < 1000 ? atoi(e) : 1000; } return g_gt_on; }
void go_trace_mark(int kind) {                          /* 1 = the hold begins, 2 = it ends, 3 = the base state (GO!) */
    if (!go_trace_on() || kind < 1 || kind > 3) return;
    if (kind == 1) { g_gt_at[2] = 0; g_gt_at[3] = 0; }
    g_gt_at[kind] = g_frames + 1;
}
static void go_trace_present(LONG64 n, LARGE_INTEGER now) {
    if (!go_trace_on()) return;
    double ms = g_gt_last.QuadPart ? (double)(now.QuadPart - g_gt_last.QuadPart) * 1000.0 / (double)g_freq.QuadPart : 0; g_gt_last = now;
    g_gt_ms[n % GT_N] = ms;
    LONG64 g = g_gt_at[3];
    if (!g || n != g + g_gt_after) return;
    LONG64 h = g_gt_at[1], he = g_gt_at[2] ? g_gt_at[2] : h, from = h ? he + 1 : g - 420;
    if (from < g - 1000) from = g - 1000; if (from < 1) from = 1;
    double bmax = 0, amax = 0, asum = 0; LONG64 bat = 0, aat = 0; int bn = 0, bover = 0, an = 0, aover = 0;
    for (LONG64 k = from; k < g; k++) { double v = g_gt_ms[k % GT_N]; bn++; if (v > bmax) { bmax = v; bat = k; } bover += v > 20; }
    for (LONG64 k = g + 1; k <= n; k++) { double v = g_gt_ms[k % GT_N]; an++; asum += v; if (v > amax) { amax = v; aat = k; } aover += v > 20; }
    char line[1400]; int o = 0;
    o += snprintf(line + o, sizeof line - o, "go-trace: GO! frame %.1f ms (G-1 %.1f, G+1 %.1f, G+2 %.1f); ", g_gt_ms[g % GT_N], g_gt_ms[(g - 1) % GT_N], g_gt_ms[(g + 1) % GT_N], g_gt_ms[(g + 2) % GT_N]);
    if (h) { double hs = 0; for (LONG64 k = h; k <= he; k++) hs += g_gt_ms[k % GT_N]; o += snprintf(line + o, sizeof line - o, "hold frame(s) %lld: %.1f ms; ", (long long)(he - h + 1), hs); }
    else o += snprintf(line + o, sizeof line - o, "no hold; ");
    o += snprintf(line + o, sizeof line - o, "entrance+countdown %d frames max %.1f ms (G%lld), over 20 ms %d; after %d frames max %.1f ms (G+%lld) mean %.2f, over 20 ms %d; over 20 ms:",
                  bn, bmax, (long long)(bat - g), bover, an, amax, (long long)(aat - g), an ? asum / an : 0.0, aover);
    for (LONG64 k = (h ? h : from); k <= n && o < (int)sizeof line - 24; k++) { double v = g_gt_ms[k % GT_N]; if (v <= 20) continue;
        if (h && k >= h && k <= he) o += snprintf(line + o, sizeof line - o, " H%lld:%.0f", (long long)(k - h), v);
        else o += snprintf(line + o, sizeof line - o, " G%+lld:%.0f", (long long)(k - g), v); }
    printf("%s\n", line); fflush(stdout);
    g_gt_at[1] = g_gt_at[2] = g_gt_at[3] = 0;
}
/* New pacing, part 1 (nvnQueuePresentTexture, after the frame is in the window): decides the refresh that shows it. */
static void frame_queued(void) {
    static LARGE_INTEGER second_start;
    static LONG64 second_frames;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (!second_start.QuadPart) second_start = now;
    LONG64 n = InterlockedIncrement64(&g_frames);
    go_trace_present(n, now);
    second_frames++;
    {   /* session 14: the game's thread on the performance cores (set once), and where it is seen at each present */
        static DWORD tid;
        if (tid != GetCurrentThreadId()) { tid = GetCurrentThreadId(); display_perf_thread(); }
        if (g_pc_n > 0) { g_pc_frames++; if (g_cpu_class[GetCurrentProcessorNumber() & 255] < g_class_max) g_pc_frames_slow++; }
    }
    if (InterlockedExchange(&g_planned, 0)) {                      /* session 14: decided before the present (display_present_plan) */
        LONG64 held = InterlockedExchange64(&g_hold_ticks, 0);
        if (held) nvn_pf_pace(held);                               /* the hold of the finished frame is pacing time (it replaces the wait after the present) */
    } else {
    LONG64 at = g_vsync_n + 1, iv = g_interval;
    if (!iv) at = g_vsync_n;                                       /* interval 0: shown at once, nobody waits */
    else if (at < g_latch + iv) at = g_latch + iv;
    g_latch = at;
    InterlockedExchange(&g_latch_pending, iv != 0);
    }
    clock_stat(n, now);
    pb_present(now);
    {   /* TEST ONLY, SSBU_FRAMELOG=<k>: a line "frame-mark: <n>" every k presented frames, to place log events in game frames */
        static int every = -1;
        if (every < 0) { const char *e = getenv("SSBU_FRAMELOG"); every = e ? atoi(e) : 0; }
        if (every > 0 && n % every == 0) printf("frame-mark: %lld%c", (long long)n, 10);
        { void debug_mode_frame(long long frame); debug_mode_frame((long long)n); }      /* debug_mode.c: returns at once unless SSBU_DEBUG_END / SSBU_DEBUG_MATCH is set */
        g_prof15_frame = n;                                                              /* prof15.c (SSBU_PROF15, test only): presented frames, to turn CPU time into ms per frame */
    }
    if ((now.QuadPart - second_start.QuadPart) >= g_freq.QuadPart) {
        char title[160];
        if (g_lockstep) printf("speed: frame %lld, %lld frames presented in the last %.2f s (%.1f per second)%c", (long long)n, (long long)second_frames,
                               (double)(now.QuadPart - second_start.QuadPart) / (double)g_freq.QuadPart, (double)second_frames * (double)g_freq.QuadPart / (double)(now.QuadPart - second_start.QuadPart), 10);
        if (gfx_options()->overlay && second_frames) {       /* track O: frame_time_overlay = on */
            double ms = (double)(now.QuadPart - second_start.QuadPart) * 1000.0 / (double)g_freq.QuadPart / (double)second_frames;
            printf("frame-time: %.2f ms per frame over the last second (%lld frames)\n", ms, (long long)second_frames);
            snprintf(title, sizeof title, "%s - frame %lld - %lld fps - %.2f ms per frame", g_title, (long long)n, (long long)second_frames, ms);
        } else
        snprintf(title, sizeof title, "%s - frame %lld - %lld fps", g_title, (long long)n, (long long)second_frames);
        SetWindowTextA(g_hwnd, title_stats() ? title : g_title);
        second_frames = 0;
        second_start = now;
    }
}
/* ---- Track L1 (input latency), 2026-10-14.
 * (1) SSBU_L1=1, TEST ONLY: per presented game frame, on the host's clock: the game's release from its wait for the window
 *     texture (display_wait_refresh), player 1's pad poll (nnhid.c), the present call (display_present_plan), the frame
 *     READY on the render thread (recorded and submitted: display_present_defer), vkQueuePresentKHR (display_present_done)
 *     and the display's vblank that follows it (the "shown" model of session 14: the first refresh that can show it).
 *     Percentiles over fight frames at exit (`l1-stage:` lines); `l1-press:` / `l1-after:` lines for every new press of
 *     player 1 in a fight (the injected press of the sequence) with the next presents.
 * (2) latency = normal | low | lowest (graphics.ini; SSBU_LATENCY=0|1|2 or the names wins):
 *     low: the game is released from its wait LATER than the tick, by D = tick period - (largest release-to-ready time of
 *          the last 64 frames + margin), so that it reads the pad as late as the frame can still be ready for the next
 *          tick; the present stays at the tick (display lock and cadence unchanged). The refresh count the game reads is
 *          the same (the tick was given; only the moment the game goes on moves), so its logic steps do not change.
 *          A late frame that had been delayed sets D to 0 for 60 frames (one late without a delay is not ours). SSBU_LATENCY_MARGIN=<ms> (default 2.0).
 *     lowest: low + the frame is presented as soon as it is ready (no hold for the tick, as vsync = off does). */
static int g_lat_mode = -1, g_l1 = -1;
static double g_lat_margin = 3.0;
static volatile LONG g_lat_backoff;
static LONG64 g_lat_r[256];                  /* release -> ready of the last 256 frames (QPC ticks) */
static LONG64 g_lat_near;                    /* round 2: frames ready less than 2 ms before their tick while delayed */
static volatile LONG g_lat_ri;
static volatile LONG64 g_lat_release, g_lat_d_sum, g_lat_d_n, g_lat_waits, g_lat_last_d, g_lat_backoffs;
int gfx_latency(void);                       /* gfx_options.c: graphics.ini latency = normal 0 | low 1 | lowest 2 */
int latency_mode(void) {
    if (g_lat_mode < 0) {
        const char *e = getenv("SSBU_LATENCY"), *m = getenv("SSBU_LATENCY_MARGIN");
        g_lat_mode = e ? (!_stricmp(e, "lowest") ? 2 : !_stricmp(e, "low") ? 1 : !_stricmp(e, "normal") ? 0 : atoi(e)) : gfx_latency();
        if (g_lat_mode < 0 || g_lat_mode > 2) g_lat_mode = 0;
        if (m && atof(m) >= 0.0) g_lat_margin = atof(m);
        g_l1 = getenv("SSBU_L1") && atoi(getenv("SSBU_L1"));
        printf("display: latency = %s%s (margin %.1f ms)%c", g_lat_mode == 2 ? "lowest" : g_lat_mode == 1 ? "low" : "normal",
               g_lat_mode ? ": the game is released late in the frame so that it reads the pad just in time for the next tick" : "", g_lat_margin, 10);
    }
    return g_lat_mode;
}
typedef struct { LONG64 release, poll, call, ready, qp, shown, n, fight_ticks; int polls, press; } L1Frame;
static L1Frame g_l1_ring[64], g_l1_cur;
static volatile LONG64 g_l1_wr, g_l1_rd;
static volatile LONG64 g_l1_poll_qpc, g_l1_polls, g_l1_ticks;
static volatile LONG g_l1_press;             /* a new press was seen at a poll since the last present call */
static LONG64 g_l1_press_qpc, g_l1_press_left, g_l1_press_n;
#define L1_BINS 1000                         /* 0.1 ms bins up to 100 ms */
#define L1_ST 7
static LONG64 g_l1_hist[L1_ST][L1_BINS + 1], g_l1_cnt[L1_ST];
static double g_l1_sum[L1_ST], g_l1_max[L1_ST];
static const char *const k_l1_name[L1_ST] = {"release -> poll", "poll -> present call", "present call -> ready (render thread)", "ready -> vkQueuePresentKHR (hold)",
                                             "vkQueuePresentKHR -> next vblank", "poll -> next vblank after the present (TOTAL of our pipeline)", "tick -> release (latency mode delay)"};
static void l1_add(int k, LONG64 a, LONG64 b) {
    if (!a || !b) return;
    double ms = (double)(b - a) * 1000.0 / (double)g_freq.QuadPart;
    if (ms < 0) return;
    int bin = (int)(ms * 10.0); if (bin > L1_BINS) bin = L1_BINS;
    g_l1_hist[k][bin]++; g_l1_cnt[k]++; g_l1_sum[k] += ms; if (ms > g_l1_max[k]) g_l1_max[k] = ms;
}
static volatile LONG g_l1_trace_left, g_l1_trace_done;
static LONG64 g_l1_trace_t0;
int display_l1_trace(void) { return g_l1_trace_left > 0; }
double display_l1_ms(void) { LARGE_INTEGER n; QueryPerformanceCounter(&n); return (double)(n.QuadPart - g_l1_trace_t0) * 1000.0 / (double)g_freq.QuadPart; }
static volatile uint64_t g_pad_any[8];
void display_pad_any(unsigned id, uint64_t b) { g_pad_any[id & 7] = b; }
uint64_t display_p1_buttons(void) { uint64_t b = 0; for (int i = 0; i < 8; i++) b |= g_pad_any[i]; return b; }      /* every local pad, ORed */
/* (rb-8ms 2026-11-13, OpenSmash A2 f9dd11f, after the community's less-lag "index mode"; reimplemented) SSBU_FRAME_INDEX: the game's
 * f_710386ab10 (13.0.4; 0x710386b0c0 on 13.0.5) picks the texture of a ring of three (this + 0xa0, count at ring + 0x30, entries
 * 0x20 apart from ring + 0x50) that the frame is drawn into: entry (count + 2) % 3, "two behind". 1 = one behind, 0 = immediate:
 * the count the function reads is moved for the duration of the call and put back after it (the function only reads it).
 * Default 2 = the game's own (off). Sync: nothing of the simulation reads it.
 * MEASURED 2026-11-24 (SSBU_LAT_TRACE, offline CPU fight, latency = low, pipe on): keep 2. With the game's own index the window
 * texture presented (the one acquired last, nvn_gl.c pipe) is always the one the newest submission drew: 0 frames behind, picture
 * age 15.5 ms (pad read -> vkQueuePresentKHR). With 1 the game draws into another texture of the ring and every present shows the
 * picture of 2 frames before: 2 frames behind, 48.8 ms. (OpenSmash's gain comes from its own present path; ours already shows the
 * newest picture.) */
static ImportFn g_fi_orig; static int g_fi_shift; static volatile LONG64 g_fi_calls;
static LONG64 g_fi_rel[3]; static int g_fi_rel_last = -1;
static void fi_hook(Ctx *c, void *u) {
    (void)u;
    uint64_t ring = rd64(c->x[0] + 0xa0);
    if (!ring) { g_fi_orig(c); return; }
    uint32_t cnt = rd32(ring + 0x30), set = cnt + 3u - (uint32_t)g_fi_shift;
    if (lat_trace_on() > 0) {      /* SSBU_LAT_TRACE (test): the ring entry this frame is drawn into against the window texture index acquired last (nvn_gl.c win_acquire) */
        long nvn_win_acq_next(void); long an = nvn_win_acq_next();
        int ent = (int)((set + 2u) % 3u), acq = (int)(((an % 3) + 3) % 3), rel = (ent - acq + 3) % 3;
        g_fi_rel[rel]++;
        static int said; if ((rel != g_fi_rel_last || g_fi_calls < 4) && said < 60) { said++; printf("lat-trace: frame index: ring count %u, entry drawn %d (SSBU_FRAME_INDEX shift %d), last window acquire index %d (host counter %ld): entry - acquire = %d%s%c", cnt, ent, g_fi_shift, acq, an, rel, rel != g_fi_rel_last && g_fi_rel_last >= 0 ? " CHANGED" : "", 10); g_fi_rel_last = rel; }
    }
    if (!g_fi_shift) { InterlockedIncrement64(&g_fi_calls); g_fi_orig(c); return; }      /* (the trace only looks: the game's own entry) */
    wr32(ring + 0x30, set);
    g_fi_orig(c);
    if (rd32(ring + 0x30) == set) wr32(ring + 0x30, cnt);
    if (InterlockedIncrement64(&g_fi_calls) == 1) {
        const char *guest_thread_name_of(DWORD tid); const char *nm = guest_thread_name_of(GetCurrentThreadId());
        printf("display: frame index: first call (thread %s, ring %llx, count %u)%c", nm ? nm : "?", (unsigned long long)ring, cnt, 10); fflush(stdout);
    }
}
void display_frame_index_init(void) {                   /* boot.c, after the game's static constructors */
    const char *e = getenv("SSBU_FRAME_INDEX");
    int n = e && *e ? atoi(e) : 2;
    if (n < 0 || n > 2) n = 2;
    if (n == 2 && lat_trace_on() <= 0) return;           /* (SSBU_LAT_TRACE: the hook only looks, see fi_hook) */
    int hook_install(uint64_t addr, void (*repl)(Ctx *, void *), void *user, ImportFn *orig);
    g_fi_shift = 2 - n;
    printf("display: frame index (SSBU_FRAME_INDEX=%d): the frame is drawn %s (the game's own: two behind): hook %s%c", n, n == 1 ? "one behind" : "into the texture shown now",
           hook_install(GA(0x710386ab10ull), fi_hook, NULL, &g_fi_orig) ? "on" : "FAILED", 10);
    fflush(stdout);
}
void display_l1_poll(uint64_t buttons, long long fight_ticks, long long poll) {
    static uint64_t prev;
    LARGE_INTEGER now;
    latency_mode();
    QueryPerformanceCounter(&now);
    lt_poll(now.QuadPart);                                 /* SSBU_LAT_TRACE (test): a real frame */
    g_l1_poll_qpc = now.QuadPart; g_l1_polls++; g_l1_ticks = fight_ticks;
    if (g_l1_trace_left > 0) printf("l1-trace: %+8.2f %-26s POLL player 1 buttons %llx, fight ticks %lld%c", display_l1_ms(), "(poll)", (unsigned long long)buttons, fight_ticks, 10);
    if (g_l1 && fight_ticks > 0 && buttons && !(prev & buttons)) {
        unsigned long nvn_front_present_tid(void);
        printf("l1-press: game frame counter [0x710593a440] %llu, window refresh count %llu; player 1 poll %lld (fight-frame ticks %lld, presented frames %lld, poll thread %lu, presenting thread %lu): buttons %llx, %.2f ms after the game's release%c", (unsigned long long)rd64(GA(0x710593a440ull)), (unsigned long long)(g_wnd_count_addr ? rd64(g_wnd_count_addr) : 0), poll, fight_ticks, (long long)g_frames, GetCurrentThreadId(), nvn_front_present_tid(),
               (unsigned long long)buttons, g_lat_release ? (double)(now.QuadPart - g_lat_release) * 1000.0 / (double)g_freq.QuadPart : -1.0, 10);
        g_l1_press_qpc = now.QuadPart; g_l1_press_left = 6; g_l1_press_n = 0;
        if (!g_l1_trace_done && getenv("SSBU_L1_TRACE")) { g_l1_trace_done = 1; g_l1_trace_t0 = now.QuadPart; InterlockedExchange(&g_l1_trace_left, 7); }
        InterlockedExchange(&g_l1_press, 1);
    }
    prev = buttons;
}
/* L1 early present (nvn_gl.c l1_early_present): called at the start of the game's wait for the window texture. Also counts
 * the game's submissions between that wait and its present (must be 0 for the early present to show the whole picture). */
static volatile LONG g_l1_waited, g_l1_subs_now;
static LONG64 g_l1_chk_frames, g_l1_chk_bad, g_l1_chk_subs, g_l1_early_skips;
static int g_l1_early = -1;
int display_l1_early(void) {
    if (g_l1_early < 0) { const char *e = getenv("SSBU_L1_EARLY"); latency_mode(); g_l1_early = e && atoi(e) != 0;      /* TEST ONLY: 1 game submission comes after the wait in every frame (l1-submit), so the picture is NOT complete there */ printf("display: early present %s%c", g_l1_early ? "ON: the picture the game finished before its wait goes to the window at the tick it waits for" : "off", 10); }
    g_l1_subs_now = 0;
    InterlockedExchange(&g_l1_waited, 1);
    return g_l1_early;
}
int display_l1_pipe_default(void) { return 1; }      /* L1 round 4: pipe ON by default (coordinator 2026-10-14); SSBU_L1_PIPE=0 = the old path */
void display_l1_submit(void) { if (g_l1_waited) InterlockedIncrement(&g_l1_subs_now); }
void display_l1_early_skip(void) { g_l1_early_skips++; }
/* game thread, display_present_plan */
static void l1_plan(int late) {
    if (g_l1_trace_left > 0) { printf("l1-trace: %+8.2f present call planned (frames left %ld)%c", display_l1_ms(), (long)g_l1_trace_left, 10); InterlockedDecrement(&g_l1_trace_left); }
    if (InterlockedExchange(&g_l1_waited, 0)) { g_l1_chk_frames++; if (g_l1_subs_now) { g_l1_chk_bad++; g_l1_chk_subs += g_l1_subs_now; } }
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (late && g_lat_mode > 0) { InterlockedExchange(&g_lat_backoff, 300); g_lat_backoffs++; }      /* round 2: ANY late frame: no delay for 300 frames (a spike tends to come with others) */
    L1Frame f;
    memset(&f, 0, sizeof f);
    f.release = g_lat_release; f.poll = g_l1_poll_qpc; f.call = now.QuadPart; f.n = g_frames + 1; f.polls = (int)InterlockedExchange64(&g_l1_polls, 0); f.fight_ticks = g_l1_ticks;
    f.press = InterlockedExchange(&g_l1_press, 0);
    if (f.poll && f.poll < f.release) f.poll = 0;                  /* no poll since the release: the frame did not read the pad after it */
    g_l1_ring[g_l1_wr & 63] = f;
    InterlockedIncrement64(&g_l1_wr);
}
/* render thread, display_present_defer: the frame is recorded and submitted */
static void l1_ready(LONG64 tgt) {
    int late = 0;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (g_l1_wr - g_l1_rd > 4) g_l1_rd = g_l1_wr - 1;               /* lost step (first-run screen, a movie): resynchronise */
    if (g_l1_rd >= g_l1_wr) { memset(&g_l1_cur, 0, sizeof g_l1_cur); return; }
    g_l1_cur = g_l1_ring[g_l1_rd & 63];
    InterlockedIncrement64(&g_l1_rd);
    g_l1_cur.ready = now.QuadPart;
    (void)late;
    if (g_lat_mode > 0 && tgt && g_lat_last_d > 0) {      /* round 2: a NEAR miss of a delayed frame (ready < 2 ms before its tick): no delay for 120 frames */
        LONG64 n = g_vsync_n, t = g_tick_at[n & 15];
        double per = g_lock_k ? (double)g_lock_k * g_vb_period : (double)g_freq.QuadPart / 60.0;
        if (t && (double)t + (double)(tgt - n) * per - (double)now.QuadPart < 2.0 * (double)g_freq.QuadPart / 1000.0) { if (g_lat_backoff < 120) InterlockedExchange(&g_lat_backoff, 120); g_lat_near++; }
    }
    if (g_l1_cur.release && now.QuadPart > g_l1_cur.release && now.QuadPart - g_l1_cur.release < g_freq.QuadPart / 10) {
        LONG i = InterlockedIncrement(&g_lat_ri);
        g_lat_r[i & 255] = now.QuadPart - g_l1_cur.release;
    }
}
/* render thread, display_present_done: vkQueuePresentKHR returned; shown = QPC of the vblank after it */
static void l1_done(int fight, LONG64 shown) {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    L1Frame *f = &g_l1_cur;
    if (!f->call) return;
    f->qp = now.QuadPart; f->shown = shown;
    if (fight && g_l1) {
        l1_add(0, f->release, f->poll); l1_add(1, f->poll, f->call); l1_add(2, f->call, f->ready); l1_add(3, f->ready, f->qp); l1_add(4, f->qp, f->shown); l1_add(5, f->poll, f->shown);
    }
    if (g_l1 && g_l1_press_left > 0) {
        double fq = (double)g_freq.QuadPart / 1000.0, p = (double)g_l1_press_qpc;
        printf("l1-after: present %lld after the press poll (game frame %lld, fight ticks %lld, polls %d%s): release %+.2f, poll %+.2f, present call %+.2f, ready %+.2f, vkQueuePresentKHR %+.2f, next vblank %+.2f ms%c",
               (long long)g_l1_press_n, (long long)f->n, (long long)f->fight_ticks, f->polls, f->press ? ", THE PRESS POLL" : "", ((double)f->release - p) / fq, f->poll ? ((double)f->poll - p) / fq : -999.0,
               ((double)f->call - p) / fq, ((double)f->ready - p) / fq, ((double)f->qp - p) / fq, ((double)f->shown - p) / fq, 10);
        if (f->press || g_l1_press_n) { g_l1_press_n++; g_l1_press_left--; }
    }
    f->call = 0;
}
/* game thread, end of display_wait_refresh (normal speed): latency = low / lowest delays the release */
static void lat_release(void) {
    static HANDLE timer;
    LARGE_INTEGER now;
    latency_mode();
    int r1_rb_paced(void);
    if (g_lat_mode > 0 && !g_lockstep && !r1_rb_paced()) {      /* (0.2.39) not in an online rollback match: its own pacing and the 1-frame queue time it */
        LONG64 n = g_vsync_n, t = g_tick_at[n & 15];
        double per = g_lock_k ? (double)g_lock_k * g_vb_period : (double)g_freq.QuadPart / 60.0;
        g_lat_last_d = 0;
        if (g_lat_backoff > 0) InterlockedDecrement(&g_lat_backoff);
        else if (t && n == g_latch && g_lat_ri >= 256) {
            LONG64 mx = 0;
            for (int i = 0; i < 256; i++) if (g_lat_r[i] > mx) mx = g_lat_r[i];
            double d = per - (double)mx - g_lat_margin * (double)g_freq.QuadPart / 1000.0, dmax = per - 4.0 * (double)g_freq.QuadPart / 1000.0;
            if (d > dmax) d = dmax;
            if (d > (double)g_freq.QuadPart / 2000.0) {
                if (!timer) timer = CreateWaitableTimerExW(NULL, NULL, 0x00000002, TIMER_ALL_ACCESS);
                precise_wait_until(t + (LONG64)d, timer);
                g_lat_d_sum += (LONG64)d; g_lat_d_n++; g_lat_last_d = (LONG64)d;
            }
        }
        g_lat_waits++;
    }
    QueryPerformanceCounter(&now);
    g_lat_release = now.QuadPart;
    if (g_l1 && g_tick_at[g_vsync_n & 15]) l1_add(6, g_tick_at[g_vsync_n & 15], now.QuadPart);
}
static void l1_report(FILE *out) {
    latency_mode();
    fprintf(out, "l1-submit: frames whose present followed a wait for the window texture: %lld; of them with submissions of the game BETWEEN the wait and the present: %lld (%lld submissions)%s; early presents used by the game's present: %lld\n", (long long)g_l1_chk_frames, (long long)g_l1_chk_bad, (long long)g_l1_chk_subs,
            g_l1_chk_bad ? " (an early present would miss them)" : " (the picture is complete when the wait begins)", (long long)g_l1_early_skips);
    { void nvn_l1_report(FILE *out); nvn_l1_report(out); }
    if (g_lat_mode) fprintf(out, "l1: latency = %s: release delayed in %lld of %lld waits, mean delay %.2f ms, late frames (then 300 frames without) %lld, near misses (then 120 without) %lld\n", g_lat_mode == 2 ? "lowest" : "low", (long long)g_lat_d_n, (long long)g_lat_waits,
                            g_lat_d_n ? (double)g_lat_d_sum / (double)g_lat_d_n * 1000.0 / (double)g_freq.QuadPart : 0.0, (long long)g_lat_backoffs, (long long)g_lat_near);
    if (!g_l1) return;
    for (int k = 0; k < L1_ST; k++) {
        if (!g_l1_cnt[k]) continue;
        double q[4] = {0.5, 0.95, 0.99, 0}; double v[3] = {0, 0, 0};
        for (int j = 0; j < 3; j++) { LONG64 want = (LONG64)(q[j] * (double)g_l1_cnt[k]), acc = 0; for (int b = 0; b <= L1_BINS; b++) { acc += g_l1_hist[k][b]; if (acc > want) { v[j] = (b + 0.5) / 10.0; break; } } }
        fprintf(out, "l1-stage: %-62s fight frames %6lld: mean %6.2f ms, median %6.2f, 95 %% %6.2f, 99 %% %6.2f, max %6.2f\n", k_l1_name[k], (long long)g_l1_cnt[k], g_l1_sum[k] / (double)g_l1_cnt[k], v[0], v[1], v[2], g_l1_max[k]);
    }
}

/* Session 14, game thread, BEFORE the present job goes to the render thread (Vulkan only; OpenGL keeps the path above):
 * the refresh that shows this frame, by the same rule as frame_queued, and whether the present is held for it. A frame
 * queued before the tick it is due at (on time) is held until that tick; a late one is presented at once. */
static LONG64 g_hold_q, g_hold_q_late;                 /* (0.2.38) frames held by the rollback present queue / too late for it */
static int tgt_due(LONG64 t) { if (!t) return 0; if (t & TQ_FLAG) { LARGE_INTEGER n; QueryPerformanceCounter(&n); return n.QuadPart >= (t & ~TQ_FLAG); } return g_vsync_n >= t; }
static HANDLE g_tq_ev;
static DWORD WINAPI tq_thread(LPVOID u) {                /* (0.2.38) the present queue's clock: the oldest kept frame with a time target, at that time */
    (void)u;
    HANDLE timer = CreateWaitableTimerExW(NULL, NULL, 0x00000002, TIMER_ALL_ACCESS);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
#ifdef __APPLE__
    mac_realtime_60hz();
#endif
    for (;;) {
        LONG64 t = g_defer_target;
        if (!(t & TQ_FLAG)) { WaitForSingleObject(g_tq_ev, 20); continue; }
        precise_wait_until((LONGLONG)(t & ~TQ_FLAG), timer);
        if (g_defer_target != t) continue;                 /* (presented meanwhile: the next one) */
        nvn_front_post_present_flush();
        for (int i = 0; i < 40 && g_defer_target == t; i++) WaitForSingleObject(g_tq_ev, 1);      /* until the render thread took it */
    }
    return 0;
}
long long display_hold_q(int late) { return late ? g_hold_q_late : g_hold_q; }
void display_present_plan(int vulkan) {
    if (!g_la_first) la_stop();                            /* U3: the first present: the loading animation stops before it (loading_anim.c) */
    if (!vulkan || old_pacing()) return;
    pace_options();
    LONG64 now_n = g_vsync_n, iv = g_interval, prev = g_latch, at = now_n + 1;
    int on_time = iv && now_n < prev + iv && prev + iv - now_n <= 6;
    if (!iv) at = now_n;
    else if (at < prev + iv) at = prev + iv;
    g_latch = at;
    InterlockedExchange(&g_latch_pending, iv != 0);
    if (iv && !on_time) g_hold_late++;
    l1_plan(iv && !on_time && now_n > prev + iv);      /* L1 (a frame queued after the tick it was due at = late) */
    /* (Arena) a rollback match is paced by rb_rollback.c's own 60 Hz clock: held for this file's tick as well, the two clocks
     * beat (a frame finished just past this tick waited a whole frame, the next one came right after it: 0.7 ms apart, one
     * picture never on screen, for minutes while the phases stayed close). There the frame goes out as soon as it is ready. */
    int paced; { int r1_rb_paced(void); static int ph = -1, st = -1; if (st < 0) { const char *e = getenv("SSBU_SYSTRIM"); st = !(e && e[0] == '0'); } if (ph < 0 || !st) ph = getenv("SSBU_PACE_HOLD") != NULL; paced = r1_rb_paced() && !ph; }      /* (round 9, SSBU_SYSTRIM=0 off: the variable read once, not each frame) */
    LONG64 tgt = on_time && g_hold_on && !g_lockstep && !paced ? at : 0;
    if (paced && !g_lockstep) {                            /* (0.2.38) the rollback match's 1-frame present queue (rb_rollback.c r1_rb_present_target) */
        /* the picture is due (1 + q) frames after its tick's place on the MATCH clock (1 ms early): the tick of ours at or after that.
         * (Counted from the match clock, not from our ticks: the time sync stretches the match clock and the two drift apart.) */
        int r1_rb_present_queue(double *sched_ms); double sch = 0; int q = r1_rb_present_queue(&sch);
        if (q) {          /* a TIME target (TQ_FLAG | QPC): the present-queue thread hands the picture to the window then, not at one of our ticks */
            LARGE_INTEGER nq; QueryPerformanceCounter(&nq);
            LONG64 due = (LONG64)((sch + (1 + q) * (1000.0 / 60.0) - 1.0) * (double)g_freq.QuadPart / 1000.0);
            if (due > nq.QuadPart) { tgt = TQ_FLAG | due; g_hold_q++; } else g_hold_q_late++;
        }
    }
    InterlockedExchange64(&g_hold_target, tgt);
    InterlockedExchange(&g_planned, 1);
}
/* Render thread, at the place of vkQueuePresentKHR. Returns 1 when the finished frame is to be KEPT for the tick decided
 * above: the render thread then does not call vkQueuePresentKHR and does not wait either (it goes on serving the game's
 * other threads); the vsync thread posts the job that presents it at the tick (nvn_front_post_present_flush).
 * First form of this session (runs s14pB / s14pC): the render thread SLEPT here until the tick, with the game's thread
 * standing inside its present call: measured WORSE than before (2.2-4.8 % of the fight frames on screen for 3-4 refreshes
 * against 1.8 %, CPU time of every game thread up by 40 %): the game was held where it does not expect to wait.
 * Now the game's thread returns from its present at once and waits where it always did (the window texture's sync). */
static volatile LONG64 g_defer_target;                 /* a finished frame is kept on the render thread for this tick */
void nvn_front_post_present_flush(void);               /* nvn_gl.c: the kept present, as a job of the render thread */
/* (0.2.38) up to 2 kept frames, oldest first: the rollback present queue keeps a frame while the next one is already finished
 * (r1_rb_present_queue); elsewhere one at most, as before. g_defer_target is the oldest one's tick (the vsync thread reads it). */
static SRWLOCK g_dq_lock = SRWLOCK_INIT; static LONG64 g_dq[2]; static int g_dqn;
int display_present_depth(void) { int r1_rb_present_queue(double *sched_ms); return r1_rb_present_queue(NULL) > 0 ? 2 : 1; }
int display_present_defer(void) {
    { static DWORD tid; if (tid != GetCurrentThreadId()) { tid = GetCurrentThreadId(); display_perf_thread(); } }      /* the render thread: performance cores */
    LONG64 tgt = InterlockedExchange64(&g_hold_target, 0);
    l1_ready(tgt & TQ_FLAG ? 0 : tgt);
    if (!tgt || tgt_due(tgt)) return 0;
    if ((tgt & TQ_FLAG) && !g_tq_ev) { g_tq_ev = CreateEventA(NULL, FALSE, FALSE, NULL); HANDLE th = CreateThread(NULL, 0, tq_thread, NULL, 0, NULL); if (th) CloseHandle(th); }
    AcquireSRWLockExclusive(&g_dq_lock);
    if (g_dqn >= 2) { ReleaseSRWLockExclusive(&g_dq_lock); return 0; }      /* (the caller made room first: not reached) */
    g_dq[g_dqn++] = tgt;
    InterlockedExchange64(&g_defer_target, g_dq[0]);
    ReleaseSRWLockExclusive(&g_dq_lock);
    if (g_tq_ev) SetEvent(g_tq_ev);
    g_hold_n++;
    return 1;
}
/* Render thread, after it has stored the kept present: 1 = the tick came meanwhile, present now. (The vsync thread looks
 * at g_defer_target AFTER it has published the tick, this looks at the tick AFTER the target is set: one of the two sees it.) */
int display_present_due(void) { return tgt_due(g_defer_target); }
void display_present_flushed(void) {                   /* the oldest kept frame went to the window */
    AcquireSRWLockExclusive(&g_dq_lock);
    if (g_dqn > 0) { g_dq[0] = g_dq[1]; g_dqn--; }
    InterlockedExchange64(&g_defer_target, g_dqn ? g_dq[0] : 0);
    ReleaseSRWLockExclusive(&g_dq_lock);
    if (g_tq_ev) SetEvent(g_tq_ev);
}
/* Render thread, right after vkQueuePresentKHR returned: what the screen gets (see the comment at the top). */
static void pace_stat_line(FILE *out, const char *what, int i, int since) {
    LONG64 n = g_ps[i].n - (since ? g_ps_last[i].n : 0), h[PS_HIST];
    double sum = g_ps[i].sum - (since ? g_ps_last[i].sum : 0), sum2 = g_ps[i].sum2 - (since ? g_ps_last[i].sum2 : 0);
    if (n < 2) return;
    for (int k = 0; k < PS_HIST; k++) h[k] = g_ps[i].hist[k] - (since ? g_ps_last[i].hist[k] : 0);
    double mean = sum / (double)n, var = sum2 / (double)n - mean * mean, per = g_vb_period * 1000.0 / (double)g_freq.QuadPart;
    LONG64 mode = 0;
    for (int k = 1; k < PS_HIST; k++) if (h[k] > h[mode]) mode = k;
    fprintf(out, "display-timing: %s: %lld frames; on screen for 0 / 1 / 2 / 3 / 4 / 5+ refreshes (%.2f ms each): %lld / %lld / %lld / %lld / %lld / %lld = %.2f %% of the frames NOT on screen for the usual %lld; time between presents: mean %.3f ms, standard deviation %.3f ms%s",
            what, (long long)n, per, (long long)h[0], (long long)h[1], (long long)h[2], (long long)h[3], (long long)h[4], (long long)h[5], 100.0 * (double)(n - h[mode]) / (double)n, (long long)mode, mean, var > 0 ? sqrt(var) : 0.0, since ? "" : "");
    if (!since) fprintf(out, ", shortest %.2f, longest %.2f ms", g_ps[i].mn, g_ps[i].mx);
    fputc(10, out);
}
void display_present_done(int fight) {
    static int stat = -1;
    LARGE_INTEGER now;
    if (g_vb_state != 2 || g_lockstep) return;
    if (stat < 0) stat = getenv("SSBU_PACESTAT") && atoi(getenv("SSBU_PACESTAT"));
    QueryPerformanceCounter(&now);
    AcquireSRWLockShared(&g_vb_lock);
    LONG64 vc = g_vb_count, vq = g_vb_qpc;
    double period = g_vb_period;
    ReleaseSRWLockShared(&g_vb_lock);
    double since = (double)(now.QuadPart - vq) / period;          /* refreshes since the last vblank seen (more than 1: the vblank thread is behind) */
    LONG64 whole = since > 0 ? (LONG64)since : 0, shown = vc + whole + 1;      /* the vblank after this present */
    int ph = (int)((since - (double)whole) * 10.0);
    g_ps_phase[ph < 0 ? 0 : ph > 9 ? 9 : ph]++;
    if (g_ps_prev_qpc) {
        LONG64 refs = shown - g_ps_prev_vb;                         /* the PREVIOUS frame was on screen from its vblank to this one's */
        double ms = (double)(now.QuadPart - g_ps_prev_qpc) * 1000.0 / (double)g_freq.QuadPart;
        {   /* Round 16 (P3 section 15), SSBU_LATELOG=1 (test): one line per fight frame that was not on screen for exactly
             * 2 refreshes, with the presented-frame number the hitch lines use ("hitch: frame N"), so that every late frame
             * can be given its cause. Frames 100 ms or more apart are NOT in the display-timing counts (the test above):
             * they are printed here as well, marked. */
            static int ll = -1;
            static LONG64 n_long;
            if (ll < 0) ll = getenv("SSBU_LATELOG") && atoi(getenv("SSBU_LATELOG"));
            if (fight && ms >= 100.0) n_long++;
            if (ll && fight && (refs != 2 || ms >= 100.0))
                printf("display-late: the frame shown before presented frame %lld was on screen for %lld refreshes; %.1f ms between the two presents%s\n", (long long)g_prof15_frame, (long long)refs, ms,
                       ms >= 100.0 ? " (100 ms or more: NOT counted in the display-timing lines)" : "");
        }
        if (ms < 100.0) for (int i = 0; i <= (fight ? 1 : 0); i++) {
            g_ps[i].n++; g_ps[i].hist[refs < 0 ? 0 : refs >= PS_HIST ? PS_HIST - 1 : refs]++; g_ps[i].sum += ms; g_ps[i].sum2 += ms * ms;
            if (g_ps[i].n == 1 || ms < g_ps[i].mn) g_ps[i].mn = ms;
            if (ms > g_ps[i].mx) g_ps[i].mx = ms;
        }
    }
    g_ps_prev_vb = shown; g_ps_prev_qpc = now.QuadPart;
    l1_done(fight, vq + (LONG64)((double)(whole + 1) * period));      /* L1: the vblank after this present */
    if (stat && g_ps[0].n && g_ps[0].n % 600 == 0 && g_ps[0].n != g_ps_last[0].n) {
        pace_stat_line(stdout, "last 600 frames", 0, 1);
        if (g_ps[1].n - g_ps_last[1].n > 300) pace_stat_line(stdout, "fight frames among them", 1, 1);
        memcpy(g_ps_last, g_ps, sizeof g_ps);
    }
}
/* New pacing, part 2: holds the caller until the refresh that shows the last queued frame. Returns 1 if it waited. */
int display_wait_refresh(void) {
    if (old_pacing() || !InterlockedExchange(&g_latch_pending, 0)) return 0;
    if (g_vsync_n >= g_latch) return 0;
    if (g_lockstep) {                                              /* SSBU_SPEED: see the comment at g_speed */
        static LONG64 due;                                         /* wall-clock time of the next refresh (QPC ticks) */
        LARGE_INTEGER a, now;
        QueryPerformanceCounter(&a);
        while (g_vsync_n < g_latch) {
            if (g_speed > 0) {
                LONGLONG step = (LONGLONG)((double)g_freq.QuadPart / (60.0 * g_speed));
                if (!due) due = a.QuadPart;
                due += step;
                QueryPerformanceCounter(&now);
                if (now.QuadPart - due > 4 * step) due = now.QuadPart;      /* far behind (a load): do not run to catch up */
                while (now.QuadPart < due) {
                    LONGLONG left = due - now.QuadPart;
                    if (left * 1000 > 2 * g_freq.QuadPart) Sleep(1); else YieldProcessor();
                    QueryPerformanceCounter(&now);
                }
            }
            uint64_t ca = g_wnd_count_addr, c0 = ca ? rd64(ca) : 0;
            AcquireSRWLockExclusive(&g_vsync_lock);
            g_vsync_n++;
            ReleaseSRWLockExclusive(&g_vsync_lock);
            if (g_vsync_event) { os_signal_event(g_vsync_event); InterlockedIncrement64(&g_vsync_signals); }
            if (ca) {                                              /* wait until the game's VSync Count Thread has counted it */
                LARGE_INTEGER t0, t1;
                QueryPerformanceCounter(&t0);
                while (rd64(ca) == c0) {
                    QueryPerformanceCounter(&t1);
                    if ((t1.QuadPart - t0.QuadPart) * 1000 > 100 * g_freq.QuadPart) { printf("display: speed mode: the game did not count a refresh within 100 ms%c", 10); break; }
                    Sleep(0);
                }
            }
        }
        return 1;
    }
    LARGE_INTEGER a, b;
    QueryPerformanceCounter(&a);
    hitch_pacing(1);
    /* Track V session 13 (the owner's microstutter at a steady 60 fps): the game steps its logic by the refreshes its own
     * VSync Count Thread has COUNTED when the window texture is acquired right after this wait (steps = max(count - last, 1),
     * main 0x710386fc30). That thread is woken by the same signal as this wait, so the main thread could read the count
     * before the refresh was counted: 0 this frame, 2 the next = one frame with a doubled step at a perfect 60 fps
     * (R0_determinism.md measured 104 / 559 / 20 polls with 0 / 1 / 2 steps at normal speed). Here: after the refresh, wait
     * (at most 3 ms, yielding) until the count has advanced by the refreshes that passed during this wait.
     * OFF by default (SSBU_PACE_COUNTWAIT=1 turns it on): measured in two quiet runs of three fights each (tp0 / tp1) it
     * did not change the frames over 18 ms and the doubled steps were 17 against 10 in 14,000 frames: not shown to matter. */
    static int cw = -1;
    if (cw < 0) cw = getenv("SSBU_PACE_COUNTWAIT") && atoi(getenv("SSBU_PACE_COUNTWAIT"));
    uint64_t ca = cw ? g_wnd_count_addr : 0, c0 = ca ? rd64(ca) : 0;
    LONG64 n0;
    AcquireSRWLockExclusive(&g_vsync_lock);
    n0 = g_vsync_n;
    while (g_vsync_n < g_latch) SleepConditionVariableSRW(&g_vsync_cv, &g_vsync_lock, 100, 0);
    n0 = g_vsync_n - n0;
    ReleaseSRWLockExclusive(&g_vsync_lock);
    if (ca && n0 > 0) {
        LARGE_INTEGER t0, t1;
        static LONG64 waited, timed_out;
        QueryPerformanceCounter(&t0);
        while (rd64(ca) - c0 < (uint64_t)n0) {
            QueryPerformanceCounter(&t1);
            if ((t1.QuadPart - t0.QuadPart) * 1000 > 3 * g_freq.QuadPart) { if (timed_out++ < 5) printf("display: the game had not counted the refresh 3 ms after it (count wait)%c", 10); break; }
            Sleep(0);
            waited++;
        }
    }
    lat_release();                                         /* L1: latency = low / lowest; the release time */
    hitch_pacing(0);
    QueryPerformanceCounter(&b);
    nvn_pf_pace(b.QuadPart - a.QuadPart);
    return 1;
}
/* Before a present: a frame queued earlier that nobody waited for (a caller that does not wait on the window sync). */
void display_before_present(void) {
    static int said;
    if (!g_la_first) la_stop();
    if (old_pacing() || !g_latch_pending) return;
    if (!said) { said = 1; printf("display: a present without a wait on the window texture's sync: held at the next present instead%c", 10); }
    display_wait_refresh();
}
void display_pace(void) {
    static LARGE_INTEGER next, second_start;
    static LONG64 second_frames;
    LARGE_INTEGER now;
    if (!g_la_first) la_stop();                            /* (a present that came by neither call above) */
    if (!old_pacing()) { frame_queued(); return; }
    QueryPerformanceCounter(&now);
    if (!next.QuadPart) { next = now; second_start = now; }
    LONG64 n = InterlockedIncrement64(&g_frames);
    go_trace_present(n, now);
    second_frames++;
    clock_stat(n, now);
    pb_present(now);
    next.QuadPart += g_freq.QuadPart * g_interval / 60;
    /* P3: wait until `next` exactly. Sleep(ms) cut the wait to whole milliseconds and, at the default 15.6 ms timer period,
     * could overshoot by a frame; a frame that came late was then followed by frames shown early (up to 100 ms of debt).
     * Now: a high-resolution waitable timer up to 0.5 ms before the deadline, then a spin; a late frame may be made up for
     * by at most one refresh interval, as a display that missed a refresh shows the next frame at the next one. */
    LONGLONG left = next.QuadPart - now.QuadPart, frame_ticks = g_freq.QuadPart * (g_interval ? g_interval : 1) / 60;
    if (!g_interval) next = now;
    else if (left > 0) {
        static HANDLE timer;
        LARGE_INTEGER after, due;
        hitch_pacing(1);
        if (!timer) timer = CreateWaitableTimerExW(NULL, NULL, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
        due.QuadPart = -((left - g_freq.QuadPart / 2000) * 10000000 / g_freq.QuadPart);          /* relative, 100 ns units */
        if (due.QuadPart < 0) { if (timer && SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) WaitForSingleObject(timer, 100); else Sleep((DWORD)(left * 1000 / g_freq.QuadPart)); }
        for (QueryPerformanceCounter(&after); after.QuadPart < next.QuadPart; QueryPerformanceCounter(&after)) YieldProcessor();
        hitch_pacing(0);
        nvn_pf_pace(after.QuadPart - now.QuadPart);
    } else if (-left > frame_ticks) next.QuadPart = now.QuadPart - frame_ticks;
    if ((now.QuadPart - second_start.QuadPart) >= g_freq.QuadPart) {
        char title[160];
        if (gfx_options()->overlay && second_frames) printf("frame-time: %.2f ms per frame over the last second (%lld frames)\n", (double)(now.QuadPart - second_start.QuadPart) * 1000.0 / (double)g_freq.QuadPart / (double)second_frames, (long long)second_frames);
        if (gfx_options()->overlay && second_frames) snprintf(title, sizeof title, "%s - frame %lld - %lld fps - %.2f ms per frame", g_title, (long long)n, (long long)second_frames, (double)(now.QuadPart - second_start.QuadPart) * 1000.0 / (double)g_freq.QuadPart / (double)second_frames);
        else
        snprintf(title, sizeof title, "%s - frame %lld - %lld fps", g_title, (long long)n, (long long)second_frames);
        SetWindowTextA(g_hwnd, title_stats() ? title : g_title);
        second_frames = 0;
        second_start = now;
    }
}

void display_report(FILE *out) {
    fprintf(out, "\ndisplay: %lld frames presented\n", (long long)g_frames);
    fprintf(out, "display: %s; %lld vsync signals, %lld refreshes slept through by the vsync thread\n", old_pacing() ? "old pacing (SSBU_OLD_PACING=1: two clocks)" : "one refresh clock", (long long)g_vsync_signals, (long long)g_vsync_late);
    if (g_pc_n > 0) fprintf(out, "display: the game's thread was on an EFFICIENCY core at %lld of %lld presents (%s)\n", (long long)g_pc_frames_slow, (long long)g_pc_frames, g_pc_on ? "performance cores asked for" : "SSBU_PCORES=0: left to the system");
    if (g_vb_state == 2) {
        fprintf(out, "display: refresh %.3f Hz measured; %s; presents held for their tick %lld, late frames presented at once %lld\n", (double)g_freq.QuadPart / g_vb_period,
                g_lock_k ? "DISPLAY LOCK (the tick is the display's vblank)" : "our own 60.000 Hz clock", (long long)g_hold_n, (long long)g_hold_late);
        pace_stat_line(out, "all frames", 0, 0);
        pace_stat_line(out, "fight frames", 1, 0);
        fprintf(out, "display-timing: presents by tenth of a refresh after the vblank before them: %lld %lld %lld %lld %lld %lld %lld %lld %lld %lld\n", (long long)g_ps_phase[0], (long long)g_ps_phase[1], (long long)g_ps_phase[2], (long long)g_ps_phase[3],
                (long long)g_ps_phase[4], (long long)g_ps_phase[5], (long long)g_ps_phase[6], (long long)g_ps_phase[7], (long long)g_ps_phase[8], (long long)g_ps_phase[9]);
    }
    l1_report(out);
    lat_trace_report(out);
    nvn_gl_report(out);
}

/* ---- nn::vi: one display, one layer; the native window is an opaque token for NVN */
static uint8_t g_display_token[16], g_layer_token[16], g_native_window_token[16];
static void vi_OpenDefaultDisplay(Ctx *c) { wr64(A0, (uint64_t)(uintptr_t)g_display_token); RET(0); }
static void vi_CreateLayer(Ctx *c) { wr64(A0, (uint64_t)(uintptr_t)g_layer_token); RET(0); }
static void vi_GetNativeWindow(Ctx *c) { wr64(A0, (uint64_t)(uintptr_t)g_native_window_token); RET(0); }
static void vi_GetDisplayVsyncEvent(Ctx *c) {         /* (SystemEventType *out, Display *) */
    os_init_event(A0, 1);
    g_vsync_event = A0;
    RET(0);
}
static void nothing(Ctx *c) { (void)c; }

static const ImportDef vi_imports[] = {
    {"_ZN2nn2vi10InitializeEv", nothing}, {"_ZN2nn2vi8FinalizeEv", nothing},
    {"_ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE", vi_OpenDefaultDisplay}, {"_ZN2nn2vi12CloseDisplayEPNS0_7DisplayE", nothing},
    {"_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE", vi_CreateLayer}, {"_ZN2nn2vi12DestroyLayerEPNS0_5LayerE", nothing},
    {"_ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE", vi_GetNativeWindow},
    {"_ZN2nn2vi20GetDisplayVsyncEventEPNS_2os15SystemEventTypeEPNS0_7DisplayE", vi_GetDisplayVsyncEvent},
};

void register_display_imports(void) {
    register_imports(vi_imports, (int)(sizeof vi_imports / sizeof vi_imports[0]));
}

/* menu.cpp (F1 > Display): the measured refresh rate (0 = not measured) and the display lock's refreshes per game frame
 * (0 = our own 60 Hz clock: a panel that is not k x 60 Hz, where frames cannot all stay on screen equally long) */
void display_refresh_info(double *hz, int *lock_k) {
    *hz = g_vb_period > 0 && g_freq.QuadPart ? (double)g_freq.QuadPart / g_vb_period : 0;
    *lock_k = (int)g_lock_k;
}

/* nvn_vk_store.c / nvn_vk_m4.c: Windows loading_anim.c still reads the percent from this note; keep the note and never
 * write preparation or loading text into the window title on any system. */
void display_title_note(const char *note) {
    la_note(note);                                         /* U3: the line beside the loading animation (Windows) */
}

#include "perf_bench.c"                                /* (0.2.58) the player benchmark (SSBU_BENCH_OUT): nothing runs without it */
#include "lat_trace.c"                                 /* SSBU_LAT_TRACE (test only): the frame of each picture shown */
