/* (29/12) THE SHADERS' SPIR-V KEPT COMPRESSED (included by nvn_vk_m4.c; needs only the C library). shaders_v1.pack was 2.4 GB for every
 * shader of the game and is the largest file of the cache. A shader is packed on its own, by the thread that made it: the words' four byte
 * planes one behind the other (the high bytes of SPIR-V are nearly all zero), then a compressor. The same record on the three systems, in
 * the pack, in shaders_new.pack and in a small file:
 *   'SPZ1', bytes when open, LZFSE data (macOS: the system's own, a quarter of the size), zeros up to a whole word;
 *   'SPZ2', bytes when open, bytes of the data, an LZ4 block (Windows and Linux, our own code below), zeros up to a whole word.
 * A record that begins with SPIR-V's own magic is read as it is (the caches made before). SSBU_VK_SPV_PACK=0: written open, as before. */
#ifdef __APPLE__
#include <compression.h>
#endif
#define SPZ_LZFSE 0x315A5053u
#define SPZ_LZ4 0x325A5053u
#define SPZ_MOST (64u << 20)                      /* no shader is that large */
/* LZ4's block format (lz4_Block_format.md): token (literals, match - 4), literals, u16 offset; the last five bytes are literals. */
static uint32_t spz_u32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static size_t spz_same(const uint8_t *a, const uint8_t *b, const uint8_t *end) {      /* how many bytes from b on are those from a on */
    const uint8_t *b0 = b;
    while (b + 8 <= end) {
        uint64_t x, y; memcpy(&x, a, 8); memcpy(&y, b, 8);
        if (x != y) return (size_t)(b - b0) + (size_t)(__builtin_ctzll(x ^ y) >> 3);
        a += 8; b += 8;
    }
    while (b < end && *a == *b) { a++; b++; }
    return (size_t)(b - b0);
}
enum { SPZ_HASH = 14, SPZ_DEPTH = 12 };
typedef struct { int32_t head[1 << SPZ_HASH]; uint16_t prev[65536]; } SpzTab;      /* prev: how far back the one before is, 0: none */
static uint32_t spz_hash(const uint8_t *p) { return (spz_u32(p) * 2654435761u) >> (32 - SPZ_HASH); }
static void spz_note(SpzTab *t, const uint8_t *s, size_t i) {
    int32_t *h = &t->head[spz_hash(s + i)];
    size_t back = *h >= 0 ? i - (size_t)*h : 0;
    t->prev[i & 65535] = back <= 65535 ? (uint16_t)back : 0;
    *h = (int32_t)i;
}
static size_t spz_find(const SpzTab *t, const uint8_t *s, size_t i, const uint8_t *end, size_t *from) {      /* i is not noted yet */
    size_t best = 3;
    int32_t c = t->head[spz_hash(s + i)];
    for (int k = 0; k < SPZ_DEPTH && c >= 0 && i - (size_t)c <= 65535; k++) {
        const uint8_t *q = s + c;
        if (s + i + best < end && q[best] == s[i + best] && spz_u32(q) == spz_u32(s + i)) {
            size_t n = spz_same(q, s + i, end);
            if (n > best) { best = n; *from = (size_t)c; }
        }
        uint16_t back = t->prev[(size_t)c & 65535];
        if (!back) break;
        c -= back;
    }
    return best > 3 ? best : 0;
}
static uint8_t *spz_len(uint8_t *o, size_t n) { while (n >= 255) { *o++ = 255; n -= 255; } *o++ = (uint8_t)n; return o; }
static uint8_t *spz_seq(uint8_t *o, const uint8_t *lit, size_t nl, size_t off, size_t nm) {      /* nm 0: the last one, literals only */
    size_t m = nm ? nm - 4 : 0;
    *o++ = (uint8_t)((nl < 15 ? nl : 15) << 4 | (m < 15 ? m : 15));
    if (nl >= 15) o = spz_len(o, nl - 15);
    memcpy(o, lit, nl); o += nl;
    if (nm) { *o++ = (uint8_t)off; *o++ = (uint8_t)(off >> 8); if (m >= 15) o = spz_len(o, m - 15); }
    return o;
}
static size_t spz_lz4(const uint8_t *s, size_t n, uint8_t *d) {      /* d: n + n / 255 + 16 bytes; 0: no memory */
    SpzTab *t = malloc(sizeof *t);
    if (!t) return 0;
    memset(t->head, 0xff, sizeof t->head);
    uint8_t *o = d;
    size_t i = 0, lit = 0;
    const uint8_t *end = s + (n > 5 ? n - 5 : 0);
    while (n > 12 && i < n - 12) {
        size_t from = 0, m = spz_find(t, s, i, end, &from);
        spz_note(t, s, i);
        if (!m) { i++; continue; }
        while (i + 1 < n - 12) {                     /* a longer one that starts at the next byte is taken instead */
            size_t f2 = 0, m2 = spz_find(t, s, i + 1, end, &f2);
            if (m2 <= m + 1) break;
            i++; spz_note(t, s, i); m = m2; from = f2;
        }
        o = spz_seq(o, s + lit, i - lit, i - from, m);
        for (size_t k = i + 1; k < i + m && k < n - 12; k++) spz_note(t, s, k);
        i += m; lit = i;
    }
    o = spz_seq(o, s + lit, n - lit, 0, 0);
    free(t);
    return (size_t)(o - d);
}
static int spz_unlz4(const uint8_t *p, size_t np, uint8_t *d, size_t n) {      /* 1: exactly n bytes came out; never outside p or d */
    const uint8_t *pe = p + np;
    size_t o = 0;
    while (p < pe) {
        uint32_t tok = *p++;
        size_t nl = tok >> 4, nm = tok & 15, off;
        if (nl == 15) { uint8_t b; do { if (p >= pe) return 0; b = *p++; nl += b; } while (b == 255); }
        if (nl > (size_t)(pe - p) || nl > n - o) return 0;
        if (nl <= 16 && pe - p >= 16 && n - o >= 16) memcpy(d + o, p, 16); else memcpy(d + o, p, nl);
        p += nl; o += nl;
        if (p == pe) return o == n;
        if (pe - p < 2) return 0;
        off = (size_t)p[0] | (size_t)p[1] << 8; p += 2;
        if (nm == 15) { uint8_t b; do { if (p >= pe) return 0; b = *p++; nm += b; } while (b == 255); }
        nm += 4;
        if (!off || off > o || nm > n - o) return 0;
        uint8_t *w = d + o; const uint8_t *q = w - off;
        if (off >= 16 && n - o >= nm + 16) for (size_t k = 0; k < nm; k += 16) memcpy(w + k, q + k, 16);
        else if (off >= nm) memcpy(w, q, nm);
        else if (off == 1) memset(w, *q, nm);
        else for (size_t k = 0; k < nm; k++) w[k] = q[k];
        o += nm;
    }
    return 0;
}
static int spz_on(void) { static int on = -1; if (on < 0) { const char *e = getenv("SSBU_VK_SPV_PACK"); on = !(e && e[0] == '0'); } return on; }
/* the record of m words (free it), NULL: no memory, off, or it did not get smaller (the caller writes the words) */
static void *spz_pack(const uint32_t *words, size_t m, size_t *size) {
    const uint8_t *w = (const uint8_t *)words;
    size_t raw = 4 * m, n = 0, at;
    if (!spz_on() || m < 16 || raw > SPZ_MOST) return NULL;
    uint8_t *pl = malloc(raw), *z = calloc(1, raw + raw / 255 + 32);
    uint32_t head[3] = {SPZ_LZ4, (uint32_t)raw, 0};
    if (pl && z) {
        for (size_t i = 0; i < m; i++) { pl[i] = w[4 * i]; pl[m + i] = w[4 * i + 1]; pl[2 * m + i] = w[4 * i + 2]; pl[3 * m + i] = w[4 * i + 3]; }
#ifdef __APPLE__
        at = 8; head[0] = SPZ_LZFSE;
        n = compression_encode_buffer(z + at, raw, pl, raw, NULL, COMPRESSION_LZFSE);
#else
        at = 12;
        n = spz_lz4(pl, raw, z + at); head[2] = (uint32_t)n;
#endif
        memcpy(z, head, at);
        if (n) n = (n + at + 3) & ~(size_t)3;
    }
    free(pl);
    if (!n || n >= raw) { free(z); return NULL; }
    *size = n;
    return z;
}
/* the words of a record (free them), NULL when it is not a packed one or not a whole one */
static uint32_t *spz_open(const void *rec, size_t n, size_t *size) {
    uint32_t head[3] = {0, 0, 0};
    if (n > 12) memcpy(head, rec, 12);
    size_t raw = head[1], m = raw / 4;
    if ((head[0] != SPZ_LZ4 && head[0] != SPZ_LZFSE) || !m || raw % 4 || raw > SPZ_MOST) return NULL;
    if (head[0] == SPZ_LZ4 && head[2] > n - 12) return NULL;
    uint8_t *pl = malloc(raw), *w = malloc(raw);
    int ok = 0;
    if (pl && w) {
        if (head[0] == SPZ_LZ4) ok = spz_unlz4((const uint8_t *)rec + 12, head[2], pl, raw);
#ifdef __APPLE__
        else ok = compression_decode_buffer(pl, raw, (const uint8_t *)rec + 8, n - 8, NULL, COMPRESSION_LZFSE) == raw;
#endif
    }
    if (!ok) { free(pl); free(w); return NULL; }
    const uint8_t *a = pl, *b = pl + m, *c = pl + 2 * m, *d = pl + 3 * m;
    for (size_t i = 0; i < m; i++) { uint32_t v = (uint32_t)a[i] | (uint32_t)b[i] << 8 | (uint32_t)c[i] << 16 | (uint32_t)d[i] << 24; memcpy(w + 4 * i, &v, 4); }
    free(pl);
    *size = raw;
    return (uint32_t *)w;
}
