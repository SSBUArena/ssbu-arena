/* One zstd frame decompressed (RFC 8878), for the few files the runtime reads out of data.arc by itself
 * (gpu_set_pictures.c). No dictionaries, and the checksum is not looked at. Everything read is checked against its
 * buffer: a damaged frame gives 0, never a write past the end. tests/test_set_pictures.py runs it against the real
 * compressor. */
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct { uint8_t sym, bits; uint16_t base; } ZrFse;
typedef struct { ZrFse t[512]; int log; } ZrTable;                   /* log -1: none yet */
typedef struct { const uint8_t *p; int64_t at; } ZrBack;             /* a stream read from its end: at, the bits left */
typedef struct {
    ZrTable ll, of, ml;
    struct { uint8_t sym, bits; } huf[1 << 11];
    int huf_log;                                                      /* 0: none yet */
    uint32_t rep[3];
    uint8_t lit[(128 << 10) + 8];
} ZrState;

static int zr_log2(uint32_t v) { int n = -1; while (v) { v >>= 1; n++; } return n; }   /* (0: -1) */

static int zr_back_open(ZrBack *b, const uint8_t *p, size_t n) {
    if (!n || !p[n - 1]) return 0;
    b->p = p; b->at = (int64_t)(n - 1) * 8 + zr_log2(p[n - 1]);
    return 1;
}
/* The next n bits (at most 32), zeros past the stream's start. Reads up to 8 bytes from their first one on: the caller's
 * buffer has 8 more after its end. */
static uint32_t zr_peek(const ZrBack *b, int n) {
    int64_t at = b->at - n;
    uint64_t v;
    if (!n || b->at <= 0) return 0;
    memcpy(&v, b->p + (at < 0 ? 0 : at >> 3), 8);
    if (at < 0) return (uint32_t)((v & ((1ull << b->at) - 1)) << -at);
    return (uint32_t)(v >> (at & 7) & ((1ull << n) - 1));
}
static uint32_t zr_take(ZrBack *b, int n) { uint32_t v = zr_peek(b, n); b->at -= n; return v; }

static int zr_fse_build(ZrTable *t, const int16_t *norm, int count, int log) {
    int size = 1 << log, high = size, pos = 0;
    uint16_t next[256];
    for (int s = 0; s < count; s++) if (norm[s] == -1) { t->t[--high].sym = (uint8_t)s; next[s] = 1; }
    for (int s = 0; s < count; s++) {
        if (norm[s] <= 0) continue;
        next[s] = (uint16_t)norm[s];
        for (int i = 0; i < norm[s]; i++) {
            t->t[pos].sym = (uint8_t)s;
            do pos = (pos + (size >> 1) + (size >> 3) + 3) & (size - 1); while (pos >= high);
        }
    }
    if (pos) return 0;
    for (int i = 0; i < size; i++) {
        uint32_t x = next[t->t[i].sym]++;
        t->t[i].bits = (uint8_t)(log - zr_log2(x));
        t->t[i].base = (uint16_t)((x << t->t[i].bits) - (uint32_t)size);
    }
    t->log = log;
    return 1;
}

static uint32_t zr_fore(const uint8_t *p, size_t n, size_t bit, int count) {   /* (bits read forwards, zeros past the end) */
    uint32_t v = 0;
    for (int i = 0; i < count; i++, bit++) if (bit / 8 < n) v |= (uint32_t)(p[bit / 8] >> (bit & 7) & 1) << i;
    return v;
}
/* A table's description at p: the bytes it takes, 0 when it is wrong. */
static size_t zr_fse_read(ZrTable *t, const uint8_t *p, size_t n, int max_log, int max_syms) {
    int16_t norm[256];
    size_t bit = 4;
    int log = (int)zr_fore(p, n, 0, 4) + 5, left = 1 << log, count = 0;
    if (!n || log > max_log) return 0;
    while (left > 0) {
        int bits = zr_log2((uint32_t)left + 1) + 1, v = (int)zr_fore(p, n, bit, bits);
        int mask = (1 << (bits - 1)) - 1, less = (1 << bits) - 1 - (left + 1);
        bit += (size_t)bits;
        if ((v & mask) < less) { bit--; v &= mask; }
        else if (v > mask) v -= less;
        if (count >= max_syms) return 0;
        norm[count++] = (int16_t)(v - 1);
        left -= v ? v - 1 : 1;
        if (v == 1)
            for (int more = 3; more == 3;) {
                more = (int)zr_fore(p, n, bit, 2);
                bit += 2;
                if (count + more > max_syms) return 0;
                for (int i = 0; i < more; i++) norm[count++] = 0;
            }
        if (bit > n * 8) return 0;
    }
    return !left && zr_fse_build(t, norm, count, log) ? (bit + 7) / 8 : 0;
}

/* The literals' Huffman table: the bytes its description takes, 0 when it is wrong. */
static size_t zr_huf_read(ZrState *z, const uint8_t *p, size_t n) {
    uint8_t w[256] = {0};
    int count = 0;
    size_t size;
    if (!n) return 0;
    if (p[0] >= 128) {
        count = p[0] - 127;
        size = 1 + (size_t)(count + 1) / 2;
        if (size > n) return 0;
        for (int i = 0; i < count; i++) w[i] = i & 1 ? p[1 + i / 2] & 15 : p[1 + i / 2] >> 4;
    } else {
        ZrTable t;
        ZrBack b;
        size = 1 + (size_t)p[0];
        if (size > n) return 0;
        size_t head = zr_fse_read(&t, p + 1, size - 1, 6, 256);
        if (!head || !zr_back_open(&b, p + 1 + head, size - 1 - head)) return 0;
        uint32_t s[2];
        s[0] = zr_take(&b, t.log); s[1] = zr_take(&b, t.log);
        if (b.at < 0) return 0;
        for (int k = 0;; k ^= 1) {   /* (two states in turn; the one left says the last weight) */
            if (count > 253) return 0;
            const ZrFse *e = &t.t[s[k]];
            w[count++] = e->sym;
            s[k] = e->base + zr_take(&b, e->bits);
            if (b.at < 0) { w[count++] = t.t[s[k ^ 1]].sym; break; }
        }
    }
    uint32_t sum = 0, at[13] = {0};
    for (int i = 0; i < count; i++) { if (w[i] > 11) return 0; if (w[i]) sum += 1u << (w[i] - 1); }
    int log = zr_log2(sum) + 1;
    if (!sum || log > 11) return 0;
    uint32_t last = (1u << log) - sum;
    if (last & (last - 1)) return 0;
    w[count++] = (uint8_t)(zr_log2(last) + 1);
    for (int i = 0; i < count; i++) if (w[i]) at[w[i] + 1] += 1u << (w[i] - 1);   /* (the lowest weights, the longest codes, first) */
    for (int k = 1; k < 13; k++) at[k] += at[k - 1];
    if (at[12] != 1u << log) return 0;
    for (int i = 0; i < count; i++)
        for (uint32_t k = w[i] ? 1u << (w[i] - 1) : 0; k; k--) {
            uint32_t to = at[w[i]]++;
            z->huf[to].sym = (uint8_t)i; z->huf[to].bits = (uint8_t)(log + 1 - w[i]);
        }
    z->huf_log = log;
    return size;
}
static int zr_huf_stream(const ZrState *z, const uint8_t *p, size_t n, uint8_t *out, size_t size) {
    ZrBack b;
    if (!zr_back_open(&b, p, n)) return 0;
    for (size_t i = 0; i < size; i++) {
        uint32_t k = zr_peek(&b, z->huf_log);
        out[i] = z->huf[k].sym;
        b.at -= z->huf[k].bits;
        if (b.at < 0) return 0;
    }
    return !b.at;
}

/* A block's literals into z->lit: the bytes they take, 0 when they are wrong. */
static size_t zr_literals(ZrState *z, const uint8_t *p, size_t n, size_t *count) {
    if (n < 1) return 0;
    int kind = p[0] & 3, form = p[0] >> 2 & 3;
    size_t head, size, packed;
    if (kind < 2) {   /* as they are; or one byte, again and again */
        head = form == 1 ? 2 : form == 3 ? 3 : 1;
        if (n < head) return 0;
        size = head == 1 ? p[0] >> 3 : head == 2 ? (size_t)(p[0] | p[1] << 8) >> 4 : (size_t)(p[0] | p[1] << 8 | p[2] << 16) >> 4;
        packed = kind ? 1 : size;
        if (size > 128 << 10 || n - head < packed) return 0;
        if (kind) memset(z->lit, p[head], size); else memcpy(z->lit, p + head, size);
        *count = size;
        return head + packed;
    }
    int bits = form < 2 ? 10 : form == 2 ? 14 : 18;
    uint64_t v = 0;
    head = form < 2 ? 3 : (size_t)form + 2;
    if (n < head) return 0;
    for (size_t i = 0; i < head; i++) v |= (uint64_t)p[i] << 8 * i;
    size = v >> 4 & ((1u << bits) - 1); packed = v >> (4 + bits) & ((1u << bits) - 1);
    if (size > 128 << 10 || n - head < packed) return 0;
    const uint8_t *in = p + head;
    size_t left = packed;
    if (kind == 2) {
        size_t table = zr_huf_read(z, in, left);
        if (!table) return 0;
        in += table; left -= table;
    } else if (!z->huf_log) return 0;
    if (!form) { if (!zr_huf_stream(z, in, left, z->lit, size)) return 0; }
    else {
        if (left < 6) return 0;
        size_t part = (size + 3) / 4, done = 0, used = 6;
        for (int i = 0; i < 4; i++) {
            size_t len = i < 3 ? (size_t)(in[2 * i] | in[2 * i + 1] << 8) : left - used, out = i < 3 ? part : size - done;
            if (used + len > left || done + out > size || !zr_huf_stream(z, in + used, len, z->lit + done, out)) return 0;
            used += len; done += out;
        }
    }
    *count = size;
    return head + packed;
}

/* One of the three tables of a block's sequences, by its mode: the bytes it takes, -1 when it is wrong. */
static int64_t zr_table(ZrTable *t, int mode, const uint8_t *p, size_t n, const int16_t *norm, int count, int log, int max_log, int max_syms) {
    if (mode == 0) return zr_fse_build(t, norm, count, log) ? 0 : -1;
    if (mode == 1) {
        if (!n || p[0] >= max_syms) return -1;
        t->t[0] = (ZrFse){.sym = p[0]}; t->log = 0;
        return 1;
    }
    if (mode == 3) return t->log < 0 ? -1 : 0;
    size_t used = zr_fse_read(t, p, n, max_log, max_syms);
    return used ? (int64_t)used : -1;
}

static int zr_block(ZrState *z, const uint8_t *p, size_t n, uint8_t *out, size_t cap, size_t *at) {
    static const int16_t LL[36] = {4, 3, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 3, 2, 1, 1, 1, 1, 1, -1, -1, -1, -1};
    static const int16_t OF[29] = {1, 1, 1, 1, 1, 1, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, -1, -1, -1, -1, -1};
    static const int16_t ML[53] = {1, 4, 3, 2, 2, 2, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
                                   1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, -1, -1, -1, -1, -1, -1, -1};
    static const uint32_t LL_BASE[20] = {16, 18, 20, 22, 24, 28, 32, 40, 48, 64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384, 32768, 65536};
    static const uint8_t LL_BITS[20] = {1, 1, 1, 1, 2, 2, 3, 3, 4, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    static const uint32_t ML_BASE[21] = {35, 37, 39, 41, 43, 47, 51, 59, 67, 83, 99, 131, 259, 515, 1027, 2051, 4099, 8195, 16387, 32771, 65539};
    static const uint8_t ML_BITS[21] = {1, 1, 1, 1, 2, 2, 3, 3, 4, 4, 5, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    size_t lits = 0, used = zr_literals(z, p, n, &lits), lit = 0, o = *at;
    if (!used || used >= n) return 0;
    p += used; n -= used;
    uint32_t count = p[0];
    size_t head = 1;
    if (count == 255) { if (n < 3) return 0; count = (uint32_t)(p[1] | p[2] << 8) + 0x7F00; head = 3; }
    else if (count >= 128) { if (n < 2) return 0; count = ((count - 128) << 8) + p[1]; head = 2; }
    if (count) {
        if (n < head + 1) return 0;
        int modes = p[head++];
        ZrBack b;
        for (int k = 0; k < 3; k++) {
            int mode = modes >> (6 - 2 * k) & 3;
            int64_t took = k == 0 ? zr_table(&z->ll, mode, p + head, n - head, LL, 36, 6, 9, 36)
                         : k == 1 ? zr_table(&z->of, mode, p + head, n - head, OF, 29, 5, 8, 32)
                                  : zr_table(&z->ml, mode, p + head, n - head, ML, 53, 6, 9, 53);
            if (took < 0) return 0;
            head += (size_t)took;
        }
        if (!zr_back_open(&b, p + head, n - head)) return 0;
        uint32_t ls = zr_take(&b, z->ll.log), os = zr_take(&b, z->of.log), ms = zr_take(&b, z->ml.log);
        for (uint32_t i = 0; i < count; i++) {
            const ZrFse *l = &z->ll.t[ls], *f = &z->of.t[os], *m = &z->ml.t[ms];
            uint32_t value = (1u << f->sym) + zr_take(&b, f->sym);
            size_t match = m->sym < 32 ? m->sym + 3u : ML_BASE[m->sym - 32] + zr_take(&b, ML_BITS[m->sym - 32]);
            size_t run = l->sym < 16 ? l->sym : LL_BASE[l->sym - 16] + zr_take(&b, LL_BITS[l->sym - 16]);
            uint32_t off;
            if (value > 3) { off = value - 3; z->rep[2] = z->rep[1]; z->rep[1] = z->rep[0]; z->rep[0] = off; }
            else {
                uint32_t k = value - 1 + (run == 0);
                off = k < 3 ? z->rep[k] : z->rep[0] - 1;
                if (k > 1) z->rep[2] = z->rep[1];
                if (k > 0) z->rep[1] = z->rep[0];
                z->rep[0] = off;
            }
            if (i + 1 < count) {
                ls = l->base + zr_take(&b, l->bits);
                ms = m->base + zr_take(&b, m->bits);
                os = f->base + zr_take(&b, f->bits);
            }
            if (b.at < 0 || run > lits - lit || run > cap - o || match > cap - o - run || !off || off > o + run) return 0;
            memcpy(out + o, z->lit + lit, run);
            o += run; lit += run;
            if (off >= match) memcpy(out + o, out + o - off, match);
            else for (size_t k = 0; k < match; k++) out[o + k] = out[o + k - off];
            o += match;
        }
        if (b.at) return 0;
    } else if (n != head) return 0;
    if (lits - lit > cap - o) return 0;
    memcpy(out + o, z->lit + lit, lits - lit);
    *at = o + (lits - lit);
    return 1;
}

/* The frame at in (n bytes, with 8 more readable after them) into out, whose size it must have. 1 done, 0 not. */
static int zstd_read(const uint8_t *in, size_t n, uint8_t *out, size_t size) {
    static const uint8_t DICT[4] = {0, 1, 2, 4}, LENGTH[4] = {0, 2, 4, 8};
    size_t at = 0, p;
    if (n < 6 || memcmp(in, "\x28\xB5\x2F\xFD", 4)) return 0;
    int single = in[4] >> 5 & 1;
    if (DICT[in[4] & 3]) return 0;
    p = 5 + (size_t)!single + (in[4] >> 6 ? LENGTH[in[4] >> 6] : (size_t)single);
    ZrState *z = malloc(sizeof *z);
    if (!z) return 0;
    z->ll.log = z->of.log = z->ml.log = -1; z->huf_log = 0;
    z->rep[0] = 1; z->rep[1] = 4; z->rep[2] = 8;
    int ok = 0;
    for (int last = 0; !last;) {
        if (p > n || n - p < 3) break;
        uint32_t head = in[p] | (uint32_t)in[p + 1] << 8 | (uint32_t)in[p + 2] << 16;
        size_t len = head >> 3, kind = head >> 1 & 3;
        last = head & 1;
        p += 3;
        if (kind == 3 || n - p < (kind == 1 ? 1 : len)) break;
        if (kind < 2) {
            if (len > size - at) break;
            if (kind) memset(out + at, in[p], len); else memcpy(out + at, in + p, len);
            at += len;
        } else if (!zr_block(z, in + p, len, out, size, &at)) break;
        p += kind == 1 ? 1 : len;
        if (last) ok = at == size;
    }
    free(z);
    return ok;
}
