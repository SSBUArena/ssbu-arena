/* Online play is not in the Linux build yet (net_relay.c uses Winsock extensions and COM UPnP; tools/lifter/build.py
 * leaves it out there). These are the net_relay.h functions nnldn.c calls, answering as with SSBU_ONLINE unset:
 * net_online() is 0, so nnldn_register() registers nothing and the game's Local Wireless stays the offline console's. */
#include <stdint.h>
#include <string.h>
#include "net_relay.h"

int net_online(void) { return 0; }
void net_no_sdk(void) {}
const char *net_off_why(void) { return 0; }
int net_mode(void) { return 0; }
int net_log_level(void) { return 0; }
void net_start(void) {}
uint32_t net_my_ip(void) { return 0; }
int net_rb_no_destination(void) { return 0; }      /* (R3 pub1) rb_net.c's notice */
const char *net_reject_text(void) { return 0; }    /* net_relay.c */
int net_rb_ready(void) { return 0; }                /* rb_net.c (rollback over the network: off without online play) */
int net_rb_send(const void *p, int n) { (void)p; (void)n; return 0; }
int net_lobby_gone(void) { return 0; }
long long net_lobby_heard_ms(void) { return -1; }
double net_link_heard_ms(void) { return -1; }       /* (gpu_set.c, Ranked sets) */
void net_closing(void) {}
long long net_game_heard_at(void) { return 0; }      /* (rb_net.c SSBU_QUIT_NOTICE) */      /* (rb_net.c SSBU_QUIT_NOTICE) */
void net_list_rooms(uint32_t seq) { (void)seq; }
void net_send(uint32_t src, uint16_t sport, uint32_t dst, uint16_t dport, const void *data, uint32_t len) {
    (void)src; (void)sport; (void)dst; (void)dport; (void)data; (void)len;
}
int net_room_refusal(uint32_t host, char *why, size_t n) { (void)host; (void)why; (void)n; return 0; }
int net_room_full(uint32_t host, int *players, int *most, int *cause) { (void)host; (void)players; (void)most; (void)cause; return 0; }
/* the settings menu (menu.cpp: the Online pages, the stats overlay): what the online code answers when it is off */
const char *net_room_code(void) { return ""; }
const char *net_region_text(void) { return ""; }
int net_region_measure(int *ms) { (void)ms; return 0; }
const char *net_lan_code(void) { return ""; }
const char *net_upnp_result(void) { return ""; }
#include "net_stats.h"
void net_stats_get(NetStats *o) { memset(o, 0, sizeof *o); o->state = NET_OFFLINE; o->ping_ms = -1; }
int net_rooms_get(NetRoom *out, int max, int *state) { (void)out; (void)max; if (state) *state = 0; return 0; }
const char *net_build_id(void) { return ""; }
const char *net_mods_text(void) { return "none"; }
uint32_t net_match_host(void) { return 0; }
void net_match_find(void) {}
void net_match_find_rb(void) {}
void net_match_cancel(void) {}
void net_match_get(NetMatch *o) { memset(o, 0, sizeof *o); o->state = MM_OFFLINE; o->players = o->searching = o->code_players = -1; }
int net_ping_match(void) { return 0; }
int net_ping_steady(void) { return 1; }
int net_ping_overlay(int *ms, int max) { (void)ms; (void)max; return 0; }      /* no online play in this build */
int net_ping_delay(void) { return 0; }
int net_ping_on(void) { return 0; }
void net_ping_set(int on) { (void)on; }
int net_maxping(void) { return 0; }
void net_maxping_set(int v) { (void)v; }
int net_seek_again(int done) { (void)done; return 0; }
void net_left_say(void) {}
int net_maxping_text(char *out, size_t n) { (void)out; (void)n; return 0; }
void net_ranked_result(const uint8_t *body, int n, uint64_t gid) { (void)body; (void)n; (void)gid; }      /* (0.2.53) no online play: no ranked result */
void net_room_result(const uint8_t *body, int n, uint64_t gid) { (void)body; (void)n; (void)gid; }      /* (0.2.58) no online play: no room result */
int net_lobby_ticket(char *out, size_t n) { (void)out; (void)n; return 0; }      /* (nnonline.c) no lobby pass */
int net_lobby_real(uint32_t *ip, uint16_t *port) { (void)ip; (void)port; return 0; }      /* (nnonline.c) the lobby is not known */
int net_ranked_rules(uint32_t hash, int path, int version, int flags, int wait_ms, char *text, int tn) {      /* (ranked_rule.c) -2: not connected */
    (void)hash; (void)path; (void)version; (void)flags; (void)wait_ms; if (text && tn) text[0] = 0; return -2;
}
uint32_t net_rb_match_peer(void) { return 0; }      /* (0.2.89 norb, rb_net.c) */
long long net_rb_rx_other(void) { return 0; }
void net_game_cut(uint32_t ip, int ms) { (void)ip; (void)ms; }
