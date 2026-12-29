/* (perf-1201) SSBU_VK_PBIN: whole pipelines kept as the DRIVER'S OWN BINARIES (VK_KHR_pipeline_binary), in a file of ours.
 * Included by nvn_vk_m4.c (one build unit with nvn_vk_draw.c), after vkc_file.
 *
 * Why: on AMD's Windows driver (RX 6800 XT, 32.0.21045.26001) the pipeline cache gives almost nothing back: the file stays at
 * 1830 KB however many pipelines were added (vkGetPipelineCacheData), and a warm start makes every pipeline again at full
 * cost. Measured on the 6800 XT before this (runs amd79\runs\v1..v4, a6, q*): the ~800 pipelines of earlier runs (pipes.bin)
 * held the first batch 41-75 s at EVERY start, and the 4821 pipelines of the shipped list, made in the background of a
 * prepared start (below normal priority, paused near a fight), were only 1200-2200 done after a 10-minute session: the rest
 * were made at their first draw, which shader_wait = auto leaves out in a fight (2283 draws in 293 frames of a warm start).
 * The driver lists VK_KHR_pipeline_binary with pipelineBinaryPrefersInternalCache = false: the application is meant to keep
 * the binaries itself. With them a pipeline is made from its binary instead of compiled again.
 *
 * How: the key of a pipeline is the DRIVER'S key of its full create info (vkGetPipelineKeyKHR: the driver hashes what the
 * compiled code depends on, shader code included), so a binary is never used for another pipeline. Each pipeline compiled
 * here (a miss) is created with VK_PIPELINE_CREATE_2_CAPTURE_DATA_BIT_KHR (no VkPipelineCache: the extension forbids one
 * with it), its binaries are read back (vkCreatePipelineBinariesKHR from the pipeline + vkGetPipelineBinaryDataKHR) and
 * appended to <cache>/pbin_<vendor>_<device>_<driver>.bin; the captured data is released at once. A later start maps the
 * file read-only, indexes its records by key and makes a listed pipeline from its binaries (VkPipelineBinaryInfoKHR). The
 * file starts with the driver's global key (vkGetPipelineKeyKHR without a create info): another driver build -> the file
 * is started again. A record is checked (its own checksum) before its first use; a bad or cut record ends the index there
 * (the file is cut back to the last good record). Any failure of the binary path falls back to the normal creation.
 * Only whole graphics pipelines and compute pipelines (no libraries: they are not used where this is on).
 *
 * SSBU_VK_PBIN: 2 = default: AMD GPUs (vendor 0x1002) only; 1 = any GPU whose driver has the extension; 0 = off (as before:
 * the extension is not even enabled). NVIDIA is unchanged by construction (2 never turns it on there).
 * SSBU_VK_PBIN_MB: the file's size limit (default 1536 MB): over it no more records are added (the index still works).
 *
 * (29/12) The file only grew: the driver's key changes with the shaders, with what we give the driver, even with the program's file
 * name, and the records of the keys before stayed for ever. Full (81,618 records, 15,057 of them of use) it kept nothing new, without a
 * word until the exit, and every start compiled the same pipelines again (70 s). Now a NEW PREPARATION ends by keeping only the records
 * it used or made (pbin_tidy): what is of an earlier version goes, what is still good is not compiled again. While it runs the limit is
 * twice as high, so an old full file never stops it. A record that is not kept is said in the log at once.
 * SSBU_VK_PBIN_TIDY=0: the file is left as it is, as before. */
static int g_pbin_on;                              /* the binary path is in use (device has it, file open) */
static int g_pbin_ok;                              /* vkd_init: the device has the extension and its entry points (pbin_open turns g_pbin_on on) */
static PFN_vkGetPipelineKeyKHR pfn_vkGetPipelineKeyKHR;
static PFN_vkCreatePipelineBinariesKHR pfn_vkCreatePipelineBinariesKHR;
static PFN_vkGetPipelineBinaryDataKHR pfn_vkGetPipelineBinaryDataKHR;
static PFN_vkDestroyPipelineBinaryKHR pfn_vkDestroyPipelineBinaryKHR;
static PFN_vkReleaseCapturedPipelineDataKHR pfn_vkReleaseCapturedPipelineDataKHR;
static int pbin_mode(void) { static int m = -1; if (m < 0) { const char *e = getenv("SSBU_VK_PBIN"); m = e && e[0] ? atoi(e) : 2; if (m < 0 || m > 2) m = 2; } return m; }
/* vkd_device_info: enable the extension (and VK_KHR_maintenance5, which it needs on a Vulkan 1.3 device)? */
static int pbin_wanted(uint32_t vendor) { int m = pbin_mode(); return m == 1 || (m == 2 && vendor == 0x1002); }

#define PBIN_MAGIC  0x31304250u                    /* "PB01": a record */
#define PBIN_FMAGIC "SSBUPBN1"
#define PBIN_MAXB 8                                /* binaries per pipeline kept (AMD: 1) */
typedef struct { char magic[8]; uint32_t gkey_size, ver; uint8_t gkey[32]; } PbFileHdr;
typedef struct { uint32_t magic, nbin; uint32_t key_size, kind; uint8_t key[32]; uint64_t total, sum; } PbRecHdr;      /* total: bytes after this header */
typedef struct { uint32_t key_size, pad; uint8_t key[32]; uint64_t size; } PbBinHdr;
typedef struct { uint64_t h; uint64_t off; volatile LONG checked, used; } PbSlot;   /* checked: 0 not yet, 1 good, 2 bad; used: a pipeline of this run was made from it */
static SRWLOCK g_pb_rw = SRWLOCK_INIT;            /* shared: a record of the view is being read; exclusive: pbin_tidy */
static volatile LONG g_pb_newprep;                 /* a new preparation runs (prep_start) */
static HANDLE g_pb_file = INVALID_HANDLE_VALUE, g_pb_map;
static const uint8_t *g_pb_view;
static uint64_t g_pb_view_size, g_pb_end, g_pb_limit;
static PbSlot *g_pb_slot; static uint32_t g_pb_mask;
static CRITICAL_SECTION g_pb_lock;
static LONG64 g_pb_hits, g_pb_miss, g_pb_added, g_pb_add_bytes, g_pb_fail, g_pb_nokey, g_pb_full, g_pb_werr, g_pb_records;
static LONG64 g_pb_hit_tk, g_pb_miss_tk, g_pb_key_tk, g_pb_cap_tk;
static char g_pb_path[VKC_PATH];

static uint64_t pb_fnv(const void *p, size_t n) { return fnv(0xcbf29ce484222325ULL, p, n); }
static uint64_t pb_keyh(const uint8_t *key, uint32_t n) { return pb_fnv(key, n) | 1; }
static void pb_index_add(uint64_t h, uint64_t off) {
    for (uint32_t i = (uint32_t)(h >> 7) & g_pb_mask;; i = (i + 1) & g_pb_mask) if (!g_pb_slot[i].h) { g_pb_slot[i].h = h; g_pb_slot[i].off = off; return; } else if (g_pb_slot[i].h == h) { g_pb_slot[i].off = off; return; }      /* the later record of a key wins (a binary refused once is kept again after it) */
}
/* the record of this key in the mapped part of the file (checked once), or NULL */
static const PbRecHdr *pb_find(const VkPipelineBinaryKeyKHR *k, PbSlot **slot) {
    if (!g_pb_slot) return NULL;
    uint64_t h = pb_keyh(k->key, k->keySize);
    for (uint32_t i = (uint32_t)(h >> 7) & g_pb_mask; g_pb_slot[i].h; i = (i + 1) & g_pb_mask) {
        if (g_pb_slot[i].h != h) continue;
        const PbRecHdr *r = (const PbRecHdr *)(g_pb_view + g_pb_slot[i].off);
        if (r->key_size != k->keySize || memcmp(r->key, k->key, k->keySize)) continue;
        LONG c = g_pb_slot[i].checked;
        if (!c) { c = pb_fnv(r + 1, (size_t)r->total) == r->sum ? 1 : 2; InterlockedExchange(&g_pb_slot[i].checked, c); }
        *slot = &g_pb_slot[i];
        return c == 1 ? r : NULL;
    }
    return NULL;
}
static void pb_close_view(void) {
    if (g_pb_view) UnmapViewOfFile(g_pb_view);
    if (g_pb_map) CloseHandle(g_pb_map);
    g_pb_view = NULL; g_pb_map = NULL; g_pb_view_size = 0;
}
static int pb_map(uint64_t size) {
    if (!size) return 1;
    g_pb_map = CreateFileMappingA(g_pb_file, NULL, PAGE_READONLY, (DWORD)(size >> 32), (DWORD)size, NULL);
    if (!g_pb_map) return 0;
    g_pb_view = MapViewOfFile(g_pb_map, FILE_MAP_READ, 0, 0, (SIZE_T)size);
    if (!g_pb_view) { CloseHandle(g_pb_map); g_pb_map = NULL; return 0; }
    g_pb_view_size = size;
    return 1;
}
/* prewarm_start, after the device: open / check / index the file */
static void pbin_open(void) {
    if (!g_pbin_ok) return;
    LONG64 t0 = tk();
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    InitializeCriticalSection(&g_pb_lock);
    {   const char *e = getenv("SSBU_VK_PBIN_MB"); long long mb = e && e[0] ? atoll(e) : 1536; if (mb < 16) mb = 16; g_pb_limit = (uint64_t)mb << 20; }
    VkPipelineBinaryKeyKHR gk = {VK_STRUCTURE_TYPE_PIPELINE_BINARY_KEY_KHR};
    if (pfn_vkGetPipelineKeyKHR(V.device, NULL, &gk) != VK_SUCCESS || !gk.keySize || gk.keySize > 32) { g_pbin_on = 0; printf("nvn_vk_pbin: OFF: the driver gave no global pipeline key\n"); return; }
    snprintf(g_pb_path, sizeof g_pb_path, "%s/pbin_%04x_%04x_%08x.bin", vkc_dir(), (unsigned)V.props.vendorID, (unsigned)V.props.deviceID, (unsigned)V.props.driverVersion);
    g_pb_file = CreateFileA(g_pb_path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (g_pb_file == INVALID_HANDLE_VALUE) { printf("nvn_vk_pbin: OFF: %s cannot be opened (error %lu; another copy of the game running?)\n", g_pb_path, GetLastError()); return; }
    {   /* the files of this GPU's earlier driver builds are of no use any more (their global key differs): removed */
        char pat[VKC_PATH], old[VKC_PATH], mine[64]; WIN32_FIND_DATAA fd;
        snprintf(pat, sizeof pat, "%s/pbin_%04x_%04x_*.bin", vkc_dir(), (unsigned)V.props.vendorID, (unsigned)V.props.deviceID);
        snprintf(mine, sizeof mine, "pbin_%04x_%04x_%08x.bin", (unsigned)V.props.vendorID, (unsigned)V.props.deviceID, (unsigned)V.props.driverVersion);
        HANDLE fh = FindFirstFileA(pat, &fd);
        if (fh != INVALID_HANDLE_VALUE) {
            do if (_stricmp(fd.cFileName, mine)) { snprintf(old, sizeof old, "%s/%s", vkc_dir(), fd.cFileName); if (DeleteFileA(old)) printf("nvn_vk_pbin: %s (an earlier driver's binaries) removed\n", fd.cFileName); }
            while (FindNextFileA(fh, &fd));
            FindClose(fh);
        }
    }
    LARGE_INTEGER sz; GetFileSizeEx(g_pb_file, &sz);
    uint64_t size = (uint64_t)sz.QuadPart, good = 0;
    const char *why = "a new file";
    int nrec = 0;
    if (size >= sizeof(PbFileHdr) && pb_map(size)) {
        const PbFileHdr *fh = (const PbFileHdr *)g_pb_view;
        if (memcmp(fh->magic, PBIN_FMAGIC, 8) || fh->ver != 1) why = "not a file of this format: started again";
        else if (fh->gkey_size != gk.keySize || memcmp(fh->gkey, gk.key, gk.keySize)) why = "another driver build (global key): started again";
        else {
            why = NULL; good = sizeof(PbFileHdr);
            for (uint64_t off = good; off + sizeof(PbRecHdr) <= size;) {
                const PbRecHdr *r = (const PbRecHdr *)(g_pb_view + off);
                if (r->magic != PBIN_MAGIC || !r->nbin || r->nbin > PBIN_MAXB || !r->key_size || r->key_size > 32 || r->total > size - off - sizeof(PbRecHdr)) break;
                off += sizeof(PbRecHdr) + r->total; good = off; nrec++;
            }
        }
    }
    if (why) good = 0;
    if (good != size || !good) {                  /* a new (empty) / wrong file, or a cut record at its end */
        pb_close_view();
        LARGE_INTEGER p; p.QuadPart = (LONGLONG)good;
        SetFilePointerEx(g_pb_file, p, NULL, FILE_BEGIN); SetEndOfFile(g_pb_file);
        if (!good) {
            PbFileHdr fh; memset(&fh, 0, sizeof fh); memcpy(fh.magic, PBIN_FMAGIC, 8); fh.ver = 1; fh.gkey_size = gk.keySize; memcpy(fh.gkey, gk.key, gk.keySize);
            DWORD w; WriteFile(g_pb_file, &fh, sizeof fh, &w, NULL); good = sizeof fh;
        }
        if (nrec && !pb_map(good)) nrec = 0;
        if (!why && size != good) why = "a cut record at its end removed";
    }
    g_pb_end = good;
    if (nrec) {
        uint32_t cap = 1024; while (cap < (uint32_t)nrec * 2u) cap <<= 1;
        g_pb_slot = calloc(cap, sizeof *g_pb_slot); g_pb_mask = cap - 1;
        if (g_pb_slot) for (uint64_t off = sizeof(PbFileHdr); off < g_pb_view_size;) {
            const PbRecHdr *r = (const PbRecHdr *)(g_pb_view + off);
            pb_index_add(pb_keyh(r->key, r->key_size), off);
            off += sizeof(PbRecHdr) + r->total;
        }
    }
    g_pb_records = nrec;
    g_pbin_on = 1;                                 /* from here on pw_graphics / pw_compute go through pbin_create */
    printf("nvn_vk_pbin: ON (SSBU_VK_PBIN=%d%s): pipelines are made from the driver's binaries kept in %s: %d pipelines, %.1f MB%s%s; indexed in %.0f ms (SSBU_VK_PBIN=0 turns it off)\n",
           pbin_mode(), pbin_mode() == 2 ? ": AMD only" : "", g_pb_path, nrec, (double)good / 1048576.0, why ? "; " : "", why ? why : "", (double)(tk() - t0) * 1000.0 / (double)fq.QuadPart);
    fflush(stdout);
}
static void pb_append(uint32_t kind, const VkPipelineBinaryKeyKHR *pk, uint32_t n, const VkPipelineBinaryKeyKHR *bk, void *const *data, const size_t *size) {
    size_t total = (size_t)n * sizeof(PbBinHdr);
    for (uint32_t i = 0; i < n; i++) total += size[i];
    uint8_t *buf = malloc(sizeof(PbRecHdr) + total);
    if (!buf) return;
    PbRecHdr *r = (PbRecHdr *)buf; memset(r, 0, sizeof *r);
    r->magic = PBIN_MAGIC; r->nbin = n; r->kind = kind; r->key_size = pk->keySize; memcpy(r->key, pk->key, pk->keySize); r->total = total;
    uint8_t *d = buf + sizeof *r;
    for (uint32_t i = 0; i < n; i++) { PbBinHdr *b = (PbBinHdr *)d; memset(b, 0, sizeof *b); b->key_size = bk[i].keySize; memcpy(b->key, bk[i].key, bk[i].keySize); b->size = size[i]; d += sizeof *b; }
    for (uint32_t i = 0; i < n; i++) { memcpy(d, data[i], size[i]); d += size[i]; }
    r->sum = pb_fnv(r + 1, total);
    EnterCriticalSection(&g_pb_lock);
    if (g_pb_end + sizeof *r + total > (g_pb_newprep ? 2 * g_pb_limit : g_pb_limit)) {
        if (InterlockedIncrement64(&g_pb_full) == 1) {
            printf("nvn_vk_pbin: NOT KEPT: %s is full (%.0f MB, SSBU_VK_PBIN_MB): this pipeline and the next ones are compiled again at every start until a new preparation tidies the file\n", g_pb_path, (double)g_pb_end / 1048576.0);
            fflush(stdout);
        }
    } else {
        LARGE_INTEGER p; p.QuadPart = (LONGLONG)g_pb_end; DWORD w = 0;
        if (SetFilePointerEx(g_pb_file, p, NULL, FILE_BEGIN) && WriteFile(g_pb_file, buf, (DWORD)(sizeof *r + total), &w, NULL) && w == sizeof *r + total) {
            g_pb_end += w; g_pb_added++; g_pb_add_bytes += (LONG64)w;
        } else if (InterlockedIncrement64(&g_pb_werr) == 1) {
            printf("nvn_vk_pbin: NOT KEPT: %s cannot be written (error %lu, %lu of %llu bytes; is the disk full?): this pipeline is compiled again at the next start\n", g_pb_path, GetLastError(), w, (unsigned long long)(sizeof *r + total));
            fflush(stdout);
        }
    }
    LeaveCriticalSection(&g_pb_lock);
    free(buf);
}
/* the pipeline's binaries read back and kept (a pipeline made with VK_PIPELINE_CREATE_2_CAPTURE_DATA_BIT_KHR) */
static void pb_capture(uint32_t kind, VkPipeline pipe, const VkPipelineBinaryKeyKHR *pk) {
    LONG64 t0 = tk();
    VkPipelineBinaryCreateInfoKHR bci = {VK_STRUCTURE_TYPE_PIPELINE_BINARY_CREATE_INFO_KHR};
    bci.pipeline = pipe;
    VkPipelineBinaryKHR bins[PBIN_MAXB];
    VkPipelineBinaryHandlesInfoKHR hi = {VK_STRUCTURE_TYPE_PIPELINE_BINARY_HANDLES_INFO_KHR};
    int ok = 0;
    if (pfn_vkCreatePipelineBinariesKHR(V.device, &bci, NULL, &hi) == VK_SUCCESS && hi.pipelineBinaryCount && hi.pipelineBinaryCount <= PBIN_MAXB) {
        uint32_t n = hi.pipelineBinaryCount;
        hi.pPipelineBinaries = bins;
        if (pfn_vkCreatePipelineBinariesKHR(V.device, &bci, NULL, &hi) == VK_SUCCESS && hi.pipelineBinaryCount == n) {
            VkPipelineBinaryKeyKHR bk[PBIN_MAXB]; void *data[PBIN_MAXB] = {0}; size_t size[PBIN_MAXB] = {0};
            ok = 1;
            for (uint32_t i = 0; i < n && ok; i++) {
                VkPipelineBinaryDataInfoKHR di = {VK_STRUCTURE_TYPE_PIPELINE_BINARY_DATA_INFO_KHR}; di.pipelineBinary = bins[i];
                memset(&bk[i], 0, sizeof bk[i]); bk[i].sType = VK_STRUCTURE_TYPE_PIPELINE_BINARY_KEY_KHR;
                ok = pfn_vkGetPipelineBinaryDataKHR(V.device, &di, &bk[i], &size[i], NULL) == VK_SUCCESS && size[i] && bk[i].keySize && bk[i].keySize <= 32 &&
                     (data[i] = malloc(size[i])) != NULL && pfn_vkGetPipelineBinaryDataKHR(V.device, &di, &bk[i], &size[i], data[i]) == VK_SUCCESS;
            }
            if (ok) pb_append(kind, pk, n, bk, data, size);
            for (uint32_t i = 0; i < n; i++) { free(data[i]); pfn_vkDestroyPipelineBinaryKHR(V.device, bins[i], NULL); }
        }
    }
    if (!ok) InterlockedIncrement64(&g_pb_fail);
    VkReleaseCapturedPipelineDataInfoKHR rel = {VK_STRUCTURE_TYPE_RELEASE_CAPTURED_PIPELINE_DATA_INFO_KHR}; rel.pipeline = pipe;
    pfn_vkReleaseCapturedPipelineDataKHR(V.device, &rel, NULL);
    InterlockedAdd64(&g_pb_cap_tk, tk() - t0);
}
/* the binaries of a found record, made into the driver's objects (caller destroys them) */
static uint32_t pb_load(const PbRecHdr *r, VkPipelineBinaryKHR *bins) {
    VkPipelineBinaryKeyKHR bk[PBIN_MAXB]; VkPipelineBinaryDataKHR bd[PBIN_MAXB];
    const uint8_t *d = (const uint8_t *)(r + 1), *data = d + (size_t)r->nbin * sizeof(PbBinHdr);
    for (uint32_t i = 0; i < r->nbin; i++) {
        const PbBinHdr *b = (const PbBinHdr *)d + i;
        memset(&bk[i], 0, sizeof bk[i]); bk[i].sType = VK_STRUCTURE_TYPE_PIPELINE_BINARY_KEY_KHR; bk[i].keySize = b->key_size; memcpy(bk[i].key, b->key, b->key_size > 32 ? 32 : b->key_size);
        bd[i].dataSize = (size_t)b->size; bd[i].pData = (void *)data; data += b->size;
    }
    VkPipelineBinaryKeysAndDataKHR kd = {r->nbin, bk, bd};
    VkPipelineBinaryCreateInfoKHR bci = {VK_STRUCTURE_TYPE_PIPELINE_BINARY_CREATE_INFO_KHR}; bci.pKeysAndDataInfo = &kd;
    VkPipelineBinaryHandlesInfoKHR hi = {VK_STRUCTURE_TYPE_PIPELINE_BINARY_HANDLES_INFO_KHR}; hi.pipelineBinaryCount = r->nbin; hi.pPipelineBinaries = bins;
    return pfn_vkCreatePipelineBinariesKHR(V.device, &bci, NULL, &hi) == VK_SUCCESS ? r->nbin : 0;
}
static int pb_has_chain(const void *chain, VkStructureType t) { for (const VkBaseInStructure *s = chain; s; s = s->pNext) if (s->sType == t) return 1; return 0; }
/* pw_graphics / pw_compute: 1 = handled (*res = the result), 0 = make it as before. kind 0 graphics, 1 compute. */
static int pbin_create(int kind, const void *info_in, VkPipeline *out, VkResult *res) {
    const void *chain = kind ? ((const VkComputePipelineCreateInfo *)info_in)->pNext : ((const VkGraphicsPipelineCreateInfo *)info_in)->pNext;
    VkPipelineCreateFlags fl = kind ? ((const VkComputePipelineCreateInfo *)info_in)->flags : ((const VkGraphicsPipelineCreateInfo *)info_in)->flags;
    if (!kind && (!((const VkGraphicsPipelineCreateInfo *)info_in)->stageCount || (fl & VK_PIPELINE_CREATE_LIBRARY_BIT_KHR))) return 0;
    if (pb_has_chain(chain, VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR) || pb_has_chain(chain, VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO_KHR) ||
        pb_has_chain(chain, VK_STRUCTURE_TYPE_PIPELINE_BINARY_INFO_KHR)) return 0;
    LONG64 t0 = tk();
    VkPipelineCreateInfoKHR pci = {VK_STRUCTURE_TYPE_PIPELINE_CREATE_INFO_KHR}; pci.pNext = info_in;
    VkPipelineBinaryKeyKHR pk = {VK_STRUCTURE_TYPE_PIPELINE_BINARY_KEY_KHR};
    if (pfn_vkGetPipelineKeyKHR(V.device, &pci, &pk) != VK_SUCCESS || !pk.keySize || pk.keySize > 32) { InterlockedIncrement64(&g_pb_nokey); return 0; }
    LONG64 t1 = tk();
    InterlockedAdd64(&g_pb_key_tk, t1 - t0);
    VkGraphicsPipelineCreateInfo gi; VkComputePipelineCreateInfo ci;
    if (kind) ci = *(const VkComputePipelineCreateInfo *)info_in; else gi = *(const VkGraphicsPipelineCreateInfo *)info_in;
    PbSlot *slot = NULL;
    VkPipelineBinaryKHR bins[PBIN_MAXB];
    AcquireSRWLockShared(&g_pb_rw);
    const PbRecHdr *r = pb_find(&pk, &slot);
    int found = r && r->kind == (uint32_t)kind;
    uint32_t n = found ? pb_load(r, bins) : 0;
    if (n) InterlockedExchange(&slot->used, 1); else if (found) InterlockedExchange(&slot->checked, 2);
    ReleaseSRWLockShared(&g_pb_rw);
    if (found) {
        if (n) {
            VkPipelineBinaryInfoKHR bi = {VK_STRUCTURE_TYPE_PIPELINE_BINARY_INFO_KHR}; bi.pNext = chain; bi.binaryCount = n; bi.pPipelineBinaries = bins;
            VkResult rr;
            if (kind) { ci.pNext = &bi; rr = vkCreateComputePipelines(V.device, VK_NULL_HANDLE, 1, &ci, NULL, out); }
            else { gi.pNext = &bi; rr = vkCreateGraphicsPipelines(V.device, VK_NULL_HANDLE, 1, &gi, NULL, out); }
            for (uint32_t i = 0; i < n; i++) pfn_vkDestroyPipelineBinaryKHR(V.device, bins[i], NULL);
            if (rr == VK_SUCCESS) { InterlockedIncrement64(&g_pb_hits); InterlockedAdd64(&g_pb_hit_tk, tk() - t1); *res = rr; return 1; }
        }
        InterlockedIncrement64(&g_pb_fail);        /* the binary was refused: compiled as a miss below (its new record wins at the next start) */
        AcquireSRWLockShared(&g_pb_rw);
        if (g_pb_slot && n) { InterlockedExchange(&slot->checked, 2); InterlockedExchange(&slot->used, 0); }
        ReleaseSRWLockShared(&g_pb_rw);
    }
    /* a miss: compiled, captured */
    VkPipelineCreateFlags2CreateInfoKHR f2 = {VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO_KHR};
    f2.pNext = chain; f2.flags = (VkPipelineCreateFlags2KHR)fl | VK_PIPELINE_CREATE_2_CAPTURE_DATA_BIT_KHR;
    VkResult rr;
    if (kind) { ci.pNext = &f2; rr = vkCreateComputePipelines(V.device, VK_NULL_HANDLE, 1, &ci, NULL, out); }
    else { gi.pNext = &f2; rr = vkCreateGraphicsPipelines(V.device, VK_NULL_HANDLE, 1, &gi, NULL, out); }
    if (rr != VK_SUCCESS) return 0;                /* made again the usual way by the caller */
    InterlockedIncrement64(&g_pb_miss); InterlockedAdd64(&g_pb_miss_tk, tk() - t1);
    pb_capture((uint32_t)kind, *out, &pk);
    *res = rr;
    return 1;
}
/* the end of a new preparation: every pipeline of the list and of the earlier runs was asked for, so a record nobody used is of an earlier
 * version. The others move down over the gaps, in the file itself (no second file on the disk). Until it is whole again the file's
 * header is not ours: a stop in the middle starts it again (the preparation has no marker yet either). */
static int pb_io(int wr, uint64_t at, void *b, uint32_t n) {
    LARGE_INTEGER p; p.QuadPart = (LONGLONG)at; DWORD k = 0;
    return SetFilePointerEx(g_pb_file, p, NULL, FILE_BEGIN) && (wr ? WriteFile(g_pb_file, b, n, &k, NULL) : ReadFile(g_pb_file, b, n, &k, NULL)) && k == n;
}
static int pb_cut(uint64_t at) { LARGE_INTEGER p; p.QuadPart = (LONGLONG)at; return SetFilePointerEx(g_pb_file, p, NULL, FILE_BEGIN) && SetEndOfFile(g_pb_file); }
static void pbin_tidy0(void);
static volatile LONG g_pb_tidying, g_pb_stop;
static void pbin_tidy(void) {
    const char *e = getenv("SSBU_VK_PBIN_TIDY");
    if (!g_pbin_on || !g_pb_newprep || (e && e[0] == '0')) return;
    InterlockedExchange(&g_pb_tidying, 1);
    if (!InterlockedCompareExchange(&g_pb_stop, 0, 0)) pbin_tidy0();      /* (not when the program is already ending) */
    InterlockedExchange(&g_pb_tidying, 0);
}
/* the exit path and Cancel: a tidy that has begun comes to its end (seconds; cut in the middle the whole file would start again), none begins */
static void pbin_leave(void) {
    InterlockedExchange(&g_pb_stop, 1);
    for (int i = 0; i < 6000 && InterlockedCompareExchange(&g_pb_tidying, 0, 0); i++) Sleep(10);
}
static void pbin_tidy0(void) {
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    LONG64 t0 = tk();
    enum { CHUNK = 4 << 20 };
    typedef struct { uint64_t at, n; } Run;
    AcquireSRWLockExclusive(&g_pb_rw); EnterCriticalSection(&g_pb_lock);
    uint64_t first = g_pb_view_size, was = g_pb_end, out = sizeof(PbFileHdr); long long kept = 0, gone = 0;
    Run *run = malloc(((size_t)g_pb_records + 2) * sizeof *run); uint8_t *buf = malloc(CHUNK); int nr = 0;
    if (run && buf && g_pb_slot) for (uint64_t off = sizeof(PbFileHdr); off < first;) {
        const PbRecHdr *r = (const PbRecHdr *)(g_pb_view + off);
        uint64_t n = sizeof *r + r->total, h = pb_keyh(r->key, r->key_size); int keep = 0;
        for (uint32_t i = (uint32_t)(h >> 7) & g_pb_mask; g_pb_slot[i].h; i = (i + 1) & g_pb_mask) if (g_pb_slot[i].h == h) { keep = g_pb_slot[i].off == off && g_pb_slot[i].used; break; }
        if (!keep) gone++;
        else { kept++; if (nr && run[nr - 1].at + run[nr - 1].n == off) run[nr - 1].n += n; else { run[nr].at = off; run[nr++].n = n; } }
        off += n;
    }
    if (gone) {
        int ok; char mark[8] = "SSBUPB..";
        if (was > first) { run[nr].at = first; run[nr++].n = was - first; }      /* what this run made */
        free(g_pb_slot); g_pb_slot = NULL; g_pb_mask = 0;      /* (a pipeline asked for from here on is compiled and added) */
        pb_close_view();
        ok = pb_io(1, 0, mark, 8) && FlushFileBuffers(g_pb_file);
        for (int i = 0; i < nr && ok; i++) for (uint64_t k = 0; k < run[i].n && ok;) {
            uint32_t m = run[i].n - k < CHUNK ? (uint32_t)(run[i].n - k) : CHUNK;
            if (run[i].at + k != out) ok = pb_io(0, run[i].at + k, buf, m) && pb_io(1, out, buf, m);
            k += m; out += m;
        }
        ok = ok && pb_cut(out) && FlushFileBuffers(g_pb_file);
        memcpy(mark, PBIN_FMAGIC, 8);
        if (!ok) { out = sizeof(PbFileHdr); pb_cut(out); }      /* started again */
        if (pb_io(1, 0, mark, 8)) g_pb_end = out; else { g_pb_end = out; ok = 0; }
        printf("nvn_vk_pbin: %s %s: %lld records of earlier versions removed, %lld used by this preparation kept, %lld made by it; %.0f MB -> %.0f MB in %.1f s\n", g_pb_path, ok ? "tidied" : "COULD NOT BE TIDIED: started again",
               gone, ok ? kept : 0, ok ? (long long)g_pb_added : 0, (double)was / 1048576.0, (double)out / 1048576.0, (double)(tk() - t0) / (double)fq.QuadPart);
        fflush(stdout);
    }
    free(run); free(buf);
    g_pb_newprep = 0;
    LeaveCriticalSection(&g_pb_lock); ReleaseSRWLockExclusive(&g_pb_rw);
}
static void pbin_report(const char *when) {
    if (!g_pbin_on) return;
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    double f = 1000.0 / (double)fq.QuadPart;
    printf("nvn_vk_pbin: %s: %lld pipelines made from kept binaries (%.2f ms each), %lld compiled and kept (%.1f ms each + %.2f ms reading the binaries back), %lld added this run (%.1f MB; file %.1f MB, %lld at start), "
           "driver key %.3f ms each, %lld failures, %lld without a key, %lld not kept (file over SSBU_VK_PBIN_MB), %lld could not be written\n",
           when, (long long)g_pb_hits, g_pb_hits ? (double)g_pb_hit_tk * f / (double)g_pb_hits : 0.0, (long long)g_pb_miss, g_pb_miss ? (double)g_pb_miss_tk * f / (double)g_pb_miss : 0.0,
           g_pb_miss ? (double)g_pb_cap_tk * f / (double)g_pb_miss : 0.0, (long long)g_pb_added, (double)g_pb_add_bytes / 1048576.0, (double)g_pb_end / 1048576.0, (long long)g_pb_records,
           (g_pb_hits + g_pb_miss) ? (double)g_pb_key_tk * f / (double)(g_pb_hits + g_pb_miss) : 0.0, (long long)g_pb_fail, (long long)g_pb_nokey, (long long)g_pb_full, (long long)g_pb_werr);
    fflush(stdout);
}
