/* Minimal self-contained PNG decoder (8-bit non-interlaced RGBA/RGB/GA/G/palette, zlib + RFC 1951 inflate + PNG filters).
 * Used for loading_kirby.png on macOS and Linux without adding a libpng/zlib/stb dependency. */
#ifndef PNG_TINY_H
#define PNG_TINY_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t pt_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

typedef struct {
    const uint8_t *src;
    size_t len, pos;
    uint32_t buf;
    int bits;
} PtBit;

static int pt_fill(PtBit *b, int n) {
    while (b->bits < n) {
        if (b->pos >= b->len) return 0;
        b->buf |= (uint32_t)b->src[b->pos++] << b->bits;
        b->bits += 8;
    }
    return 1;
}
static uint32_t pt_get(PtBit *b, int n, int *ok) {
    if (!n) return 0;
    if (!pt_fill(b, n)) { *ok = 0; return 0; }
    uint32_t v = b->buf & ((1u << n) - 1u);
    b->buf >>= n;
    b->bits -= n;
    return v;
}
static void pt_align(PtBit *b) {
    int drop = b->bits & 7;
    b->buf >>= drop;
    b->bits -= drop;
}

typedef struct {
    uint16_t count[16];
    uint16_t sym[288];
} PtHuff;

static int pt_huff_build(PtHuff *h, const uint8_t *lens, int n) {
    memset(h->count, 0, sizeof h->count);
    for (int i = 0; i < n; i++) {
        if (lens[i] > 15) return 0;
        h->count[lens[i]]++;
    }
    h->count[0] = 0;
    int left = 1;
    for (int b = 1; b <= 15; b++) {
        left = (left << 1) - h->count[b];
        if (left < 0) return 0;
    }
    uint16_t offs[16];
    offs[1] = 0;
    for (int b = 1; b < 15; b++) offs[b + 1] = (uint16_t)(offs[b] + h->count[b]);
    for (int i = 0; i < n; i++) if (lens[i]) h->sym[offs[lens[i]]++] = (uint16_t)i;
    return 1;
}
static int pt_huff_dec(PtBit *b, const PtHuff *h, int *ok) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= 15; len++) {
        if (!pt_fill(b, 1)) { *ok = 0; return -1; }
        code |= (int)(b->buf & 1u);
        b->buf >>= 1;
        b->bits -= 1;
        int cnt = h->count[len];
        if (code - cnt < first) return h->sym[index + (code - first)];
        index += cnt;
        first = (first + cnt) << 1;
        code <<= 1;
    }
    *ok = 0;
    return -1;
}

static int pt_zlib_inflate(const uint8_t *src, size_t len, uint8_t *dst, size_t dst_cap, size_t *out_len) {
    if (len < 6) return 0;
    if ((src[0] & 0x0F) != 8 || (((uint32_t)src[0] << 8) | src[1]) % 31 != 0 || (src[1] & 0x20)) return 0;
    static const uint16_t lbase[29] = {3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
    static const uint8_t lextra[29] = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
    static const uint16_t dbase[30] = {1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577};
    static const uint8_t dextra[30] = {0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13};
    static const uint8_t clord[19] = {16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15};
    PtBit b = {src + 2, len - 2, 0, 0, 0};
    size_t out = 0;
    int ok = 1, last = 0;
    PtHuff hl, hd;
    while (!last && ok) {
        last = (int)pt_get(&b, 1, &ok);
        uint32_t btype = pt_get(&b, 2, &ok);
        if (!ok) return 0;
        if (btype == 0) {
            pt_align(&b);
            if (b.pos + 4 > b.len) return 0;
            uint16_t blen = (uint16_t)(b.src[b.pos] | (b.src[b.pos + 1] << 8));
            uint16_t nlen = (uint16_t)(b.src[b.pos + 2] | (b.src[b.pos + 3] << 8));
            b.pos += 4;
            if ((uint16_t)(blen ^ nlen) != 0xFFFFu || b.pos + blen > b.len || out + blen > dst_cap) return 0;
            memcpy(dst + out, b.src + b.pos, blen);
            b.pos += blen;
            out += blen;
        } else if (btype == 1 || btype == 2) {
            if (btype == 1) {
                uint8_t ll[288], dl[32];
                for (int i = 0; i <= 143; i++) ll[i] = 8;
                for (int i = 144; i <= 255; i++) ll[i] = 9;
                for (int i = 256; i <= 279; i++) ll[i] = 7;
                for (int i = 280; i <= 287; i++) ll[i] = 8;
                for (int i = 0; i < 32; i++) dl[i] = 5;
                if (!pt_huff_build(&hl, ll, 288) || !pt_huff_build(&hd, dl, 32)) return 0;
            } else {
                int hlit = (int)pt_get(&b, 5, &ok) + 257;
                int hdist = (int)pt_get(&b, 5, &ok) + 1;
                int hclen = (int)pt_get(&b, 4, &ok) + 4;
                if (!ok || hlit > 286 || hdist > 30) return 0;
                uint8_t cl[19] = {0};
                for (int i = 0; i < hclen; i++) cl[clord[i]] = (uint8_t)pt_get(&b, 3, &ok);
                PtHuff hc;
                if (!ok || !pt_huff_build(&hc, cl, 19)) return 0;
                uint8_t lens[320] = {0};
                int idx = 0, tot = hlit + hdist;
                while (idx < tot && ok) {
                    int s = pt_huff_dec(&b, &hc, &ok);
                    if (!ok) return 0;
                    if (s < 16) lens[idx++] = (uint8_t)s;
                    else if (s == 16) {
                        if (!idx) return 0;
                        int rep = (int)pt_get(&b, 2, &ok) + 3;
                        uint8_t prev = lens[idx - 1];
                        if (idx + rep > tot) return 0;
                        while (rep--) lens[idx++] = prev;
                    } else if (s == 17) {
                        int rep = (int)pt_get(&b, 3, &ok) + 3;
                        if (idx + rep > tot) return 0;
                        while (rep--) lens[idx++] = 0;
                    } else if (s == 18) {
                        int rep = (int)pt_get(&b, 7, &ok) + 11;
                        if (idx + rep > tot) return 0;
                        while (rep--) lens[idx++] = 0;
                    } else return 0;
                }
                if (!ok || !pt_huff_build(&hl, lens, hlit) || !pt_huff_build(&hd, lens + hlit, hdist)) return 0;
            }
            for (;;) {
                int s = pt_huff_dec(&b, &hl, &ok);
                if (!ok) return 0;
                if (s < 256) {
                    if (out >= dst_cap) return 0;
                    dst[out++] = (uint8_t)s;
                } else if (s == 256) break;
                else {
                    if (s > 285) return 0;
                    int li = s - 257;
                    uint32_t mlen = lbase[li] + pt_get(&b, lextra[li], &ok);
                    int ds = pt_huff_dec(&b, &hd, &ok);
                    if (!ok || ds < 0 || ds > 29) return 0;
                    uint32_t dist = dbase[ds] + pt_get(&b, dextra[ds], &ok);
                    if (!ok || !dist || dist > out || out + mlen > dst_cap) return 0;
                    while (mlen--) { dst[out] = dst[out - dist]; out++; }
                }
            }
        } else return 0;
    }
    if (!ok) return 0;
    if (out_len) *out_len = out;
    return 1;
}

static uint8_t pt_paeth(uint8_t a, uint8_t b, uint8_t c) {
    int p = (int)a + (int)b - (int)c;
    int pa = p > (int)a ? p - (int)a : (int)a - p;
    int pb = p > (int)b ? p - (int)b : (int)b - p;
    int pc = p > (int)c ? p - (int)c : (int)c - p;
    if (pa <= pb && pa <= pc) return a;
    if (pb <= pc) return b;
    return c;
}

/* Loads an 8-bit non-interlaced PNG into a newly malloc'd RGBA8 buffer (max_w/max_h guard allocations). */
static unsigned char *png_tiny_load_rgba(const char *path, int *out_w, int *out_h, int max_w, int max_h) {
    static const uint8_t sig[8] = {137,80,78,71,13,10,26,10};
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long flen = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (flen < 33 || flen > 64 * 1024 * 1024) { fclose(f); return NULL; }
    uint8_t *file = (uint8_t *)malloc((size_t)flen);
    if (!file || fread(file, 1, (size_t)flen, f) != (size_t)flen) { free(file); fclose(f); return NULL; }
    fclose(f);
    if (memcmp(file, sig, 8) != 0) { free(file); return NULL; }

    int w = 0, h = 0, bd = 0, ct = -1, inter = 0, got_ihdr = 0;
    uint8_t plte[768] = {0}, trns[256];
    int nplte = 0, ntrns = 0;
    memset(trns, 255, sizeof trns);
    uint8_t *idat = NULL;
    size_t idat_len = 0, idat_cap = 0;
    size_t pos = 8;
    int ok = 1;
    while (pos + 12 <= (size_t)flen) {
        uint32_t clen = pt_be32(file + pos);
        const uint8_t *tag = file + pos + 4;
        const uint8_t *dat = file + pos + 8;
        if (pos + 12 + (size_t)clen > (size_t)flen) { ok = 0; break; }
        if (!memcmp(tag, "IHDR", 4)) {
            if (clen != 13) { ok = 0; break; }
            w = (int)pt_be32(dat); h = (int)pt_be32(dat + 4);
            bd = dat[8]; ct = dat[9]; inter = dat[12];
            if (w <= 0 || h <= 0 || w > max_w || h > max_h || bd != 8 || inter != 0 || dat[10] != 0 || dat[11] != 0) { ok = 0; break; }
            got_ihdr = 1;
        } else if (!memcmp(tag, "PLTE", 4)) {
            if (clen > 768 || clen % 3) { ok = 0; break; }
            memcpy(plte, dat, clen);
            nplte = (int)(clen / 3);
        } else if (!memcmp(tag, "tRNS", 4)) {
            if (ct == 3) {
                size_t cp = clen > 256 ? 256 : clen;
                memcpy(trns, dat, cp);
                ntrns = (int)cp;
            }
        } else if (!memcmp(tag, "IDAT", 4)) {
            if (idat_len + clen > idat_cap) {
                size_t nc = idat_cap ? idat_cap * 2 : 65536;
                while (nc < idat_len + clen) nc *= 2;
                uint8_t *tmp = (uint8_t *)realloc(idat, nc);
                if (!tmp) { ok = 0; break; }
                idat = tmp; idat_cap = nc;
            }
            memcpy(idat + idat_len, dat, clen);
            idat_len += clen;
        } else if (!memcmp(tag, "IEND", 4)) {
            break;
        }
        pos += 12 + (size_t)clen;
    }
    free(file);
    int bpp = ct == 6 ? 4 : ct == 2 ? 3 : ct == 4 ? 2 : (ct == 0 || ct == 3) ? 1 : 0;
    if (!ok || !got_ihdr || !idat || !bpp || (ct == 3 && !nplte)) { free(idat); return NULL; }

    size_t stride = (size_t)w * (size_t)bpp;
    size_t raw_need = (stride + 1) * (size_t)h;
    uint8_t *raw = (uint8_t *)malloc(raw_need);
    unsigned char *rgba = (unsigned char *)malloc((size_t)w * (size_t)h * 4);
    size_t raw_got = 0;
    if (!raw || !rgba || !pt_zlib_inflate(idat, idat_len, raw, raw_need, &raw_got) || raw_got != raw_need) {
        free(idat); free(raw); free(rgba); return NULL;
    }
    free(idat);

    uint8_t *prev = NULL;
    for (int y = 0; y < h; y++) {
        uint8_t *row = raw + (size_t)y * (stride + 1);
        uint8_t ft = row[0];
        uint8_t *cur = row + 1;
        if (ft == 1) {
            for (size_t i = (size_t)bpp; i < stride; i++) cur[i] = (uint8_t)(cur[i] + cur[i - bpp]);
        } else if (ft == 2) {
            if (prev) for (size_t i = 0; i < stride; i++) cur[i] = (uint8_t)(cur[i] + prev[i]);
        } else if (ft == 3) {
            for (size_t i = 0; i < stride; i++) {
                uint8_t a = i >= (size_t)bpp ? cur[i - bpp] : 0;
                uint8_t b = prev ? prev[i] : 0;
                cur[i] = (uint8_t)(cur[i] + (((int)a + (int)b) >> 1));
            }
        } else if (ft == 4) {
            for (size_t i = 0; i < stride; i++) {
                uint8_t a = i >= (size_t)bpp ? cur[i - bpp] : 0;
                uint8_t b = prev ? prev[i] : 0;
                uint8_t c = (prev && i >= (size_t)bpp) ? prev[i - bpp] : 0;
                cur[i] = (uint8_t)(cur[i] + pt_paeth(a, b, c));
            }
        } else if (ft != 0) {
            free(raw); free(rgba); return NULL;
        }
        unsigned char *dst = rgba + (size_t)y * (size_t)w * 4;
        if (ct == 6) memcpy(dst, cur, (size_t)w * 4);
        else if (ct == 2) for (int x = 0; x < w; x++) { dst[x*4+0]=cur[x*3+0]; dst[x*4+1]=cur[x*3+1]; dst[x*4+2]=cur[x*3+2]; dst[x*4+3]=255; }
        else if (ct == 4) for (int x = 0; x < w; x++) { dst[x*4+0]=dst[x*4+1]=dst[x*4+2]=cur[x*2+0]; dst[x*4+3]=cur[x*2+1]; }
        else if (ct == 0) for (int x = 0; x < w; x++) { dst[x*4+0]=dst[x*4+1]=dst[x*4+2]=cur[x]; dst[x*4+3]=255; }
        else if (ct == 3) for (int x = 0; x < w; x++) {
            int ix = cur[x];
            if (ix >= nplte) { free(raw); free(rgba); return NULL; }
            dst[x*4+0]=plte[ix*3+0]; dst[x*4+1]=plte[ix*3+1]; dst[x*4+2]=plte[ix*3+2]; dst[x*4+3]=(ix < ntrns ? trns[ix] : 255);
        }
        prev = cur;
    }
    free(raw);
    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
    return rgba;
}
#endif
