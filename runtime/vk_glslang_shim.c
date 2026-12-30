/* ssbu_glslang.dll - GLSL (Vulkan dialect) -> SPIR-V through the glslang library, behind a C function.
 *
 * Why a DLL: the glslang 16.6.0 release libraries (reference\upstream\glslang-16.6.0\lib) are MSVC C++ objects built
 * against the DLL C runtime (/MD); the game exe is C, linked by clang. The DLL keeps glslang and its runtime on its own
 * side; the exe loads it with LoadLibrary (plan\phases\V1_vulkan.md, section 4). Build: build_glslang.bat (MSVC).
 *
 * stage: 0 vertex, 1 fragment, 5 compute (the MX_* numbers of mx_translate.h).
 * Returns 1 and a malloc'ed word array (free it with ssbu_spirv_free), or 0 with the compiler's messages in log.
 * Thread-safe: glslang's process initialisation is done once, shaders and programs are per call. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>                                     /* Linux build: ssbu_glslang.so against the system's glslang */
#define __declspec(x) __attribute__((visibility("default")))
#endif
#include <glslang/Include/glslang_c_interface.h>
#include <glslang/Public/resource_limits_c.h>
#include "spirv_simplify.h"

#ifdef _WIN32
static INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK init_once(PINIT_ONCE once, PVOID arg, PVOID *ctx) { (void)once; (void)arg; (void)ctx; return glslang_initialize_process() != 0; }
#else
static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static int g_init_ok;
static void init_once_posix(void) { g_init_ok = glslang_initialize_process() != 0; }
#define InitOnceExecuteOnce(o, f, a, c) (pthread_once((o), init_once_posix), g_init_ok)
#endif

#ifdef __APPLE__
/* macOS: the translated shaders keep every register of the console in a variable that each line reads and writes again.
 * Windows' and Linux' drivers clean that up themselves; MoltenVK writes it all out as Metal text (600 KB a shader), which
 * Metal then has to read. The optimiser's passes that only follow values through variables and drop what is never used:
 * none of them touches arithmetic. Called for the stages a pipeline is made of (nvn_vk_m4.c, stage_mod), not for all. */
#include <spirv-tools/libspirv.h>
static void spv_quiet(spv_message_level_t l, const char *f, const spv_position_t *p, const char *m) { (void)l; (void)f; (void)p; (void)m; }      /* it needs one, or it throws */
__declspec(dllexport) void ssbu_spirv_slim(uint32_t *words, size_t *count) {      /* in place; as it was when a pass fails */
    static const char *const pass[] = {"--inline-entry-points-exhaustive", "--eliminate-dead-functions", "--eliminate-local-single-block", "--eliminate-local-single-store",
                                       "--ssa-rewrite", "--eliminate-dead-branches", "--merge-blocks", "--eliminate-dead-code-aggressive"};
    spv_optimizer_t *o = spvOptimizerCreate(SPV_ENV_VULKAN_1_3);
    spv_optimizer_options op = spvOptimizerOptionsCreate();
    spv_binary b = NULL;
    int ok = o && op;
    if (o) spvOptimizerSetMessageConsumer(o, spv_quiet);
    for (size_t i = 0; ok && i < sizeof pass / sizeof *pass; i++) ok = spvOptimizerRegisterPassFromFlag(o, pass[i]);
    if (ok) spvOptimizerOptionsSetRunValidator(op, false);
    if (ok && spvOptimizerRun(o, words, *count, &b, op) == SPV_SUCCESS && b && b->wordCount > 5 && b->wordCount < *count) {
        memcpy(words, b->code, b->wordCount * 4); *count = b->wordCount;
    }
    if (b) spvBinaryDestroy(b);
    if (op) spvOptimizerOptionsDestroy(op);
    if (o) spvOptimizerDestroy(o);
}
#endif
__declspec(dllexport) void ssbu_spirv_free(uint32_t *words) { free(words); }

/* The two short cuts below: macOS always, Linux and Windows unless SSBU_GLSLANG_LONG=1 (430 programs, i5-7400: 49.5 -> 26.5 ms
 * each, every SPIR-V the same byte for byte). */
static int shim_short(void) {
#ifdef __APPLE__
    return 1;
#else
    static volatile int v = -1;
    if (v < 0) { const char *e = getenv("SSBU_GLSLANG_LONG"); v = !(e && *e == '1'); }
    return v;
#endif
}
/* The SPIR-V made smaller (spirv_simplify.h). Linux: on, SSBU_SPV_SIMPLE=0 off; elsewhere only with SSBU_SPV_SIMPLE=1 (AMD's Windows driver takes 2.2
 * times as long with it: 4,821 pipelines in 242 s instead of 108, RX 6800 XT). */
static int shim_simple(void) {
    static volatile int v = -1;
    if (v < 0) {
        const char *e = getenv("SSBU_SPV_SIMPLE");
#ifdef __linux__
        v = !(e && *e == '0');
#else
        v = e && *e == '1';
#endif
    }
    return v;
}
__declspec(dllexport) int ssbu_glsl_to_spirv(int stage, const char *src, uint32_t **words, size_t *count, char *log, size_t log_size) {
    glslang_input_t in;
    int ok = 0;
    if (log && log_size) log[0] = 0;
    *words = NULL; *count = 0;
    if (!InitOnceExecuteOnce(&g_once, init_once, NULL, NULL)) { if (log) snprintf(log, log_size, "glslang_initialize_process failed"); return 0; }
    memset(&in, 0, sizeof in);
    in.language = GLSLANG_SOURCE_GLSL;
    in.stage = stage == 0 ? GLSLANG_STAGE_VERTEX : stage == 1 ? GLSLANG_STAGE_FRAGMENT : stage == 5 ? GLSLANG_STAGE_COMPUTE : GLSLANG_STAGE_COUNT;
    if (in.stage == GLSLANG_STAGE_COUNT) { if (log) snprintf(log, log_size, "stage %d is not vertex (0), fragment (1) or compute (5)", stage); return 0; }
    in.client = GLSLANG_CLIENT_VULKAN;
    in.client_version = GLSLANG_TARGET_VULKAN_1_3;
    in.target_language = GLSLANG_TARGET_SPV;
    in.target_language_version = GLSLANG_TARGET_SPV_1_6;
    in.code = src;
    in.default_version = 460;
    in.default_profile = GLSLANG_NO_PROFILE;
    in.messages = GLSLANG_MSG_DEFAULT_BIT | GLSLANG_MSG_SPV_RULES_BIT | GLSLANG_MSG_VULKAN_RULES_BIT;
    in.resource = glslang_default_resource();
    glslang_shader_t *sh = glslang_shader_create(&in);
    glslang_program_t *pr = NULL;
    if (!sh) { if (log) snprintf(log, log_size, "glslang_shader_create failed"); return 0; }
    /* the parser preprocesses too: once is enough (a quarter of the time); the same SPIR-V, byte for byte */
    if (shim_short()) glslang_shader_set_preprocessed_code(sh, src);
    if ((!shim_short() && !glslang_shader_preprocess(sh, &in)) || !glslang_shader_parse(sh, &in)) {
        if (log) snprintf(log, log_size, "%s%s", glslang_shader_get_info_log(sh), glslang_shader_get_info_debug_log(sh));
        goto done;
    }
    pr = glslang_program_create();
    glslang_program_add_shader(pr, sh);
    if (!glslang_program_link(pr, in.messages)) {
        if (log) snprintf(log, log_size, "%s%s", glslang_program_get_info_log(pr), glslang_program_get_info_debug_log(pr));
        goto done;
    }
    if (shim_short()) {   /* as glslang_program_SPIRV_generate, without the validator, which changes nothing and only writes messages */
        glslang_spv_options_t opt;
        memset(&opt, 0, sizeof opt);
        opt.disable_optimizer = true;
        glslang_program_SPIRV_generate_with_options(pr, in.stage, &opt);
    } else glslang_program_SPIRV_generate(pr, in.stage);
    {
        size_t n = glslang_program_SPIRV_get_size(pr);
        const char *msg = glslang_program_SPIRV_get_messages(pr);
        if (msg && msg[0] && log) snprintf(log, log_size, "%s", msg);
        if (n) {
            *words = malloc(n * sizeof(uint32_t));
            if (*words) { glslang_program_SPIRV_get(pr, *words); *count = n; ok = 1; }
            if (ok && shim_simple()) {     /* registers made values: the driver has less than half to read. One it does not know stays as it is */
                uint32_t *w; size_t k;
                if (spirv_simplify(*words, n, &w, &k)) { free(*words); *words = w; *count = k; }
            }
        }
    }
done:
    if (pr) glslang_program_delete(pr);
    glslang_shader_delete(sh);
    return ok;
}
