/* net_try_client.c - a player without a game, for test_direct_try.py: the game's own network code (runtime/net_relay.c as it is) and a few
 * stand-ins for the rest. Settings as the game's: SSBU_ONLINE=lobby, SSBU_ONLINE_SERVER, _CODE, _NAME, _DIRECT, SSBU_NET_SIM ...
 *   net_try_client <seconds after the other player is first heard> [seconds it waits for the other player]
 * It sends 10 datagrams of room traffic and 30 rollback pads a second to the other player of the pair (10.13.0.2 <-> 10.13.0.3), and prints a
 * line a second and one RESULT line. Never an address of the internet or of a home. */
#include "../runtime/net_relay.c"
#include "../runtime/ranked_sets.c"                    /* (Ranked sets: off here, but linked) */
#include "../runtime/net_set.c"
#include <stdarg.h>
int gfx_ranked_sets(void) { return 0; }
int os_log(const char *f, ...) { va_list a; va_start(a, f); int n = vprintf(f, a); va_end(a); return n; }

int g_game_build = -1;
int game_xver(void) { return 1; }
const char *game_build_name(void) { return "test"; }
const char *game_code(void) { return ""; }
const GfxOptions *gfx_options(void) { static GfxOptions o; return &o; }
int gfx_ini_set(const char *k, const char *v) { (void)k; (void)v; return 0; }
void menu_popup(const char *t, const char *x) { (void)t; (void)x; }
void input_mark(const char *w) { (void)w; }
void online_elo_verdict(uint64_t g, int v, int w, int r, const char *t, const uint8_t *e, int n) { }
void online_mastery_verdict(uint64_t g, const uint8_t *b, int n) { }
uint64_t online_search_fighter(void) { return 0; }
uint32_t online_rb_peer(void) { return 0; }
int rbn_started(void) { return 0; }
int rbn_delay(void) { return 0; }
int rbn_rtt_ms(void) { return -1; }
int rbn_local_player(void) { return 0; }
void rbn_stats(int *d, int *l, int *m) { *d = *l = *m = 0; }
void nnldn_listing(uint32_t s, uint32_t o, const uint8_t *i) { }
void nnldn_list_end(uint32_t s) { }
int nnldn_players(void) { return 2; }
int nnldn_has_node(uint32_t ip) { return 1; }
uint32_t nnldn_other_ip(void) { uint32_t me = net_my_ip(); return me ? me ^ 1 : 0; }
int nnldn_node_ips(uint32_t *ips, int max) { return 0; }

static volatile LONG64 t_room, t_pads, t_first, t_last, t_gap;
static void heard(volatile LONG64 *n) {
    LONG64 t = (LONG64)ms_now();
    InterlockedIncrement64(n);
    if (!t_first) t_first = t;
    else if (t - t_last > t_gap) t_gap = t - t_last;
    t_last = t;
}
void rbn_rx(const uint8_t *p, int n) { heard(&t_pads); }
void nnldn_deliver(uint32_t src, uint16_t sp, uint32_t dst, uint16_t dp, const void *d, uint32_t n) { InterlockedIncrement64(&t_room); }

int main(int argc, char **argv) {
    int secs = argc > 1 ? atoi(argv[1]) : 15, wait = argc > 2 ? atoi(argv[2]) : 20;
    uint8_t room[300] = {1}, pads[60] = {1};             /* (RB_MSG_PADS) */
    uint64_t t0 = ms_now(), line = t0;
    long long direct_at = -1;
    net_start();
    for (int i = 0;; i++) {
        uint64_t t = ms_now();
        uint32_t other = nnldn_other_ip();
        if (other) { net_rb_send(pads, sizeof pads); if (i % 3 == 0) net_send(net_my_ip(), 49152, other, 49152, room, sizeof room); }
        if (direct_at < 0 && g_npeers && fresh(&g_peers[0], t)) direct_at = (long long)(t - g_peers[0].since);
        if (t - line >= 1000) {
            line = t;
            printf("%2d s: lobby last heard %lld ms ago; out %lld by the lobby + %lld direct, not sent %lld + %lld; in: room %lld, pads %lld; test line %lld in %lld out\n", (int)((t - t0) / 1000),
                   net_lobby_heard_ms(), (long long)g_out_relay, (long long)g_out_direct, (long long)g_tx_failed_lobby, (long long)g_tx_failed,
                   (long long)t_room, (long long)t_pads, (long long)g_sim_queued, (long long)g_sim_sent);
            fflush(stdout);
        }
        if (t_first ? t - (uint64_t)t_first >= (uint64_t)secs * 1000 : t - t0 >= (uint64_t)wait * 1000) break;
        Sleep(33);
    }
    uint64_t t = ms_now();
    long long quiet = t_last ? (long long)(t - t_last) : -1;
    printf("RESULT heard=%d opened_ms=%lld direct_now=%d longest_gap_ms=%lld quiet_at_end_ms=%lld lobby_ms=%lld not_sent_lobby=%lld not_sent_players=%lld rescued=%d\n", t_first != 0, direct_at,
           g_npeers && fresh(&g_peers[0], t), (long long)(quiet > t_gap ? quiet : t_gap), quiet, net_lobby_heard_ms(), (long long)g_tx_failed_lobby, (long long)g_tx_failed, g_tried && !g_direct);
    fflush(stdout);
    return 0;
}
