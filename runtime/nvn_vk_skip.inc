/* nvn_vk_skip.inc (nvn_vk_m4.c): what each thread is giving the graphics driver to compile, and the list of what is not given
 * to it. From OpenSmash Ultimate (c1c37341, bd3d6d73: Kirby's flaming hammer on GeForce RTX 50 cards). NOT REPRODUCED HERE: no
 * such card; only the mechanism is tested (tests/vk_landing_test.py).
 *
 * A pipeline is named by its two stages (vk_pair_id: their variant hashes, the same at every start), a stage library or a
 * compute program by the stage's own hash. When the driver's compiler crashes, the one it was on is written to
 * <shader cache>/vulkan_skip_auto.txt; from the next start its draws are left out (an effect may not show) instead of the same
 * crash at the same moment. Which one: the crashed thread's own, else the only one being made; with several nothing is written.
 * A pipeline the driver never comes back from while the shaders are prepared or loaded is written there too (making_watch, nvn_vk_m4.c).
 * SSBU_VK_SKIP_PIPE=<name>[,...] leaves some out by hand; deleting the file tries them again; SSBU_VK_AUTO_SKIP=0: the file is
 * neither read nor written. Only pictures: nothing of the match is decided here. */
#ifdef _WIN32
HANDLE vk_landing_thread(SIZE_T stack, DWORD flags, LPTHREAD_START_ROUTINE fn, void *arg);      /* nvn_vk_landing.c */
void vk_landing_card(int nvidia);
void vk_landing_report(void (*line)(const char *text));
static HANDLE compile_thread(LPTHREAD_START_ROUTINE fn, void *arg) { vk_landing_card(V.props.vendorID == 0x10de); return vk_landing_thread(0, 0, fn, arg); }
#else
static HANDLE compile_thread(LPTHREAD_START_ROUTINE fn, void *arg) { return CreateThread(NULL, 0, fn, arg, 0, NULL); }
static void vk_landing_report(void (*line)(const char *text)) { (void)line; }
#endif

#define MAKING_SLOTS 128
static struct { volatile DWORD tid; volatile LONG busy; const char *what; uint64_t id, vs, fs, since; } g_making[MAKING_SLOTS];
static volatile LONG g_making_n, g_making_ended;     /* threads that have a slot; how many the driver has come back from */
static volatile LONG g_vkskip_n = -1;
static __declspec(thread) int t_making;            /* 1 + this thread's slot; 0 none yet */
static uint64_t vk_pair_id(uint64_t vs, uint64_t fs) { uint64_t p[2] = {vs, fs}; return vs ? fnv(0xcbf29ce484222325ULL, p, sizeof p) : 0; }      /* (0: a stage of our own, never listed) */
static void making_begin(const char *what, uint64_t id, uint64_t vs, uint64_t fs) {
    if (!t_making) {
        LONG i = InterlockedIncrement(&g_making_n) - 1;
        t_making = 1 + (i < MAKING_SLOTS ? (int)i : MAKING_SLOTS);
        if (i < MAKING_SLOTS) g_making[i].tid = GetCurrentThreadId();
    }
    int i = t_making - 1;
    if (i >= MAKING_SLOTS) return;
    g_making[i].what = what; g_making[i].id = id; g_making[i].vs = vs; g_making[i].fs = fs; g_making[i].since = GetTickCount64();
    InterlockedExchange(&g_making[i].busy, 1);
    {   /* TEST ONLY, SSBU_VK_TEST_HANG=<n>: the driver never comes back from the n-th one (while nothing is left out yet) */
        static int at = -1; static volatile LONG k;
        if (at < 0) { const char *e = getenv("SSBU_VK_TEST_HANG"); at = e ? atoi(e) : 0; }
        if (at > 0 && id && g_vkskip_n <= 0 && InterlockedIncrement(&k) == at) { printf("nvn_vk: TEST: %s %016llx never ends\n", what, (unsigned long long)id); fflush(stdout); Sleep(INFINITE); }
    }
}
static void making_end(void) { if (t_making && t_making <= MAKING_SLOTS) InterlockedExchange(&g_making[t_making - 1].busy, 0); InterlockedIncrement(&g_making_ended); }

static uint64_t g_vkskip[64];
static volatile LONG g_vkskip_said;
static char g_vkskip_path[300];                    /* "": SSBU_VK_AUTO_SKIP=0 */
static void vkskip_read(void) {                    /* once, by whichever thread asks first */
    static SRWLOCK lock = SRWLOCK_INIT;
    AcquireSRWLockExclusive(&lock);
    if (g_vkskip_n < 0) {
        int n = 0, took = 0;
        char *end;
        for (const char *p = getenv("SSBU_VK_SKIP_PIPE"); p && *p && n < 64; p = end) {
            while (*p == ',' || *p == ' ' || *p == ';') p++;
            uint64_t v = strtoull(p, &end, 16);
            if (end == p) break;
            if (v) g_vkskip[n++] = v;
        }
        if (n) printf("nvn_vk: SSBU_VK_SKIP_PIPE: %d pipelines or stages are not given to the driver (draws that need them are left out)\n", n);
        const char *a = getenv("SSBU_VK_AUTO_SKIP");
        if (!(a && a[0] == '0')) {
            char path[300], ln[64];
            snprintf(path, sizeof path, "%s/vulkan_skip_auto.txt", vkc_dir());
            FILE *f = fopen(path, "r");
            while (f && n < 64 && fgets(ln, sizeof ln, f)) { uint64_t v = strtoull(ln, NULL, 16); if (v) { g_vkskip[n++] = v; took++; } }
            if (f) fclose(f);
            if (took) printf("nvn_vk: %d pipelines the graphics driver crashed on before are left out (draws that need them are skipped; delete %s to try them again, SSBU_VK_AUTO_SKIP=0 ignores it)\n", took, path);
            snprintf(g_vkskip_path, sizeof g_vkskip_path, "%s", path);
        }
        InterlockedExchange(&g_vkskip_n, n);
    }
    ReleaseSRWLockExclusive(&lock);
}
static int vkskip_has(uint64_t id) { for (int i = 0; id && i < g_vkskip_n; i++) if (g_vkskip[i] == id) return 1; return 0; }
/* making_watch: this one is left out from now on, and at every start (one thread writes; the readers see the count last). 1 = done */
static int vkskip_add(uint64_t id) {
    if (g_vkskip_n < 0) vkskip_read();
    LONG n = g_vkskip_n;
    if (!id || !g_vkskip_path[0] || n >= 64 || vkskip_has(id)) return 0;
    FILE *f = fopen(g_vkskip_path, "ab");
    if (!f) return 0;
    fprintf(f, "%016llx\r\n", (unsigned long long)id);
    if (fclose(f)) return 0;
    g_vkskip[n] = id;
    InterlockedExchange(&g_vkskip_n, n + 1);
    return 1;
}
/* a pair (fs 0: depth only) or a single stage: is it, or one of its stages, on the list? Nothing listed: two compares */
static int vk_left_out(uint64_t vs, uint64_t fs, int pair) {
    if (g_vkskip_n < 0) vkskip_read();
    if (!g_vkskip_n || !(vkskip_has(vs) || vkskip_has(fs) || (pair && vkskip_has(vk_pair_id(vs, fs))))) return 0;
    if (InterlockedIncrement(&g_vkskip_said) <= 10) printf("nvn_vk: left out (vulkan_skip_auto.txt / SSBU_VK_SKIP_PIPE): vertex or compute stage %016llx, fragment stage %016llx\n", (unsigned long long)vs, (unsigned long long)fs);
    return 1;
}

#ifdef _WIN32                                      /* (hostrt.c calls it on Windows only) */
/* hostrt.c, first thing in a crash, on the crashed thread: Win32 file calls and snprintf only (the thread may hold the C library's locks) */
void nvn_vk_crash_note(const char *module) {
    static const char *const compilers[] = {"nvgpucomp64.dll", "nvoglv64.dll", "amdvlk64.dll", "amdxc64.dll", "igvk64.dll", "igc64.dll"};
    int match = 0, busy = 0;
    for (unsigned i = 0; module && i < sizeof compilers / sizeof *compilers; i++) match |= !_stricmp(module, compilers[i]);
    if (!match || !g_vkskip_path[0]) return;
    uint64_t id = 0;
    LONG n = g_making_n < MAKING_SLOTS ? g_making_n : MAKING_SLOTS;
    if (t_making && t_making <= MAKING_SLOTS && g_making[t_making - 1].busy) id = g_making[t_making - 1].id;
    else {
        for (LONG i = 0; i < n; i++) if (g_making[i].busy) { busy++; id = g_making[i].id; }
        if (busy != 1) id = 0;
    }
    if (!id || vkskip_has(id)) return;
    char text[40];
    int len = snprintf(text, sizeof text, "%016llx\r\n", (unsigned long long)id);
    HANDLE f = CreateFileA(g_vkskip_path, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD put;
    WriteFile(f, text, (DWORD)len, &put, NULL);
    CloseHandle(f);
}
#endif
void nvn_vk_report_compiles(void (*line)(const char *text)) {      /* crash report: what the driver was compiling, and the landings */
    char text[300];
    int busy = 0;
    LONG n = g_making_n < MAKING_SLOTS ? g_making_n : MAKING_SLOTS;
    for (LONG i = 0; i < n; i++) {
        if (!g_making[i].busy) continue;
        if (!busy++) line("pipelines the graphics driver was making at the time (SSBU_VK_SKIP_PIPE=<name> leaves one out):\n");
        snprintf(text, sizeof text, "  thread %lu: %s %016llx (vertex or compute stage %016llx, fragment stage %016llx), for %.1f s\n", (unsigned long)g_making[i].tid, g_making[i].what ? g_making[i].what : "?",
                 (unsigned long long)g_making[i].id, (unsigned long long)g_making[i].vs, (unsigned long long)g_making[i].fs, (double)(GetTickCount64() - g_making[i].since) / 1000.0);
        line(text);
    }
    vk_landing_report(line);
}
