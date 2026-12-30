/* Track V, session 4 (M4, design section 5): stages, pipelines and the worker threads that make them AHEAD of the draw.
 * Included by nvn_vk_draw.c (not a build unit of its own); replaces that file's "stages" and "pipelines" sections and its
 * start-up workers of session 3.
 *
 *   - nvnProgramSetShaders (guest thread) -> nvn_vk_program_set: a copy of the program's machine code goes to the worker
 *     queue at once. A worker translates each stage (mx_translate -> glslang -> module, or the record on disk), then makes
 *     pipelines for the pair: the keys of ..\cache\vk\pipes.bin were all made at start; for a pair with no recorded key the
 *     keys are PREDICTED = the pair x the pass signatures most used so far (at most 3), triangles.
 *   - a draw looks up; when its stage or pipeline is being made by a worker it WAITS for it, when nobody makes it it makes
 *     it itself. Either way the render thread stands still at that draw: the present is late, no draw is dropped or
 *     reordered. Every such hold is counted (g_hold_*; "holds so far" in the nvn_vk_perf line).
 *   - with VK_EXT_extended_dynamic_state3 blend enable / equation / write mask, polygon mode, alpha to coverage, depth
 *     clamp and the sample mask are dynamic state, so the key is (stages, topology class, pass formats, samples, logic op,
 *     sample shading): few keys per pair, which is what makes the prediction possible.
 * One lock (g_sh_lock) guards the stage table, the pipeline table, the signature / pair tables and the job queue. */
typedef struct { uint8_t unit, dim, shadow; uint16_t binding; } VSmp;
typedef struct VStage {
    uint64_t h, hb;                                /* h: this variant (code, constants, canonical key, forced outputs); hb: code and constants only */
    int stage, code_len, ok; volatile LONG state, cp_state;      /* state: 1 being made, 2 made (ok says how it went); cp_state: compute pipeline 0 none, 1 being made, 2 made */
    uint32_t key[4], fo, in_attr, out_attr, id, cbufs, ssbos, ssbo_w, images, dep, tex_units; int uses_alpha, nsmp, cp_recorded, from_rec, fragonly, temp, sw_named;      /* fragonly (session 9): handed over by a program without a vertex stage */
    VkPipeline cp; VkPipelineLayout cl; VkDescriptorSetLayout cdl[2];      /* compute stage: its pipeline */
    uint32_t local[3];
    VSmp smp[64];
    VkShaderModule mod; struct VStage *next, *next_h;
    VkPipeline lib, lib2; volatile LONG lib_state, lib2_state;      /* session 9 (SSBU_VK_GPL=2): the stage's pipeline library; lib2: a vertex stage with the empty fragment shader state */
    uint64_t hp;                                   /* (amd-shader-prep) the code's hash before the version / resolution-scale parts (ssrc_hpre): what the seed list names; 0 = not known (a stage from a record without its code) */
    uint64_t spv; LONG mod_use;                    /* (round 20) SSBU_VK_MOD_DROP: the SPIR-V the module was made from (0 = not known: never dropped); builds using mod now (g_mod_lock) */
#ifdef __APPLE__
    uint32_t cext[18];                             /* bytes of constant buffer n its text reads at fixed places (spv_ext) */
    VkShaderModule slim; SRWLOCK slim_lk; int slim_done;      /* stage_mod: the module of the tidied text */
#endif
} VStage;
/* MX_VK_VERSION, part of every hash: change it when mx_translate's Vulkan text or these records change. (amd-fixes) 7 = the
 * text with exact float -> half conversions (MxIn.f16exact); 6 = the text of 0.2.62 (packHalf2x16), kept for
 * SSBU_VK_F16EXACT=0, whose caches are then those of 0.2.62. vk_f16_decide sets it before any stage is hashed. */
#define MX_VK_VERSION_EXACT 7u
#define MX_VK_VERSION_PACK 6u
#define MX_VK_VERSION_EXACT_NAN 8u                 /* (amd-dark-frame) 7 + MxIn.nanexact */
#define MX_VK_VERSION_PACK_NAN 9u                  /* 6 + MxIn.nanexact */
static uint32_t g_mx_vk_version = MX_VK_VERSION_EXACT;
#define MX_VK_VERSION g_mx_vk_version
/* SSBU_VK_F16EXACT: 1 = mx_f2h on every GPU (the default, VK_F16EXACT_DEFAULT), 0 = packHalf2x16 as before, 2 = mx_f2h on
 * every GPU but NVIDIA (and with SSBU_VK_AMD_SAFE=2, the AMD test path on NVIDIA). */
#ifndef VK_F16EXACT_DEFAULT
#define VK_F16EXACT_DEFAULT 1
#endif
static int g_vk_f16x = 1;
/* (amd-dark-frame) SSBU_VK_NANEXACT: Maxwell's NaN rules written out in the shaders (MxIn.nanexact: FMNMX returns the
 * operand that is not NaN, .SAT of NaN is 0, .FMZ kept with .SAT, NaN tests by the bits). 2 = the default: on every GPU
 * but NVIDIA (whose min / max / clamp already behave so: its text and caches stay those of 0.2.70); 1 = every GPU; 0 = off.
 * A game log of an RX 6750 XT (0.2.70) showed the whole picture going dark over a fight and staying black, the game's
 * exposure fed by a NaN that GLSL's min / max / clamp leave undefined. The offline preparation (vendor 0) keeps it off
 * unless SSBU_VK_NANEXACT=1: its records are the NVIDIA ones; an AMD run translates its own (whole pipelines). */
#ifndef VK_NANEXACT_DEFAULT
#define VK_NANEXACT_DEFAULT 2
#endif
static int g_vk_nanx = 0;
static void vk_f16_decide(unsigned vendor) {
    const char *e = getenv("SSBU_VK_F16EXACT");
    int m = e && e[0] ? atoi(e) : VK_F16EXACT_DEFAULT;
    g_vk_f16x = m == 2 ? (vendor != 0x10de || vk_amd_forced()) : m != 0;
    {   const char *n = getenv("SSBU_VK_NANEXACT");
        int nm = n && n[0] ? atoi(n) : VK_NANEXACT_DEFAULT;
        g_vk_nanx = nm == 1 || (nm == 2 && ((vendor && vendor != 0x10de) || vk_amd_forced()));
        printf("nvn_vk: NaN rules of the Switch's GPU in the shaders (FMNMX, .SAT, .FMZ): %s (SSBU_VK_NANEXACT=%d%s; 2 = every GPU but NVIDIA, 1 = all, 0 = off)\n",
               g_vk_nanx ? "ON" : "off", nm, n && n[0] ? "" : " default");
    }
    g_mx_vk_version = g_vk_f16x ? (g_vk_nanx ? MX_VK_VERSION_EXACT_NAN : MX_VK_VERSION_EXACT) : (g_vk_nanx ? MX_VK_VERSION_PACK_NAN : MX_VK_VERSION_PACK);
#ifdef _WIN32
    /* Only where it was tried or is the text of before in another shape: AMD both (RX 6800 XT); NVIDIA (0: --prepare-shaders, whose records are
     * NVIDIA's) the loop-free form, as Linux's NVIDIA has it, and the selects where the exact half conversion is on, as it is by default;
     * Intel and any other card neither: their text and their caches stay as they were. */
    g_mx_form = vendor == 0x1002 || vk_amd_forced() ? 3 : vendor == 0x10de || !vendor ? (g_vk_f16x ? 3 : 1) : 0;
    printf("nvn_vk: shaders without the loop: %s; helpers without branches: %s (card %04x; SSBU_MX_FLAT, SSBU_MX_SELECT)\n", mx_flat() ? "on" : "off", mx_select() ? "on" : "off", vendor);
    if (mx_flat()) g_mx_vk_version += 0x200;       /* the text without the loop: never beside records of the other form (two programs that draw one mesh must round alike) */
    if (mx_select()) g_mx_vk_version += 0x800;     /* (0x400: macOS) */
#endif
#ifdef __APPLE__
    g_mx_vk_version += 0x400;                      /* the macOS text: buffer reads and writes at a computed place are checked against the buffer's length */
#endif
    printf("nvn_vk: float -> half conversions in the shaders: %s (SSBU_VK_F16EXACT=%d%s; shader version %u)\n", g_vk_f16x ? "exact, as the Switch's GPU (mx_f2h)" : "the driver's packHalf2x16, as in 0.2.62",
           m, e && e[0] ? "" : " default", (unsigned)g_mx_vk_version);
}
typedef struct { uint32_t magic; int32_t stage, code_len; uint32_t key[4], fo; uint64_t spv, hb; uint32_t cbufs, ssbos, ssbo_w, images, dep, tex_units, in_attr, out_attr; int32_t uses_alpha, nsmp; VSmp smp[64]; } StageRec;
typedef struct { uint32_t magic, key[4], fo, dep, tex; uint64_t vh; } VarRec;      /* ..\cache\vk\stage\<stage>_<hb>.var: the variants of one code */
#define STAGEREC_MAGIC (0x52545356u + MX_VK_VERSION)
typedef struct { int stage, code_len, serial; const uint8_t *code, *cdata; uint32_t cdata_size, local[3], smem, lmem; } SSrc;
#ifdef __APPLE__      /* the pipeline list at work: "THE MAC'S LIST" below */
struct VStage;
static void sw_handed(const struct VStage *v);
static int sw_job_named(const SSrc *src, const int *has);
static int sw_first(int who, const SSrc *src);
static int sw_on(void), sw_min(void);
static volatile LONG g_sw_load; static LONG64 g_sw_free; static int g_sw_cap;
#endif
static CRITICAL_SECTION g_sh_lock;
static CONDITION_VARIABLE g_sh_cv, g_jq_cv;        /* g_sh_cv: something was finished; g_jq_cv: a job was queued */
/* ---- Session 12: the freeze watchdog's wait registry (nvn_vk_wd.c writes the report). Every wait of ours that has no
 * time-out, and the long ones, are entered here with the function and line that waits; the report names them. */
typedef struct { volatile LONG tid; const char *fn; int line; LONG64 since; } WdWait;
static WdWait g_wd_wait[64];
static volatile LONG64 g_wd_beat;                  /* QueryPerformanceCounter of the last present (normal or progress bar) */
static volatile LONG g_wd_where;                   /* the render thread's place in a present (1 barrier, 2 acquire, 4 present) */
static volatile LONG g_pcsave_want;                /* see pcache_save_at */
static void pcache_save_at(int where, int marker);
static volatile LONG64 g_wd_try;                 /* present attempts (one that failed or was skipped counts here, not in g_wd_beat) */
static int wd_enter(const char *fn, int line) {
    LARGE_INTEGER t; QueryPerformanceCounter(&t);
    LONG me = (LONG)GetCurrentThreadId();
    for (int i = 0; i < 64; i++) if (!g_wd_wait[i].tid && InterlockedCompareExchange(&g_wd_wait[i].tid, me, 0) == 0) { g_wd_wait[i].fn = fn; g_wd_wait[i].line = line; g_wd_wait[i].since = t.QuadPart; return i; }
    return -1;
}
static void wd_leave(int i) { if (i >= 0) g_wd_wait[i].tid = 0; }
#define WD_SLEEP(cv, lock, ms) do { int wd_i_ = wd_enter(__func__, __LINE__); SleepConditionVariableCS(cv, lock, ms); wd_leave(wd_i_); } while (0)
static VkPipelineCache g_pcache;
static LONG64 g_pw_stages, g_pw_pipes, g_pw_failed, g_pipe_miss;
#ifdef __APPLE__
/* macOS: MoltenVK holds the pipeline cache's one lock while it turns a stage into Metal's language and compiles it, so the
 * workers made one pipeline at a time (first fight of a prepared cache: pieces of the picture missing for 15 s). A pipeline
 * that no earlier run recorded goes through one of PCS_N caches, by its fragment stage; they are merged into g_pcache when it
 * is saved. A cache in use is held shared, for the merge exclusive (g_pcs_want: nobody new begins meanwhile). */
#include <compression.h>
#define PCS_N 64
static int g_pcs_parts = PCS_N;      /* the caches in use. The lock covers the translation and Metal's compiler (MoltenVK MVKPipelineCache::getShaderLibrary), so the ten workers mostly waited for each other. Now each worker makes a whole part alone (pcs_plan); SSBU_VK_PCS_PARTS=16: as before */
static VkPipelineCache g_pcs[PCS_N]; static SRWLOCK g_pcs_lk[PCS_N + 1]; static volatile LONG g_pcs_want; static int g_pcs_main; /* g_pcache was read from a file */ static PFN_vkMergePipelineCaches g_pcs_merge;
static int g_pcs_sharded;
#ifndef VKC_PATH
#define VKC_PATH 300
#endif
static char g_pcache_path[VKC_PATH];
static int pcshards_on(void) { static int on = -1; if (on < 0) { const char *e = getenv("SSBU_VK_PCSHARDS"); on = !(e && e[0] == '0'); } return on; }
static void pcs_path(char *out, size_t cap, int i) {
    snprintf(out, cap, "%s", g_pcache_path);
    size_t l = strlen(out);
    if (l >= 4 && !strcmp(out + l - 4, ".bin")) snprintf(out + l - 4, cap - (l - 4), g_pcs_parts > 16 ? "_p%02d.bin" : "_s%02d.bin", i);
    else snprintf(out + l, cap - l, g_pcs_parts > 16 ? "_p%02d.bin" : "_s%02d.bin", i);
}
static int pcs_is_mine(const char *path) {
    char sp[VKC_PATH + 16];
    if (!strcmp(path, g_pcache_path)) return 1;
    for (int i = 0; i < PCS_N; i++) { pcs_path(sp, sizeof sp, i); if (!strcmp(path, sp)) return 1; }
    return 0;
}
static int pcs_have_shards(void) {
    char p[VKC_PATH + 16];
    for (int i = 0; i < PCS_N; i++) {
        WIN32_FILE_ATTRIBUTE_DATA fa;
        pcs_path(p, sizeof p, i);
        if (GetFileAttributesExA(p, GetFileExInfoStandard, &fa) && (fa.nFileSizeLow || fa.nFileSizeHigh)) return 1;
    }
    return 0;
}
/* A part on the disk is packed whole (LZFSE): Metal's text in it is packed already, but every stage carries its table of bindings, nearly
 * all of it equal. A file: 'PCZ1', 0, the size when open (64 bits), the data. A plain file is read as before; SSBU_VK_PCS_PACK=0 writes plain ones. */
#define PCZ_MAGIC 0x315A4350u
static void *pcs_unpack(void *data, size_t *n) {   /* takes data; NULL: a damaged part (it is made again) */
    uint32_t head[2]; uint64_t raw;
    if (*n < 16 || (memcpy(head, data, 8), head[0] != PCZ_MAGIC)) return data;
    memcpy(&raw, (char *)data + 8, 8);
    void *w = raw && raw < 4ull << 30 ? malloc((size_t)raw) : NULL;
    if (w && compression_decode_buffer(w, (size_t)raw, (const uint8_t *)data + 16, *n - 16, NULL, COMPRESSION_LZFSE) != raw) { free(w); w = NULL; }
    free(data);
    *n = w ? (size_t)raw : 0;
    return w;
}
static void *pcs_pack(void *data, size_t *n) {     /* takes data; the same data when it does not get smaller */
    static int on = -1; if (on < 0) { const char *e = getenv("SSBU_VK_PCS_PACK"); on = !(e && e[0] == '0'); }
    char *z = on && *n > 4096 ? malloc(*n) : NULL;
    size_t m = z ? compression_encode_buffer((uint8_t *)z + 16, *n - 16, data, *n, NULL, COMPRESSION_LZFSE) : 0;
    if (!m) { free(z); return data; }
    uint32_t head[2] = {PCZ_MAGIC, 0}; uint64_t raw = *n;
    memcpy(z, head, 8); memcpy(z + 8, &raw, 8);
    free(data);
    *n = m + 16;
    void *t = realloc(z, *n);
    return t ? t : z;
}
typedef struct { int idx; size_t bytes, disk; LONG64 read_tk, drv_tk; } PcsLoadArg;
static void pcs_load_part(PcsLoadArg *a) {
    char p[VKC_PATH + 16];
    pcs_path(p, sizeof p, a->idx);
    VkPipelineCacheCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    void *data = NULL;
    LONG64 t0 = tk(), t1;
    FILE *fp = fopen(p, "rb");
    if (fp) {
        _fseeki64(fp, 0, SEEK_END); long long n = _ftelli64(fp); _fseeki64(fp, 0, SEEK_SET);
        if (n > 0 && (data = malloc((size_t)n)) && fread(data, 1, (size_t)n, fp) == (size_t)n) {
            size_t m = (size_t)n;
            a->disk = m; data = pcs_unpack(data, &m);
            if (data) { ci.initialDataSize = m; ci.pInitialData = data; a->bytes = m; }
        }
        fclose(fp);
    }
    t1 = tk();
    if (vkCreatePipelineCache(V.device, &ci, NULL, &g_pcs[a->idx]) != VK_SUCCESS) {
        ci.initialDataSize = 0; ci.pInitialData = NULL; a->bytes = 0;
        if (vkCreatePipelineCache(V.device, &ci, NULL, &g_pcs[a->idx]) != VK_SUCCESS) g_pcs[a->idx] = NULL;
    }
    a->read_tk = t1 - t0; a->drv_tk = tk() - t1;
    free(data);
}
static PcsLoadArg g_pcs_la[PCS_N]; static volatile LONG g_pcs_next;
static DWORD WINAPI pcs_load_thread(void *arg) {
    (void)arg;
    for (LONG i; (i = InterlockedIncrement(&g_pcs_next) - 1) < g_pcs_parts;) pcs_load_part(&g_pcs_la[i]);
    return 0;
}
#define PCS_LOADERS 16
static void pcs_open(void) {
    const char *e = getenv("SSBU_VK_PCS");
    if (e && e[0] == '0') return;
    if ((e = getenv("SSBU_VK_PCS_PARTS")) != NULL && atoi(e) == 16) g_pcs_parts = 16;
    g_pcs_merge = (PFN_vkMergePipelineCaches)vkGetDeviceProcAddr(V.device, "vkMergePipelineCaches");
    if (pcshards_on()) {
        g_pcs_sharded = 1;
        PcsLoadArg *args = g_pcs_la;
        HANDLE th[PCS_LOADERS];
        memset(th, 0, sizeof th); g_pcs_next = 0;
        LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
        LONG64 t0 = tk();
        for (int i = 0; i < PCS_N; i++) args[i].idx = i;
        for (int i = 0; i < PCS_LOADERS; i++) th[i] = CreateThread(NULL, 0, pcs_load_thread, NULL, 0, NULL);
        pcs_load_thread(NULL);      /* this thread too; and all of it, should no thread have started */
        for (int i = 0; i < PCS_LOADERS; i++) if (th[i]) { WaitForSingleObject(th[i], INFINITE); CloseHandle(th[i]); }
        int files = 0; unsigned long long total_b = 0, disk_b = 0; LONG64 max_r = 0, max_d = 0;
        for (int i = 0; i < g_pcs_parts; i++) {
            if (args[i].bytes) { files++; total_b += args[i].bytes; disk_b += args[i].disk; }
            if (args[i].read_tk > max_r) max_r = args[i].read_tk;
            if (args[i].drv_tk > max_d) max_d = args[i].drv_tk;
        }
        double k = 1000.0 / (double)fq.QuadPart;
        printf("nvn_vk: pipeline cache shards (%d/%d files): %llu KB read, %llu KB open (read and opened in %.0f ms max, driver took it in %.0f ms wall, %.0f ms max shard: parallel on start)\n",
               files, g_pcs_parts, disk_b >> 10, total_b >> 10, (double)max_r * k, (double)(tk() - t0) * k, (double)max_d * k);
        fflush(stdout);
        return;
    }
    VkPipelineCacheCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    for (int i = 0; i < g_pcs_parts && g_pcs_merge; i++) if (vkCreatePipelineCache(V.device, &ci, NULL, &g_pcs[i]) != VK_SUCCESS) g_pcs[i] = NULL;
}
/* Which part. 64 parts: by the vertex stage (vh, VStage.h) alone: the list has five times as many of them as fragment stages and they are
 * six times as long, so each is translated once and the parts come out even (the largest 3 % of the list). SSBU_VK_PCS_VS=0: by the
 * fragment stage. 16 parts (as before): by the fragment stage, spread by the vertex stage over up to eight neighbouring parts. */
static int pcs_by_vs(void) { static int on = -1; if (on < 0) { const char *e = getenv("SSBU_VK_PCS_VS"); on = !(e && e[0] == '0'); } return on; }
static int pcs_part(uint64_t vh) { return (int)((vh * 0x9E3779B97F4A7C15ull) >> 58); }
static int pcs_plan_on(void) {                     /* the list is made part by part (pcs_plan); SSBU_VK_PCS_PLAN=0: in its own order */
    static int on = -1;
    if (on < 0) { const char *e = getenv("SSBU_VK_PCS_PLAN"); on = !(e && e[0] == '0'); }
    return on && g_pcs_sharded && g_pcs_parts > 16 && pcs_by_vs();
}
static int pcs_take(uint64_t h, uint64_t hv, uint64_t vh, int recorded) {      /* the cache to use (pcs_of), held until pcs_give */
    int i = PCS_N;
    if (h && !(!g_pcs_sharded && recorded && g_pcs_main)) {
        if (g_pcs_parts > 16) i = pcs_part(pcs_by_vs() && vh ? vh : h);
        else { i = (int)((h * 0x9E3779B97F4A7C15ull) >> 60); if (pcs_by_vs() && g_pcs_sharded) i = (i + (int)((hv * 0x9E3779B97F4A7C15ull) >> 61)) % 16; }
    }
    if (i < PCS_N && !g_pcs[i]) i = PCS_N;
    while (g_pcs_want) Sleep(1);
    AcquireSRWLockShared(&g_pcs_lk[i]);
    return i;
}
static volatile LONG64 g_pcs_ctk, g_pcs_cn, g_pcs_tk, g_pcs_n, g_slim_tk, g_slim_n, g_slim_in, g_slim_out;      /* the pipelines no earlier run made: Metal's time; the tidied stages */
static VkPipelineCache pcs_of(int i) { return i < PCS_N ? g_pcs[i] : g_pcache; }
static void pcs_give(int i) { ReleaseSRWLockShared(&g_pcs_lk[i]); }
static void pcs_all(void) {                        /* before g_pcache is read out */
    if (!g_pcs_merge || g_pcs_sharded) return;
    InterlockedExchange(&g_pcs_want, 1);
    AcquireSRWLockExclusive(&g_pcs_lk[PCS_N]);
    for (int i = 0; i < PCS_N; i++) if (g_pcs[i]) { AcquireSRWLockExclusive(&g_pcs_lk[i]); g_pcs_merge(V.device, g_pcache, 1, &g_pcs[i]); ReleaseSRWLockExclusive(&g_pcs_lk[i]); }
    ReleaseSRWLockExclusive(&g_pcs_lk[PCS_N]);
    InterlockedExchange(&g_pcs_want, 0);
}
#endif
#include "nvn_vk_prewarm.h"                         /* PR #33: SSBU_VK_PREWARM_PROFILE=1, the prewarm's measurements; pw_graphics / pw_compute */
static VStage *g_vstage[4096], *g_vh[4096];        /* by hb, by h */
static uint32_t g_vstage_ids;
static int (*g_glsl_to_spirv)(int, const char *, uint32_t **, size_t *, char *, size_t);
#ifdef __APPLE__
static void (*g_spirv_slim)(uint32_t *, size_t *);      /* SSBU_SPV_OPT=0: NULL */
#endif
static void (*g_spirv_free)(uint32_t *);
enum { H_STAGE_DRAW, H_STAGE_WAIT, H_PIPE_DRAW, H_PIPE_WAIT, H_N };
static LONG64 g_hold_n[H_N], g_hold_tk[H_N], g_hold_max;
static LONG64 g_w_progs, g_w_stages, g_w_pipes, g_pred_made, g_pred_used, g_set_held, g_set_held_tk;
static void hold_note(int what, LONG64 ticks) { g_hold_n[what]++; g_hold_tk[what] += ticks; if (ticks > g_hold_max) g_hold_max = ticks; }
/* (0.2.58) perf_bench.c: the holds of the render thread at a draw so far (count, ms, longest ms): the shader / pipeline hitches */
void nvn_vk_hold_totals(long long *n, double *ms, double *mx) {
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq); LONG64 c = 0, t = 0;
    for (int i = 0; i < H_N; i++) { c += g_hold_n[i]; t += g_hold_tk[i]; }
    if (n) *n = c; if (ms) *ms = (double)t * 1000.0 / (double)fq.QuadPart; if (mx) *mx = (double)g_hold_max * 1000.0 / (double)fq.QuadPart;
}
static int holdlog_on(void) { static int on = -1; if (on < 0) on = getenv("SSBU_VK_HOLDLOG") && atoi(getenv("SSBU_VK_HOLDLOG")); return on; }      /* session 7: a "nvn_vk_hold:" line for every stage / pipeline made at a draw */
static volatile LONG g_in_fight;
/* Session 7: the last frame that had compute dispatches. g_in_fight is per frame and some frames of a fight have none (run
 * s7fn2, frame 2072: nvnProgramSetShaders held the main thread 45 ms for background work in the middle of the countdown):
 * "in a fight" for the purpose of NOT holding a caller = a fight frame within the last 600 frames. */
static volatile LONG64 g_fight_last = -100000;
static int fight_recent(void) { return g_in_fight || nvn_front_frame_next() - g_fight_last < 600; }
static LONG64 g_var_known;
static LONG64 g_jq_queued, g_jq_done, g_bq_queued, g_bq_done;
/* SSBU_VK_HOLDLOG=1 only: when and by whom a stage's code was first handed to the workers (0 = nvnProgramSetShaders,
 * 1 = the container scan's background queue), so that a hold can say whether anyone knew the code before its draw. */
static struct { uint64_t hb; int32_t frame; int32_t origin; } g_ho[65536];
static void ho_note(uint64_t hb, int origin) {
    unsigned i = (unsigned)(hb * 0x9E3779B97F4A7C15ull >> 48);
    for (int n = 0; n < 16; n++, i = (i + 1) & 65535) { if (g_ho[i].hb == hb) return; if (!g_ho[i].hb) { g_ho[i].hb = hb; g_ho[i].frame = (int32_t)nvn_front_frame_next(); g_ho[i].origin = origin; return; } }
}
static const char *ho_text(uint64_t hb) {
    static char b[96];
    unsigned i = (unsigned)(hb * 0x9E3779B97F4A7C15ull >> 48);
    for (int n = 0; n < 16; n++, i = (i + 1) & 65535) if (g_ho[i].hb == hb) { snprintf(b, sizeof b, "code first handed over at frame %d by %s", g_ho[i].frame, g_ho[i].origin == 2 ? "the preparation" : g_ho[i].origin ? "the container scan" : "nvnProgramSetShaders"); return b; }
    return "code never handed over before this draw";
}
static uint64_t fnv(uint64_t h, const void *p, size_t n) { const uint8_t *b = p; for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001B3ULL; return h; }
/* Session 7: the cache folder. SSBU_VK_CACHE=<folder> (tests: a first run on a cache of one's own, without touching the
 * shared ..\cache\vk); first called on the starting thread, before the workers exist. */
/* (amd-0279) the buffers the cache's file names are made in. They were 128 bytes (the SPIR-V, stage record and stage
 * library paths) and 160 (the pipeline cache): a SSBU_VK_CACHE folder of more than ~100 characters cut the names, so every
 * SPIR-V file of a run was written to ONE file ("<folder>/sp") by all the workers at once and read back from it: a shader
 * module made from another stage's or half-written SPIR-V, and the first vkCreateComputePipelines / vkCreateGraphicsPipelines
 * of it failed with VK_ERROR_INITIALIZATION_FAILED: "nvn_vk: FATAL", exit 6, at the first frames of a first run (found on the
 * RX 6800 XT with a test cache folder; the default ../cache/vk is short, so players' names were never cut). With 300 bytes a
 * name that fitted before is the same name: nothing else changes. A folder too long even for that is said in the log. */
#define VKC_PATH 300
static const char *vkc_dir(void) {
    static char d[200];
    if (!d[0]) {
        const char *e = getenv("SSBU_VK_CACHE");
        snprintf(d, sizeof d, "%s", e && e[0] ? e : "../cache/vk");
        if (e && strlen(e) >= sizeof d - 1) printf("nvn_vk: SSBU_VK_CACHE is %u characters long: only %u are used (file names would be cut): use a shorter folder\n", (unsigned)strlen(e), (unsigned)(sizeof d - 1));
    }
    return d;
}
static const char *vkc_file(const char *name) { static char p[4][260]; static LONG i; char *b = p[InterlockedIncrement(&i) & 3]; snprintf(b, 260, "%s/%s", vkc_dir(), name); return b; }
#include "nvn_vk_pbin.inc"                         /* (perf-1201) SSBU_VK_PBIN: pipelines from the driver's kept binaries (VK_KHR_pipeline_binary) */
#include "nvn_vk_skip.inc"                         /* what the driver is compiling (crash reports), the pipelines left out (vulkan_skip_auto.txt), compile_thread */
static void compute_pipe_make(VStage *v);
static uint64_t g_spv_unused;
static int g_offline;                              /* --prepare-shaders: stages are translated and written to ..\cache\vk, no Vulkan device exists */
static PFN_vkCmdSetColorBlendEnableEXT vkCmdSetColorBlendEnableEXT;
static PFN_vkCmdSetColorBlendEquationEXT vkCmdSetColorBlendEquationEXT;
static PFN_vkCmdSetColorWriteMaskEXT vkCmdSetColorWriteMaskEXT;
static PFN_vkCmdSetPolygonModeEXT vkCmdSetPolygonModeEXT;
static PFN_vkCmdSetAlphaToCoverageEnableEXT vkCmdSetAlphaToCoverageEnableEXT;
static PFN_vkCmdSetDepthClampEnableEXT vkCmdSetDepthClampEnableEXT;
static PFN_vkCmdSetSampleMaskEXT vkCmdSetSampleMaskEXT;

/* ---------------------------------------------------------------- stages: machine code -> Vulkan GLSL -> SPIR-V -> module */
static int ssrc_of(SSrc *o, const Prog *p, int s) {
    const Stage *st = &p->st[s];
    memset(o, 0, sizeof *o);
    if (!st->code || st->code_len <= 0) return 0;
    o->stage = s; o->code = st->code; o->code_len = st->code_len; o->serial = p->serial;
    if (st->ctl[3] && st->ctl[4]) { o->cdata = st->code - (s == 5 ? 0 : 0x30) + st->ctl[4]; o->cdata_size = st->ctl[3]; }      /* a compute stage has no program header */
    memcpy(o->local, st->local, sizeof o->local); o->smem = st->smem_bytes; o->lmem = st->lmem_bytes;
    return 1;
}
/* (amd-shader-prep) ssrc_hb in two parts, the same value as before: hpre = the code (and its constants) alone, which is the
 * same on every PC and for every version of ours; hb_fin adds the resolution-scale part and MX_VK_VERSION. The seed list
 * (pipes_seed.bin) names stages by hpre, so it stays valid across translator versions and resolution scales. */
static uint64_t ssrc_hpre(const SSrc *o) {
    uint64_t h = fnv(0xcbf29ce484222325ULL ^ (uint64_t)o->stage, o->code, (size_t)o->code_len);
    if (o->stage == 5) { h = fnv(h, o->local, sizeof o->local); h = fnv(h, &o->smem, 4); h = fnv(h, &o->lmem, 4); }
    if (o->cdata) h = fnv(h ^ o->cdata_size, o->cdata, o->cdata_size);
    return h;
}
static uint64_t hb_fin(uint64_t h, int stage) {
    uint32_t ver = MX_VK_VERSION;
    if (stage == 1 && RS_ON) h = fnv(h, "rs1", 3);      /* track O: the fragment stages of a run with an internal resolution scale are another translation (MxIn.screen_scale); at 1.0 the hash is the one it always was */
    return fnv(h, &ver, 4);
}
static uint64_t ssrc_hb(const SSrc *o) { return hb_fin(ssrc_hpre(o), o->stage); }
/* (all shaders, 28/12) THE PROGRAMS ARENA NEVER USES: prog_skip.bin beside the exe (tools/vk/prog_skip.bin), the ssrc_hpre of
 * every program that lies only in files Arena never opens: other stages, assists, Pokemon, bosses, enemies, World of Light. The
 * preparation leaves them out, at the install and at every start; a draw that needs one all the same makes it, as any other.
 * Hashes only, no game content. SSBU_VK_SKIP=0: every program is prepared. */
#define SKIP_MAGIC 0x504B5341u                     /* "ASKP" */
static uint64_t *g_xprog;
static int g_xprog_n;
static uint32_t g_xprog_id;                         /* part of the preparation's marker */
static LONG64 g_xprog_left;                         /* the variations and programs left out (any thread) */
static LONG64 g_xprog_game;                         /* of them the programs the game itself handed over */
static void xprog_load(void) {
    const char *e = getenv("SSBU_VK_SKIP");
    if (e && !atoi(e)) { printf("nvn_vk_xprog: SSBU_VK_SKIP=0: every program of the game's data is prepared\n"); return; }
    char path[MAX_PATH + 32]; GetModuleFileNameA(NULL, path, MAX_PATH);
    char *sl = strrchr(path, '\\'); strcpy(sl ? sl + 1 : path, "prog_skip.bin");
    FILE *fp = fopen(path, "rb");
    uint32_t h[4];
    if (!fp) { printf("nvn_vk_xprog: no %s: every program of the game's data is prepared\n", path); return; }
    if (fread(h, 1, 16, fp) == 16 && h[0] == SKIP_MAGIC && h[1] == 1 && h[2] && h[2] < 1000000) {
        uint64_t *v = malloc((size_t)h[2] * 8);
        int ok = v && fread(v, 8, h[2], fp) == h[2];
        for (uint32_t i = 1; ok && i < h[2]; i++) if (v[i] <= v[i - 1]) ok = 0;
        if (ok) { uint64_t id = fnv(0xcbf29ce484222325ULL, v, (size_t)h[2] * 8); g_xprog = v; g_xprog_n = (int)h[2]; g_xprog_id = (uint32_t)(id ^ id >> 32); } else free(v);
    }
    fclose(fp);
    printf(g_xprog ? "nvn_vk_xprog: %d programs that only content outside Arena uses are left out of the preparation (SSBU_VK_SKIP=0: none)\n" : "nvn_vk_xprog: prog_skip.bin is not a list of this version (%d): every program is prepared\n", g_xprog_n);
}
static __thread struct { const void *code, *cdata; int in; } g_xprog_seen[1024];      /* one container's variations share their programs: each is hashed once */
static int xprog_in(uint64_t h) {
    int a = 0, b = g_xprog_n;
    while (a < b) { int m = (a + b) / 2; if (g_xprog[m] < h) a = m + 1; else b = m; }
    return a < g_xprog_n && g_xprog[a] == h;
}
/* The game hands over every program it has as it starts, and the scan finds its containers in memory: neither road asked the list, so the
 * preparation (macOS: 23,119 stages for the 12,357 codes its list names) and every start made what only content outside Arena uses.
 * SSBU_VK_SKIP_GAME=0: only the preparation's own files are asked, as before. */
static int xprog_game_on(void) { static int on = -1; if (on < 0) { const char *e = getenv("SSBU_VK_SKIP_GAME"); on = !(e && e[0] == '0'); } return on && g_xprog; }
static int xprog_program(const SSrc *s, const int *has) {      /* any thread: a program the game handed over is left out */
    if (!xprog_game_on()) return 0;
    for (int i = 0; i < 3; i++) if (has[i] && xprog_in(ssrc_hpre(&s[i]))) { InterlockedIncrement64(&g_xprog_left); InterlockedIncrement64(&g_xprog_game); return 1; }
    return 0;
}
static int xprog_has(const SSrc *o) {               /* one buffer's programs; g_xprog_seen is cleared for every buffer */
    if (!g_xprog) return 0;
    unsigned at = ((unsigned)((uintptr_t)o->code >> 4) * 2654435761u) >> 22;      /* 32 bits: 0..1023 */
    if (g_xprog_seen[at].code == o->code && g_xprog_seen[at].cdata == o->cdata) return g_xprog_seen[at].in;
    g_xprog_seen[at].code = o->code; g_xprog_seen[at].cdata = o->cdata;
    return g_xprog_seen[at].in = xprog_in(ssrc_hpre(o));
}
#include "nvn_vk_pack.inc"                         /* (0.2.21) the small files joined into one */
/* (round 19, memory) SSBU_MEM_TRIM=1 (default 0 = nothing): 2 s into every fight a thread at the lowest priority takes the pages of the
 * two read-only file views, shaders_v1.pack (~1.2 GB in the working set after the load: the SPIR-V the stages were made from) and the
 * pipeline binaries file (~130 MB), out of the working set (VirtualUnlock on pages not locked), 64 MB at a time. They are clean file
 * pages: nothing is written, they stay in memory on the standby list (a touch brings one back without reading the disk) and Windows
 * gives them to other uses first instead of the game's own memory. Nothing the game or the GPU computes changes. */
#ifdef _WIN32
#include <psapi.h>
#endif
#ifdef __linux__
/* The same on Linux: madvise takes the pages of the view out of the process; they stay in the system's file cache while memory is free. */
#include <sys/mman.h>
static void view_drop(const void *p, uint64_t n) { uintptr_t a = ((uintptr_t)p + 4095) & ~(uintptr_t)4095, b = ((uintptr_t)p + n) & ~(uintptr_t)4095; if (p && b > a) madvise((void *)a, b - a, MADV_DONTNEED); }
#endif
static volatile LONG g_trim_busy; static LONG64 g_trim_n;
static DWORD WINAPI mem_trim_thread(LPVOID a) {
    (void)a;
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
    PROCESS_MEMORY_COUNTERS pc0, pc1; pc0.cb = pc1.cb = sizeof pc0;
    K32GetProcessMemoryInfo(GetCurrentProcess(), &pc0, sizeof pc0);
    LONG64 t0 = tk();
    struct { const uint8_t *p; uint64_t n; } v[2] = {{g_vkp_view, g_vkp_size}, {(const uint8_t *)g_pb_view, g_pb_view_size}};
    for (int i = 0; i < 2; i++)
        for (uint64_t o = 0; v[i].p && o < v[i].n; o += 64u << 20) { uint64_t k = v[i].n - o < (64u << 20) ? v[i].n - o : (64u << 20); VirtualUnlock((LPVOID)(v[i].p + o), (SIZE_T)k); Sleep(0); }
    K32GetProcessMemoryInfo(GetCurrentProcess(), &pc1, sizeof pc1);
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    printf("nvn_vk: SSBU_MEM_TRIM %lld: the pack (%llu MB) and the pipeline binaries (%llu MB) out of the working set in %.1f ms: working set %llu -> %llu MB\n", (long long)++g_trim_n,
           (unsigned long long)(g_vkp_size >> 20), (unsigned long long)(g_pb_view_size >> 20), (double)(tk() - t0) * 1000.0 / (double)fq.QuadPart,
           (unsigned long long)(pc0.WorkingSetSize >> 20), (unsigned long long)(pc1.WorkingSetSize >> 20)); fflush(stdout);
#elif defined(__linux__)
    view_drop(g_vkp_view, g_vkp_size);
    printf("nvn_vk: SSBU_MEM_TRIM %lld: the pack (%llu MB) out of the process\n", (long long)++g_trim_n, (unsigned long long)(g_vkp_size >> 20)); fflush(stdout);
#endif
    InterlockedExchange(&g_trim_busy, 0);
    return 0;
}
static void mem_trim_frame(int fight) {             /* render thread, once per frame */
    static int on = -1, run, idle, done;
    if (on < 0) { const char *e = getenv("SSBU_MEM_TRIM"); on = e && e[0] ? e[0] == '1' : 1; }
#if !defined(_WIN32) && !defined(__linux__)
    on = 0;
#endif
    if (!on) return;
    if (!fight) { if (++idle >= 60) { run = 0; done = 0; } return; }
    idle = 0;
    if (done || ++run < 120) return;
    done = 1;
    if (InterlockedCompareExchange(&g_trim_busy, 1, 0) == 0) { HANDLE t = CreateThread(NULL, 64 << 10, mem_trim_thread, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL); if (t) CloseHandle(t); else g_trim_busy = 0; }
}
#ifdef __APPLE__
/* How far a shader reads each constant buffer (binding 40 * stage + n, n below 18) at fixed places: the largest
 * constant index of an OpAccessChain into the block, in bytes. Left in t_cext for the VStage this thread is making. */
static __thread uint32_t t_cext[18];
static void spv_ext(const uint32_t *w, size_t n) {
    memset(t_cext, 0, sizeof t_cext);
    uint32_t bound = n > 5 ? w[3] : 0;
    if (!bound || bound > 1u << 20) return;
    uint32_t *val = calloc(bound, 4); uint8_t *kind = calloc(bound, 1);      /* kind 1..18: the variable of binding kind - 1; 32: a constant; bits 6 / 7: storage buffer block, set not 0 */
    uint32_t *bind = calloc(bound, 4);
    if (val && kind && bind) for (size_t i = 5; i < n; ) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > n) break;
        if (op == 71 && len == 4 && w[i + 1] < bound) { if (w[i + 2] == 33) bind[w[i + 1]] = w[i + 3] + 1; else if (w[i + 2] == 34 && w[i + 3]) kind[w[i + 1]] = 128; }      /* OpDecorate Binding / DescriptorSet */
        else if (op == 43 && len == 4 && w[i + 2] < bound) { kind[w[i + 2]] = 32; val[w[i + 2]] = w[i + 3]; }      /* OpConstant, one word */
        else if (op == 59 && len >= 4 && w[i + 2] < bound) { uint32_t id = w[i + 2]; if ((w[i + 3] == 12 || w[i + 3] == 2) && bind[id] && (bind[id] - 1) % 40 < 18 && kind[id] != 128) kind[id] = (uint8_t)((bind[id] - 1) % 40 + 1); }      /* OpVariable StorageBuffer / Uniform */
        else if ((op == 65 || op == 66) && len == 6 && w[i + 3] < bound && w[i + 5] < bound) {      /* Op(InBounds)AccessChain base, member, index */
            uint8_t k = kind[w[i + 3]];
            if (k && k <= 18 && kind[w[i + 5]] == 32 && val[w[i + 5]] < 0x4000) { uint32_t e = (val[w[i + 5]] + 1) * 4; if (e > t_cext[k - 1]) t_cext[k - 1] = e; }
        }
        i += len;
    }
    free(val); free(kind); free(bind);
}
#else
#define spv_ext(w, n) ((void)0)
#endif
#include "nvn_vk_spz.h"                            /* the SPIR-V records, packed */
static VkShaderModule module_from_spv(uint64_t h) {              /* any thread; NULL when the file is not there */
    char path[VKC_PATH];
    VkShaderModule mod = NULL;
    LONG64 pt = g_pw_profile ? tk() : 0;           /* PR #33: SSBU_VK_PREWARM_PROFILE=1, history workers only */
    size_t pn;
    const uint32_t *pw = vkp_get(0x100, h, &pn);
    if (pw) {
        if (g_offline) return (VkShaderModule)(uintptr_t)1;
#ifdef __linux__
        const void *view = pw; size_t viewn = pn;
#endif
        uint32_t *open_ = spz_open(pw, pn, &pn);
        if (open_) pw = open_;
        if (pn > 20 && pn % 4 == 0 && pw[0] == 0x07230203) {
            LONG64 pm = g_pw_profile ? tk() : 0;
            if (g_pw_profile) { g_pw_profile->spv_ticks += pm - pt; g_pw_profile->spvs++; g_pw_profile->bytes += (long)pn; }
            VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            ci.codeSize = pn; ci.pCode = pw; spv_ext(pw, pn / 4);
            if (vkCreateShaderModule(V.device, &ci, NULL, &mod) != VK_SUCCESS) mod = NULL;
            if (g_pw_profile) { g_pw_profile->module_ticks += tk() - pm; g_pw_profile->modules++; }
            free(open_);
#ifdef __linux__
            view_drop(view, viewn);                /* read once: 1.05 GB of the pack stayed in the process after a start */
#endif
            return mod;
        }
        free(open_);
    }
    void *jw = NULL;
    if (vkj_get(0x100, h, &jw, &pn)) {              /* the pack being written */
        uint32_t *open_ = g_offline ? NULL : spz_open(jw, pn, &pn);
        if (open_) { free(jw); jw = open_; }
        const uint32_t *w = jw;
        if (g_offline) mod = (VkShaderModule)(uintptr_t)1;
        else if (pn > 20 && pn % 4 == 0 && w[0] == 0x07230203) {
            VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            ci.codeSize = pn; ci.pCode = w; spv_ext(w, pn / 4);
            if (vkCreateShaderModule(V.device, &ci, NULL, &mod) != VK_SUCCESS) mod = NULL;
        }
        free(jw);
        if (mod) return mod;
    }
    snprintf(path, sizeof path, "%s/spv/%016llx.spv", vkc_dir(), (unsigned long long)h);
    FILE *fp = fopen(path, "rb");
    if (!fp) { if (g_pw_profile) { g_pw_profile->spv_ticks += tk() - pt; g_pw_profile->spvs++; } return NULL; }
    if (g_offline) { fclose(fp); return (VkShaderModule)(uintptr_t)1; }      /* --prepare-shaders: no device; the file being there is all that is asked */
    fseek(fp, 0, SEEK_END); long n = ftell(fp); fseek(fp, 0, SEEK_SET);
    uint32_t *words = n > 20 && n % 4 == 0 ? malloc((size_t)n) : NULL;
    int whole = words && fread(words, 1, (size_t)n, fp) == (size_t)n;
    size_t un; uint32_t *open_ = whole ? spz_open(words, (size_t)n, &un) : NULL;
    if (open_) { free(words); words = open_; n = (long)un; }
    if (whole && words[0] == 0x07230203) {
        LONG64 pm = g_pw_profile ? tk() : 0;
        if (g_pw_profile) { g_pw_profile->spv_ticks += pm - pt; g_pw_profile->spvs++; g_pw_profile->bytes += n; }
        VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        ci.codeSize = (size_t)n; ci.pCode = words; spv_ext(words, (size_t)n / 4);
        if (vkCreateShaderModule(V.device, &ci, NULL, &mod) != VK_SUCCESS) mod = NULL;
        if (g_pw_profile) { g_pw_profile->module_ticks += tk() - pm; g_pw_profile->modules++; }
    } else if (g_pw_profile) { g_pw_profile->spv_ticks += tk() - pt; g_pw_profile->spvs++; }
    free(words); fclose(fp);
    return mod;
}
/* the SPIR-V of a stage into the cache, packed: the pack being written, or a small file of its own (whole or not there). Any thread. */
static void spv_keep(uint64_t h, const uint32_t *words, size_t m) {
    char path[VKC_PATH], tmp[VKC_PATH + 32];
    size_t n = 4 * m;
    void *z = spz_pack(words, m, &n);
    const void *d = z ? z : (const void *)words;
    if (!vkj_put(0x100, h, d, n)) {
        snprintf(path, sizeof path, "%s/spv/%016llx.spv", vkc_dir(), (unsigned long long)h);
        snprintf(tmp, sizeof tmp, "%s/spv/t%lx_%016llx", vkc_dir(), (unsigned long)GetCurrentThreadId(), (unsigned long long)h);      /* (a name vkp_list does not take) */
        FILE *fp = fopen(tmp, "wb");
        if (fp) { int ok = fwrite(d, 1, n, fp) == n; ok = !fclose(fp) && ok; if (!ok || !MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING)) remove(tmp); }
    }
    free(z);
}
#ifdef __APPLE__
/* The shader module a pipeline is made of: the stage's SPIR-V tidied by the optimiser (vk_glslang_shim.c), which gives
 * MoltenVK and Metal much less text to read. Done once for each stage that a pipeline uses and kept in the cache under a
 * name of its own; v->mod (the SPIR-V as translated) when that is off or not possible. Any thread. */
static uint32_t *spv_words(uint64_t h, size_t *count) {          /* malloc'ed, NULL when it is not there */
    size_t pn = 0;
    uint32_t *own = NULL;
    const uint32_t *pw = vkp_get(0x100, h, &pn);
    if (!pw && vkj_get(0x100, h, (void **)&own, &pn)) pw = own;
    if (!pw) {
        char path[VKC_PATH];
        snprintf(path, sizeof path, "%s/spv/%016llx.spv", vkc_dir(), (unsigned long long)h);
        FILE *fp = fopen(path, "rb");
        if (!fp) return NULL;
        fseek(fp, 0, SEEK_END); long n = ftell(fp); fseek(fp, 0, SEEK_SET);
        own = n > 20 && n % 4 == 0 ? malloc((size_t)n) : NULL;
        if (own && fread(own, 1, (size_t)n, fp) != (size_t)n) { free(own); own = NULL; }
        fclose(fp);
        if (!own) return NULL;
        pw = own; pn = (size_t)n;
    }
    uint32_t *w = spz_open(pw, pn, &pn);
    if (!w && !own && pn > 20 && pn % 4 == 0 && (w = malloc(pn)) != NULL) memcpy(w, pw, pn);
    if (!w) { w = own; own = NULL; }
    free(own);
    if (w && w[0] != 0x07230203) { free(w); w = NULL; }
    *count = pn / 4;
    return w;
}
#define MOD_LATER ((VkShaderModule)(uintptr_t)1)      /* v->mod of a graphics stage whose module is made by stage_mod: 24,787 modules in memory took 2.5 GB */
#define SPV_SLIM 0x534C494D534C494DULL                /* the tidied SPIR-V of h is kept as h ^ this */
static void spv_slim(uint32_t *w, size_t *n) {
    LONG64 t0 = tk(); size_t n0 = *n;
    g_spirv_slim(w, n);
    InterlockedAdd64(&g_slim_tk, tk() - t0); InterlockedIncrement64(&g_slim_n); InterlockedAdd64(&g_slim_in, (LONG64)n0 * 4); InterlockedAdd64(&g_slim_out, (LONG64)*n * 4);
}
/* (29/12) A graphics stage is tidied as soon as it is translated and only that text is kept: no module is ever made of the text as
 * translated (mod_later), yet it was packed, written, read back and stayed in the pack beside the other, half of the pack's size.
 * SSBU_VK_SLIM_DIRECT=0: both, as before. */
static int slim_direct(void) { static int on = -1; if (on < 0) { const char *e = getenv("SSBU_VK_SLIM_DIRECT"); on = !(e && e[0] == '0'); } return on; }
static int mod_later(int s) { return s != 5 && g_spirv_slim && !g_offline; }
static VkShaderModule stage_mod(VStage *v) {
    if (!g_spirv_slim || !v->spv || g_offline) return v->mod;
    AcquireSRWLockExclusive(&v->slim_lk);
    if (!v->slim_done) {
        uint64_t h = v->spv ^ SPV_SLIM;
        size_t n = 0;
        uint32_t *w = spv_words(h, &n);
        if (!w && (w = spv_words(v->spv, &n)) != NULL) {
            spv_slim(w, &n);
            spv_keep(h, w, n);
        }
        if (w) {
            VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            ci.codeSize = n * 4; ci.pCode = w; spv_ext(w, n); memcpy(v->cext, t_cext, sizeof v->cext);
            if (vkCreateShaderModule(V.device, &ci, NULL, &v->slim) != VK_SUCCESS) v->slim = NULL;
            free(w);
        }
        v->slim_done = 1;
        if (!v->slim && v->mod == MOD_LATER) vkd_fail("the shader cache %s cannot be written or read (is the disk full?)", vkc_dir());
    }
    ReleaseSRWLockExclusive(&v->slim_lk);
    return v->slim ? v->slim : v->mod;
}
#endif
/* (amd-shader-prep) a stage of the preparation on a device without pipeline libraries needs only its record and SPIR-V file:
 * no shader module is made (the driver's time, and its heap lock, are kept for the game). SSBU_VK_PREP_NOMOD=0: made as before. */
static int prep_nomod_on(void) { static int on = -1; if (on < 0) on = !(getenv("SSBU_VK_PREP_NOMOD") && !atoi(getenv("SSBU_VK_PREP_NOMOD"))); return on; }
static VkShaderModule spv_have(uint64_t h) {        /* any thread: (VkShaderModule)1 when the SPIR-V of h is in the pack or on disk, else NULL */
    char path[VKC_PATH];
    size_t pn;
    if (vkp_get(0x100, h, &pn) || vkj_get(0x100, h, NULL, NULL)) return (VkShaderModule)(uintptr_t)1;
#ifdef __APPLE__
    if (g_spirv_slim && slim_direct()) {     /* (only the tidied one is kept) */
        uint64_t t = h ^ SPV_SLIM;
        if (vkp_get(0x100, t, &pn) || vkj_get(0x100, t, NULL, NULL)) return (VkShaderModule)(uintptr_t)1;
        snprintf(path, sizeof path, "%s/spv/%016llx.spv", vkc_dir(), (unsigned long long)t);
        if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) return (VkShaderModule)(uintptr_t)1;
    }
#endif
    snprintf(path, sizeof path, "%s/spv/%016llx.spv", vkc_dir(), (unsigned long long)h);
    return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES ? (VkShaderModule)(uintptr_t)1 : NULL;
}
static VkShaderModule module_from_glsl(int stage, const char *glsl, const char *what, uint64_t *spv_hash, int nomod) {      /* any thread */
    char log[2000];
    uint32_t *words = NULL;
    size_t count = 0;
    VkShaderModule mod = NULL;
    uint64_t h = fnv(0xcbf29ce484222325ULL ^ (uint64_t)stage ^ 0x5601, glsl, strlen(glsl));
    *spv_hash = h;
    if ((mod = nomod ? spv_have(h) : module_from_spv(h)) != NULL) { InterlockedIncrement64(&R.modules); return mod; }
    if (!g_glsl_to_spirv(stage, glsl, &words, &count, log, sizeof log)) { printf("nvn_vk: %s: glslang rejected the translated text: %s\n", what, log); fflush(stdout); return NULL; }
#ifdef __APPLE__
    if (nomod && mod_later(stage) && slim_direct()) { spv_slim(words, &count); spv_keep(h ^ SPV_SLIM, words, count); }
    else
#endif
    spv_keep(h, words, count);
    if (g_offline || nomod) { g_spirv_free(words); InterlockedIncrement64(&R.modules); return (VkShaderModule)(uintptr_t)1; }
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = count * 4; ci.pCode = words; spv_ext(words, count);
    VKC(vkCreateShaderModule(V.device, &ci, NULL, &mod));
    g_spirv_free(words);
    InterlockedIncrement64(&R.modules);
    return mod;
}
static int stage_rec_read(int s, uint64_t vh, StageRec *r) {
    char path[VKC_PATH];
    size_t pn;
    const void *pr = vkp_get(0x200u | (uint32_t)s, vh, &pn);
    if (pr && pn == sizeof *r) {
        memcpy(r, pr, sizeof *r);
        if (r->magic == STAGEREC_MAGIC && r->stage == s && r->nsmp >= 0 && r->nsmp <= 64) return 1;
    }
    void *jr = NULL;
    if (vkj_get(0x200u | (uint32_t)s, vh, &jr, &pn)) {
        int whole = pn == sizeof *r;
        if (whole) memcpy(r, jr, sizeof *r);
        free(jr);
        if (whole && r->magic == STAGEREC_MAGIC && r->stage == s && r->nsmp >= 0 && r->nsmp <= 64) return 1;
    }
    snprintf(path, sizeof path, "%s/stage/%d_%016llx.st", vkc_dir(), s, (unsigned long long)vh);
    LONG64 pt = g_pw_profile ? tk() : 0;           /* PR #33: SSBU_VK_PREWARM_PROFILE=1, history workers only */
    FILE *fp = fopen(path, "rb");
    if (!fp) { if (g_pw_profile) { g_pw_profile->record_ticks += tk() - pt; g_pw_profile->records++; } return 0; }
    size_t got = fread(r, 1, sizeof *r, fp);
    fclose(fp);
    if (g_pw_profile) { g_pw_profile->record_ticks += tk() - pt; g_pw_profile->records++; }
    return got == sizeof *r && r->magic == STAGEREC_MAGIC && r->stage == s && r->nsmp >= 0 && r->nsmp <= 64;
}
static void vstage_from_rec(VStage *v, const StageRec *r, uint64_t vh, VkShaderModule mod) {
    v->h = vh; v->hb = r->hb; v->code_len = r->code_len; memcpy(v->key, r->key, 16); v->fo = r->fo;
    v->cbufs = r->cbufs; v->ssbos = r->ssbos; v->ssbo_w = r->ssbo_w; v->images = r->images; v->dep = r->dep; v->tex_units = r->tex_units; v->in_attr = r->in_attr; v->out_attr = r->out_attr;
    v->uses_alpha = r->uses_alpha; v->nsmp = r->nsmp; memcpy(v->smp, r->smp, sizeof v->smp);
    v->mod = mod; v->ok = 1; v->spv = r->spv;
#ifdef __APPLE__
    memcpy(v->cext, t_cext, sizeof v->cext);
#endif
}
static int key_fits(int s, const uint32_t *want, const uint32_t *have, uint32_t dep, uint32_t tex) {
    uint32_t da = s == 0 ? dep | dep << 16 : 0;      /* 2026-10-20: bit 16 + n of key[0] = attribute n decoded from A2B10G10R10 SNORM (records made before carry no such bits) */
    return !((want[0] ^ have[0]) & da) && !((want[1] ^ have[1]) & da) && !((want[2] ^ have[2]) & tex) && !((want[3] ^ have[3]) & tex);
}
/* g_sh_lock held. The variant of this code that serves `key` (compared under the variant's own masks: a stage that reads no
 * integer attribute and no integer texture has ONE variant whatever the draw's state is). *busy: a variant of the same code
 * still in the making, whose masks are not known yet. */
static VStage *vstage_find(uint64_t hb, int s, int code_len, const uint32_t *key, uint32_t fo, VStage **busy) {
    *busy = NULL;
    for (VStage *v = g_vstage[hb & 4095]; v; v = v->next) {
        if (v->hb != hb || v->stage != s || v->code_len != code_len || v->fo != fo) continue;
        if (v->state < 2) { if (!memcmp(v->key, key, 16)) return v; *busy = v; continue; }
        if (key_fits(s, key, v->key, v->dep, v->tex_units)) return v;
    }
    return NULL;
}
static VStage *vstage_new(uint64_t hb, int s, int code_len, const uint32_t *key, uint32_t fo) {      /* g_sh_lock held */
    VStage *v = calloc(1, sizeof *v);
    v->hb = hb; v->stage = s; v->code_len = code_len; memcpy(v->key, key, 16); v->fo = fo; v->id = ++g_vstage_ids; v->state = 1;
    v->next = g_vstage[hb & 4095]; g_vstage[hb & 4095] = v;
    return v;
}
/* (round 20, memory) SSBU_VK_MOD_DROP=1 (any GPU) or 2 (AMD only) (default 0 = as before): on AMD's Windows driver every VkShaderModule keeps a private copy of
 * its SPIR-V in the process heap (~14 000 modules, ~1.15 GB, round 19), and the same SPIR-V is in shaders_v1.pack. A module is only
 * needed while a pipeline is made from it. 2 s into every fight a thread at the lowest priority destroys the modules of the made
 * stages no build is using (whole pipelines only: off with pipeline libraries, whose stage libraries are made later from the module);
 * a pipeline made later (a worker, the seed list, a draw) makes its stage's module again from the pack first (stage_mod_get), and the
 * module then stays until the next fight's sweep. The pipelines are untouched: Vulkan allows a module to go once its pipelines are made.
 * Counted: modules made again, in a fight, on the render thread, their ms. */
static int g_mod_drop = -1;
static SRWLOCK g_mod_lock = SRWLOCK_INIT;          /* VStage.mod / mod_use while the switch is on; taken after g_sh_lock, never before it */
static LONG64 g_mod_re, g_mod_re_tk, g_mod_re_max_tk, g_mod_re_fight, g_mod_re_render, g_mod_dropped, g_mod_sweeps;      /* under g_mod_lock */
static DWORD g_render_tid;
/* Linux, stage libraries: a stage's module is only needed while its library is compiled, pipelines are linked from the libraries
 * alone. It goes as soon as the library is there; the few pipelines made whole make it again (stage_mod_get). 0: SSBU_VK_MOD_DROP=0 */
static int gpl_sep(void);
static int mod_drop_libs(void) {
#ifdef __linux__
    static int on = -1;
    if (on < 0) { const char *e = getenv("SSBU_VK_MOD_DROP"); on = D.has_gpl && gpl_sep() && !g_offline && !(e && e[0] && !atoi(e)); }
    return on;
#else
    return 0;
#endif
}
static int mod_drop_on(void) {                     /* after the device is made (pipe_build, compute_pipe_make, the render thread) */
    if (g_mod_drop < 0) {                          /* 1 = any GPU, 2 = AMD only (where the module copies were measured), 0 / unset = off */
        const char *e = getenv("SSBU_VK_MOD_DROP");
        int m = e && e[0] ? atoi(e) : 2;      /* (test 0.2.94) default 2 = AMD only */
        g_mod_drop = (m == 1 || (m == 2 && V.props.vendorID == 0x1002)) && !D.has_gpl && !g_offline;
        if (mod_drop_libs()) { g_mod_drop = 1; printf("nvn_vk: shader modules destroyed as soon as their stage library is made (SSBU_VK_MOD_DROP=0: kept)\n"); fflush(stdout); return 1; }
        if (m) { printf("nvn_vk: SSBU_VK_MOD_DROP=%d: shader modules destroyed 2 s into every fight and made again from the pack when a pipeline needs one: %s\n", m,
                        g_mod_drop ? "ON" : D.has_gpl ? "off (pipeline libraries are in use)" : g_offline ? "off (no device)" : "off (not an AMD GPU)"); fflush(stdout); }
    }
    return g_mod_drop;
}
static void stage_mod_get(VStage *v) {             /* any thread, no lock held: v->mod is there until stage_mod_put */
    if (!v || !mod_drop_on()) return;
    AcquireSRWLockExclusive(&g_mod_lock);
    v->mod_use++;
    if (!v->mod && v->spv) {
        LONG64 t0 = tk();
        v->mod = module_from_spv(v->spv);
        LONG64 dt = tk() - t0;
        g_mod_re++; g_mod_re_tk += dt; if (dt > g_mod_re_max_tk) g_mod_re_max_tk = dt;
        if (g_in_fight) g_mod_re_fight++;
        if (GetCurrentThreadId() == g_render_tid) g_mod_re_render++;
        if (!v->mod) vkd_fail("SSBU_VK_MOD_DROP: the shader module of stage %u (SPIR-V %016llx) could not be made again", v->id, (unsigned long long)v->spv);
    }
    ReleaseSRWLockExclusive(&g_mod_lock);
}
static void stage_mod_put(VStage *v) { if (!v || !mod_drop_on()) return; AcquireSRWLockExclusive(&g_mod_lock); v->mod_use--; ReleaseSRWLockExclusive(&g_mod_lock); }
static void stage_mod_done(VStage *v) {            /* after stage_mod_get: its library is made */
    VkShaderModule m = NULL;
    if (!mod_drop_libs()) { stage_mod_put(v); return; }
    AcquireSRWLockExclusive(&g_mod_lock);
    if (--v->mod_use == 0 && !v->temp && v->spv && v->mod != (VkShaderModule)(uintptr_t)1) { m = v->mod; v->mod = NULL; g_mod_dropped += m != NULL; }
    ReleaseSRWLockExclusive(&g_mod_lock);
    if (m) vkDestroyShaderModule(V.device, m, NULL);
}
static void mod_drop_report(const char *when) {
    if (!mod_drop_on()) return;
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    AcquireSRWLockShared(&g_mod_lock);
    printf("nvn_vk: SSBU_VK_MOD_DROP (%s): %lld sweeps, %lld modules destroyed; made again from the pack: %lld (%lld in a fight, %lld on the render thread), %.1f ms in all, longest %.2f ms\n", when,
           (long long)g_mod_sweeps, (long long)g_mod_dropped, (long long)g_mod_re, (long long)g_mod_re_fight, (long long)g_mod_re_render,
           (double)g_mod_re_tk * 1000.0 / (double)fq.QuadPart, (double)g_mod_re_max_tk * 1000.0 / (double)fq.QuadPart);
    ReleaseSRWLockShared(&g_mod_lock);
    fflush(stdout);
}
static volatile LONG g_mod_sweep_busy;
static DWORD WINAPI mod_sweep_thread(LPVOID a) {   /* a: 1 = at the start, before the first frame (mod_sweep_start) */
    size_t n = 0, cap = 16384;
    VkShaderModule *list = malloc(cap * sizeof *list);
    LONG64 t0 = tk();
#ifdef _WIN32
    if (!a) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
    PROCESS_MEMORY_COUNTERS_EX pc0, pc1; pc0.cb = pc1.cb = sizeof pc0;
    K32GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&pc0, sizeof pc0);
#endif
    EnterCriticalSection(&g_sh_lock);
    AcquireSRWLockExclusive(&g_mod_lock);
    for (int i = 0; list && i < 4096; i++)
        for (VStage *v = g_vstage[i]; v; v = v->next) {
            if (v->state != 2 || !v->ok || v->temp || !v->spv || !v->mod || v->mod == (VkShaderModule)(uintptr_t)1 || v->mod_use) continue;
            if (n == cap) { VkShaderModule *nl = realloc(list, cap * 2 * sizeof *list); if (!nl) break; list = nl; cap *= 2; }
            list[n++] = v->mod; v->mod = NULL;
        }
    g_mod_dropped += (LONG64)n; g_mod_sweeps++;
    ReleaseSRWLockExclusive(&g_mod_lock);
    LeaveCriticalSection(&g_sh_lock);
    LONG64 t1 = tk();
    for (size_t i = 0; i < n; i++) { vkDestroyShaderModule(V.device, list[i], NULL); if ((i & 255) == 255) Sleep(0); }
    free(list);
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
#ifdef _WIN32
    K32GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&pc1, sizeof pc1);
    printf("nvn_vk: SSBU_VK_MOD_DROP sweep: %llu shader modules destroyed (%.1f ms under the stage lock, %.1f ms destroying): private %llu -> %llu MB, working set %llu -> %llu MB\n",
           (unsigned long long)n, (double)(t1 - t0) * 1000.0 / (double)fq.QuadPart, (double)(tk() - t1) * 1000.0 / (double)fq.QuadPart,
           (unsigned long long)(pc0.PrivateUsage >> 20), (unsigned long long)(pc1.PrivateUsage >> 20), (unsigned long long)(pc0.WorkingSetSize >> 20), (unsigned long long)(pc1.WorkingSetSize >> 20));
#endif
    mod_drop_report("so far");
    InterlockedExchange(&g_mod_sweep_busy, 0);
    return 0;
}
/* (all shaders, 28/12) once every pipeline of the list is in memory nothing needs the modules any more: they go at the start, not
 * only at the first fight, so the menus hold ~1.7 GB less. SSBU_VK_MOD_DROP_START=0: at the first fight, as before. */
static void mod_sweep_start(void) {
    if (!mod_drop_on() || (getenv("SSBU_VK_MOD_DROP_START") && !atoi(getenv("SSBU_VK_MOD_DROP_START")))) return;
    if (InterlockedCompareExchange(&g_mod_sweep_busy, 1, 0) == 0) { HANDLE t = CreateThread(NULL, 64 << 10, mod_sweep_thread, (LPVOID)1, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL); if (t) CloseHandle(t); else g_mod_sweep_busy = 0; }
}
static void mod_drop_frame(int fight) {            /* render thread, once per frame: a sweep 120 frames into every fight */
    static int run, idle, done;
    if (!mod_drop_on()) return;
    if (!fight) { if (++idle >= 60) { run = 0; done = 0; } return; }
    idle = 0;
    if (done || ++run < 120) return;
    done = 1;
    if (InterlockedCompareExchange(&g_mod_sweep_busy, 1, 0) == 0) { HANDLE t = CreateThread(NULL, 64 << 10, mod_sweep_thread, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL); if (t) CloseHandle(t); else g_mod_sweep_busy = 0; }
}
/* The translator's input of a stage variant (vstage_build; (amd-black) lumdiag's shader dumps translate the same text again). */
static void mxin_fill(MxIn *in, const SSrc *src, const uint32_t *key, uint32_t fo) {
    int s = src->stage;
    memset(in, 0, sizeof *in);
    in->stage = s; in->code = src->code; in->code_len = src->code_len; in->cdata = src->cdata; in->cdata_size = src->cdata ? src->cdata_size : 0;
    in->int_attrs = key[0]; in->sint_attrs = key[1]; in->int_tex = key[2]; in->sint_tex = key[3]; in->force_out = fo;
    in->target = 1; in->f16exact = g_vk_f16x; in->nanexact = g_vk_nanx; in->binding_base = 40u * (unsigned)s; in->ssbo_base = 40u * (unsigned)s + 20; in->tex_base = 40u * (unsigned)s; in->image_base = 40u * (unsigned)s + 32; in->wmask_binding = 40u * (unsigned)s + 38;
    if (s == 5) {                                  /* compute has a layout of its own (design, section 4): the bindings of stage 0 */
        in->binding_base = 0; in->ssbo_base = 20; in->tex_base = 0; in->image_base = 32; in->wmask_binding = 38; in->track_writes = 1;
        memcpy(in->local_size, src->local, sizeof in->local_size); in->smem_bytes = src->smem; in->lmem_bytes = src->lmem;
    }
    if (s == 1 && RS_ON) in->screen_scale = 1;
}
/* Any thread, no lock: fills v (in the table, state 1) from its record on disk, else with the translator and glslang. */
static int prep_nomod(const VStage *v) { return v->temp && !D.has_gpl && !g_offline && prep_nomod_on(); }
#ifdef __APPLE__
static void sw_stage_made(const VStage *v);
#endif
static void vstage_build(VStage *v, const SSrc *src) {
    int s = v->stage, done = 0, nomod = prep_nomod(v);
#ifdef __APPLE__
    if (mod_later(s)) { nomod = 1; memset(t_cext, 0, sizeof t_cext); }
#endif
    char path[VKC_PATH];
    StageRec r;
    size_t pn = 0;
    v->hp = ssrc_hpre(src);
    const VarRec *pv = vkp_get(0x300u | (uint32_t)s, v->hb, &pn);
    void *jv = NULL;                                /* (the pack being written; never beside the pack itself) */
    if (!pv && vkj_get(0x300u | (uint32_t)s, v->hb, &jv, &pn)) pv = jv;
    for (size_t pi = 0; pv && !done && pi < pn / sizeof *pv; pi++) {
        VarRec e = pv[pi];
        VkShaderModule mod;
        if (e.magic != STAGEREC_MAGIC || e.fo != v->fo || !key_fits(s, v->key, e.key, e.dep, e.tex)) continue;
        if (stage_rec_read(s, e.vh, &r) && (mod = nomod ? spv_have(r.spv) : module_from_spv(r.spv)) != NULL) { vstage_from_rec(v, &r, e.vh, mod); v->from_rec = 1; InterlockedIncrement64(&R.modules); done = 1; }
    }
    free(jv);
    snprintf(path, sizeof path, "%s/stage/%d_%016llx.var", vkc_dir(), s, (unsigned long long)v->hb);
    FILE *fp = done ? NULL : fopen(path, "rb");
    if (fp) {
        VarRec e;
        while (!done && fread(&e, 1, sizeof e, fp) == sizeof e) {
            VkShaderModule mod;
            if (e.magic != STAGEREC_MAGIC || e.fo != v->fo || !key_fits(s, v->key, e.key, e.dep, e.tex)) continue;
            if (stage_rec_read(s, e.vh, &r) && (mod = nomod ? spv_have(r.spv) : module_from_spv(r.spv)) != NULL) { vstage_from_rec(v, &r, e.vh, mod); v->from_rec = 1; InterlockedIncrement64(&R.modules); done = 1; }
        }
        fclose(fp);
    }
    if (!done) {
        MxIn in;
        MxOut out;
        char what[64];
        memset(&out, 0, sizeof out);
        mxin_fill(&in, src, v->key, v->fo);
        snprintf(what, sizeof what, "program #%d %s stage", src->serial, s == 5 ? "compute" : s ? "fragment" : "vertex");
        if (!mx_translate(&in, &out)) { printf("nvn_vk: %s: machine code not translated: %s\n", what, out.why); fflush(stdout); }
        else {
            uint64_t spv_hash = 0;
            if (in.screen_scale) { InterlockedIncrement64(&g_rs_stages); if (strstr(out.glsl, "mx_fcs)")) InterlockedIncrement64(&g_rs_fcs); if (strstr(out.glsl, "mx_tf(")) InterlockedIncrement64(&g_rs_tf); }
            v->mod = module_from_glsl(s, out.glsl, what, &spv_hash, nomod);
            v->spv = spv_hash;
#ifdef __APPLE__
            memcpy(v->cext, t_cext, sizeof v->cext);
#endif
            v->cbufs = out.cbufs; v->ssbos = out.ssbos; v->ssbo_w = out.ssbo_written; v->images = out.images; v->in_attr = out.in_attr; v->out_attr = out.out_attr;
            v->dep = s == 0 ? out.int_dep : 0; v->tex_units = out.tex_units; v->uses_alpha = out.uses_alpha; v->nsmp = out.nsmp;
            for (int i = 0; i < out.nsmp && i < 64; i++) {
                const char *ty = out.smp[i].type;
                int arr = strstr(ty, "Array") != NULL, dim = strstr(ty, "Cube") ? (arr ? DIM_CUBEA : DIM_CUBE) : strstr(ty, "3D") ? DIM_3D : strstr(ty, "1D") ? (arr ? DIM_1DA : DIM_1D) : (arr ? DIM_2DA : DIM_2D);
                if (strstr(ty, "MS") || strstr(ty, "Rect") || strstr(ty, "Buffer")) { static char msg[96]; snprintf(msg, sizeof msg, "a shader sampler of type %s", ty); nvn_vk_missing(msg); }
                v->smp[i].unit = out.smp[i].unit; v->smp[i].dim = (uint8_t)dim; v->smp[i].shadow = out.smp[i].shadow; v->smp[i].binding = out.smp[i].binding;
            }
            free(out.glsl);
            v->ok = v->mod != NULL;
            if (v->ok) {                           /* the canonical key: only the bits the code looks at */
                VarRec e;
                v->key[0] &= v->dep; v->key[1] &= v->dep; v->key[2] &= v->tex_units; v->key[3] &= v->tex_units;
                v->h = fnv(fnv(v->hb, v->key, 16), &v->fo, 4);
                memset(&r, 0, sizeof r);
                r.magic = STAGEREC_MAGIC; r.stage = s; r.code_len = v->code_len; memcpy(r.key, v->key, 16); r.fo = v->fo; r.spv = spv_hash; r.hb = v->hb;
                r.cbufs = v->cbufs; r.ssbos = v->ssbos; r.ssbo_w = v->ssbo_w; r.images = v->images; r.dep = v->dep; r.tex_units = v->tex_units; r.in_attr = v->in_attr; r.out_attr = v->out_attr;
                r.uses_alpha = v->uses_alpha; r.nsmp = v->nsmp; memcpy(r.smp, v->smp, sizeof r.smp);
                snprintf(path, sizeof path, "%s/stage/%d_%016llx.st", vkc_dir(), s, (unsigned long long)v->h);
                if (!vkj_put(0x200u | (uint32_t)s, v->h, &r, sizeof r) && (fp = fopen(path, "wb")) != NULL) { fwrite(&r, 1, sizeof r, fp); fclose(fp); }
                memset(&e, 0, sizeof e);
                e.magic = STAGEREC_MAGIC; memcpy(e.key, v->key, 16); e.fo = v->fo; e.dep = v->dep; e.tex = v->tex_units; e.vh = v->h;
                snprintf(path, sizeof path, "%s/stage/%d_%016llx.var", vkc_dir(), s, (unsigned long long)v->hb);
                if (!vkj_put(0x300u | (uint32_t)s, v->hb, &e, sizeof e) && (fp = fopen(path, "ab")) != NULL) { fwrite(&e, 1, sizeof e, fp); fclose(fp); }
            }
        }
    }
    EnterCriticalSection(&g_sh_lock);
    if (v->ok && !v->temp) { v->next_h = g_vh[v->h & 4095]; g_vh[v->h & 4095] = v; }      /* temp (session 10): a stage of the preparation that is in no table */
    v->state = 2;
#ifdef __APPLE__
    if (v->ok && !v->temp) sw_stage_made(v);
#endif
    WakeAllConditionVariable(&g_sh_cv);
    LeaveCriticalSection(&g_sh_lock);
}
/* Any thread: the variant of this code for (key, fo). *how: 0 it was there, 1 made by this call, 2 waited for the thread
 * that was making it. */
static void workers_boost(void);
static VStage *stage_ensure(const SSrc *src, uint64_t hb, const uint32_t *key, uint32_t fo, int *how) {
    VStage *v, *busy;
    *how = 0;
    EnterCriticalSection(&g_sh_lock);
    for (;;) {
        v = vstage_find(hb, src->stage, src->code_len, key, fo, &busy);
        if (v && v->state == 2) break;
        if (!v) v = busy;
        if (v) { if (!*how) { *how = 2; workers_boost(); } while (v->state < 2) WD_SLEEP(&g_sh_cv, &g_sh_lock, INFINITE); continue; }
        v = vstage_new(hb, src->stage, src->code_len, key, fo);
        LeaveCriticalSection(&g_sh_lock);
        vstage_build(v, src);
        *how = 1;
        EnterCriticalSection(&g_sh_lock);
    }
    LeaveCriticalSection(&g_sh_lock);
    return v;
}
/* Render thread, at a draw or dispatch. */
/* ---- Session 9: shader_wait = skip (graphics.ini; SSBU_VK_NOHOLD=1 / =0 wins). What emulators call asynchronous shader
 * compilation: near a fight (fight_recent) a draw whose stage or pipeline is not ready is NOT waited for: the draw is left
 * out, a worker makes what was missing, and the draw appears in a later frame. Every draw left out is counted
 * ("nvn_vk_skip:" lines, "nvn_vk_skipf:" per frame, total at exit). Compute stages (skinning) are never skipped. Off by
 * default: the picture is wrong for the frames in which something is left out. */
/* (amd-shader-prep) shader_wait = auto (the new default; SSBU_VK_NOHOLD=2 the same): skip where pipelines are WHOLE (no
 * pipeline libraries in use: AMD, or a driver without them), hold where a draw only links libraries. On a whole-pipeline device
 * a pipeline missing at a draw is a full compilation (~180 ms on an RX 6750 XT, up to a second); with libraries it is a link
 * (microseconds) and at most a stage, so holding there costs little and keeps the picture whole. Rendering only: a draw left
 * out writes nothing the game reads back (graphics-stage storage writes go to the ring copy; compute is never skipped). */
static int skip_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("SSBU_VK_NOHOLD");
        int m = e ? atoi(e) : gfx_options()->shader_skip;
        on = m == 2 ? !D.has_gpl : m != 0;
        printf("nvn_vk_skip: shader_wait = %s: %s\n", m == 2 ? "auto" : m ? "skip" : "hold", on ? "near a fight a draw whose stage or pipeline is not ready is left out (a worker makes it)" : "a draw waits for its stage or pipeline");
    }
    return on;
}
static int fight_recent(void);
static int skip_active(void) { return skip_on() && fight_recent(); }
static LONG64 g_skip_n, g_skip_frames, g_skip_fr_n, g_skip_stage, g_skip_pipe;
static int g_skip_flag;                            /* set by vstage_get when it returned NULL because the stage is being made */
static void skip_queue_stage(const SSrc *src, const uint32_t *key, uint32_t fo);
/* WHAT A PREPARED START STILL LACKED: every pair of codes a draw was left out for (0: the other stage was there) and every pipeline
 * made after the game's first present, with its numbers, one line each at the exit: the list of what the shipped list lacks, whole
 * (the lines of single draws end at 600). SSBU_VK_LATELIST=0: no lines. */
typedef struct { uint64_t vh, fh; LONG64 frame; int left, made, fight; float ms; } LateRow;
static LateRow g_nr[1024];
static int g_nr_n, g_nr_more;
static LateRow *late_row(uint64_t vh, uint64_t fh) {       /* g_sh_lock held */
    for (int i = 0; i < g_nr_n; i++) if (g_nr[i].vh == vh && g_nr[i].fh == fh) return &g_nr[i];
    if (g_nr_n >= (int)(sizeof g_nr / sizeof *g_nr)) { g_nr_more++; return NULL; }
    LateRow *r = &g_nr[g_nr_n++];
    r->vh = vh; r->fh = fh; r->frame = (LONG64)nvn_front_frame_next();
    return r;
}
static void late_made(uint64_t vh, uint64_t fh, double ms) {      /* any thread */
    if (g_vk_frames < 1) return;
    EnterCriticalSection(&g_sh_lock);
    LateRow *r = late_row(vh, fh);
    if (r) { r->made++; if ((float)ms > r->ms) r->ms = (float)ms; if (g_in_fight) r->fight = 1; }
    LeaveCriticalSection(&g_sh_lock);
}
static void late_print(void) {
    const char *e = getenv("SSBU_VK_LATELIST");
    int made = 0, fight = 0;
    for (int i = 0; i < g_nr_n; i++) { made += g_nr[i].made; fight += g_nr[i].fight; }
    printf("nvn_vk_late: %d pairs of codes were not ready after the game's first present (%d more not kept): %d pipelines made then, %d pairs with a fight running\n", g_nr_n, g_nr_more, made, fight);
    if (e && !atoi(e)) return;
    for (int i = 0; i < g_nr_n; i++)
        printf("nvn_vk_late: vertex code %016llx, fragment code %016llx: %d draws left out, %d pipelines made (longest %.1f ms), first at frame %lld%s\n", (unsigned long long)g_nr[i].vh, (unsigned long long)g_nr[i].fh,
               g_nr[i].left, g_nr[i].made, g_nr[i].ms, (long long)g_nr[i].frame, g_nr[i].fight ? ", in a fight" : "");
}
static void skip_note(int what, uint64_t vh, uint64_t fh) {
    EnterCriticalSection(&g_sh_lock);
    { LateRow *r = late_row(vh, fh); if (r) { r->left++; if (g_in_fight) r->fight = 1; } }
    LeaveCriticalSection(&g_sh_lock);
    g_skip_n++; g_skip_fr_n++; if (what) g_skip_pipe++; else g_skip_stage++;
    { static int nl; if (nl++ < 600) printf("nvn_vk_skip: frame %lld: a draw left out, its %s was not ready: vertex code %016llx, fragment code %016llx\n", (long long)nvn_front_frame_next(), what ? "pipeline (stage library or link)" : "stage", (unsigned long long)vh, (unsigned long long)fh); }
}
static VStage *vstage_get(Prog *p, int s, const uint32_t *key, uint32_t fo) {
    Stage *st = &p->st[s];
    VStage *v = st->vk;
    SSrc src;
    int how;
    if (!st->code) return NULL;
    if (v && v->state == 2 && v->fo == fo && key_fits(s, key, v->key, v->dep, v->tex_units)) return v->ok ? v : NULL;
    if (!ssrc_of(&src, p, s)) return NULL;
    if (s != 5 && skip_active()) {                 /* shader_wait = skip: only what is ready */
        VStage *busy = NULL;
        uint64_t hb = ssrc_hb(&src);
        EnterCriticalSection(&g_sh_lock);
        v = vstage_find(hb, src.stage, src.code_len, key, fo, &busy);
        int ready = v && v->state == 2;
        LeaveCriticalSection(&g_sh_lock);
        if (!ready) { if (!v && !busy) skip_queue_stage(&src, key, fo); g_skip_flag = 1; skip_note(0, s ? 0 : hb, s ? hb : 0); return NULL; }
    }
    LONG64 t0 = tk();
    v = stage_ensure(&src, ssrc_hb(&src), key, fo, &how);
    if (how) { LONG64 dt = tk() - t0; hold_note(how == 1 ? H_STAGE_DRAW : H_STAGE_WAIT, dt); g_tm[6] += dt;
        if (holdlog_on()) { LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
            printf("nvn_vk_hold: frame %lld (%s): %s STAGE %s, %.2f ms: program #%d, code %016llx, key asked %x %x %x %x (kept %x %x %x %x), forced outputs %x; %s\n", (long long)nvn_front_frame_next(), g_in_fight ? "fight" : "no fight",
                   s == 5 ? "compute" : s ? "fragment" : "vertex", how == 1 ? "made at the draw" : "waited for (a worker was making it)", (double)dt * 1000.0 / (double)fq.QuadPart, p->serial, (unsigned long long)v->hb,
                   key[0], key[1], key[2], key[3], v->key[0], v->key[1], v->key[2], v->key[3], fo, v->from_rec ? "from its record on disk" : "translated now (no record)");
            EnterCriticalSection(&g_sh_lock);
            printf("nvn_vk_hold:     %s; jobs waiting now: %lld foreground, %lld background (container scan)\n", ho_text(v->hb), (long long)(g_jq_queued - g_jq_done), (long long)(g_bq_queued - g_bq_done));
            LeaveCriticalSection(&g_sh_lock); } }
    st->vk = v; memcpy(v->local, st->local, sizeof v->local);
    return v->ok ? v : NULL;
}

/* ---------------------------------------------------------------- pipelines */
typedef struct { uint32_t vs, fs, chanmask, sample_mask; int32_t cfmt[8], dfmt; uint8_t topo_class, ncolor, samples, poly, a2c, dclamp, logic, sshade, blend_on, pad[3]; uint8_t blend[8][8]; PKEY_VI } PKey;
typedef struct Pipe { PKey k; VkPipeline p, p_fast; /* p_fast: the pipeline linked at once, after the optimised one took its place */ VkPipelineLayout layout; VkDescriptorSetLayout dl[2]; int nb[2], push0; VStage *vs, *fs; volatile LONG state; uint8_t recorded, predicted, used, libbed, lib_how, listed; struct Pipe *next; } Pipe;      /* libbed: linked from libraries (layout and set layouts belong to the pair library); lib_how: 0 the pair library was there, 1 compiled by this build, 2 waited for */      /* state: 0 queued for a worker, 1 being made, 2 made */
static Pipe *g_pipes[16384];                         /* the lists hold 15,000 (Windows, Linux) and 24,000 (Mac) */
/* 2026-12-29: without extended dynamic state 3 the blend state is part of the key, for all eight targets. What a pipeline does not read is
 * cleared: the rows of targets the pass does not have and of targets that do not blend held whatever an earlier draw had left there, so
 * the same pipeline was made two to four times under different keys (515 of the Mac list's 3,059), also in the middle of a fight, and no
 * list could name them all. SSBU_VK_KEY_TIDY=0: as before. */
static void pkey_tidy(PKey *k) {
    static int on = -1;
    if (on < 0) on = !(getenv("SSBU_VK_KEY_TIDY") && !atoi(getenv("SSBU_VK_KEY_TIDY")));
    if (!on || k->ncolor > 8) return;
    static const uint8_t rest[8] = {2, 1, 2, 1, 1, 1, 0, 0};      /* the state a command buffer begins with (nvn_vk_m4.c, tools/vk: the lists are written this way) */
    k->blend_on &= (uint8_t)((1u << k->ncolor) - 1);
    for (int i = 0; i < 8; i++) {
        if (i >= k->ncolor) k->chanmask |= 15u << (i * 4);
        if (!(k->blend_on >> i & 1)) memcpy(k->blend[i], rest, 8);
    }
}
static void pkey_targets(PKey *k);
static int pkey_targets_of(PKey *k, int ncol, const TargetRef *col, const TargetRef *depth);
static VkBlendFactor blend_factor(unsigned f) {
    static const uint8_t m[9] = {VK_BLEND_FACTOR_SRC_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_DST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
                                 VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_SRC_ALPHA_SATURATE};
    if (f >= 3 && f <= 0xB) return (VkBlendFactor)m[f - 3];
    switch (f) { case 1: return VK_BLEND_FACTOR_ZERO; case 2: return VK_BLEND_FACTOR_ONE; case 0x10: return VK_BLEND_FACTOR_SRC1_COLOR; case 0x11: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR; case 0x12: return VK_BLEND_FACTOR_SRC1_ALPHA;
                 case 0x13: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA; case 0x61: return VK_BLEND_FACTOR_CONSTANT_COLOR; case 0x62: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR; case 0x63: return VK_BLEND_FACTOR_CONSTANT_ALPHA;
                 case 0x64: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA; }
    return VK_BLEND_FACTOR_ONE;
}
static VkBlendOp blend_op(unsigned e) { static const uint8_t m[6] = {VK_BLEND_OP_ADD, VK_BLEND_OP_ADD, VK_BLEND_OP_SUBTRACT, VK_BLEND_OP_REVERSE_SUBTRACT, VK_BLEND_OP_MIN, VK_BLEND_OP_MAX}; return (VkBlendOp)m[e < 6 ? e : 1]; }
static void layout_bindings(VStage *v, int s, VkDescriptorSetLayoutBinding *b0, int *n0, VkDescriptorSetLayoutBinding *b1, int *n1) {
    VkFlags sf = s ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
    for (unsigned n = 1; n < 18; n++) if (v->cbufs >> n & 1) { VkDescriptorSetLayoutBinding b = {40u * (unsigned)s + n, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, sf, NULL}; b0[(*n0)++] = b; }
    for (unsigned k = 0; k < 16; k++) if (v->ssbos >> k & 1) { VkDescriptorSetLayoutBinding b = {40u * (unsigned)s + 20 + k, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, sf, NULL}; b0[(*n0)++] = b; }
    for (int i = 0; i < v->nsmp; i++) { VkDescriptorSetLayoutBinding b = {v->smp[i].binding, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, sf, NULL}; b1[(*n1)++] = b; }
}
static Pipe *pipe_find(const PKey *k, uint64_t h) { for (Pipe *p = g_pipes[h & 16383]; p; p = p->next) if (!memcmp(&p->k, k, sizeof *k)) return p; return NULL; }      /* g_sh_lock held */
static Pipe *pipe_new(const PKey *k, VStage *vs, VStage *fs, uint64_t h, int state) {                                                                                 /* g_sh_lock held */
    Pipe *p = calloc(1, sizeof *p);
    p->k = *k; p->vs = vs; p->fs = fs; p->state = state;
    p->next = g_pipes[h & 16383]; g_pipes[h & 16383] = p;
    return p;
}
/* ---- Session 9: graphics pipeline libraries (VK_EXT_graphics_pipeline_library; D.has_gpl, SSBU_VK_GPL=1).
 * What a first run did not know at loading is (a) the pass formats a stage pair will be drawn with and (b) the topology
 * class: everything else of the key is dynamic state since session 4. With libraries the expensive part, the two shader
 * stages, is compiled WITHOUT those: one "pair library" per (vertex stage, fragment stage, samples, sample shading) holds
 * the pre-rasterization and the fragment shader state; it is made by the workers when the game hands the program over
 * (job_prog). The formats live in a "fragment output" library per pass signature and the topology class in a "vertex input"
 * library (three of them): both hold no shader and are made in microseconds. A draw LINKS the three (no compilation).
 * Not covered: a pair nobody announced (a fragment stage bound with the vertex stage of another program): its pair
 * library is compiled at the draw as the whole pipeline was before (counted: "pair library compiled at a draw"). */
typedef struct PairLib { VStage *vs, *fs; uint8_t samples, sshade; volatile LONG state; VkPipeline lib; VkPipelineLayout layout; VkDescriptorSetLayout dl[2]; int nb[2], push0; struct PairLib *next; } PairLib;
static PairLib *g_plib[1024];
static CRITICAL_SECTION g_gpl_lock;
static volatile LONG g_in_fight;
/* Session 13: PIPELINE CREATION FEEDBACK (core in Vulkan 1.3): the driver's own answer to "was this compiled now or taken
 * from the pipeline cache". Chained to every stage library and every link. [0] stage libraries, [1] links; hit = the
 * driver set APPLICATION_PIPELINE_CACHE_HIT, miss = valid feedback without it, none = the driver gave no valid feedback.
 * The same split for creations on the render thread in a fight frame ("f"), with the time of the misses. Line
 * "nvn_vk_feedback:" at exit; with SSBU_VK_HOLDLOG=1 one line "nvn_vk_first:" per creation at a draw in a fight frame. */
typedef struct { uint32_t flags; uint64_t duration; } FbRec;
typedef struct { VkStructureType sType; const void *pNext; FbRec *pPipelineCreationFeedback; uint32_t pipelineStageCreationFeedbackCount; FbRec *pPipelineStageCreationFeedbacks; } FbInfo;
static volatile LONG64 g_pc_dirty, g_pc_dirty_saved;      /* session 14: creations the driver's cache did not answer (stage libraries by feedback; whole pipelines by their time, over 3 ms), and the count at the last read-out */
static void pc_dirty_time(LONG64 t0) { LARGE_INTEGER fq; QueryPerformanceFrequency(&fq); if ((tk() - t0) * 1000 > 3 * fq.QuadPart) InterlockedIncrement64(&g_pc_dirty); }
static LONG64 g_fb_hit[2], g_fb_miss[2], g_fb_none[2], g_fb_fhit[2], g_fb_fmiss[2], g_fb_fmiss_tk[2], g_fb_fhit_tk[2], g_fb_miss_ns[2];
static DWORD g_render_tid;
static void fb_note(int kind, const FbRec *f, LONG64 ticks) {
    int valid = f->flags & 1, hit = valid && (f->flags & 2);
    InterlockedIncrement64(!valid ? &g_fb_none[kind] : hit ? &g_fb_hit[kind] : &g_fb_miss[kind]);
    if (kind == 0 && !hit) InterlockedIncrement64(&g_pc_dirty);      /* session 14: a stage library the pipeline cache did not have: the file on disk is now older than the cache */
    if (valid && !hit) InterlockedAdd64(&g_fb_miss_ns[kind], (LONG64)f->duration);
    if (GetCurrentThreadId() == g_render_tid && g_in_fight) {
        static int nl;
        LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
        if (hit) { g_fb_fhit[kind]++; g_fb_fhit_tk[kind] += ticks; } else { g_fb_fmiss[kind]++; g_fb_fmiss_tk[kind] += ticks; }
        if (holdlog_on() && nl++ < 2000) printf("nvn_vk_first: frame %lld (fight): %s at a draw: %s, %.3f ms (the driver's own time %.3f ms)\n", (long long)nvn_front_frame_next(), kind ? "pipeline LINKED" : "stage LIBRARY made",
                                                !valid ? "no feedback from the driver" : hit ? "pipeline cache HIT" : "COMPILED NOW (not in the pipeline cache)", (double)ticks * 1000.0 / (double)fq.QuadPart, (double)f->duration / 1e6);
    }
}
static struct { PKey k; VkPipeline lib; } g_olib[128];
static int g_nolib;
static VkPipeline g_vilib[3];
static LONG64 g_gpl_made, g_gpl_made_tk, g_gpl_draw, g_gpl_draw_tk, g_gpl_draw_max, g_gpl_wait, g_gpl_wait_tk, g_gpl_link, g_gpl_link_tk, g_gpl_link_max, g_gpl_dlink, g_gpl_dlink_tk, g_gpl_dlink_max, g_gpl_dlink_fight;
static DWORD g_render_tid;
static uint32_t pipe_dyn_list(VkDynamicState *dyn) {
    static const VkDynamicState base[20] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_LINE_WIDTH, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_BLEND_CONSTANTS, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
        VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_FRONT_FACE, VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY, VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,
        VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP, VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE, VK_DYNAMIC_STATE_STENCIL_OP, VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE, VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE,
        VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE, VK_DYNAMIC_STATE_VERTEX_INPUT_EXT};
    uint32_t ndyn = 20;
    memcpy(dyn, base, sizeof base);
    if (D.has_eds3) {
        dyn[ndyn++] = VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT; dyn[ndyn++] = VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT; dyn[ndyn++] = VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT; dyn[ndyn++] = VK_DYNAMIC_STATE_POLYGON_MODE_EXT;
        dyn[ndyn++] = VK_DYNAMIC_STATE_ALPHA_TO_COVERAGE_ENABLE_EXT; dyn[ndyn++] = VK_DYNAMIC_STATE_SAMPLE_MASK_EXT;
        if (D.f2.features.depthClamp) dyn[ndyn++] = VK_DYNAMIC_STATE_DEPTH_CLAMP_ENABLE_EXT;
    }
    return ndyn;
}
static void gpl_ms(VkPipelineMultisampleStateCreateInfo *ms, VkSampleMask *smask, int samples, int sshade) {      /* the same in the pair library and in the fragment output library */
    memset(ms, 0, sizeof *ms);
    ms->sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    *smask = 0xffffffffu;
    ms->rasterizationSamples = (VkSampleCountFlagBits)(samples ? samples : 1); ms->pSampleMask = smask;
    if (sshade == 1 && D.f2.features.sampleRateShading) { ms->sampleShadingEnable = VK_TRUE; ms->minSampleShading = 1.0f; }
}
/* Any thread, no lock held: the pair library; *how: 0 it was there, 1 compiled by this call, 2 waited for the thread compiling it. */
static PairLib *pairlib_ensure(VStage *vs, VStage *fs, int samples, int sshade, int *how) {
    unsigned h = (vs->id * 2654435761u ^ (fs ? fs->id * 40503u : 0) ^ (unsigned)(samples * 131 + sshade)) & 1023;
    PairLib *l;
    int mine = 0;
    LONG64 t0 = tk();
    *how = 0;
    EnterCriticalSection(&g_sh_lock);
    for (l = g_plib[h]; l; l = l->next) if (l->vs == vs && l->fs == fs && l->samples == samples && l->sshade == sshade) break;
    if (!l) { l = calloc(1, sizeof *l); l->vs = vs; l->fs = fs; l->samples = (uint8_t)samples; l->sshade = (uint8_t)sshade; l->state = 1; l->next = g_plib[h]; g_plib[h] = l; mine = 1; }
    else if (l->state == 1) { *how = 2; while (l->state < 2) WD_SLEEP(&g_sh_cv, &g_sh_lock, INFINITE); }
    LeaveCriticalSection(&g_sh_lock);
    if (!mine) { if (*how == 2) { InterlockedIncrement64(&g_gpl_wait); InterlockedAdd64(&g_gpl_wait_tk, tk() - t0); } return l; }
    *how = 1;
    if (vk_left_out(vs->h, fs ? fs->h : 0, 1)) { EnterCriticalSection(&g_sh_lock); l->state = 2; WakeAllConditionVariable(&g_sh_cv); LeaveCriticalSection(&g_sh_lock); return l; }      /* (no draw asks for it: draw_prepare) */
    VkDescriptorSetLayoutBinding b0[80], b1[140];
    layout_bindings(vs, 0, b0, &l->nb[0], b1, &l->nb[1]);
    if (fs) layout_bindings(fs, 1, b0, &l->nb[0], b1, &l->nb[1]);
    for (int i = 0; i < 2; i++) {
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = (uint32_t)l->nb[i]; li.pBindings = i ? b1 : b0;
        if (i == 0 && D.has_push && l->nb[0] <= 32) { li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR; l->push0 = 1; }
        VKC(vkCreateDescriptorSetLayout(V.device, &li, NULL, &l->dl[i]));
    }
    VkPushConstantRange pc = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16};
    VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 2; pl.pSetLayouts = l->dl; pl.pushConstantRangeCount = 1; pl.pPushConstantRanges = &pc;
    VKC(vkCreatePipelineLayout(V.device, &pl, NULL, &l->layout));
    VkPipelineShaderStageCreateInfo st[2];
    memset(st, 0, sizeof st);
    st[0].sType = st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT; st[0].module = vs->mod; st[0].pName = "main";
    st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; st[1].module = fs ? fs->mod : NULL; st[1].pName = "main";
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1; vp.scissorCount = 1;
    VkPipelineRasterizationProvokingVertexStateCreateInfoEXT pv = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_PROVOKING_VERTEX_STATE_CREATE_INFO_EXT};
    pv.provokingVertexMode = VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT;
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL; rs.lineWidth = 1.0f;
    if (D.has_pv) rs.pNext = &pv;
    VkPipelineMultisampleStateCreateInfo ms; VkSampleMask smask;
    gpl_ms(&ms, &smask, samples, sshade);
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.maxDepthBounds = 1.0f;
    VkDynamicState dyn[32];
    VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = pipe_dyn_list(dyn); dy.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    VkGraphicsPipelineLibraryCreateInfoEXT gl = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT};
    gl.pNext = &ri; gl.flags = VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT | VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT;
    VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gi.pNext = &gl; gi.flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR | VK_PIPELINE_CREATE_RETAIN_LINK_TIME_OPTIMIZATION_INFO_BIT_EXT; gi.stageCount = fs ? 2 : 1; gi.pStages = st; gi.pViewportState = &vp; gi.pRasterizationState = &rs; gi.pMultisampleState = &ms;
    gi.pDepthStencilState = &ds; gi.pDynamicState = &dy; gi.layout = l->layout;
    making_begin("pair library", vk_pair_id(vs->h, fs ? fs->h : 0), vs->h, fs ? fs->h : 0);
    VkResult r = pw_graphics(g_pcache, &gi, &l->lib);
    making_end();
    if (r != VK_SUCCESS) vkd_fail("vkCreateGraphicsPipelines, pair library (vertex stage %u, fragment stage %u): %s", vs->id, fs ? fs->id : 0, vk_result_name(r));
    LONG64 dt = tk() - t0;
    EnterCriticalSection(&g_sh_lock);
    l->state = 2;
    WakeAllConditionVariable(&g_sh_cv);
    LeaveCriticalSection(&g_sh_lock);
    if (GetCurrentThreadId() == g_render_tid) {    /* compiled at a draw: the hold the libraries are there to remove */
        g_gpl_draw++; g_gpl_draw_tk += dt; if (dt > g_gpl_draw_max) g_gpl_draw_max = dt;
        if (holdlog_on()) { LARGE_INTEGER fq; QueryPerformanceFrequency(&fq); printf("nvn_vk_hold: frame %lld (%s): PAIR LIBRARY compiled at the draw, %.2f ms: vertex code %016llx (forced outputs %x), fragment code %016llx (%s)\n", (long long)nvn_front_frame_next(), g_in_fight ? "fight" : "no fight",
                                   (double)dt * 1000.0 / (double)fq.QuadPart, (unsigned long long)vs->hb, vs->fo, (unsigned long long)(fs ? fs->hb : 0), fs && fs->fragonly ? "a fragment stage of a program without a vertex stage" : "a program with both stages, or a pair the look-ahead met"); }
    } else { InterlockedIncrement64(&g_gpl_made); InterlockedAdd64(&g_gpl_made_tk, dt); }
    return l;
}
static VkPipeline gpl_vilib(int topo_class) {
    EnterCriticalSection(&g_gpl_lock);
    if (!g_vilib[topo_class]) {
        VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = topo_class == 0 ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST : topo_class == 1 ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkDynamicState dyn[32];
        VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dy.dynamicStateCount = pipe_dyn_list(dyn); dy.pDynamicStates = dyn;
        VkGraphicsPipelineLibraryCreateInfoEXT gl = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT};
        gl.flags = VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT;
        VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        gi.pNext = &gl; gi.flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR | VK_PIPELINE_CREATE_RETAIN_LINK_TIME_OPTIMIZATION_INFO_BIT_EXT; gi.pInputAssemblyState = &ia; gi.pDynamicState = &dy;
        VKC(pw_graphics(NULL, &gi, &g_vilib[topo_class]));
    }
    VkPipeline p = g_vilib[topo_class];
    LeaveCriticalSection(&g_gpl_lock);
    return p;
}
static VkPipeline gpl_olib(const PKey *k0) {
    PKey k = *k0;
    k.vs = k.fs = 0; k.topo_class = 0;
    EnterCriticalSection(&g_gpl_lock);
    int i;
    for (i = 0; i < g_nolib; i++) if (!memcmp(&g_olib[i].k, &k, sizeof k)) break;
    if (i == g_nolib) {
        if (g_nolib == 128) vkd_fail("more than 128 pass signatures (fragment output libraries)");
        VkPipelineMultisampleStateCreateInfo ms; VkSampleMask smask;
        gpl_ms(&ms, &smask, k.samples, k.sshade);
        VkPipelineColorBlendAttachmentState ba[8];
        memset(ba, 0, sizeof ba);
        for (int c = 0; c < k.ncolor; c++) { ba[c].colorWriteMask = 15; ba[c].srcColorBlendFactor = ba[c].srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE; ba[c].dstColorBlendFactor = ba[c].dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE; }      /* dynamic (extended dynamic state 3) */
        VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = k.ncolor; cb.pAttachments = ba;
        if (k.logic != 3 && D.f2.features.logicOp) { cb.logicOpEnable = VK_TRUE; cb.logicOp = (VkLogicOp)(k.logic & 15); }
        VkDynamicState dyn[32];
        VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dy.dynamicStateCount = pipe_dyn_list(dyn); dy.pDynamicStates = dyn;
        VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        VkFormat cf[8];
        for (int c = 0; c < 8; c++) cf[c] = (VkFormat)k.cfmt[c];
        ri.colorAttachmentCount = k.ncolor; ri.pColorAttachmentFormats = cf;
        if (fmt_aspect((VkFormat)k.dfmt) & VK_IMAGE_ASPECT_DEPTH_BIT) ri.depthAttachmentFormat = (VkFormat)k.dfmt;
        if (k.dfmt && (fmt_aspect((VkFormat)k.dfmt) & VK_IMAGE_ASPECT_STENCIL_BIT)) ri.stencilAttachmentFormat = (VkFormat)k.dfmt;
        VkGraphicsPipelineLibraryCreateInfoEXT gl = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT};
        gl.pNext = &ri; gl.flags = VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT;
        VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        gi.pNext = &gl; gi.flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR | VK_PIPELINE_CREATE_RETAIN_LINK_TIME_OPTIMIZATION_INFO_BIT_EXT; gi.pMultisampleState = &ms; gi.pColorBlendState = &cb; gi.pDynamicState = &dy;
        VKC(pw_graphics(NULL, &gi, &g_olib[i].lib));
        g_olib[i].k = k; g_nolib++;
    }
    VkPipeline p = g_olib[i].lib;
    LeaveCriticalSection(&g_gpl_lock);
    return p;
}
/* ---- SSBU_VK_GPL=2: one library per STAGE instead of per pair, so that no pair has to be known before its draw (a fragment
 * stage of a program without a vertex stage is drawn with the vertex stage of another program: 24 of the 30 libraries still
 * compiled at a draw in run s9gn2). Two libraries of one pipeline must agree on every descriptor set layout both use, and our
 * sets hold the bindings of both stages; so every stage library is made with ONE layout that declares every binding a vertex
 * or a fragment stage can have (set 0: 66 buffers, set 1: 128 samplers; a declared binding a shader does not use needs no
 * descriptor). The price: set 0 is too large for push descriptors (32), so a draw allocates and writes a set instead.
 * A draw links: vertex input + vertex stage library + fragment stage library + fragment output. A vertex stage drawn with no
 * fragment stage has a second library holding the (empty) fragment shader state as well. Sample shading (never met:
 * 0 of 1,380 recorded keys) takes the pair library path. */
static VkDescriptorSetLayout g_udl[2];
static VkPipelineLayout g_ulayout;
static int gpl_sep(void) { static int m = -1; if (m < 0) m = D.has_gpl && vk_gpl_mode() >= 2; return m; }
static void gpl_universal(void) {
    EnterCriticalSection(&g_gpl_lock);
    if (!g_ulayout) {
        static VkDescriptorSetLayoutBinding b0[66], b1[128];
        int n0 = 0, n1 = 0;
        for (unsigned s = 0; s < 2; s++) {
            VkFlags sf = s ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
            for (unsigned n = 1; n < 18; n++) { VkDescriptorSetLayoutBinding b = {40u * s + n, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, sf, NULL}; b0[n0++] = b; }
            for (unsigned k = 0; k < 16; k++) { VkDescriptorSetLayoutBinding b = {40u * s + 20 + k, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, sf, NULL}; b0[n0++] = b; }
            for (unsigned u = 0; u < 32; u++) { VkDescriptorSetLayoutBinding b = {40u * s + u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, sf, NULL}; b1[n1++] = b; b.binding += 240; b1[n1++] = b; }
        }
        for (int i = 0; i < 2; i++) {
            VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            li.bindingCount = (uint32_t)(i ? n1 : n0); li.pBindings = i ? b1 : b0;
            VKC(vkCreateDescriptorSetLayout(V.device, &li, NULL, &g_udl[i]));
        }
        VkPushConstantRange pc = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16};
        VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount = 2; pl.pSetLayouts = g_udl; pl.pushConstantRangeCount = 1; pl.pPushConstantRanges = &pc;
        VKC(vkCreatePipelineLayout(V.device, &pl, NULL, &g_ulayout));
    }
    LeaveCriticalSection(&g_gpl_lock);
}
static int gpl_opt_on(void);
static int stage_fits_universal(const VStage *v) { for (int i = 0; i < v->nsmp; i++) { unsigned b = v->smp[i].binding; if (b >= 240) b -= 240; if (b >= 80 || b % 40u >= 32) return 0; } return 1; }      /* texture units 0..31 only */
/* Any thread, no lock held: the library of one stage (alone: a vertex stage that is drawn without a fragment stage). */
static VkPipeline stagelib_ensure(VStage *v, int alone, int *how) {
    VkPipeline *lib = alone ? &v->lib2 : &v->lib;
    volatile LONG *state = alone ? &v->lib2_state : &v->lib_state;
    int mine = 0;
    LONG64 t0 = tk();
    *how = 0;
    gpl_universal();
    EnterCriticalSection(&g_sh_lock);
    if (*state == 0) { *state = 1; mine = 1; }
    else if (*state == 1) { *how = 2; workers_boost(); while (*state < 2) WD_SLEEP(&g_sh_cv, &g_sh_lock, INFINITE); }
    LeaveCriticalSection(&g_sh_lock);
    if (!mine) { if (*how == 2) { InterlockedIncrement64(&g_gpl_wait); InterlockedAdd64(&g_gpl_wait_tk, tk() - t0); } return *lib; }
    *how = 1;
    if (vk_left_out(v->h, 0, 0)) { EnterCriticalSection(&g_sh_lock); *state = 2; WakeAllConditionVariable(&g_sh_cv); LeaveCriticalSection(&g_sh_lock); return VK_NULL_HANDLE; }
    int isfs = v->stage == 1;
    stage_mod_get(v);
    VkPipelineShaderStageCreateInfo st = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    st.stage = isfs ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT; st.module = v->mod; st.pName = "main";
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1; vp.scissorCount = 1;
    VkPipelineRasterizationProvokingVertexStateCreateInfoEXT pv = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_PROVOKING_VERTEX_STATE_CREATE_INFO_EXT};
    pv.provokingVertexMode = VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT;
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL; rs.lineWidth = 1.0f;
    if (D.has_pv) rs.pNext = &pv;
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.maxDepthBounds = 1.0f;
    VkDynamicState dyn[32];
    VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = pipe_dyn_list(dyn); dy.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    VkGraphicsPipelineLibraryCreateInfoEXT gl = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT};
    gl.pNext = &ri; gl.flags = isfs ? VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT : VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT | (alone ? VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT : 0);
    VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    /* session 10: the link-time-optimisation information is kept only when something will ask for it (SSBU_VK_GPL_OPT=1) */
    gi.pNext = &gl; gi.flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR | (gpl_opt_on() ? VK_PIPELINE_CREATE_RETAIN_LINK_TIME_OPTIMIZATION_INFO_BIT_EXT : 0); gi.stageCount = 1; gi.pStages = &st; gi.pDynamicState = &dy; gi.layout = g_ulayout;
    if (!isfs) { gi.pViewportState = &vp; gi.pRasterizationState = &rs; }
    if (isfs || alone) gi.pDepthStencilState = &ds;
    FbRec fb_all = {0, 0}, fb_st = {0, 0};
    FbInfo fbi = {(VkStructureType)1000192000, NULL, &fb_all, 1, &fb_st};
    ri.pNext = &fbi;
    making_begin(isfs ? "fragment stage library" : "vertex stage library", v->h, isfs ? 0 : v->h, isfs ? v->h : 0);
    VkResult r = pw_graphics(g_pcache, &gi, lib);
    /* (2026-10-21, tester: AMD RX 6750 XT, VK_ERROR_INITIALIZATION_FAILED during the first-run preparation) tried again, then
     * without the pipeline cache; if the driver still refuses, the next start uses whole pipelines (no stage libraries):
     * the marker file ../cache/vk/no_stage_libraries.txt (vk_gpl_mode), deleted by hand to try the libraries again */
    for (int t = 0; r != VK_SUCCESS && t < 3; t++) {
        printf("nvn_vk: the driver refused the stage library (%s stage %u): %s; trying again%s\n", isfs ? "fragment" : "vertex", v->id, vk_result_name(r), t == 2 ? " without the pipeline cache" : "");
        fflush(stdout);
        Sleep(50 << t);
        r = pw_graphics(t == 2 ? VK_NULL_HANDLE : g_pcache, &gi, lib);
    }
    making_end();
    if (r != VK_SUCCESS) {
        /* (0.2.8) a refusal in one run only is not the driver's last word (a VK_ERROR_UNKNOWN once in a preparation on the
         * owner's NVIDIA card, every other run fine): the first one is noted, the next start tries the libraries again,
         * and only a refusal in a second run switches to whole pipelines for good */
        const char *first = "../cache/vk/stage_library_refused.txt";
        int again = GetFileAttributesA(first) != INVALID_FILE_ATTRIBUTES;
        FILE *mk = fopen(again ? "../cache/vk/no_stage_libraries.txt" : first, "w");
        if (mk) { fprintf(mk, again ? "The graphics driver refused a stage library in two runs (%s): the game uses whole pipelines from the next start. Delete this file to try the libraries again.\n"
                                    : "The graphics driver refused a stage library once (%s): the next start tries again; a second refusal switches to whole pipelines.\n", vk_result_name(r)); fclose(mk); }
        vkd_fail("vkCreateGraphicsPipelines, stage library (%s stage %u): %s. START THE GAME AGAIN: from now on it uses whole pipelines, which this driver accepts", isfs ? "fragment" : "vertex", v->id, vk_result_name(r));
    }
    stage_mod_done(v);
    LONG64 dt = tk() - t0;
    fb_note(0, &fb_all, dt);
    EnterCriticalSection(&g_sh_lock);
    *state = 2;
    WakeAllConditionVariable(&g_sh_cv);
    LeaveCriticalSection(&g_sh_lock);
    if (GetCurrentThreadId() == g_render_tid) {
        g_gpl_draw++; g_gpl_draw_tk += dt; if (dt > g_gpl_draw_max) g_gpl_draw_max = dt;
        if (holdlog_on()) { LARGE_INTEGER fq; QueryPerformanceFrequency(&fq); printf("nvn_vk_hold: frame %lld (%s): STAGE LIBRARY compiled at the draw, %.2f ms: %s code %016llx (key %x %x %x %x, forced outputs %x)%s\n", (long long)nvn_front_frame_next(), g_in_fight ? "fight" : "no fight",
                                   (double)dt * 1000.0 / (double)fq.QuadPart, isfs ? "fragment" : "vertex", (unsigned long long)v->hb, v->key[0], v->key[1], v->key[2], v->key[3], v->fo, alone ? " (a vertex stage drawn without a fragment stage)" : ""); }
    } else { InterlockedIncrement64(&g_gpl_made); InterlockedAdd64(&g_gpl_made_tk, dt); }
    return *lib;
}
static void gpl_destroy(void) {
    for (int i = 0; i < 4096; i++) for (VStage *v = g_vstage[i]; v; v = v->next) { if (v->lib) { vkDestroyPipeline(V.device, v->lib, NULL); v->lib = NULL; } if (v->lib2) { vkDestroyPipeline(V.device, v->lib2, NULL); v->lib2 = NULL; } }
    if (g_ulayout) { vkDestroyPipelineLayout(V.device, g_ulayout, NULL); vkDestroyDescriptorSetLayout(V.device, g_udl[0], NULL); vkDestroyDescriptorSetLayout(V.device, g_udl[1], NULL); g_ulayout = NULL; }
    for (int i = 0; i < 1024; i++) for (PairLib *l = g_plib[i], *n; l; l = n) { n = l->next; if (l->lib) vkDestroyPipeline(V.device, l->lib, NULL); if (l->layout) vkDestroyPipelineLayout(V.device, l->layout, NULL); for (int k = 0; k < 2; k++) if (l->dl[k]) vkDestroyDescriptorSetLayout(V.device, l->dl[k], NULL); free(l); g_plib[i] = NULL; }
    for (int i = 0; i < g_nolib; i++) vkDestroyPipeline(V.device, g_olib[i].lib, NULL);
    g_nolib = 0;
    for (int i = 0; i < 3; i++) if (g_vilib[i]) { vkDestroyPipeline(V.device, g_vilib[i], NULL); g_vilib[i] = NULL; }
}
/* A pipeline linked at once from libraries is not optimised across its stages (run s9g2n1, NVIDIA: 3.3 ms of GPU time per
 * fight frame against 1.6 ms). So every pipeline linked from stage libraries is linked AGAIN by a worker with
 * VK_PIPELINE_CREATE_LINK_TIME_OPTIMIZATION (a full compilation, background queue) and the handle is exchanged; the first
 * one stays alive until shutdown (command buffers in flight use it). SSBU_VK_GPL_OPT=0 turns this off. */
static void gpl_opt_push(struct Pipe *p);          /* g_sh_lock held (defined after the job queue) */
static LONG64 g_gpl_opt_q, g_gpl_opt_n, g_gpl_opt_tk;
static int g_m4_quit;
/* MEASURED (runs s9g3n1 / s9g3i1 against s9g2n1 / s9g2i1, first runs): OFF by default. It cost 195 s (NVIDIA) and 304 s
 * (Intel) of worker time in one run, the GPU time per fight frame did not change (NVIDIA 3.23 against 3.34 ms, Intel 8.60
 * against 8.80) and the holds went UP (16 / 744 ms against 13 / 732 ms; Intel 53 / 2,055 ms against 37 / 1,199 ms). A second
 * run has the normal GPU time without it (s9g2n2: 1.59 ms), so the higher first-run number is not the missing optimisation. */
static int gpl_opt_on(void) { static int on = -1; if (on < 0) on = getenv("SSBU_VK_GPL_OPT") && atoi(getenv("SSBU_VK_GPL_OPT")); return on; }
static void gpl_optimise(Pipe *p) {                /* a worker */
    const PKey *k = &p->k;
    LONG64 t0 = tk();
    int n = 0;
    VkPipeline libs[4], opt = NULL;
    libs[n++] = gpl_vilib(k->topo_class < 3 ? k->topo_class : 2);
    libs[n++] = p->fs ? p->vs->lib : p->vs->lib2;
    if (p->fs) libs[n++] = p->fs->lib;
    libs[n++] = gpl_olib(k);
    for (int i = 0; i < n; i++) if (!libs[i]) return;
    VkPipelineLibraryCreateInfoKHR pli = {VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR};
    pli.libraryCount = (uint32_t)n; pli.pLibraries = libs;
    VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gi.pNext = &pli; gi.layout = g_ulayout; gi.flags = VK_PIPELINE_CREATE_LINK_TIME_OPTIMIZATION_BIT_EXT;
    LONG64 t_dirty = tk();
    making_begin("pipeline (optimised link)", vk_pair_id(p->vs->h, p->fs ? p->fs->h : 0), p->vs->h, p->fs ? p->fs->h : 0);
    VkResult ro = pw_graphics(g_pcache, &gi, &opt);
    making_end();
    if (ro != VK_SUCCESS || !opt) return;
    pc_dirty_time(t_dirty);
    p->p_fast = InterlockedExchangePointer((void *volatile *)&p->p, opt);
    InterlockedIncrement64(&g_gpl_opt_n); InterlockedAdd64(&g_gpl_opt_tk, tk() - t0);
}
/* Makes the pipeline of p->k (any thread, no lock: the device calls are thread-safe, the pipeline cache is synchronised by
 * the driver), then marks it made. Returns the milliseconds it took. */
static double pipe_build0(Pipe *p);
static double pipe_build(Pipe *p) {                /* (round 20) SSBU_VK_MOD_DROP: the stages' modules are there while it is made */
    if (vk_left_out(p->vs->h, p->fs ? p->fs->h : 0, 1)) { EnterCriticalSection(&g_sh_lock); p->state = 2; WakeAllConditionVariable(&g_sh_cv); LeaveCriticalSection(&g_sh_lock); return 0; }      /* p->p stays NULL: its draws are left out (draw_prepare) */
    if (!mod_drop_on() || (mod_drop_libs() && !p->k.sshade && stage_fits_universal(p->vs) && (!p->fs || stage_fits_universal(p->fs)))) return pipe_build0(p);      /* (linked from libraries: stagelib_ensure takes the module itself) */
    stage_mod_get(p->vs); stage_mod_get(p->fs);
    double ms = pipe_build0(p);
    stage_mod_put(p->vs); stage_mod_put(p->fs);
    return ms;
}
static double pipe_build0(Pipe *p) {
    const PKey *k = &p->k;
    VStage *vs = p->vs, *fs = p->fs;
    LONG64 t0 = tk();
    if (D.has_gpl && gpl_sep() && !k->sshade && stage_fits_universal(vs) && (!fs || stage_fits_universal(fs))) {      /* session 9, SSBU_VK_GPL=2: linked from one library per stage */
        int how, how2 = 0, n = 0;
        VkPipeline libs[4];
        libs[n++] = gpl_vilib(k->topo_class < 3 ? k->topo_class : 2);
        libs[n++] = stagelib_ensure(vs, !fs, &how);
        if (fs) libs[n++] = stagelib_ensure(fs, 0, &how2);
        libs[n++] = gpl_olib(k);
        if (how2 == 1 || how == 1) how = 1; else if (how2 == 2 || how == 2) how = 2;
        LONG64 t1 = tk();
        VkPipelineLibraryCreateInfoKHR pli = {VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR};
        pli.libraryCount = (uint32_t)n; pli.pLibraries = libs;
        VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        gi.pNext = &pli; gi.layout = g_ulayout;
        FbRec fb_all = {0, 0};
        FbInfo fbi = {(VkStructureType)1000192000, NULL, &fb_all, 0, NULL};
        pli.pNext = &fbi;
        making_begin("pipeline (link)", vk_pair_id(vs->h, fs ? fs->h : 0), vs->h, fs ? fs->h : 0);
        VkResult r = pw_graphics(g_pcache, &gi, &p->p);
        making_end();
        if (r != VK_SUCCESS && p->listed) {        /* seed_link: not made ahead then; its draw links it, as without the list */
            EnterCriticalSection(&g_sh_lock); p->p = VK_NULL_HANDLE; p->listed = p->recorded = 0; p->state = 0; WakeAllConditionVariable(&g_sh_cv); LeaveCriticalSection(&g_sh_lock);
            return -1;
        }
        if (r != VK_SUCCESS) vkd_fail("vkCreateGraphicsPipelines, link of stage libraries (vertex stage %u, fragment stage %u, %d colour targets, depth format %d): %s", k->vs, k->fs, k->ncolor, k->dfmt, vk_result_name(r));
        LONG64 dt = tk() - t1;
        fb_note(1, &fb_all, dt);
        p->layout = g_ulayout; p->dl[0] = g_udl[0]; p->dl[1] = g_udl[1]; p->nb[0] = 66; p->nb[1] = 128; p->push0 = 0; p->libbed = 1; p->lib_how = (uint8_t)how;
        InterlockedIncrement64(&R.pipelines);
        if (GetCurrentThreadId() == g_render_tid) { g_gpl_dlink++; g_gpl_dlink_tk += dt; if (dt > g_gpl_dlink_max) g_gpl_dlink_max = dt; if (g_in_fight) g_gpl_dlink_fight++; }
        else { InterlockedIncrement64(&g_gpl_link); InterlockedAdd64(&g_gpl_link_tk, dt); }
        EnterCriticalSection(&g_sh_lock);
        p->state = 2;
        if (gpl_opt_on() && !g_m4_quit) gpl_opt_push(p);      /* the same pipeline again, optimised across its stages, on a worker */
        WakeAllConditionVariable(&g_sh_cv);
        LeaveCriticalSection(&g_sh_lock);
        { LARGE_INTEGER fq; QueryPerformanceFrequency(&fq); return (double)(tk() - t0) * 1000.0 / (double)fq.QuadPart; }
    }
    if (D.has_gpl) {                               /* session 9: linked from libraries */
        int how;
        PairLib *l = pairlib_ensure(vs, fs, k->samples, k->sshade, &how);
        VkPipeline libs[3];
        libs[0] = gpl_vilib(k->topo_class < 3 ? k->topo_class : 2); libs[1] = l->lib; libs[2] = gpl_olib(k);
        LONG64 t1 = tk();
        VkPipelineLibraryCreateInfoKHR pli = {VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR};
        pli.libraryCount = 3; pli.pLibraries = libs;
        VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        gi.pNext = &pli; gi.layout = l->layout;
        making_begin("pipeline (link)", vk_pair_id(vs->h, fs ? fs->h : 0), vs->h, fs ? fs->h : 0);
        VkResult r = pw_graphics(g_pcache, &gi, &p->p);
        making_end();
        if (r != VK_SUCCESS) vkd_fail("vkCreateGraphicsPipelines, link of libraries (vertex stage %u, fragment stage %u, %d colour targets, depth format %d): %s", k->vs, k->fs, k->ncolor, k->dfmt, vk_result_name(r));
        LONG64 dt = tk() - t1;
        p->layout = l->layout; p->dl[0] = l->dl[0]; p->dl[1] = l->dl[1]; p->nb[0] = l->nb[0]; p->nb[1] = l->nb[1]; p->push0 = l->push0; p->libbed = 1; p->lib_how = (uint8_t)how;
        InterlockedIncrement64(&R.pipelines);
        if (GetCurrentThreadId() == g_render_tid) { g_gpl_dlink++; g_gpl_dlink_tk += dt; if (dt > g_gpl_dlink_max) g_gpl_dlink_max = dt; if (g_in_fight) g_gpl_dlink_fight++; }
        else { InterlockedIncrement64(&g_gpl_link); InterlockedAdd64(&g_gpl_link_tk, dt); }
        EnterCriticalSection(&g_sh_lock);
        p->state = 2;
        WakeAllConditionVariable(&g_sh_cv);
        LeaveCriticalSection(&g_sh_lock);
        { LARGE_INTEGER fq; QueryPerformanceFrequency(&fq); return (double)(tk() - t0) * 1000.0 / (double)fq.QuadPart; }
    }
    VkDescriptorSetLayoutBinding b0[80], b1[140];
    layout_bindings(vs, 0, b0, &p->nb[0], b1, &p->nb[1]);
    if (fs) layout_bindings(fs, 1, b0, &p->nb[0], b1, &p->nb[1]);
    for (int i = 0; i < 2; i++) {
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = (uint32_t)p->nb[i]; li.pBindings = i ? b1 : b0;
        if (i == 0 && D.has_push && p->nb[0] <= 32) { li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR; p->push0 = 1; }      /* 32: the smallest maxPushDescriptors a device may have */
        VKC(vkCreateDescriptorSetLayout(V.device, &li, NULL, &p->dl[i]));
    }
    VkPushConstantRange pc = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16};
    VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 2; pl.pSetLayouts = p->dl; pl.pushConstantRangeCount = 1; pl.pPushConstantRanges = &pc;
    VKC(vkCreatePipelineLayout(V.device, &pl, NULL, &p->layout));

    VkPipelineShaderStageCreateInfo st[2];
    memset(st, 0, sizeof st);
    st[0].sType = st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT; st[0].module = vs->mod; st[0].pName = "main";
    st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; st[1].module = fs ? fs->mod : NULL; st[1].pName = "main";
#ifdef __APPLE__
    st[0].module = stage_mod(vs); if (fs) st[1].module = stage_mod(fs);
#endif
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = k->topo_class == 0 ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST : k->topo_class == 1 ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1; vp.scissorCount = 1;
    VkPipelineRasterizationProvokingVertexStateCreateInfoEXT pv = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_PROVOKING_VERTEX_STATE_CREATE_INFO_EXT};
    pv.provokingVertexMode = VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT;
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = D.has_eds3 ? VK_POLYGON_MODE_FILL : k->poly == 0 ? VK_POLYGON_MODE_POINT : k->poly == 1 ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL; rs.depthClampEnable = k->dclamp; rs.lineWidth = 1.0f;
    if (D.has_pv) rs.pNext = &pv;
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    VkSampleMask smask = D.has_eds3 ? 0xffffffffu : k->sample_mask;
    ms.rasterizationSamples = (VkSampleCountFlagBits)(k->samples ? k->samples : 1); ms.alphaToCoverageEnable = k->a2c; ms.pSampleMask = &smask;
    if (k->sshade == 1 && D.f2.features.sampleRateShading) { ms.sampleShadingEnable = VK_TRUE; ms.minSampleShading = 1.0f; }
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.maxDepthBounds = 1.0f;
    VkPipelineColorBlendAttachmentState ba[8];
    memset(ba, 0, sizeof ba);
    for (int i = 0; i < k->ncolor; i++) {
        const uint8_t *b = k->blend[i];
        ba[i].blendEnable = k->blend_on >> i & 1; ba[i].colorWriteMask = D.has_eds3 ? 15 : (k->chanmask >> (i * 4)) & 15;
        ba[i].srcColorBlendFactor = blend_factor(b[0]); ba[i].dstColorBlendFactor = blend_factor(b[1]); ba[i].srcAlphaBlendFactor = blend_factor(b[2]); ba[i].dstAlphaBlendFactor = blend_factor(b[3]);
        ba[i].colorBlendOp = blend_op(b[4]); ba[i].alphaBlendOp = blend_op(b[5]);
    }
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = k->ncolor; cb.pAttachments = ba;
    if (k->logic != 3 && D.f2.features.logicOp) { cb.logicOpEnable = VK_TRUE; cb.logicOp = (VkLogicOp)(k->logic & 15); }
    VkDynamicState dyn[32] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_LINE_WIDTH, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_BLEND_CONSTANTS, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
        VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_FRONT_FACE, VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY, VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,
        VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP, VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE, VK_DYNAMIC_STATE_STENCIL_OP, VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE, VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE,
        VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE, VK_DYNAMIC_STATE_VERTEX_INPUT_EXT};
    uint32_t ndyn = 20;
    if (D.has_eds3) {
        dyn[ndyn++] = VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT; dyn[ndyn++] = VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT; dyn[ndyn++] = VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT; dyn[ndyn++] = VK_DYNAMIC_STATE_POLYGON_MODE_EXT;
        dyn[ndyn++] = VK_DYNAMIC_STATE_ALPHA_TO_COVERAGE_ENABLE_EXT; dyn[ndyn++] = VK_DYNAMIC_STATE_SAMPLE_MASK_EXT;
        if (D.f2.features.depthClamp) dyn[ndyn++] = VK_DYNAMIC_STATE_DEPTH_CLAMP_ENABLE_EXT;
    }
    VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = ndyn; dy.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    VkFormat cf[8];
    for (int i = 0; i < 8; i++) cf[i] = (VkFormat)k->cfmt[i];
    ri.colorAttachmentCount = k->ncolor; ri.pColorAttachmentFormats = cf;
    if (fmt_aspect((VkFormat)k->dfmt) & VK_IMAGE_ASPECT_DEPTH_BIT) ri.depthAttachmentFormat = (VkFormat)k->dfmt;
    if (k->dfmt && (fmt_aspect((VkFormat)k->dfmt) & VK_IMAGE_ASPECT_STENCIL_BIT)) ri.stencilAttachmentFormat = (VkFormat)k->dfmt;
    VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gi.pNext = &ri; gi.stageCount = fs ? 2 : 1; gi.pStages = st; gi.pInputAssemblyState = &ia; gi.pViewportState = &vp; gi.pRasterizationState = &rs; gi.pMultisampleState = &ms;
    gi.pDepthStencilState = &ds; gi.pColorBlendState = &cb; gi.pDynamicState = &dy; gi.layout = p->layout; NVK_VI_PIPE(k, dyn, &gi)
    LONG64 t_whole = tk();
    making_begin("pipeline", vk_pair_id(vs->h, fs ? fs->h : 0), vs->h, fs ? fs->h : 0);
#ifdef __APPLE__
    int pcs = pcs_take(fs ? fs->hb : vs->hb, fs ? vs->hb : 0, vs->h, p->recorded);
    VkResult r = pw_graphics(pcs_of(pcs), &gi, &p->p);
    pcs_give(pcs);
    if (!p->recorded) { InterlockedAdd64(&g_pcs_tk, tk() - t_whole); InterlockedIncrement64(&g_pcs_n); }
#else
    VkResult r = pw_graphics(g_pcache, &gi, &p->p);
#endif
    making_end();
    if (r != VK_SUCCESS) vkd_fail("vkCreateGraphicsPipelines (vertex stage %u, fragment stage %u, %d colour targets, depth format %d): %s", k->vs, k->fs, k->ncolor, k->dfmt, vk_result_name(r));
    {   /* (amd-start-hold) TEST ONLY, SSBU_VK_TEST_PIPE_MS=<ms>: every whole pipeline costs that much more (a Sleep on the thread
         * that makes it), to see on a fast GPU what a start does where one costs ~180 ms (an AMD RX 6750 XT whose pipeline cache
         * gives the driver little back). 0 / not set: nothing. */
        static int ms = -1;
        if (ms < 0) { const char *e = getenv("SSBU_VK_TEST_PIPE_MS"); ms = e ? atoi(e) : 0; if (ms < 0) ms = 0; if (ms) printf("nvn_vk: TEST: every whole pipeline costs %d ms more (SSBU_VK_TEST_PIPE_MS)\n", ms); }
        if (ms) Sleep((DWORD)ms);
    }
    /* (amd-shader-prep) a whole pipeline the driver's cache did not have (over 3 ms) counts for the save at exit, as the
     * comment of g_pc_dirty always said: before, none was counted, so on a device without libraries the file written by the
     * first run was never rewritten (pipelines of later runs compiled again every start). SSBU_VK_PCDIRTY_WHOLE=0: as before. */
    {   static int on = -1; if (on < 0) on = !(getenv("SSBU_VK_PCDIRTY_WHOLE") && !atoi(getenv("SSBU_VK_PCDIRTY_WHOLE"))); if (on) pc_dirty_time(t_whole); }
    InterlockedIncrement64(&R.pipelines);
    EnterCriticalSection(&g_sh_lock);
    p->state = 2;
    WakeAllConditionVariable(&g_sh_cv);
    LeaveCriticalSection(&g_sh_lock);
    { LARGE_INTEGER fq; QueryPerformanceFrequency(&fq); double ms = (double)(tk() - t0) * 1000.0 / (double)fq.QuadPart; late_made(vs->hb, fs ? fs->hb : 0, ms); return ms; }
}
/* ..\cache\vk\pipes.bin: every pipeline key a draw on this PC ever USED, with its stages named by their variant hashes.
 * Read at start by the workers. A predicted pipeline is written here only when a draw uses it. */
typedef struct { uint32_t magic, compute; uint64_t vs_h, fs_h; PKey k; } PipeRec;
#define PIPEREC_MAGIC (0x31455049u + MX_VK_VERSION)
static void seed_out(const PKey *k, const VStage *vs, const VStage *fs, int compute);      /* (amd-shader-prep) SSBU_VK_SEED_OUT: the seed list's collection */
static void piperec_append(const PKey *k, VStage *vs, VStage *fs, int compute) {
    PipeRec r;
    if (!vs->h) return;                            /* our own picture pass: no program of the game, an entry more at every start and "without its stage files" at the next */
    memset(&r, 0, sizeof r);
    r.magic = PIPEREC_MAGIC; r.compute = (uint32_t)compute; r.vs_h = vs->h; r.fs_h = fs ? fs->h : 0;
    if (k) { r.k = *k; r.k.vs = r.k.fs = 0; }
    FILE *fp = fopen(vkc_file(VK_PIPES_BIN), "ab");
    if (fp) { fwrite(&r, 1, sizeof r, fp); fclose(fp); }
}

/* ---- prediction: pass signatures seen so far, and the stage pairs the game handed over */
typedef struct { PKey k; int uses; } Sig;          /* k with vs = fs = 0, triangles, no sample shading */
typedef struct PairRec { VStage *vs, *fs; uint8_t drawn, npred, sshade; int16_t cont; uint64_t sigs, used; struct PairRec *next, *all; } PairRec;      /* cont: 1 + index of the shader container the pair was found in (session 6), used: the pass signatures draws used it with */
static Sig g_sig[64];
static int g_nsig, g_predict;
static PairRec *g_pair_tab[1024], *g_pair_all;
static PairRec *pair_get(VStage *vs, VStage *fs) {                 /* g_sh_lock held */
    unsigned h = (vs->id * 2654435761u ^ (fs ? fs->id * 40503u : 0)) & 1023;
    PairRec *r;
    for (r = g_pair_tab[h]; r; r = r->next) if (r->vs == vs && r->fs == fs) return r;
    r = calloc(1, sizeof *r);
    r->vs = vs; r->fs = fs; r->next = g_pair_tab[h]; g_pair_tab[h] = r; r->all = g_pair_all; g_pair_all = r;
    return r;
}
static int sig_note(const PKey *k, int *idx) {     /* g_sh_lock held: the index of the signature when it is NEW, else -1; *idx: its index either way (-1: table full) */
    PKey s = *k;
    s.vs = s.fs = 0; s.topo_class = 2; s.sshade = 0;
    for (int i = 0; i < g_nsig; i++) if (!memcmp(&g_sig[i].k, &s, sizeof s)) { g_sig[i].uses++; *idx = i; return -1; }
    *idx = -1;
    if (g_nsig == 64) return -1;
    g_sig[g_nsig].k = s; g_sig[g_nsig].uses = 1;
    *idx = g_nsig;
    return g_nsig++;
}
static void cont_learn(PairRec *pr);
static void gpl_shared_vs(VStage *vs);
/* ---- the job queue of the workers */
typedef struct Job { struct Job *next;
#ifdef __APPLE__
    int later;                                     /* sw_later */
#endif
    int kind, sshade, cont, has[3], prep; /* prep (session 10): a variation of the preparation (queue g_pq) */ Pipe *pipe; VStage *lvs, *lfs; /* kind 5 (session 9): the pair library of these two stages */ PKey k; uint32_t key0[4], key1[4]; SSrc src[3]; uint64_t cbase, csize, cobase; /* kind 4 (session 7): a copy of a container to walk, its size, the address it was copied from */ uint8_t data[1]; } Job;      /* kind: 0 a program handed over, 1 one pipeline, 2 the stages and the pipeline of a draw the look-ahead met */
static Job *g_jq_head, *g_jq_tail, *g_bq_head, *g_bq_tail;      /* g_bq: the background queue (container scan, session 6): taken only when g_jq is empty */
static LONG64 g_jq_queued, g_jq_done, g_bq_queued, g_bq_done;
/* Session 10, the PREPARATION queue: every variation of every container of the game's data (prep_main, end of this file).
 * A worker takes from it only when the two queues above are empty, so whatever the game itself hands over or announces
 * (a fight's containers, at its loading screen) always goes first; nobody waits for this queue (not the barrier, not a
 * caller of nvnProgramSetShaders). */
static Job *g_pq_head, *g_pq_tail;
static LONG64 g_pq_queued, g_pq_done, g_pq_running;
static int g_prep_state, g_prep_fight_cap = 0 /* run s10n2: 4 workers at the lowest priority compiling libraries during the fight = 35 frames per second (the render thread in "present": the driver), so the preparation PAUSES near a fight */, g_prep_cap = 8, g_prep_keep = 0;     /* state: 0 not started, 1 running, 2 finished, 3 no container source, 4 done by an earlier run; caps: workers on this queue at a time (in a fight / otherwise: the others stay free, at normal priority, for what the game hands over; run s10n1 had all 16 on it at low priority on a busy PC and the game's own programs waited 101 s); keep: the first n containers are made INTO MEMORY (stage + library stay), the rest into the cache only */
static HANDLE g_prep_thread;
static LONG64 g_pk_queued, g_pk_done, g_bar_keep_n, g_bar_keep_tk;      /* the jobs of the containers made into memory (prep == 1) */
static volatile LONG g_prep_urgent;                /* a loading screen waits for them: every worker, normal priority */
static int g_prep_only;                             /* SSBU_PREPARE_ONLY=1 (nvn_vk_draw.c prep_first_hold): nothing else runs, every worker on the preparation at normal priority */
static LONG64 g_prep_t0, g_prep_t1, g_prep_vars, g_prep_fight_frames, g_boosts;
static LONG64 g_prep_want; static int g_prep_counting;      /* the translation's jobs, counted by the index before the first is queued (prep_share); 0: not counted */
static int g_prep_nfiles, g_prep_read, g_prep_bad;
static void prep_start(void);
static void prep_line(const char *what);
static void job_push_prep(Job *j) {                /* g_sh_lock held; j->prep set by the caller: 1 into memory, 2 into the cache only */
    j->next = NULL;
    if (j->prep == 1) g_pk_queued++;
    if (g_pq_tail) g_pq_tail->next = j; else g_pq_head = j;
    g_pq_tail = j; g_pq_queued++;
    WakeConditionVariable(&g_jq_cv);
}
static void job_push_bg(Job *j) {                  /* g_sh_lock held */
    j->next = NULL;
    if (g_bq_tail) g_bq_tail->next = j; else g_bq_head = j;
    g_bq_tail = j; g_bq_queued++;
    WakeConditionVariable(&g_jq_cv);
}
static void job_push_front(Job *j);
static void job_copy_src(Job *j, uint8_t **d, int i, const SSrc *s);
static void skip_queue_stage(const SSrc *src, const uint32_t *key, uint32_t fo) {      /* render thread, no lock held: the stage a skipped draw needs, to the front of the workers' queue (once) */
    static uint64_t asked[2048]; static int nasked;
    uint64_t id = fnv(fnv(ssrc_hb(src), key, 16), &fo, 4) ^ (uint64_t)src->stage;
    for (int i = 0; i < nasked; i++) if (asked[i] == id) return;
    if (nasked < 2048) asked[nasked++] = id;
    Job *j = calloc(1, sizeof *j + (size_t)src->code_len + src->cdata_size + 16);
    uint8_t *d = j->data;
    j->kind = 7; j->sshade = (int)fo; memcpy(j->key1, key, 16);
    job_copy_src(j, &d, 1, src);
    EnterCriticalSection(&g_sh_lock);
    job_push_front(j);
    LeaveCriticalSection(&g_sh_lock);
}
static void gpl_opt_push(Pipe *p) { Job *j = calloc(1, sizeof *j); j->kind = 6; j->pipe = p; g_gpl_opt_q++; job_push_bg(j); }
static int g_m4_on, g_m4_quit, g_scan_on;
static LONG64 g_scan_jobs, g_scan_pipes, g_cs_pairs;
static volatile LONG g_in_fight;
static struct { int w, h, ncol, cf, df, lv; long long n, fight, first; } g_rtlog[256];      /* SSBU_VK_RTLOG=1: render-target sizes (nvn_vk_draw.c, where a pass begins) */
static int g_rtlog_n;
static int g_ncont, g_cscan, g_cscan_log, g_cpredict, g_game_tables = 1;     /* the container scan (end of this file) */
static LONG64 g_cs_scans, g_cs_vars, g_cs_jobs, g_cs_tk, g_cs_pred, g_cs_bytes;
static LONG64 g_cs_neg_hit, g_cs_neg_ext, g_cs_search, g_cs_gaveup;      /* session 8: the container search's negative intervals and time budget */
static uint64_t g_cscan_reach = 64, g_cscan_step = 0x1000;    /* MB searched below a control section for the header of its container, and the alignment a header is looked for at (SSBU_VK_CSCAN_STEP) */
static void job_push(Job *j) {                     /* g_sh_lock held */
    j->next = NULL;
    if (g_jq_tail) g_jq_tail->next = j; else g_jq_head = j;
    g_jq_tail = j; g_jq_queued++;
    WakeConditionVariable(&g_jq_cv);
}
static void job_push_front(Job *j) {               /* g_sh_lock held: needed by the batch about to be replayed */
    j->next = g_jq_head;
    g_jq_head = j;
    if (!g_jq_tail) g_jq_tail = j;
    g_jq_queued++;
    WakeConditionVariable(&g_jq_cv);
}
static void job_copy_src(Job *j, uint8_t **d, int i, const SSrc *s) {
    j->has[i] = 1; j->src[i] = *s;
    memcpy(*d, s->code, (size_t)s->code_len); j->src[i].code = *d; *d += (s->code_len + 7) & ~7;
    if (s->cdata) { memcpy(*d, s->cdata, s->cdata_size); j->src[i].cdata = *d; *d += (s->cdata_size + 7) & ~7u; }
}
/* g_sh_lock held: queues the pipeline of this pair for signature i, unless the pair was already drawn, has had its three
 * predictions, or the pipeline exists. */
static void predict_pair(PairRec *pr, int i) {
    if (pr->drawn || pr->npred >= 3 || (pr->sigs >> i & 1)) return;
    PKey k = g_sig[i].k;
    k.vs = pr->vs->id; k.fs = pr->fs ? pr->fs->id : 0; k.sshade = pr->fs ? pr->sshade : 0;
    uint64_t h = fnv(0xcbf29ce484222325ULL, &k, sizeof k);
    pr->sigs |= 1ull << i;
    if (pipe_find(&k, h)) return;
    pr->npred++;
    Job *j = calloc(1, sizeof *j);
    j->kind = 1; j->pipe = pipe_new(&k, pr->vs, pr->fs, h, 0); j->pipe->predicted = 1;
    g_pred_made++;
    job_push(j);
}
/* Render thread, at a draw: the pipeline of the key; made here, or waited for, when it is not ready (the frame is late). */
static Pipe *pipe_get(const PKey *k, VStage *vs, VStage *fs) {
    uint64_t h = fnv(0xcbf29ce484222325ULL, k, sizeof *k);
    int mine = 0, waited = 0;
    LONG64 t0 = 0;
    EnterCriticalSection(&g_sh_lock);
    Pipe *p = pipe_find(k, h);
    int was_queued = 0;
    if (skip_active() && !(p && p->state == 2)) {  /* shader_wait = skip: a pipeline that is not there is made by a worker; ready stage libraries are linked here (microseconds) */
        int libs_ready = D.has_gpl && gpl_sep() && !k->sshade && (fs ? vs->lib_state == 2 && fs->lib_state == 2 : vs->lib2_state == 2);
        if (!(libs_ready && (!p || p->state == 0))) {
            if (!p) { Job *j = calloc(1, sizeof *j); j->kind = 1; j->pipe = pipe_new(k, vs, fs, h, 0); job_push_front(j); }
            LeaveCriticalSection(&g_sh_lock);
            skip_note(1, vs->hb, fs ? fs->hb : 0);
            return NULL;
        }
    }
    if (!p) { p = pipe_new(k, vs, fs, h, 1); mine = 1; }
    else if (p->state == 0) { p->state = 1; mine = 1; was_queued = 1; }          /* queued, no worker has begun: made here rather than waited for behind the queue */
    else if (p->state == 1) { waited = 1; t0 = tk(); while (p->state == 1) WD_SLEEP(&g_sh_cv, &g_sh_lock, INFINITE); if (p->state == 0) { p->state = 1; mine = 1; } }      /* 0: a link of the list the driver refused (seed_link_job): made here */
    if (!p->used) {
        int idx, i = sig_note(k, &idx);
        PairRec *pr0 = pair_get(vs, fs);
        pr0->drawn = 1;
        if (idx >= 0) { pr0->used |= 1ull << idx; cont_learn(pr0); }
        if (i >= 0) g_fu_fr_newsig++;
        if (D.has_gpl && !gpl_sep() && fs && fs->fragonly) gpl_shared_vs(vs);
        if (i >= 0 && g_predict) for (PairRec *pr = g_pair_all; pr; pr = pr->all) predict_pair(pr, i);      /* a pass signature never seen: the pairs not yet drawn get it now, on the workers */
    }
    LeaveCriticalSection(&g_sh_lock);
    if (waited) {
        LONG64 dt = tk() - t0; hold_note(H_PIPE_WAIT, dt); g_tm[5] += dt;
        /* session 11: the line session 10 lacked (its "0 holds in fight frames" could not see these) */
        if (holdlog_on()) { LARGE_INTEGER fq; QueryPerformanceFrequency(&fq); printf("nvn_vk_hold: frame %lld (%s): PIPELINE waited for (a worker was making it), %.2f ms: vertex code %016llx (key %x %x %x %x, forced outputs %x), fragment code %016llx, topology class %d, %d colour (format %d), depth %d; made %s\n",
                                 (long long)nvn_front_frame_next(), g_in_fight ? "fight" : "no fight", (double)dt * 1000.0 / (double)fq.QuadPart, (unsigned long long)vs->hb, vs->key[0], vs->key[1], vs->key[2], vs->key[3], vs->fo, (unsigned long long)(fs ? fs->hb : 0),
                                 k->topo_class, k->ncolor, k->cfmt[0], k->dfmt, !D.has_gpl ? "whole (no libraries)" : p->lib_how == 0 ? "by a link of ready stage libraries" : "with a library compiled for it"); }
    }
    if (mine) {
        t0 = tk();
        g_render_tid = GetCurrentThreadId();
        double ms = pipe_build(p);
        LONG64 dt = tk() - t0;
        g_tm[5] += dt;
        if (!(D.has_gpl && p->lib_how == 0)) { hold_note(H_PIPE_DRAW, dt); g_pipe_miss++; }      /* session 9: a link of ready libraries is not a hold (counted on its own: "linked at a draw") */
        if (holdlog_on() && !(D.has_gpl && p->lib_how == 0)) printf("nvn_vk_hold: frame %lld (%s): PIPELINE made at the draw, %.2f ms: vertex code %016llx (variant key %x %x %x %x, forced outputs %x), fragment code %016llx, topology class %d, %d colour (format %d), depth %d, samples %d; it was %s\n",
                                 (long long)nvn_front_frame_next(), g_in_fight ? "fight" : "no fight", ms, (unsigned long long)vs->hb, vs->key[0], vs->key[1], vs->key[2], vs->key[3], vs->fo, (unsigned long long)(fs ? fs->hb : 0),
                                 k->topo_class, k->ncolor, k->cfmt[0], k->dfmt, k->samples, was_queued ? "queued for a worker that had not begun" : "not known to anyone (no record, no prediction)");
        if (D.debug) printf("nvn_vk: pipeline made at a draw (%lld): stages %u/%u, class %d, %d colour (format %d), depth %d, samples %d: %.1f ms\n", (long long)g_pipe_miss, k->vs, k->fs, k->topo_class, k->ncolor, k->cfmt[0], k->dfmt, k->samples, ms);
    }
    if (!p->used) {
        p->used = 1;
        g_fu_fr_n++; if (mine) { if (D.has_gpl && p->lib_how == 0) g_fu_fr_linked++; else g_fu_fr_made++; g_fu_fr_tk += tk() - t0; } if (waited) g_fu_fr_made++;      /* round 16, SSBU_VK_FIRSTLOG: first draws of a pipeline (pair + pass signature) per frame */
        if (p->predicted && !mine) g_pred_used++;
        if (!p->recorded) { piperec_append(k, vs, fs, 0); p->recorded = 1; }
        seed_out(k, vs, fs, 0);
    }
    return p;
}
/* Any thread: the compute pipeline of a stage. Returns 1 when this call made it, 2 when it waited for another thread, 0 when it was there. */
static int compute_pipe_ensure(VStage *v) {
    int how = 0;
    if (v->cp_state == 2) return 0;
    EnterCriticalSection(&g_sh_lock);
    if (v->cp_state == 0) { v->cp_state = 1; how = 1; }
    else if (v->cp_state == 1) { how = 2; while (v->cp_state < 2) WD_SLEEP(&g_sh_cv, &g_sh_lock, INFINITE); }
    LeaveCriticalSection(&g_sh_lock);
    if (how == 1) {
        LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
        LONG64 t0 = tk();
        compute_pipe_make(v);
        late_made(v->hb, 0, (double)(tk() - t0) * 1000.0 / (double)fq.QuadPart);
        EnterCriticalSection(&g_sh_lock);
        v->cp_state = 2;
        WakeAllConditionVariable(&g_sh_cv);
        LeaveCriticalSection(&g_sh_lock);
    }
    return how;
}

/* ---------------------------------------------------------------- the workers */
static HANDLE g_pw_thread[16], g_pw_gate;
/* Session 10: the render thread is about to wait for something a worker is making, and that worker may be a preparation
 * job at the lowest priority: every worker back to normal priority (each sets its own again at its next job). */
static int g_pw_nthread;
static void workers_boost(void) {
    if (g_offline || GetCurrentThreadId() != g_render_tid) return;
    for (int i = 0; i < g_pw_nthread; i++) if (g_pw_thread[i]) SetThreadPriority(g_pw_thread[i], THREAD_PRIORITY_NORMAL);
    g_boosts++;
}
static int g_pw_nthread, g_pw_n, g_pw_waited;
typedef struct { uint32_t magic, compute; uint64_t vs_h, fs_h; PKey k; } PipeRecIn;
static PipeRec *g_pw_rec;
static volatile LONG g_pw_next, g_pw_left;
static LONG64 g_pw_t0, g_pw_t1;
#ifndef __APPLE__
static char g_pcache_path[VKC_PATH];
#endif
/* PR #33. A variant named by pipes.bin, from its record: any history worker, NO lock on entry. Before, all of it (stage
 * record, SPIR-V file, vkCreateShaderModule) ran under g_sh_lock: the history workers loaded one stage at a time, and every
 * other user of the lock (the game's main thread in nvnProgramSetShaders, nvn_vk_container_seen, the look-ahead) waited
 * behind the file reads of a cold start. Now the lock is taken only to look the variant up, to register its load
 * (g_pw_loads: one load per stage and variant hash; a second history worker that wants it waits for the first on
 * g_pw_load_cv, not on g_sh_cv, whose waiters are not woken for it) and to publish it. A load that fails (record or SPIR-V
 * file missing or damaged) is remembered as NULL and published nowhere: the game's own path makes the stage when it hands
 * the program over, as before, and the bad file is read once per start instead of once per pipes.bin entry.
 * When the lock is taken again, the game's own path (a phase-2 job of a worker that has already left the history) may have
 * made the same variant meanwhile, or be making it: that one is used (waited for first while it is being made) and the
 * module just made is destroyed. Two VStages of one variant would key the history's pipelines to the one draws do not pick. */
typedef struct PwLoad { struct PwLoad *next; uint64_t hash; int stage, done; VStage *value; } PwLoad;
static PwLoad *g_pw_loads[4096];                   /* g_sh_lock; freed by prewarm_wait, after the gate */
static CONDITION_VARIABLE g_pw_load_cv;            /* a history load is done */
static VStage *pw_stage_find(int s, uint64_t vh) { /* g_sh_lock held: the variant, made and published (g_vh) */
    for (VStage *v = g_vh[vh & 4095]; v; v = v->next_h) if (v->h == vh && v->stage == s) return v;
    return NULL;
}
static VStage *pw_stage(int s, uint64_t vh) {
    LONG64 held = pw_lock(), w;
    VStage *v = pw_stage_find(s, vh);
    if (v) { pw_unlock(held); return v; }
    PwLoad *load;
    for (load = g_pw_loads[vh & 4095]; load; load = load->next) if (load->hash == vh && load->stage == s) break;
    if (load) {                                    /* another history worker is loading it (a waiter holds no load of its own: no cycle) */
        while (!load->done) {
            w = g_pw_profile ? tk() : 0;
            if (g_pw_profile) g_pw_profile->lock_hold += w - held;
            WD_SLEEP(&g_pw_load_cv, &g_sh_lock, INFINITE);
            held = g_pw_profile ? tk() : 0;
            if (g_pw_profile) g_pw_profile->stage_wait += held - w;
        }
        v = load->value;
        pw_unlock(held);
        return v;
    }
    load = calloc(1, sizeof *load);
    if (!load) vkd_fail("out of memory (the table of the prewarm's stage loads)");
    load->hash = vh; load->stage = s;
    load->next = g_pw_loads[vh & 4095]; g_pw_loads[vh & 4095] = load;
    pw_unlock(held);
    StageRec r;
    VkShaderModule mod = NULL;
#ifdef __APPLE__
    int later = mod_later(s);
    if (later) { memset(t_cext, 0, sizeof t_cext); if (stage_rec_read(s, vh, &r)) mod = spv_have(r.spv); } else
#endif
    if (stage_rec_read(s, vh, &r)) mod = module_from_spv(r.spv);      /* the files and the module: without the lock */
    held = pw_lock();
    while (mod && !(v = pw_stage_find(s, vh))) {   /* not published meanwhile: is the game's own path making or holding it? */
        VStage *busy, *g = vstage_find(r.hb, s, r.code_len, r.key, r.fo, &busy);
        if (g && g->state == 2 && g->ok) { v = g; break; }      /* made, and it serves this key: used */
        if (g && g->state == 2) g = NULL;          /* made, but not translated: this one is published (as before) */
        if (!g) g = busy;
        if (!g) break;
        w = g_pw_profile ? tk() : 0;               /* being made (its key masks are not known yet): waited for, then looked at again */
        if (g_pw_profile) g_pw_profile->lock_hold += w - held;
        while (g->state < 2) WD_SLEEP(&g_sh_cv, &g_sh_lock, INFINITE);      /* vstage_build wakes g_sh_cv; its maker never waits for a history load */
        held = g_pw_profile ? tk() : 0;
        if (g_pw_profile) g_pw_profile->stage_wait += held - w;
    }
    if (!mod) v = pw_stage_find(s, vh);            /* the load failed: the game's path may have made it meanwhile */
    else if (!v) {
        v = vstage_new(r.hb, s, r.code_len, r.key, r.fo);
        vstage_from_rec(v, &r, vh, mod);
        v->next_h = g_vh[vh & 4095]; g_vh[vh & 4095] = v; v->state = 2;      /* published whole: nobody sees it in the making */
        mod = NULL;                                /* the published stage owns it */
        InterlockedIncrement64(&R.modules); InterlockedIncrement64(&g_pw_stages);
    }
    load->value = v; load->done = 1;
    WakeAllConditionVariable(&g_pw_load_cv);
    pw_unlock(held);
#ifdef __APPLE__
    if (later) mod = NULL;
#endif
    if (mod) vkDestroyShaderModule(V.device, mod, NULL);      /* the game's path made this variant: ours is not needed */
    return v;
}
static void pw_loads_free(void) {                  /* prewarm_wait, after g_pw_gate: no history worker is in pw_stage any more */
    for (int i = 0; i < 4096; i++) {
        PwLoad *p = g_pw_loads[i];
        while (p) { PwLoad *next = p->next; free(p); p = next; }
        g_pw_loads[i] = NULL;
    }
}
#ifdef __APPLE__
static int sw_later(Job *j, int bg);              /* "THE MAC'S LIST" below */
#endif
/* A worker that is about to make a vertex stage gives the fragment stage of the same program to another worker first
 * (kind 3), so that a program created in the middle of a fight costs the longer of the two stages, not their sum. */
static void spawn_stage(const SSrc *src, const uint32_t *key) {
    Job *j = calloc(1, sizeof *j + (size_t)src->code_len + src->cdata_size + 16);
    uint8_t *d = j->data;
    j->kind = 3; memcpy(j->key1, key, 16);
    job_copy_src(j, &d, 1, src);
    EnterCriticalSection(&g_sh_lock);
    job_push_front(j);
    LeaveCriticalSection(&g_sh_lock);
}
/* ---- Session 9: pairs nobody announces. A program without a vertex stage (session 8, SSBU_VK_FRAGONLY) is drawn with the
 * vertex stage of ANOTHER program, so its pair is only known at the draw. The vertex stages used that way are few (one
 * screen-quad stage made 13 of the 26 unknown pipelines of run s8n1): every vertex stage ever drawn with such a fragment
 * stage is remembered ("shared"), and the pair library of shared vertex stage x fragment stage without a program of its own
 * is made by the workers (background queue) as soon as both are known. */
static VStage *g_fo[8192], *g_shvs[64];
static int g_nfo, g_nshvs;
static LONG64 g_gpl_cross;
/* SSBU_VK_GPL_CROSS: 0 no such pairs are made ahead; 1 (default) only where the fragment stage reads EXACTLY what the vertex
 * stage writes; 2 wherever the draw would take this vertex variant (run s9gn1: 3,906 such fragment stages x 21 shared vertex
 * stages = 37,059 libraries asked for, 17,693 compiled in 1,216 s of worker time: the workers were busy through the whole
 * fight and the run was WORSE than without libraries: 82 holds, 5.8 s). */
static int gpl_cross_mode(void) { static int m = -1; if (m < 0) m = getenv("SSBU_VK_GPL_CROSS") ? atoi(getenv("SSBU_VK_GPL_CROSS")) : 1; return m; }
static int gpl_pair_fits(const VStage *vs, const VStage *fs) {
    if (gpl_cross_mode() == 1) return !vs->fo && fs->in_attr == vs->out_attr;
    return (fs->in_attr & ~(vs->out_attr & ~vs->fo)) == vs->fo;      /* the draw takes the vertex variant whose forced outputs are exactly the fragment inputs the code does not write */
}
static void gpl_cross_push(VStage *vs, VStage *fs) {       /* g_sh_lock held */
    if (!gpl_cross_mode() || !gpl_pair_fits(vs, fs)) return;
    Job *j = calloc(1, sizeof *j);
    j->kind = 5; j->lvs = vs; j->lfs = fs;
    g_gpl_cross++;
    job_push_bg(j);
}
static void gpl_fo_made(VStage *v) {               /* a worker: the fragment stage of a program without a vertex stage is ready */
    if (!D.has_gpl) return;
    EnterCriticalSection(&g_sh_lock);
    if (!v->fragonly && g_nfo < 8192) { v->fragonly = 1; g_fo[g_nfo++] = v; for (int i = 0; i < g_nshvs; i++) gpl_cross_push(g_shvs[i], v); }
    LeaveCriticalSection(&g_sh_lock);
}
static void gpl_shared_vs(VStage *vs) {            /* g_sh_lock held, render thread: vs was drawn with a fragment stage of a program without a vertex stage */
    for (int i = 0; i < g_nshvs; i++) if (g_shvs[i] == vs) return;
    if (g_nshvs == 64) return;
    g_shvs[g_nshvs++] = vs;
    for (int i = 0; i < g_nfo; i++) gpl_cross_push(vs, g_fo[i]);
}
static void spawn_stage_fo(const SSrc *src, const uint32_t *key) {      /* as spawn_stage, marked: the stage of a program without a vertex stage */
    Job *j = calloc(1, sizeof *j + (size_t)src->code_len + src->cdata_size + 16);
    uint8_t *d = j->data;
    j->kind = 3; j->cont = -7; memcpy(j->key1, key, 16);
    job_copy_src(j, &d, 1, src);
#ifdef __APPLE__
    if (sw_later(j, -1)) return;
#endif
    EnterCriticalSection(&g_sh_lock);
    job_push_front(j);
    LeaveCriticalSection(&g_sh_lock);
}
/* The barrier (session 9): a frame that is a loading screen (at most 60 draws) is not presented while the workers still have
 * a queued stage, pair library or pipeline: the game leaves its loading screen only when everything handed over is ready.
 * On by default with pipeline libraries (SSBU_VK_BARRIER=0 / =1 forces it). Time-out 20 s, logged loudly. */
static LONG64 g_bar_n, g_bar_tk, g_bar_max, g_bar_timeout;
static void pcache_save_live(LONG64 frame, LONG64 draws);
static void m4_barrier(LONG64 frame, LONG64 draws) {
    static int on = -1;
    pcache_save_live(frame, draws);                /* (amd-fixes) on every path (whole pipelines too, where the barrier below is off) */
    if (on < 0) { const char *e = getenv("SSBU_VK_BARRIER"); on = e ? atoi(e) != 0 : D.has_gpl;
#ifdef __APPLE__
        if (!e && sw_on()) on = 1;                 /* the listed pipelines of what is being loaded */
#endif
    }
#ifdef __APPLE__
    if (g_in_fight) g_sw_load = 0;
#define BAR_S (sw_on() ? 45 : 20)
#define BQ_WAIT ((!sw_on() || g_sw_load) && g_bq_queued - g_bq_done > g_sw_free)
#else
#define BAR_S 20
#define BQ_WAIT (g_bq_queued != g_bq_done)
#endif
    if (!on || draws > 60 || !g_pw_nthread) return;
    /* (Arena) in a rollback match a frame with few draws is the picture after a lite re-run pass, not a loading screen:
     * held here it froze the game up to 1.4 s (lwr_f5_c3_vps_loss, countdown: the shaders handed over at "GO") */
    { int r1_rb_paced(void); if (r1_rb_paced()) return; }
    int save = 0;
    EnterCriticalSection(&g_sh_lock);
    if (g_jq_queued != g_jq_done || BQ_WAIT) {
        LONG64 t0 = tk();
        LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
        /* session 10: a loading screen that waits for the workers anyway (after the boot: frame 300 on) also waits for the
         * part of the preparation that is made into memory (the largest container: the one a fight hands over at "GO"), and
         * while it waits that part has every worker at normal priority */
        int keep = frame >= 300 && g_pk_queued != g_pk_done;
        if (keep) { g_prep_urgent = 1; g_bar_keep_n++; WakeAllConditionVariable(&g_jq_cv); }
        LONG64 d0 = g_jq_done + g_bq_done, tlast = t0;
        while ((g_jq_queued != g_jq_done || BQ_WAIT || (keep && g_pk_queued != g_pk_done)) && tk() - t0 < BAR_S * fq.QuadPart) {
            WD_SLEEP(&g_sh_cv, &g_sh_lock, 20);
            if (tk() - t0 > fq.QuadPart * 15 / 100 && tk() - tlast > fq.QuadPart / 10) {      /* session 11: held longer than 150 ms: the same picture again, with the progress bar, ten times a second */
                LONG64 tot = g_jq_queued + g_bq_queued - d0, dn = g_jq_done + g_bq_done - d0;
                tlast = tk();
                LeaveCriticalSection(&g_sh_lock);
                present_progress(tot > 0 ? (float)dn / (float)tot : 0.0f);
                EnterCriticalSection(&g_sh_lock);
            }
        }
        g_prep_urgent = 0;
        LONG64 dt = tk() - t0;
        if (keep) { g_bar_keep_tk += dt; printf("nvn_vk_barrier: frame %lld: the loading screen also waited for the preparation's containers kept in memory (%.0f ms in all for this frame)\n", (long long)frame, (double)dt * 1000.0 / (double)fq.QuadPart); }
        g_bar_n++; g_bar_tk += dt; if (dt > g_bar_max) g_bar_max = dt;
        if (g_jq_queued != g_jq_done || BQ_WAIT) { g_bar_timeout++; printf("nvn_vk_barrier: TIME-OUT at frame %lld: after 20 s the workers still have %lld + %lld jobs: the frame is presented, pipelines may be made at a draw\n", (long long)frame, (long long)(g_jq_queued - g_jq_done), (long long)(g_bq_queued - g_bq_done)); }
        else if (dt * 10 > fq.QuadPart) printf("nvn_vk_barrier: frame %lld (a loading screen: %lld draws) was held %.0f ms until the workers had finished every queued stage and pipeline\n", (long long)frame, (long long)draws, (double)dt * 1000.0 / (double)fq.QuadPart);
        save = g_pcsave_want && frame >= 300 && !fight_recent();
    }
    LeaveCriticalSection(&g_sh_lock);
    /* session 12: the one place where the live pipeline cache is read out while the game runs: this thread, in a loading screen it holds anyway */
    if (save && InterlockedExchange(&g_pcsave_want, 0)) pcache_save_at(1, 1);
}
/* Session 7. The variants of one code that only a draw decides (integer vertex attributes, integer textures, vertex outputs
 * forced by the fragment stage of the draw) are listed in the code's .var file by the run that first needed them. Here,
 * when the program is handed over (loading), each listed variant is made from its record, so the draw finds it. */
static void variants_known(const SSrc *src, uint64_t hb) {
    char path[300];
    VarRec e[32];
    int n = 0, how;
    size_t pn = 0;
    const VarRec *pv = vkp_get(0x300u | (uint32_t)src->stage, hb, &pn);
    void *jv = NULL;
    if (!pv && vkj_get(0x300u | (uint32_t)src->stage, hb, &jv, &pn)) pv = jv;
    if (pv) { n = (int)(pn / sizeof *pv); if (n > 32) n = 32; memcpy(e, pv, (size_t)n * sizeof *pv); }
    free(jv);
    snprintf(path, sizeof path, "%s/stage/%d_%016llx.var", vkc_dir(), src->stage, (unsigned long long)hb);
    FILE *fp = fopen(path, "rb");
    if (fp) { n += (int)fread(e + n, sizeof e[0], (size_t)(32 - n), fp); fclose(fp); }
    if (!n) return;
    for (int i = 0; i < n; i++) {
        if (e[i].magic != STAGEREC_MAGIC || !(e[i].key[0] | e[i].key[1] | e[i].key[2] | e[i].key[3] | e[i].fo)) continue;
        stage_ensure(src, hb, e[i].key, e[i].fo, &how);
        if (how == 1) { InterlockedIncrement64(&g_w_stages); InterlockedIncrement64(&g_var_known); }
    }
}
#ifdef __APPLE__
static void sw_variants(const SSrc *src);            /* the pipeline list at work: "THE MAC'S LIST" below */
#endif
static int g_pix_ready;
static LONG64 g_pix_ambiguous;
static uint8_t g_pix_announced[1024];
static int pix_find(uint64_t hb, int *files);
static void pix_announce(int f, int why);
static void job_prog(Job *j) {
    static const uint32_t zero[4];
    int how;
    InterlockedIncrement64(&g_w_progs);
    if (!j->prep && g_pix_ready) {                 /* session 10: a program of a container of the game's data: the whole container is announced */
        uint64_t hk[3] = {0, 0, 0};
        int files[4], nf;
        for (int i = 0; i < 3; i++) if (j->has[i]) hk[i] = ssrc_hb(&j->src[i]);
        nf = pix_find(fnv(0xcbf29ce484222325ULL, hk, sizeof hk), files);
        /* only a variation that ONE file holds names its container (run s10n4: 6,693 of 24,042 index entries are variations
         * several files hold; announcing each holder made the title screen wait 15 s for 4,800 variations of containers nobody had loaded) */
        if (nf == 1 && !g_pix_announced[files[0]]) pix_announce(files[0], 1);
        else if (nf > 1) InterlockedIncrement64(&g_pix_ambiguous);
    }
    if (j->has[0] && j->has[1] && !j->prep) spawn_stage(&j->src[1], zero);      /* the preparation puts nothing on the foreground queue */
#ifdef __APPLE__
    for (int i = 0; i < 2; i++) if (j->has[i]) sw_variants(&j->src[i]);
#endif
    if (j->has[2]) {
        VStage *c = stage_ensure(&j->src[2], ssrc_hb(&j->src[2]), zero, 0, &how);
        if (how == 1) InterlockedIncrement64(&g_w_stages);
        if (!g_offline && c->ok && !c->images && c->nsmp <= 32) compute_pipe_ensure(c);
    }
    if (!j->has[0]) {
        if (j->prep && j->has[1]) {                /* (all shaders) a fragment program of a material shader file (nush_walk) */
            VStage *f = stage_ensure(&j->src[1], ssrc_hb(&j->src[1]), zero, 0, &how);
            if (how == 1) InterlockedIncrement64(&g_w_stages);
            if (f->ok) { variants_known(&j->src[1], f->hb); if (D.has_gpl && !g_offline && gpl_sep() && stage_fits_universal(f)) { int lh; stagelib_ensure(f, 0, &lh); } }
        }
        return;
    }
    uint64_t hv = ssrc_hb(&j->src[0]);
    VStage *vs = stage_ensure(&j->src[0], hv, zero, 0, &how), *fs = NULL;
    if (how == 1) InterlockedIncrement64(&g_w_stages);
    if (j->has[1]) { fs = stage_ensure(&j->src[1], ssrc_hb(&j->src[1]), zero, 0, &how); if (how == 1) InterlockedIncrement64(&g_w_stages); }
#ifdef __APPLE__
    if (j->prep != 4) { sw_handed(vs); sw_handed(fs); }
#endif
    if (!vs->ok || (fs && !fs->ok)) return;
    variants_known(&j->src[0], hv);                /* session 7: what earlier runs needed of this code at a draw */
    if (fs) variants_known(&j->src[1], fs->hb);
    if (fs && (fs->in_attr & ~vs->out_attr)) {    /* fragment inputs the vertex code never writes: the variant that declares them */
        vs = stage_ensure(&j->src[0], hv, zero, fs->in_attr & ~vs->out_attr, &how);
        if (how == 1) InterlockedIncrement64(&g_w_stages);
        if (!vs->ok) return;
    }
    if (j->cont) {                                 /* found by the container scan: the pair belongs to that container */
        EnterCriticalSection(&g_sh_lock);
        PairRec *pc = pair_get(vs, fs);
        if (!pc->cont) { pc->cont = (int16_t)j->cont; g_cs_pairs++; }
        cont_learn(pc);
        LeaveCriticalSection(&g_sh_lock);
    }
    if (D.has_gpl && !g_offline && gpl_sep() && !(fs && j->sshade) && stage_fits_universal(vs) && (!fs || stage_fits_universal(fs))) { int lh; stagelib_ensure(vs, 0, &lh); if (fs) stagelib_ensure(fs, 0, &lh); else stagelib_ensure(vs, 1, &lh); }      /* SSBU_VK_GPL=2: a library per stage (a program without a fragment stage: both forms of its vertex stage) */
    else
    if (D.has_gpl && !g_offline && !j->prep) { int lh; pairlib_ensure(vs, fs, 1, fs ? j->sshade : 0, &lh); }      /* session 9: the pair's shaders compiled now, without pass formats; a draw links */
    if (!g_predict || j->prep) return;
    EnterCriticalSection(&g_sh_lock);
    PairRec *pr = pair_get(vs, fs);
    pr->sshade = (uint8_t)j->sshade;
    for (int n = 0; n < 3 && !pr->drawn; n++) {    /* the three signatures most used so far */
        int best = -1;
        for (int i = 0; i < g_nsig; i++) if (!(pr->sigs >> i & 1) && (best < 0 || g_sig[i].uses > g_sig[best].uses)) best = i;
        if (best < 0) break;
        predict_pair(pr, best);
    }
    LeaveCriticalSection(&g_sh_lock);
}
/* (29/12) With the shipped list the look-ahead makes no pipeline of its own: what a draw needs is in the list and was made before
 * the first frame. It only comes near a draw's state (see "Not followed" at the look-ahead): in an online match it made 10 to 20
 * pipelines in the fight that no draw used (pipes.bin, written at a pipeline's first draw, did not grow). One that waits in the background queue is still
 * brought forward; one the list lacks is made at its draw. SSBU_VK_SCANPIPE=2: as before, 0: never one of its own. */
static int g_seed_on;                              /* the shipped list is in use (below) */
static int scan_makes(void) {
    static int m = -1;
    if (m < 0) { const char *e = getenv("SSBU_VK_SCANPIPE"); m = e && *e ? atoi(e) : 1; }
    return m == 2 || (m == 1 && !g_seed_on);
}
static LONG64 g_scan_not;                          /* asked for by the look-ahead and not made (scan_makes) */
static void job_draw(Job *j) {                     /* a draw the look-ahead met whose stages were not all made yet */
    int how;
    VStage *fs = NULL;
    if (j->has[1]) spawn_stage(&j->src[1], j->key1);
    uint64_t hv = ssrc_hb(&j->src[0]);
    VStage *vs = stage_ensure(&j->src[0], hv, j->key0, 0, &how);
    if (how == 1) InterlockedIncrement64(&g_w_stages);
    if (j->has[1]) { fs = stage_ensure(&j->src[1], ssrc_hb(&j->src[1]), j->key1, 0, &how); if (how == 1) InterlockedIncrement64(&g_w_stages); if (!fs->ok) return; }
    if (!vs->ok) return;
    if (fs && (fs->in_attr & ~vs->out_attr)) { vs = stage_ensure(&j->src[0], hv, j->key0, fs->in_attr & ~vs->out_attr, &how); if (how == 1) InterlockedIncrement64(&g_w_stages); if (!vs->ok) return; }
    if (!D.has_eds3 || !D.has_vids) return;        /* the key holds blend state (or, V_novids, the vertex layout) the look-ahead does not follow */
    PKey k = j->k;
    k.vs = vs->id; k.fs = fs ? fs->id : 0;
    uint64_t h = fnv(0xcbf29ce484222325ULL, &k, sizeof k);
    int mine = 0;
    EnterCriticalSection(&g_sh_lock);
    Pipe *p = pipe_find(&k, h);
    if (!p) { if (scan_makes()) { p = pipe_new(&k, vs, fs, h, 1); mine = 1; } else g_scan_not++; } else if (p->state == 0) { p->state = 1; mine = 1; }
    LeaveCriticalSection(&g_sh_lock);
    if (mine) { pipe_build(p); InterlockedIncrement64(&g_w_pipes); }
}
static int cont_walk(uint64_t base, uint64_t size, int tag, int *njobs, uint64_t obase);
static LONG64 g_cs_vars, g_cs_jobs, g_cs_tk;
/* ---- Session 10: the INDEX of the game's containers (made by the preparation thread in the first seconds of a run, no
 * translation: hashing only). Every stage code of every container file -> its file; and the first 1024 bytes of each file's
 * lowest graphics code -> its file. With it a container is ANNOUNCED whole (its file read from disk, every variation queued
 * for the workers, the loading barrier waits) as soon as the game shows any sign of it: (a) it lays a pool over the code
 * (loading; nvn_front_pool_made) or (b) it hands over ONE of its programs. Unlike the container scan this does not need the
 * container's header to be found in the game's memory (run s10n2: the searches around the programs handed over in the
 * fight all failed or were given up at their time budget, and those programs came one by one, in the fight). */
typedef struct { uint64_t hb; uint16_t file; } PixEnt;
static PixEnt g_pix[1 << 18];
static uint64_t g_pix_pool[1024], g_pix_lo;
static uint8_t g_pix_announced[1024];
static int g_pix_cur, g_pix_ready;
static LONG64 g_pix_shared, g_cs_skipped;
static LONG64 g_pix_n, g_pix_ann_pool, g_pix_ann_prog, g_pix_ann_vars, g_pix_ann_fight, g_pix_pool_hit, g_pix_pool_miss;
static char g_prep_dir[240];
static void pix_add(uint64_t hb, int file) {       /* the preparation thread only, before g_pix_ready */
    unsigned i = (unsigned)(hb * 0x9E3779B97F4A7C15ull >> 46);
    int same = 0;
    if (!hb) return;
    for (int n = 0; n < 4096; n++, i = (i + 1) & ((1u << 18) - 1)) {      /* the same variation in several files: up to 4 of them are kept */
        if (g_pix[i].hb == hb) { if (g_pix[i].file == file || ++same >= 4) return; continue; }
        if (!g_pix[i].hb) { g_pix[i].hb = hb; g_pix[i].file = (uint16_t)file; g_pix_n++; if (same) g_pix_shared++; return; }
    }
}
static int pix_find(uint64_t hb, int *files) {     /* any thread: the container files (at most 4) that hold this variation; returns their count */
    unsigned i = (unsigned)(hb * 0x9E3779B97F4A7C15ull >> 46);
    int nf = 0;
    if (!g_pix_ready || !hb) return 0;
    for (int n = 0; n < 4096 && nf < 4; n++, i = (i + 1) & ((1u << 18) - 1)) { if (g_pix[i].hb == hb) files[nf++] = g_pix[i].file; else if (!g_pix[i].hb) break; }
    return nf;
}
typedef struct { char name[40]; uint32_t size; uint8_t layout /* a layout archive's container ("...ArchiveShader...") */, late /* its pool was laid inside a fight (this run or an earlier one) */; } PrepFile;
static PrepFile g_prep_file[1024];
/* A worker: container file `f` is read and every variation goes to the background queue (the barrier and the callers of
 * nvnProgramSetShaders outside a fight wait for that queue). why: 0 a pool was laid over its code, 1 one of its programs was handed over. */
static void pix_announce(int f, int why) {
    char path[400];
    if (f < 0 || f >= 1024) return;
    EnterCriticalSection(&g_sh_lock);
    int was = g_pix_announced[f];
    g_pix_announced[f] = 1;
    LeaveCriticalSection(&g_sh_lock);
    if (was) return;
    snprintf(path, sizeof path, "%s/%s", g_prep_dir, g_prep_file[f].name);
    FILE *fp = fopen(path, "rb");
    if (!fp) return;
    size_t n = g_prep_file[f].size;
    uint8_t *raw = malloc(n + 128), *buf = raw ? raw + 16 : NULL;
    int nj = 0, nv = -1;
    if (buf && fread(buf, 1, n, fp) == n) nv = cont_walk((uint64_t)(uintptr_t)buf, (uint64_t)n, -4, &nj, 0);
    free(raw);
    fclose(fp);
    InterlockedIncrement64(why ? &g_pix_ann_prog : &g_pix_ann_pool); InterlockedAdd64(&g_pix_ann_vars, nv > 0 ? nv : 0);
    if (g_in_fight) InterlockedIncrement64(&g_pix_ann_fight);
    if (g_in_fight && !g_prep_file[f].late) {       /* session 11: a pool laid inside a fight: remembered, so that the next start prepares this file first */
        g_prep_file[f].late = 1;
        EnterCriticalSection(&g_sh_lock);
        FILE *lf = fopen(vkc_file("late_containers.txt"), "ab");
        if (lf) { fprintf(lf, "%s\n", g_prep_file[f].name); fclose(lf); }
        LeaveCriticalSection(&g_sh_lock);
    }
    printf("nvn_vk_prep: container file %s (%u KB, %d variations) ANNOUNCED at frame %lld (%s) because %s: every variation queued for the workers\n", g_prep_file[f].name, (unsigned)(n >> 10), nv, (long long)nvn_front_frame_next(),
           g_in_fight ? "IN A FIGHT" : "no fight", why ? "the game handed over one of its programs" : "the game laid a pool over its code");
    fflush(stdout);
}
static void job_scan(Job *j) {                     /* session 7: a container met by the game's thread, walked here on its copy */
    LONG64 t0 = tk();
    int njobs = 0, nvar = cont_walk(j->cbase, j->csize, j->cont, &njobs, j->cobase);
    InterlockedAdd64(&g_cs_vars, nvar > 0 ? nvar : 0); InterlockedAdd64(&g_cs_jobs, njobs); InterlockedAdd64(&g_cs_tk, tk() - t0);
    if (nvar < 0) { printf("nvn_vk_cscan: container #%d (%llu KB, copied from %llx): NOT UNDERSTOOD (no grsc block or variation array out of the file)\n", j->cont - 1, (unsigned long long)(j->csize >> 10), (unsigned long long)j->cobase); fflush(stdout); }
    free((void *)(uintptr_t)j->cbase);
}
/* Session 10, the preparation's variation job in its normal form (prep == 2, "to the cache"): each stage is translated
 * (record + SPIR-V on disk), its library is compiled (into the driver's pipeline cache) and BOTH are destroyed again: nothing
 * stays in memory (measured, run s10n1: 9,324 stage libraries kept = 4.5 GB more private memory on NVIDIA; the game has about
 * 25,000 stage variants). When the game later hands the container over, each stage is a record read and its library a hit
 * of the pipeline cache. A code the game has handed over itself is left to that path. Compute stages are few: made and kept. */
typedef struct { uint64_t key; uint32_t in_attr, out_attr; int ok, done; } PrepSt;
static PrepSt g_prep_st[1 << 17];
static LONG64 g_prep_stages, g_prep_fromrec, g_prep_dup, g_prep_had, g_prep_libs, g_prep_tr_tk, g_prep_lib_tk;
/* (amd-shader-prep) vk: the variant key asked for (zero: the variant of a draw without integer attributes / textures; the seed
 * list asks for others, prep_seed_variants) */
static PrepSt prep_stage_k(const SSrc *src, const uint32_t *vk, uint32_t fo, int alone) {
    static const uint32_t zero[4];
    PrepSt r;
    uint64_t hb = ssrc_hb(src), key = fnv(fnv(hb, &fo, 4), &src->stage, 4);
    if (!vk) vk = zero;
    if (memcmp(vk, zero, 16)) key = fnv(key, vk, 16);
    key = key * 2 + (uint64_t)(alone != 0);
    VStage *busy = NULL, *v;
    unsigned i = (unsigned)(key * 0x9E3779B97F4A7C15ull >> 47);
    int how;
    memset(&r, 0, sizeof r);
    if (!key) key = 2;
    EnterCriticalSection(&g_sh_lock);
    v = vstage_find(hb, src->stage, src->code_len, vk, fo, &busy);
    if (!v && !busy) {
        for (;; i = (i + 1) & ((1u << 17) - 1)) {
            if (g_prep_st[i].key == key) { while (!g_prep_st[i].done) WD_SLEEP(&g_sh_cv, &g_sh_lock, INFINITE); r = g_prep_st[i]; g_prep_dup++; LeaveCriticalSection(&g_sh_lock); return r; }
            if (!g_prep_st[i].key) { g_prep_st[i].key = key; break; }
        }
    }
    LeaveCriticalSection(&g_sh_lock);
    if (v || busy) {                               /* the game handed this code over itself */
        v = stage_ensure(src, hb, vk, fo, &how);
        r.ok = v->ok; r.in_attr = v->in_attr; r.out_attr = v->out_attr; r.done = 1;
        InterlockedIncrement64(&g_prep_had);
        return r;
    }
    VStage *t = calloc(1, sizeof *t);
    LONG64 t0 = tk();
    t->hb = hb; t->stage = src->stage; t->code_len = src->code_len; t->fo = fo; t->state = 1; t->temp = 1; memcpy(t->key, vk, 16);
    int nomod = prep_nomod(t);
#ifdef __APPLE__
    if (mod_later(src->stage)) nomod = 1;
#endif
    vstage_build(t, src);
    LONG64 t1 = tk();
    InterlockedIncrement64(&g_prep_stages); if (t->from_rec) InterlockedIncrement64(&g_prep_fromrec);
    InterlockedAdd64(&g_prep_tr_tk, t1 - t0);
    if (t->ok && D.has_gpl && gpl_sep() && stage_fits_universal(t)) {
        int lh;
        stagelib_ensure(t, 0, &lh); InterlockedIncrement64(&g_prep_libs);
        if (alone) { stagelib_ensure(t, 1, &lh); InterlockedIncrement64(&g_prep_libs); }
        InterlockedAdd64(&g_prep_lib_tk, tk() - t1);
    }
    if (t->lib) vkDestroyPipeline(V.device, t->lib, NULL);
    if (t->lib2) vkDestroyPipeline(V.device, t->lib2, NULL);
    if (t->mod && !nomod) vkDestroyShaderModule(V.device, t->mod, NULL);      /* nomod: no module was made (a marker value) */
    r.key = key; r.ok = t->ok; r.in_attr = t->in_attr; r.out_attr = t->out_attr; r.done = 1;
    free(t);
    EnterCriticalSection(&g_sh_lock);
    g_prep_st[i] = r;
    WakeAllConditionVariable(&g_sh_cv);
    LeaveCriticalSection(&g_sh_lock);
    return r;
}
static PrepSt prep_stage(const SSrc *src, uint32_t fo, int alone) { return prep_stage_k(src, NULL, fo, alone); }
static void prep_seed_variants(const SSrc *src);
static void job_prep(Job *j) {
    static const uint32_t zero[4];
    if (j->has[2]) {
        int how;
        VStage *c = stage_ensure(&j->src[2], ssrc_hb(&j->src[2]), zero, 0, &how);
        if (c->ok && !c->images && c->nsmp <= 32) compute_pipe_ensure(c);
    }
    if (j->sshade == 0x4853554E) {                 /* (all shaders) a program of a material shader file (nush_walk): its partner is not known here */
        int s = j->has[0] ? 0 : 1;
        if (!j->has[s]) return;
        prep_stage(&j->src[s], 0, 0);
        if (!s && D.has_gpl) prep_stage(&j->src[0], 0, 1);
        prep_seed_variants(&j->src[s]);
        return;
    }
    if (!j->has[0]) return;
    PrepSt vs = prep_stage(&j->src[0], 0, !j->has[1]), fs;
    memset(&fs, 0, sizeof fs);
    if (j->has[1]) fs = prep_stage(&j->src[1], 0, 0);
    if (vs.ok && fs.ok && (fs.in_attr & ~vs.out_attr)) prep_stage(&j->src[0], fs.in_attr & ~vs.out_attr, 0);      /* fragment inputs the vertex code never writes: the variant that declares them */
    prep_seed_variants(&j->src[0]);                /* (amd-shader-prep) the other variants of these codes that the seed list names */
    if (j->has[1]) prep_seed_variants(&j->src[1]);
}
/* ---------------------------------------------------------------- (amd-shader-prep) THE SEED LIST: pipes_seed.bin
 * pipes.bin names the pipelines a draw on THIS PC used (keys + stage variant hashes). A first run has none, and on a device
 * without pipeline libraries (AMD: whole pipelines) every pipeline is then compiled at its first draw (~180 ms each on an
 * RX 6750 XT). The seed is a list of the same kind made by us from our own test runs and shipped beside the exe: keys and
 * hashes only, no game content. It is portable between GPUs and versions of ours because it names each stage by
 *   hp   the hash of its code and constants alone (ssrc_hpre: no MX_VK_VERSION, no resolution-scale part),
 *   key  the canonical variant key (collected with the A2B10G10R10 SNORM decode ON, so the decode bits an AMD GPU needs are
 *        there; a GPU without the decode drops them at load),
 *   fo   the forced outputs,
 * and holds the pass formats as on a GPU with 24-bit depth (mapped at load to what this GPU uses: D32 on AMD). Keys hold no
 * blend state or vertex layout, so the list serves only GPUs with extended dynamic state 3 and dynamic vertex input (an AMD
 * RX 6000 / 7000 / 9000 on AMD's driver has both); elsewhere it is not read.
 * At start each entry becomes a pipes.bin record of this device and is merged into the prewarm (pw_main). On a first run
 * the stage records do not exist yet: those entries fail at start; the preparation (prep_main, which now also runs without
 * libraries) translates every stage of the game's data, the variants the seed names included (prep_seed_variants), and then
 * makes the seed's pipelines on the workers (seed_after_prep) before the first-run screen ends. The player's own pipes.bin
 * is never written from the seed.
 *   SSBU_VK_SEED = 0 off | 1 on (default where pipeline libraries are not in use) | <file> another file (on)
 *   SSBU_VK_SEED_OUT = <file>: collection: every pipeline a draw or dispatch uses first in this run is appended (tools/vk/
 *     seed_collect.py merges the files of several runs into pipes_seed.bin). Run it with an empty SSBU_VK_CACHE,
 *     SSBU_VK_PREWARM=0 and SSBU_VK_SNORM_EMU=1: a stage made from a record without its code has no hp and is not collected. */
#define SEED_MAGIC 0x44454553u                     /* "SEED" */
#define SEED_VERSION 1
enum { SEED_F_SNORM = 1, SEED_F_D24 = 2, SEED_F_EDS3 = 4, SEED_F_VIDS = 8 };
typedef struct { uint32_t magic, version, pkey_size, flags; } SeedHdr;
typedef struct { uint64_t hp; uint32_t key[4], fo; int32_t stage; } SeedStage;
typedef struct { uint32_t compute, has_fs; SeedStage vs, fs; PKey k; } SeedRec;
static PipeRec *g_seed_pr;                          /* the seed as records of this device (kept for seed_after_prep) */
static uint32_t g_seed_id;                          /* (all shaders) the list's own hash: part of the preparation's marker, a new list is prepared */
static int g_seed_link;                            /* the list is read for its links only (seed_link_all); g_seed_on stays 0 */
static int g_seed_n, g_seed_on, g_seed_late;        /* late: (amd-start-hold) not merged into the start-up prewarm (seed_late_mode) */
static SeedStage *g_seed_var;                       /* the variants it names with a key or forced outputs, sorted by hp (prep_seed_variants) */
static int g_seed_nvar;
static LONG64 g_seed_made, g_seed_had, g_seed_missing, g_seed_varmade, g_seed_out_n, g_seed_out_skip;
static uint32_t seed_flags_here(void) {
    int ex, dec;
    uint32_t f = 0;
    if (vfmt_snorm_emu()) f |= SEED_F_SNORM;
    if (tex_vkfmt(0x33, &ex, &dec) == VK_FORMAT_X8_D24_UNORM_PACK32 && tex_vkfmt(0x35, &ex, &dec) == VK_FORMAT_D24_UNORM_S8_UINT) f |= SEED_F_D24;
    if (D.has_eds3) f |= SEED_F_EDS3;
    if (D.has_vids) f |= SEED_F_VIDS;
    return f;
}
static void seed_stage_of(SeedStage *o, const VStage *v) { memset(o, 0, sizeof *o); o->hp = v->hp; memcpy(o->key, v->key, 16); o->fo = v->fo; o->stage = v->stage; }
static void seed_out(const PKey *k, const VStage *vs, const VStage *fs, int compute) {      /* render thread: a pipeline's first use */
    static int on = -1;
    static char path[260];
    if (on < 0) { const char *e = getenv("SSBU_VK_SEED_OUT"); on = e && e[0]; if (on) snprintf(path, sizeof path, "%s", e); }
    if (!on) return;
    if (!vs || !vs->hp || vs->stage < 0 || (fs && !fs->hp)) { g_seed_out_skip++; return; }      /* no code hash (a stage from a record, an internal stage): not collected */
    SeedRec r;
    memset(&r, 0, sizeof r);
    r.compute = (uint32_t)compute; r.has_fs = fs != NULL;
#ifdef __APPLE__
    {   int debug_match_setups(void);              /* a match was set up (SSBU_DEBUG_MATCH) */
        if (debug_match_setups() || g_in_fight || fight_recent()) r.compute |= 2; }      /* THE MAC'S LIST: first used by a match, not by the menus */
#endif
    seed_stage_of(&r.vs, vs);
    if (fs) seed_stage_of(&r.fs, fs);
    if (k) { r.k = *k; r.k.vs = r.k.fs = 0; }
    FILE *fp = fopen(path, "ab");
    if (!fp) return;
    _fseeki64(fp, 0, SEEK_END);
    if (_ftelli64(fp) == 0) { SeedHdr h = {SEED_MAGIC, SEED_VERSION, (uint32_t)sizeof(PKey), seed_flags_here()}; fwrite(&h, 1, sizeof h, fp); }
    fwrite(&r, 1, sizeof r, fp);
    fclose(fp);
    g_seed_out_n++;
}
#ifdef __APPLE__
/* THE MAC'S LIST, the collection: also the code of every stage the game handed over or announced (<file>.codes, 8 bytes
 * each; tools/vk/seed_mac.py): how often a pipeline is drawn WHEN its stages are there. */
static void seed_codes(const Job *j) {
    static int on = -1; static char path[300]; static uint64_t seen[1 << 16]; static int n;
    if (on < 0) { const char *e = getenv("SSBU_VK_SEED_OUT"); if (e && e[0]) snprintf(path, sizeof path, "%s.codes", e); on = e && e[0]; }
    if (!on || (j->kind != 0 && j->kind != 3)) return;
    for (int i = 0; i < 2; i++) if (j->has[i]) {
        uint64_t h = ssrc_hpre(&j->src[i]);
        unsigned k = (unsigned)(h >> 48);
        EnterCriticalSection(&g_sh_lock);
        while (seen[k] && seen[k] != h) k = (k + 1) & 65535;
        if (!seen[k] && n < 60000) { seen[k] = h; n++; FILE *fp = fopen(path, "ab"); if (fp) { fwrite(&h, 1, 8, fp); fclose(fp); } }
        LeaveCriticalSection(&g_sh_lock);
    }
}
#endif
static int seedvar_cmp(const void *a, const void *b) { const SeedStage *x = a, *y = b; return x->hp < y->hp ? -1 : x->hp > y->hp ? 1 : memcmp(x, y, sizeof *x); }
static uint64_t seed_vh(SeedStage *st, int snorm_here) {      /* the variant hash on this device (st's key normalised in place) */
    if (st->stage == 0 && !snorm_here) st->key[0] &= 0xffffu;      /* bits 16 + n: attribute n decoded from A2B10G10R10 SNORM (this GPU fetches it as it is) */
    return fnv(fnv(hb_fin(st->hp, st->stage), st->key, 16), &st->fo, 4);
}
/* (amd-start-hold, 0.2.67) WHERE THE SEED'S PIPELINES ARE MADE. Until 0.2.66 they were merged into the start-up prewarm
 * (pw_main part 1) at EVERY start. Part 1 runs before a worker takes anything else, so on an AMD RX 6750 XT (a whole
 * pipeline ~180 ms, little help from the pipeline cache) the 10 workers spent ~2 minutes on the 4821 pipelines while the
 * LOADING SHADERS work (shader_load = start) and the programs the game hands over waited: "1 of 521 containers read, 0 of
 * 1348 done" for minutes, the game's main thread held 30 s in each nvnProgramSetShaders, the Kirby screen at 0 %.
 *   SSBU_VK_SEED_LATE = 0  as before: merged into the start-up prewarm
 *                       1  (default, where the preparation runs) not merged: a first run makes them after the preparation
 *                          (seed_after_prep, as before); a PREPARED start (the marker: the preparation of this driver made
 *                          them, the driver's own cache holds them) queues them behind the start's shader loading, as
 *                          background work of the preparation queue (half the workers, below normal priority, paused near a
 *                          fight); a draw that needs one first makes it itself, as any pipeline
 *                       2  as 1, but a prepared start does not make them ahead at all (each at its first draw)
 *                       3  (all shaders, 27/12; the default) as 1, but a PREPARED start with shader_load = start makes them
 *                          before the game's first frame, behind LOADING SHADERS, on every worker: from the kept binaries.
 *                          The list now holds every pipeline OpenSmash knows (tools/vk/seed_from_opensmash.py), so nothing
 *                          is left to make in a match
 * Without the preparation (SSBU_VK_PREP=0, SSBU_VK_HANDOVER=0) nothing else would make them: merged as before. */
static int prep_planned(void) {                     /* prep_start's decision (on && g_m4_on), before it runs */
    const char *e = getenv("SSBU_VK_PREP");
    int whole_on = !(getenv("SSBU_VK_PREP_WHOLE") && !atoi(getenv("SSBU_VK_PREP_WHOLE")));
    int on = e ? atoi(e) != 0 : D.has_gpl ? gpl_sep() : whole_on;
    return on && !(getenv("SSBU_VK_HANDOVER") && !atoi(getenv("SSBU_VK_HANDOVER")));
}
static int seed_late_mode(void) {
    const char *e = getenv("SSBU_VK_SEED_LATE");
    int m = e && e[0] ? atoi(e) : 3;
    return m < 0 || m > 3 ? 3 : m;
}
#ifdef __APPLE__
/* THE MAC'S LIST. On Windows the list's pipelines are made after the preparation; whole pipelines through Metal take about
 * 0.3 s each, a fight uses some 450 (300 of them in every fight), so here the ones the game is about to need go first. The
 * list says which pipelines the menus use. As soon as both stages of an entry are handed over, its pipeline is queued: one
 * of the menus in the job queue (the game's thread waits for it), one of a fight in the background queue: made while the
 * player is in the menus, and what is left is waited for in the loading screen of a fight (m4_barrier; g_sw_load: something
 * of a fighter or a stage was handed over). A program the list does not name goes behind everything else and nobody waits
 * for it. Made pipelines are recorded in pipes.bin, so that later starts have them from the pipeline cache.
 * Behind that, outside fights, the preparation makes the rest of the list: first what most of our runs used (the menus, the
 * fight's own screen, common effects), then the other fighters and stages, then the programs nobody named (their text only).
 * SeedRec.compute: bit 0 a compute stage, bit 1 not used in the menus, bits 8-15 its share of the runs in percent, bits 16-23
 * the same of the runs in which both its stages were handed over (tools/vk/seed_mac.py). */
#define SW_COMMON 30
#define SW_MOST 85
#define SW_GIVEN 30
typedef struct { uint64_t hp; uint32_t share, menu; } SwCode;
static int *g_sw_i[2]; static uint8_t *g_sw_q /* 1 queued behind, 2 queued in front */, *g_sw_share, *g_sw_fight; static SwCode *g_sw_hp; static int g_sw_nhp;      /* entries by vertex / fragment stage; the codes it names, sorted */
static volatile int g_sw_round;                    /* macOS prep: 0..2 = sw_on() rounds, 3 = done */
static LONG64 g_sw_nst, g_sw_n, g_sw_later; static int g_sw_min = SW_MOST;      /* the preparation makes the pipelines with this share now */
static volatile LONG g_sw_load; static int g_sw_cap = 1;      /* workers for the list behind the menus */
static struct Job *g_sw_last_head, *g_sw_last_tail; static int g_sw_last_open;      /* programs nobody named, kept until the preparation has made the list (sw_last) */
static __thread int t_sw_behind;                   /* this worker runs a job of the preparation */
static int sw_cmp0(const void *a, const void *b) { uint64_t x = g_seed_pr[*(const int *)a].vs_h, y = g_seed_pr[*(const int *)b].vs_h; return x < y ? -1 : x > y; }
static int sw_cmp1(const void *a, const void *b) { uint64_t x = g_seed_pr[*(const int *)a].fs_h, y = g_seed_pr[*(const int *)b].fs_h; return x < y ? -1 : x > y; }
static int sw_cmph(const void *a, const void *b) { const SwCode *x = a, *y = b; return x->hp < y->hp ? -1 : x->hp > y->hp ? 1 : 0; }
static void sw_open(void) {                        /* seed_load, before the workers */
    const char *e = getenv("SSBU_VK_SEED_FIRST");      /* 0: the list only in the background */
    if (e && e[0] == '0') return;
    int *a = malloc((size_t)g_seed_n * sizeof *a), *b = malloc((size_t)g_seed_n * sizeof *b);
    g_sw_q = calloc((size_t)g_seed_n + 1, 1);
    if (!a || !b || !g_sw_q) { free(a); free(b); return; }
    for (int i = 0; i < g_seed_n; i++) a[i] = b[i] = i;
    qsort(a, (size_t)g_seed_n, sizeof *a, sw_cmp0); qsort(b, (size_t)g_seed_n, sizeof *b, sw_cmp1);
    qsort(g_sw_hp, (size_t)g_sw_nhp, sizeof *g_sw_hp, sw_cmph);
    {   int k = 0;
        for (int i = 0; i < g_sw_nhp; i++) if (!k || g_sw_hp[k - 1].hp != g_sw_hp[i].hp) g_sw_hp[k++] = g_sw_hp[i]; else { if (g_sw_hp[i].share > g_sw_hp[k - 1].share) g_sw_hp[k - 1].share = g_sw_hp[i].share; g_sw_hp[k - 1].menu |= g_sw_hp[i].menu; }
        g_sw_nhp = k; }
    g_sw_i[1] = b; g_sw_i[0] = a;
    g_sw_last_open = 1;
}
static int sw_named(uint64_t hp) {                  /* 1 + its largest share, 0: not in the list */
    SwCode k = {hp, 0, 0}, *c = bsearch(&k, g_sw_hp, (size_t)g_sw_nhp, sizeof k, sw_cmph);
    return c ? 1 + (int)c->share : 0;
}
static int sw_on(void) { return g_sw_i[0] != NULL; }
static int sw_min(void) { return g_sw_min; }
static int sw_job_named(const SSrc *src, const int *has) {      /* the same for a program */
    int n = -1;
    for (int i = 0; i < 3; i++) if (has[i]) { int k = sw_named(ssrc_hpre(&src[i])); if (n < 0 || (g_sw_min ? k < n : k > n)) n = k; }      /* first the programs with both stages in the list; at the end also a stage that is drawn with another program's */
    return n < 0 ? 0 : n;
}
static int sw_job_class(const SSrc *src, const int *has) {      /* 2 the menus use it, 1 a fight does, 0 not in the list */
    int n = 0;
    for (int i = 0; i < 3; i++) if (has[i]) { SwCode k = {ssrc_hpre(&src[i]), 0, 0}, *c = bsearch(&k, g_sw_hp, (size_t)g_sw_nhp, sizeof k, sw_cmph); if (c && n < 1 + (int)c->menu) n = 1 + (int)c->menu; }
    return n;
}
static void sw_queue(int i, int behind) {          /* g_sh_lock held: both stages of entry i are there */
    if (g_prep_only && pcs_plan_on()) return;      /* nobody plays: the whole list part by part after the translation (seed_after_prep) */
    if (g_sw_fight[i] == 2 && !behind) { behind = 1; if (g_sw_share[i] < g_sw_min) g_sw_share[i] = 100; }      /* its stages are there, but most fights with them never draw it: made behind, nobody waits */
    if (g_sw_q[i] >= (behind ? 1 : 2) || (behind && g_sw_share[i] < g_sw_min)) return;
    Job *j = calloc(1, sizeof *j);
    g_sw_q[i] = behind ? 1 : 2; g_sw_n++;
    j->kind = 9; j->cont = i;
    if (behind) { j->prep = 2; job_push_prep(j); }
    else if (g_sw_fight[i]) { if (g_sw_share[i] < SW_COMMON && nvn_front_frame_next() >= 300) g_sw_load = 1; job_push_bg(j); }      /* (the start hands over programs of single fighters too) */
    else job_push(j);
}
static void sw_stage_made(const VStage *v) {       /* g_sh_lock held: v can be drawn with from now on, or the game handed it over */
    if (!g_sw_i[0] || v->stage == 5) return;
    int w = v->stage == 1, lo = 0, hi = g_seed_n;
    const int *ix = g_sw_i[w];
#define SW_H(i) (w ? g_seed_pr[ix[i]].fs_h : g_seed_pr[ix[i]].vs_h)
    while (lo < hi) { int m = (lo + hi) / 2; if (SW_H(m) < v->h) lo = m + 1; else hi = m; }
    int hit = lo < g_seed_n && SW_H(lo) == v->h;
    for (; lo < g_seed_n && SW_H(lo) == v->h; lo++) {
        const PipeRec *r = &g_seed_pr[ix[lo]];
        if (r->compute || (w ? !pw_stage_find(0, r->vs_h) : r->fs_h && !pw_stage_find(1, r->fs_h))) continue;
        sw_queue(ix[lo], t_sw_behind);
    }
    if (hit && !v->sw_named) { ((VStage *)v)->sw_named = 1; g_sw_nst++; }      /* a stage the list names is made: what mac_plan_share counts */
#undef SW_H
}
static void sw_handed(const VStage *v) {           /* a worker, after a program of the game: its stages may have been there already */
    if (!g_sw_i[0] || !v || !v->ok) return;
    EnterCriticalSection(&g_sh_lock);
    sw_stage_made(v);
    LeaveCriticalSection(&g_sh_lock);
}
static void sw_rest(int share) {                   /* the preparation's thread: from here on the entries with this share */
    if (!g_sw_i[0]) return;
    EnterCriticalSection(&g_sh_lock);
    g_sw_min = share;
    for (int i = 0; i < g_seed_n; i++) {
        const PipeRec *r = &g_seed_pr[i];
        if (!g_sw_q[i] && !r->compute && pw_stage_find(0, r->vs_h) && (!r->fs_h || pw_stage_find(1, r->fs_h))) sw_queue(i, 1);
    }
    LeaveCriticalSection(&g_sh_lock);
}
static void sw_last(void) {                        /* the preparation's thread, after the list: the programs nobody named */
    EnterCriticalSection(&g_sh_lock);
    g_sw_last_open = 0;
    for (Job *j = g_sw_last_head, *n; j; j = n) { n = j->next; job_push_prep(j); }
    g_sw_last_head = g_sw_last_tail = NULL;
    LeaveCriticalSection(&g_sh_lock);
}
static void sw_variants(const SSrc *src) {         /* a worker: the variants of this code that the list names */
    if (!g_sw_i[0]) return;
    uint64_t hp = ssrc_hpre(src), hb = hb_fin(hp, src->stage);
    int lo = 0, hi = g_seed_nvar, how;
    while (lo < hi) { int m = (lo + hi) / 2; if (g_seed_var[m].hp < hp) lo = m + 1; else hi = m; }
    for (; lo < g_seed_nvar && g_seed_var[lo].hp == hp; lo++) if (g_seed_var[lo].stage == src->stage) stage_ensure(src, hb, g_seed_var[lo].key, g_seed_var[lo].fo, &how);
}
static int sw_first(int who, const SSrc *src) {    /* a compute program met for the first time by the game's side (0) or the preparation (1) */
    static uint64_t seen[2][256]; static int n[2];
    uint64_t hp = ssrc_hpre(src);
    int i = 0, mine = 0;
    EnterCriticalSection(&g_sh_lock);
    while (i < n[who] && seen[who][i] != hp) i++;
    if (i == n[who]) { mine = 1; if (i < 256) seen[who][n[who]++] = hp; }
    LeaveCriticalSection(&g_sh_lock);
    return mine;
}
/* A worker took a program of the game (bg: 1 from the background queue, 0 from the job queue), or the game's own thread is about
 * to queue it (-1; not in a fight, where that thread does nothing extra): 1 when it was put where it belongs instead. */
static int sw_later(Job *j, int bg) {
    if (!g_sw_i[0] || j->prep || j->later || (bg < 0 && fight_recent())) return 0;
    j->later = 1;
    int c = sw_job_class(j->src, j->has), once = j->has[2] && !j->has[0] && !j->has[1];
    if (c == 1 && once) c = 2;                     /* a dispatch cannot be left out: waited for wherever it is handed over */
    if (once) {                                    /* the game hands the same compute program over in many objects: one job for all (each held a worker, up to 6 s) */
        if (!sw_first(0, &j->src[2])) {
            EnterCriticalSection(&g_sh_lock);
            if (bg > 0) g_bq_done++; else if (!bg) g_jq_done++;
            WakeAllConditionVariable(&g_sh_cv);
            LeaveCriticalSection(&g_sh_lock);
            free(j); return 1;
        }
    }
    if (c == 1 && bg > 0) j->prep = 3;
    if (c == 2 || (c == 1 && bg > 0)) return 0;
    EnterCriticalSection(&g_sh_lock);
    g_sw_later++;
    j->prep = c ? 3 : 4;                           /* (neither puts its second stage on the job queue) */
    if (!c && once) { j->later = 2; g_sw_free++; job_push_bg(j); }      /* a compute program no run used: made now all the same, but nobody waits for it */
    else if (c) job_push_bg(j); else if (g_sw_last_open) { j->next = NULL; if (g_sw_last_tail) g_sw_last_tail->next = j; else g_sw_last_head = j; g_sw_last_tail = j; } else job_push_prep(j);
    if (bg > 0) g_bq_done++; else if (!bg) g_jq_done++;
    WakeAllConditionVariable(&g_sh_cv);
    LeaveCriticalSection(&g_sh_lock);
    return 1;
}
#endif
/* prewarm_start, before the workers: the seed's entries as pipes.bin records of this device, appended to g_pw_rec; the
 * caller sorts and removes the duplicates. */
/* (29/12) WITH PIPELINE LIBRARIES (NVIDIA) every shader is in memory before the first frame, but the link of a pair's libraries was made at
 * its first draw, also in a fight: 7 in a match on a stage not played before. Now the list's pairs are linked behind the loading screen too,
 * on the workers, once the libraries are there (seed_link_all). A pair whose stages are not in memory, or whose link the driver refuses, is
 * linked at its draw as before. SSBU_VK_SEED_LINK=0: none, as before. */
static int seed_link_on(void) {
    const char *e = getenv("SSBU_VK_SEED_LINK");
    return D.has_gpl && gpl_sep() && !gpl_opt_on() && !g_offline && !(e && e[0] && !atoi(e));
}
static void seed_load(void) {
    const char *e = getenv("SSBU_VK_SEED");
    char path[300];
    int links = !(e && e[0]) && seed_link_on(), want = e && e[0] ? strcmp(e, "0") != 0 : !D.has_gpl || links;
    if (getenv("SSBU_VK_SEED_OUT") && getenv("SSBU_VK_SEED_OUT")[0] && !(e && e[0])) want = 0;      /* a collection run reads no seed (its stages would come from records: no code hash) */
    if (!want) { printf("nvn_vk_seed: the shipped pipeline list is not read (%s)\n", e && e[0] ? "SSBU_VK_SEED=0" : D.has_gpl ? "pipeline libraries are in use: a draw links" : "SSBU_VK_SEED_OUT: a collection run"); return; }
    if (e && e[0] && strcmp(e, "1")) snprintf(path, sizeof path, "%s", e);
    else {
        char exe[MAX_PATH]; GetModuleFileNameA(NULL, exe, MAX_PATH);
        char *sl = strrchr(exe, '\\'); if (sl) sl[1] = 0;
#ifdef __APPLE__
        snprintf(path, sizeof path, "%spipes_seed_mac.bin", exe);
#else
        snprintf(path, sizeof path, "%spipes_seed.bin", exe);
#endif
    }
    FILE *fp = fopen(path, "rb");
    if (!fp) { printf("nvn_vk_seed: no shipped pipeline list (%s)\n", path); return; }
    SeedHdr h;
    const char *why = NULL;
    if (fread(&h, 1, sizeof h, fp) != sizeof h || h.magic != SEED_MAGIC) why = "not a seed file";
    else if (h.version != SEED_VERSION || h.pkey_size != sizeof(PKey)) why = "another version of the list (key size or format)";
#ifdef __APPLE__      /* the Mac's own list (its keys hold the blend state and the vertex layout): collected on a device like this one */
    else if (h.flags != seed_flags_here()) why = "collected on another kind of device";
#else
    else if (!(h.flags & SEED_F_EDS3) || !(h.flags & SEED_F_VIDS)) why = "collected on a GPU without extended dynamic state 3 / dynamic vertex input";
    else if (!D.has_eds3 || !D.has_vids) why = "this GPU lacks extended dynamic state 3 or dynamic vertex input: its keys hold blend state / the vertex layout, the list's do not";
#endif
    if (why) { fclose(fp); printf("nvn_vk_seed: %s NOT used: %s\n", path, why); return; }
    _fseeki64(fp, 0, SEEK_END); long long bytes = _ftelli64(fp); _fseeki64(fp, sizeof h, SEEK_SET);
    int n = (int)((bytes - (long long)sizeof h) / (long long)sizeof(SeedRec));
    SeedRec *in = n > 0 ? malloc((size_t)n * sizeof *in) : NULL;
    if (!in || fread(in, sizeof *in, (size_t)n, fp) != (size_t)n) { fclose(fp); free(in); printf("nvn_vk_seed: %s could not be read\n", path); return; }
    fclose(fp);
    { uint64_t id = fnv(0xcbf29ce484222325ULL, in, (size_t)n * sizeof *in); g_seed_id = (uint32_t)(id ^ id >> 32); }
    g_seed_pr = malloc((size_t)n * sizeof *g_seed_pr);
    g_seed_var = malloc((size_t)n * 2 * sizeof *g_seed_var);
    if (!g_seed_pr || !g_seed_var) { free(in); free(g_seed_pr); free(g_seed_var); g_seed_pr = NULL; g_seed_var = NULL; return; }
    int snorm = vfmt_snorm_emu(), ex, dec, nd24 = 0;
    VkFormat d24 = tex_vkfmt(0x33, &ex, &dec), d24s8 = tex_vkfmt(0x35, &ex, &dec);
    for (int i = 0; i < n; i++) {
        SeedRec *r = &in[i];
        PipeRec *o = &g_seed_pr[g_seed_n];
        memset(o, 0, sizeof *o);
        o->magic = PIPEREC_MAGIC; o->compute = r->compute;
        o->k = r->k; o->k.vs = o->k.fs = 0;
        if (!D.has_eds3 && !r->compute) pkey_tidy(&o->k);      /* (a list written before the draws cleared theirs) */
        if (h.flags & SEED_F_D24) {                /* the pass formats of a GPU with 24-bit depth -> this GPU's */
            if (o->k.dfmt == VK_FORMAT_X8_D24_UNORM_PACK32 && d24 != VK_FORMAT_X8_D24_UNORM_PACK32) { o->k.dfmt = d24; nd24++; }
            else if (o->k.dfmt == VK_FORMAT_D24_UNORM_S8_UINT && d24s8 != VK_FORMAT_D24_UNORM_S8_UINT) { o->k.dfmt = d24s8; nd24++; }
        }
#ifdef __APPLE__
        uint32_t share = r->compute >> 8 & 255, fight = r->compute >> 1 & 1, given = r->compute >> 16 & 255;
        o->compute = r->compute &= 1;
        if (!g_sw_hp) { g_sw_hp = malloc((size_t)n * 2 * sizeof *g_sw_hp); g_sw_share = calloc((size_t)n, 1); g_sw_fight = calloc((size_t)n, 1); if (!g_sw_hp || !g_sw_share || !g_sw_fight) vkd_fail("out of memory (the pipeline list)"); }
        g_sw_share[g_seed_n] = (uint8_t)(share > 100 ? 100 : share); g_sw_fight[g_seed_n] = (uint8_t)(fight ? 1 + (given < SW_GIVEN) : 0);
        { g_sw_hp[g_sw_nhp++] = (SwCode){r->vs.hp, share, !fight}; if (r->has_fs) g_sw_hp[g_sw_nhp++] = (SwCode){r->fs.hp, share, !fight}; }
#endif
        o->vs_h = seed_vh(&r->vs, snorm);
        if (r->has_fs) o->fs_h = seed_vh(&r->fs, snorm);
        if (r->vs.hp && (r->vs.fo || r->vs.key[0] | r->vs.key[1] | r->vs.key[2] | r->vs.key[3])) g_seed_var[g_seed_nvar++] = r->vs;
        if (r->has_fs && r->fs.hp && (r->fs.fo || r->fs.key[0] | r->fs.key[1] | r->fs.key[2] | r->fs.key[3])) g_seed_var[g_seed_nvar++] = r->fs;
        g_seed_n++;
    }
    free(in);
    qsort(g_seed_var, (size_t)g_seed_nvar, sizeof *g_seed_var, seedvar_cmp);
    {   int k = 0; for (int i = 0; i < g_seed_nvar; i++) if (!k || memcmp(&g_seed_var[k - 1], &g_seed_var[i], sizeof *g_seed_var)) g_seed_var[k++] = g_seed_var[i]; g_seed_nvar = k; }
#ifdef __APPLE__
    sw_open();
#endif
    if (links) {
        free(g_seed_var); g_seed_var = NULL; g_seed_nvar = 0; g_seed_link = 1;
        printf("nvn_vk_seed: %s: %d pipelines of the shipped list (%d depth formats mapped to this GPU's): linked from the stage libraries before the game's first frame, where shader_load = start (SSBU_VK_SEED_LINK=0: each at its first draw)\n", path, g_seed_n, nd24);
        return;
    }
    {   int late = seed_late_mode();
        if (late && prep_planned()) {              /* (amd-start-hold) not into the start-up prewarm: seed_after_prep / seed_late_queue */
            g_seed_on = 1; g_seed_late = late;
            printf("nvn_vk_seed: %s: %d pipelines of the shipped list (%d depth formats mapped to this GPU's, %d stage variants with a key or forced outputs for the preparation; SNORM decode %s here, %s in the list), "
                   "NOT in the start-up prewarm: made after the preparation on a first run, %s on a prepared start (SSBU_VK_SEED_LATE=%d; 0 = merged into the prewarm as before); SSBU_VK_SEED=0 turns the list off\n",
                   path, g_seed_n, nd24, g_seed_nvar, snorm ? "on" : "off", (h.flags & SEED_F_SNORM) ? "on" : "OFF (an AMD GPU needs it: some vertex variants will not match)",
                   late == 2 ? "not made ahead (each at its first draw)" : late == 3 ? "before the game's first frame" : "in the background after the start's shader loading", late);
            return;
        }
    }
    PipeRec *grown = realloc(g_pw_rec, ((size_t)g_pw_n + (size_t)g_seed_n + 1) * sizeof(PipeRec));
    if (!grown) { printf("nvn_vk_seed: out of memory\n"); return; }
    g_pw_rec = grown;
    memcpy(g_pw_rec + g_pw_n, g_seed_pr, (size_t)g_seed_n * sizeof(PipeRec));
    g_pw_n += g_seed_n;
    g_seed_on = 1;
    printf("nvn_vk_seed: %s: %d pipelines of the shipped list merged into the prewarm (%d depth formats mapped to this GPU's, %d stage variants with a key or forced outputs for the preparation; SNORM decode %s here, %s in the list); SSBU_VK_SEED=0 turns it off\n",
           path, g_seed_n, nd24, g_seed_nvar, snorm ? "on" : "off", (h.flags & SEED_F_SNORM) ? "on" : "OFF (an AMD GPU needs it: some vertex variants will not match)");
}
/* A worker of the preparation: the variants of this code that the seed names (other keys / forced outputs than the
 * preparation's own), translated into the cache like the others. */
static int prep_share_on(void) {                   /* macOS has its own (mac_plan_share) */
#ifdef __APPLE__
    return 0;
#else
    const char *e = getenv("SSBU_VK_PREP_SHARE"); return !(e && *e && !atoi(e));
#endif
}
static void prep_seed_variants(const SSrc *src) {
    if (!g_seed_nvar) return;
    uint64_t hp = ssrc_hpre(src);
    int lo = 0, hi = g_seed_nvar;
    while (lo < hi) { int m = (lo + hi) / 2; if (g_seed_var[m].hp < hp) lo = m + 1; else hi = m; }
    for (int i = lo; i < g_seed_nvar && g_seed_var[i].hp == hp; i++) {
        if (g_seed_var[i].stage != src->stage) continue;
        PrepSt r = prep_stage_k(src, g_seed_var[i].key, g_seed_var[i].fo, 0);
        if (r.ok) InterlockedIncrement64(&g_seed_varmade);
    }
}
/* A worker (job kind 9): one entry of the seed, after the preparation wrote the stage records */
static LONG64 g_seed_t0, g_seed_t1, g_seed_done, g_seed_late_t0;
static volatile LONG g_seed_queued;                 /* (all shaders) the list's jobs are in the queue: until then the progress counts them as still to come (hold_progress) */
static int g_prep_loadall, g_prep_marked;           /* below, with the preparation */
static void seed_job_done(void) {                   /* (amd-start-hold) the end of the background pass of a prepared start, in the log */
    if (InterlockedIncrement64(&g_seed_done) != (LONG64)g_seed_n || !g_seed_late_t0) return;
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    printf("nvn_vk_seed: background pass of a prepared start finished: %lld pipelines of the list made, %lld were there already (a draw made them first), %lld without their stage records; %.1f s after it was queued (frame %lld)\n",
           (long long)g_seed_made, (long long)g_seed_had, (long long)g_seed_missing, (double)(tk() - g_seed_late_t0) / (double)fq.QuadPart, (long long)nvn_front_frame_next());
    fflush(stdout);
}
static void seed_job(int idx) {
    PipeRec *r = &g_seed_pr[idx];
    VStage *vs = pw_stage(r->compute ? 5 : 0, r->vs_h), *fs = r->fs_h ? pw_stage(1, r->fs_h) : NULL;
    if (!vs || (r->fs_h && !fs)) { InterlockedIncrement64(&g_seed_missing); seed_job_done(); return; }
    if (r->compute) { vs->cp_recorded = 1; if (compute_pipe_ensure(vs) == 1) InterlockedIncrement64(&g_seed_made); else InterlockedIncrement64(&g_seed_had); seed_job_done(); return; }
    PKey k = r->k;
    k.vs = vs->id; k.fs = fs ? fs->id : 0;
    uint64_t h = fnv(0xcbf29ce484222325ULL, &k, sizeof k);
    int mine = 0;
    EnterCriticalSection(&g_sh_lock);
    Pipe *p = pipe_find(&k, h);
    if (!p) { p = pipe_new(&k, vs, fs, h, 1); p->recorded = 1; mine = 1; }
    else if (p->state == 0) { p->state = 1; mine = 1; }
#ifdef __APPLE__
    if (mine && g_sw_q) p->recorded = 0;           /* not in the pipeline cache's file yet (pcs_take) */
#endif
    if (mine) { int idx2; sig_note(&k, &idx2); PairRec *pr0 = pair_get(vs, fs); pr0->drawn = 1; if (idx2 >= 0) pr0->used |= 1ull << idx2; }
    LeaveCriticalSection(&g_sh_lock);
#ifdef __APPLE__
    if (mine && g_sw_q) { pipe_build(p); if (!p->recorded) { p->recorded = 1; piperec_append(&k, vs, fs, 0); } InterlockedIncrement64(&g_seed_made); } else
#endif
    if (mine) { pipe_build(p); InterlockedIncrement64(&g_seed_made); } else InterlockedIncrement64(&g_seed_had);
    seed_job_done();
}
#ifdef __APPLE__
/* The whole list on the workers (the preparation; a prepared start before the menu). In the list's order the entries of one stage follow
 * each other, all in one cache part, and MoltenVK makes one stage at a time in a part: ten workers did the work of about five. Here a job
 * (kind 10) does not name its entry: a worker takes a whole part, the largest first, and makes its entries alone; when every part is
 * taken it helps with the part that has most left. Every entry is given out exactly once. The installer's preparation queues nothing of the
 * list while it still translates (sw_queue): as each stage came out, its entries followed it into the queue, again one part at a time. */
static int *g_plan, g_plan_at[PCS_N], g_plan_end[PCS_N]; static uint8_t g_plan_own[PCS_N]; static SRWLOCK g_plan_lk;
static __thread int t_plan;                        /* 1 + the part this worker is making */
static int pcs_plan(void) {                        /* the preparation's thread, before the jobs are queued. 0: no plan */
    if (!pcs_plan_on() || g_plan) return 0;
    int n[PCS_N + 1] = {0}, *o = malloc((size_t)g_seed_n * sizeof *o);
    if (!o) return 0;
    for (int i = 0; i < g_seed_n; i++) n[pcs_part(g_seed_pr[i].vs_h) + 1]++;
    for (int i = 0; i < PCS_N; i++) { n[i + 1] += n[i]; g_plan_at[i] = g_plan_end[i] = n[i]; }
    for (int i = 0; i < g_seed_n; i++) o[g_plan_end[pcs_part(g_seed_pr[i].vs_h)]++] = i;
    g_plan = o;
    return 1;
}
static int pcs_plan_next(void) {                   /* -1: nothing left (cannot be: as many jobs as entries) */
    int r = -1, best = -1;
    AcquireSRWLockExclusive(&g_plan_lk);
    if (t_plan && g_plan_at[t_plan - 1] < g_plan_end[t_plan - 1]) best = t_plan - 1;
    for (int own = 0; own < 2 && best < 0; own++)
        for (int i = 0, m = 0; i < PCS_N; i++) if (g_plan_own[i] <= own && g_plan_end[i] - g_plan_at[i] > m) { m = g_plan_end[i] - g_plan_at[i]; best = i; }
    if (best >= 0) { g_plan_own[best] = 1; t_plan = best + 1; r = g_plan[g_plan_at[best]++]; }
    ReleaseSRWLockExclusive(&g_plan_lk);
    return r;
}
#endif
#ifdef _WIN32
/* The order in which the workers take the list. The driver compiles a stage once and gives it to every pipeline that has it, but in the list's own order
 * the entries of one vertex stage follow each other: several workers asked for the same stage at the same time, one compiled it, the others waited (AMD,
 * RX 6800 XT, 10 workers: a third of their time). Now: the first entry of every vertex stage, those with a fragment stage not met yet before the others;
 * then the second entry of each, and so on. The same entries, each once. SSBU_VK_LIST_ORDER=0: the list's own order, as before. */
typedef struct { uint64_t h; int i, n, seen; } SeedOrd;
static int seed_ord_h(const void *a, const void *b) { const SeedOrd *x = a, *y = b; return x->h != y->h ? (x->h < y->h ? -1 : 1) : x->i - y->i; }
static int seed_ord_fh(const void *a, const void *b) { const SeedOrd *x = a, *y = b; return x->h != y->h ? (x->h < y->h ? -1 : 1) : x->n != y->n ? x->n - y->n : x->i - y->i; }
static int seed_ord_n(const void *a, const void *b) { const SeedOrd *x = a, *y = b; return x->n != y->n ? x->n - y->n : x->seen != y->seen ? x->seen - y->seen : x->i - y->i; }
static SeedOrd *seed_order(void) {                 /* NULL: as it stands (the caller frees it) */
    const char *e = getenv("SSBU_VK_LIST_ORDER");
    SeedOrd *o = (e && e[0] == '0') ? NULL : malloc((size_t)g_seed_n * sizeof *o);
    if (!o) return NULL;
    for (int i = 0; i < g_seed_n; i++) { o[i].h = g_seed_pr[i].vs_h; o[i].i = i; o[i].n = o[i].seen = 0; }
    qsort(o, (size_t)g_seed_n, sizeof *o, seed_ord_h);
    for (int i = 1; i < g_seed_n; i++) if (o[i].h == o[i - 1].h) o[i].n = o[i - 1].n + 1;
    for (int i = 0; i < g_seed_n; i++) o[i].h = g_seed_pr[o[i].i].fs_h;
    qsort(o, (size_t)g_seed_n, sizeof *o, seed_ord_fh);
    for (int i = 1; i < g_seed_n; i++) o[i].seen = o[i].h == o[i - 1].h;
    qsort(o, (size_t)g_seed_n, sizeof *o, seed_ord_n);
    return o;
}
#endif
static void seed_queue_all(void) {                 /* g_sh_lock held */
    int kind = 9;
#ifdef __APPLE__
    if (pcs_plan()) kind = 10;
#endif
#ifdef _WIN32
    SeedOrd *so = seed_order();
    for (int i = 0; i < g_seed_n; i++) { Job *j = calloc(1, sizeof *j); j->kind = kind; j->cont = so ? so[i].i : i; j->prep = 2; job_push_prep(j); }
    free(so);
#else
    for (int i = 0; i < g_seed_n; i++) { Job *j = calloc(1, sizeof *j); j->kind = kind; j->cont = i; j->prep = 2; job_push_prep(j); }
#endif
}
/* (amd-start-hold) prep_main of a PREPARED start, once the start's shader loading is over (SSBU_VK_SEED_LATE=1): the seed's
 * pipelines as background jobs of the preparation queue, behind everything else. pw_stage's table of loads is freed by
 * prewarm_wait (the render thread's first batch): not before that. */
static volatile LONG g_pw_freed;
/* (all shaders) prep_main of a prepared start with shader_load = start, while the game is held: every pipeline of the list. 1 = done */
static int seed_hold_load(void) {
    if (!g_seed_on || g_seed_late != 3 || !g_seed_n || !g_prep_loadall || g_m4_quit) return 0;
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    LONG64 t0 = tk();
    while (!g_pw_freed && !g_m4_quit) Sleep(5);     /* the pipelines of earlier runs first: the render thread's first batch waits for them */
    if (g_m4_quit) return 0;
    LONG64 t1 = tk();
    g_prep_urgent = 1;
    EnterCriticalSection(&g_sh_lock);
    seed_queue_all();
    g_seed_queued = 1;
    WakeAllConditionVariable(&g_jq_cv);
    while (g_pq_done < g_pq_queued && !g_m4_quit) SleepConditionVariableCS(&g_sh_cv, &g_sh_lock, 200);
    LeaveCriticalSection(&g_sh_lock);
    printf("nvn_vk_seed: every pipeline of the list is in memory before the game's first frame: %lld made, %lld were there already, %lld without their stage records; %.1f s (after %.1f s for the pipelines of earlier runs)\n",
           (long long)g_seed_made, (long long)g_seed_had, (long long)g_seed_missing, (double)(tk() - t1) / (double)fq.QuadPart, (double)(t1 - t0) / (double)fq.QuadPart);
    pbin_report("after the list");
    fflush(stdout);
    return 1;
}
/* seed_link_all's jobs: SEED_LINKS entries each. The stages are only looked up: nothing is read from the disk but a stage's record,
 * no module and no library is made here. */
#define SEED_LINKS 128
static LONG64 g_sl_made, g_sl_had, g_sl_nostage, g_sl_other, g_sl_refused;
static VStage *seed_link_stage(int s, uint64_t vh) {      /* the stage in memory that serves this variant, its library ready; else NULL */
    StageRec r;
    EnterCriticalSection(&g_sh_lock);
    VStage *v = pw_stage_find(s, vh), *busy;
    LeaveCriticalSection(&g_sh_lock);
    if (!v && stage_rec_read(s, vh, &r)) {
        EnterCriticalSection(&g_sh_lock);
        v = vstage_find(r.hb, s, r.code_len, r.key, r.fo, &busy);
        LeaveCriticalSection(&g_sh_lock);
    }
    return v && v->state == 2 && v->ok ? v : NULL;
}
static void seed_link_job(int first) {
    LONG64 made = 0, had = 0, nostage = 0, other = 0, refused = 0;
    for (int i = first; i < g_seed_n && i < first + SEED_LINKS && !g_m4_quit; i++) {
        const PipeRec *r = &g_seed_pr[i];
        if (r->compute || r->k.sshade) { other++; continue; }
        VStage *vs = seed_link_stage(0, r->vs_h), *fs = vs && r->fs_h ? seed_link_stage(1, r->fs_h) : NULL;
        if (!vs || (r->fs_h && !fs) || (fs ? vs->lib_state != 2 || !vs->lib || fs->lib_state != 2 || !fs->lib : vs->lib2_state != 2 || !vs->lib2)) { nostage++; continue; }
        if (!stage_fits_universal(vs) || (fs && !stage_fits_universal(fs))) { other++; continue; }
        PKey k = r->k;
        k.vs = vs->id; k.fs = fs ? fs->id : 0;
        uint64_t h = fnv(0xcbf29ce484222325ULL, &k, sizeof k);
        int mine = 0;
        EnterCriticalSection(&g_sh_lock);
        Pipe *p = pipe_find(&k, h);
        if (!p) { p = pipe_new(&k, vs, fs, h, 1); p->recorded = p->listed = 1; mine = 1; }
        LeaveCriticalSection(&g_sh_lock);
        if (!mine) had++; else if (pipe_build(p) < 0) refused++; else made++;
    }
    InterlockedAdd64(&g_sl_made, made); InterlockedAdd64(&g_sl_had, had); InterlockedAdd64(&g_sl_nostage, nostage); InterlockedAdd64(&g_sl_other, other); InterlockedAdd64(&g_sl_refused, refused);
}
static void seed_link_all(void) {                  /* prep_main of a prepared start with shader_load = start, while the game is held: every library is in memory */
    if (!g_seed_link || !g_seed_n || !g_prep_loadall || g_m4_quit) return;
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    PROCESS_MEMORY_COUNTERS_EX a, b;
    memset(&a, 0, sizeof a); a.cb = sizeof a; b = a;
    K32GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&a, sizeof a);
    LONG64 t0 = tk();
    g_prep_urgent = 1;
    EnterCriticalSection(&g_sh_lock);
    for (int i = 0; i < g_seed_n; i += SEED_LINKS) { Job *j = calloc(1, sizeof *j); j->kind = 11; j->cont = i; j->prep = 2; job_push_prep(j); }
    WakeAllConditionVariable(&g_jq_cv);
    while (g_pq_done < g_pq_queued && !g_m4_quit) SleepConditionVariableCS(&g_sh_cv, &g_sh_lock, 200);
    LeaveCriticalSection(&g_sh_lock);
    LONG64 t1 = tk();
    K32GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&b, sizeof b);
    printf("nvn_vk_seed: the list's links before the game's first frame: %lld made, %lld were there already, %lld without their stages in memory, %lld not a link (compute, sample shading), %lld refused by the driver; %.0f ms; process memory %+.1f MB private, %+.1f MB working set\n",
           (long long)g_sl_made, (long long)g_sl_had, (long long)g_sl_nostage, (long long)g_sl_other, (long long)g_sl_refused, (double)(t1 - t0) * 1000.0 / (double)fq.QuadPart,
           ((double)b.PrivateUsage - (double)a.PrivateUsage) / 1048576.0, ((double)b.WorkingSetSize - (double)a.WorkingSetSize) / 1048576.0);
    fflush(stdout);
    if (!g_m4_quit) { free(g_seed_pr); g_seed_pr = NULL; }      /* every job is done and nothing else reads it (g_seed_on is 0) */
}
static void seed_late_queue(void) {
    if (!g_seed_on || !g_seed_late || !g_seed_n || g_m4_quit) return;
    if (g_seed_queued) return;
    if (g_seed_late == 2) { printf("nvn_vk_seed: SSBU_VK_SEED_LATE=2: the %d pipelines of the list are not made ahead on this prepared start (each at its first draw)\n", g_seed_n); fflush(stdout); return; }
    while (!g_pw_freed && !g_m4_quit) Sleep(20);
    if (g_m4_quit) return;
    g_seed_late_t0 = tk();
    EnterCriticalSection(&g_sh_lock);
    seed_queue_all();
    LeaveCriticalSection(&g_sh_lock);
    printf("nvn_vk_seed: prepared start: the %d pipelines of the shipped list queued in the background (preparation queue: at most %d workers below normal priority, none near a fight; a draw that needs one first makes it) at frame %lld\n",
           g_seed_n, g_prep_cap, (long long)nvn_front_frame_next());
    fflush(stdout);
}
/* prep_main, the preparation's own thread, once every stage is translated (a first run): the seed's pipelines on the
 * workers (the preparation queue: every worker while the first-run screen holds the game), waited for here, so that the
 * pipeline cache written with the marker holds them. */
static void seed_after_prep(void) {
    if (!g_seed_on || !g_seed_n || g_m4_quit) return;
    {   const char *e = getenv("SSBU_VK_SEED_PREP"); if (e && !atoi(e)) { printf("nvn_vk_seed: SSBU_VK_SEED_PREP=0: the list's pipelines are not made after the preparation (next start, or at their draws)\n"); return; } }
    g_seed_t0 = tk();
    EnterCriticalSection(&g_sh_lock);
    seed_queue_all();
    g_seed_queued = 1;
    LeaveCriticalSection(&g_sh_lock);
    prep_line("the shipped list's pipelines queued");
}
/* A job the caller took off a queue (g_sh_lock NOT held; p: the pipeline of a kind-1 job, marked as being made; bg: 0 the
 * job queue, 1 the background queue, 2 the preparation queue): run, counted, freed. Part 2 of pw_main, and part 1 with
 * SSBU_VK_PW_INTERLEAVE (amd-start-hold). */
static void pw_job_run(Job *j, Pipe *p, int bg) {
#ifdef __APPLE__
    t_sw_behind = bg == 2;
    if (bg != 2) seed_codes(j);
    if ((j->kind == 0 || (j->kind == 3 && j->cont == -7)) && bg != 2 && sw_later(j, bg)) return;
    if (j->kind == 3 && j->cont == -7) sw_variants(&j->src[1]);
#endif
    if (j->kind == 0) { if (j->prep == 2) job_prep(j); else job_prog(j); }
    else if (j->kind == 2) job_draw(j);
    else if (j->kind == 3) { int how; VStage *v = stage_ensure(&j->src[1], ssrc_hb(&j->src[1]), j->key1, 0, &how); if (how == 1) InterlockedIncrement64(&g_w_stages); if (v && v->ok && D.has_gpl && gpl_sep() && !g_offline && stage_fits_universal(v)) { int lh; stagelib_ensure(v, 0, &lh); } else if (j->cont == -7 && v && v->ok) gpl_fo_made(v); }
    else if (j->kind == 5) { int lh; pairlib_ensure(j->lvs, j->lfs, 1, 0, &lh); }
    else if (j->kind == 6) gpl_optimise(j->pipe);
    else if (j->kind == 7) { int how, lh; VStage *v = stage_ensure(&j->src[1], ssrc_hb(&j->src[1]), j->key1, (uint32_t)j->sshade, &how); if (how == 1) InterlockedIncrement64(&g_w_stages); if (v && v->ok && D.has_gpl && gpl_sep() && stage_fits_universal(v)) stagelib_ensure(v, 0, &lh); }      /* the stage a skipped draw waits for */
    else if (j->kind == 4) job_scan(j);
    else if (j->kind == 8) pix_announce(j->cont, 0);
#ifdef __APPLE__
    else if (j->kind == 10) { int i = pcs_plan_next(); if (i >= 0) seed_job(i); }
#endif
    else if (j->kind == 11) seed_link_job(j->cont);
    else if (j->kind == 9) seed_job(j->cont);      /* (amd-shader-prep) a pipeline of the seed list, after the preparation */
    else if (p) { pipe_build(p); InterlockedIncrement64(&g_w_pipes); }
    int pk = j->prep == 1;
#ifdef __APPLE__
    int unwaited = bg == 1 && j->later == 2;
#endif
    free(j);
    EnterCriticalSection(&g_sh_lock);
#ifdef __APPLE__
    if (unwaited) g_sw_free--;
#endif
    if (bg == 2) { g_pq_done++; g_pq_running--; if (pk) g_pk_done++; } else if (bg) g_bq_done++; else g_jq_done++;
    WakeAllConditionVariable(&g_sh_cv);
    LeaveCriticalSection(&g_sh_lock);
}
/* session 10: a preparation job may be taken when nothing else waits; in a fight by at most g_prep_fight_cap workers */
#define PQ_OK (g_pq_head && g_pq_running < (g_prep_urgent || g_prep_only ? 64 : fight_recent() ? g_prep_fight_cap : g_prep_cap))
/* (amd-start-hold, 0.2.67) SSBU_VK_PW_INTERLEAVE (default 1; 0 = as before): part 1 of pw_main (the pipelines of earlier runs,
 * made before anything else) no longer keeps EVERY worker from the rest. Before each of its entries a worker first runs what
 * the game handed over (the job queue: nvnProgramSetShaders holds the game's main thread while it is longer than the number
 * of workers, up to 30 s a call), and while someone waits for the preparation (its start-up hold: LOADING SHADERS or the
 * first-run screen, g_prep_urgent) the upper half of the workers serve the preparation queue first. Measured on an AMD
 * RX 6750 XT (0.2.66): part 1 with 4821 entries kept all 10 workers ~2 min, "0 of 1348 done" at the LOADING SHADERS start. */
static int pw_ilv_on(void) { static int on = -1; if (on < 0) on = !(getenv("SSBU_VK_PW_INTERLEAVE") && !atoi(getenv("SSBU_VK_PW_INTERLEAVE"))); return on; }
static LONG64 g_pw_ilv_jobs, g_pw_ilv_prep;
static int pw_part1_take(int widx) {                /* 1: a job was run */
    int pq_ok = widx >= g_pw_nthread / 2;           /* the upper half may take the preparation's jobs */
    if (!g_jq_head && !(pq_ok && g_pq_head && (g_prep_urgent || g_prep_only))) return 0;      /* a look without the lock */
    Job *j = NULL; Pipe *p = NULL; int bg = 0;
    EnterCriticalSection(&g_sh_lock);
    if ((j = g_jq_head) != NULL) { g_jq_head = j->next; if (!g_jq_head) g_jq_tail = NULL; }
    else if (pq_ok && (g_prep_urgent || g_prep_only) && !g_m4_quit && PQ_OK) { j = g_pq_head; g_pq_head = j->next; if (!g_pq_head) g_pq_tail = NULL; bg = 2; g_pq_running++; }
    if (j && j->kind == 1 && j->pipe->state == 0) { p = j->pipe; p->state = 1; }
    LeaveCriticalSection(&g_sh_lock);
    if (!j) return 0;
    if (bg == 2) g_pw_ilv_prep++; else g_pw_ilv_jobs++;
    PwProfile *keep = g_pw_profile;
    g_pw_profile = NULL;                            /* not the prewarm's own work */
    pw_job_run(j, p, bg);
    g_pw_profile = keep;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);      /* part 1 runs at normal priority */
    return 1;
}
static DWORD WINAPI pw_main(void *arg) {           /* arg: the worker's number (its SSBU_VK_PREWARM_PROFILE record) */
    g_pw_profile = g_pw_profile_on ? &g_pw_profiles[(uintptr_t)arg & 15] : NULL;
    int widx = (int)((uintptr_t)arg & 15), ilv = pw_ilv_on();
    for (;;) {                                     /* 1. the keys of earlier runs */
        if (ilv && g_pw_next < g_pw_n) while (!g_m4_quit && pw_part1_take(widx)) {}      /* (amd-start-hold) the game's programs, the preparation's start-up hold */
        LONG i = InterlockedIncrement(&g_pw_next) - 1;
        if (i >= g_pw_n) break;
        PipeRec *r = &g_pw_rec[i];
        VStage *vs = pw_stage(r->compute ? 5 : 0, r->vs_h), *fs = r->fs_h ? pw_stage(1, r->fs_h) : NULL;      /* PR #33: each takes g_sh_lock itself, not across its files */
        LONG64 held = pw_lock();
        Pipe *p = NULL;
        if (vs && !r->compute && (!r->fs_h || fs)) {
            r->k.vs = vs->id; r->k.fs = fs ? fs->id : 0;
            uint64_t h = fnv(0xcbf29ce484222325ULL, &r->k, sizeof r->k);
            if (!pipe_find(&r->k, h)) { p = pipe_new(&r->k, vs, fs, h, 1); p->recorded = 1; }
            int idx;
            sig_note(&r->k, &idx);
            PairRec *pr0 = pair_get(vs, fs);
            pr0->drawn = 1;                        /* a pair with recorded keys needs no prediction */
            if (idx >= 0) pr0->used |= 1ull << idx;
        }
        pw_unlock(held);
        if (!vs || (r->fs_h && !fs)) { InterlockedIncrement64(&g_pw_failed); continue; }      /* a stage record or SPIR-V file is gone: made when the game hands the program over, as on a first run */
        if (r->compute) { vs->cp_recorded = 1; if (compute_pipe_ensure(vs) == 1) InterlockedIncrement64(&g_pw_pipes); continue; }
        if (p) { pipe_build(p); InterlockedIncrement64(&g_pw_pipes); }
    }
    g_pw_profile = NULL;                           /* phase 2 is not measured */
    InterlockedExchange64(&g_pw_t1, tk());
    if (InterlockedDecrement(&g_pw_left) == 0) SetEvent(g_pw_gate);
    int prio = THREAD_PRIORITY_NORMAL;
    for (;;) {                                     /* 2. what the game hands over while it runs */
        {   /* Session 7: in a fight the workers run BELOW the game's threads (measured, run s7fn1 frames 2101-2118: the 16
             * workers making the container scan's pipelines kept the CPU 80% busy and the main thread's frames took 32-40 ms).
             * SSBU_VK_WORKER_PRIO=0 keeps them at normal priority. */
            static int on = -1;
            if (on < 0) on = !(getenv("SSBU_VK_WORKER_PRIO") && !atoi(getenv("SSBU_VK_WORKER_PRIO")));
            int want = on && g_in_fight ? THREAD_PRIORITY_BELOW_NORMAL : THREAD_PRIORITY_NORMAL;
            if (want != prio) { SetThreadPriority(GetCurrentThread(), want); prio = want; }
        }
        EnterCriticalSection(&g_sh_lock);
        while (!g_jq_head && !g_bq_head && !PQ_OK && !g_m4_quit) SleepConditionVariableCS(&g_jq_cv, &g_sh_lock, g_pq_head ? 50 : INFINITE);
        Job *j = g_jq_head;
        int bg = 0;
        if (j) { g_jq_head = j->next; if (!g_jq_head) g_jq_tail = NULL; }
        else if (!g_m4_quit && (j = g_bq_head) != NULL) { g_bq_head = j->next; if (!g_bq_head) g_bq_tail = NULL; bg = 1; }      /* at exit the background work is left undone */
        else if (!g_m4_quit && PQ_OK) { j = g_pq_head; g_pq_head = j->next; if (!g_pq_head) g_pq_tail = NULL; bg = 2; g_pq_running++; }
        Pipe *p = NULL;
        if (j && j->kind == 1 && j->pipe->state == 0) { p = j->pipe; p->state = 1; }
        LeaveCriticalSection(&g_sh_lock);
        if (!j) break;
        if (bg == 2) {                             /* the preparation runs BELOW everything of the game: below normal in menus, lowest in a fight */
            int want = g_prep_urgent || g_prep_only ? THREAD_PRIORITY_NORMAL : g_in_fight ? THREAD_PRIORITY_LOWEST : THREAD_PRIORITY_BELOW_NORMAL;
            SetThreadPriority(GetCurrentThread(), want); prio = -99;      /* set again at the next job (workers_boost may have changed it meanwhile) */
        }
        pw_job_run(j, p, bg);
    }
    return 0;
}
/* nvnProgramSetShaders, GUEST thread (called by the front end when the renderer is Vulkan): the program's stages go to
 * the workers now. The caller is held only while more jobs wait than there are workers (a burst of a loading thread),
 * so that loading ends when its shaders are ready; a single program created during a fight does not hold its caller. */
/* Session 7 (SSBU_VK_STAGECOPY=1; OFF by default until it has a whole verification). Measured in a first run (s7gn1, hold
 * log): 32 of the 34 stages made or waited for at a draw had a code hash that NOBODY had handed over, although their programs
 * were set long before: Stage.code points into the GAME's memory and that memory no longer held at the draw what it held at
 * nvnProgramSetShaders (a console's driver compiles at that call and never reads the memory again). With the switch the
 * stage's bytes (program header, code, constant-buffer-1 data, in their relative places) are copied at the call and the
 * stage points at the copy; the copy of an earlier call for the same stage is freed. */
static struct { Stage *st; void *blk; } g_scopy[65536];
static LONG64 g_scopy_n, g_scopy_bytes;
static void stage_copy(Stage *st, int s) {
    if (!st->code || st->code_len <= 0) return;
    const uint8_t *lo = st->code - (s == 5 ? 0 : 0x30), *hi = st->code + st->code_len;
    if (st->ctl[3] && st->ctl[4] && lo + st->ctl[4] + st->ctl[3] > hi) hi = lo + st->ctl[4] + st->ctl[3];
    size_t n = (size_t)(hi - lo);
    if (n > (16u << 20)) return;
    unsigned i = (unsigned)(((uintptr_t)st * 0x9E3779B97F4A7C15ull) >> 48);
    int k;
    for (k = 0; k < 64; k++, i = (i + 1) & 65535) if (g_scopy[i].st == st || !g_scopy[i].st) break;
    if (k == 64) return;                           /* table neighbourhood full: the stage keeps pointing at the game's memory */
    if (g_scopy[i].st == st && st->code >= (const uint8_t *)g_scopy[i].blk && st->code < (const uint8_t *)g_scopy[i].blk + (16u << 20) && lo == (const uint8_t *)g_scopy[i].blk) return;      /* already the copy */
    uint8_t *blk = malloc(n);
    if (!blk) return;
    memcpy(blk, lo, n);
    free(g_scopy[i].blk);
    g_scopy[i].st = st; g_scopy[i].blk = blk;
    st->code = blk + (st->code - lo);
    g_scopy_n++; g_scopy_bytes += (LONG64)n;
}
void nvn_vk_program_set(void *prog) {
    Prog *p = prog;
    SSrc s[3];
    if (!g_m4_on || p->st[2].state || p->st[3].state || p->st[4].state) return;
    {   static int on = -1;
        if (on < 0) on = getenv("SSBU_VK_STAGECOPY") && atoi(getenv("SSBU_VK_STAGECOPY"));
        if (on) { EnterCriticalSection(&g_sh_lock); stage_copy(&p->st[0], 0); stage_copy(&p->st[1], 1); stage_copy(&p->st[5], 5); LeaveCriticalSection(&g_sh_lock); }
    }
    int has[3] = {ssrc_of(&s[0], p, 0), ssrc_of(&s[1], p, 1), ssrc_of(&s[2], p, 5)};
    if (xprog_program(s, has)) return;             /* only content outside Arena uses it: a draw that needs it all the same makes it */
    if (!has[0] && !has[2] && has[1]) {
        /* Session 7, SSBU_VK_FRAGONLY=1 (written at the end of the session, compiled, NOT RUN: off by default). A program
         * with a fragment stage and no vertex stage (the game binds stages of different programs) was never handed over:
         * its fragment stage was translated at its first draw. Believed to be the "code never handed over" stages of the
         * hold log (28-32 of the 29-34 stage holds of a first run: all fragment stages of programs set at start). */
        /* Session 8: RUN, and ON by default (SSBU_VK_FRAGONLY=0 = as before). First run on an empty cache, same exe, quiet PC:
         * off (s8e0) 24 stages made at a draw (297 ms) + 13 waited for (127 ms), 123 holds / 730 ms in all, 0 of 6 fight
         * windows clean; on (s8e1) 0 made + 4 waited for (29 ms), 81 holds / 250 ms, 6 of 8 clean. The price is at loading:
         * 7,740 stages made by the workers instead of 3,872, callers of nvnProgramSetShaders held 17.5 s instead of 7.4 s
         * over the whole first run (a second run reads them from the cache). */
        static int on = -1;
        if (on < 0) on = !(getenv("SSBU_VK_FRAGONLY") && !atoi(getenv("SSBU_VK_FRAGONLY")));
        if (on) { static const uint32_t zero[4]; if (holdlog_on()) { EnterCriticalSection(&g_sh_lock); ho_note(ssrc_hb(&s[1]), 0); LeaveCriticalSection(&g_sh_lock); } spawn_stage_fo(&s[1], zero); }
        return;
    }
    if (!has[0] && !has[2]) return;
    LONG64 ta = tk();
    size_t need = 0;
    for (int i = 0; i < 3; i++) if (has[i]) need += (size_t)s[i].code_len + s[i].cdata_size + 16;
    Job *j = calloc(1, sizeof *j + need);
    uint8_t *d = j->data;
    j->sshade = p->sample_shading;
    for (int i = 0; i < 3; i++) if (has[i]) job_copy_src(j, &d, i, &s[i]);
    uint64_t hn[2] = {0, 0};
    if (holdlog_on()) for (int i = 0; i < 2; i++) if (has[i]) hn[i] = ssrc_hb(&s[i]);      /* session 8: hashed before the lock is taken */
#ifdef __APPLE__
    if (sw_later(j, -1)) return;                   /* the list sorts it here: the caller does not wait for a worker to do it */
#endif
    LONG64 tb = tk();
    nvn_setsh_part[5] += tb - ta;
    EnterCriticalSection(&g_sh_lock);
    nvn_setsh_part[6] += tk() - tb;
    if (holdlog_on()) for (int i = 0; i < 2; i++) if (has[i]) ho_note(hn[i], 0);
    job_push(j);
    /* session 6: outside a fight (no compute dispatch in the last frame) the caller is also held while the container scan
     * still has work: loading ends when everything the container holds is ready */
    int fr = fight_recent();
    /* session 7: in a fight the caller (the game's main thread) is not held at all: a draw that needs the program waits for it
     * on the render thread, a program not drawn in this frame costs nothing */
#ifdef __APPLE__
#define BQ_HOLDS (!g_sw_i[0] && g_bq_queued > g_bq_done)      /* with the list: what waits there is not needed for the picture */
#else
#define BQ_HOLDS (g_bq_queued > g_bq_done)
#endif
    if (!fr && (g_jq_queued - g_jq_done > g_pw_nthread || BQ_HOLDS)) {
        LONG64 t0 = tk();
        LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
        while ((g_jq_queued - g_jq_done > g_pw_nthread || BQ_HOLDS) && tk() - t0 < 30 * fq.QuadPart) WD_SLEEP(&g_sh_cv, &g_sh_lock, 100);
        g_set_held++; g_set_held_tk += tk() - t0;
        nvn_setsh_part[7] += tk() - t0;
    }
    LeaveCriticalSection(&g_sh_lock);
}
static int piperec_cmp(const void *a, const void *b) { return memcmp(a, b, sizeof(PipeRec)); }
/* (round 15, cold start) SSBU_VK_PACK_ORDER (default 0 = as before). On a start after the PC was turned on, the history workers read the
 * records of the pipelines of earlier runs (stage record + SPIR-V of each stage, ~7.9k records, 359 MB) out of shaders_v1.pack (2.3 GB,
 * mapped) in the list's order, i.e. all over the file: each record is a page fault that reads a cluster around it, and the boot read
 * 1408 MB of the pack in 27k hard faults (neon93\r15 kernel trace r15_cold1; the first batch waited 1.8 s). Here the byte ranges of
 * exactly those records are read ahead in FILE order with PrefetchVirtualMemory (pages only of these records): first the stage records
 * (their SPIR-V hash is inside), then the SPIR-V. Same bytes, same records: only when and how the pages come in changes.
 * 1 = the workers start after the read-ahead; 2 = the read-ahead on its own thread beside the workers. A pack-less start: nothing. */
static int pw_order_mode(void) { static int m = -1; if (m < 0) { const char *e = getenv("SSBU_VK_PACK_ORDER"); m = e && e[0] ? atoi(e) : 2; if (m < 0 || m > 2) m = 0; } return m; }
typedef struct { PVOID va; SIZE_T n; } PwRange;
typedef struct { int n; int start_workers; uint32_t *st; uint64_t *vh; } PwOrder;
static int pwr_cmp(const void *a, const void *b) { uintptr_t x = (uintptr_t)((const PwRange *)a)->va, y = (uintptr_t)((const PwRange *)b)->va; return x < y ? -1 : x > y; }
static void pw_workers_start(void);
static size_t pwr_prefetch(PwRange *r, size_t n, double *mb, double *ms_out) {      /* page-aligned, sorted, merged, then one PrefetchVirtualMemory */
    typedef BOOL (WINAPI *Prefetch)(HANDLE, ULONG_PTR, PwRange *, ULONG);
    static Prefetch p; if (!p) p = (Prefetch)(void *)GetProcAddress(GetModuleHandleA("kernel32.dll"), "PrefetchVirtualMemory");
    for (size_t i = 0; i < n; i++) { uintptr_t a = (uintptr_t)r[i].va & ~(uintptr_t)4095, e = ((uintptr_t)r[i].va + r[i].n + 4095) & ~(uintptr_t)4095; r[i].va = (PVOID)a; r[i].n = e - a; }
    qsort(r, n, sizeof *r, pwr_cmp);
    size_t k = 0; double bytes = 0;
    for (size_t i = 0; i < n; i++) {
        if (k && (uintptr_t)r[i].va <= (uintptr_t)r[k - 1].va + r[k - 1].n) { uintptr_t e = (uintptr_t)r[i].va + r[i].n, ke = (uintptr_t)r[k - 1].va + r[k - 1].n; if (e > ke) r[k - 1].n = e - (uintptr_t)r[k - 1].va; }
        else r[k++] = r[i];
    }
    for (size_t i = 0; i < k; i++) bytes += (double)r[i].n;
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq); LONG64 t0 = tk();
    MEMORYSTATUSEX ms; ms.dwLength = sizeof ms;      /* (a PC short of free RAM: not read ahead, the workers fault the pages in as before) */
    if (!GlobalMemoryStatusEx(&ms) || (double)ms.ullAvailPhys < bytes + 512.0 * 1048576.0) { *mb = bytes / 1048576.0; *ms_out = -1; return 0; }
    if (p && k) p(GetCurrentProcess(), (ULONG_PTR)k, r, 0);
    *mb = bytes / 1048576.0; *ms_out = (double)(tk() - t0) * 1000.0 / (double)fq.QuadPart;
    return k;
}
static DWORD WINAPI pw_order_thread(void *arg) {
    PwOrder *o = arg;
    PwRange *r = malloc(sizeof *r * ((size_t)o->n + 1));
    double mb1 = 0, ms1 = 0, mb2 = 0, ms2 = 0; size_t k1 = 0, k2 = 0, n = 0, sz;
    if (r) {
        for (int i = 0; i < o->n; i++) { const void *a = vkp_get(0x200u | o->st[i], o->vh[i], &sz); if (a) { r[n].va = (PVOID)a; r[n].n = sz; n++; } }
        k1 = pwr_prefetch(r, n, &mb1, &ms1);
        n = 0;
        for (int i = 0; i < o->n; i++) {
            const uint8_t *a = vkp_get(0x200u | o->st[i], o->vh[i], &sz); uint32_t mg; uint64_t spv;
            if (!a || sz != sizeof(StageRec)) continue;
            memcpy(&mg, a + offsetof(StageRec, magic), 4); memcpy(&spv, a + offsetof(StageRec, spv), 8);
            const void *s = mg == STAGEREC_MAGIC ? vkp_get(0x100, spv, &sz) : NULL;
            if (s) { r[n].va = (PVOID)s; r[n].n = sz; n++; }
        }
        k2 = pwr_prefetch(r, n, &mb2, &ms2);
        free(r);
    }
    printf("nvn_vk_pack: the records of the pipelines of earlier runs read ahead in file order (SSBU_VK_PACK_ORDER=%d): %d stages; stage records %zu ranges, %.1f MB in %.0f ms; SPIR-V %zu ranges, %.1f MB in %.0f ms (0 ranges, -1 ms: skipped, too little free RAM)\n",
           o->start_workers ? 1 : 2, o->n, k1, mb1, ms1, k2, mb2, ms2); fflush(stdout);
    if (o->start_workers) pw_workers_start();
    free(o->st); free(o->vh); free(o);
    return 0;
}
static int pw_order_start(void) {                  /* 1 = the read-ahead thread runs (with SSBU_VK_PACK_ORDER=1 it starts the workers) */
    int m = pw_order_mode();
    if (!m || !g_vkp_index || !g_pw_n) return 0;
    PwOrder *o = calloc(1, sizeof *o);
    if (!o || !(o->st = malloc(sizeof(uint32_t) * 2 * (size_t)g_pw_n)) || !(o->vh = malloc(sizeof(uint64_t) * 2 * (size_t)g_pw_n))) { if (o) { free(o->st); free(o); } return 0; }
    for (int i = 0; i < g_pw_n; i++) {            /* a copy: prewarm_wait frees g_pw_rec when the workers are done, the read-ahead may still run (=2) */
        o->st[o->n] = g_pw_rec[i].compute ? 5 : 0; o->vh[o->n++] = g_pw_rec[i].vs_h;
        if (!g_pw_rec[i].compute && g_pw_rec[i].fs_h) { o->st[o->n] = 1; o->vh[o->n++] = g_pw_rec[i].fs_h; }
    }
    o->start_workers = m == 1;
    HANDLE t = CreateThread(NULL, 0, pw_order_thread, o, 0, NULL);
    if (!t) { free(o->st); free(o->vh); free(o); return 0; }
    CloseHandle(t);
    return 1;
}
static void pw_workers_start(void) { for (int i = 0; i < g_pw_nthread; i++) g_pw_thread[i] = compile_thread(pw_main, (void *)(uintptr_t)i); }
static void cache_wipe_stale(void);                /* SSBU_PREPARE_ONLY: the records of an older shader version (below prep_start) */
#ifdef __APPLE__
/* The file holds the shaders as Metal text, and MoltenVK has Metal compile all of it as the device is made. That is quick only
 * where macOS has compiled these very texts before: after an update of macOS, or with another version of the language, it held
 * the start for minutes. So its name has both, and an older one is thrown away: its pipelines are in the list (pipes.bin) and
 * made behind the start like any others. */
static unsigned pcache_tag(void) {
    char os[64] = ""; size_t n = sizeof os - 1; unsigned h = 2166136261u;
    sysctlbyname("kern.osversion", os, &n, NULL, 0);
    for (const char *c = os; *c; c++) h = (h ^ (unsigned char)*c) * 16777619u;
    return (h ^ (unsigned)g_msl_ver) * 16777619u;
}
static void pcache_drop_old(void) {
    char pat[300], path[600]; WIN32_FIND_DATAA fd;
    if (getenv("SSBU_MSL_VERSION")) return;
    snprintf(pat, sizeof pat, "%s/pipelines_*.bin", vkc_dir());
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        snprintf(path, sizeof path, "%s/%s", vkc_dir(), fd.cFileName);
        if (!pcs_is_mine(path) && DeleteFileA(path)) printf("nvn_vk: the pipeline cache of another macOS or Metal language thrown away: %s\n", fd.cFileName);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}
#endif
static void prewarm_start(void) {
    if (getenv("SSBU_PREPARE_ONLY") && atoi(getenv("SSBU_PREPARE_ONLY"))) cache_wipe_stale();
    InitializeCriticalSection(&g_sh_lock); InitializeCriticalSection(&g_gpl_lock);
    InitializeConditionVariable(&g_sh_cv); InitializeConditionVariable(&g_jq_cv);
    CreateDirectoryA(vkc_dir(), NULL); CreateDirectoryA(vkc_file("spv"), NULL); CreateDirectoryA(vkc_file("stage"), NULL); vkp_open();
    vkj_open(getenv("SSBU_PREPARE_ONLY") && atoi(getenv("SSBU_PREPARE_ONLY")));
    if (getenv("SSBU_VK_CACHE")) printf("nvn_vk: cache folder %s (SSBU_VK_CACHE)\n", vkc_dir());
    {   char why[768]; HMODULE m = vk_glslang_load(why, sizeof why);
        g_glsl_to_spirv = m ? (void *)GetProcAddress(m, "ssbu_glsl_to_spirv") : NULL; g_spirv_free = m ? (void *)GetProcAddress(m, "ssbu_spirv_free") : NULL;
#ifdef __APPLE__
        {   const char *e = getenv("SSBU_SPV_OPT"); g_spirv_slim = m && !(e && e[0] == '0') ? (void *)GetProcAddress(m, "ssbu_spirv_slim") : NULL; }
#endif
        if (!g_glsl_to_spirv || !g_spirv_free) vkd_fail("%s", why);
        if (getenv("SSBU_GLSLANG_DIAG") && atoi(getenv("SSBU_GLSLANG_DIAG")) == 2) { printf("nvn_vk: ssbu_glslang.dll loaded\n"); fflush(stdout); }
    }
    {   /* the driver's pipeline cache, ours on disk: keyed by GPU and driver version (the driver checks its own header too) */
        VkPipelineCacheCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        void *data = NULL;
        snprintf(g_pcache_path, sizeof g_pcache_path, "%s/pipelines_%04x_%04x_%08x.bin", vkc_dir(), (unsigned)V.props.vendorID, (unsigned)V.props.deviceID, (unsigned)V.props.driverVersion);
#ifdef __APPLE__
        snprintf(g_pcache_path, sizeof g_pcache_path, "%s/pipelines_%04x_%04x_%08x_%08x.bin", vkc_dir(), (unsigned)V.props.vendorID, (unsigned)V.props.deviceID, (unsigned)V.props.driverVersion, pcache_tag());
        pcache_drop_old();
#endif
        LONG64 tp0 = tk(), tp1;
        LARGE_INTEGER pfq; QueryPerformanceFrequency(&pfq);
        int skip_main = 0;
#ifdef __APPLE__
        skip_main = pcshards_on();
#endif
        FILE *fp = skip_main ? NULL : fopen(g_pcache_path, "rb");
        if (fp) { _fseeki64(fp, 0, SEEK_END); long long n = _ftelli64(fp); _fseeki64(fp, 0, SEEK_SET); if (n > 0 && (data = malloc((size_t)n)) && fread(data, 1, (size_t)n, fp) == (size_t)n) { ci.initialDataSize = (size_t)n; ci.pInitialData = data; } fclose(fp); }
        tp1 = tk();
        if (vkCreatePipelineCache(V.device, &ci, NULL, &g_pcache) != VK_SUCCESS) { ci.initialDataSize = 0; ci.pInitialData = NULL; VKC(vkCreatePipelineCache(V.device, &ci, NULL, &g_pcache)); }
        /* session 11: what the whole-file read costs at every start (file read, then the driver taking the data) */
        printf("nvn_vk: pipeline cache %s: %llu KB read (file read %.0f ms, driver took it in %.0f ms: start-up time on the thread that creates the device)\n", g_pcache_path, (unsigned long long)(ci.initialDataSize >> 10), (double)(tp1 - tp0) * 1000.0 / (double)pfq.QuadPart, (double)(tk() - tp1) * 1000.0 / (double)pfq.QuadPart);
        free(data);
    }
#ifdef __APPLE__
    pcs_open(); { WIN32_FILE_ATTRIBUTE_DATA fa; g_pcs_main = g_pcs_sharded ? 0 : GetFileAttributesExA(g_pcache_path, GetFileExInfoStandard, &fa) && (fa.nFileSizeLow || fa.nFileSizeHigh); }
#endif
    pbin_open();                                   /* (perf-1201) SSBU_VK_PBIN */
    /* Blind prediction (pair x most used pass signatures) is OFF unless SSBU_VK_PREDICT=1: measured on a first run it made
     * 8,418 pipelines of which draws used 324, and kept the workers from the programs being handed over. The look-ahead
     * (scan_list below) names exactly what a batch needs instead. */
    g_predict = D.has_eds3 && D.has_vids && getenv("SSBU_VK_PREDICT") && atoi(getenv("SSBU_VK_PREDICT"));
    g_scan_on = D.has_eds3 && !(getenv("SSBU_VK_LOOKAHEAD") && !atoi(getenv("SSBU_VK_LOOKAHEAD")));
    g_cscan = !(getenv("SSBU_VK_CSCAN") && !atoi(getenv("SSBU_VK_CSCAN")));                              /* session 6: the container scan */
    g_cpredict = D.has_eds3 && D.has_vids && (getenv("SSBU_VK_CPREDICT") ? atoi(getenv("SSBU_VK_CPREDICT")) : 1);      /* and the pipelines of a container's pass signatures for all its pairs */
    g_cscan_log = getenv("SSBU_VK_CSCAN_LOG") && atoi(getenv("SSBU_VK_CSCAN_LOG"));
    if (getenv("SSBU_VK_CSCAN_STEP") && atoi(getenv("SSBU_VK_CSCAN_STEP")) >= 8) g_cscan_step = (uint64_t)atoi(getenv("SSBU_VK_CSCAN_STEP")) & ~7ull;
    if (getenv("SSBU_VK_CSCAN_REACH") && atoi(getenv("SSBU_VK_CSCAN_REACH")) > 0) g_cscan_reach = (uint64_t)atoi(getenv("SSBU_VK_CSCAN_REACH"));
    int ahead = !(getenv("SSBU_VK_PREWARM") && !atoi(getenv("SSBU_VK_PREWARM")));
    FILE *fp = ahead ? fopen(vkc_file(VK_PIPES_BIN), "rb") : NULL;
    if (fp) {
        fseek(fp, 0, SEEK_END); long n = ftell(fp); fseek(fp, 0, SEEK_SET);
        g_pw_rec = malloc((size_t)n + 1);
        g_pw_n = (int)(fread(g_pw_rec, sizeof(PipeRec), (size_t)n / sizeof(PipeRec), fp));
        fclose(fp);
    } else printf(ahead ? "nvn_vk: no ../cache/vk/pipes.bin: a first run on this PC; stages and pipelines are made when the game hands its programs over\n" : "nvn_vk: SSBU_VK_PREWARM=0: the pipeline list of earlier runs is not read\n");
    if (ahead) seed_load();                        /* (amd-shader-prep) the shipped list, merged (pipes_seed.bin) */
    if (g_pw_n) {
        int kept = 0;
        if (!D.has_eds3) for (int i = 0; i < g_pw_n; i++) if (g_pw_rec[i].magic == PIPEREC_MAGIC && !g_pw_rec[i].compute) pkey_tidy(&g_pw_rec[i].k);      /* a history written before: its copies become one below */
        qsort(g_pw_rec, (size_t)g_pw_n, sizeof(PipeRec), piperec_cmp);
        for (int i = 0; i < g_pw_n; i++) if (g_pw_rec[i].magic == PIPEREC_MAGIC && nvk_vl_rec_ok(&g_pw_rec[i].k) && (!kept || memcmp(&g_pw_rec[kept - 1], &g_pw_rec[i], sizeof(PipeRec)))) g_pw_rec[kept++] = g_pw_rec[i];
        g_pw_n = kept;
    }
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    g_pw_nthread = (int)si.dwNumberOfProcessors - 2;
#ifdef _WIN32
    {   const char *o = getenv("SSBU_PREPARE_ONLY"), *w = getenv("SSBU_VK_PREP_ALL");      /* the hidden preparation draws nothing: every processor (11 % less time, 12 against 10). SSBU_VK_PREP_ALL=0: as before */
        if (o && atoi(o) && !(w && w[0] == '0')) g_pw_nthread += 2; }
#endif
    if (g_pw_nthread < 1) g_pw_nthread = 1;
    if (g_pw_nthread > 16) g_pw_nthread = 16;
    if (getenv("SSBU_VK_WORKERS") && atoi(getenv("SSBU_VK_WORKERS")) > 0 && atoi(getenv("SSBU_VK_WORKERS")) <= 16) g_pw_nthread = atoi(getenv("SSBU_VK_WORKERS"));
    g_pw_gate = CreateEventA(NULL, TRUE, FALSE, NULL);
    g_pw_left = g_pw_nthread;
    InitializeConditionVariable(&g_pw_load_cv);
    g_pw_profile_on = getenv("SSBU_VK_PREWARM_PROFILE") && atoi(getenv("SSBU_VK_PREWARM_PROFILE"));      /* PR #33: nvn_vk_prewarm.h */
    g_pw_t0 = tk();
    if (!(pw_order_start() && pw_order_mode() == 1)) pw_workers_start();      /* (round 15) SSBU_VK_PACK_ORDER=1: started by the read-ahead thread */
    g_m4_on = !(getenv("SSBU_VK_HANDOVER") && !atoi(getenv("SSBU_VK_HANDOVER")));
    printf("nvn_vk: %d pipelines listed in ../cache/vk/pipes.bin; %d worker threads; programs are handed to them when the game sets their shaders: %s; key prediction: %s\n", g_pw_n, g_pw_nthread,
           g_m4_on ? "yes" : "no (SSBU_VK_HANDOVER=0)", g_predict ? "blind (SSBU_VK_PREDICT=1)" : g_scan_on ? "look-ahead of every batch" : D.has_eds3 ? "none (SSBU_VK_LOOKAHEAD=0)" : "none (blend state is part of the key on this GPU)");
    if (!(getenv("SSBU_VK_PREWARM_BENCH") && atoi(getenv("SSBU_VK_PREWARM_BENCH")))) prep_start();      /* PR #33: the bench measures the prewarm alone (vkd_init) */
}
/* ---------------------------------------------------------------- look-ahead: what a batch will draw, before it is replayed
 * The lists of a submitted batch are read once for the (stage pair, pass formats, topology class) of every draw. A
 * combination not met before whose stages or pipeline do not exist goes to the FRONT of the worker queue; the replay that
 * follows then finds them made, waits for the one being made, or makes a queued one itself: the work of a frame that needs
 * many new pipelines at once (the first frame of a fight) is spread over all cores instead of done one by one at the draws.
 * Not followed: integer texture formats (taken as bound now) and, without extended dynamic state 3, anything. */
typedef struct { Prog *prog[2]; int ncol, nattr, sig_ok, attr_new; TargetRef col[8], depth; uint32_t vattr[32], ints, sints, sig_tag; uint8_t logic; PKey sig; } Scan;
static uint64_t g_scan_seen[8192];
static void scan_sig(Scan *s) {
    memset(&s->sig, 0, sizeof s->sig);
    s->sig_ok = pkey_targets_of(&s->sig, s->ncol, s->col, &s->depth) && (s->ncol || s->depth.tex);
    s->sig_tag = (uint32_t)fnv(0xcbf29ce484222325ULL, &s->sig, sizeof s->sig);
}
static void scan_begin(Scan *s) {
    s->prog[0] = R.prog[0]; s->prog[1] = R.prog[1]; s->ncol = R.ncol; memcpy(s->col, R.col, sizeof s->col); s->depth = R.depth;
    s->nattr = R.nattr; memcpy(s->vattr, R.vattr, sizeof s->vattr); s->attr_new = 1; s->logic = R.logic;
    scan_sig(s);
}
static void scan_draw(Scan *s, unsigned prim) {
    static const uint8_t tclass[7] = {0, 1, 1, 1, 2, 2, 2};
    Prog *p0 = s->prog[0], *p1 = s->prog[1];
    if (!p0 || prim > 6 || !s->sig_ok || !p0->st[0].code || (p1 && !p1->st[1].code) || p0->dead || (p1 && p1->dead)) return;
    if (s->attr_new) {                             /* which attributes are integers (as draw_prepare) */
        s->ints = s->sints = 0; s->attr_new = 0;
        for (int i = 0; i < 16 && i < s->nattr; i++) {
            int nf = (int)(s->vattr[i] & 0xff), k = nf >= 0x6D ? nf - 0x6D : (nf - 1) % 12;
            if (((nf >= 1 && nf <= 0x30) || (nf >= 0x6D && nf <= 0x78)) && (k == 2 || k == 3 || k == 7 || k == 8 || k == 10 || k == 11)) { s->ints |= 1u << i; if (k == 3 || k == 8 || k == 11) s->sints |= 1u << i; }
            if (nf == 0x3E) s->ints |= 1u << i;
            if (nf == 0x6A) { s->ints |= 1u << i; s->sints |= 1u << i; }
        }
    }
    uint64_t w[6] = {(uint64_t)(uintptr_t)p0->st[0].code ^ ((uint64_t)p0->serial << 44), p1 ? (uint64_t)(uintptr_t)p1->st[1].code ^ ((uint64_t)p1->serial << 44) : 0, s->sig_tag, tclass[prim] | (uint64_t)s->logic << 8 | (uint64_t)(p1 ? p1->sample_shading & 1 : 0) << 16,
                     (uint64_t)s->ints << 32 | s->sints, (uint64_t)R.tex_int[0] << 32 | R.tex_int[1]};
    uint64_t tag = fnv(0xcbf29ce484222325ULL, w, sizeof w) | 1;
    unsigned slot = (unsigned)(tag >> 20) & 8191;
    if (g_scan_seen[slot] == tag) return;
    g_scan_seen[slot] = tag;
    uint32_t key0[4] = {s->ints, s->sints, R.tex_int[0], R.tex_sint[0]}, key1[4] = {0, 0, R.tex_int[1], R.tex_sint[1]};
    VStage *vs = p0->st[0].vk, *fs = p1 ? p1->st[1].vk : NULL;
    int fs_made = !p1 || (fs && fs->state == 2 && fs->fo == 0 && key_fits(1, key1, fs->key, fs->dep, fs->tex_units));
    int vs_made = fs_made && vs && vs->state == 2 && key_fits(0, key0, vs->key, vs->dep, vs->tex_units) && vs->fo == (fs && fs->ok ? fs->in_attr & ~(vs->out_attr & ~vs->fo) : 0);
    PKey k = s->sig;
    k.topo_class = tclass[prim]; k.logic = s->logic; k.sshade = p1 ? (uint8_t)p1->sample_shading : 0;
    if (vs_made && fs_made) {
        if (!vs->ok || (fs && !fs->ok) || !D.has_vids) return;      /* V_novids: the look-ahead does not know the vertex layout */
        k.vs = vs->id; k.fs = fs ? fs->id : 0;
        uint64_t h = fnv(0xcbf29ce484222325ULL, &k, sizeof k);
        EnterCriticalSection(&g_sh_lock);
        Pipe *pf = pipe_find(&k, h);
        if (!pf && !scan_makes()) g_scan_not++;
        else if (!pf || pf->state == 0) {          /* not there, or waiting in the background queue: to the front */
            Job *j = calloc(1, sizeof *j);
            j->kind = 1; j->pipe = pf ? pf : pipe_new(&k, vs, fs, h, 0);
            job_push_front(j);
            g_scan_pipes++;
        }
        LeaveCriticalSection(&g_sh_lock);
        return;
    }
    SSrc a, b;
    if (!ssrc_of(&a, p0, 0)) return;
    int has_f = p1 && ssrc_of(&b, p1, 1);
    Job *j = calloc(1, sizeof *j + (size_t)a.code_len + a.cdata_size + 16 + (has_f ? (size_t)b.code_len + b.cdata_size + 16 : 0));
    uint8_t *d = j->data;
    j->kind = 2; j->k = k; memcpy(j->key0, key0, 16); memcpy(j->key1, key1, 16);
    job_copy_src(j, &d, 0, &a);
    if (has_f) job_copy_src(j, &d, 1, &b);
    EnterCriticalSection(&g_sh_lock);
    job_push_front(j);
    g_scan_jobs++;
    LeaveCriticalSection(&g_sh_lock);
}
static void scan_list(uint64_t handle, int depth, Scan *s) {
    size_t len = 0;
    uint8_t *data = nvn_front_list(handle, &len);
    if (!data) return;
    for (size_t off = 0; off + sizeof(Cmd) <= len;) {
        const Cmd *m = (const Cmd *)(data + off);
        const uint64_t *a = m->a;
        if (m->size < sizeof(Cmd)) break;
        switch (m->op) {
        case OP_PROGRAM: for (int st = 0; st < 2; st++) if (a[1] & (1u << st)) { Prog *p = P(a[0]); s->prog[st] = p && !p->dead && p->st[st].state ? p : NULL; } break;
        case OP_TARGETS: {
            const TargetRef *col = (const TargetRef *)BLOB(m), *dep = col + 8;
            int n = (int)a[0] < 8 ? (int)a[0] : 8;
            memset(s->col, 0, sizeof s->col); memset(&s->depth, 0, sizeof s->depth); s->ncol = 0;
            for (int i = 0; i < n; i++) if (col[i].tex && !col[i].tex->dead) { s->col[i] = col[i]; s->ncol = i + 1; }
            if (dep->tex && !dep->tex->dead) s->depth = *dep;
            scan_sig(s);
            break;
        }
        case OP_VATTR: s->nattr = (int)a[0] < 32 ? (int)a[0] : 32; memcpy(s->vattr, BLOB(m), (size_t)s->nattr * 4); s->attr_new = 1; break;
        case OP_COLOR: s->logic = ((const uint8_t *)&a[0])[1]; break;
        case OP_DRAW_ARRAYS: case OP_DRAW_ELEMENTS: scan_draw(s, (unsigned)a[0]); break;
        case OP_CALL: for (int i = 0; i < (int)a[0]; i++) { uint64_t h; memcpy(&h, BLOB(m) + i * 8, 8); if (depth < 8) scan_list(h, depth + 1, s); } break;
        default: break;
        }
        off += m->size;
    }
}
static int hold_count_on(void);
static void prep_title(void);
static void hold_progress(LONG64 *done, LONG64 *total);
static DWORD pw_gate_second(void) {                /* g_pw_gate, waited for one second; on macOS and Linux the loading animation goes on */
#ifndef _WIN32
    int nvn_vk_boot_paint(int busy);
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    LONG64 t0 = tk();
    for (int ms; (ms = nvn_vk_boot_paint(0)) > 0;) {
        if (WaitForSingleObject(g_pw_gate, (DWORD)ms) != WAIT_TIMEOUT) return WAIT_OBJECT_0;
        if (tk() - t0 >= fq.QuadPart) return WAIT_TIMEOUT;
    }
#endif
    return WaitForSingleObject(g_pw_gate, 1000);
}
static void prewarm_wait(void) {                   /* render thread, before its first batch */
    if (g_pw_waited) return;
    g_pw_waited = 1;
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    LONG64 t0 = tk();
    if (hold_count_on()) {                         /* (amd-start-hold) the title / Kirby percent moves while the first batch waits; a log line every 10 s */
        for (int n = 1; pw_gate_second() == WAIT_TIMEOUT; n++) {
            prep_title();
            if (n % 10 == 0) { LONG64 a, b; hold_progress(&a, &b); LONG nx = g_pw_next; printf("nvn_vk: the first batch waits for the pipelines of earlier runs: %ld of %d taken, %.0f s so far; the start shows %lld of %lld (%d %%)\n", nx < g_pw_n ? nx : (LONG)g_pw_n, g_pw_n, (double)(tk() - t0) / (double)fq.QuadPart, (long long)a, (long long)b, b > 0 ? (int)(a * 100 / b) : 0); fflush(stdout); }
        }
    } else while (pw_gate_second() == WAIT_TIMEOUT) {}
    printf("nvn_vk: pipelines made ahead: %lld of %d listed (%lld stages from their records, %lld entries without their stage files) in %.0f ms on %d threads; the first batch waited %.0f ms for them\n",
           (long long)g_pw_pipes, g_pw_n, (long long)g_pw_stages, (long long)g_pw_failed, (double)(g_pw_t1 - g_pw_t0) * 1000.0 / (double)fq.QuadPart, g_pw_nthread, (double)(tk() - t0) * 1000.0 / (double)fq.QuadPart);
    fflush(stdout);
    pw_profile_report(g_pw_nthread);               /* PR #33: SSBU_VK_PREWARM_PROFILE=1 */
    pbin_report("after the pipelines of earlier runs");      /* (perf-1201) */
    pw_loads_free();
    free(g_pw_rec); g_pw_rec = NULL;
    if (g_pw_ilv_jobs || g_pw_ilv_prep) printf("nvn_vk: while the pipelines of earlier runs were made, the workers also ran %lld jobs the game handed over and %lld jobs of the preparation's start-up hold (SSBU_VK_PW_INTERLEAVE=0: none)\n", (long long)g_pw_ilv_jobs, (long long)g_pw_ilv_prep);
    InterlockedExchange(&g_pw_freed, 1);           /* (amd-start-hold) seed_late_queue may use pw_stage again */
}
static void m4_report(void) {
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    if (D.has_gpl) {
        double q = 1000.0 / (double)fq.QuadPart;
        printf("nvn_vk_gpl: pair libraries compiled by the workers: %lld (%.0f ms of worker time; %lld of them asked for as shared vertex stage x fragment stage without a program of its own: %d such fragment stages, %d shared vertex stages); "
               "PAIR LIBRARY COMPILED AT A DRAW (a hold): %lld, %.1f ms, longest %.2f ms; waited for at a draw or by a worker: %lld, %.1f ms | pipelines LINKED at a draw from ready libraries: %lld (%lld in fight frames), %.1f ms in all, longest %.2f ms; linked by workers: %lld, %.0f ms; %d fragment output libraries\n",
               (long long)g_gpl_made, (double)g_gpl_made_tk * q, (long long)g_gpl_cross, g_nfo, g_nshvs, (long long)g_gpl_draw, (double)g_gpl_draw_tk * q, (double)g_gpl_draw_max * q, (long long)g_gpl_wait, (double)g_gpl_wait_tk * q,
               (long long)g_gpl_dlink, (long long)g_gpl_dlink_fight, (double)g_gpl_dlink_tk * q, (double)g_gpl_dlink_max * q, (long long)g_gpl_link, (double)g_gpl_link_tk * q, g_nolib);
    }
    if (D.has_gpl) {
        double q2 = 1000.0 / (double)fq.QuadPart;
        printf("nvn_vk_feedback: the driver's creation feedback: stage libraries: %lld pipeline-cache HITS, %lld COMPILED NOW (%.0f ms of driver time), %lld without feedback | links: %lld hits, %lld compiled now (%.0f ms), %lld without feedback | "
               "on the render thread in FIGHT frames: libraries %lld hits (%.1f ms) / %lld compiled (%.1f ms); links %lld hits (%.1f ms) / %lld not hits (%.1f ms)\n",
               (long long)g_fb_hit[0], (long long)g_fb_miss[0], (double)g_fb_miss_ns[0] / 1e6, (long long)g_fb_none[0], (long long)g_fb_hit[1], (long long)g_fb_miss[1], (double)g_fb_miss_ns[1] / 1e6, (long long)g_fb_none[1],
               (long long)g_fb_fhit[0], (double)g_fb_fhit_tk[0] * q2, (long long)g_fb_fmiss[0], (double)g_fb_fmiss_tk[0] * q2, (long long)g_fb_fhit[1], (double)g_fb_fhit_tk[1] * q2, (long long)g_fb_fmiss[1], (double)g_fb_fmiss_tk[1] * q2);
    }
    if (D.has_gpl) printf("nvn_vk_gpl: mode %s; pipelines linked again with optimisation by the workers: %lld of %lld queued, %.0f ms of worker time\n", gpl_sep() ? "2 (a library per stage)" : "1 (a library per stage pair)", (long long)g_gpl_opt_n, (long long)g_gpl_opt_q, (double)g_gpl_opt_tk * 1000.0 / (double)fq.QuadPart);
    printf("nvn_vk_skip: shader_wait = %s; draws left out because a stage or pipeline was not ready: %lld in %lld frames (stage not ready %lld, pipeline not ready %lld)\n", skip_on() ? "skip (near a fight)" : "hold", (long long)g_skip_n, (long long)g_skip_frames, (long long)g_skip_stage, (long long)g_skip_pipe);
    late_print();
    if (g_seed_on) printf("nvn_vk_seed: the shipped list: %d entries %s: %lld (there already %lld, stages missing %lld)\n", g_seed_n,
                          g_seed_late && g_seed_late_t0 ? "not in the start-up prewarm (SSBU_VK_SEED_LATE); made in the background pass of this prepared start" : g_seed_late ? "not in the start-up prewarm (SSBU_VK_SEED_LATE); made after the preparation of this run" : "merged; made after the preparation of this run",
                          (long long)g_seed_made, (long long)g_seed_had, (long long)g_seed_missing);
    if (g_seed_out_n || g_seed_out_skip) printf("nvn_vk_seed: COLLECTION (SSBU_VK_SEED_OUT): %lld pipelines written, %lld not (a stage without its code hash: from a record, or internal)\n", (long long)g_seed_out_n, (long long)g_seed_out_skip);
    if (g_pix_ready) printf("nvn_vk_prep: containers announced whole from the index: %lld because a pool was laid over their code, %lld because one of their programs was handed over (%lld of all these while IN A FIGHT), %lld variations queued; pools looked up: %lld found in the index, %lld not; programs handed over whose variation several files hold (no container named): %lld; header searches not made near a fight: %lld\n",
                            (long long)g_pix_ann_pool, (long long)g_pix_ann_prog, (long long)g_pix_ann_fight, (long long)g_pix_ann_vars, (long long)g_pix_pool_hit, (long long)g_pix_pool_miss, (long long)g_pix_ambiguous, (long long)g_cs_skipped);
    if (g_prep_state == 1 || g_prep_state == 2) { prep_line(g_prep_state == 2 ? "report (finished)" : "report (NOT finished)"); printf("nvn_vk_prep: fight frames that passed while it ran: %lld; times the render thread raised the workers' priority because it had to wait for one: %lld; loading-screen frames that also waited for the containers kept in memory: %lld, %.0f ms in all\n", (long long)g_prep_fight_frames, (long long)g_boosts, (long long)g_bar_keep_n, (double)g_bar_keep_tk * 1000.0 / (double)fq.QuadPart); }
    printf("nvn_vk_barrier: loading-screen frames held for the workers: %lld, %.0f ms in all, longest %.0f ms, time-outs %lld | progress bar: %lld extra presents of a held loading screen, %lld normal frames with the thin bar (store / preparation running, no fight near)\n", (long long)g_bar_n, (double)g_bar_tk * 1000.0 / (double)fq.QuadPart, (double)g_bar_max * 1000.0 / (double)fq.QuadPart, (long long)g_bar_timeout, (long long)g_ovl_presents, (long long)g_ovl_frames);
    for (int i = 0; i < g_rtlog_n; i++) printf("nvn_vk_rt: %d x %d (mip level %d), %d colour targets (first format 0x%x), depth format 0x%x: %lld passes, %lld of them in fight frames, first in frame %lld\n", g_rtlog[i].w, g_rtlog[i].h, g_rtlog[i].lv, g_rtlog[i].ncol, g_rtlog[i].cf, g_rtlog[i].df, g_rtlog[i].n, g_rtlog[i].fight, g_rtlog[i].first);
    double k = 1000.0 / (double)fq.QuadPart;
    LONG64 n = 0, t = 0;
    for (int i = 0; i < H_N; i++) { n += g_hold_n[i]; t += g_hold_tk[i]; }
    printf("nvn_vk: texture descriptor sets: %lld reused after a full comparison of their lists, %lld hash hits with a different list (given a set of their own); samplers given a dummy because the texture is of another kind than the shader declares: %lld\n", (long long)R.sets_reused, (long long)R.tset_collisions, (long long)R.dummy_kind);
    printf("nvn_vk_m4: holds of the render thread at a draw: %lld, %.0f ms in all, longest %.1f ms (stage made at the draw %lld / %.0f ms, stage waited for %lld / %.0f ms, pipeline made at the draw %lld / %.0f ms, pipeline waited for %lld / %.0f ms)\n",
           (long long)n, (double)t * k, (double)g_hold_max * k, (long long)g_hold_n[0], (double)g_hold_tk[0] * k, (long long)g_hold_n[1], (double)g_hold_tk[1] * k, (long long)g_hold_n[2], (double)g_hold_tk[2] * k, (long long)g_hold_n[3], (double)g_hold_tk[3] * k);
#ifdef __APPLE__
    {   LARGE_INTEGER fq; QueryPerformanceFrequency(&fq); double f = 1000.0 / (double)fq.QuadPart;
        printf("nvn_vk_metal: %lld new pipelines, %.1f ms each (%d caches); %lld compute pipelines, %.1f ms each; %lld stages tidied, %.1f ms each, %.1f -> %.1f MB\n", (long long)g_pcs_n, g_pcs_n ? (double)g_pcs_tk * f / (double)g_pcs_n : 0.0, g_pcs_merge ? PCS_N : 1, (long long)g_pcs_cn, g_pcs_cn ? (double)g_pcs_ctk * f / (double)g_pcs_cn : 0.0,
               (long long)g_slim_n, g_slim_n ? (double)g_slim_tk * f / (double)g_slim_n : 0.0, (double)g_slim_in / 1048576.0, (double)g_slim_out / 1048576.0); }
#endif
    printf("nvn_vk_m4: workers: %lld programs handed over, %lld stages made by them, %lld pipelines made by them; look-ahead: %lld pipelines and %lld draws with stages still to make sent ahead, %.0f ms of reading in all; blind prediction: %lld keys, %lld used; pass signatures %d; nvnProgramSetShaders held its caller %lld times, %.0f ms in all\n",
           (long long)g_w_progs, (long long)g_w_stages, (long long)g_w_pipes, (long long)g_scan_pipes, (long long)g_scan_jobs, (double)g_tm[9] * k, (long long)g_pred_made, (long long)g_pred_used, g_nsig, (long long)g_set_held, (double)g_set_held_tk * k);
    if (g_scan_not) printf("nvn_vk_m4: look-ahead: %lld pipelines not made (the shipped list is in use: a draw that needs one makes it; SSBU_VK_SCANPIPE=2: made ahead)\n", (long long)g_scan_not);
    printf("nvn_vk_cscan: searches for a container header: %lld made (%lld given up at their time budget); answered by an interval a failed search had proved empty: %lld at once, %lld after looking at the steps above it\n", (long long)g_cs_search, (long long)g_cs_gaveup, (long long)g_cs_neg_hit, (long long)g_cs_neg_ext);
    printf("nvn_vk_cscan: container scan %s: %lld containers scanned (%d known), %lld variations, %lld handed to the workers (%lld KB of code copied), %lld pairs found, %.0f ms of the guest threads' time; pipelines made for a container's pass signatures: %lld (counted in the keys above), background jobs %lld queued / %lld done\n",
           g_cscan ? "on" : "off (SSBU_VK_CSCAN=0)", (long long)g_cs_scans, g_ncont, (long long)g_cs_vars, (long long)g_cs_jobs, (long long)(g_cs_bytes >> 10), (long long)g_cs_pairs, (double)g_cs_tk * k, (long long)g_cs_pred, (long long)g_bq_queued, (long long)g_bq_done);
}
static void m4_stop(void) {
    if (!g_pw_nthread) return;
    prewarm_wait();
    EnterCriticalSection(&g_sh_lock);
    g_m4_on = 0; g_m4_quit = 1;
    WakeAllConditionVariable(&g_jq_cv);
    LeaveCriticalSection(&g_sh_lock);
    WaitForMultipleObjects((DWORD)g_pw_nthread, g_pw_thread, TRUE, 60000);
    for (int i = 0; i < g_pw_nthread; i++) CloseHandle(g_pw_thread[i]);
    g_pw_nthread = 0;
    if (g_prep_thread) { WaitForSingleObject(g_prep_thread, 30000); CloseHandle(g_prep_thread); g_prep_thread = NULL; }
    m4_report();
}
/* ---- Session 12: WHERE the driver's pipeline cache is written. The owner's freeze (2026-10-12): the preparation thread, at
 * its end, called vkGetPipelineCacheData on the ONE live cache (0.9-1 GB; twice: size, then data) while the game was being
 * played. The driver serialises under the cache's own lock; every pipeline creation and every library link of a draw takes
 * the same lock, so the render thread stood still for as long as the serialisation took, and the serialising thread ran BELOW
 * normal priority: on a PC whose CPUs are busy it is hardly scheduled, so seconds became a minute (a priority inversion
 * through the driver's lock). Now the live cache is serialised only (1) by the render thread itself while the loading barrier
 * holds a loading screen (no draw is waiting, the thread that holds the lock is the one that would wait for it, the file is
 * written by a thread of its own), and (2) on the exit path. The preparation's marker is written with the file, not before:
 * a run that dies before either leaves no marker and the next start prepares again (record reads and cache hits).
 * One call with a buffer sized from the file on disk instead of two (the size query serialises too); the two-call form is
 * the fallback. SSBU_VK_PCSAVE=prep = the old behaviour (the preparation thread saves at once): for the comparison only. */
static char g_prep_marker[240];
static volatile LONG g_pcsave_want;                /* the preparation finished: cache + marker to be written at the next safe point */
static volatile LONG64 g_gap_prev, g_gap_max;      /* nvn_vk_draw.c vk_present2: the longest time between two frames that reached the window since g_gap_max was cleared */
static int g_prep_limited;                         /* SSBU_VK_PREP_LIMIT (test): not the whole game: no marker */
static HANDLE g_pcw_thread;
typedef struct { void *data; size_t n; int marker, where, one_call, prio; LONG64 t_get, t_q;
#ifdef __APPLE__
    int sharded; void *sdata[PCS_N]; size_t sn[PCS_N]; volatile LONG snext, sfiles, sbad; volatile LONG64 sraw, sdisk;
#endif
} PcWrite;
extern volatile LONG g_pcache_saving;             /* (amd-fixes) display.c: a save is in progress (read-out or file write): the end of the game waits for it */
#ifdef __APPLE__
/* Every part used to be read out before the first was written: the whole cache open in memory at the end of the preparation (1.3 GB, its
 * highest point). On the exit path a thread now holds one: reads it out, packs it, writes it. The render thread's saves only read out here
 * (nobody may wait for more); their writer's thread packs. */
static int pcs_write_part(PcWrite *w, int i) {
    char sp[VKC_PATH + 16], tmp[VKC_PATH + 24]; int ok = 0;
    w->sdata[i] = pcs_pack(w->sdata[i], &w->sn[i]);
    InterlockedAdd64(&w->sdisk, (LONG64)w->sn[i]);
    pcs_path(sp, sizeof sp, i);
    snprintf(tmp, sizeof tmp, "%s.tmp", sp);
    FILE *fp = fopen(tmp, "wb");
    if (fp) { ok = fwrite(w->sdata[i], 1, w->sn[i], fp) == w->sn[i]; ok = !fclose(fp) && ok; if (ok) ok = MoveFileExA(tmp, sp, MOVEFILE_REPLACE_EXISTING) != 0; }
    free(w->sdata[i]); w->sdata[i] = NULL;
    return ok;
}
static DWORD WINAPI pcs_save_thread(void *arg) {
    PcWrite *w = arg;
    for (LONG i; (i = InterlockedIncrement(&w->snext) - 1) < g_pcs_parts;) {
        if (!g_pcs[i]) continue;
        size_t sn = 0; void *sd = NULL;
        AcquireSRWLockExclusive(&g_pcs_lk[i]);
        if (vkGetPipelineCacheData(V.device, g_pcs[i], &sn, NULL) == VK_SUCCESS && sn > 0) {
            sd = malloc(sn);
            if (sd && vkGetPipelineCacheData(V.device, g_pcs[i], &sn, sd) != VK_SUCCESS) { free(sd); sd = NULL; }
        }
        ReleaseSRWLockExclusive(&g_pcs_lk[i]);
        if (!sd) { if (sn) InterlockedIncrement(&w->sbad); continue; }
        InterlockedAdd64(&w->sraw, (LONG64)sn);
        w->sdata[i] = sd; w->sn[i] = sn;
        if (w->where == 0) { if (pcs_write_part(w, i)) InterlockedIncrement(&w->sfiles); else InterlockedIncrement(&w->sbad); }
    }
    return 0;
}
#endif
static void pcache_write(PcWrite *w) {
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    char tmp[VKC_PATH + 16];
    LONG64 t0 = tk();
    int ok = 0;
#ifdef __APPLE__
    if (w->sharded) {
        for (int i = 0; i < PCS_N; i++) if (w->sdata[i]) { if (pcs_write_part(w, i)) w->sfiles++; else w->sbad++; }
        ok = !w->sbad && w->sfiles;
        LONG64 t1 = tk();
        printf("nvn_vk: pipeline cache shards %s (%ld/%d files): %llu KB, packed %llu KB, %s; read out%s in %.0f ms; file written in %.0f ms\n",
               ok ? "saved" : "NOT SAVED", (long)w->sfiles, g_pcs_parts, (unsigned long long)w->sraw >> 10, (unsigned long long)w->sdisk >> 10,
               w->where == 0 ? "on the exit path" : "by the render thread", w->where == 0 ? ", packed and written" : "",
               (double)w->t_get * 1000.0 / (double)fq.QuadPart, (double)(t1 - t0) * 1000.0 / (double)fq.QuadPart);
        if (ok && w->marker && !g_prep_limited && g_prep_marker[0]) {
            FILE *mf = fopen(g_prep_marker, "wb");
            if (mf) { fprintf(mf, "%d containers, %lld variations\n", g_prep_nfiles, (long long)g_prep_vars); fclose(mf); printf("nvn_vk_prep: marker %s written with the pipeline cache shards: the next start skips the preparation\n", g_prep_marker); }
            DeleteFileA("../cache/vk/stage_library_refused.txt");
        }
        fflush(stdout);
        InterlockedDecrement(&g_pcache_saving);
        return;
    }
#endif
    snprintf(tmp, sizeof tmp, "%s.tmp", g_pcache_path);
    FILE *fp = fopen(tmp, "wb");
    {   /* (amd-fixes) TEST ONLY: SSBU_VK_PCSAVE_TEST_DELAY=<ms>: a slow disk / a 0.9 GB file, to see the end of the game wait for the write */
        const char *e = getenv("SSBU_VK_PCSAVE_TEST_DELAY");
        if (e && atoi(e) > 0) { printf("nvn_vk: TEST: the pipeline cache file write is made %d ms longer (SSBU_VK_PCSAVE_TEST_DELAY)\n", atoi(e)); fflush(stdout); Sleep((DWORD)atoi(e)); }
    }
    if (fp) { ok = fwrite(w->data, 1, w->n, fp) == w->n; fclose(fp); if (ok) ok = MoveFileExA(tmp, g_pcache_path, MOVEFILE_REPLACE_EXISTING) != 0; }
    LONG64 t1 = tk();
    if (w->where == 2) Sleep(300);                 /* the frame that was held behind the driver's lock has been presented by now */
    printf("nvn_vk: pipeline cache %s: %llu KB, %s; vkGetPipelineCacheData %.0f ms (%s), on a thread of priority %d; file written in %.0f ms%s; longest time between two presented frames while the cache was read out: %.0f ms (frame %lld, %s)\n",
           ok ? "saved" : "NOT SAVED (the file could not be written)", (unsigned long long)(w->n >> 10),
           w->where == 0 ? "on the exit path" : w->where == 1 ? "by the render thread inside a held loading screen" : w->where == 3 ? "by the render thread at a loading screen or after the window was closed (SSBU_VK_PCSAVE_LOADING)" : "BY THE PREPARATION THREAD DURING PLAY (SSBU_VK_PCSAVE=prep: the behaviour before session 12)",
           (double)w->t_get * 1000.0 / (double)fq.QuadPart, w->one_call ? "one call" : "two calls: size, then data", w->prio, (double)(t1 - t0) * 1000.0 / (double)fq.QuadPart, (w->where == 1 || w->where == 3) ? " by a thread of its own" : "",
           (double)g_gap_max * 1000.0 / (double)fq.QuadPart, (long long)nvn_front_frame_next(), g_in_fight ? "IN A FIGHT" : "no fight");
    if (ok && w->marker && !g_prep_limited && g_prep_marker[0]) {
        FILE *mf = fopen(g_prep_marker, "wb");
        if (mf) { fprintf(mf, "%d containers, %lld variations\n", g_prep_nfiles, (long long)g_prep_vars); fclose(mf); printf("nvn_vk_prep: marker %s written with the pipeline cache: the next start skips the preparation\n", g_prep_marker); }
        DeleteFileA("../cache/vk/stage_library_refused.txt");      /* a whole preparation with libraries: an old single refusal is forgotten */
    }
    fflush(stdout);
    free(w->data);
    InterlockedDecrement(&g_pcache_saving);
}
static DWORD WINAPI pcw_main(void *arg) { PcWrite *w = arg; pcache_write(w); free(w); return 0; }
/* TEST ONLY (with SSBU_VK_PCSAVE=prep): while the preparation thread reads the cache out, this thread (normal priority) makes
 * the library of a stage that already has one, again and again: a hit of the same pipeline cache, what a draw's link or a
 * worker does. Its longest call says whether the driver makes pipeline creation wait behind vkGetPipelineCacheData. */
static volatile LONG g_pcprobe_stop;
static LONG64 g_pcprobe_max, g_pcprobe_n, g_pcprobe_before;
static DWORD WINAPI pcprobe_main(void *arg) {
    VStage *src = NULL;
    (void)arg;
    EnterCriticalSection(&g_sh_lock);
    for (int i = 0; i < 4096 && !src; i++) for (VStage *v = g_vstage[i]; v; v = v->next) if (v->ok && v->stage == 1 && v->lib_state == 2 && v->mod && !v->temp) { src = v; break; }
    LeaveCriticalSection(&g_sh_lock);
    if (!src) return 0;
    for (int round = 0; !g_pcprobe_stop || round < 20; round++) {
        static VStage t;
        int how;
        t = *src; t.lib = NULL; t.lib2 = NULL; t.lib_state = 0; t.lib2_state = 0; t.temp = 1;
        LONG64 t0 = tk();
        stagelib_ensure(&t, 0, &how);
        LONG64 dt = tk() - t0;
        if (t.lib) vkDestroyPipeline(V.device, t.lib, NULL);
        if (round < 20) { if (dt > g_pcprobe_before) g_pcprobe_before = dt; if (round == 19) SetEvent((HANDLE)arg); }      /* 20 calls before the read-out begins */
        else { g_pcprobe_n++; if (dt > g_pcprobe_max) g_pcprobe_max = dt; }
        Sleep(2);
    }
    return 0;
}
/* where: 0 the exit path, 1 the render thread inside a held loading screen, 2 the preparation thread at once (old behaviour),
 * 3 (amd-fixes) the render thread at a loading screen or after the window was closed (pcache_save_live) */
static void pcache_save_at(int where, int marker) {
    size_t n = 0;
    VkResult r = VK_INCOMPLETE;
    void *data = NULL;
    int one = 0;
    if (where == 0) pbin_leave();
    if (!g_pcache) return;
    if (where == 0 && g_pcw_thread) {      /* (amd-fixes) a save of pcache_save_live still being written: the exit waits for it (at most 60 s), whatever follows */
        if (WaitForSingleObject(g_pcw_thread, 0) != WAIT_OBJECT_0) { printf("nvn_vk: exit: waiting for the pipeline cache file being written\n"); fflush(stdout); }
        WaitForSingleObject(g_pcw_thread, 60000); CloseHandle(g_pcw_thread); g_pcw_thread = NULL;
    }
    if (where == 0) {       /* session 14: the exit path rewrote the whole file (0.9 GB: 5-11 s with the window still there) even when nothing was added */
        const char *e = getenv("SSBU_VK_PCSAVE");
        WIN32_FILE_ATTRIBUTE_DATA fa0;
        LONG64 added = g_pc_dirty - g_pc_dirty_saved;
        int have_file = GetFileAttributesExA(g_pcache_path, GetFileExInfoStandard, &fa0) && (fa0.nFileSizeLow || fa0.nFileSizeHigh);
#ifdef __APPLE__
        if (g_pcs_sharded) have_file = pcs_have_shards();
#endif
        if (have_file && !marker && added < 8 && !(e && !strcmp(e, "always"))) {      /* under 8 new entries: not worth 0.9 GB of writing (run s14prep1: 1 entry = 11 s of exit); they are made again next time, a few ms */
            printf("nvn_vk: pipeline cache NOT rewritten at exit: %lld creations were added since %s (under 8: not worth rewriting the file; SSBU_VK_PCSAVE=always writes it anyway)\n", (long long)added, g_pc_dirty_saved ? "the last save of this run" : "it was read at start");
            fflush(stdout);
            return;
        }
        printf("nvn_vk: pipeline cache: %lld creations since %s were not in it%s: written at exit\n", (long long)added, g_pc_dirty_saved ? "the last save" : "the start", marker ? " and the preparation's marker is due" : !have_file ? " and there is no file yet" : "");
    }
    if (g_pcw_thread) { WaitForSingleObject(g_pcw_thread, where ? 0 : 60000); if (where && WaitForSingleObject(g_pcw_thread, 0) != WAIT_OBJECT_0) return; CloseHandle(g_pcw_thread); g_pcw_thread = NULL; }
    g_pc_dirty_saved = g_pc_dirty;                 /* (amd-fixes) after the check above: a save given up because the last one is still being written keeps its count */
    InterlockedIncrement(&g_pcache_saving);        /* (amd-fixes) until pcache_write has written the file (or the read-out failed) */
    HANDLE probe = NULL, ready = NULL;
    if (where == 2) { ready = CreateEventA(NULL, TRUE, FALSE, NULL); g_pcprobe_stop = 0; probe = CreateThread(NULL, 0, pcprobe_main, ready, 0, NULL); WaitForSingleObject(ready, 3000); }
    g_gap_max = 0;
    LONG64 t0 = tk();
#ifdef __APPLE__
    if (g_pcs_sharded) {
        PcWrite *w = calloc(1, sizeof *w);
        if (!w) { InterlockedDecrement(&g_pcache_saving); return; }
        w->sharded = 1; w->marker = marker; w->where = where; w->prio = GetThreadPriority(GetCurrentThread());
        LONG64 ts0 = tk();
        HANDLE st[3];
        for (int i = 0; i < 3; i++) st[i] = CreateThread(NULL, 0, pcs_save_thread, w, 0, NULL);
        pcs_save_thread(w);
        for (int i = 0; i < 3; i++) if (st[i]) { WaitForSingleObject(st[i], INFINITE); CloseHandle(st[i]); }
        w->n = (size_t)w->sraw; w->t_get = tk() - ts0; w->t_q = tk();
        if (where == 1 || where == 3) { g_pcw_thread = CreateThread(NULL, 0, pcw_main, w, 0, NULL); if (!g_pcw_thread) { pcache_write(w); free(w); } }
        else { pcache_write(w); free(w); }
        return;
    }
    pcs_all();
#endif
    if (where != 2) {                             /* one call: the buffer is sized from the file of the last save */
        WIN32_FILE_ATTRIBUTE_DATA fa;
        if (GetFileAttributesExA(g_pcache_path, GetFileExInfoStandard, &fa) && (fa.nFileSizeLow || fa.nFileSizeHigh)) {
            n = (size_t)(((uint64_t)fa.nFileSizeHigh << 32) | fa.nFileSizeLow);
            n += n / 8 + (64u << 20);
            if ((data = malloc(n)) != NULL) { r = vkGetPipelineCacheData(V.device, g_pcache, &n, data); if (r == VK_SUCCESS) one = 1; else { free(data); data = NULL; } }
        }
    }
    if (!data) {
        n = 0;
        if (vkGetPipelineCacheData(V.device, g_pcache, &n, NULL) != VK_SUCCESS || !n) { InterlockedDecrement(&g_pcache_saving); return; }
        n += n / 8 + (16u << 20);                 /* the workers may add to it between the two calls (a preparation that was stopped) */
        if (!(data = malloc(n))) { InterlockedDecrement(&g_pcache_saving); return; }
        if (vkGetPipelineCacheData(V.device, g_pcache, &n, data) != VK_SUCCESS) { free(data); InterlockedDecrement(&g_pcache_saving); return; }
    }
    if (probe) {
        LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
        g_pcprobe_stop = 1; WaitForSingleObject(probe, 30000); CloseHandle(probe); CloseHandle(ready);
        printf("nvn_vk: TEST probe: a stage library made again from the same cache by another thread (normal priority): longest call %.1f ms in the 20 calls BEFORE the read-out, %.1f ms in the %lld calls DURING it (read-out %.0f ms)\n",
               (double)g_pcprobe_before * 1000.0 / (double)fq.QuadPart, (double)g_pcprobe_max * 1000.0 / (double)fq.QuadPart, (long long)g_pcprobe_n, (double)(tk() - t0) * 1000.0 / (double)fq.QuadPart);
    }
    PcWrite *w = calloc(1, sizeof *w);
    w->data = data; w->n = n; w->marker = marker; w->where = where; w->one_call = one; w->prio = GetThreadPriority(GetCurrentThread()); w->t_get = tk() - t0;
    if ((where == 1 || where == 3) && (g_pcw_thread = CreateThread(NULL, 0, pcw_main, w, 0, NULL)) != NULL) return;
    pcache_write(w); free(w);
}
static void pcache_save(void) { pbin_report("at exit"); pcache_save_at(0, InterlockedExchange(&g_pcsave_want, 0)); }      /* the exit path (vkd_shutdown) */
/* (amd-fixes) SSBU_VK_PCSAVE_LOADING=<n> (default 8; 0 = off: saved at exit only, as before): the pipeline cache is also saved
 * WHILE the game runs. The exit's save rewrites the whole file (0.9 GB with stage libraries: 5-11 s) and closing the window
 * or F1 > Exit game ends the process after 4 s (display.c close_watchdog, menu.cpp exit_game): what a run had added was
 * lost, and the next start made those pipelines again. Now, on this thread (the only one that may read the live cache out
 * without holding a draw behind the driver's lock, see above), the file being written by a thread of its own:
 *   - at a loading screen (the 30th frame in a row with 60 draws or fewer; frame 300 on; no fight in the last 600 frames;
 *     never in a rollback match) when n or more creations were added since the last save;
 *   - at the first present after the window was closed, when anything was added;
 * and the end of the game waits for a save in progress (display.c display_exit_wait_cache, SSBU_VK_PCSAVE_EXITWAIT). */
extern volatile LONG g_display_close;              /* display.c */
static void pcache_save_live(LONG64 frame, LONG64 draws) {
    static int n = -2, low, closed;
    if (n == -2) { const char *e = getenv("SSBU_VK_PCSAVE_LOADING"); n = e && e[0] ? atoi(e) : 8; }
    if (n <= 0 || !g_pcache || g_offline) return;
    low = draws <= 60 ? low + 1 : 0;
    int close_now = g_display_close && !closed;
    if (!close_now && (low != 30 || frame < 300 || fight_recent())) return;
    { int r1_rb_paced(void); if (r1_rb_paced()) return; }
    if (close_now) closed = 1;
    LONG64 added = g_pc_dirty - g_pc_dirty_saved;
    if (added < (close_now ? 1 : n) && !g_pcsave_want) return;
    if (g_pcw_thread && WaitForSingleObject(g_pcw_thread, 0) != WAIT_OBJECT_0) return;      /* the last save is still being written */
    printf("nvn_vk: pipeline cache: %lld creations added since %s: saved now (%s; SSBU_VK_PCSAVE_LOADING=0: at exit only)\n", (long long)added, g_pc_dirty_saved ? "the last save" : "the start",
           close_now ? "the window was closed" : "a loading screen");
    fflush(stdout);
    pcache_save_at(3, InterlockedExchange(&g_pcsave_want, 0));
}

/* ---------------------------------------------------------------- session 6: the shader container scan
 * The game keeps its Maxwell stages in "BNSH" containers (a file of their own, or embedded in an effect / shader-database
 * file) and creates a program from a variation only when something first draws with it: FUN_71000382a0 (13.0.4) takes the
 * six stage-code pointers of one variation's program and calls nvnProgramInitialize / nvnProgramSetShaders; its caller
 * FUN_710009c9e0 sets a container up either eagerly (every variation at once) or lazily (flag bit 0).
 * Layout, read from that code and checked against the memory of the running game (SSBU_VK_CSCAN_LOG=1 prints it):
 *   file header: "BNSH", byte-order mark 0xFEFF at +0x0C, offset of the file name at +0x10, offset of the first block at
 *                +0x16 (u16), file size at +0x1C;
 *   block "grsc": variation count at +0x1C (s32), pointer to the variation array at +0x20;
 *   variation (0x40 bytes): three program pointers (source / intermediate / binary) at the offsets the table the game keeps
 *                at *0x71052a32d8 names; a program holds its six stage-code pointers at the offsets of the table 0x7104470aa8;
 *   stage code: among its first words a pointer to the control section (magic 0x98761234) and one to the code section
 *                (magic 0x12345678), the two blocks nvnProgramSetShaders is given.
 * The pointers are absolute once the game has relocated the file; before that they are offsets from the file start: both
 * are accepted. The scan runs on the GUEST thread that hands over the first program of a container not seen before: every
 * variation becomes a background job (stages translated -> SPIR-V -> modules, as for a program handed over), and every
 * pair found gets the pipelines of the pass signatures other pairs of the SAME container were drawn with (now or in
 * earlier runs: pipes.bin), so a container's unseen variations are ready before the game first draws with them. */
typedef struct { uint64_t base, size, id; uint8_t head[32]; int nvar; uint64_t sigs; } Cont;
static Cont g_cont[1024];
static uint64_t g_cont_neg[1024];
static uint32_t g32(uint64_t a) { uint32_t v; memcpy(&v, (const void *)(uintptr_t)a, 4); return v; }
static uint64_t g64(uint64_t a) { uint64_t v; memcpy(&v, (const void *)(uintptr_t)a, 8); return v; }
static void cont_predict(PairRec *pr, int i) {     /* g_sh_lock held */
    if ((pr->sigs >> i & 1) || !D.has_vids) return;      /* V_novids: a signature holds the vertex layout of another pair */
    pr->sigs |= 1ull << i;
    PKey k = g_sig[i].k;
    k.vs = pr->vs->id; k.fs = pr->fs ? pr->fs->id : 0; k.sshade = pr->fs ? pr->sshade : 0;
    uint64_t h = fnv(0xcbf29ce484222325ULL, &k, sizeof k);
    if (pipe_find(&k, h)) return;
    Job *j = calloc(1, sizeof *j);
    j->kind = 1; j->pipe = pipe_new(&k, pr->vs, pr->fs, h, 0); j->pipe->predicted = 1;
    g_pred_made++; g_cs_pred++;
    job_push_bg(j);
}
static void cont_learn(PairRec *pr) {              /* g_sh_lock held: a pair of a container was drawn, or was just found by the scan */
    if (!pr->cont || !g_cpredict || (g_cpredict == 1 && (g_seed_on || D.has_gpl))) return;      /* (29/12) with the shipped list, or where a pipeline is only a link of ready libraries (NVIDIA: 113 guessed in a match, 0 used, some linked in the fight), nothing is guessed: 167 pipelines of ~200 ms each in one start, some in a fight, none ever used. SSBU_VK_CPREDICT=2: guessed all the same */
    Cont *c = &g_cont[pr->cont - 1];
    uint64_t fresh = pr->used & ~c->sigs;
    if (fresh) {
        c->sigs |= fresh;
        for (PairRec *q = g_pair_all; q; q = q->all) if (q->cont == pr->cont) for (int i = 0; i < g_nsig; i++) if (fresh >> i & 1) cont_predict(q, i);
    }
    for (int i = 0; i < g_nsig; i++) if (c->sigs >> i & 1) cont_predict(pr, i);
}
/* The container around a control section: the nearest "BNSH" header below it whose file size reaches it; 0 when none. */
/* Session 8: *neg_lo (when the search fails) = the lowest address for which this failure also holds: no header lies at a
 * step between it and `control`, and what lies below does not reach it. */
/* `budget` (ticks, 0 = none): the search gives up after that long, as a failure. Measured without it (runs s8a..s8d): the
 * search below ONE pool of the loading's last frames, where no header is found, took 346-407 ms on the render thread
 * (VirtualQuery over an area cut into very many regions, memory not touched before) = the frame of 362-441 ms at the
 * start of the fight. A search that finds its container takes 0.0-0.6 ms, 5.4 ms for the largest container seen. */
static LONG64 g_cs_gaveup;
static uint64_t cont_find(uint64_t control, uint64_t *size, uint64_t *neg_lo, LONG64 budget) {
    uint64_t step = g_cscan_step, a = control & ~(step - 1), stop = control > (g_cscan_reach << 20) ? control - (g_cscan_reach << 20) : 0x10000;
    LONG64 t0 = tk();
    unsigned nstep = 0;
    *neg_lo = 0;
    if ((control >> 28) == 0x710) return 0;        /* inside the game's own image (0x7100000000 + 256 MB): a program built into the exe, no container; the image is thousands of small regions for VirtualQuery (40 ms a search, measured) */
    for (int regions = 0; a >= stop && regions < 256; regions++) {
        MEMORY_BASIC_INFORMATION mi;
        if (!VirtualQuery((const void *)(uintptr_t)a, &mi, sizeof mi) || mi.State != MEM_COMMIT || (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) break;
        uint64_t lo = (uint64_t)(uintptr_t)mi.BaseAddress;
        if (lo < stop) lo = stop;
        if (budget && tk() - t0 > budget) { InterlockedIncrement64(&g_cs_gaveup); *neg_lo = a + step; return 0; }
        for (; a >= lo; a -= step) {
            if (budget && (++nstep & 255) == 0 && tk() - t0 > budget) { InterlockedIncrement64(&g_cs_gaveup); *neg_lo = a + step; return 0; }
            if (g32(a) == 0x48534E42u && (g32(a + 0xC) & 0xffff) == 0xFEFFu) {
                uint64_t sz = g32(a + 0x1C);
                if (sz < 0x60 || control >= a + sz) { *neg_lo = a + (sz < step ? step : sz); return 0; }
                *size = sz;
                return a;
            }
        }
    }
    *neg_lo = a + step;
    return 0;
}
/* Session 8. A search that finds nothing reads up to 64 MB of the game's memory, one word per 4 KB: 5-8 ms, and 346 ms
 * once on cold memory (measured, run s8a). When the fighters enter, the game makes ten and more programs in ONE frame whose
 * variation lies in no container the search can find (frame 2029 of s8a: 10 searches of 7-8 ms = the 70 ms hitch), and the
 * old negative cache knew only the exact address. A failed search now leaves the INTERVAL it proved empty; an address in it
 * fails at once, an address up to 1 MB above it only has the steps in between looked at. The intervals are dropped when the
 * game lays a pool over a container's code (nvn_front_pool_made: new containers are announced that way) and after 600 frames. */
typedef struct { uint64_t lo, hi; long long frame; } NegIv;
static NegIv g_negiv[16];
static int g_negiv_i;
static LONG64 g_cs_neg_hit, g_cs_neg_ext, g_cs_search;
static int cont_range_empty(uint64_t above, uint64_t control) {      /* 1: readable and no header at a step in (above, control] */
    uint64_t step = g_cscan_step, a = control & ~(step - 1);
    while (a > above) {
        MEMORY_BASIC_INFORMATION mi;
        if (!VirtualQuery((const void *)(uintptr_t)a, &mi, sizeof mi) || mi.State != MEM_COMMIT || (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return 0;
        uint64_t lo = (uint64_t)(uintptr_t)mi.BaseAddress;
        for (; a > above && a >= lo; a -= step) if (g32(a) == 0x48534E42u) return 0;
    }
    return 1;
}
static int cont_stage(uint64_t control, uint64_t data, SSrc *o) {      /* as nvnProgramSetShaders reads a stage (nvn_gl.c prog_set_shaders): 0 vertex, 1 fragment, 2 compute, -1 none, -2 a stage this back end does not take */
    static const int8_t stage_of_type[16] = {-1, 0, 3, 4, 2, 1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
    uint32_t ctl[8];
    memset(o, 0, sizeof *o);
    int len = (int)g32(control + 0x6f8);
    if (len <= 0 || len > (4 << 20)) return -1;
    memcpy(ctl, (const void *)(uintptr_t)(control + 0x6f0), 32);
    if (g32(control + 0x714) == 5) {
        o->stage = 5; o->code = (const uint8_t *)(uintptr_t)data; o->code_len = len;
        for (int k = 0; k < 3; k++) o->local[k] = g32(control + 0x748 + (uint64_t)k * 4);
        o->smem = g32(control + 0x754); o->lmem = g32(control + 0x758);
        if (ctl[3] && ctl[4]) { o->cdata = o->code + ctl[4]; o->cdata_size = ctl[3]; }
        return 2;
    }
    if (g32(data) != 0x12345678u) return -1;
    int s = stage_of_type[(g32(data + 0x30) >> 10) & 15];
    if (s < 0) return -1;
    if (s > 1) return -2;
    o->stage = s; o->code = (const uint8_t *)(uintptr_t)(data + 0x30); o->code_len = len;
    if (ctl[3] && ctl[4]) { o->cdata = o->code - 0x30 + ctl[4]; o->cdata_size = ctl[3]; }
    return s;
}
/* Walks the container at base (size bytes, all readable): one background job per variation. Returns the variation count;
 * `tag` = 1 + the container's index, for the pairs. */
/* obase (session 7): the container is a COPY at `base` of what lies at obase in the game's memory (walked on a worker, not
 * on the game's thread): a pointer into the original is moved into the copy. 0 = walked in place / a file. */
#define CW_RB(p) ((obase && (p) >= obase && (p) < obase + size) ? (p) - obase + base : (p))
#include "hostrt.h"                               /* GA(): the game's offset tables below are named by their 13.0.4 address */
static int cont_walk(uint64_t base, uint64_t size, int tag, int *njobs, uint64_t obase) {
    uint64_t end = base + size, blk = base + (g32(base + 0x14) >> 16), voff[3] = {0, 8, 0x10}, soff[6] = {8, 0x10, 0x18, 0x20, 0x28, 0x30};
    *njobs = 0;
    if (blk + 0x28 > end || g32(blk) != 0x63737267u) return -1;      /* "grsc" */
    int nvar = (int)g32(blk + 0x1C);
    uint64_t vars = g64(blk + 0x20);
    vars = CW_RB(vars);
    if (vars < size) vars += base;                 /* not relocated yet */
    if (nvar <= 0 || nvar > 200000 || vars < base || vars + (uint64_t)nvar * 0x40 > end) return -1;
    if (g_game_tables) {                           /* the game's own offset tables (13.0.4); the defaults above are what they held when read */
        uint64_t t = g64(GA(0x71052a32d8ull));
        for (int i = 0; i < 3 && t; i++) { uint64_t v = g64(t + (uint64_t)i * 8); if (v < 0x40) voff[i] = v; }
        for (int i = 0; i < 6; i++) { uint64_t v = g64(GA(0x7104470aa8ull) + (uint64_t)i * 8); if (v && v < 0x70) soff[i] = v; }
    }
    int ask = tag == -1 || tag == -2 || (tag != -3 && xprog_game_on());      /* (-3: the index only) */
    if (ask || (tag == -3 && g_prep_counting)) memset(g_xprog_seen, 0, sizeof g_xprog_seen);
    for (int v = 0; v < nvar; v++) {
        SSrc s[3];
        int has[3] = {0, 0, 0}, bad = 0;
        for (int pi = 2; pi >= 0 && !has[0] && !has[2]; pi--) {      /* binary program first */
            uint64_t prog = g64(vars + (uint64_t)v * 0x40 + voff[pi]);
            prog = CW_RB(prog);
            if (prog && prog < size) prog += base;
            if (prog < base || prog + 0x70 > end) continue;
            for (int st = 0; st < 6; st++) {
                uint64_t code = g64(prog + soff[st]), control = 0, data = 0;
                code = CW_RB(code);
                if (code && code < size) code += base;
                if (code < base || code + 0x40 > end) continue;
                /* stage code: {u64 GPU address (the game fills it), control pointer, code pointer, u32 code size, u32 control size} */
                control = g64(code + 8); data = g64(code + 16);
                control = CW_RB(control); data = CW_RB(data);
                if (control && control < size) control += base;
                if (data && data < size) data += base;
                if (control < base || control + 0x760 > end || g32(control) != 0x98761234u) control = 0;
                if (data < base || data + 0x40 > end) data = 0;
                if (g_cscan_log && v == 0) { printf("nvn_vk_cscan:   variation 0 program %d stage slot %d: code struct at +%llx: %016llx %016llx %016llx %016llx | control +%llx, data +%llx\n", pi, st, (unsigned long long)(code - base),
                                                    (unsigned long long)g64(code), (unsigned long long)g64(code + 8), (unsigned long long)g64(code + 16), (unsigned long long)g64(code + 24), (unsigned long long)(control ? control - base : 0), (unsigned long long)(data ? data - base : 0)); }
                if (!control || !data) continue;
                SSrc one;
                int k = cont_stage(control, data, &one);
                if (k == -2) bad = 1;
                if (k < 0) continue;
                if ((uint64_t)(uintptr_t)one.code + (uint64_t)one.code_len > end || (one.cdata && ((uint64_t)(uintptr_t)one.cdata < base || (uint64_t)(uintptr_t)one.cdata + one.cdata_size > end))) continue;
                one.serial = -(v + 1);
                s[k] = one; has[k] = 1;
            }
        }
        if (bad || (!has[0] && !has[2])) continue;
        if (ask) {                                 /* one program of the list is enough: the variation is in no file Arena opens, its other programs come with their own */
            int skip = 0;
            for (int i = 0; i < 3; i++) if (has[i] && xprog_has(&s[i])) skip = 1;
            if (skip) { InterlockedIncrement64(&g_xprog_left); continue; }
        }
        if (tag == -3) {                           /* session 10: the index only (which code belongs to which container file) */
            if (g_prep_counting) { int skip = 0; for (int i = 0; i < 3; i++) if (has[i] && xprog_has(&s[i])) skip = 1; g_prep_want += !skip; }
            uint64_t hk[3] = {0, 0, 0};
            for (int i = 0; i < 3; i++) if (has[i]) { hk[i] = ssrc_hb(&s[i]); if (i < 2 && (!g_pix_lo || (uint64_t)(uintptr_t)s[i].code < g_pix_lo)) g_pix_lo = (uint64_t)(uintptr_t)s[i].code; }
            pix_add(fnv(0xcbf29ce484222325ULL, hk, sizeof hk), g_pix_cur);      /* the key is the VARIATION (all its stages): single stage codes are shared by many containers (first attempt, run s10n3: one program announced a container, whose variations announced others: 40 files in four frames) */
            (*njobs)++;
            continue;
        }
#ifdef __APPLE__      /* -5: only the programs the list names, those with the share g_sw_min, into memory */
        int named = tag == -5 ? sw_job_named(s, has) : 0;
        if (tag == -5 && (named <= sw_min() || (has[2] && !has[0] && !sw_first(1, &s[2])))) continue;
#endif
        size_t need = 0;
        for (int i = 0; i < 3; i++) if (has[i]) need += (size_t)s[i].code_len + s[i].cdata_size + 16;
        Job *j = calloc(1, sizeof *j + need);
        uint8_t *d = j->data;
        j->cont = tag < 0 ? 0 : tag;               /* tag -1 / -2 (session 10): a container of the preparation, read from the game's data: no pair bookkeeping, its own queue (-1 made into memory, -2 into the cache only); -4: a container file announced from the index (background queue, as the scan's) */
        j->prep = tag == -4 ? 3 : tag < 0 ? -tag : 0;
#ifdef __APPLE__
        if (tag == -5) j->prep = 4;
        if (tag == -4 && sw_on()) j->prep = 0;     /* sorted by a worker (sw_later) */
#endif
        for (int i = 0; i < 3; i++) if (has[i]) job_copy_src(j, &d, i, &s[i]);
        if (tag >= 0) InterlockedAdd64(&g_cs_bytes, (LONG64)need);
        EnterCriticalSection(&g_sh_lock);
        if (holdlog_on() && !g_offline) for (int i = 0; i < 2; i++) if (has[i]) ho_note(ssrc_hb(&s[i]), tag < 0 ? 2 : 1);
        if (tag < 0 && tag != -4) job_push_prep(j); else job_push_bg(j);
        LeaveCriticalSection(&g_sh_lock);
        (*njobs)++;
    }
    return nvar;
}
/* (all shaders) a .nush file of the store (nvn_vk_store.c vks_nush_in): one preparation job a program. Returns the number of programs. */
#define NUSH_MAGIC 0x4853554Eu
static int nush_walk(const uint8_t *buf, size_t n, int tag, int *njobs) {
    int np = 0;
    *njobs = 0;
    memset(g_xprog_seen, 0, sizeof g_xprog_seen);
    for (size_t p = 0; p + 16 <= n;) {
        uint32_t h[4];
        memcpy(h, buf + p, 16);
        size_t cl = ((size_t)h[1] + 15) & ~(size_t)15, dl = ((size_t)h[2] + 15) & ~(size_t)15;
        if (h[0] != NUSH_MAGIC || h[1] < 0x760 || p + 16 + cl + dl > n) return np ? np : -1;
        SSrc one;
        int k = cont_stage((uint64_t)(uintptr_t)(buf + p + 16), (uint64_t)(uintptr_t)(buf + p + 16 + cl), &one);
        p += 16 + cl + dl; np++;
        if (k < 0) continue;
        if (tag == -3) { g_prep_want += !xprog_has(&one); continue; }      /* counted only */
        if (xprog_has(&one)) { InterlockedIncrement64(&g_xprog_left); continue; }
        Job *j = calloc(1, sizeof *j + (size_t)one.code_len + one.cdata_size + 16);
        uint8_t *d = j->data;
        one.serial = -np;
        j->prep = -tag; j->sshade = (int)NUSH_MAGIC;
        job_copy_src(j, &d, k, &one);
        EnterCriticalSection(&g_sh_lock);
        job_push_prep(j);
        LeaveCriticalSection(&g_sh_lock);
        (*njobs)++;
    }
    return np;
}
/* GUEST thread, nvnProgramSetShaders (front end), once per stage handed over: `control` = the guest address of its control
 * section. A container not met before is scanned whole. */
void nvn_vk_container_seen(uint64_t control, uint64_t prog) {
    if (!g_cscan || !g_m4_on || !control || !prog) return;
    if (g_cscan_log) { static LONG nl; if (InterlockedIncrement(&nl) <= 6) { printf("nvn_vk_cscan: control %llx, variation program %llx:", (unsigned long long)control, (unsigned long long)prog); for (int i = 0; i < 16; i++) printf(" %llx", (unsigned long long)g64(prog + (uint64_t)i * 8)); printf("\n"); } }
    int from_pool = control == prog;               /* nvn_front_pool_made: a container's code section was given a pool */
    control = prog;                                /* the address the container is looked for around */
    if (from_pool && g_pix_ready) {                /* session 10: the pool's first code, looked up in the index of the game's containers: no header search needed */
        MEMORY_BASIC_INFORMATION mi;
        if (VirtualQuery((const void *)(uintptr_t)control, &mi, sizeof mi) && mi.State == MEM_COMMIT && !(mi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) && control + 0x30 + 1024 <= (uint64_t)(uintptr_t)mi.BaseAddress + mi.RegionSize) {
            uint64_t k = fnv(0xcbf29ce484222325ULL, (const void *)(uintptr_t)(control + 0x30), 1024);
            int hit = 0;
            for (int f = 0; f < 1024; f++) if (g_pix_pool[f] == k && k) {
                hit = 1;
                if (g_pix_announced[f]) continue;
                Job *j = calloc(1, sizeof *j);
                j->kind = 8; j->cont = f;
                EnterCriticalSection(&g_sh_lock);
                job_push(j);
                LeaveCriticalSection(&g_sh_lock);
            }
            InterlockedIncrement64(hit ? &g_pix_pool_hit : &g_pix_pool_miss);
            if (hit) return;
            {   /* session 11: which pools the index does not know (first 12) */
                static LONG nl;
                if (InterlockedIncrement(&nl) <= 12) {
                    const uint8_t *b = (const uint8_t *)(uintptr_t)control;
                    printf("nvn_vk_prep: pool at %llx NOT in the index (frame %lld, %s): region of %llu KB from %llx; first words %02x%02x%02x%02x %02x%02x%02x%02x, at +0x30: %02x%02x%02x%02x %02x%02x%02x%02x\n", (unsigned long long)control, (long long)nvn_front_frame_next(), g_in_fight ? "IN A FIGHT" : "no fight",
                           (unsigned long long)(mi.RegionSize >> 10), (unsigned long long)(uintptr_t)mi.BaseAddress, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[0x30], b[0x31], b[0x32], b[0x33], b[0x34], b[0x35], b[0x36], b[0x37]);
                }
            }
        }
    }
    unsigned ns = (unsigned)((control * 0x9E3779B97F4A7C15ull) >> 54);
    static int negiv_on = -1;
    if (negiv_on < 0) negiv_on = !(getenv("SSBU_VK_CSCAN_NEGIV") && !atoi(getenv("SSBU_VK_CSCAN_NEGIV")));      /* =0: every address searched, as before session 8 */
    long long frame = nvn_front_frame_next();
    int ext = -1;
    uint64_t ext_hi = 0;
    /* PR #29 (the fault fix only): a remembered container whose range holds `control` is still there when its first 32 bytes
     * are. The game may have given that memory back since (nn::os::FreeMemoryPages): the plain memcmp of its head then
     * faulted on a game thread (TaskWorker2, after about 10 minutes of play). The head is now read with ReadProcessMemory
     * (memory given back = a failed call, not a fault; as sweep_main) and OUTSIDE g_sh_lock: no VirtualQuery and no system
     * call while the workers and the render thread may be waiting on the lock. An entry is dropped only if it was not changed
     * meanwhile. */
    for (int from = 0;;) {
        int hit = -1;
        uint64_t cbase = 0, csize = 0;
        uint8_t head[32], now[32];
        SIZE_T got = 0;
        EnterCriticalSection(&g_sh_lock);
        for (int i = from; i < g_ncont; i++) if (control - g_cont[i].base < g_cont[i].size) { hit = i; cbase = g_cont[i].base; csize = g_cont[i].size; memcpy(head, g_cont[i].head, 32); break; }
        LeaveCriticalSection(&g_sh_lock);
        if (hit < 0) break;
        if (ReadProcessMemory(GetCurrentProcess(), (const void *)(uintptr_t)cbase, now, 32, &got) && got == 32 && !memcmp(head, now, 32)) return;
        EnterCriticalSection(&g_sh_lock);
        if (g_cont[hit].base == cbase && g_cont[hit].size == csize && !memcmp(g_cont[hit].head, head, 32)) g_cont[hit].size = 0;      /* the memory holds something else now, or was given back */
        LeaveCriticalSection(&g_sh_lock);
        from = hit + 1;
    }
    EnterCriticalSection(&g_sh_lock);
    if (g_cont_neg[ns] == control) { LeaveCriticalSection(&g_sh_lock); return; }
    /* Session 10: near a fight a program handed over is NOT searched for its container when the index of the game's
     * containers exists. PINNED (runs s10ip Intel, s10n5 NVIDIA): the main thread's 100-300 ms inside nvnProgramSetShadersExt
     * in fight frames were this search (27-272 ms a call, "search" part of the nvn_setsh line; its 10 ms budget is only
     * looked at every 256 steps and a step can be a page fault on memory the system had trimmed). The index names the
     * container from the program's variation instead (job_prog), and its stages are in the cache from the preparation. */
    if (!from_pool && g_pix_ready && fight_recent()) { g_cs_skipped++; LeaveCriticalSection(&g_sh_lock); return; }
    if (from_pool) memset(g_negiv, 0, sizeof g_negiv);
    else if (negiv_on) for (int i = 0; i < 16; i++) {
        NegIv *v = &g_negiv[i];
        if (!v->hi || frame - v->frame >= 600) continue;
        if (control >= v->lo && control <= v->hi) { g_cs_neg_hit++; LeaveCriticalSection(&g_sh_lock); return; }
        if (control > v->hi && control - v->hi <= (1u << 20)) { ext = i; ext_hi = v->hi; }
    }
    LeaveCriticalSection(&g_sh_lock);
    LONG64 t0 = tk();
    if (ext >= 0 && cont_range_empty(ext_hi, control)) {      /* nothing new between the proved interval and this address: the same failure */
        EnterCriticalSection(&g_sh_lock);
        if (g_negiv[ext].hi == ext_hi) g_negiv[ext].hi = control;
        g_cs_neg_ext++;
        LeaveCriticalSection(&g_sh_lock);
        nvn_setsh_part[2] += tk() - t0; InterlockedAdd64(&g_cs_tk, tk() - t0);
        return;
    }
    uint64_t size = 0, neg_lo = 0, base = 0;
    {   /* the budget: 10 ms; 20 ms for a pool outside a fight (loading). SSBU_VK_CSCAN_BUDGET=<ms> (0 = none, as before session 8) */
        static int bms = -1; static LONG64 fqq;
        if (bms < 0) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); fqq = f.QuadPart; bms = getenv("SSBU_VK_CSCAN_BUDGET") ? atoi(getenv("SSBU_VK_CSCAN_BUDGET")) : 10; }
        base = cont_find(control, &size, &neg_lo, (LONG64)bms * (from_pool && !fight_recent() ? 2 : 1) * fqq / 1000);
    }
    InterlockedIncrement64(&g_cs_search);
    nvn_setsh_part[2] += tk() - t0;
    if (g_cscan_log && (control >> 28) != 0x710) {
        static LONG nl, nl2;
        LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
        double ms = (double)(tk() - t0) * 1000.0 / (double)fq.QuadPart;
        if (InterlockedIncrement(&nl) <= 40 || (ms > 2.0 && InterlockedIncrement(&nl2) <= 200)) { printf("nvn_vk_cscan: frame %lld: control %llx -> container %llx (%llu KB), %.1f ms%s\n", frame, (unsigned long long)control, (unsigned long long)base, (unsigned long long)(size >> 10), ms, from_pool ? " (pool)" : ""); fflush(stdout); }
    }
    if (!base) {
        EnterCriticalSection(&g_sh_lock);
        g_cont_neg[ns] = control;
        if (neg_lo && !from_pool) { NegIv *v = &g_negiv[g_negiv_i++ & 15]; v->lo = neg_lo < control ? neg_lo : control; v->hi = control; v->frame = frame; }
        LeaveCriticalSection(&g_sh_lock);
        InterlockedAdd64(&g_cs_tk, tk() - t0);
        return;
    }
    uint64_t id = fnv(0xcbf29ce484222325ULL, (const void *)(uintptr_t)base, 32);
    {   uint32_t no = g32(base + 0x10);            /* the file name */
        if (no && no + 2 < size) id = fnv(id, (const void *)(uintptr_t)(base + no), strnlen((const char *)(uintptr_t)(base + no), (size_t)(size - no) < 96 ? (size_t)(size - no) : 96)); }
    int idx = -1, known = 0;
    EnterCriticalSection(&g_sh_lock);
    for (int i = 0; i < g_ncont; i++) if (g_cont[i].id == id) { idx = i; known = g_cont[i].size != 0 || g_cont[i].nvar > 0; if (g_cont[i].base == base && g_cont[i].size) { LeaveCriticalSection(&g_sh_lock); return; } }
    if (idx < 0 && g_ncont < 1024) { idx = g_ncont++; memset(&g_cont[idx], 0, sizeof g_cont[idx]); g_cont[idx].id = id; }
    if (idx >= 0) { g_cont[idx].base = base; g_cont[idx].size = size; memcpy(g_cont[idx].head, (const void *)(uintptr_t)base, 32); }
    LeaveCriticalSection(&g_sh_lock);
    if (idx < 0 || known) return;                  /* the same file loaded again at another address: its pairs are known */
    if (!(getenv("SSBU_VK_CSCAN_INLINE") && atoi(getenv("SSBU_VK_CSCAN_INLINE")))) {
        /* Session 7: the walk (hashing and copying every variation: 20-70 ms for a fighter's effect container, measured as
         * "main: graphics call: nvnProgramSetShadersExt" in the frames where the fighters enter, runs s7fn2 / s7fi2 / s7gn2)
         * is done by a worker on a COPY of the container; the game's thread only pays the copy. SSBU_VK_CSCAN_INLINE=1 = as before. */
        Job *j = calloc(1, sizeof *j);
        void *copy = malloc((size_t)size);
        if (j && copy) {
            LONG64 tc = tk();
            memcpy(copy, (const void *)(uintptr_t)base, (size_t)size);
            nvn_setsh_part[3] += tk() - tc;
            j->kind = 4; j->cont = idx + 1; j->cbase = (uint64_t)(uintptr_t)copy; j->csize = size; j->cobase = base;
            g_cont[idx].nvar = 1;
            InterlockedIncrement64(&g_cs_scans); InterlockedAdd64(&g_cs_tk, tk() - t0);
            EnterCriticalSection(&g_sh_lock);
            job_push(j);
            LeaveCriticalSection(&g_sh_lock);
            return;
        }
        free(j); free(copy);
    }
    int njobs = 0, nvar = cont_walk(base, size, idx + 1, &njobs, 0);
    g_cont[idx].nvar = nvar > 0 ? nvar : 1;
    InterlockedIncrement64(&g_cs_scans); InterlockedAdd64(&g_cs_vars, nvar > 0 ? nvar : 0); InterlockedAdd64(&g_cs_jobs, njobs); InterlockedAdd64(&g_cs_tk, tk() - t0);
    if (g_cscan_log || nvar < 0) {
        uint32_t no = g32(base + 0x10);
        char name[64] = "";
        if (no && no + 2 < size) snprintf(name, sizeof name, "%.60s", (const char *)(uintptr_t)(base + no));
        printf("nvn_vk_cscan: container #%d \"%s\" at %llx, %llu KB, %d variations, %d queued (frame %lld, %s)%s\n", idx, name, (unsigned long long)base, (unsigned long long)(size >> 10), nvar, njobs, nvn_front_frame_next(),
               g_in_fight ? "IN A FIGHT" : "no fight", nvar < 0 ? ": NOT UNDERSTOOD (no grsc block or variation array out of the file)" : "");
        fflush(stdout);
    }
}
/* ---------------------------------------------------------------- Session 10: the PREPARATION, in the game, in the background
 * Whether a stage is ready must not depend on WHEN the game hands its container over (session 9: every hold left in a fight
 * came from one container handed over about 300 frames into the fight). With a library per stage (SSBU_VK_GPL=2) a stage
 * needs no partner and no pass, so every stage of every container of the game's data can be made ahead: this thread reads the
 * containers (the folder tools_vk/bnsh_extract.py writes from data.arc: ..\cache\vk_containers, or SSBU_VK_CONTAINERS), largest
 * first (the largest is the effect container every fight of the test hands over at "GO"), and queues each variation on g_pq.
 * The workers make stage + module + library exactly as for a program the game hands over, keyed by the same code hash, so
 * when the game does hand the container over every stage is found made. Workers on this queue run below normal priority
 * (lowest, and at most g_prep_fight_cap of them, in a fight); the game's own work always goes first; nobody waits for it.
 * At the end the driver's pipeline cache is written, so a later start pays file reads and cache hits only.
 * SSBU_VK_PREP=0 off, =1 on also without libraries (stages only); SSBU_VK_PREP_FIGHT=<n> workers in a fight (0 = pause). */
#include <psapi.h>
static int g_prep_nfiles, g_prep_read, g_prep_bad;
static LONG64 g_prep_t0, g_prep_t1, g_prep_vars, g_prep_fight_frames;
static HANDLE g_prep_thread;
static char g_prep_marker[240];
static int g_prep_marked;
static int g_prep_loadall;                          /* shader_load = start on a marked start: every container into memory before the first frame */
static void pcache_save(void);
static volatile int g_store_pct;
#include "nvn_vk_store.c"                          /* session 11: the container store made by the host from data.arc */
static int prepfile_cmp(const void *a, const void *b) { const PrepFile *x = a, *y = b; return x->size < y->size ? 1 : x->size > y->size ? -1 : strcmp(x->name, y->name); }
/* (amd-start-hold, 0.2.67) SSBU_VK_HOLD_COUNT (default 1; 0 = as before): what the start-up shader screens count is what the
 * game waits for: the preparation's jobs (+ about 90 a container file not read yet) AND the pipelines of earlier runs still
 * being made ahead (pw_main part 1: the render thread's first batch waits for them, prewarm_wait). Before, the Kirby screen
 * counted container FILES read (0.2.66 on an AMD RX 6750 XT: "1 of 521" = 0 % for minutes while part 1 ran) and the LOADING
 * SHADERS screen jobs only; the title and the screen now move with every job done. */
static int hold_count_on(void) { static int on = -1; if (on < 0) on = !(getenv("SSBU_VK_HOLD_COUNT") && !atoi(getenv("SSBU_VK_HOLD_COUNT"))); return on; }
static void seed_progress(LONG64 *done, LONG64 *total) {      /* (all shaders) what the list adds to the jobs counted by the queue */
    if (!g_seed_on || !g_seed_n || (g_prep_marked && (g_seed_late != 3 || !g_prep_loadall))) return;
    LONG64 w = g_prep_marked ? 1 : 6;
    if (g_seed_queued) { *done += g_seed_done * (w - 1); *total += (LONG64)g_seed_n * (w - 1); } else *total += (LONG64)g_seed_n * w;
}
static void hold_progress(LONG64 *done, LONG64 *total) {
    LONG64 dn = g_pq_done, qd = g_pq_queued, left = g_prep_nfiles - g_prep_read;
    if (g_prep_state == 2 || g_prep_state == 3) { dn = qd; left = 0; }      /* over: what is queued later (the seed's background pass) is not waited for */
    int over = g_prep_state == 2 || g_prep_state == 3;
    *done = dn; *total = qd + (left > 0 ? left : 0) * 90;
    if (!over) seed_progress(done, total);
    if (hold_count_on() && g_pw_n > 0) { LONG nx = g_pw_next; *done += nx < g_pw_n ? nx : g_pw_n; *total += g_pw_n; }
    if (*done > *total) *done = *total;
}
/* the window title (and, before the game's first present, the Kirby screen's percent: loading_anim.c reads "shaders, a of b") */
static void prep_title(void) {
    void display_title_note(const char *);
    char tn[200];
    LONG64 a, b;
    hold_progress(&a, &b);
    int cnt = hold_count_on(), busy = cnt ? (g_prep_nfiles || g_pw_n) && a < b : g_prep_nfiles && g_prep_read < g_prep_nfiles;
    if (nvn_front_frame_next() <= 2 && busy) {
        if (g_prep_marked) { if (cnt) snprintf(tn, sizeof tn, "loading the shaders, %lld of %lld", (long long)a, (long long)b); else snprintf(tn, sizeof tn, "loading the shaders, %d of %d", g_prep_read, g_prep_nfiles); }      /* a prepared start (the marker): loading what an earlier run made, not preparing */
        else if (cnt) snprintf(tn, sizeof tn, "first start: preparing the shaders, %lld of %lld (once; can take 10-30 min on a laptop GPU, the window stays black)", (long long)a, (long long)b);
        else snprintf(tn, sizeof tn, "first start: preparing the shaders, %d of %d (once; can take 10-30 min on a laptop GPU, the window stays black)", g_prep_read, g_prep_nfiles);
        display_title_note(tn);
    } else display_title_note(NULL);      /* (issue #57 / testers: a black window for minutes) */
}
static void prep_title_tick(void) {                 /* prep_main's waits: the title every second (the log line stays every 10 s) */
    static LONG64 last;
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    if (!hold_count_on() || tk() - last < fq.QuadPart) return;
    last = tk();
    prep_title();
}
static void prep_line(const char *what) {
    PROCESS_MEMORY_COUNTERS_EX pm;
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    long long made = 0, libs = 0;
    memset(&pm, 0, sizeof pm); pm.cb = sizeof pm;
    K32GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&pm, sizeof pm);
    EnterCriticalSection(&g_sh_lock);
    for (int i = 0; i < 4096; i++) for (VStage *v = g_vstage[i]; v; v = v->next) { if (v->ok) made++; if (v->lib) libs++; if (v->lib2) libs++; }
    long long q = (long long)g_pq_queued, d = (long long)g_pq_done;
    LeaveCriticalSection(&g_sh_lock);
    printf("nvn_vk_prep: %s: %d of %d containers read, %lld variations, %lld of %lld done by the workers, %.1f s after its start (frame %lld, %s); stage variants in memory %lld, stage libraries %lld; process memory: %llu MB private, %llu MB working set\n",
           what, g_prep_read, g_prep_nfiles, (long long)g_prep_vars, d, q, (double)((g_prep_t1 ? g_prep_t1 : tk()) - g_prep_t0) / (double)fq.QuadPart, (long long)nvn_front_frame_next(), g_in_fight ? "IN A FIGHT" : "no fight",
           made, libs, (unsigned long long)(pm.PrivateUsage >> 20), (unsigned long long)(pm.WorkingSetSize >> 20));
    fflush(stdout);
    prep_title();
}
static int prep_list(const char *dir) {
    char pat[300];
    WIN32_FIND_DATAA fd;
    g_prep_nfiles = 0;
    for (int kind = 0; kind < 2; kind++) {         /* the containers, the material shader files' programs */
    snprintf(pat, sizeof pat, kind ? "%s/*.nush" : "%s/*.bnsh", dir);
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do { if (g_prep_nfiles < 1024 && strlen(fd.cFileName) < 40) { strcpy(g_prep_file[g_prep_nfiles].name, fd.cFileName); g_prep_file[g_prep_nfiles++].size = fd.nFileSizeLow; } } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    }
    return g_prep_nfiles;
}
/* THE STORE'S OWN NOTE. Session 12: the store belongs to ONE data.arc: `store_source.txt` in its folder holds the archive's size and
 * modification time (and the store's own version, "+materials"); an archive that differs (a game update, another dump) makes it stale.
 * (29/12) A store WITHOUT the note "was taken as belonging to the archive that is there now and got the note": a folder copied by hand from
 * before the material files (508 containers of 517, no material file, one file of 0 bytes) passed for whole, and what it lacked was made in the
 * fights. Now the note's second line says how many files there are and their bytes, it is written only after a WHOLE build, and
 * store_check asks, BEFORE the preparation's marker is looked at: no note, other numbers than the note's, an empty file or a build
 * that was interrupted = the files, the note and the marker are removed and the store is built again, and the log says why.
 * A note without the second line (made before today) is good when nothing is missing or empty. A folder named with
 * SSBU_VK_CONTAINERS is taken as it is. SSBU_VK_STORE_CHECK=0: only another archive or an interrupted build is seen. */
static int g_store_whole = -1;                     /* 1: the store can be used; 0: it has to be built */
static char g_store_stamp[96];
static const char *store_dir(void) { return getenv("SSBU_VK_CONTAINERS") ? getenv("SSBU_VK_CONTAINERS") : "../cache/vk_containers2"; }
static void store_held(char *out, size_t n, int *nc, int *nm, int *empty) {      /* what prep_list found */
    unsigned long long b = 0; *nc = *nm = *empty = 0;
    for (int i = 0; i < g_prep_nfiles; i++) { b += g_prep_file[i].size; *empty += !g_prep_file[i].size; if (strstr(g_prep_file[i].name, ".nush")) ++*nm; else ++*nc; }
    snprintf(out, n, "%d containers, %d material files, %llu bytes", *nc, *nm, b);
}
static void store_note_write(const char *dir) {
    char path[400], now[96]; int nc, nm, ne;
    if (!g_store_stamp[0]) return;
    store_held(now, sizeof now, &nc, &nm, &ne);
    if (ne) return;
    snprintf(path, sizeof path, "%s/store_source.txt", dir);
    FILE *f = fopen(path, "wb");
    if (f) { fprintf(f, "%s%s\n", g_store_stamp, now); fclose(f); }
}
static void store_check(void) {
    const char *dir = store_dir(), *rom = getenv("SSBU_ROMFS");
    char arc[400], path[400], note[400], was[96] = "", held[96] = "", now[96] = "", why[300] = "", *stamp = g_store_stamp;
    WIN32_FILE_ATTRIBUTE_DATA fa;
    int nc, nm, ne;
    snprintf(arc, sizeof arc, "%s\\data.arc", rom && rom[0] ? rom : "..\\romfs");
    if (GetFileAttributesA(arc) == INVALID_FILE_ATTRIBUTES) strcat(arc, "p");      /* the light archive (arcpack.c) */
    int arcl_stamp(const char *dir, char *out, size_t n);                           /* arclink.c */
    if (GetFileAttributesA(arc) == INVALID_FILE_ATTRIBUTES) arc[strlen(arc) - 1] = 'l';   /* the linked archive (arclink.c): its map's stamp */
    if (arc[strlen(arc) - 1] == 'l') { if (!arcl_stamp(rom && rom[0] ? rom : "..\\romfs", stamp, sizeof g_store_stamp)) stamp[0] = 0; }
    else if (GetFileAttributesExA(arc, GetFileExInfoStandard, &fa)) snprintf(stamp, sizeof g_store_stamp, "data.arc size %llu time %08lx%08lx\n", (unsigned long long)(((uint64_t)fa.nFileSizeHigh << 32) | fa.nFileSizeLow), (unsigned long)fa.ftLastWriteTime.dwHighDateTime, (unsigned long)fa.ftLastWriteTime.dwLowDateTime);
    if (stamp[0] && vks_nush_on()) { size_t sl = strcspn(stamp, "\r\n"); snprintf(stamp + sl, sizeof g_store_stamp - sl, " +materials\n"); }      /* (all shaders) the store's own version */
    if (!prep_list(dir)) { g_store_whole = 0; return; }
    g_store_whole = 1;
    store_held(now, sizeof now, &nc, &nm, &ne);
    snprintf(note, sizeof note, "%s/store_source.txt", dir);
    FILE *f = fopen(note, "rb");
    if (f) { if (!fgets(was, sizeof was, f)) was[0] = 0; else if (!fgets(held, sizeof held, f)) held[0] = 0; fclose(f); held[strcspn(held, "\r\n")] = 0; }
    int named = getenv("SSBU_VK_CONTAINERS") != NULL, check = !named && !(getenv("SSBU_VK_STORE_CHECK") && !atoi(getenv("SSBU_VK_STORE_CHECK")));
    snprintf(path, sizeof path, "%s/store_building.txt", dir);
    if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) snprintf(why, sizeof why, "its making was interrupted");
    else if (stamp[0] && was[0] && strcmp(stamp, was)) snprintf(why, sizeof why, "it was made from another data.arc or by an older version (%.*s; now %.*s)", (int)strcspn(was, "\r\n"), was, (int)strcspn(stamp, "\r\n"), stamp);
    else if (!check || !stamp[0]) ;                /* no archive to build it from: what is there is used */
    else if (ne) snprintf(why, sizeof why, "%d of its files are empty", ne);
    else if (!was[0]) snprintf(why, sizeof why, "it has no note of a whole making");
    else if (held[0] ? strcmp(held, now) != 0 : vks_nush_on() && (nc < VKS_LIST_NCONT || nm < VKS_LIST_NNUSH))
        snprintf(why, sizeof why, "files are missing or others (there: %s; expected: %s)", now, held[0] ? held : "at least " VKS_STR(VKS_LIST_NCONT) " containers, " VKS_STR(VKS_LIST_NNUSH) " material files");
    if (!why[0]) { if (stamp[0] && !held[0] && !named) store_note_write(dir); return; }
    if (!stamp[0]) { g_store_whole = 0; return; }  /* interrupted, and no archive here: nothing is removed */
    printf("nvn_vk_store: the container store in %s is made again whole: %s. Its files and the preparation's marker are removed\n", dir, why);
    DeleteFileA(note);                             /* first: from here on the folder is not a whole one, whatever stops us */
    DeleteFileA(g_prep_marker);
    for (int i = 0; i < g_prep_nfiles; i++) { snprintf(path, sizeof path, "%s/%s", dir, g_prep_file[i].name); DeleteFileA(path); }
    g_prep_nfiles = 0;
    g_store_whole = 0;
}
static DWORD WINAPI prep_main(void *arg) {
    /* session 11: the default store is the one the HOST writes (nvn_vk_store.c: 393 containers of effect / container files
     * + the layout archives' ones); the folder of the Python tool (..\cache\vk_containers) is used only when named. */
    const char *dir = store_dir();
    char path[400];
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    (void)arg;
    if (g_store_whole != 1) {
        g_prep_state = 5;                          /* the store is being built: the progress overlay says so */
        int made = vks_build(dir);
        prep_list(dir);
        if (made > 0 && g_prep_nfiles) store_note_write(dir);      /* only a whole one gets its note; without it the next start builds again */
    }
    if (!g_prep_nfiles) {
        g_prep_state = 3;
        printf("nvn_vk_prep: NO PREPARATION: no *.bnsh file in %s and none could be made from data.arc. A container the game hands over inside a fight will be translated and compiled at its draws.\n", dir);
        seed_late_queue();                         /* (amd-start-hold) the list's pipelines are not in the start-up prewarm: made here instead */
#ifdef __APPLE__
        g_sw_round = 3;
        sw_last();
#endif
        return 0;
    }
    g_prep_state = 0;
    qsort(g_prep_file, (size_t)g_prep_nfiles, sizeof g_prep_file[0], prepfile_cmp);
    snprintf(g_prep_dir, sizeof g_prep_dir, "%s", dir);
    {   /* the index: every stage code of every file -> its file (hashing only) */
        LONG64 ti = tk();
        long long bytes = 0;
        g_prep_counting = !g_prep_marked && prep_share_on();
        for (int i = 0; i < g_prep_nfiles && !g_m4_quit; i++) {
            snprintf(path, sizeof path, "%s/%s", dir, g_prep_file[i].name);
            FILE *fp = fopen(path, "rb");
            if (!fp) continue;
            size_t n = g_prep_file[i].size;
            uint8_t *raw = n >= 0x60 ? malloc(n + 128) : NULL, *buf = raw ? raw + 16 : NULL;
            if (buf && fread(buf, 1, n, fp) == n && g32((uint64_t)(uintptr_t)buf) == 0x48534E42u) {
                int nj = 0;
                g_pix_cur = i; g_pix_lo = 0;
                cont_walk((uint64_t)(uintptr_t)buf, (uint64_t)n, -3, &nj, 0);
                if (g_pix_lo && g_pix_lo + 1024 <= (uint64_t)(uintptr_t)buf + n) g_pix_pool[i] = fnv(0xcbf29ce484222325ULL, (const void *)(uintptr_t)g_pix_lo, 1024);
                bytes += (long long)n;
                {   uint32_t no = g32((uint64_t)(uintptr_t)buf + 0x10);
                    char nm[48] = "";
                    if (no && no + 40 < n) snprintf(nm, sizeof nm, "%.40s", (const char *)buf + no);
                    g_prep_file[i].layout = strstr(nm, "ArchiveShader") != NULL;
                }
            } else if (g_prep_counting && buf && n >= 16 && g32((uint64_t)(uintptr_t)buf) == NUSH_MAGIC) { int nj = 0; nush_walk(buf, n, -3, &nj); }
            free(raw);
            fclose(fp);
        }
        for (int i = 0; i < g_prep_keep && i < 1024; i++) g_pix_announced[i] = 1;      /* made into memory by this thread anyway */
        g_pix_ready = 1;
        if (g_prep_counting) printf("nvn_vk_prep: %lld stage jobs to do, counted for the time left (SSBU_VK_PREP_SHARE=0: estimated from the files, as before)\n", (long long)g_prep_want);
        g_prep_counting = 0;
        printf("nvn_vk_prep: index of the game's containers ready %.1f s after the start of the preparation (frame %lld): %d files, %lld MB, %lld (variation, file) entries, %lld of them a variation that another file holds too\n", (double)(tk() - ti) / (double)fq.QuadPart, (long long)nvn_front_frame_next(), g_prep_nfiles, bytes >> 20, (long long)g_pix_n, (long long)g_pix_shared);
        fflush(stdout);
    }
    int todo = g_prep_marked && g_prep_nfiles > g_prep_keep ? g_prep_keep : g_prep_nfiles;      /* marked: an earlier run prepared everything; only the containers kept in memory */
    if (getenv("SSBU_VK_PREP_LIMIT") && atoi(getenv("SSBU_VK_PREP_LIMIT")) > 0 && atoi(getenv("SSBU_VK_PREP_LIMIT")) < todo) { todo = atoi(getenv("SSBU_VK_PREP_LIMIT")); g_prep_limited = 1; printf("nvn_vk_prep: TEST: only the first %d containers are prepared (SSBU_VK_PREP_LIMIT): no marker will be written\n", todo); }
    SetThreadPriority(GetCurrentThread(), g_prep_loadall ? THREAD_PRIORITY_NORMAL : THREAD_PRIORITY_BELOW_NORMAL);
    if (g_prep_loadall) { g_prep_urgent = 1; WakeAllConditionVariable(&g_jq_cv); }    /* the start: no fight, every worker at normal priority */
    g_prep_t0 = tk();
    g_prep_state = 1;
    prep_line("start");
    LONG64 last = tk();
    /* session 11, the ORDER: (1) the files whose pool an earlier run saw laid INSIDE a fight (late_containers.txt), (2) the
     * layout archives' containers, smallest first (124 files, 9.6 MB: 12 of the 13 pools laid inside the first fight of run
     * s11n1 were of this kind: the fight's own screen layouts), (3) the others, largest first as before. Containers kept in
     * memory (SSBU_VK_PREP_KEEP, off) keep their old place: the first g_prep_keep of the size order. */
    static int ord[1024];
    int no = 0, nlate = 0, nlay = 0;
    {   FILE *lf = fopen(vkc_file("late_containers.txt"), "rb");
        char ln[80];
        while (lf && fgets(ln, sizeof ln, lf)) { ln[strcspn(ln, "\r\n")] = 0; for (int i = 0; i < g_prep_nfiles; i++) if (!strcmp(ln, g_prep_file[i].name)) g_prep_file[i].late = 1; }
        if (lf) fclose(lf);
    }
    for (int i = 0; i < g_prep_keep && i < g_prep_nfiles; i++) ord[no++] = i;
    for (int i = g_prep_keep > 0 ? g_prep_keep : 0; i < g_prep_nfiles; i++) if (g_prep_file[i].late) { ord[no++] = i; nlate++; }
    for (int i = g_prep_nfiles - 1; i >= (g_prep_keep > 0 ? g_prep_keep : 0); i--) if (!g_prep_file[i].late && g_prep_file[i].layout) { ord[no++] = i; nlay++; }
    for (int i = g_prep_keep > 0 ? g_prep_keep : 0; i < g_prep_nfiles; i++) if (!g_prep_file[i].late && !g_prep_file[i].layout) ord[no++] = i;
    printf("nvn_vk_prep: order: %d file(s) whose pool an earlier run saw laid inside a fight, then %d layout-archive containers (smallest first), then %d others (largest first)\n", nlate, nlay, no - nlate - nlay);
#ifdef __APPLE__
    for (int round = 0; round < 3 && sw_on() && !g_prep_marked && !g_m4_quit; round++) {      /* the programs the list names: the common ones, then the others */
        g_sw_round = round;
        LONG64 tr = tk();
        int cap = g_prep_cap;
        g_prep_cap = round == 2 ? (cap + g_sw_cap) / 2 : g_sw_cap;
        if (round) sw_rest(round == 1 ? SW_COMMON : 0);
        for (int i = 0; i < g_prep_nfiles && !g_m4_quit; i++) {
            snprintf(path, sizeof path, "%s/%s", dir, g_prep_file[i].name);
            FILE *fp = fopen(path, "rb");
            size_t n = g_prep_file[i].size;
            uint8_t *raw = fp && n >= 0x60 ? malloc(n + 128) : NULL, *buf = raw ? raw + 16 : NULL;
            int nj = 0;
            if (buf && fread(buf, 1, n, fp) == n && g32((uint64_t)(uintptr_t)buf) == 0x48534E42u) cont_walk((uint64_t)(uintptr_t)buf, (uint64_t)n, -5, &nj, 0);
            free(raw);
            if (fp) fclose(fp);
            EnterCriticalSection(&g_sh_lock);
            while (g_pq_queued - g_pq_done > 600 && !g_m4_quit) SleepConditionVariableCS(&g_sh_cv, &g_sh_lock, 200);
            LeaveCriticalSection(&g_sh_lock);
        }
        EnterCriticalSection(&g_sh_lock);
        while (g_pq_done < g_pq_queued && !g_m4_quit) SleepConditionVariableCS(&g_sh_cv, &g_sh_lock, 200);
        LeaveCriticalSection(&g_sh_lock);
        g_prep_cap = cap;
        printf("nvn_vk_prep: the list's %s: done %.1f s after they were begun (frame %lld); pipelines of the list queued so far: %lld of %d\n", round == 2 ? "other programs and pipelines" : round ? "common programs and pipelines" : "programs and pipelines of nearly every fight",
               (double)(tk() - tr) / (double)fq.QuadPart, (long long)nvn_front_frame_next(), (long long)g_sw_n, g_seed_n);
        fflush(stdout);
    }
    g_sw_round = 3;
    sw_last();
#endif
    for (int oi = 0; oi < todo && !g_m4_quit; oi++) {
        int i = ord[oi];
        snprintf(path, sizeof path, "%s/%s", dir, g_prep_file[i].name);
        FILE *fp = fopen(path, "rb");
        if (!fp) continue;
        size_t n = g_prep_file[i].size;
        uint8_t *raw = n >= 0x60 ? malloc(n + 128) : NULL, *buf = raw ? raw + 16 : NULL;
        if (buf && fread(buf, 1, n, fp) == n && g32((uint64_t)(uintptr_t)buf) == 0x48534E42u) {
            int nj = 0, nv = cont_walk((uint64_t)(uintptr_t)buf, (uint64_t)n, i < g_prep_keep ? -1 : -2, &nj, 0);
            if (nv < 0) g_prep_bad++; else g_prep_vars += nv;
        } else if (buf && g32((uint64_t)(uintptr_t)buf) == NUSH_MAGIC) {      /* (all shaders) read whole by the test above */
            int nj = 0, nv = nush_walk(buf, n, i < g_prep_keep ? -1 : -2, &nj);
            if (nv < 0) g_prep_bad++; else g_prep_vars += nv;
        }
        free(raw);                                  /* the jobs hold their own copy of the code */
        fclose(fp);
        g_prep_read = oi + 1;
        if (i == g_prep_keep - 1) {                /* the containers made into memory alone, so that their end is in the log */
            EnterCriticalSection(&g_sh_lock);
            while (g_pq_done < g_pq_queued && !g_m4_quit) SleepConditionVariableCS(&g_sh_cv, &g_sh_lock, 100);
            LeaveCriticalSection(&g_sh_lock);
            prep_line("the containers made into memory (the largest first) are done");
        }
        EnterCriticalSection(&g_sh_lock);          /* not more than 600 copies of code waiting */
        while (g_pq_queued - g_pq_done > 600 && !g_m4_quit) {
            SleepConditionVariableCS(&g_sh_cv, &g_sh_lock, 200);
            if (hold_count_on()) { LeaveCriticalSection(&g_sh_lock); prep_title_tick(); EnterCriticalSection(&g_sh_lock); }
            if (tk() - last > 10 * fq.QuadPart) { last = tk(); LeaveCriticalSection(&g_sh_lock); prep_line("progress"); EnterCriticalSection(&g_sh_lock); }
        }
        LeaveCriticalSection(&g_sh_lock);
    }
    EnterCriticalSection(&g_sh_lock);
    while (g_pq_done < g_pq_queued && !g_m4_quit) {
        SleepConditionVariableCS(&g_sh_cv, &g_sh_lock, 200);
        if (hold_count_on()) { LeaveCriticalSection(&g_sh_lock); prep_title_tick(); EnterCriticalSection(&g_sh_lock); }
        if (tk() - last > 10 * fq.QuadPart) { last = tk(); LeaveCriticalSection(&g_sh_lock); prep_line("progress"); EnterCriticalSection(&g_sh_lock); }
    }
    int whole = g_pq_done == g_pq_queued && g_prep_read == todo;
    LeaveCriticalSection(&g_sh_lock);
    if (whole && !g_prep_marked && g_seed_on && !g_prep_limited) {      /* (amd-shader-prep) the stage records exist now: the seed's pipelines */
        seed_after_prep();
        EnterCriticalSection(&g_sh_lock);
        while (g_pq_done < g_pq_queued && !g_m4_quit) {
            SleepConditionVariableCS(&g_sh_cv, &g_sh_lock, 200);
            if (tk() - last > 10 * fq.QuadPart) { last = tk(); LeaveCriticalSection(&g_sh_lock); prep_line("progress (the shipped list's pipelines)"); EnterCriticalSection(&g_sh_lock); }
        }
        whole = g_pq_done == g_pq_queued;
        LeaveCriticalSection(&g_sh_lock);
        g_seed_t1 = tk();
        if (g_seed_t0) printf("nvn_vk_seed: after the preparation: %lld pipelines of the list made, %lld were there already, %lld still without their stage records (codes not in the game's containers), %lld variants with a key translated for it; %.1f s on the workers\n",
                              (long long)g_seed_made, (long long)g_seed_had, (long long)g_seed_missing, (long long)g_seed_varmade, (double)(g_seed_t1 - g_seed_t0) / (double)fq.QuadPart);
        fflush(stdout);
    }
    {   /* TEST ONLY, SSBU_VK_PREP_END_AT=<frame>: the end below is held back until that game frame (to place it in a fight or a loading screen) */
        LONG64 at = getenv("SSBU_VK_PREP_END_AT") ? atoll(getenv("SSBU_VK_PREP_END_AT")) : 0;
        while (whole && at > 0 && nvn_front_frame_next() < at && !g_m4_quit) Sleep(5);
        while (whole && at < 0 && g_battle_frames < -at && !g_m4_quit) Sleep(1);      /* a negative value: that many battle frames after the first one */
        if (g_m4_quit && at) whole = 0;
    }
    g_prep_t1 = tk();
    printf("nvn_vk_prep: into the cache only: %lld stage variants (%lld read from a record of an earlier run, the others translated now), %lld stage libraries compiled and released, %lld met again in a later variation, %lld left to the game's own path (already handed over); worker time: %.0f s stages, %.0f s libraries; at most %d workers at a time (%d in a fight)\n",
           (long long)g_prep_stages, (long long)g_prep_fromrec, (long long)g_prep_libs, (long long)g_prep_dup, (long long)g_prep_had, (double)g_prep_tr_tk / (double)fq.QuadPart, (double)g_prep_lib_tk / (double)fq.QuadPart, g_prep_cap, g_prep_fight_cap);
    if (g_xprog) printf("nvn_vk_xprog: %lld variations and programs of content outside Arena left out, %lld of them handed over by the game itself\n", (long long)g_xprog_left, (long long)g_xprog_game);
    if (whole && g_prep_marked) seed_link_all();
    if (whole && g_prep_marked && seed_hold_load()) { g_seed_late = 2; mod_sweep_start(); }      /* (all shaders) nothing left for the background pass */
    if (g_prep_loadall) g_prep_urgent = 0;
    if (whole && g_prep_marked) { g_prep_state = 2; vkp_after_load(); prep_line(g_prep_loadall ? "FINISHED: every container of the game's data is in memory (shader_load = start)" : "FINISHED (the containers kept in memory; the rest was prepared by an earlier run)"); seed_late_queue(); }
    else if (whole) {
        vkj_finish();                              /* the pack is whole before the marker says so */
        if (g_seed_on && g_seed_queued && !g_prep_limited && g_pw_left <= 0) pbin_tidy();      /* everything was asked for: the rest of the file is of earlier versions */
        g_prep_state = 2;
        prep_line("FINISHED: every stage of every container of the game's data is made");
        /* session 12: NOT saved here any more (see pcache_save_at: this thread serialising the live cache during play was the
         * owner's freeze). The render thread writes cache and marker inside the next held loading screen, or the exit path does. */
        if (getenv("SSBU_VK_PCSAVE") && !strcmp(getenv("SSBU_VK_PCSAVE"), "prep")) pcache_save_at(2, 1);
        else InterlockedExchange(&g_pcsave_want, 1);
        printf("nvn_vk_prep: %d containers not understood; frames of a fight that passed while the preparation ran: %lld; %s\n", g_prep_bad, (long long)g_prep_fight_frames,
               g_pcsave_want ? "the pipeline cache and the marker are written inside the next held loading screen or at exit (not by this thread during play)" : "pipeline cache written by this thread at once (SSBU_VK_PCSAVE=prep)");
        fflush(stdout);
    } else prep_line("STOPPED before its end (the game is closing)");
    return 0;
}
/* SSBU_VK_SWEEP_LOG=1 (a measurement, off by default): WHEN do a container's bytes arrive in the game's memory? Every 2 s a
 * thread looks at the first words of every committed, writable 4 KB step of the process (ReadProcessMemory: memory given
 * back meanwhile is a failed call, not a fault) and prints each container header the first time it is seen at an address. */
static DWORD WINAPI sweep_main(void *arg) {
    static struct { uint64_t a; uint32_t size; } seen[4096];
    int nseen = 0;
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    HANDLE me = GetCurrentProcess();
    (void)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    while (!g_m4_quit) {
        Sleep(2000);
        LONG64 t0 = tk();
        long long steps = 0, frame0 = nvn_front_frame_next();
        int fresh = 0;
        uint64_t a = 0x10000;
        MEMORY_BASIC_INFORMATION mi;
        while (a < 0x7ffffffe0000ull && VirtualQuery((const void *)(uintptr_t)a, &mi, sizeof mi) && !g_m4_quit) {
            uint64_t lo = (uint64_t)(uintptr_t)mi.BaseAddress, hi = lo + mi.RegionSize;
            if (mi.State == MEM_COMMIT && mi.Protect == PAGE_READWRITE && mi.Type != MEM_IMAGE && (lo >> 28) != 0x710)
                for (uint64_t p = (lo + 0xfff) & ~0xfffull; p + 0x40 <= hi; p += 0x1000) {
                    uint32_t hd[8];
                    SIZE_T got = 0;
                    steps++;
                    if (!ReadProcessMemory(me, (const void *)(uintptr_t)p, hd, 32, &got) || got != 32) break;
                    if (hd[0] != 0x48534E42u || (hd[3] & 0xffff) != 0xFEFFu || hd[7] < 0x60 || hd[7] > (64u << 20)) continue;
                    int k;
                    for (k = 0; k < nseen; k++) if (seen[k].a == p && seen[k].size == hd[7]) break;
                    if (k < nseen || nseen == 4096) continue;
                    seen[nseen].a = p; seen[nseen++].size = hd[7];
                    fresh++;
                    if (hd[7] >= (256u << 10)) printf("nvn_vk_sweep: a container of %u KB is in memory at %llx, first seen by the sweep that began at frame %lld (%s)\n", hd[7] >> 10, (unsigned long long)p, frame0, fight_recent() ? "near a fight" : "no fight");
                }
            a = hi;
        }
        if (fresh) { printf("nvn_vk_sweep: sweep from frame %lld: %d new container headers (%d so far), %lld steps of 4 KB read in %.0f ms\n", frame0, fresh, nseen, steps, (double)(tk() - t0) * 1000.0 / (double)fq.QuadPart); fflush(stdout); }
    }
    return 0;
}
/* SSBU_PREPARE_ONLY: the launcher's progress, `##prep {json}` twice a second from the device's creation on (reading the
 * game data comes before the game's first present, where prep_first_hold takes over the waiting); the same share as the
 * first-run screen: reading data.arc is the first tenth, then jobs done of jobs known + about 90 a file not read yet */
#ifdef __APPLE__
/* (29/12) macOS, the list made part by part (pcs_plan): its two halves, each measured by its own work, as shares of the time. The
 * translation (MAC_TR of the whole): the stages made of those the list names. Before, only files read counted, which begin after it: 0 %
 * for 95 s; then g_prep_stages alone, which the list's own rounds do not count (sw_variants makes theirs): 0 % for 60 s. The list: its
 * last pipelines take longer than its first (measured on an M4, the pack written as it goes: 36 % of them after 27 % of the time, 60 %
 * after 55 %, 75 % after 68 %): 0.65 x + 0.35 x^2 follows that to 4 %. */
#define MAC_TR 0.40                                 /* (an estimate: the time left is shown only during the list and does not depend on it) */
static int u64_cmp(const void *a, const void *b) { uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b; return x < y ? -1 : x > y; }
static int seed_nstage(void) {                     /* how many different stages the list names */
    static int n = -1;
    if (n >= 0) return n;
    uint64_t *h = malloc(2 * (size_t)g_seed_n * sizeof *h); int k = 0, u = 0;
    if (!h) return 0;
    for (int i = 0; i < g_seed_n; i++) { h[k++] = g_seed_pr[i].vs_h; if (g_seed_pr[i].fs_h) h[k++] = g_seed_pr[i].fs_h; }
    qsort(h, (size_t)k, sizeof *h, u64_cmp);
    for (int i = 0; i < k; i++) if (!i || h[i] != h[i - 1]) u++;
    free(h);
    return n = u;
}
static double mac_plan_share(void) {
    double x = g_seed_queued ? (double)g_seed_done / (double)g_seed_n : 0.0, y = seed_nstage() > 0 ? (double)(g_sw_nst > g_prep_stages + g_prep_had ? g_sw_nst : g_prep_stages + g_prep_had) / (double)seed_nstage() : 0.0;
    if (x > 1.0) x = 1.0;
    if (y > 1.0) y = 1.0;
    if (g_seed_queued) y = 1.0;
    return MAC_TR * y + (1.0 - MAC_TR) * (0.65 * x + 0.35 * x * x);
}
#endif
#ifndef __APPLE__
/* (29/12) Windows and Linux, the preparation's two halves, each by its own work. The translation: its jobs are counted beforehand (the
 * index); before, every file still to be read stood for 90 of them, but the largest are read first and the 300 small ones at the end hold
 * few: 57,600 expected instead of 34,119, "about 5 min left" with 40 s to go (GTX 1050 Ti). Its first jobs are the heaviest: 1.5 x - 0.5 x^2
 * follows the time to 5 % on that PC (4 workers) and on a Zen 2 with an RX 6800 XT (10 workers). The list, only where the driver makes
 * whole pipelines (AMD): PREP_TR is a guess, the driver's share of the time differs; so there the time left is shown once the list
 * has a speed of its own, as on macOS. The time left is worked out with the mean speed of the half that runs, on this PC: the speed of
 * the last 40 s alone took a run of light programs for the pace of all ("2 min" with 3.3 to go, and it never rises). */
#define PREP_TR 0.25
static int prep_has_list(void) { const char *e = getenv("SSBU_VK_SEED_PREP"); return g_seed_on && g_seed_n > 0 && !(e && !atoi(e)); }
static double g_share_half;                        /* how far the half that runs is (prep_eta_step) */
static double prep_share(void) {
    double x = (double)g_pq_done / (double)(g_prep_want > g_pq_queued || g_seed_queued ? g_prep_want : g_pq_queued), s = 0.0;
    if (g_seed_queued) { x = 1.0; s = (double)g_seed_done / (double)g_seed_n; }
    if (x > 1.0) x = 1.0;
    if (s > 1.0) s = 1.0;
    x = 1.5 * x - 0.5 * x * x;
    g_share_half = g_seed_queued ? s : x;
    return prep_has_list() ? PREP_TR * x + (1.0 - PREP_TR) * s : x;
}
#endif
static void prep_work_progress(int loadall, int *store_phase, double *out_f, LONG64 *out_dn, LONG64 *out_tot) {
    int st = g_prep_state;
    LONG64 dn = g_pq_done, qd = g_pq_queued, left_files = g_prep_nfiles - g_prep_read;
    LONG64 hd = 0, ht = 0;
    hold_progress(&hd, &ht);
    if (hold_count_on()) { dn = hd; qd = ht; left_files = 0; }
    *store_phase = (st == 5 || !g_prep_nfiles);
    if (*store_phase) {
        *out_f = 0.05 * (double)g_store_pct / 100.0;
        *out_dn = g_store_pct; *out_tot = 100;
        return;
    }
    if (loadall) {
        LONG64 tot = qd + (left_files > 0 ? left_files : 0) * 90;
        *out_f = tot > 0 ? (double)dn / (double)tot : 0.0;
        *out_dn = dn; *out_tot = tot;
        if (*out_f > 0.999) *out_f = 0.999;
        return;
    }
#ifdef __APPLE__
    if (sw_on() && g_seed_n > 0) {
        /* macOS first-run prep: sw_on() rounds actually build the seed list's pipelines before the container loop,
         * so seed_done clamped to seed_n tracks the known total from the start without phantom jobs. */
        LONG64 sd = g_seed_done;
        if (sd < 0) sd = 0;
        if (sd > (LONG64)g_seed_n) sd = (LONG64)g_seed_n;
        double sf = (double)sd / (double)g_seed_n;
        double ff = g_prep_nfiles > 0 ? (double)g_prep_read / (double)g_prep_nfiles : 1.0;
        if (ff < 0.0) ff = 0.0;
        if (ff > 1.0) ff = 1.0;
        *out_f = g_prep_only && pcs_plan_on() ? mac_plan_share() : 0.94 * sf + 0.06 * ff;
        *out_dn = sd; *out_tot = (LONG64)g_seed_n;
    } else
#endif
#ifndef __APPLE__
    if (g_prep_want > 0 && !g_prep_marked) {
        *out_f = 0.05 + 0.95 * prep_share();
        *out_dn = g_pq_done; *out_tot = g_prep_want + (prep_has_list() ? (LONG64)g_seed_n : 0);
        if (*out_dn > *out_tot) *out_tot = *out_dn;
    } else
#endif
    {
        LONG64 tot = qd + (left_files > 0 ? left_files : 0) * 90;
        double f = tot > 0 ? (double)dn / (double)tot : 0.0;
        *out_f = 0.05 + 0.95 * f;
        *out_dn = dn; *out_tot = tot;
    }
    if (*out_f < 0.0) *out_f = 0.0;
    if (*out_f > 0.999) *out_f = 0.999;
}
/* Recent-speed, steady, never-rising ETA tracker (one wait at a time). Returns formatted text & eta_s (-1 = hidden). */
typedef struct {
    double t[64], f[64];
    int head, count;
    double max_f, ema_s, last_sample, phase_t0;
    int max_pct, shown_min, last_round;
} PrepEta;
static void prep_eta_reset(PrepEta *e) { memset(e, 0, sizeof *e); e->shown_min = -1; e->last_sample = -10.0; e->last_round = -1; }
static void prep_eta_step(PrepEta *e, int loadall, int store_phase, double el, double f_raw,
                          int *out_pct, int *out_eta_s, double *out_raw_s, char *out_txt, size_t txt_n) {
    if (f_raw > 0.999) f_raw = 0.999;
    if (f_raw > e->max_f) e->max_f = f_raw;
    double f = e->max_f;
    int pct = (int)(f * 100.0);
    if (pct > 99) pct = 99;
    if (pct > e->max_pct) e->max_pct = pct;
    *out_pct = e->max_pct;
    *out_eta_s = -1;
    *out_raw_s = -1.0;
    if (txt_n) out_txt[0] = 0;
    if (loadall || store_phase) return;            /* normal start load and store scan: no ETA line */
    if (e->shown_min >= 0) {                       /* once a time is shown it stays while no fresh speed is known (a slow stretch): the line must not come and go */
        *out_eta_s = e->shown_min ? e->shown_min * 60 : 30;
        if (txt_n) snprintf(out_txt, txt_n, e->shown_min ? "about %d min left" : "less than a minute left", e->shown_min);
    }
#ifdef __APPLE__
    if (sw_on()) {
        int r = g_prep_only && pcs_plan_on() ? (g_seed_queued ? 2 : 0) : g_sw_round;      /* (the plan: the list begins when the translation is over) */
        if (r != e->last_round) {
            e->last_round = r;
            if (r == 2) {                          /* Round 2 is the heavy ~90% pass: reset rate window so fast Rounds 0-1 don't bias it */
                e->head = 0; e->count = 0; e->phase_t0 = el; e->last_sample = -10.0;
            }
        }
    }
#endif
    if (el - e->last_sample >= 1.0) {
        e->last_sample = el;
        e->t[e->head] = el;
        e->f[e->head] = f;
        e->head = (e->head + 1) & 63;
        if (e->count < 64) e->count++;
    }
    /* Wait until steady: enough elapsed time, enough progress, and if macOS sw_on() is active wait for Round 2
     * to accumulate ~20 s of its own speed. */
#ifndef __APPLE__
    int own = g_prep_want > 0 && !g_prep_marked, half = own && g_seed_queued ? 2 : 1;
    if (own && e->last_round != half) { e->last_round = half; e->head = e->count = 0; e->phase_t0 = el; e->last_sample = -10.0; }      /* a half begins: its speed alone from here */
#endif
#ifdef __APPLE__
    int round_ok = sw_on() && g_prep_only && pcs_plan_on() ? g_seed_queued && el - e->phase_t0 >= 20.0 : (!sw_on() || (g_sw_round >= 2 && el - e->phase_t0 >= 20.0) || el >= 65.0);
#else
    int round_ok = !own || ((g_seed_queued || !prep_has_list()) && el - e->phase_t0 >= 20.0 && g_share_half > 0.02);
#endif
    if (el < 20.0 || e->max_pct < 5 || !round_ok || e->count < 16) return;
    /* Find oldest sample within the last 40 s (at least 15 s ago) for recent speed */
    int idx = -1;
    double best_dt = 0.0;
    for (int i = 0; i < e->count; i++) {
        int k = (e->head - 1 - i + 64) & 63;
        double dt = el - e->t[k];
        if (dt >= 15.0 && dt <= 40.0) { idx = k; best_dt = dt; }
        else if (dt > 40.0) break;
    }
    if (idx < 0 || best_dt < 15.0) return;
    double df = f - e->f[idx];
    if (df <= 1e-4) return;
    double raw = (1.0 - f) * (best_dt / df);
#ifndef __APPLE__
    if (own) raw = (el - e->phase_t0) * (1.0 - g_share_half) / g_share_half;
#endif
    if (raw < 0.0) raw = 0.0;
    *out_raw_s = raw;
    if (e->ema_s <= 0.0) e->ema_s = raw;
    else e->ema_s = 0.45 * raw + 0.55 * e->ema_s;
    int disp_min = e->ema_s < 60.0 ? 0 : (int)((e->ema_s + 30.0) / 60.0);
    if (e->shown_min < 0 || disp_min < e->shown_min) e->shown_min = disp_min;
    if (e->shown_min == 0) {
        *out_eta_s = 30;
        if (txt_n) snprintf(out_txt, txt_n, "less than a minute left");
    } else {
        *out_eta_s = e->shown_min * 60;
        if (txt_n) snprintf(out_txt, txt_n, "about %d min left", e->shown_min);
    }
}
static volatile LONG g_prep_ending;                /* SSBU_PREPARE_ONLY: a thread writes the last save and ends the process, the others wait */
static volatile LONG g_prep_said;                  /* the last `##prep` line is out: nothing after it */
static LONG64 g_prep_only_t0;
static DWORD WINAPI prep_ending_line(void *arg) {  /* the save can take a while (a slow disk, 1 GB): the launcher still hears something */
    (void)arg;
    for (; !g_prep_said; Sleep(500)) {
        printf("##prep {\"state\":\"running\",\"phase\":\"shaders\",\"pct\":99,\"eta\":30,\"eta_text\":\"less than a minute left\",\"done\":%lld,\"total\":%lld,\"files\":%d,\"nfiles\":%d}\n",
               (long long)g_pq_done, (long long)g_pq_done, g_prep_read, g_prep_nfiles);
        fflush(stdout);
    }
    return 0;
}
static void prep_ending_claim(void) {
    if (InterlockedExchange(&g_prep_ending, 1)) for (;;) Sleep(1000);
    CloseHandle(CreateThread(NULL, 0, prep_ending_line, NULL, 0, NULL));
}
static void prep_only_end(int code, const char *state) {
    InterlockedExchange(&g_prep_said, 1);
    printf("##prep {\"state\":\"%s\"}\n", state);
    { void log_drain(void); log_drain(); }
    TerminateProcess(GetCurrentProcess(), (UINT)code);
}
/* SSBU_PREPARE_ONLY: everything is made: prep_main has come to its end (the shipped list is part of it) and so have the pipelines of
 * earlier runs (pipes.bin, the start-up prewarm). It ends HERE, not at the game's first present: a tester's preparation (a new driver:
 * 9,410 pipelines in pipes.bin, every stage there) was over 59 s before that present, which then found nothing to wait for and let the
 * hidden game go on for ever, with its sound. */
static int prep_only_over(void) {
    if (!g_prep_thread || WaitForSingleObject(g_prep_thread, 0) == WAIT_TIMEOUT) return 0;
    return g_pw_left <= 0;
}
static void prep_only_finish(void) {
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    prep_ending_claim();
    InterlockedExchange(&g_pcsave_want, 0);
    if (g_prep_state != 2 && g_prep_state != 3) {   /* it gave up before its end: what there is is kept, no marker */
        printf("nvn_vk_prep: the preparation ended without being whole (state %d, %d of %d files, %lld of %lld jobs)\n", g_prep_state, g_prep_read, g_prep_nfiles, (long long)g_pq_done, (long long)g_pq_queued);
        pcache_save_at(0, 0);
        prep_only_end(1, "stopped");
    }
    printf("nvn_vk_prep: FIRST-RUN PREPARATION FINISHED in %.1f s on %d workers (state %d): %lld stage jobs; the pipeline cache and the marker are written now, then this process ends (SSBU_PREPARE_ONLY)\n",
           g_prep_only_t0 ? (double)(tk() - g_prep_only_t0) / (double)fq.QuadPart : 0.0, g_pw_nthread, g_prep_state, (long long)g_pq_done);
    fflush(stdout);
    if (g_prep_state == 3) prep_only_end(4, "nodata");
    pcache_save_at(0, 1);
    prep_only_end(0, "done");
}
static int prep_only_on(void) { const char *e = getenv("SSBU_PREPARE_ONLY"); return g_prep_only || (e && atoi(e) != 0); }
/* the render thread at the game's first present: with SSBU_PREPARE_ONLY nothing gets past it, whatever let it come this far */
static void prep_only_wait(void) {
    for (;; Sleep(100)) {
        if (!g_prep_thread) prep_only_end(3, "unsupported");
        if (prep_only_over()) prep_only_finish();
        if (g_display_close || g_m4_quit) { prep_ending_claim(); pcache_save_at(0, 0); prep_only_end(1, "stopped"); }
    }
}
static DWORD WINAPI prep_only_progress(void *arg) {
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    LONG64 t0 = tk();
    PrepEta pe;
    prep_eta_reset(&pe);
    (void)arg;
    g_prep_only_t0 = t0;
    while (!g_m4_quit) {
        int st = g_prep_state, store_phase = 0, pct = 0, eta = -1;
        if (prep_only_over()) prep_only_finish();
#ifndef _WIN32
        /* Cancel (SIGTERM, display.c prep_term) while the game is still booting: prep_first_hold is minutes away on a slow PC
         * (GTX 1050 Ti: 148 s), so the stop is done here. What was made is saved, as there. */
        if (g_display_close) {
            prep_ending_claim();
            pcache_save_at(0, 0);
            prep_only_end(1, "stopped");
        }
#endif
        LONG64 dn = 0, tot = 0;
        double el = (double)(tk() - t0) / (double)fq.QuadPart, f = 0.0, raw_s = -1.0;
        char eta_txt[48] = "";
        prep_work_progress(0, &store_phase, &f, &dn, &tot);
        prep_eta_step(&pe, 0, store_phase, el, f, &pct, &eta, &raw_s, eta_txt, sizeof eta_txt);
        if (!g_prep_ending) {
            printf("##prep {\"state\":\"running\",\"phase\":\"%s\",\"pct\":%d,\"eta\":%d,\"eta_text\":\"%s\",\"done\":%lld,\"total\":%lld,\"files\":%d,\"nfiles\":%d}\n",
                   store_phase ? "data" : "shaders", pct, eta, eta_txt,
                   (long long)dn, (long long)tot, g_prep_read, g_prep_nfiles);
            fflush(stdout);
        }
        Sleep(500);
    }
    return 0;
}
/* The driver that never comes back from a pipeline (OpenSmash Ultimate 5c5043c3, 5d2bbcfd): the preparation would wait for ever, and so
 * would every start after it. While the shaders are prepared or loaded: no pipeline finished for 120 s and the one begun first still
 * the same = it goes on the list of what is left out (nvn_vk_skip.inc). The launcher's preparation then ends with code 5 (stuck, one
 * left out) and the launcher starts it again, it goes on from its records; a game that is starting goes on without it.
 * Counted in seconds this thread was awake: a PC that slept is no hang. SSBU_VK_PREP_STUCK=<s>, 0 = off (as before). */
static volatile LONG g_making_stuck;
static DWORD WINAPI making_watch(void *arg) {
    const char *e = getenv("SSBU_VK_PREP_STUCK");
    int limit = e && *e ? atoi(e) : 120, n = 0;
    uint64_t id = 0; LONG ended = -1;
    (void)arg;
    while (limit > 0 && !g_m4_quit && (g_prep_only || (g_prep_state != 2 && g_prep_state != 3))) {
        Sleep(1000);
        int at = -1; LONG slots = g_making_n < MAKING_SLOTS ? g_making_n : MAKING_SLOTS;
        for (LONG i = 0; i < slots; i++) if (g_making[i].busy && (at < 0 || g_making[i].since < g_making[at].since)) at = (int)i;
        uint64_t now = at < 0 ? 0 : g_making[at].id;
        if (at < 0 || ended != g_making_ended || now != id) { ended = g_making_ended; id = now; n = 0; continue; }
        if (++n < limit) continue;
        int out = vkskip_add(id);
        printf("nvn_vk: THE GRAPHICS DRIVER IS STUCK: no pipeline finished for %d s; the first one begun is the %s %016llx: %s\n", limit, g_making[at].what ? g_making[at].what : "?",
               (unsigned long long)id, out ? "left out from now on (vulkan_skip_auto.txt; draws that need it are skipped)" : "it cannot be left out (no name, or SSBU_VK_AUTO_SKIP=0)");
        fflush(stdout);
        if (g_prep_only) TerminateProcess(GetCurrentProcess(), out ? 5 : 1);
        InterlockedExchange(&g_making_stuck, 1);
        break;
    }
    return 0;
}
static void prep_start(void) {
    const char *e = getenv("SSBU_VK_PREP");
    {   const char *o = getenv("SSBU_PREPARE_ONLY"); g_prep_only = o && atoi(o) != 0; }
    if (getenv("SSBU_VK_SWEEP_LOG") && atoi(getenv("SSBU_VK_SWEEP_LOG"))) CloseHandle(CreateThread(NULL, 0, sweep_main, NULL, 0, NULL));
    /* (amd-shader-prep) also WITHOUT pipeline libraries (AMD, whole pipelines): every stage variant is translated into the cache
     * (records + SPIR-V, the same on every GPU), no shader module is made, and the seed list's pipelines follow
     * (seed_after_prep). SSBU_VK_PREP_WHOLE=0: off there, as before. */
    int whole_on = !(getenv("SSBU_VK_PREP_WHOLE") && !atoi(getenv("SSBU_VK_PREP_WHOLE")));
    int on = e ? atoi(e) != 0 : D.has_gpl ? gpl_sep() : whole_on;
    if (getenv("SSBU_VK_PREP_FIGHT")) g_prep_fight_cap = atoi(getenv("SSBU_VK_PREP_FIGHT"));
    g_prep_cap = g_pw_nthread > 1 ? g_pw_nthread / 2 : 1;
    if (getenv("SSBU_VK_PREP_WORKERS") && atoi(getenv("SSBU_VK_PREP_WORKERS")) > 0) g_prep_cap = atoi(getenv("SSBU_VK_PREP_WORKERS"));
    /* (amd-fixes, from OpenSmash #428 / #434) integrated graphics share the processor's power budget: the preparation that
     * runs behind the menus while the game is played takes ONE worker there (the first-run screen and LOADING SHADERS, which
     * hold the game anyway, and the game's own programs keep every worker). SSBU_VK_IGPU_ONE_WORKER=0: half of them, as before. */
    if (V.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU && !getenv("SSBU_VK_PREP_WORKERS") && !(getenv("SSBU_VK_IGPU_ONE_WORKER") && getenv("SSBU_VK_IGPU_ONE_WORKER")[0] == '0')) {
        g_prep_cap = 1;
        printf("nvn_vk_prep: integrated GPU: the preparation behind the menus uses one worker (SSBU_VK_IGPU_ONE_WORKER=0: %d)\n", g_pw_nthread > 1 ? g_pw_nthread / 2 : 1);
    }
#ifdef __APPLE__
    g_sw_cap = getenv("SSBU_VK_PREP_WORKERS") || g_pw_nthread < 4 ? g_prep_cap : g_pw_nthread - 2;      /* for the list */
#endif
    if (getenv("SSBU_VK_PREP_KEEP")) g_prep_keep = atoi(getenv("SSBU_VK_PREP_KEEP"));
    /* session 14: VK_KEYS_VERSION = the version of what feeds the driver's keys besides the shader text: the library layout
     * (the one-layout sets: 66 buffers, 128 samplers) and the dynamic-state list. RAISE IT when either changes: every stage
     * library then misses in the driver's cache, and without a new marker name the old marker would suppress the preparation.
     * Version 1 keeps the marker name of sessions 10-13 (no "_k" part), so a PC prepared before today is not prepared again.
     * (29/12) 2: the driver's keys are the same, the PACK is made anew: up to 0.2.92 it held every program unpacked (2.3 GB) and stayed as
     * it was beside what a new list adds. The next SSBU_PREPARE_ONLY removes it first (cache_wipe_stale), then writes the small one. */
#define VK_KEYS_VERSION 2
    char kv[16] = "";
    if (VK_KEYS_VERSION > 1) snprintf(kv, sizeof kv, "_k%d", VK_KEYS_VERSION);
    snprintf(g_prep_marker, sizeof g_prep_marker, "%s/prepared_v%u%s_s%d_%s_%04x_%04x_%08x.txt", vkc_dir(), MX_VK_VERSION, kv, RS_ON ? 1 : 0, D.has_gpl && gpl_sep() ? "lib" : D.has_vids ? "nolib" : "novi" /* a pass without libraries (SSBU_VK_PREP=1, run s10n0) must not make a later run with libraries skip theirs */, (unsigned)V.props.vendorID, (unsigned)V.props.deviceID, (unsigned)V.props.driverVersion);
    if (vks_nush_on()) {                           /* (all shaders) the material shader files and the list are part of what the marker says is done */
        size_t ml = strlen(g_prep_marker) - 4;
        if (g_seed_on) snprintf(g_prep_marker + ml, sizeof g_prep_marker - ml, "_m_l%08x.txt", g_seed_id); else snprintf(g_prep_marker + ml, sizeof g_prep_marker - ml, "_m.txt");
    }
    xprog_load();
    if (g_xprog) { size_t ml = strlen(g_prep_marker) - 4; snprintf(g_prep_marker + ml, sizeof g_prep_marker - ml, "_x%08x.txt", g_xprog_id); }
    if (on && g_m4_on) store_check();              /* before the marker: a store that is not whole takes the marker with it */
    if (on && GetFileAttributesA(g_prep_marker) != INVALID_FILE_ATTRIBUTES && !(e && atoi(e) == 2)) {
        /* 2026-10-16, the owner's order ("all of them during the white screen at the start, with a small loading screen"):
         * graphics.ini shader_load = start (default; SSBU_VK_LOAD_AT_START=0/1 wins, SSBU_VK_PREP_KEEP=<n> too): EVERY
         * container is made into memory from the records of the earlier run (stage + library kept, the libraries are
         * pipeline-cache hits), all of them marked announced, so a pool laid at a loading screen queues nothing; the game's
         * first present waits for the end behind the "LOADING SHADERS" screen (prep_first_hold). */
        const char *la = getenv("SSBU_VK_LOAD_AT_START");
        g_prep_loadall = la ? atoi(la) != 0 : gfx_options()->shader_load == 0;
        if (g_prep_loadall && !getenv("SSBU_VK_PREP_KEEP")) g_prep_keep = 1024; else g_prep_loadall = 0;
        printf("nvn_vk_prep: every container of the game's data was prepared for this GPU and driver by an earlier run (%s): %s (SSBU_VK_PREP=2 does everything again)\n", g_prep_marker,
               g_prep_loadall ? "shader_load = start: ALL of them are made into memory now, from their records, before the game's first frame" : g_prep_keep > 0 ? "only the container(s) kept in memory (SSBU_VK_PREP_KEEP) are made again, from their records" : "shader_load = loading: each is made at its loading screen");
        g_prep_marked = 1;
        if (g_prep_loadall) vkp_prefetch();
        /* session 11: the thread still runs: it makes the INDEX (hashing, under a second), so that a container is announced
         * whole at its loading screen on every start; it queues nothing (before: no thread, so no index, on a marked start) */
    }
    if (!on || !g_m4_on) printf("nvn_vk_prep: the preparation of every container is off (%s)\n", e ? "SSBU_VK_PREP=0" : !D.has_gpl ? "whole pipelines and SSBU_VK_PREP_WHOLE=0" : "no stage libraries: SSBU_VK_GPL is not 2 or the driver lacks VK_EXT_graphics_pipeline_library");
    else if (!D.has_gpl) printf("nvn_vk_prep: whole pipelines (no pipeline libraries): the preparation translates every stage of the game's data into the cache (records + SPIR-V, no modules)%s; SSBU_VK_PREP_WHOLE=0 turns it off\n", g_seed_on ? ", then makes the shipped list's pipelines" : "");
    if (g_prep_only && (g_prep_marked || !on || !g_m4_on)) {      /* nothing to prepare: said at once, at the device's creation (the first present is about 30 s later) */
        printf("##prep {\"state\":\"%s\"}\n", g_prep_marked && on && g_m4_on ? "already" : "unsupported");
        { void log_drain(void); log_drain(); }
        TerminateProcess(GetCurrentProcess(), g_prep_marked && on && g_m4_on ? 0 : 3);
    }
#ifdef __APPLE__
    if (!on || !g_m4_on || g_prep_marked) sw_last();
#endif
    if (!on || !g_m4_on) return;
    if (!g_prep_marked) g_pb_newprep = 1;           /* nvn_vk_pbin.inc: the file of the driver's binaries is tidied at its end */
    g_prep_thread = compile_thread(prep_main, NULL);
    CloseHandle(CreateThread(NULL, 0, making_watch, NULL, 0, NULL));
    if (g_prep_only && !g_prep_marked) CloseHandle(CreateThread(NULL, 0, prep_only_progress, NULL, 0, NULL));
}
/* SSBU Arena, SSBU_PREPARE_ONLY (the launcher's preparation): when no marker of THIS shader version (MX_VK_VERSION and
 * VK_KEYS_VERSION, any device) is in the cache, everything is prepared again anyway, and what older versions left is only
 * weight: their pipeline cache (1.7 GB on the owner's PC after two versions), pipes.bin (pipelines of the old keys, made
 * again at every start: a start with "LOADING SHADERS" took 9 min instead of 1) and the stage records. They are removed
 * before the pipeline cache is opened. A preparation of the current version (a new exe or driver) keeps everything. */
static int wipe_glob(const char *pattern) {
    char pat[300], path[400]; WIN32_FIND_DATAA fd; int n = 0;
    snprintf(pat, sizeof pat, "%s/%s", vkc_dir(), pattern);
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    const char *slash = strrchr(pattern, '/');
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        snprintf(path, sizeof path, "%s/%.*s%s", vkc_dir(), slash ? (int)(slash - pattern + 1) : 0, pattern, fd.cFileName);
        if (DeleteFileA(path)) n++;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return n;
}
static void cache_wipe_stale(void) {
    char pat[64]; WIN32_FIND_DATAA fd;
    char kv[16] = "";
    if (VK_KEYS_VERSION > 1) snprintf(kv, sizeof kv, "_k%d", VK_KEYS_VERSION);
    snprintf(pat, sizeof pat, "prepared_v%u%s_s*", MX_VK_VERSION, kv);
    char full[300]; snprintf(full, sizeof full, "%s/%s", vkc_dir(), pat);
    HANDLE h = FindFirstFileA(full, &fd);
    if (h != INVALID_HANDLE_VALUE) { FindClose(h); return; }          /* this version was prepared here before: keep it all */
    /* (0.2.8) a preparation of this version stopped before its marker: what it made is of this version and is kept, the next
     * one goes on from it (it was all removed: every stop started the preparation again from nothing) */
    char started[300]; snprintf(started, sizeof started, "%s/started_v%u%s.txt", vkc_dir(), MX_VK_VERSION, kv);
    if (GetFileAttributesA(started) != INVALID_FILE_ATTRIBUTES) {
        printf("nvn_vk_prep: a preparation of shader version %u%s was stopped here before: its records are kept, it goes on from them\n", MX_VK_VERSION, kv);
        fflush(stdout);
        return;
    }
    int a = wipe_glob("pipelines_*.bin"), b = wipe_glob("pipes.bin") + wipe_glob("pipes_novi.bin"), c = wipe_glob("prepared_*.txt") + wipe_glob("started_*.txt"),
        d = wipe_glob("stage/*") + wipe_glob("shaders_*.pack"), e = wipe_glob("spv/*");
    printf("nvn_vk_prep: no marker of shader version %u%s here: older records removed before the preparation (%d pipeline caches, %d pipeline lists, %d markers, %d stage records, %d SPIR-V files)\n",
           MX_VK_VERSION, kv, a, b, c, d, e);
    fflush(stdout);
    CreateDirectoryA("../cache", NULL); CreateDirectoryA(vkc_dir(), NULL);      /* the very first one: without the folder there was no mark, and a stop began again from nothing */
    FILE *sf = fopen(started, "w");
    if (sf) { fputs("a preparation of this shader version began here: the records beside it are of this version\n", sf); fclose(sf); }
}
/* `ssbu_vk1.exe --prepare-shaders [folder]` (boot.c): no game, no window, no Vulkan device. Every *.bnsh file of the folder
 * (tools_vk/bnsh_extract.py writes them from data.arc) is walked as the scan above walks a container in the game's memory
 * (file offsets instead of pointers) and its stages are translated on the workers: ..\cache\vk\stage and \spv are then
 * what a run finds when the game loads the container. Pipelines are NOT made here: they need the GPU and the pass a pair
 * is drawn in, which only a run knows (pipes.bin). */
int nvn_vk_prepare_shaders(const char *dir) {
    char pat[300], path[400];
    WIN32_FIND_DATAA fd;
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    LONG64 t0 = tk(), last = t0;
    int files = 0, bad = 0;
    long long vars = 0, jobs = 0;
    if (!dir) dir = "../cache/vk_containers";
    g_offline = 1; g_game_tables = 0; g_cpredict = 0;
    vk_f16_decide(0);
    InitializeCriticalSection(&g_sh_lock); InitializeCriticalSection(&g_gpl_lock);
    InitializeConditionVariable(&g_sh_cv); InitializeConditionVariable(&g_jq_cv);
    CreateDirectoryA("../cache", NULL); CreateDirectoryA(vkc_dir(), NULL); CreateDirectoryA(vkc_file("spv"), NULL); CreateDirectoryA(vkc_file("stage"), NULL); vkp_open();
    {   char why[768]; HMODULE m = vk_glslang_load(why, sizeof why);
        g_glsl_to_spirv = m ? (void *)GetProcAddress(m, "ssbu_glsl_to_spirv") : NULL; g_spirv_free = m ? (void *)GetProcAddress(m, "ssbu_spirv_free") : NULL;
        if (!g_glsl_to_spirv || !g_spirv_free) { printf("prepare-shaders: %s\n", why); return 2; }
    }
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    g_pw_nthread = (int)si.dwNumberOfProcessors > 16 ? 16 : (int)si.dwNumberOfProcessors;
    g_pw_gate = CreateEventA(NULL, TRUE, FALSE, NULL);
    g_pw_left = g_pw_nthread;
    for (int i = 0; i < g_pw_nthread; i++) g_pw_thread[i] = CreateThread(NULL, 0, pw_main, NULL, 0, NULL);
    snprintf(pat, sizeof pat, "%s/*.bnsh", dir);
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) { printf("prepare-shaders: no *.bnsh file in %s (run: python tools_vk/bnsh_extract.py)\n", dir); return 2; }
    do {
        snprintf(path, sizeof path, "%s/%s", dir, fd.cFileName);
        FILE *fp = fopen(path, "rb");
        if (!fp) continue;
        fseek(fp, 0, SEEK_END); long n = ftell(fp); fseek(fp, 0, SEEK_SET);
        uint8_t *buf = n >= 0x60 ? _aligned_malloc((size_t)n + 64, 4096) : NULL;
        if (buf && fread(buf, 1, (size_t)n, fp) == (size_t)n && g32((uint64_t)(uintptr_t)buf) == 0x48534E42u) {
            int nj = 0, nv = cont_walk((uint64_t)(uintptr_t)buf, (uint64_t)n, 0, &nj, 0);
            if (nv < 0) { bad++; printf("prepare-shaders: %s: not understood (no grsc block, or its variation array lies outside the file)\n", fd.cFileName); }
            else { vars += nv; jobs += nj; }
            files++;
        }
        if (buf) _aligned_free(buf);                /* the jobs hold their own copy of the code */
        fclose(fp);
        if (tk() - last > 2 * fq.QuadPart) { last = tk(); printf("prepare-shaders: %d containers read, %lld variations, %lld of %lld translated (%.0f s)\n", files, vars, (long long)g_bq_done, (long long)g_bq_queued, (double)(last - t0) / (double)fq.QuadPart); }
        EnterCriticalSection(&g_sh_lock);          /* not more than 4,000 copies of code waiting */
        while (g_bq_queued - g_bq_done > 4000) SleepConditionVariableCS(&g_sh_cv, &g_sh_lock, 200);
        LeaveCriticalSection(&g_sh_lock);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    EnterCriticalSection(&g_sh_lock);
    while (g_bq_done < g_bq_queued) {
        SleepConditionVariableCS(&g_sh_cv, &g_sh_lock, 500);
        if (tk() - last > 2 * fq.QuadPart) { last = tk(); printf("prepare-shaders: %d containers read, %lld variations, %lld of %lld translated (%.0f s)\n", files, vars, (long long)g_bq_done, (long long)g_bq_queued, (double)(last - t0) / (double)fq.QuadPart); }
    }
    g_m4_quit = 1;
    WakeAllConditionVariable(&g_jq_cv);
    LeaveCriticalSection(&g_sh_lock);
    WaitForMultipleObjects((DWORD)g_pw_nthread, g_pw_thread, TRUE, 60000);
    long long made = 0, failed = 0;
    for (int i = 0; i < 4096; i++) for (VStage *v = g_vstage[i]; v; v = v->next) { if (v->ok) made++; else failed++; }
    printf("prepare-shaders: done in %.0f s on %d threads: %d containers (%d not understood), %lld variations, %lld handed to the workers, %lld distinct stage variants ready in ../cache/vk (%lld could not be translated)\n",
           (double)(tk() - t0) / (double)fq.QuadPart, g_pw_nthread, files, bad, vars, jobs, made, failed);
    return bad || failed ? 1 : 0;
}
