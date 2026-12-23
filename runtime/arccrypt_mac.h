/* arccrypt_mac.h - bytes of an OpenSmash Ultimate install that are still the game's own encrypted ones (included by arclink.c,
 * macOS only). Contains nothing of the game and no key.
 *
 * On a Mac, OpenSmash's installer makes no decrypted copy (14 GB) of the base game: its romfs.crypt lists what bytes of the
 * player's own file are encrypted, one line each: "<file>\t<from>\t<to>\t<nca>\t<key>\t<counter>": file bytes [from, to) are
 * AES-128-CTR, the counter block of a byte being <counter> (8 bytes), then (offset - <nca>) / 16, big-endian. Read with Arm's
 * AES instructions, which every Apple silicon processor has. The reading is OpenSmash's own (its runtime/hle_fs.c). */
#include <arm_neon.h>
#include <sys/stat.h>

int plat_handle_fd(HANDLE h);

#define ARC_CRYPT_MAX 16
typedef struct { uint64_t from, to, nca; uint32_t src; uint8_t rk[11][16], ctr[8]; } ArcCrypt;
static ArcCrypt g_arc_crypt[ARC_CRYPT_MAX];
static int g_arc_crypt_n;

/* aese is the round key's xor, then the bytes' substitution and the rows' shift; four equal columns leave the substitution alone */
static void arc_aes_key(uint8_t rk[11][16]) {
    for (int i = 1, rcon = 1; i < 11; i++, rcon = rcon << 1 ^ (rcon >> 7) * 0x11B) {
        uint32_t w[4], t;
        memcpy(w, rk[i - 1], 16);
        t = vgetq_lane_u32(vreinterpretq_u32_u8(vaeseq_u8(vreinterpretq_u8_u32(vdupq_n_u32(w[3])), vdupq_n_u8(0))), 0);
        w[0] ^= (t >> 8 | t << 24) ^ (uint32_t)rcon;
        w[1] ^= w[0]; w[2] ^= w[1]; w[3] ^= w[2];
        memcpy(rk[i], w, 16);
    }
}
static inline uint8x16_t arc_aes_counter(uint8x16_t iv, uint64_t block) {
    return vreinterpretq_u8_u64(vsetq_lane_u64(__builtin_bswap64(block), vreinterpretq_u64_u8(iv), 1));
}
/* p[0..n): the bytes at offset pos of the NCA, decrypted in place */
static void arc_aes_ctr(const ArcCrypt *c, uint64_t pos, uint8_t *p, uint64_t n) {
    uint8x16_t rk[11], iv = vcombine_u8(vld1_u8(c->ctr), vdup_n_u8(0));
    for (int i = 0; i < 11; i++) rk[i] = vld1q_u8(c->rk[i]);
    uint64_t block = pos >> 4;
    uint32_t skip = (uint32_t)(pos & 15);
    while (n) {
        if (!skip && n >= 64) {                         /* four blocks at a time: their rounds run side by side */
            uint8x16_t s0 = arc_aes_counter(iv, block), s1 = arc_aes_counter(iv, block + 1);
            uint8x16_t s2 = arc_aes_counter(iv, block + 2), s3 = arc_aes_counter(iv, block + 3);
            for (int i = 0; i < 9; i++) {
                s0 = vaesmcq_u8(vaeseq_u8(s0, rk[i])); s1 = vaesmcq_u8(vaeseq_u8(s1, rk[i]));
                s2 = vaesmcq_u8(vaeseq_u8(s2, rk[i])); s3 = vaesmcq_u8(vaeseq_u8(s3, rk[i]));
            }
            s0 = veorq_u8(vaeseq_u8(s0, rk[9]), rk[10]); s1 = veorq_u8(vaeseq_u8(s1, rk[9]), rk[10]);
            s2 = veorq_u8(vaeseq_u8(s2, rk[9]), rk[10]); s3 = veorq_u8(vaeseq_u8(s3, rk[9]), rk[10]);
            vst1q_u8(p, veorq_u8(vld1q_u8(p), s0)); vst1q_u8(p + 16, veorq_u8(vld1q_u8(p + 16), s1));
            vst1q_u8(p + 32, veorq_u8(vld1q_u8(p + 32), s2)); vst1q_u8(p + 48, veorq_u8(vld1q_u8(p + 48), s3));
            p += 64; n -= 64; block += 4;
            continue;
        }
        uint8x16_t s = arc_aes_counter(iv, block);
        for (int i = 0; i < 9; i++) s = vaesmcq_u8(vaeseq_u8(s, rk[i]));
        uint8_t ks[16];
        vst1q_u8(ks, veorq_u8(vaeseq_u8(s, rk[9]), rk[10]));
        uint32_t m = 16 - skip < n ? 16 - skip : (uint32_t)n;
        for (uint32_t i = 0; i < m; i++) p[i] ^= ks[skip + i];
        p += m; n -= m; skip = 0; block++;
    }
}
/* p[0..n) as read from source src at offset off: what is encrypted of it, decrypted */
static void arc_crypt_apply(uint32_t src, uint64_t off, uint8_t *p, uint64_t n) {
    for (int i = 0; i < g_arc_crypt_n; i++) {
        const ArcCrypt *c = &g_arc_crypt[i];
        uint64_t lo = off > c->from ? off : c->from, hi = off + n < c->to ? off + n : c->to;
        if (c->src == src && lo < hi) arc_aes_ctr(c, lo - c->nca, p + (lo - off), hi - lo);
    }
}
static int arc_hex(const char *s, uint8_t *out, int n) {
    for (int i = 0; i < n; i++) { unsigned v; if (sscanf(s + 2 * i, "%2x", &v) != 1) return 0; out[i] = (uint8_t)v; }
    return 1;
}
/* romfs.crypt's lines about the sources names[0..n): how many, or -1 when the file cannot be read as one */
static int arc_crypt_load(const char *path, char names[][MAX_PATH * 2], uint32_t n) {
    char line[2048];
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    g_arc_crypt_n = 0;
    while (fgets(line, sizeof line, f)) {
        char *tab = strchr(line, '\t'), key[40], ctr[24];
        unsigned long long from, to, nca;
        if (!tab) continue;
        *tab = 0;
        if (sscanf(tab + 1, "%llu\t%llu\t%llu\t%32s\t%16s", &from, &to, &nca, key, ctr) != 5 || strlen(key) != 32 || strlen(ctr) != 16 || nca > from) continue;
        for (uint32_t s = 0; s < n; s++) {
            if (_stricmp(names[s], line)) continue;
            ArcCrypt *c = &g_arc_crypt[g_arc_crypt_n];
            if (g_arc_crypt_n == ARC_CRYPT_MAX || !arc_hex(key, c->rk[0], 16) || !arc_hex(ctr, c->ctr, 8)) { fclose(f); return -1; }
            c->from = from; c->to = to; c->nca = nca; c->src = s;
            arc_aes_key(c->rk);
            g_arc_crypt_n++;
        }
    }
    fclose(f);
    memset(line, 0, sizeof line);
    return g_arc_crypt_n;
}
