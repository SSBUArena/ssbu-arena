/* arclink.c - the LINKED archive data.arcl (included by arcpack.c; not a build unit of its own). Contains nothing of the game.
 *
 * Shared game data (scripts/shared_gamedata.py): a player who also has OpenSmash Ultimate keeps the game's data once. Arena's
 * RomFS folder then holds data.arcl instead of data.arc: a map saying where each byte range of data.arc lies in OTHER files
 * (OpenSmash's decrypted base NCA and its update's bytes). Format (tools/nro/arc_file.py writes and reads it too):
 *     "SSBUARCL" | u64 size of data.arc | u32 source count | u32 range count
 *     sources: u64 size | u64 last-write time (FILETIME) | u32 path bytes | path (UTF-8, absolute)
 *     ranges sorted by offset, covering [0, size): u64 offset | u64 length | u64 offset in the source | u32 source
 *         (0xFFFFFFFF: zeros) | u32 0
 * Rules: the sources are opened READ-ONLY and shared for reading only (no FILE_SHARE_WRITE / DELETE): while the game runs,
 * the other product cannot rewrite or delete them under it, and it can still read them itself. A source whose size or
 * last-write time is not the recorded one makes the map STALE: nothing of it is read (the other product changed its data:
 * the installer makes the link again, or a dump of Arena's own). Nothing is ever written to a source.
 * OpenSmash's "Save disk space" keeps no decrypted copy: it reads the player's own encrypted file in place and
 * lists the encrypted bytes, with their key, in dump\modules\romfs.crypt. Then the magic is "SSBUARCK" and the last source is that
 * file (no range names it): "<file>\t<from>\t<to>\t<nca>\t<key>\t<counter>" for file bytes [from, to), AES-128-CTR, the counter
 * block of file byte o = <counter> (8 bytes), then (o - <nca>) / 16 big-endian. What is read of them is decrypted in place with
 * the processor's AES instructions, or in plain C where there are none, as OpenSmash's runtime does (runtime/hle_fs.c). Nothing
 * decrypted, and no key, is written. Its first line "#romfs.crypt\t<lines>\t<crc32>" says how many lines there are: one lost would
 * leave encrypted bytes taken for the game's. Its samples ("<file>\t=\t...") are not looked at: size and date of the files are.
 * When data.arc is there it wins; data.arcp (the light archive) comes before data.arcl. */
#if defined(_WIN32) || defined(__linux__) || defined(__APPLE__)
#ifdef __APPLE__
#include <sys/stat.h>
static void arcl_zero(void *p, size_t n) { volatile uint8_t *v = (volatile uint8_t *)p; while (n--) *v++ = 0; }
#undef SecureZeroMemory                                 /* (windows.h's is Linux's: explicit_bzero) */
#define SecureZeroMemory(p, n) arcl_zero((p), (n))
static int arcl_file_stamp(HANDLE s, uint64_t *size, uint64_t *mtime) {
    struct stat st;
    if (fstat(plat_handle_fd(s), &st)) return 0;
    *size = (uint64_t)st.st_size;
    *mtime = (uint64_t)st.st_mtimespec.tv_sec * 10000000ULL + (uint64_t)st.st_mtimespec.tv_nsec / 100 + 116444736000000000ULL;
    return 1;
}
#endif
typedef struct { uint64_t off, len, at; uint32_t src, pad; } ArclRange;
#define ARCL_ZEROS 0xFFFFFFFFu
#define ARCL_MAX_SRC 8
typedef struct { uint64_t from, to, nca; uint32_t src; uint8_t rk[11][16], ctr[8]; } ArclCrypt;
static struct {
    int state;                          /* 0 not loaded, 1 loaded, -1 refused */
    char dir[MAX_PATH];                 /* the RomFS folder it was loaded from */
    uint64_t size, n;
    uint32_t nsrc;
    HANDLE src[ARCL_MAX_SRC];
    ArclRange *r;
    uint32_t ncrypt;
    ArclCrypt *crypt;                   /* by source, then by place: an update read in place has thousands, searched */
    char why[600];
} g_arcl;
static SRWLOCK g_arcl_lock = SRWLOCK_INIT;
static HANDLE g_arcl_handles[16];       /* the game's open handles of data.arc that are the linked archive */

static HANDLE arcl_open_utf8(const char *path, DWORD share) {
#ifndef _WIN32
    return CreateFileA(path, GENERIC_READ, share, NULL, OPEN_EXISTING, FILE_FLAG_RANDOM_ACCESS, NULL);      /* (names are UTF-8 here) */
#else
    wchar_t w[MAX_PATH * 2];
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, w, (int)(sizeof w / sizeof w[0]))) return INVALID_HANDLE_VALUE;
    return CreateFileW(w, GENERIC_READ, share, NULL, OPEN_EXISTING, FILE_FLAG_RANDOM_ACCESS, NULL);
#endif
}

/* ---- encrypted sources (romfs.crypt) */
#if defined(__x86_64__) || defined(_M_X64)
#include <wmmintrin.h>
#include <intrin.h>
#endif
/* The game's key is not left on the stack: a crash report holds the words around the stack pointer (hostrt.c). So the readers
 * below take each round key from where it is kept (rk: at any address, no aligned load) and make no copy of them; a key is
 * read in there and its round keys are worked out there, in functions of their own (noinline, given rk alone: the compiler
 * keeps values on the stack by itself, or hands them over there, where no wiping reaches them). (OpenSmash ddfb6b49)
 * A full memory dump (SSBU_MINIDUMP=full, never by itself) holds g_arcl.crypt and with it the keys: it is not to be sent. */
static inline uint32_t arcl_word(const uint8_t *p) { uint32_t w; memcpy(&w, p, 4); return w; }
static inline void arcl_put(uint8_t *p, uint32_t w) { memcpy(p, &w, 4); }
#if defined(__x86_64__) || defined(_M_X64)
#define ARCL_AES __attribute__((target("aes,sse4.1")))
#ifdef _WIN32
static int arcl_aes_ok(void) { int r[4]; __cpuid(r, 1); return (r[2] >> 25) & 1; }
#else
static int arcl_aes_ok(void) { return __builtin_cpu_supports("aes"); }
#endif
ARCL_AES static __m128i arcl_aes_next(__m128i k, __m128i g) {
    k = _mm_xor_si128(k, _mm_slli_si128(k, 4)); k = _mm_xor_si128(k, _mm_slli_si128(k, 4)); k = _mm_xor_si128(k, _mm_slli_si128(k, 4));
    return _mm_xor_si128(k, _mm_shuffle_epi32(g, 0xff));
}
ARCL_AES __attribute__((noinline)) static void arcl_aes_key(uint8_t rk[11][16]) {   /* (rk[0]: the key) */
    __m128i k = _mm_loadu_si128((const __m128i *)rk[0]);
#define ARCL_STEP(i, rcon) k = arcl_aes_next(k, _mm_aeskeygenassist_si128(k, rcon)); _mm_storeu_si128((__m128i *)rk[i], k);
    ARCL_STEP(1, 0x01) ARCL_STEP(2, 0x02) ARCL_STEP(3, 0x04) ARCL_STEP(4, 0x08) ARCL_STEP(5, 0x10)
    ARCL_STEP(6, 0x20) ARCL_STEP(7, 0x40) ARCL_STEP(8, 0x80) ARCL_STEP(9, 0x1b) ARCL_STEP(10, 0x36)
#undef ARCL_STEP
}
/* p[0..n): the bytes from offset pos on (counted from <nca>), decrypted in place; eight blocks side by side */
ARCL_AES static void arcl_aes_ctr(const ArclCrypt *c, uint64_t pos, uint8_t *p, uint64_t n) {
#define ARCL_RK(i) _mm_loadu_si128((const __m128i *)c->rk[i])
    __m128i s[8]; uint64_t hi, block = pos >> 4; uint32_t skip = (uint32_t)(pos & 15);
    memcpy(&hi, c->ctr, 8);
    while (n) {
        for (int j = 0; j < 8; j++) s[j] = _mm_xor_si128(_mm_set_epi64x((long long)_byteswap_uint64(block + (uint64_t)j), (long long)hi), ARCL_RK(0));
        for (int i = 1; i < 10; i++) for (int j = 0; j < 8; j++) s[j] = _mm_aesenc_si128(s[j], ARCL_RK(i));
        for (int j = 0; j < 8; j++) s[j] = _mm_aesenclast_si128(s[j], ARCL_RK(10));
        if (!skip && n >= 128) {
            for (int j = 0; j < 8; j++) _mm_storeu_si128((__m128i *)p + j, _mm_xor_si128(_mm_loadu_si128((const __m128i *)p + j), s[j]));
            p += 128; n -= 128; block += 8;
            continue;
        }
        uint32_t m = 128 - skip < n ? 128 - skip : (uint32_t)n;      /* the start inside a block, the end */
        for (uint32_t i = 0; i < m; i++) p[i] ^= ((const uint8_t *)s)[skip + i];
        p += m; n -= m; block += (skip + m) >> 4; skip = (skip + m) & 15;
    }
#undef ARCL_RK
}
#else                                                   /* Arm: its own AES instructions (every Apple silicon processor has them); not built with them: plain C, below */
#ifdef __ARM_FEATURE_AES
#include <arm_neon.h>
static int arcl_aes_ok(void) { return 1; }
static void arcl_aes_plain_tables(void); static void arcl_aes_plain_key(uint8_t rk[11][16]);
__attribute__((noinline)) static void arcl_aes_key(uint8_t rk[11][16]) { arcl_aes_plain_tables(); arcl_aes_plain_key(rk); }
static void arcl_aes_ctr(const ArclCrypt *c, uint64_t pos, uint8_t *p, uint64_t n) {      /* as the x86-64 one, a block at a time */
    uint32_t skip = (uint32_t)(pos & 15); uint8_t iv[16];
    memcpy(iv, c->ctr, 8);
    for (uint64_t block = pos >> 4; n; block++) {
        uint64_t be = __builtin_bswap64(block); memcpy(iv + 8, &be, 8);
        uint8x16_t s = vld1q_u8(iv);
        for (int i = 0; i < 9; i++) s = vaesmcq_u8(vaeseq_u8(s, vld1q_u8(c->rk[i])));
        s = veorq_u8(vaeseq_u8(s, vld1q_u8(c->rk[9])), vld1q_u8(c->rk[10]));
        if (!skip && n >= 16) { vst1q_u8(p, veorq_u8(vld1q_u8(p), s)); p += 16; n -= 16; continue; }
        uint8_t ks[16]; vst1q_u8(ks, s);
        uint32_t m = 16 - skip < n ? 16 - skip : (uint32_t)n;
        for (uint32_t i = 0; i < m; i++) p[i] ^= ks[skip + i];
        p += m; n -= m; skip = 0;
    }
}
#else
static int arcl_aes_ok(void) { return 0; }
#define arcl_aes_key arcl_aes_plain_key
#define arcl_aes_ctr arcl_aes_plain_ctr
#endif
#endif
/* (OpenSmash 439a99f8, runtime/hle_fs.c) */
/* The same in plain C, for a processor without the instructions: about 10 times slower (300 MB a second on a Zen 2). A
 * round is four table look-ups a column (the bytes' substitution and the columns' mix in one). Same round keys, byte for byte. */
static int arcl_aes_plain;   /* chosen once, by arcl_crypt_load, before anything is read: 1, the functions here */
static uint8_t arcl_aes_sub[256];
static uint32_t arcl_aes_mix[4][256];   /* a substituted byte's part of its column, by the row it came from */
static void arcl_aes_plain_tables(void) {
    uint8_t p = 1, q = 1;   /* (q: p's inverse, p going through every byte but 0: 3 times the one before) */
    do {
        p = (uint8_t)(p ^ p << 1 ^ (p >> 7) * 0x1B);
        q ^= (uint8_t)(q << 1); q ^= (uint8_t)(q << 2); q ^= (uint8_t)(q << 4); q ^= (uint8_t)((q >> 7) * 0x09);
        arcl_aes_sub[p] = (uint8_t)(0x63 ^ q ^ (q << 1 | q >> 7) ^ (q << 2 | q >> 6) ^ (q << 3 | q >> 5) ^ (q << 4 | q >> 4));
    } while (p != 1);
    arcl_aes_sub[0] = 0x63;
    for (int i = 0; i < 256; i++) {
        uint32_t b = arcl_aes_sub[i], b2 = (b << 1 ^ (b >> 7) * 0x1B) & 0xFF, w = b2 | b << 8 | b << 16 | (b2 ^ b) << 24;
        for (int r = 0; r < 4; r++, w = w << 8 | w >> 24) arcl_aes_mix[r][i] = w;
    }
}
static uint32_t arcl_aes_sub4(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {   /* one byte of each, in its row */
    return arcl_aes_sub[a & 0xFF] | (uint32_t)arcl_aes_sub[b >> 8 & 0xFF] << 8 | (uint32_t)arcl_aes_sub[c >> 16 & 0xFF] << 16 | (uint32_t)arcl_aes_sub[d >> 24] << 24;
}
__attribute__((noinline)) static void arcl_aes_plain_key(uint8_t rk[11][16]) {   /* (rk[0]: the key) */
    for (uint32_t i = 1, rcon = 1; i < 11; i++, rcon = rcon << 1 ^ (rcon >> 7) * 0x11B) {
        const uint8_t *p = rk[i - 1]; uint8_t *q = rk[i]; uint32_t t = arcl_word(p + 12);
        t = arcl_aes_sub4(t, t, t, t);
        arcl_put(q, arcl_word(p) ^ (t >> 8 | t << 24) ^ rcon);
        for (int j = 4; j < 16; j += 4) arcl_put(q + j, arcl_word(p + j) ^ arcl_word(q + j - 4));
    }
}
static inline void arcl_aes_plain_block(const uint8_t (*rk)[16], uint32_t s[4]) {   /* one block encrypted; s: its four columns */
#define ARCL_RK(i, column) arcl_word(rk[i] + 4 * (column))
    uint32_t a = s[0] ^ ARCL_RK(0, 0), b = s[1] ^ ARCL_RK(0, 1), c = s[2] ^ ARCL_RK(0, 2), d = s[3] ^ ARCL_RK(0, 3);
#define ARCL_AES_COLUMN(w, x, y, z) (arcl_aes_mix[0][(w) & 0xFF] ^ arcl_aes_mix[1][(x) >> 8 & 0xFF] ^ arcl_aes_mix[2][(y) >> 16 & 0xFF] ^ arcl_aes_mix[3][(z) >> 24])
    for (int i = 1; i < 10; i++) {
        uint32_t a1 = ARCL_AES_COLUMN(a, b, c, d) ^ ARCL_RK(i, 0), b1 = ARCL_AES_COLUMN(b, c, d, a) ^ ARCL_RK(i, 1);
        uint32_t c1 = ARCL_AES_COLUMN(c, d, a, b) ^ ARCL_RK(i, 2), d1 = ARCL_AES_COLUMN(d, a, b, c) ^ ARCL_RK(i, 3);
        a = a1; b = b1; c = c1; d = d1;
    }
#undef ARCL_AES_COLUMN
    s[0] = arcl_aes_sub4(a, b, c, d) ^ ARCL_RK(10, 0); s[1] = arcl_aes_sub4(b, c, d, a) ^ ARCL_RK(10, 1);
    s[2] = arcl_aes_sub4(c, d, a, b) ^ ARCL_RK(10, 2); s[3] = arcl_aes_sub4(d, a, b, c) ^ ARCL_RK(10, 3);
#undef ARCL_RK
}
/* p[0..n): the bytes at offset pos of the NCA, decrypted in place (CTR: the same for encrypting). */
static void arcl_aes_plain_ctr(const ArclCrypt *c, uint64_t pos, uint8_t *p, uint64_t n) {
    uint32_t iv[2], ks[4], w[4];
    memcpy(iv, c->ctr, sizeof iv);
    uint32_t skip = (uint32_t)(pos & 15);
    for (uint64_t block = pos >> 4; n; block++) {
        ks[0] = iv[0]; ks[1] = iv[1]; ks[2] = __builtin_bswap32((uint32_t)(block >> 32)); ks[3] = __builtin_bswap32((uint32_t)block);
        arcl_aes_plain_block((const uint8_t (*)[16])c->rk, ks);
        if (!skip && n >= 16) {
            memcpy(w, p, 16);
            for (int i = 0; i < 4; i++) w[i] ^= ks[i];
            memcpy(p, w, 16);
            p += 16; n -= 16;
            continue;
        }
        uint32_t m = 16 - skip < n ? 16 - skip : (uint32_t)n;
        for (uint32_t i = 0; i < m; i++) p[i] ^= ((const uint8_t *)ks)[skip + i];
        p += m; n -= m; skip = 0;
    }
}
/* p[0..n) as read from source src at offset at */
static void arcl_decrypt(uint32_t src, uint64_t at, uint8_t *p, uint64_t n) {
    uint32_t lo = 0, hi = g_arcl.ncrypt;                   /* the first line that ends past at */
    while (lo < hi) { uint32_t mid = (lo + hi) / 2; const ArclCrypt *c = &g_arcl.crypt[mid]; if (c->src < src || (c->src == src && c->to <= at)) lo = mid + 1; else hi = mid; }
    for (; lo < g_arcl.ncrypt && g_arcl.crypt[lo].src == src && g_arcl.crypt[lo].from < at + n; lo++) {
        const ArclCrypt *c = &g_arcl.crypt[lo];
        uint64_t f = at > c->from ? at : c->from, t = at + n < c->to ? at + n : c->to;
        (arcl_aes_plain ? arcl_aes_plain_ctr : arcl_aes_ctr)(c, f - c->nca, p + (f - at), t - f);
    }
}
static int arcl_crypt_order(const void *a, const void *b) {
    const ArclCrypt *x = a, *y = b;
    return x->src != y->src ? (x->src < y->src ? -1 : 1) : x->from < y->from ? -1 : x->from > y->from;
}
static uint32_t arcl_crc32(uint32_t crc, const char *p, size_t n) {      /* (zlib's) */
    for (crc = ~crc; n--; p++) { crc ^= (uint8_t)*p; for (int i = 0; i < 8; i++) crc = crc >> 1 ^ (0xEDB88320u & (0u - (crc & 1))); }
    return ~crc;
}
static int arcl_same_path(const char *a, const char *b) {
    for (;; a++, b++) {
        char x = *a == '/' ? '\\' : *a, y = *b == '/' ? '\\' : *b;
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return 0;
        if (!x) return 1;
    }
}
static int arcl_hex(const char *s, uint8_t *out, int n) { for (int i = 0; i < n; i++) { unsigned v; if (sscanf(s + 2 * i, "%2x", &v) != 1) return 0; out[i] = (uint8_t)v; } return 1; }
/* romfs.crypt (open as h) for the sources names[0..n): NULL, or what is wrong with it */
static const char *arcl_crypt_load(HANDLE h, char (*names)[MAX_PATH * 2], uint32_t n) {
    LARGE_INTEGER z; DWORD got = 0;
    if (!GetFileSizeEx(h, &z) || z.QuadPart <= 0 || z.QuadPart > (64 << 20)) return "cannot be read";
    char *b = malloc((size_t)z.QuadPart + 1); const char *bad = NULL;
    if (!b) return "cannot be read (out of memory)";
    if (!ReadFile(h, b, (DWORD)z.QuadPart, &got, NULL) || got != (DWORD)z.QuadPart) bad = "cannot be read";
    else b[got] = 0;
    const char *aes = getenv("SSBU_ROM_AES");              /* (0: as if the processor had no AES instructions, to test it; OpenSmash's name) */
    if (!bad && (!arcl_aes_ok() || (aes && !strcmp(aes, "0")))) {
        arcl_aes_plain_tables(); arcl_aes_plain = 1;
        printf("arclink: no AES instructions (the processor's, or turned off): the game's data is decrypted without them, more slowly\n");
    }
    uint32_t cap = 0, lines = 0, sum = 0, want_lines = 0, want_sum = 0; int headed = 0; char key[40] = "";
    for (char *l = b, *e; !bad && *l; l = e) {
        e = l + strcspn(l, "\n"); if (*e) *e++ = 0;
        l[strcspn(l, "\r")] = 0;
        if (!*l) continue;
        char *tab = strchr(l, '\t');
        if (!lines && !headed && !strncmp(l, "#romfs.crypt", 12)) {
            headed = 1;
            if (!tab || sscanf(tab + 1, "%u\t%x", &want_lines, &want_sum) != 2) want_lines = 0xFFFFFFFFu;
            continue;
        }
        const char *rest = tab ? tab + 1 : l;
        sum = arcl_crc32(arcl_crc32(sum, rest, strlen(rest)), "\n", 1); lines++;
        if (!tab) continue;
        *tab = 0;
        unsigned long long from, to, nca; char ctr[24];
        if (sscanf(tab + 1, "%llu\t%llu\t%llu\t%32s\t%16s", &from, &to, &nca, key, ctr) != 5 || strlen(key) != 32 || strlen(ctr) != 16) continue;
        for (uint32_t s = 0; s < n && !bad; s++) {
            if (!arcl_same_path(l, names[s])) continue;
            if (g_arcl.ncrypt == cap) {
                ArclCrypt *v = realloc(g_arcl.crypt, (cap = cap ? cap * 2 : 64) * sizeof *v);
                if (!v) { bad = "cannot be read (out of memory)"; break; }
                g_arcl.crypt = v;
            }
            ArclCrypt *c = &g_arcl.crypt[g_arcl.ncrypt];   /* (made where it stays: no key on the stack) */
            memset(c, 0, sizeof *c); c->from = from; c->to = to; c->nca = nca; c->src = s;
            if (nca > from || from >= to || !arcl_hex(key, c->rk[0], 16) || !arcl_hex(ctr, c->ctr, 8)) { bad = "has a line that cannot be read"; break; }
            if (arcl_aes_plain) arcl_aes_plain_key(c->rk); else arcl_aes_key(c->rk);
            g_arcl.ncrypt++;
        }
    }
    if (!bad && headed && (lines != want_lines || sum != want_sum)) bad = "is damaged (cut short or changed): set the game's data up again in OpenSmash";
    if (!bad && g_arcl.ncrypt) {                           /* in order; a line that is there twice counts once, two that differ cannot both be right */
        ArclCrypt *v = g_arcl.crypt; uint32_t m = 1;
        qsort(v, g_arcl.ncrypt, sizeof *v, arcl_crypt_order);
        for (uint32_t k = 1; k < g_arcl.ncrypt; k++) {
            if (!memcmp(&v[k], &v[m - 1], sizeof *v)) continue;
            if (v[k].src == v[m - 1].src && v[k].from < v[m - 1].to) { bad = "has two different lines for the same part of the game file"; break; }
            v[m++] = v[k];
        }
        g_arcl.ncrypt = m;
    }
    SecureZeroMemory(b, (size_t)z.QuadPart); free(b); SecureZeroMemory(key, sizeof key);
    return bad ? bad : g_arcl.ncrypt ? NULL : "names none of the linked files";
}

/* (fix/shared-install) shared_from.json's "checks" beside the RomFS folder (<dir>\..\shared_from.json): -1 = no file, 1 = no such
 * line (a link made by 0.2.64), else its number */
static int arcl_checks(const char *dir) {
    char p[MAX_PATH + 32];
#ifdef __APPLE__
    snprintf(p, sizeof p, "%s/../shared_from.json", dir);
#else
    snprintf(p, sizeof p, "%s\\..\\shared_from.json", dir);
#endif
    FILE *f = fopen(p, "rb");
    if (!f) return -1;
    char *b = malloc(4u << 20);
    size_t n = b ? fread(b, 1, (4u << 20) - 1, f) : 0;
    fclose(f);
    if (!b) return 1;
    b[n] = 0;
    const char *k = strstr(b, "\"checks\"");
    int r = 1;
    if (k) {
        k += 8;
        while (*k == ' ' || *k == '\t' || *k == ':' || *k == '\r' || *k == '\n') k++;
        r = atoi(k);
    }
    free(b);
    return r;
}

/* load <dir>\data.arcl once (later calls: the result of the first). 1 = usable, 0 = none there, -1 = refused (why says it). */
int arcl_load(const char *dir) {
    AcquireSRWLockExclusive(&g_arcl_lock);
    if (g_arcl.state) { int s = g_arcl.state; ReleaseSRWLockExclusive(&g_arcl_lock); return s; }
    char p[MAX_PATH + 16];
    snprintf(p, sizeof p, "%s\\data.arcl", dir);
    HANDLE h = CreateFileA(p, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) { ReleaseSRWLockExclusive(&g_arcl_lock); return 0; }
    LARGE_INTEGER fs;
    uint8_t *d = NULL;
    DWORD got = 0;
    int ok = GetFileSizeEx(h, &fs) && fs.QuadPart >= 24 && fs.QuadPart < (64ll << 20) && (d = malloc((size_t)fs.QuadPart)) != NULL &&
             ReadFile(h, d, (DWORD)fs.QuadPart, &got, NULL) && got == (DWORD)fs.QuadPart;
    CloseHandle(h);
    snprintf(g_arcl.dir, sizeof g_arcl.dir, "%s", dir);
    g_arcl.why[0] = 0;
    int enc = ok && !memcmp(d, "SSBUARCK", 8);
    if (!ok || (!enc && memcmp(d, "SSBUARCL", 8))) { snprintf(g_arcl.why, sizeof g_arcl.why, "%s cannot be read or is not a linked archive", p); goto refuse; }
    uint64_t pos = 24, end = (uint64_t)fs.QuadPart;
    uint32_t nsrc, nr;
    memcpy(&g_arcl.size, d + 8, 8); memcpy(&nsrc, d + 16, 4); memcpy(&nr, d + 20, 4);
    if (nsrc > ARCL_MAX_SRC || !nr) { snprintf(g_arcl.why, sizeof g_arcl.why, "%s: %u sources, %u ranges", p, nsrc, nr); goto refuse; }
    uint64_t srcsize[ARCL_MAX_SRC]; char names[ARCL_MAX_SRC][MAX_PATH * 2];
    for (uint32_t i = 0; i < nsrc; i++) {
        uint64_t sz, mt; uint32_t len; char path[MAX_PATH * 2];
        if (pos + 20 > end) { snprintf(g_arcl.why, sizeof g_arcl.why, "%s is cut short", p); goto refuse; }
        memcpy(&sz, d + pos, 8); memcpy(&mt, d + pos + 8, 8); memcpy(&len, d + pos + 16, 4); pos += 20;
        if (len >= sizeof path || pos + len > end) { snprintf(g_arcl.why, sizeof g_arcl.why, "%s is cut short", p); goto refuse; }
        memcpy(path, d + pos, len); path[len] = 0; pos += len;
        HANDLE s = arcl_open_utf8(path, FILE_SHARE_READ);
#ifdef __APPLE__
        uint64_t have_size = 0, have_mtime = 0;
#else
        BY_HANDLE_FILE_INFORMATION fi;
#endif
        if (s == INVALID_HANDLE_VALUE) {
            DWORD e = GetLastError();
            snprintf(g_arcl.why, sizeof g_arcl.why, "%s cannot be opened (%s)", path, e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND ? "not there any more"
                     : e == ERROR_SHARING_VIOLATION ? "another program is writing it" : "error");
            goto refuse;
        }
        g_arcl.src[g_arcl.nsrc++] = s;
#ifdef __APPLE__
        if (!arcl_file_stamp(s, &have_size, &have_mtime) || have_size != sz || have_mtime != mt) {
#else
        if (!GetFileInformationByHandle(s, &fi) || (((uint64_t)fi.nFileSizeHigh << 32) | fi.nFileSizeLow) != sz ||
            (((uint64_t)fi.ftLastWriteTime.dwHighDateTime << 32) | fi.ftLastWriteTime.dwLowDateTime) != mt) {
#endif
            snprintf(g_arcl.why, sizeof g_arcl.why, "%s changed since the link was made (its size or date is not the recorded one)", path);
            goto refuse;
        }
        srcsize[i] = sz; memcpy(names[i], path, len + 1);
    }
    if (enc) {
        if (nsrc < 2) { snprintf(g_arcl.why, sizeof g_arcl.why, "%s is cut short", p); goto refuse; }
        const char *bad = arcl_crypt_load(g_arcl.src[nsrc - 1], names, nsrc - 1);
        if (bad) { snprintf(g_arcl.why, sizeof g_arcl.why, "%s %s", names[nsrc - 1], bad); goto refuse; }
        nsrc--;                                            /* (no range may name it; it stays open: nobody rewrites it meanwhile) */
    }
    if (pos + (uint64_t)nr * sizeof(ArclRange) != end) { snprintf(g_arcl.why, sizeof g_arcl.why, "%s: wrong size for %u ranges", p, nr); goto refuse; }
    g_arcl.r = malloc((size_t)nr * sizeof(ArclRange));
    if (!g_arcl.r) { snprintf(g_arcl.why, sizeof g_arcl.why, "out of memory"); goto refuse; }
    memcpy(g_arcl.r, d + pos, (size_t)nr * sizeof(ArclRange));
    g_arcl.n = nr;
    uint64_t at = 0;
    for (uint64_t i = 0; i < g_arcl.n; i++) {          /* in order, no gap, inside their source */
        const ArclRange *r = &g_arcl.r[i];
        if (r->off != at || !r->len || (r->src != ARCL_ZEROS && (r->src >= nsrc || r->at + r->len > srcsize[r->src] || r->at + r->len < r->at))) {
            snprintf(g_arcl.why, sizeof g_arcl.why, "%s: range %llu is not valid", p, (unsigned long long)i);
            goto refuse;
        }
        at += r->len;
    }
    if (at != g_arcl.size) { snprintf(g_arcl.why, sizeof g_arcl.why, "%s covers %llu of %llu bytes", p, (unsigned long long)at, (unsigned long long)g_arcl.size); goto refuse; }
    {   /* (fix/shared-install) SSBU_SHARED_STRICT (default on; 0 = as 0.2.64): the link is used only when the installer checked the
         * data it reads (scripts/shared_gamedata.py CHECKS_VERSION 2: OpenSmash's layout one Arena knows, data.arc read through
         * the link the game build's own). <dir>\..\shared_from.json says so ("checks": 2); a link made by 0.2.64 has no such line
         * and is refused here (the launcher checks OpenSmash's data and links again before the next start). */
        const char *e = getenv("SSBU_SHARED_STRICT");
        int checks = arcl_checks(dir);
        if (!(e && e[0] == '0') && checks < 2) {
            snprintf(g_arcl.why, sizeof g_arcl.why, "the link %s was made before SSBU Arena checked the game data it reads (%s). The SSBU "
                     "Arena launcher checks it and links again when it starts", p, checks < 0 ? "no shared_from.json beside it" : "made by 0.2.64");
            goto refuse;
        }
    }
    free(d);
    g_arcl.state = 1;
    printf("arclink: %s: data.arc (%.2f GB) read from %u file(s) of another install, %llu ranges (shared game data)%s\n", p,
           g_arcl.size / 1073741824.0, nsrc, (unsigned long long)g_arcl.n, enc ? ", decrypted as read" : "");
    ReleaseSRWLockExclusive(&g_arcl_lock);
    return 1;
refuse:
    free(d); free(g_arcl.r); g_arcl.r = NULL; g_arcl.n = 0;
    for (uint32_t i = 0; i < g_arcl.nsrc; i++) CloseHandle(g_arcl.src[i]);
    g_arcl.nsrc = 0; g_arcl.ncrypt = 0; free(g_arcl.crypt); g_arcl.crypt = NULL;
    g_arcl.state = -1;
    printf("arclink: the shared game data cannot be used: %s\n", g_arcl.why);
    ReleaseSRWLockExclusive(&g_arcl_lock);
    return -1;
}
const char *arcl_why(void) { return g_arcl.why; }
uint64_t arcl_total(void) { return g_arcl.state == 1 ? g_arcl.size : 0; }
/* the container store's stamp (nvn_vk_m4.c) for the linked archive: the archive's size and its map (ranges and their source
 * offsets), not the date of data.arcl: a link made again over the same data (the launcher's relink after OpenSmash rewrote its
 * files with the same content) keeps the store; a map of other data makes it stale. 1 when there is a usable link. */
int arcl_stamp(const char *dir, char *out, size_t n) {
    if (arcl_load(dir) != 1) return 0;
    uint64_t h = 0xcbf29ce484222325ULL;
    const uint8_t *p = (const uint8_t *)g_arcl.r;
    for (size_t i = 0; i < (size_t)g_arcl.n * sizeof(ArclRange); i++) { h ^= p[i]; h *= 0x100000001b3ULL; }
    snprintf(out, n, "data.arc size %llu linked map %016llx\n", (unsigned long long)g_arcl.size, (unsigned long long)h);
    return 1;
}

/* bytes [off, off + size) of data.arc through the map; returns how many were read (short only at the end or on an error).
 * guest: buf is the game's memory (a read the game asked for): a page the rollback's learned-set save protected is opened
 * again and the read tried once more, as read_at in nnfs.c does (R4) */
static uint64_t arcl_pread_x(uint64_t off, void *buf, uint64_t size, int guest) {
    if (g_arcl.state != 1 || off >= g_arcl.size) return 0;
    if (size > g_arcl.size - off) size = g_arcl.size - off;
    uint64_t lo = 0, hi = g_arcl.n, done = 0;
    while (hi - lo > 1) { uint64_t mid = (lo + hi) / 2; if (g_arcl.r[mid].off <= off) lo = mid; else hi = mid; }
    for (uint64_t k = lo; done < size && k < g_arcl.n; k++) {
        const ArclRange *r = &g_arcl.r[k];
        uint64_t pos = off + done, n = r->off + r->len - pos;
        if (n > size - done) n = size - done;
        if (r->src == ARCL_ZEROS) { memset((char *)buf + done, 0, (size_t)n); done += n; continue; }
        uint64_t got_all = 0;
        while (got_all < n) {
            OVERLAPPED ov = {0}; uint64_t sp = r->at + (pos - r->off) + got_all;
            ov.Offset = (DWORD)sp; ov.OffsetHigh = (DWORD)(sp >> 32);
            DWORD chunk = n - got_all > 0x40000000 ? 0x40000000 : (DWORD)(n - got_all), g = 0;
            if (!ReadFile(g_arcl.src[r->src], (char *)buf + done + got_all, chunk, &g, &ov) || !g) {
#ifdef _WIN32
                if (guest && GetLastError() == ERROR_NOACCESS) {
                    void r1_wrote(uint64_t, uint64_t); void r1_read_retry_note(void);
                    r1_wrote((uint64_t)(uintptr_t)((char *)buf + done + got_all), chunk); r1_read_retry_note();
                    memset(&ov, 0, sizeof ov); ov.Offset = (DWORD)sp; ov.OffsetHigh = (DWORD)(sp >> 32);
                    if (ReadFile(g_arcl.src[r->src], (char *)buf + done + got_all, chunk, &g, &ov) && g) {
                        arcl_decrypt(r->src, sp, (uint8_t *)buf + done + got_all, g);
                        if (g_arcl.ncrypt) r1_wrote((uint64_t)(uintptr_t)((char *)buf + done + got_all), g);      /* (as below: a save in between kept the encrypted bytes) */
                        got_all += g; continue;
                    }
                }
#else
                (void)guest;
#endif
                return done + got_all;
            }
            arcl_decrypt(r->src, sp, (uint8_t *)buf + done + got_all, g);
            if (guest && g_arcl.ncrypt) { void r1_wrote(uint64_t, uint64_t); r1_wrote((uint64_t)(uintptr_t)((char *)buf + done + got_all), g); }      /* (a rollback save between the read and here kept the encrypted bytes: these pages are saved again) */
            got_all += g;
        }
        done += n;
    }
    return done;
}
uint64_t arcl_pread(uint64_t off, void *buf, uint64_t size) { return arcl_pread_x(off, buf, size, 0); }

/* the game's open of <dir>\data.arc when only data.arcl is there: a handle of data.arcl itself stands for it (every read is
 * translated, arcl_read); INVALID_HANDLE_VALUE if there is no usable link */
static HANDLE arcl_open(const char *arc_path) {
    char dir[MAX_PATH], p[MAX_PATH + 4];
    size_t n = strlen(arc_path);
#ifdef __APPLE__
    if (n < 9 || n - 9 >= sizeof dir || (!ends_with_i(arc_path, "\\data.arc") && !ends_with_i(arc_path, "/data.arc"))) return INVALID_HANDLE_VALUE;
#else
    if (n < 9 || n - 9 >= sizeof dir || !ends_with_i(arc_path, "\\data.arc")) return INVALID_HANDLE_VALUE;
#endif
    memcpy(dir, arc_path, n - 9); dir[n - 9] = 0;
    if (arcl_load(dir) != 1) return INVALID_HANDLE_VALUE;
    snprintf(p, sizeof p, "%sl", arc_path);
    HANDLE h = CreateFileA(p, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return h;
    AcquireSRWLockExclusive(&g_arcl_lock);
    int k = 0;
    while (k < 16 && g_arcl_handles[k]) k++;
    if (k < 16) g_arcl_handles[k] = h;
    ReleaseSRWLockExclusive(&g_arcl_lock);
    if (k >= 16) { CloseHandle(h); return INVALID_HANDLE_VALUE; }
    return h;
}
static int arcl_is(HANDLE h) { if (!h) return 0; for (int i = 0; i < 16; i++) if (g_arcl_handles[i] == h) return 1; return 0; }
static void arcl_closed(HANDLE h) {
    AcquireSRWLockExclusive(&g_arcl_lock);
    for (int i = 0; i < 16; i++) if (g_arcl_handles[i] == h) g_arcl_handles[i] = NULL;
    ReleaseSRWLockExclusive(&g_arcl_lock);
}
static int arcl_size(HANDLE h, int64_t *out) { if (!arcl_is(h)) return 0; *out = (int64_t)g_arcl.size; return 1; }
/* a read of the linked archive: 1 when h is one (got = bytes delivered) */
static int arcl_read(HANDLE h, int64_t off, void *buf, uint64_t size, uint64_t *got) {
    if (!arcl_is(h)) return 0;
    *got = off < 0 ? 0 : arcl_pread_x((uint64_t)off, buf, size, 1);
    return 1;
}
#else
int arcl_load(const char *dir) { (void)dir; return 0; }
const char *arcl_why(void) { return ""; }
int arcl_stamp(const char *dir, char *out, size_t n) { (void)dir; (void)out; (void)n; return 0; }
uint64_t arcl_total(void) { return 0; }
uint64_t arcl_pread(uint64_t off, void *buf, uint64_t size) { (void)off; (void)buf; (void)size; return 0; }
static HANDLE arcl_open(const char *arc_path) { (void)arc_path; return INVALID_HANDLE_VALUE; }
static void arcl_closed(HANDLE h) { (void)h; }
static int arcl_is(HANDLE h) { (void)h; return 0; }
static int arcl_size(HANDLE h, int64_t *out) { (void)h; (void)out; return 0; }
static int arcl_read(HANDLE h, int64_t off, void *buf, uint64_t size, uint64_t *got) { (void)h; (void)off; (void)buf; (void)size; (void)got; return 0; }
#endif
