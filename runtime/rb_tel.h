/* rb_tel.h - (10/12, feat/rb-delay-telemetry) one telemetry line per online rollback match, for tuning the Auto input delay
 * with real data. Game-free and Windows-free (rb_net.c includes it; tests/test_rb_tel.c tests it alone). No game content.
 *
 * The game (rb_net.c rbn_tel_write, called by rb_rollback.c at the end of every rollback match) appends ONE JSON line per match to
 * build\work\rb_matches.jsonl (SSBU_RB_TELEMETRY_FILE overrides the path, SSBU_RB_TELEMETRY=0 writes nothing; the file stops
 * growing at 256 KB). The launcher sends the lines when the game has closed (one RPC call for all of them, rb_match_add, signed in
 * and telemetry on) and deletes the file. Nothing about the player: no name, account, address, room code, fighter or stage.
 *
 * The key number is the TRANSIT of each of the other player's pads: x = (this game's frame when the pad arrived) - (the frame
 * the other game was on when it made it) = arrival frame - (pad frame - delay). It does not depend on the delay (both clocks are
 * kept together by the time sync), so for ANY delay D a pad is late (its frame already simulated on a guess) when x >= D + c,
 * with c read from this match's own data ("late" histogram vs the delay played). Four histograms of x (bins x = -4 .. 27):
 *   all   every pad received (first copy)
 *   chg   the pads that differ from the pad of the frame before (a late one of these is a wrong guess = a rollback)
 *   late  the pads that came after their frame was simulated on a guess (at the delay played)
 *   miss  of those, the guess was wrong (rollbacks were made for them)
 * Offline (tools/rb_delay_sim.py): rollbacks(D) ~ sum of chg[x] for x >= D + c, frames again(D) ~ sum of chg[x] * (x - D - c + 1).
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef RB_TEL_H
#define RB_TEL_H
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define RBT_LO (-4)                                     /* the first bin's transit (frames) */
#define RBT_NB 32                                       /* bins: transit -4 .. 27 (the ends take everything beyond) */
#define RBT_RTT_MS 1000                                 /* in-match round trips: 1 ms bins 0..999 (more: the last) */
#define RBT_DEPTH 9                                     /* rollback depth histogram: [0] unused, 1..7, [8] = 8 and more */
#define RBT_FILE_MAX (256 * 1024)

typedef struct {
    uint32_t all[RBT_NB], chg[RBT_NB], late[RBT_NB], miss[RBT_NB];
    uint32_t rtt[RBT_RTT_MS]; uint32_t rtt_n; int rtt_lo, rtt_hi;      /* round trips measured during the match */
} RbTelHist;

/* the delay side of the match, filled at its start (rb_net.c) */
typedef struct {
    int played;                                         /* the input delay the match ran with (frames) */
    int setting;                                        /* 1 Auto, 2 fixed by the player, 0 the old built-in rule (no setting) */
    int fixed;                                          /* the fixed value chosen (setting 2), else -1 */
    int wish;                                           /* this game's wish sent in the handshake (-1: none) */
    int auto_would;                                     /* what Auto would choose here from the pre-match pings (-1: no pings) */
    int rule;                                           /* (12/12) the Auto rule: 5 = v5 (v4 + this PC's rollback cost), else v4 */
    int agreed;                                         /* 1: both games agreed one delay in the handshake */
    int peer_wish, peer_auto;                           /* (host only) the other game's wish and whether it is Auto (-1: not known) */
    int pre_n; double pre_p50, pre_p90;                 /* the pre-match round trips the Auto rule looked at (ms; -1 none) */
    int lockd, peer_lockd, noring, peer_noring;         /* the PADS mode bytes (lock_delay: NOT the delay played) */
} RbTelDelay;

/* the rollback side, filled at the end (rb_rollback.c) */
typedef struct {
    long long real_frames, rollbacks, frames_again, impossible, stalls; double stall_ms;
    long long depth[RBT_DEPTH];
    double gap_p50, gap_p99, gap_max; long long gaps_over_25, gaps_over_50, gaps_n;      /* time between real passes (ms): stutters */
    double work_rb_p50, work_rb_p99, work_rb_over_pct; long long work_rb_n;             /* work of a tick with a rollback (ms) */
    long long desyncs, desync_first, padcheck_bad;
} RbTelRb;

static int rbt_bin(int x) { int b = x - RBT_LO; return b < 0 ? 0 : b >= RBT_NB ? RBT_NB - 1 : b; }
/* one pad of the other player, first copy: x its transit (frames), chg it differs from the frame before, late its frame ran on a
 * guess, miss the guess was wrong. In the line only the bins from the first to the last one used are written ("lo" = the first one's
 * transit): a match at a steady ping uses 4-8 of them. */
static void rbt_pad(RbTelHist *h, int x, int chg, int late, int miss) {
    int b = rbt_bin(x);
    h->all[b]++; if (chg) h->chg[b]++; if (late) h->late[b]++; if (miss) h->miss[b]++;
}
static void rbt_rtt(RbTelHist *h, long rtt_us) {
    if (rtt_us < 0) return;
    int ms = (int)((rtt_us + 500) / 1000); if (ms >= RBT_RTT_MS) ms = RBT_RTT_MS - 1;
    h->rtt[ms]++;
    if (!h->rtt_n || ms < h->rtt_lo) h->rtt_lo = ms;
    if (!h->rtt_n || ms > h->rtt_hi) h->rtt_hi = ms;
    h->rtt_n++;
}
/* the q-quantile (nearest rank) of the round trips in ms, -1 if none */
static int rbt_rtt_q(const RbTelHist *h, double q) {
    if (!h->rtt_n) return -1;
    uint64_t want = (uint64_t)(q * (double)h->rtt_n + 0.999999); if (want < 1) want = 1;
    uint64_t c = 0;
    for (int i = 0; i < RBT_RTT_MS; i++) { c += h->rtt[i]; if (c >= want) return i; }
    return RBT_RTT_MS - 1;
}
/* the q-quantile (nearest rank) of n floats (v is sorted in place); -1 if n < 1 */
static int rbt_cmpf(const void *a, const void *b) { float x = *(const float *)a, y = *(const float *)b; return x < y ? -1 : x > y; }
static double rbt_fq(float *v, long long n, double q) {
    if (n < 1) return -1;
    long long r = (long long)(q * (double)n + 0.999999); if (r < 1) r = 1; if (r > n) r = n;
    return v[r - 1];
}
static size_t rbt_arr(char *o, size_t on, const char *name, const uint32_t *a, int n) {
    size_t k = (size_t)snprintf(o, on, ",\"%s\":[", name);
    for (int i = 0; i < n && k < on; i++) k += (size_t)snprintf(o + k, on - k, "%s%u", i ? "," : "", a[i]);
    if (k < on) k += (size_t)snprintf(o + k, on - k, "]");
    return k;
}
static void rbt_num(char *o, size_t on, double v, int dec) { if (v < 0) snprintf(o, on, "null"); else snprintf(o, on, "%.*f", dec, v); }
static void rbt_int(char *o, size_t on, long long v) { if (v < 0) snprintf(o, on, "null"); else snprintf(o, on, "%lld", v); }

/* the JSON line (with '\n') into o; returns its length (0: did not fit). mid = the agreed match id (0: none), player 1 = the
 * handshake's host, mode a short word, secs the match's wall time. */
static size_t rbt_line(char *o, size_t on, uint32_t mid, int match_n, int player, const char *mode, double secs,
                       const RbTelDelay *d, const RbTelHist *h, const RbTelRb *r) {
    char a[8][32]; size_t k = 0;
    if (on < 4096) return 0;                            /* (the fixed part is about 1.5 KB: every field fits) */
    k += (size_t)snprintf(o + k, on - k, "{\"v\":1,\"kind\":\"rb_match\"");
    if (mid) k += (size_t)snprintf(o + k, on - k, ",\"mid\":\"%08x\"", (unsigned)mid); else k += (size_t)snprintf(o + k, on - k, ",\"mid\":null");
    k += (size_t)snprintf(o + k, on - k, ",\"match_n\":%d,\"player\":%d,\"mode\":\"%s\",\"secs\":%.1f", match_n, player, mode ? mode : "rb", secs < 0 ? 0 : secs);
    rbt_int(a[0], 32, d->fixed); rbt_int(a[1], 32, d->wish); rbt_int(a[2], 32, d->auto_would); rbt_int(a[3], 32, d->peer_wish); rbt_int(a[4], 32, d->peer_auto);
    rbt_num(a[5], 32, d->pre_p50, 1); rbt_num(a[6], 32, d->pre_p90, 1);
    k += (size_t)snprintf(o + k, on - k, ",\"delay\":{\"played\":%d,\"setting\":\"%s\",\"fixed\":%s,\"wish\":%s,\"auto_would\":%s,\"agreed\":%d,\"peer_wish\":%s,\"peer_auto\":%s,\"rule\":\"v%d\"}",
                          d->played, d->setting == 1 ? "auto" : d->setting == 2 ? "fixed" : "builtin", a[0], a[1], a[2], d->agreed ? 1 : 0, a[3], a[4], d->rule == 5 ? 5 : 4);
    k += (size_t)snprintf(o + k, on - k, ",\"pre_rtt\":{\"n\":%d,\"p50\":%s,\"p90\":%s}", d->pre_n, a[5], a[6]);
    rbt_int(a[0], 32, d->lockd); rbt_int(a[1], 32, d->peer_lockd);
    k += (size_t)snprintf(o + k, on - k, ",\"lockd\":[%s,%s],\"noring\":[%d,%d]", a[0], a[1], d->noring ? 1 : 0, d->peer_noring ? 1 : 0);
    rbt_int(a[0], 32, rbt_rtt_q(h, 0.5)); rbt_int(a[1], 32, rbt_rtt_q(h, 0.9)); rbt_int(a[2], 32, rbt_rtt_q(h, 0.99));
    rbt_int(a[3], 32, h->rtt_n ? h->rtt_lo : -1); rbt_int(a[4], 32, h->rtt_n ? h->rtt_hi : -1);
    k += (size_t)snprintf(o + k, on - k, ",\"rtt\":{\"n\":%u,\"p50\":%s,\"p90\":%s,\"p99\":%s,\"min\":%s,\"max\":%s}", h->rtt_n, a[0], a[1], a[2], a[3], a[4]);
    k += (size_t)snprintf(o + k, on - k, ",\"frames\":%lld,\"rb\":{\"n\":%lld,\"frames_again\":%lld,\"again_pct\":%.2f,\"impossible\":%lld,\"stalls\":%lld,\"stall_ms\":%.0f,\"depth\":[",
                          r->real_frames, r->rollbacks, r->frames_again, r->real_frames > 0 ? 100.0 * (double)r->frames_again / (double)r->real_frames : 0.0, r->impossible, r->stalls, r->stall_ms);
    for (int i = 1; i < RBT_DEPTH && k < on; i++) k += (size_t)snprintf(o + k, on - k, "%s%lld", i > 1 ? "," : "", r->depth[i]);
    if (k < on) k += (size_t)snprintf(o + k, on - k, "]}");
    rbt_num(a[0], 32, r->gap_p50, 2); rbt_num(a[1], 32, r->gap_p99, 2); rbt_num(a[2], 32, r->gap_max, 1);
    rbt_num(a[3], 32, r->work_rb_p50, 2); rbt_num(a[4], 32, r->work_rb_p99, 2); rbt_num(a[5], 32, r->work_rb_n > 0 ? r->work_rb_over_pct : -1, 2);
    if (k < on) k += (size_t)snprintf(o + k, on - k, ",\"ticks\":{\"n\":%lld,\"gap_p50\":%s,\"gap_p99\":%s,\"gap_max\":%s,\"over_25\":%lld,\"over_50\":%lld,\"rb_n\":%lld,\"rb_work_p50\":%s,\"rb_work_p99\":%s,\"rb_over_pct\":%s}",
                                  r->gaps_n, a[0], a[1], a[2], r->gaps_over_25, r->gaps_over_50, r->work_rb_n, a[3], a[4], a[5]);
    rbt_int(a[0], 32, r->desyncs ? r->desync_first : -1);
    if (k < on) k += (size_t)snprintf(o + k, on - k, ",\"desync\":{\"n\":%lld,\"first\":%s},\"padcheck_bad\":%lld", r->desyncs, a[0], r->padcheck_bad);
    int b0 = RBT_NB, b1 = -1;                           /* only the bins in use (lo = the transit of the first one written) */
    for (int i = 0; i < RBT_NB; i++) if (h->all[i] | h->chg[i] | h->late[i] | h->miss[i]) { if (b0 == RBT_NB) b0 = i; b1 = i; }
    if (b1 < 0) b0 = 0;
    if (k < on) k += (size_t)snprintf(o + k, on - k, ",\"late\":{\"lo\":%d", RBT_LO + b0);
    if (k < on) k += rbt_arr(o + k, on - k, "all", h->all + b0, b1 - b0 + 1);
    if (k < on) k += rbt_arr(o + k, on - k, "chg", h->chg + b0, b1 - b0 + 1);
    if (k < on) k += rbt_arr(o + k, on - k, "late", h->late + b0, b1 - b0 + 1);
    if (k < on) k += rbt_arr(o + k, on - k, "miss", h->miss + b0, b1 - b0 + 1);
    if (k + 3 >= on) return 0;
    o[k++] = '}'; o[k++] = '}'; o[k++] = '\n'; o[k] = 0;
    return k;
}
#endif
