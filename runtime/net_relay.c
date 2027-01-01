/* Online play: the client side of the lobby protocol, and direct player-to-player paths (see net_relay.h).
 * Adapted from SNO2207/WindowSmash (runtime/net_relay.c: lobby client, UDP hole punching, relay fallback), used with
 * the author's permission. Our own code and our own wire protocol; no UPnP and no in-game relay (yet).
 *
 * Wire protocol "SU" version 1, UDP, every field big-endian; each packet starts 'S' 'U' 1 <type>:
 *   1 JOIN     client: nonce u64, code[32], name[32], build[40], lan address u32, lan port u16, flags u8 (1: direct ok)
 *   2 WELCOME  lobby:  nonce u64, virtual address u32, cookie u64
 *   3 REJECT   lobby:  nonce u64, text[64]
 *   4 PING     client: cookie u64, time u64, direct paths u8                   (every second: also keeps NAT mappings open)
 *   5 PONG     lobby:  time u64, players u16, rooms u16
 *   6 DATA     both:   source u32, destination u32, source port u16, destination port u16, payload
 *   7 LEAVE    client: cookie u64
 *   8 LIST     client: cookie u64, seq u32                                      (nn::ldn::Scan: the lobby's rooms)
 *   9 LISTING  lobby:  seq u32, host address u32, NetworkInfo[0x480]            (up to 24, best first)
 *  10 LIST_END lobby:  seq u32, count u8
 *  11 PEERS    lobby:  version u32, count u8, count x (address u32, name[32], public ip u32, port u16, lan ip u32,
 *                      port u16, secret u64)           (the other players of this player's room that allow direct paths)
 *  12 PUNCH    player: secret u64, from u32, to u32, ack u8, nonce u64          (straight to another player)
 *  13 DIRECT   player: secret u64, then a DATA body                             (the same)
 *  14 BCAST    client: count u8, count x address u32, then a DATA body          (a broadcast; the lobby leaves out the
 *                      players listed: this player reached them directly)
 * O1 (2026-10-20, plan\phases\O1_room_browser.md): additions an older lobby or game simply ignores.
 *   JOIN may end with 'M' 'S' + a mod-set block: count u8, count x (hash u32, length u8, name[length])  (this game's mods)
 *   LIST may end with flags u8: 1 = also the rooms of OTHER builds of this lobby code; each LISTING then ends with the
 *        room host's build[40] (the game shows those rooms too; joining one is refused here, net_room_refusal)
 *  17 ROOMS     client: cookie u64, seq u32                                      (the room browser: every room of this code)
 *  18 ROOM_INFO lobby:  seq u32, host address u32, players u8, most u8, flags u8 (1 open, 2 yours, 4 mods known),
 *                       host name[32], build[40], mod-set block                  (up to 32, joinable first)
 *  19 ROOMS_END lobby:  seq u32, count u8
 * O2 (2026-10-21, plan\phases\O2_matchmaking.md): matchmaking, "Find an opponent" (F1 > Online). An older lobby ignores
 * MATCH (the game then says "older lobby"); an older game never sends it and is never matched.
 *  20 MATCH       client: cookie u64, op u8 (1 search: sent again every 2 s while searching or matched; 0 cancel), search id u32
 *  21 MATCH_STATE lobby:  search id u32, state u8 (0 idle, 1 searching, 2 matched, 3 timeout, 4 the other cancelled or left,
 *                         5 both in one room, 6 expired), role u8 (1 you host, 2 you join), flags u8 (1 the host's room is
 *                         open), the other player's address u32, its name[32], players searching u16, players u16 (both of
 *                         this build and code), seconds waited u16
 *   PONG may end with: players searching u16 (this build and code), players u16 (every build of this code)
 * R3 net3 (lobby 1.4): MATCH op 2 = a search for a ROLLBACK match (rb_net.c: Smash versus with rollback on, no room code, no
 * Local Wireless room): paired only with another op 2 search, the one that waited longer is player 1 (role 1); the lobby
 * says TOGETHER once it relayed rollback messages both ways between the two. An older lobby ignores op 2 (= older lobby).
 * The build id is "ssbu-recomp-ldn1-<game version>" plus "+m<8 hex>" when mods are loaded (the hash of the mod set):
 * the lobby keeps parting players by build and code, so different versions or mod sets never share a room.
 * The lobby gives every player its own virtual address and relays a Local Wireless room's datagrams between that room's
 * players only. nnldn.c's own messages (port 65511) always go through the lobby: it is the judge of who is in which room.
 *
 * Configuration (environment first, then graphics.ini keys; nothing is written):
 *   SSBU_ONLINE=1 | <host:port>      online_server = <host:port>      the lobby (default 127.0.0.1:39500); 0/off = off
 *   SSBU_ONLINE_NAME                 online_name                      name in the lobby's log (default Player-xxxx)
 *   SSBU_ONLINE_CODE                 online_code                      lobby code: only players with the same code meet
 *   SSBU_ONLINE_DIRECT=0             rooms_direct = off               "Always use the relay" (launcher, Settings > Online): every
 *                                                                     datagram goes through the lobby, no player learns this
 *                                                                     one's internet address nor this one another's, and datagrams
 *                                                                     that do not come from the lobby are dropped. No key: the same,
 *                                                                     the player was not told yet that the others see the address
 *                                                                     (who tells them writes the key with the answer: the launcher,
 *                                                                     OpenSmash's Ranked card, the F1 menu). (online_direct, written
 *                                                                     by older menus without a question, is not read.)
 *   SSBU_ONLINE_DIRECT=1             rooms_direct = on                (2026-12-29) the players of one Local Wireless
 *                                                                     room play straight to each other when the lobby introduces
 *                                                                     them and their routers let them, rollback included; Online
 *                                                                     Matchmaking and Ranked always go through the lobby
 *   SSBU_ONLINE_PORT=<n>             local UDP port (default: any)
 *   SSBU_ONLINE_LOG=0..3             log level (default 1)
 *   SSBU_ONLINE_BUILD                build id override (players of different builds never meet) */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h>
#include <windows.h>
#include <wincrypt.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <ctype.h>
#include "net_relay.h"
#include "net_stats.h"
#include "gfx_options.h"
#include "net_set.h"          /* Ranked in best-of-3 sets: types 28 SET_ACTION and 29 SET_STATE (net_set.c), the "ST" block of JOIN and WELCOME; */
#include "net_board.h"        /* its leaderboard: types 32 BOARD and 33 BOARD_ROWS (net_board.c) */
#include "ranked_sets.h"      /* none of it without this switch */
#include "set_result.h"       /* the results that wait for a verdict */

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "advapi32.lib")
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif

enum { T_JOIN = 1, T_WELCOME, T_REJECT, T_PING, T_PONG, T_DATA, T_LEAVE, T_LIST, T_LISTING, T_LIST_END,
       T_PEERS, T_PUNCH, T_DIRECT, T_BCAST };
enum { T_ROOMS = 17, T_ROOM_INFO, T_ROOMS_END };      /* O1 room browser */
enum { T_MATCH = 20, T_MATCH_STATE };                 /* O2 matchmaking */
enum { T_RESULT = 22, T_VERDICT = 23 };               /* (0.2.53) a ranked Online match's result (online_elo.c) and the lobby's verdict (rb_ranked.c) */
enum { T_RULES = 24, T_RULES_STATE = 25 };            /* (0.2.84) the rules at the ranked queue entry (ranked_rule.c ranked_queue_enter, rb_lobby.c) */
#define PROTO 1
#define NAME_LEN 32
#define BUILD_LEN 40
#define NI_SIZE 0x480
#define MAX_PEERS 7
#define PEER_LEN (4 + NAME_LEN + 4 + 2 + 4 + 2 + 8)
#define LOBBY_TIMEOUT_MS 10000
#define GONE_AFTER_MS 5000
#define PUNCH_FOR_MS 5000          /* hellos every 200 ms this long; no answer -> relayed (hello every 5 s in case it opens) */
#define FRESH_MS 1200              /* a direct path is used while its last answer is younger than this */
#define NET_BUILD_DEFAULT "ssbu-recomp-ldn1"
#define NET_PUBLIC_LOBBY "opensmash-lobby.duckdns.org:39500"     /* the project's public lobby (menu.cpp ONLINE_DEFAULT_LOBBY): the default without online_mode / online_server */

static uint16_t g16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t g32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint64_t g64(const uint8_t *p) { return (uint64_t)g32(p) << 32 | g32(p + 4); }
static void s16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void s32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static void s64(uint8_t *p, uint64_t v) { s32(p, (uint32_t)(v >> 32)); s32(p + 4, (uint32_t)v); }
static void hdr(uint8_t *p, int type) { p[0] = 'S'; p[1] = 'U'; p[2] = PROTO; p[3] = (uint8_t)type; }
static uint64_t ms_now(void) { return GetTickCount64(); }
static uint64_t rnd64(void) {
    uint64_t v = 0;
    HCRYPTPROV h;
    if (CryptAcquireContextA(&h, NULL, NULL, PROV_RSA_FULL, CRYPT_VERIFYCONTEXT)) { CryptGenRandom(h, sizeof v, (BYTE *)&v); CryptReleaseContext(h, 0); }
    if (!v) v = ((uint64_t)GetTickCount64() << 32) ^ GetCurrentProcessId() ^ (uint64_t)(uintptr_t)&v;
    return v;
}

/* ---------------------------------------------------------------- configuration */
static int g_cfg = -1, g_log = 1, g_direct = 0;      /* g_direct: rooms_direct above */
extern int g_game_build;             /* hostrt.c: 0 = 13.0.4, 1 = 13.0.5, 2 = 13.0.2 (hostrt.h GAME_13_0_*), -1 before main.elf is read */
const char *game_build_name(void);   /* hostrt.c */
static char g_server[256], g_name[NAME_LEN + 1], g_code[NAME_LEN + 1] = "public", g_build[BUILD_LEN + 1] = NET_BUILD_DEFAULT;
static uint16_t g_local_port;

static int ini_value(const char *key, char *out, size_t n) {     /* "key = value" in graphics.ini (read only) */
    const GfxOptions *o = gfx_options();
    FILE *f = o && o->path[0] ? fopen(o->path, "r") : NULL;
    char line[512];
    int found = 0;
    if (!f) return 0;
    while (!found && fgets(line, sizeof line, f)) {
        char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        size_t kl = strlen(key);
        if (_strnicmp(s, key, kl) || (s[kl] != ' ' && s[kl] != '\t' && s[kl] != '=')) continue;
        s += kl;
        while (*s == ' ' || *s == '\t') s++;
        if (*s++ != '=') continue;
        while (*s == ' ' || *s == '\t') s++;
        char *e = s + strcspn(s, ";#\r\n");
        while (e > s && (e[-1] == ' ' || e[-1] == '\t')) e--;
        *e = 0;
        snprintf(out, n, "%s", s);
        found = 1;
    }
    fclose(f);
    return found;
}
static int is_off(const char *v) { return !*v || !strcmp(v, "0") || !_stricmp(v, "off") || !_stricmp(v, "no") || !_stricmp(v, "false"); }

/* ---------------------------------------------------------------- O1: the mod set this game loads
 * What the runtime loads (read, never changed; only while online play is on):
 *   - the characters folder (SSBU_CHARACTERS; or <exe>\..\characters with SSBU_LOOSE_FILES=1, loose_files.c): every
 *     sub-folder is one mod, a new fighter (fighter.json: its display_name, else name) or a plain file mod (folder name)
 *   - SSBU_MODS (fighter_sdk\hook_host.c): every *.dll of that folder is one mod (file name). Left out when it is the
 *     registry's own staging folder registry_bin (newmodule_host.c sets it with SSBU_CHARACTERS: the fighters' DLLs).
 * Each mod's hash: the sum, over its files, of FNV-1a 64 of (relative path in lower case, size): the same copy of a mod
 * gives the same hash on every PC whatever the order Windows lists the files in (dates are left out: a copy changes
 * them). The set's hash (FNV-1a over the sorted names and hashes) goes into the build id as "+m<8 hex>". */
#define MODS_MAX 32
#define MOD_NAME 31
typedef struct { char name[MOD_NAME + 1]; uint32_t hash; } ModEntry;
static ModEntry g_mods[MODS_MAX];
static int g_nmods;
static uint32_t g_mods_hash;
static uint8_t g_mods_wire[1 + MODS_MAX * (5 + MOD_NAME)];
/* SSBU Arena: the signed-in player's lobby ticket (SSBU_ONLINE_TICKET, from the launcher: "<id>|<name>|<expiry>.<HMAC>");
 * sent after the mod set as "TK" + u16 length + bytes. A lobby that requires tickets (the SSBU Arena lobby) refuses a
 * game without a valid one and lists the player under the name in it. */
static char g_ticket[320];
/* (0.2.37) this game's online level, sent after the ticket as "CV" + u16: the SSBU Arena lobby refuses games below its
 * min_client_level (a game without it, 0.2.36 and older, is level 1). 2: renews its pass, shows the lobby's states 7 / 8.
 * 3 (0.2.50): rollback handshake protocol 6 (Smashville at a fixed hour, light villagers) and the game code block "GC":
 * the VPS lobby.conf min_client_level = 3 keeps 0.2.49 and older (level 2) out of rooms and matchmaking.
 * 4 (0.2.51): Online Matchmaking is the game's own Online mode through the game server beside the lobby (SSBU_ONLINE_MM): a
 * 0.2.50 game searches in the lobby's classic queue and would never meet one; min_client_level = 4 keeps 0.2.50 out.
 * 5 (0.2.52): the Online match with SSBU Arena's fixed rules and stages, its normal results, 1v1 gatherings (rb_nex of 0.2.52).
 * A 0.2.51 game never meets a 0.2.52 one anyway (another game code: the lobby's and rb_nex's partitions, the handshake's code
 * check); min_client_level = 5 tells it to update instead of leaving it searching alone. A lobby at 4 takes both.
 * 6 (0.2.53): RESULT of the game's own Online match (ranked elo; the lobby's rk_native_min_level). 7 (0.2.54): the elo in the game's
 * own Online select / results panel (SSBU_ONLINE_ELO_UI, rb_nex --elo-records 1); a 0.2.53 game never meets a 0.2.54 one (another
 * exe: another game code), min_client_level = 7 tells it to update. Ranked stays open from 6 (rk_native_min_level).
 * 8 (0.2.57): the menu step's UI folders arena_elo_text / arena_rank_emblems out of the mod set (another build id "+m..." than
 * 0.2.56, and another game code): a 0.2.56 game never meets a 0.2.57 one, min_client_level = 8 tells it to update.
 * 9 (0.2.58, room_mastery.c): a room's rollback match sends RESULT ("RM" | match id) for the mastery points of Online Rooms and Squad
 * Strike (the lobby's rm_min_level: rooms between games below it earn nothing; nothing else changes for them).
 * 10 (0.2.92): nothing new on the wire; the lobby treats it exactly like 9 (all its checks are "level >= N": min_client_level,
 * blocked_state's cv >= 2, rk_native_min_level 6, rm_min_level 9; the OpenSmash lobby's min_client the same). It is there so
 * min_client_level = 10 can tell 0.2.91 and older to update (an older exe is another game code and never meets 0.2.92 anyway).
 * 11 (0.2.95): Windows, macOS and Linux play together, on game 13.0.5 only; handshake protocol 7. min_client_level = 11 tells 0.2.94
 * and older to update.
 * 12 (0.2.96): nothing new for the lobby (every check is "level >= N"); min_client_level = 12 lets the newest version only play online: a match
 * in progress ends first, the others are told to update. A lobby at 11 takes both. */
#define NET_CLIENT_LEVEL 12
/* (0.2.37) SSBU_ONLINE_TICKET_FILE: a file the launcher writes again with a fresh ticket while the game runs (its pass is short);
 * read again when it changes (every 5 s at most) and sent at once with the same nonce: the lobby takes it as a renewal */
static char g_ticket_file[MAX_PATH];
static FILETIME g_ticket_ft;
/* (online-mm 15/11) SSBU_ONLINE_GAME_CODE=0: no "GC" block in the JOIN (as before). Default on: the game code (game_code.c, exe +
 * game DLL) after the level as "GC" + u16 length + text; the SSBU Arena lobby (match_game_code) pairs and lists as joinable only
 * games with the same code, and marks other codes' rooms (ROOM_INFO flags bit 8: "different game files"). An older lobby ignores it. */
static int g_send_code = 1;
/* (online-mm 15/11, the pass that expired on 13/11 22:07) the pass's expiry, read from the ticket text; SSBU_ONLINE_PASS_WARN=0: no warning */
static int g_pass_warn = 1; static long long g_pass_warned_exp;
static int g_mods_wire_len = 1;                        /* (count 0) */
static char g_mods_text[512] = "none";
#define FNV0 0xcbf29ce484222325ull
static uint64_t fnv64(uint64_t h, const void *p, size_t n) { const uint8_t *b = (const uint8_t *)p; while (n--) { h ^= *b++; h *= 0x100000001b3ull; } return h; }
static uint64_t tree_hash(const char *dir, const char *rel, int depth, int *files) {
    char pat[MAX_PATH * 2];
    WIN32_FIND_DATAA fd;
    uint64_t sum = 0;
    snprintf(pat, sizeof pat, "%s\\*", dir);
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (fd.cFileName[0] == '.') continue;
        char sub[MAX_PATH * 2], r[MAX_PATH * 2];
        snprintf(sub, sizeof sub, "%s\\%s", dir, fd.cFileName);
        snprintf(r, sizeof r, "%s%s%s", rel, *rel ? "/" : "", fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { if (depth < 16) sum += tree_hash(sub, r, depth + 1, files); continue; }
        for (char *s = r; *s; s++) *s = (char)tolower((unsigned char)*s);
        uint64_t size = (uint64_t)fd.nFileSizeHigh << 32 | fd.nFileSizeLow, x = fnv64(FNV0, r, strlen(r));
        sum += fnv64(x, &size, sizeof size);
        (*files)++;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return sum;
}
static int json_str(const char *js, const char *key, char *out, size_t n) {     /* "key": "value" (flat manifest) */
    char pat[64];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char *p = strstr(js, pat);
    if (!p) return 0;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ':') p++;
    if (*p++ != '"') return 0;
    size_t k = 0;
    while (*p && *p != '"' && k + 1 < n) out[k++] = *p++;
    out[k] = 0;
    return k > 0;
}
static void mod_add(const char *name, uint64_t h64) {
    if (g_nmods >= MODS_MAX) return;
    ModEntry *m = &g_mods[g_nmods++];
    size_t k = 0;
    for (const char *s = name; *s && k < MOD_NAME; s++) m->name[k++] = (unsigned char)*s >= 0x20 && *s != ',' ? *s : ' ';
    m->name[k] = 0;
    m->hash = (uint32_t)(h64 ^ h64 >> 32);
}
static int mod_cmp(const void *a, const void *b) { return _stricmp(((const ModEntry *)a)->name, ((const ModEntry *)b)->name); }
static int ui_mods_counted(void) { const char *e = getenv("SSBU_ONLINE_UI_MODS"); return e && e[0] == '1'; }
static void mods_scan(void) {
    char root[MAX_PATH * 2] = "";
    const char *ch = getenv("SSBU_CHARACTERS"), *lf = getenv("SSBU_LOOSE_FILES"), *md = getenv("SSBU_MODS");
    if (ch && ch[0] && !(lf && lf[0] == '0')) snprintf(root, sizeof root, "%s", ch);
    else if (lf && lf[0] == '1') {
        DWORD n = GetModuleFileNameA(NULL, root, MAX_PATH);
        while (n && root[n - 1] != '\\' && root[n - 1] != '/') n--;
        snprintf(root + n, sizeof root - n, "..\\characters");
    }
    WIN32_FIND_DATAA fd;
    char pat[MAX_PATH * 2];
    if (root[0]) {
        snprintf(pat, sizeof pat, "%s\\*", root);
        HANDLE h = FindFirstFileA(pat, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.cFileName[0] == '.' || !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                /* (0.2.13) the Arena menu (install.py's menu step) is the menus' look only, nothing a fight reads, and its
                 * message file is made in each player's language: Italian and English players never shared a room */
                if (!_stricmp(fd.cFileName, "arena_menu")) continue;
                /* (0.2.57) the same for the Online select's texts and tier emblems (install.py's menu step, prepare_menu_classic.py):
                 * arena_elo_text's message files are made from each player's own language (another size: Italian and English
                 * players of 0.2.56 were "ANOTHER COPY" in rooms and never shared a matchmaking partition) and the launcher writes
                 * the player's tier into them at PLAY; arena_rank_emblems are textures. Nothing a fight reads.
                 * SSBU_ONLINE_UI_MODS=1: counted again (0.2.56's mod set). */
                if ((!_stricmp(fd.cFileName, "arena_elo_text") || !_stricmp(fd.cFileName, "arena_rank_emblems")) && !ui_mods_counted()) continue;
                char sub[MAX_PATH * 2], mf[MAX_PATH * 2], js[4096] = "", name[64];
                int files = 0;
                snprintf(sub, sizeof sub, "%s\\%s", root, fd.cFileName);
                snprintf(mf, sizeof mf, "%s\\fighter.json", sub);
                FILE *f = fopen(mf, "rb");
                if (f) { size_t n = fread(js, 1, sizeof js - 1, f); fclose(f); js[n] = 0; }
                if (!json_str(js, "display_name", name, sizeof name) && !json_str(js, "name", name, sizeof name)) snprintf(name, sizeof name, "%s", fd.cFileName);
                uint64_t h64 = tree_hash(sub, "", 0, &files);
                if (files) mod_add(name, h64);
            } while (FindNextFileA(h, &fd));
            FindClose(h);
        }
    }
    if (md && md[0] && strcmp(md, "0") && !(ch && ch[0] && !_stricmp(md, "registry_bin"))) {
        snprintf(pat, sizeof pat, "%s\\*.dll", md);
        HANDLE h = FindFirstFileA(pat, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                char name[MAX_PATH], low[MAX_PATH];
                snprintf(name, sizeof name, "%s", fd.cFileName);
                char *dot = strrchr(name, '.'); if (dot) *dot = 0;
                snprintf(low, sizeof low, "%s", fd.cFileName);
                for (char *s = low; *s; s++) *s = (char)tolower((unsigned char)*s);
                uint64_t size = (uint64_t)fd.nFileSizeHigh << 32 | fd.nFileSizeLow;
                mod_add(name, fnv64(fnv64(FNV0, low, strlen(low)), &size, sizeof size));
            } while (FindNextFileA(h, &fd));
            FindClose(h);
        }
    }
    qsort(g_mods, (size_t)g_nmods, sizeof g_mods[0], mod_cmp);
    uint64_t set = FNV0;
    uint8_t *w = g_mods_wire;
    *w++ = (uint8_t)g_nmods;
    g_mods_text[0] = 0;
    for (int i = 0; i < g_nmods; i++) {
        size_t l = strlen(g_mods[i].name);
        char hx[16];
        set = fnv64(set, g_mods[i].name, l + 1);
        set = fnv64(set, &g_mods[i].hash, 4);
        s32(w, g_mods[i].hash); w[4] = (uint8_t)l; memcpy(w + 5, g_mods[i].name, l); w += 5 + l;
        snprintf(hx, sizeof hx, " (%08x)", g_mods[i].hash);
        size_t t = strlen(g_mods_text);
        snprintf(g_mods_text + t, sizeof g_mods_text - t, "%s%s%s", i ? ", " : "", g_mods[i].name, hx);
    }
    g_mods_wire_len = (int)(w - g_mods_wire);
    g_mods_hash = g_nmods ? (uint32_t)(set ^ set >> 32) : 0;
    if (!g_nmods) snprintf(g_mods_text, sizeof g_mods_text, "none");
}

/* Modes (net_relay.h): LOBBY = our lobby server; LAN = no server: one game of the local network runs the lobby inside
 * itself and announces it with a beacon (multicast 239.255.13.13 + broadcast, UDP port 39501), the others find it;
 * HOST = no server, over the internet: this game runs the lobby inside itself and shows a room code (its public
 * address, learnt by STUN and/or a UPnP port mapping); JOIN = no server: the lobby is the host's game named by the code.
 *   SSBU_ONLINE = 0|off  1|on|auto  lan  host[:<port>]  join:<code or ip:port>  <host:port> (= lobby)
 *                 arena (= the SSBU Arena lobby of online_region / SSBU_ONLINE_REGION: auto | eu | na-east | sa, net_region.h)
 *   graphics.ini: online_mode = off|auto|lobby|lan|host|join, online_server, online_join, online_peer, online_upnp,
 *   online_stun, online_port. auto: online_server given -> LOBBY (no answer for 5 s -> LAN), otherwise LAN. */
static int g_mode, g_auto, g_upnp = 1, g_list_other = 1;     /* g_list_other: online_list_other (O1) */
static uint16_t g_host_port;                    /* HOST mode: the in-game lobby's UDP port (default 39500) */
static char g_join[64], g_peer[256], g_stun[128] = "stun.l.google.com:19302";

/* ---------------------------------------------------------------- SSBU Arena regions (net_region.h)
 * SSBU_ONLINE=arena (or online_mode = arena): lobby mode on the region of the setting (online_region / SSBU_ONLINE_REGION:
 * auto | eu | na-east | sa). Auto starts at once with the last measured pick (online_region_last, else the first region) and
 * measures again in a background thread for the next start: no wait at the start, and the lobby never changes while the
 * game runs. An explicit server (SSBU_ONLINE=<host:port>, SSBU_ONLINE_SERVER, online_server) wins: nothing is measured
 * (the SSBU Arena launcher measures by itself and starts the game with the lobby it picked).
 * The measure: the lobby answers a PING only to a game that has joined, so each probe is a JOIN without a pass, which
 * the lobby refuses at once with a REJECT carrying the probe's nonce (no place taken, nothing logged): the time to
 * that answer is the round trip. NET_REGION_SAMPLES probes per lobby, all lobbies at once, the median of each.
 * SSBU_ONLINE_REGION_PROBE=0: nothing measured, Auto = the first region. */
#include "net_region.h"
static int g_region = -1, g_region_auto;        /* g_server's region (-1: not one of ours); picked by Auto */
static char g_region_text[48];
static int lookup(const char *text, uint16_t default_port, struct sockaddr_in *out);
static void configure(void);
static double region_ms(void) {
    LARGE_INTEGER c, f;
    QueryPerformanceCounter(&c); QueryPerformanceFrequency(&f);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
}
/* ms[i] = lobby i's median round trip in ms, -1 = no answer; returns how many lobbies answered. Blocks for at most
 * NET_REGION_TIMEOUT_MS after the names are resolved. */
int net_region_measure(int *ms) {
    enum { N = NET_REGION_COUNT, S = NET_REGION_SAMPLES, BASE = 4 + 8 + 2 * NAME_LEN + BUILD_LEN + 4 + 2 + 1 };
    SOCKET s[N];
    uint64_t nonce[N][S];
    double sent[N][S], rtt[N][S];
    int got[N], left = 0, answered = 0, next = 0;
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    for (int i = 0; i < N; i++) {
        struct sockaddr_in at;
        ms[i] = -1; got[i] = 0; s[i] = INVALID_SOCKET;
        if (!lookup(k_net_regions[i].host, NET_REGION_PORT, &at)) continue;
        s[i] = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s[i] == INVALID_SOCKET) continue;
        if (connect(s[i], (struct sockaddr *)&at, sizeof at)) { closesocket(s[i]); s[i] = INVALID_SOCKET; continue; }
        left += S;
    }
    double t0 = region_ms();
    while (left > 0) {
        double t = region_ms();
        if (t - t0 > NET_REGION_TIMEOUT_MS) break;
        if (next < S && t - t0 >= next * NET_REGION_GAP_MS) {
            for (int i = 0; i < N; i++) {
                if (s[i] == INVALID_SOCKET) continue;
                uint8_t p[BASE + 4] = {0};
                nonce[i][next] = rnd64();
                hdr(p, T_JOIN);
                s64(p + 4, nonce[i][next]);
                memcpy(p + 12, "region-probe", 12);
                memcpy(p + 12 + NAME_LEN, "region-probe", 12);
                memcpy(p + 12 + 2 * NAME_LEN, NET_BUILD_DEFAULT, sizeof NET_BUILD_DEFAULT - 1);
                p[BASE] = 'C'; p[BASE + 1] = 'V'; s16(p + BASE + 2, NET_CLIENT_LEVEL);
                sent[i][next] = region_ms();
                send(s[i], (const char *)p, sizeof p, 0);
            }
            next++;
        }
        int in[N];
#ifdef _WIN32
        fd_set rd;
        struct timeval tv = {0, 5000};
        FD_ZERO(&rd);
        for (int i = 0; i < N; i++) if (s[i] != INVALID_SOCKET) FD_SET(s[i], &rd);
        if (select(0, &rd, NULL, NULL, &tv) <= 0) continue;
        for (int i = 0; i < N; i++) in[i] = s[i] != INVALID_SOCKET && FD_ISSET(s[i], &rd);
#else                                                     /* (select() breaks above FD_SETSIZE; the launcher lets the game open 4096 files) */
        struct pollfd rd[N];
        for (int i = 0; i < N; i++) rd[i] = (struct pollfd){s[i], POLLIN, 0};      /* (-1: left out) */
        if (WSAPoll(rd, N, 5) <= 0) continue;
        for (int i = 0; i < N; i++) in[i] = s[i] != INVALID_SOCKET && rd[i].revents;
#endif
        for (int i = 0; i < N; i++) {
            uint8_t b[256];
            if (!in[i]) continue;
            int n = recv(s[i], (char *)b, sizeof b, 0);
            t = region_ms();
            if (n < 12 || b[0] != 'S' || b[1] != 'U' || b[2] != PROTO || (b[3] != T_REJECT && b[3] != T_WELCOME)) continue;
            for (int k = 0; k < next; k++) {
                if (g64(b + 4) != nonce[i][k]) continue;
                nonce[i][k] = 0;
                rtt[i][got[i]++] = t - sent[i][k]; left--;
                if (b[3] == T_WELCOME && n >= 24) {              /* a lobby without accounts took the probe in: it leaves at once */
                    uint8_t q[12];
                    hdr(q, T_LEAVE); memcpy(q + 4, b + 16, 8);
                    send(s[i], (const char *)q, sizeof q, 0);
                }
                break;
            }
        }
    }
    for (int i = 0; i < N; i++) {
        if (s[i] != INVALID_SOCKET) closesocket(s[i]);
        if (!got[i]) continue;
        for (int a = 1; a < got[i]; a++) for (int b = a; b > 0 && rtt[i][b] < rtt[i][b - 1]; b--) { double x = rtt[i][b]; rtt[i][b] = rtt[i][b - 1]; rtt[i][b - 1] = x; }
        ms[i] = (int)(rtt[i][(got[i] - 1) / 2] + 0.5);
        answered++;
    }
    WSACleanup();
    return answered;
}
static DWORD WINAPI region_thread(LPVOID arg) {
    int ms[NET_REGION_COUNT], last = (int)(intptr_t)arg;
    char line[200] = "";
    int n = net_region_measure(ms), pick = net_region_choose(ms, last);
    for (int i = 0; i < NET_REGION_COUNT; i++) {
        size_t l = strlen(line);
        if (ms[i] >= 0) snprintf(line + l, sizeof line - l, "%s%s %d ms", i ? ", " : "", k_net_regions[i].name, ms[i]);
        else snprintf(line + l, sizeof line - l, "%s%s no answer", i ? ", " : "", k_net_regions[i].name);
    }
    printf("[online] regions measured: %s; Auto picks %s%s\n", line, k_net_regions[pick].name,
           !n ? " (nobody answered: kept)" : pick == g_region ? "" : " from the next start");
    fflush(stdout);
    if (n && pick != last) gfx_ini_set("online_region_last", k_net_regions[pick].id);
    return 0;
}
/* arena mode without an explicit server: g_server from the region setting */
static void region_pick(void) {
    char v[64] = "";
    const char *e = getenv("SSBU_ONLINE_REGION");
    if (e && *e) snprintf(v, sizeof v, "%s", e); else ini_value("online_region", v, sizeof v);
    int r = net_region_by_id(v);
    if (r < 0) {                                    /* auto (also: no setting, or a region this game does not know) */
        int probe = !((e = getenv("SSBU_ONLINE_REGION_PROBE")) && is_off(e)), last = -1;
        if (probe && ini_value("online_region_last", v, sizeof v)) last = net_region_by_id(v);
        r = last >= 0 ? last : 0;
        g_region_auto = 1;
        if (probe) { HANDLE th = CreateThread(NULL, 0, region_thread, (LPVOID)(intptr_t)last, 0, NULL); if (th) CloseHandle(th); }
    }
    g_region = r;
    snprintf(g_server, sizeof g_server, "%s:%d", k_net_regions[r].host, NET_REGION_PORT);
}
/* the region this game plays on, as the settings show it: "Europe", "Auto (Europe)"; "" = not one of our lobbies */
const char *net_region_text(void) {
    configure();
    if (g_cfg <= 0 || g_mode != NET_MODE_LOBBY || g_region < 0) return "";
    if (!g_region_text[0]) snprintf(g_region_text, sizeof g_region_text, g_region_auto ? "Auto (%s)" : "%s", k_net_regions[g_region].name);
    return g_region_text;
}

/* which server this start went to, one line in every log and one word to look for: "online server: OFF", "HOME" (this PC or an address of
 * a home network), "PUBLIC" (ours, that players use) or "OTHER". No address in it. A test's log must never say PUBLIC. */
static void server_said(void) {
    const char *w = "OFF", *h = g_server; unsigned a = 0, b = 0; size_t n = strcspn(NET_PUBLIC_LOBBY, ":");
    if (g_cfg > 0 && g_mode != NET_MODE_LOBBY) w = "OFF (no lobby: lan, host or join)";
    else if (g_cfg > 0 && (net_region_by_host(h) >= 0 || g_region_auto || (!_strnicmp(h, NET_PUBLIC_LOBBY, n) && (h[n] == ':' || !h[n])))) w = "PUBLIC";
    else if (g_cfg > 0) w = !_strnicmp(h, "localhost", 9) || (sscanf(h, "%u.%u.", &a, &b) == 2 && (a == 127 || a == 10 || (a == 192 && b == 168) || (a == 172 && b >= 16 && b < 32))) ? "HOME" : "OTHER";
    printf("[online] online server: %s\n", w); fflush(stdout);
}
static void configure_read(void);
static void configure(void) { if (g_cfg >= 0) return; configure_read(); server_said(); }
static void configure_read(void) {
    char v[256] = "", mode[64] = "";
    const char *e = getenv("SSBU_ONLINE");
    int arena = 0;                                  /* mode "arena": our lobby of the region setting (net_region.h) */
    g_cfg = 0;
    if (e) {
        if (is_off(e)) return;
        snprintf(mode, sizeof mode, "%s", e);
    } else if (ini_value("online_mode", v, sizeof v)) {
        if (is_off(v)) return;
        snprintf(mode, sizeof mode, "%s", v);
    } else {                                        /* no online_mode: ON through a lobby, the file's or the public one (2026-10-20) */
        if (ini_value("online_server", v, sizeof v)) { if (is_off(v)) return; }
        else {
            /* scripted test runs (key script, debug match, deterministic mode) stay offline unless they ask */
            if (getenv("SSBU_SEQ") || getenv("SSBU_DEBUG_MATCH") || getenv("SSBU_DETERMINISTIC") || getenv("SSBU_SDK_SELFTEST") ||
                getenv("SSBU_PAD_SELFTEST") || getenv("SSBU_CXXRT_SELFTEST")) return;     /* (self-tests: their socket checks hung on the lobby) */
            snprintf(g_server, sizeof g_server, "%s", NET_PUBLIC_LOBBY);
        }
        snprintf(mode, sizeof mode, "lobby");
    }
    if (!_stricmp(mode, "1") || !_stricmp(mode, "on") || !_stricmp(mode, "auto")) g_auto = 1;
    else if (!_stricmp(mode, "lan")) g_mode = NET_MODE_LAN;
    else if (!_strnicmp(mode, "host", 4)) { g_mode = NET_MODE_HOST; if (mode[4] == ':') g_host_port = (uint16_t)atoi(mode + 5); }
    else if (!_strnicmp(mode, "join", 4)) { g_mode = NET_MODE_JOIN; if (mode[4] == ':') snprintf(g_join, sizeof g_join, "%s", mode + 5); }
    else if (!_stricmp(mode, "lobby")) g_mode = NET_MODE_LOBBY;
    else if (!_stricmp(mode, "arena")) { g_mode = NET_MODE_LOBBY; arena = 1; }
    else { g_mode = NET_MODE_LOBBY; snprintf(g_server, sizeof g_server, "%s", mode); }
    if (!g_server[0]) {
        if ((e = getenv("SSBU_ONLINE_SERVER")) && *e) snprintf(g_server, sizeof g_server, "%s", e);
        else if (ini_value("online_server", v, sizeof v) && !is_off(v)) snprintf(g_server, sizeof g_server, "%s", v);
    }
    if (arena && !g_server[0]) region_pick();       /* (an explicit server above wins: nothing measured) */
    else if (g_server[0]) {                         /* a server by name: shown by its region when it is one of ours */
        g_region = net_region_by_host(g_server);
        g_region_auto = (e = getenv("SSBU_ONLINE_REGION_AUTO")) && !strcmp(e, "1");      /* (the launcher's Auto picked it) */
    }
    if (g_auto) g_mode = g_server[0] ? NET_MODE_LOBBY : NET_MODE_LAN;
    if (g_mode == NET_MODE_LOBBY && !g_server[0]) snprintf(g_server, sizeof g_server, "127.0.0.1:%d", VNET_DEFAULT_PORT);
    if (!g_join[0]) { if ((e = getenv("SSBU_ONLINE_JOIN")) && *e) snprintf(g_join, sizeof g_join, "%s", e); else ini_value("online_join", g_join, sizeof g_join); }
    if ((e = getenv("SSBU_ONLINE_PEER")) && *e) snprintf(g_peer, sizeof g_peer, "%s", e); else ini_value("online_peer", g_peer, sizeof g_peer);
    if ((e = getenv("SSBU_ONLINE_UPNP"))) g_upnp = !is_off(e); else if (ini_value("online_upnp", v, sizeof v)) g_upnp = !is_off(v);
    if ((e = getenv("SSBU_ONLINE_STUN"))) snprintf(g_stun, sizeof g_stun, "%s", is_off(e) ? "" : e);
    else if (ini_value("online_stun", v, sizeof v)) snprintf(g_stun, sizeof g_stun, "%s", is_off(v) ? "" : v);
    if (!g_host_port && ini_value("online_port", v, sizeof v) && atoi(v) > 0 && atoi(v) < 65536) g_host_port = (uint16_t)atoi(v);
    if (!g_host_port) g_host_port = VNET_DEFAULT_PORT;
    if (g_mode == NET_MODE_JOIN && !g_join[0]) { printf("[online] join mode without a room code (SSBU_ONLINE=join:<code> or online_join): online play off\n"); fflush(stdout); return; }
    if ((e = getenv("SSBU_ONLINE_NAME")) && *e) snprintf(g_name, sizeof g_name, "%s", e);
    else if (ini_value("online_name", v, sizeof v) && *v) snprintf(g_name, sizeof g_name, "%s", v);
    else if (ini_value("player_name", v, sizeof v) && *v) snprintf(g_name, sizeof g_name, "%s", v);    /* F1 > Experimental > Your name */
    else snprintf(g_name, sizeof g_name, "Player-%04x", (unsigned)(rnd64() & 0xffff));
    if ((e = getenv("SSBU_ONLINE_TICKET")) && *e) snprintf(g_ticket, sizeof g_ticket, "%s", e);
    if ((e = getenv("SSBU_ONLINE_TICKET_FILE")) && *e) snprintf(g_ticket_file, sizeof g_ticket_file, "%s", e);
    if ((e = getenv("SSBU_ONLINE_GAME_CODE"))) g_send_code = !is_off(e);
    if ((e = getenv("SSBU_ONLINE_PASS_WARN"))) g_pass_warn = !is_off(e);
    if ((e = getenv("SSBU_ONLINE_CODE")) && *e) snprintf(g_code, sizeof g_code, "%s", e);
    else if (ini_value("online_code", v, sizeof v) && *v) snprintf(g_code, sizeof g_code, "%s", v);
    g_direct = 0;                      /* never before the player was told: rooms_direct is written with the answer */
    if ((e = getenv("SSBU_ONLINE_DIRECT"))) g_direct = !is_off(e);
    else if (ini_value("rooms_direct", v, sizeof v)) g_direct = !is_off(v);
    if ((e = getenv("SSBU_ONLINE_PORT")) && atoi(e) > 0 && atoi(e) < 65536) g_local_port = (uint16_t)atoi(e);
    if ((e = getenv("SSBU_ONLINE_LOG"))) g_log = atoi(e);
    mods_scan();                       /* O1: the mods this game loads (their names and hashes go to the lobby) */
    if ((e = getenv("SSBU_ONLINE_BUILD")) && *e) snprintf(g_build, sizeof g_build, "%s", e);
    else {
        size_t l = strlen(g_build);
        int game_xver(void); const char *game_build_label(int b);
        /* the lobby and the LAN lobby part rooms (and matchmaking) by build: with SSBU_XVER (default on) 13.0.2, 13.0.4 and
         * 13.0.5 have one build id, "-13.0.x", and meet; SSBU_XVER=0: "-13.0.2" / "-13.0.4" / "-13.0.5" (as before) */
        if (g_game_build >= 0)
            snprintf(g_build + l, sizeof g_build - l, "-%s", game_xver() ? "13.0.x" : game_build_name());
        l = strlen(g_build);
        if (g_nmods) snprintf(g_build + l, sizeof g_build - l, "+m%08x", g_mods_hash);      /* nor do different mod sets */
    }
    if ((e = getenv("SSBU_ONLINE_LIST_OTHER"))) g_list_other = !is_off(e);
    else if (ini_value("online_list_other", v, sizeof v)) g_list_other = !is_off(v);
    g_cfg = 1;
    static const char *mode_names[] = {"lobby", "lan (no server)", "host (no server)", "join (no server)"};
    printf("[online] on: mode %s%s, lobby %s, code %s, name %s, direct paths %s, build %s\n", mode_names[g_mode], g_auto ? " (auto)" : "",
           g_mode == NET_MODE_LOBBY ? g_server : g_mode == NET_MODE_JOIN ? g_join : "inside this game", g_code, g_name, g_direct ? "allowed" : "off", g_build);
    printf("[online] mods: %s; rooms of other builds %s\n", g_mods_text, g_list_other ? "shown in the game's list (joining them is refused, with the reason)" : "only in F1 > Online");
    fflush(stdout);
}
int net_online(void) { configure(); return g_cfg; }
/* (nnldn_register, before anything online exists) sdk.elf is not there: the game then runs our own versions of many SDK functions
 * instead of the console's code, and a match against a game that has it could come apart. No online play, and the reason is said.
 * SSBU_ONLINE_NEEDS_SDK=0: as before (online all the same). */
static int g_no_sdk;
void net_no_sdk(void) {
    const char *e = getenv("SSBU_ONLINE_NEEDS_SDK");
    if (e && e[0] == '0') return;
    configure();
    if (g_cfg <= 0) return;
    g_cfg = 0; g_no_sdk = 1;
    printf("[online] OFF: %s\n", net_off_why()); fflush(stdout);
}
const char *net_off_why(void) { return g_no_sdk ? "A game file (sdk.elf) is missing, so online matches could go out of sync. Repair the game in the launcher, then start it again." : NULL; }
int net_log_level(void) { configure(); return g_cfg ? g_log : 0; }

static void say(const char *fmt, ...) {
    char buf[512];
    va_list a;
    va_start(a, fmt);
    vsnprintf(buf, sizeof buf, fmt, a);
    va_end(a);
    printf("[online] %s\n", buf);
    fflush(stdout);
}

/* ---------------------------------------------------------------- state */
static SOCKET g_sock = INVALID_SOCKET;
static struct sockaddr_in g_lobby;
static volatile LONG g_joined, g_players, g_rooms, g_ping = -1, g_searching = -1, g_code_players = -1;
static volatile uint32_t g_ip;
static uint64_t g_nonce, g_cookie, g_last_pong, g_unjoined_since;
static int g_unanswered, g_tried, g_rejoining;        /* (client thread) PINGs since the lobby's last PONG; a direct path was tried; rescue()'s JOIN has no answer yet */
static uint32_t g_lan_ip;
static uint16_t g_lan_port;
static int g_loopback;
static char g_reject[80];
static volatile LONG64 g_out_relay, g_out_direct, g_in_relay, g_in_direct;
static volatile LONG64 g_in_game_ms;                  /* (SSBU_QUIT_NOTICE, rb_net.c) when the game's own traffic (Pia, rooms) last came from another player */

enum { PS_PUNCHING, PS_DIRECT, PS_RELAYED };
typedef struct {
    struct sockaddr_in at;
    uint64_t hello, hello_at, prev, prev_at;          /* our last two hellos there */
} Cand;
typedef struct {
    uint32_t ip;
    char name[NAME_LEN + 1];
    uint64_t secret, since, last_ack, last_rx, next_hello, acks_window;      /* last_rx: when anything last came straight from it */
    int state, via, ncand, acks, rtt, learnt;         /* learnt: cand[2] is used */
    int heard, answers, strange;                      /* told when no path opens: its hellos, its answers to ours, its hellos from an address not known */
    uint64_t learnt_at;
    Cand cand[3];                                     /* through its router (as the lobby sees it), then on its own LAN; [2] where its hellos really come from */
} Peer;
static int has_cand(const Peer *q, int c) { return c == 2 ? q->learnt : c < q->ncand; }
static SRWLOCK g_peers_lock = SRWLOCK_INIT;
static Peer g_peers[MAX_PEERS];
static int g_npeers;
static uint32_t g_peers_version;

static int same_at(const struct sockaddr_in *a, const struct sockaddr_in *b) { return a->sin_addr.s_addr == b->sin_addr.s_addr && a->sin_port == b->sin_port; }
static int fresh(const Peer *q, uint64_t t) { return q->state == PS_DIRECT && t - q->last_ack < FRESH_MS; }
/* a direct path from which nothing came for DOUBT_MS (its hellos are answered every HELLO_MS): the game's datagrams go both ways until it speaks
 * again or is given up, so that a path lost in a match costs it nothing but the longer trip */
#define HELLO_MS 120
#define DOUBT_MS 300
static int doubtful(const Peer *q, uint64_t t) { return t - q->last_rx > DOUBT_MS; }
/* TEST: SSBU_NET_TEST_LOSE=@<file>: while the file exists every direct datagram of this game, in and out, is lost and nobody is told */
static int test_lost(void) {
    static const char *f; static int on = -1; static volatile LONG lost; static volatile uint64_t at;
    if (on < 0) { f = getenv("SSBU_NET_TEST_LOSE"); on = f && *f == '@'; }
    if (!on) return 0;
    uint64_t t = ms_now();
    if (t - at >= 20) { at = t; LONG now = GetFileAttributesA(f + 1) != INVALID_FILE_ATTRIBUTES; if (InterlockedExchange(&lost, now) != now) say("TEST: direct datagrams are %s", now ? "LOST" : "back"); }
    return lost;
}

uint32_t net_my_ip(void) { return g_joined ? g_ip : 0; }
long long net_lobby_heard_ms(void);
double net_link_heard_ms(void) { return (double)net_lobby_heard_ms(); }      /* (gpu_set.c, Ranked sets) the same */
long long net_lobby_heard_ms(void) { uint64_t p = g_last_pong; return g_cfg > 0 && g_joined && p ? (long long)(ms_now() - p) : -1; }      /* (SSBU_QUIT_NOTICE, rb_net.c) ms since the lobby last answered, -1 = not joined */
long long net_game_heard_at(void) { return (long long)g_in_game_ms; }      /* (SSBU_QUIT_NOTICE, rb_net.c) GetTickCount64 of the game's own traffic last received, 0 = never */
int net_lobby_gone(void) { return g_cfg > 0 && !g_joined && ms_now() - g_unjoined_since > GONE_AFTER_MS; }

/* (29/12) a datagram the system did not take: counted (the "traffic" lines), and the first one of each reason is told, never with an address */
static volatile LONG64 g_tx_failed, g_tx_failed_lobby;
static void tx_failed(int e, int lobby, int n) {
    static volatile LONG said[8];
    LONG key = (LONG)e * 2 + lobby + 1;
    InterlockedIncrement64(lobby ? &g_tx_failed_lobby : &g_tx_failed);
    for (int i = 0; i < 8; i++) {
        LONG was = InterlockedCompareExchange(&said[i], key, 0);
        if (was == key) return;
        if (was) continue;
#ifdef _WIN32
        say("the system did not send a datagram of %d bytes to %s: error %d", n, lobby ? "the lobby" : "another player", e);
#else
        say("the system did not send a datagram of %d bytes to %s: error %d (%s)", n, lobby ? "the lobby" : "another player", e, strerror(e));
#endif
        return;
    }
}
static void tx_now(const void *p, int n, const struct sockaddr_in *to) {
#ifdef _WIN32
    enum { NOW = 0 };
#else
    enum { NOW = MSG_DONTWAIT };                      /* (never held in the system for long: a datagram that cannot leave within 2 ms is a lost one) */
#endif
    int lobby = same_at(to, &g_lobby), busy = 0;
    for (int go = 0; go <= lobby; go++) {             /* (to the lobby once more: the error can be an earlier datagram's) */
        if (sendto(g_sock, (const char *)p, n, NOW, (const struct sockaddr *)to, sizeof *to) >= 0) return;
#ifndef _WIN32
        if ((errno == EAGAIN || errno == EWOULDBLOCK) && busy++ < 20) { usleep(100); go--; continue; }      /* (macOS: another thread is sending with this socket, 4 in 1400) */
#endif
        tx_failed(WSAGetLastError(), lobby, n);
    }
}

/* TEST SWITCH SSBU_NET_SIM=<ms>[,<loss %>[,<jitter ms>]] (R3, default off): every datagram this game sends is held <ms>
 * (+ 0..<jitter> ms, order kept) and <loss> % of them are dropped, so two games on one PC see a long-distance link:
 * both with SSBU_NET_SIM=75 = 150 ms round trip between them. Only this game's client socket (not the in-game lobby). */
typedef struct SimPkt { struct SimPkt *next; double due; int n; struct sockaddr_in to; uint8_t b[]; } SimPkt;
static int g_sim = -1; static double g_sim_ms, g_sim_loss, g_sim_jit, g_sim_last_due; static uint32_t g_sim_rng = 0x2545F491u;
static SimPkt *g_sim_head, *g_sim_tail; static SRWLOCK g_sim_lock = SRWLOCK_INIT; static CONDITION_VARIABLE g_sim_cv = CONDITION_VARIABLE_INIT;
static volatile LONG64 g_sim_sent, g_sim_dropped, g_sim_queued;
static double sim_now(void) { static LARGE_INTEGER f; LARGE_INTEGER t; if (!f.QuadPart) QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t); return t.QuadPart * 1000.0 / f.QuadPart; }
static DWORD WINAPI sim_thread(LPVOID u) {
    (void)u;
    HANDLE tm = CreateWaitableTimerExW(NULL, NULL, 0x2 /* high resolution */, TIMER_ALL_ACCESS);
    if (!tm) tm = CreateWaitableTimerExW(NULL, NULL, 0, TIMER_ALL_ACCESS);
    for (;;) {
        AcquireSRWLockExclusive(&g_sim_lock);
        while (!g_sim_head) SleepConditionVariableSRW(&g_sim_cv, &g_sim_lock, INFINITE, 0);
        SimPkt *q = g_sim_head; double due = q->due, now = sim_now();
        if (now >= due) { g_sim_head = q->next; if (!g_sim_head) g_sim_tail = NULL; }
        ReleaseSRWLockExclusive(&g_sim_lock);
        if (now < due) {
            double left = due - now;
            if (left > 1.2 && tm) { LARGE_INTEGER d; d.QuadPart = -(LONGLONG)((left - 0.8) * 10000.0); SetWaitableTimer(tm, &d, 0, NULL, NULL, FALSE); WaitForSingleObject(tm, 1000); }
            else Sleep(0);
            continue;
        }
        tx_now(q->b, q->n, &q->to); InterlockedIncrement64(&g_sim_sent);
        free(q);
    }
    return 0;
}
static void sim_init(void) {                           /* (net_start, before the client thread) */
    const char *e = getenv("SSBU_NET_SIM");
    g_sim = 0;
    if (e && *e && atof(e) > 0) {
        g_sim = 1; sscanf(e, "%lf,%lf,%lf", &g_sim_ms, &g_sim_loss, &g_sim_jit);
        HANDLE th = CreateThread(NULL, 0, sim_thread, NULL, 0, NULL); if (th) CloseHandle(th); else g_sim = 0;
        printf("[online] TEST: link simulation on: +%.1f ms per datagram sent (+0..%.1f jitter), %.1f %% lost\n", g_sim_ms, g_sim_jit, g_sim_loss); fflush(stdout);
    }
}
static void tx(const void *p, int n, const struct sockaddr_in *to) {
    if (g_sim <= 0) { tx_now(p, n, to); return; }
    g_sim_rng ^= g_sim_rng << 13; g_sim_rng ^= g_sim_rng >> 17; g_sim_rng ^= g_sim_rng << 5;
    if (g_sim_loss > 0 && (g_sim_rng % 100000) < (uint32_t)(g_sim_loss * 1000)) { InterlockedIncrement64(&g_sim_dropped); return; }
    SimPkt *q = malloc(sizeof *q + (size_t)n);
    if (!q) return;
    q->next = NULL; q->n = n; q->to = *to; memcpy(q->b, p, (size_t)n);
    double jit = g_sim_jit > 0 ? g_sim_jit * ((g_sim_rng >> 8) % 1000) / 1000.0 : 0;
    AcquireSRWLockExclusive(&g_sim_lock);
    q->due = sim_now() + g_sim_ms + jit;
    if (q->due < g_sim_last_due) q->due = g_sim_last_due;      /* (order kept) */
    g_sim_last_due = q->due;
    if (g_sim_tail) g_sim_tail->next = q; else g_sim_head = q;
    g_sim_tail = q;
    ReleaseSRWLockExclusive(&g_sim_lock);
    InterlockedIncrement64(&g_sim_queued);
    WakeConditionVariable(&g_sim_cv);
}

/* R3 online rollback (rb_net.c): its messages, packet type 16 through the lobby (here: the host's game).
 *   client -> lobby: 'S' 'U' 1 16 | cookie u64 | destination u32 (0 = the other players of this lobby code) | message
 *   lobby -> client: 'S' 'U' 1 16 | source u32 | message */
#define T_RB 16
void rbn_rx(const uint8_t *p, int n);                  /* rb_net.c */
static volatile uint32_t g_rb_peer;
int net_rb_ready(void) { return g_cfg > 0 && g_joined && g_sock != INVALID_SOCKET; }
/* why this game is not in the lobby, in the lobby's own words ("update SSBU Arena: ..."); NULL = joined, or no answer yet */
const char *net_reject_text(void) { return g_cfg > 0 && !g_joined && g_reject[0] ? g_reject : NULL; }
/* (R3 pub1, testers 2026-10-20: "messages sent 0, received 0" for 120 s with the other player in the room) the destination was
 * only learnt from a message received (g_rb_peer), so the joiner's first messages went to "0 = every other player of this lobby
 * code", which the PUBLIC lobby drops (tools_net/ssbu_lobby.py: destination 0 only with a private code): neither game ever
 * heard the other (the host answers only a CHOICE). Now the destination is the other player of this Local Wireless room
 * (nnldn.c), else the address learnt; 0 on the public code of a lobby SERVER = nothing can arrive (the in-game lobbies of HOST / JOIN / LAN pass 0 on): not sent (counted, the notice says so). */
uint32_t nnldn_other_ip(void);
int nnldn_node_ips(uint32_t *ips, int max);          /* nnldn.c: the room's node addresses (ping overlay) */
static void peer_rtts(const uint8_t *p, int count, int len);      /* the ping overlay (below) */
static const char *ip_text(uint32_t ip, char *b);
static volatile uint32_t g_rb_match_peer;              /* (R3 net3) the opponent of the last rollback-match search (lobby 1.4), 0 = none */
static volatile LONG64 g_rb_rx_other;                  /* (R3 net3) rollback messages from another player than that opponent: dropped */
static volatile LONG g_rb_nodst; static volatile uint32_t g_rb_dst_said;
int net_rb_no_destination(void) { return g_rb_nodst; }
/* (0.2.89 norb, rb_net.c) the state behind a ranked Online match whose rollback did not start: the opponent of the last classic search, and the
 * rollback messages dropped because they came from another player than that opponent */
uint32_t net_rb_match_peer(void) { return g_rb_match_peer; }
long long net_rb_rx_other(void) { return (long long)g_rb_rx_other; }
/* (0.2.89 norb, SSBU_ONLINE_NORB_CUT, rb_net.c rbn_handshake) a ranked Online match whose rollback did not start is not played with the game's
 * own netcode: the game's traffic (Pia) to and from the other station of the gathering is dropped here for a while, so the game's own
 * netcode finds that station gone and ends the match the game's way, on both games (the other one sees this one gone). The lobby, the
 * game server's stream, the rollback session and every other station are untouched. Ended by net_game_cut(0, 0) (the next search's
 * waiting stage) or after ms. */
static volatile uint32_t g_cut_ip; static volatile LONG64 g_cut_until; static volatile LONG64 g_cut_in, g_cut_out;
void net_game_cut(uint32_t ip, int ms) {
    if (!ip || ms <= 0) { if (g_cut_ip) { printf("[online] the game's traffic with %u.%u.%u.%u flows again (%lld datagrams dropped in, %lld out)\n", g_cut_ip >> 24, (g_cut_ip >> 16) & 255, (g_cut_ip >> 8) & 255, g_cut_ip & 255, (long long)g_cut_in, (long long)g_cut_out); fflush(stdout); } g_cut_ip = 0; g_cut_until = 0; return; }
    InterlockedExchange64(&g_cut_in, 0); InterlockedExchange64(&g_cut_out, 0);
    InterlockedExchange64(&g_cut_until, (LONG64)(ms_now() + (uint64_t)ms)); g_cut_ip = ip;
}
static int game_cut(uint32_t ip) {
    uint32_t c = g_cut_ip;
    if (!c || (ip != c && c != 0xFFFFFFFFu) || ip == 0x0A0D0001u) return 0;      /* (0xFFFFFFFF: every other station; never the lobby's own address 10.13.0.1) */
    if (ms_now() >= (uint64_t)g_cut_until) { g_cut_ip = 0; return 0; }
    return 1;
}
/* the rollback messages on a direct path: DIRECT with this port on both ends (nothing of the game's uses it) */
#define RB_PORT 16
static volatile LONG g_rb_straight, g_rb_changes, g_rb_losses;
long net_rb_path_changes(void) { return g_rb_changes; }      /* rb_net.c: the way to the opponent changed: its round trips are measured afresh */
long net_rb_path_losses(void) { return g_rb_losses; }        /* a direct path to it was lost */
int net_rb_straight(void) { return g_rb_straight; }
static int rb_straight(uint32_t dst, const uint8_t *p, int n) {      /* 1: sent straight to dst */
    uint8_t b[24 + 1400]; struct sockaddr_in at; uint64_t t = ms_now(); LONG ok = 0;
    if (dst && g_npeers) {
        AcquireSRWLockShared(&g_peers_lock);
        for (int i = 0; i < g_npeers && !ok; i++) if (g_peers[i].ip == dst && fresh(&g_peers[i], t)) { ok = 1; at = g_peers[i].cand[g_peers[i].via].at; s64(b + 4, g_peers[i].secret); }
        ReleaseSRWLockShared(&g_peers_lock);
    }
    if (InterlockedExchange(&g_rb_straight, ok) != ok) {
        InterlockedIncrement(&g_rb_changes); if (!ok) InterlockedIncrement(&g_rb_losses);
        printf("[rbnet] rollback messages go %s\n", ok ? "straight to the other player (and through the lobby)" : "through the lobby"); fflush(stdout);
    }
    if (!ok || test_lost()) return (int)ok;
    hdr(b, T_DIRECT); s32(b + 12, g_ip); s32(b + 16, dst); s16(b + 20, RB_PORT); s16(b + 22, RB_PORT);
    memcpy(b + 24, p, (size_t)n);
    tx(b, 24 + n, &at); InterlockedIncrement64(&g_out_direct);
    return 1;
}
int net_rb_send(const void *msg, int n) {
    const uint8_t *p = msg;
    if (!net_rb_ready() || n <= 0 || n > 1400) return 0;
    uint32_t dst = nnldn_other_ip(), room = dst;
    if (!dst) dst = g_rb_match_peer;                    /* (R3 net3) the opponent the lobby found for this rollback match */
    uint32_t online_rb_peer(void); uint32_t onl = room || dst ? 0 : online_rb_peer();      /* (online-mm A3, SSBU_ONLINE_RB=1) the other station of the game's Online gathering */
    if (!dst) dst = onl;
    if (!dst) dst = g_rb_peer;
    if (!dst && g_mode == NET_MODE_LOBBY && !_stricmp(g_code, "public")) { InterlockedIncrement(&g_rb_nodst); return 0; }
    if (dst && dst != g_rb_dst_said) { char a[16]; g_rb_dst_said = dst; printf("[rbnet] rollback messages go to %s (%s)\n", ip_text(dst, a), room ? "the other player of this Local Wireless room" : dst == g_rb_match_peer ? "the opponent the lobby found" : onl ? "the other player of the game's Online match" : "the game that wrote to this one"); fflush(stdout); }
    /* (2026-12-29) a direct path to it: the message goes straight, and through the lobby as well: the copy that comes second is a pad the other
     * game has already (its frame says so), so a path lost in a fight stops nothing, and the lobby keeps the room's record as before. The pings
     * and the hints go one way only, the one the match is played on: the round trip measured is that way's. The match handshake (rb_net.c
     * RBH_*) goes through the lobby alone: some of its messages are answered, and sent twice each answer would be two, then four ... */
    int straight = p[0] >= 1 && p[0] <= 5 ? rb_straight(dst, p, n) : 0;   /* (rb.h RB_MSG_PADS .. RB_MSG_HINT) */
    if (straight && (p[0] == 3 || p[0] == 4 || p[0] == 5)) return 1;      /* (rb.h RB_MSG_PING, RB_MSG_PONG, RB_MSG_HINT) */
    uint8_t b[1500];
    hdr(b, T_RB); s64(b + 4, g_cookie); s32(b + 12, dst);
    memcpy(b + 16, p, (size_t)n);
    tx(b, 16 + n, &g_lobby);
    return 1;
}

/* ---------------------------------------------------------------- direct paths */
static void punch(Peer *q, int c, int ack, uint64_t word) {     /* (peers lock held) */
    uint8_t p[4 + 8 + 4 + 4 + 1 + 8];
    hdr(p, T_PUNCH);
    s64(p + 4, q->secret);
    s32(p + 12, g_ip);
    s32(p + 16, q->ip);
    p[20] = (uint8_t)ack;
    s64(p + 21, word);
    if (!test_lost()) tx(p, sizeof p, &q->cand[c].at);
}
static void hello(Peer *q, int c, uint64_t t) {
    Cand *k = &q->cand[c];
    k->prev = k->hello; k->prev_at = k->hello_at;
    k->hello = rnd64() | 1; k->hello_at = t;
    punch(q, c, 0, k->hello);
}

static void read_peers(const uint8_t *p, int n) {               /* PEERS body */
    if (n < 5) return;
    uint32_t version = g32(p);
    int count = p[4];
    if ((int32_t)(version - g_peers_version) <= 0 || count > MAX_PEERS || 5 + count * PEER_LEN > n) return;
    uint64_t t = ms_now();
    Peer next[MAX_PEERS];
    char lines[MAX_PEERS][120];
    int nl = 0;
    memset(next, 0, sizeof next);
    if (count) g_tried = 1;
    AcquireSRWLockExclusive(&g_peers_lock);
    for (int i = 0; i < count; i++) {
        const uint8_t *e = p + 5 + i * PEER_LEN, *a = e + 4 + NAME_LEN;
        Peer *q = &next[i];
        q->ip = g32(e);
        for (int k = 0; k < NAME_LEN; k++) q->name[k] = e[4 + k] && e[4 + k] < 0x20 ? '?' : (char)e[4 + k];
        q->secret = g64(a + 12);
        q->ncand = 1;
        q->cand[0].at.sin_family = AF_INET;
        q->cand[0].at.sin_addr.s_addr = htonl(g32(a));
        q->cand[0].at.sin_port = htons(g16(a + 4));
        if (g32(a + 6) && g16(a + 10) && (g32(a + 6) != g32(a) || g16(a + 10) != g16(a + 4))) {
            q->cand[1].at.sin_family = AF_INET;
            q->cand[1].at.sin_addr.s_addr = htonl(g32(a + 6));
            q->cand[1].at.sin_port = htons(g16(a + 10));
            q->ncand = 2;
        }
        const Peer *old = NULL;
        for (int j = 0; j < g_npeers && !old; j++) if (g_peers[j].ip == q->ip && g_peers[j].secret == q->secret) old = &g_peers[j];
        int same = old && old->ncand == q->ncand;
        for (int c = 0; same && c < q->ncand; c++) same = same_at(&old->cand[c].at, &q->cand[c].at);
        if (same) {
            q->state = old->state; q->via = old->via; q->since = old->since; q->last_ack = old->last_ack; q->last_rx = old->last_rx; q->rtt = old->rtt;
            q->next_hello = old->next_hello; q->acks = old->acks; q->acks_window = old->acks_window;
            q->learnt = old->learnt; q->learnt_at = old->learnt_at; q->heard = old->heard; q->answers = old->answers; q->strange = old->strange;
            memcpy(q->cand, old->cand, sizeof q->cand);
        } else {
            q->state = PS_PUNCHING;
            q->since = q->next_hello = t;
            if (nl < MAX_PEERS) snprintf(lines[nl++], sizeof lines[0], "%s (10.13.%u.%u) introduced%s: punching", q->name,
                                         q->ip >> 8 & 255, q->ip & 255, q->ncand > 1 ? " (also at home)" : "");      /* (never an address in the log) */
        }
    }
    memcpy(g_peers, next, sizeof next);
    g_npeers = count;
    g_peers_version = version;
    ReleaseSRWLockExclusive(&g_peers_lock);
    for (int i = 0; i < nl; i++) say("%s", lines[i]);
}

static void peers_tick(uint64_t t) {
    static uint64_t last_report;
    char lines[2 * MAX_PEERS][160];
    int nl = 0;
    AcquireSRWLockExclusive(&g_peers_lock);
    for (int i = 0; i < g_npeers; i++) {
        Peer *q = &g_peers[i];
        if (q->state == PS_DIRECT && t - q->last_ack >= FRESH_MS) {
            q->state = PS_RELAYED; q->since = q->next_hello = t;
            snprintf(lines[nl++], sizeof lines[0], "direct path to %s went quiet: through the lobby", q->name);
        } else if (q->state == PS_PUNCHING && t - q->since >= PUNCH_FOR_MS) {
            q->state = PS_RELAYED;
            snprintf(lines[nl++], sizeof lines[0], "no direct path to %s (router or firewall): through the lobby [hellos heard %d, from another address %d, answers %d]", q->name,
                     q->heard, q->strange, q->answers);
        }
        if (t >= q->next_hello) {
            q->next_hello = t + (q->state == PS_PUNCHING ? 200 : q->state == PS_DIRECT ? HELLO_MS : t - q->since < PUNCH_FOR_MS ? 400 : 5000);
            if (q->state == PS_DIRECT) hello(q, q->via, t);
            else for (int c = 0; c < 3; c++) if (has_cand(q, c)) hello(q, c, t);
        }
    }
    if (g_log >= 1 && t - last_report >= 10000 && (g_out_relay || g_out_direct || g_in_relay || g_in_direct)) {
        last_report = t;
        snprintf(lines[nl++], sizeof lines[0], "traffic: out %lld relayed + %lld direct, in %lld relayed + %lld direct; %d peer(s)%s",
                 (long long)g_out_relay, (long long)g_out_direct, (long long)g_in_relay, (long long)g_in_direct, g_npeers,
                 g_npeers ? (fresh(&g_peers[0], t) ? ", first direct" : ", first relayed") : "");
    }
    int report = last_report == t;
    ReleaseSRWLockExclusive(&g_peers_lock);
    for (int i = 0; i < nl; i++) say("%s", lines[i]);
    if (report && (g_tx_failed || g_tx_failed_lobby)) say("traffic: not sent by the system: %lld to the lobby, %lld to players", (long long)g_tx_failed_lobby, (long long)g_tx_failed);
    if (report && g_sim > 0) say("traffic: TEST line: %lld in, %lld out, %lld lost on purpose", (long long)g_sim_queued, (long long)g_sim_sent, (long long)g_sim_dropped);
}

/* (peers lock held) the introduced player whose secret this is, if it came from one of its addresses */
static Peer *peer_at(uint64_t secret, const struct sockaddr_in *from, int *cand) {
    for (int i = 0; i < g_npeers; i++) {
        if (g_peers[i].secret != secret) continue;
        for (int c = 0; c < 3; c++) if (has_cand(&g_peers[i], c) && same_at(&g_peers[i].cand[c].at, from)) { *cand = c; return &g_peers[i]; }
        return NULL;
    }
    return NULL;
}

/* (29/12, SSBU_ONLINE_DIRECT_LEARN, default 1; 0 = as before) (peers lock held) a hello with this pair's secret from an address the lobby did not
 * give: that player's PC has two connections, or its router uses another port towards us. It is answered there too. Not while the direct path
 * runs over the one learnt before, and one in 2 s at most. */
static Peer *peer_learn(uint64_t secret, uint32_t ip, const struct sockaddr_in *from, uint64_t t, int *cand) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("SSBU_ONLINE_DIRECT_LEARN"); on = !(e && *e == '0'); }
    for (int i = 0; i < g_npeers; i++) {
        Peer *q = &g_peers[i];
        if (q->secret != secret || q->ip != ip) continue;
        q->strange++;
        if (!on) return NULL;
        if (q->learnt && ((q->state == PS_DIRECT && q->via == 2) || t - q->learnt_at < 2000)) return NULL;
        memset(&q->cand[2], 0, sizeof q->cand[2]);
        q->cand[2].at = *from; q->learnt = 1; q->learnt_at = t;
        *cand = 2;
        return q;
    }
    return NULL;
}

static void from_player(const uint8_t *p, int n, const struct sockaddr_in *from) {
    uint64_t t = ms_now();
    int c = 0;
    if (n < 12 || test_lost()) return;
    uint64_t secret = g64(p + 4);
    if (p[3] == T_DIRECT && n >= 12 + 12) {
        const uint8_t *b = p + 12;
        uint32_t src = g32(b), dst = g32(b + 4);
        uint16_t sport = g16(b + 8), dport = g16(b + 10);
        int ok;
        AcquireSRWLockExclusive(&g_peers_lock);
        Peer *q = peer_at(secret, from, &c);
        ok = q && q->ip == src && (dst == g_ip || dst == VNET_BROADCAST || dst == 0xFFFFFFFFu) && sport != VNET_LDN_PORT && dport != VNET_LDN_PORT;
        if (ok) q->last_rx = t;
        ReleaseSRWLockExclusive(&g_peers_lock);
        if (ok && sport == RB_PORT && dport == RB_PORT) {   /* (2026-12-29) a rollback message, as T_RB of the lobby: only from the other player of this room */
            if (n > 24 && dst == g_ip && src == nnldn_other_ip()) { InterlockedIncrement64(&g_in_direct); g_rb_peer = src; rbn_rx(b + 12, n - 24); }
            return;
        }
        if (ok && game_cut(src)) { InterlockedIncrement64(&g_cut_in); return; }      /* (0.2.89 norb) */
        if (ok && nnldn_has_node(src)) {
            InterlockedIncrement64(&g_in_direct); InterlockedExchange64(&g_in_game_ms, (LONG64)ms_now());
            nnldn_deliver(src, sport, dst, dport, b + 12, (uint32_t)(n - 24));
        }
        return;
    }
    if (p[3] != T_PUNCH || n < 29) return;
    uint32_t from_ip = g32(p + 12), to_ip = g32(p + 16);
    int ack = p[20];
    uint64_t word = g64(p + 21);
    char line[160] = "";
    AcquireSRWLockExclusive(&g_peers_lock);
    Peer *q = peer_at(secret, from, &c);
    if (!q && !ack && to_ip == g_ip) q = peer_learn(secret, from_ip, from, t, &c);
    if (q && q->ip == from_ip && to_ip == g_ip) {
        Cand *k = &q->cand[c];
        if (ack) q->answers++; else q->heard++;
        if (ack) {
            uint64_t asked = word == k->hello ? k->hello_at : word == k->prev ? k->prev_at : 0;
            if (word && asked && t - asked < 2000) {
                if (word == k->hello) k->hello = 0; else k->prev = 0;
                q->rtt = (int)(t - asked);
                q->last_ack = q->last_rx = t;
                if (q->state != PS_DIRECT || (c == 1 && q->via == 0)) {
                    q->state = PS_DIRECT;
                    q->next_hello = t;                               /* relayed, the next one can be 5 s away: without answers meanwhile it went quiet again */
                    q->via = c;
                    snprintf(line, sizeof line, "%s: direct path %s (%d ms)", q->name, c == 2 ? "at the address its hellos come from" : c ? "at home" : "over the internet", q->rtt);
                }
            }
        } else {
            if (t - q->acks_window >= 1000) { q->acks_window = t; q->acks = 0; }
            if (q->acks++ < 10) {
                punch(q, c, 1, word);
                if (q->state != PS_DIRECT) hello(q, c, t);
            }
        }
    }
    ReleaseSRWLockExclusive(&g_peers_lock);
    if (line[0]) say("%s", line);
}

/* ---------------------------------------------------------------- sending */
void net_send(uint32_t src, uint16_t sport, uint32_t dst, uint16_t dport, const void *data, uint32_t len) {
    if (!g_joined || g_sock == INVALID_SOCKET || len > 65000) return;
    if (game_cut(dst)) { InterlockedIncrement64(&g_cut_out); return; }      /* (0.2.89 norb) */
    enum { HEAD_ROOM = 4 + 1 + 4 * MAX_PEERS };
    uint8_t stack[2048], *buf = HEAD_ROOM + 12 + len <= sizeof stack ? stack : malloc(HEAD_ROOM + 12 + len);
    if (!buf) return;
    uint8_t *body = buf + HEAD_ROOM, *h;
    s32(body, src); s32(body + 4, dst); s16(body + 8, sport); s16(body + 10, dport);
    memcpy(body + 12, data, len);
    int n = 12 + (int)len, bcast = dst == VNET_BROADCAST || dst == 0xFFFFFFFFu, nd = 0, sure = 0;
    struct { struct sockaddr_in at; uint64_t secret; uint32_t ip; int sure; } direct[MAX_PEERS];
    if (sport != VNET_LDN_PORT && dport != VNET_LDN_PORT) {
        uint64_t t = ms_now();
        AcquireSRWLockShared(&g_peers_lock);
        for (int i = 0; i < g_npeers; i++) {
            Peer *q = &g_peers[i];
            if (!bcast && q->ip != dst) continue;
            if (fresh(q, t)) { direct[nd].at = q->cand[q->via].at; direct[nd].secret = q->secret; direct[nd].ip = q->ip; sure += direct[nd].sure = !doubtful(q, t); nd++; }
        }
        ReleaseSRWLockShared(&g_peers_lock);
    }
    for (int i = 0; i < nd; i++) {
        h = body - 12;
        hdr(h, T_DIRECT);
        s64(h + 4, direct[i].secret);
        if (!test_lost()) tx(h, n + 12, &direct[i].at);
        InterlockedIncrement64(&g_out_direct);
    }
    if (!sure || bcast) {                       /* a broadcast also reaches the room's players not reached directly (or not for sure): the lobby sends it on */
        if (sure) {
            h = body - (5 + 4 * sure);
            hdr(h, T_BCAST);
            h[4] = (uint8_t)sure;
            for (int i = 0, k = 0; i < nd; i++) if (direct[i].sure) s32(h + 5 + 4 * k++, direct[i].ip);
        } else {
            h = body - 4;
            hdr(h, T_DATA);
        }
        tx(h, (int)(body - h) + n, &g_lobby);
        InterlockedIncrement64(&g_out_relay);
    }
    if (g_log >= 3) printf("[online] send %u bytes 10.13.%u.%u:%u -> %u.%u.%u.%u:%u (%d direct)\n", len, src >> 8 & 255, src & 255, sport,
                           dst >> 24, dst >> 16 & 255, dst >> 8 & 255, dst & 255, dport, nd);
    if (buf != stack) free(buf);
}

static volatile LONG64 g_rooms_wanted;                /* O1: when the room browser or the game's Rooms List last asked */
void net_list_rooms(uint32_t seq) {
    if (!g_joined) return;
    uint8_t p[17];
    hdr(p, T_LIST);
    s64(p + 4, g_cookie);
    s32(p + 12, seq);
    p[16] = (uint8_t)(g_list_other ? 1 : 0);        /* O1: also the rooms of other builds (an older lobby ignores the byte) */
    tx(p, sizeof p, &g_lobby);
    InterlockedExchange64(&g_rooms_wanted, (LONG64)ms_now());
}

/* ---------------------------------------------------------------- O1: the room browser (every room of this lobby code) */
void menu_popup(const char *title, const char *text);   /* menu.cpp (menu_stub.c: the log only) */
#define ROOMS_MAX 32
static SRWLOCK g_rooms_lock = SRWLOCK_INIT;
static NetRoom g_room_list[ROOMS_MAX], g_room_next[ROOMS_MAX];
static int g_nroom_list, g_nroom_next, g_rooms_answered;
static uint32_t g_rooms_seq;
static uint64_t g_rooms_sent, g_rooms_at;
static struct { uint32_t ip; char build[BUILD_LEN + 1]; } g_other[24];   /* the last game list's rooms of other builds */
static int g_nother;

static const char *build_version(const char *b, char *out, size_t n) {   /* "ssbu-recomp-ldn1-13.0.5+m..." -> "13.0.5" */
    const char *plus = strchr(b, '+'), *end = plus ? plus : b + strlen(b), *dash = end;
    while (dash > b && dash[-1] != '-') dash--;
    snprintf(out, n, "%.*s", (int)(end - dash), dash);
    return out;
}
static int build_base_len(const char *b) { const char *plus = strchr(b, '+'); return (int)(plus ? plus - b : (ptrdiff_t)strlen(b)); }
/* a mod-set block (count u8, count x (hash u32, length u8, name)) into entries; -1 if it is not one */
static int mods_read(const uint8_t *p, int n, ModEntry *out, int max) {
    if (n < 1 || p[0] > MODS_MAX) return -1;
    int count = p[0], k = 0, o = 1;
    for (int i = 0; i < count; i++) {
        if (o + 5 > n || p[o + 4] > MOD_NAME || o + 5 + p[o + 4] > n) return -1;
        if (k < max) {
            out[k].hash = g32(p + o);
            int l = p[o + 4];
            for (int c = 0; c < l; c++) out[k].name[c] = p[o + 5 + c] >= 0x20 && p[o + 5 + c] < 0x7f ? (char)p[o + 5 + c] : '?';
            out[k].name[l] = 0;
            k++;
        }
        o += 5 + p[o + 4];
    }
    return k;
}
static void list_join(char *out, size_t n, const char *what) {
    size_t t = strlen(out);
    snprintf(out + t, n - t, "%s%s", t ? ", " : "", what);
}
/* why this game cannot join a room of build b with mods m (known: the room's game named its mods); 0 = it can */
static int room_why(const char *b, int known, const ModEntry *m, int nm, char *out, size_t n) {
    out[0] = 0;
    if (!strcmp(b, g_build)) return 0;
    char theirs[24], mine[24];
    if (build_base_len(b) != build_base_len(g_build) || strncmp(b, g_build, (size_t)build_base_len(b))) {
        build_version(b, theirs, sizeof theirs); build_version(g_build, mine, sizeof mine);
        if (theirs[0] && mine[0] && strcmp(theirs, mine) && !strncmp(b, g_build, (size_t)(build_base_len(b) - (int)strlen(theirs))))
            snprintf(out, n, "Different version: this room is %s, you have %s", theirs, mine);
        else snprintf(out, n, "Different game build: this room is %.*s, you have %.*s", build_base_len(b), b, build_base_len(g_build), g_build);
        return 1;
    }
    if (!strchr(b, '+')) { known = 1; nm = 0; }      /* the room's game loads no mods */
    if (known < 0) { snprintf(out, n, "Different mods: this room uses another set of mods (F1 > Online names them)"); return 1; }
    if (!known) { snprintf(out, n, "Different mods: this room's game uses other mods (it is an older version that does not name them)"); return 1; }
    char missing[256] = "", other[256] = "", extra[256] = "";
    for (int i = 0; i < nm; i++) {
        int found = -1;
        for (int k = 0; k < g_nmods && found < 0; k++) if (!_stricmp(m[i].name, g_mods[k].name)) found = k;
        if (found < 0) list_join(missing, sizeof missing, m[i].name);
        else if (g_mods[found].hash != m[i].hash) list_join(other, sizeof other, m[i].name);
    }
    for (int k = 0; k < g_nmods; k++) {
        int found = 0;
        for (int i = 0; i < nm && !found; i++) found = !_stricmp(m[i].name, g_mods[k].name);
        if (!found) list_join(extra, sizeof extra, g_mods[k].name);
    }
    size_t t = 0;
    if (missing[0]) t += (size_t)snprintf(out + t, n - t, "MISSING: %s", missing);
    if (other[0] && t < n) t += (size_t)snprintf(out + t, n - t, "%sANOTHER COPY: %s (yours differs from the room's)", t ? "\n" : "", other);
    if (extra[0] && t < n) t += (size_t)snprintf(out + t, n - t, "%sNOT IN THIS ROOM: %s (turn them off to join)", t ? "\n" : "", extra);
    if (!t) snprintf(out, n, "Different mods (the same names, another set)");
    return 1;
}
static void rooms_ask(uint64_t t) {                 /* (client thread) */
    uint8_t p[16];
    hdr(p, T_ROOMS);
    s64(p + 4, g_cookie);
    s32(p + 12, ++g_rooms_seq);
    g_nroom_next = 0;
    tx(p, sizeof p, &g_lobby);
    g_rooms_sent = t;
}
static void rooms_info(const uint8_t *p, int n) {   /* (client thread) ROOM_INFO body */
    if (n < 4 + 4 + 3 + NAME_LEN + BUILD_LEN + 1 || g32(p) != g_rooms_seq || g_nroom_next >= ROOMS_MAX) return;
    NetRoom *r = &g_room_next[g_nroom_next];
    ModEntry m[MODS_MAX];
    memset(r, 0, sizeof *r);
    r->host = g32(p + 4);
    r->players = p[8]; r->most = p[9];
    r->open = p[10] & 1; r->mine = (p[10] & 2) != 0;
    r->closed = p[10] & 0x10 ? 1 : p[10] & 0x20 ? 2 : 0;      /* (room full) an SSBU Arena lobby of 25/11+: full / in a match */
    int known = (p[10] & 4) != 0, other_code = (p[10] & 8) != 0;      /* (online-mm) bit 8: the SSBU Arena lobby says the room's game code differs */
    for (int k = 0; k < NAME_LEN; k++) r->name[k] = p[11 + k] && p[11 + k] < 0x20 ? '?' : (char)p[11 + k];
    memcpy(r->build, p + 11 + NAME_LEN, BUILD_LEN);
    build_version(r->build, r->version, sizeof r->version);
    int nm = known ? mods_read(p + 11 + NAME_LEN + BUILD_LEN, n - (11 + NAME_LEN + BUILD_LEN), m, MODS_MAX) : 0;
    if (nm < 0) { nm = 0; known = 0; }
    r->mods_known = known;
    r->nmods = nm;
    for (int i = 0; i < nm; i++) list_join(r->mods, sizeof r->mods, m[i].name);
    if (!known && strchr(r->build, '+')) snprintf(r->mods, sizeof r->mods, "(not named: an older game)");
    r->joinable = !room_why(r->build, known, m, nm, r->why, sizeof r->why);
    if (r->joinable && other_code) {
        r->joinable = 0;
        snprintf(r->why, sizeof r->why, "Different game files: this room's game was built from other files than yours. Update both games "
                 "from the SSBU Arena launcher (it repairs a game whose files do not match)");
    }
    g_nroom_next++;
}
static void rooms_end(const uint8_t *p, int n) {    /* (client thread) ROOMS_END body */
    if (n < 5 || g32(p) != g_rooms_seq) return;
    AcquireSRWLockExclusive(&g_rooms_lock);
    memcpy(g_room_list, g_room_next, sizeof g_room_list[0] * (size_t)g_nroom_next);
    g_nroom_list = g_nroom_next;
    g_rooms_answered = 1;
    g_rooms_at = ms_now();
    ReleaseSRWLockExclusive(&g_rooms_lock);
    static int said = -1;
    if (g_nroom_list != said && g_log >= 1) {
        int other = 0;
        for (int i = 0; i < g_nroom_list; i++) other += !g_room_list[i].joinable && !g_room_list[i].mine;
        say("rooms of this lobby code: %d (%d of another version or mod set)", g_nroom_list, other);
        said = g_nroom_list;
    }
}
static void listing_build(uint32_t host, const char *b) {     /* (client thread) the build of a room of the game's list */
    AcquireSRWLockExclusive(&g_rooms_lock);
    int i = 0;
    while (i < g_nother && g_other[i].ip != host) i++;
    if (strcmp(b, g_build)) {
        if (i == g_nother && g_nother < 24) g_nother++;
        if (i < g_nother) { g_other[i].ip = host; snprintf(g_other[i].build, sizeof g_other[i].build, "%s", b); }
    } else if (i < g_nother) g_other[i] = g_other[--g_nother];
    ReleaseSRWLockExclusive(&g_rooms_lock);
}
int net_rooms_get(NetRoom *out, int max, int *state) {
    InterlockedExchange64(&g_rooms_wanted, (LONG64)ms_now());
    int n = 0;
    if (state) *state = g_cfg <= 0 ? 0 : !g_joined ? 1 : g_rooms_answered ? 3 : g_rooms_sent && ms_now() - g_rooms_sent > 3000 ? 2 : 1;
    if (g_cfg <= 0) return 0;
    AcquireSRWLockShared(&g_rooms_lock);
    n = g_nroom_list < max ? g_nroom_list : max;
    memcpy(out, g_room_list, sizeof *out * (size_t)n);
    ReleaseSRWLockShared(&g_rooms_lock);
    return n;
}
const char *net_build_id(void) { configure(); return g_build; }
const char *net_mods_text(void) { configure(); return g_mods_text; }
/* (online-mm, SSBU_ONLINE_NEX=1) the signed-in player's lobby ticket (the launcher's pass, renewed from SSBU_ONLINE_TICKET_FILE):
 * nnonline.c puts it in the id token that the game's NEX logs in with; 0 = none */
int net_lobby_ticket(char *out, size_t n) { configure(); if (!g_ticket[0] || !n) return 0; snprintf(out, n, "%s", g_ticket); return (int)strlen(out); }
/* (online-mm A2, SSBU_ONLINE_NEX_LOBBY=1) the lobby server's real address (nnonline.c: the game server runs beside the lobby, its
 * stream goes to that host); 0 = not known yet */
int net_lobby_real(uint32_t *ip, uint16_t *port) {
    if (g_cfg <= 0 || g_lobby.sin_family != AF_INET || !g_lobby.sin_addr.s_addr) return 0;
    *ip = ntohl(g_lobby.sin_addr.s_addr); *port = ntohs(g_lobby.sin_port); return 1;
}
/* (room full) nnldn.c join(): 1 = the room list (at most 10 s old) says the room of host takes no new player: full (its players
 * reach the limit the lobby gives) or, *cause 2, its players are in a match. 0 = not known (not listed, an older lobby, an old list) */
int net_room_full(uint32_t host, int *players, int *most, int *cause) {
    int r = 0;
    if (g_cfg <= 0) return 0;
    AcquireSRWLockShared(&g_rooms_lock);
    if (g_rooms_at && ms_now() - g_rooms_at < 10000)
        for (int i = 0; i < g_nroom_list && !r; i++)
            if (g_room_list[i].host == host && !g_room_list[i].mine && (g_room_list[i].closed || (g_room_list[i].most > 0 && g_room_list[i].players >= g_room_list[i].most))) {
                r = 1; *players = g_room_list[i].players; *most = g_room_list[i].most; *cause = g_room_list[i].closed == 2 ? 2 : 1;
            }
    ReleaseSRWLockShared(&g_rooms_lock);
    return r;
}
/* nnldn.c join(): 1 = this game must not join the room of host (another build): why says the cause, the popup shows it */
int net_room_refusal(uint32_t host, char *why, size_t n) {
    char b[BUILD_LEN + 1] = "", name[NAME_LEN + 1] = "";
    int found = 0;
    if (!n || g_cfg <= 0) return 0;
    why[0] = 0;
    AcquireSRWLockShared(&g_rooms_lock);
    for (int i = 0; i < g_nroom_list && !found; i++)
        if (g_room_list[i].host == host && !g_room_list[i].mine) {
            found = 1;
            if (!g_room_list[i].joinable) { snprintf(why, n, "%s", g_room_list[i].why); snprintf(name, sizeof name, "%s", g_room_list[i].name); snprintf(b, sizeof b, "%s", g_room_list[i].build); }
        }
    for (int i = 0; i < g_nother && !found; i++) if (g_other[i].ip == host) snprintf(b, sizeof b, "%s", g_other[i].build);
    ReleaseSRWLockShared(&g_rooms_lock);
    if (!b[0]) return 0;
    if (!found || !why[0]) room_why(b, -1, NULL, 0, why, n);
    if (!why[0]) return 0;
    char title[80];
    snprintf(title, sizeof title, "Cannot join %s's room", name[0] ? name : "this");
    say("refused to join the room of 10.13.%u.%u (build %s): %s", host >> 8 & 255, host & 255, b, why);
    menu_popup(title, why);
    return 1;
}

/* ---------------------------------------------------------------- O2: matchmaking ("Find an opponent", F1 > Online)
 * net_match_find() starts a search: the client thread sends MATCH (op 1, a new search id) every 2 s while it searches or
 * is matched; the lobby answers each with MATCH_STATE (and sends one by itself when something changes). The lobby picks
 * the host. Nothing is driven in the game's menus: the host is told to create a room (Local Wireless > Create Room), the
 * other to open Local Wireless > Rooms List, where nnldn.c puts the host's room first (net_match_host). A popup says
 * each step over the game; F1 > Online shows the state. TEST SWITCH SSBU_MATCH_TEST=1 (default off): the search starts
 * by itself once the lobby answered (log "[online] match: ..."; input marks @match:host, @match:join, @match:room-open,
 * @match:together for an input sequence). */
void input_mark(const char *what);                      /* nnhid.c */
static SRWLOCK g_mm_lock = SRWLOCK_INIT;
static NetMatch g_mm = {MM_IDLE};
static volatile LONG g_mm_want, g_mm_cancel;            /* searching / matched (MATCH op 1 every 2 s); cancels left to send */
static uint32_t g_mm_id;
static volatile LONG g_mm_kind = 1;                     /* (R3 net3) MATCH op of the search: 1 a Local Wireless search, 2 a rollback-match search */
static uint64_t g_mm_tx, g_mm_asked;                    /* (client thread) last MATCH sent; when the search was asked (no answer yet) */
static int g_mm_room_said;
static const char *mm_name(int st) {
    static const char *n[] = {"idle", "searching", "matched", "timeout", "the other player left", "together", "expired", "asking", "older lobby", "off",
                              "needs an account", "blocked (fair play)"};
    return st >= 0 && st <= MM_BLOCKED ? n[st] : "?";
}
static void mm_find(int kind) {
    if (!net_online()) return;
    AcquireSRWLockExclusive(&g_mm_lock);
    g_mm_id = (uint32_t)rnd64() | 1;
    memset(&g_mm, 0, sizeof g_mm);
    g_mm.state = MM_ASKING;
    g_mm.kind = kind;
    g_mm_room_said = 0;
    InterlockedExchange(&g_mm_kind, kind);
    g_rb_match_peer = 0;                                /* (a new search: the last opponent's messages are not taken any more) */
    ReleaseSRWLockExclusive(&g_mm_lock);
    InterlockedExchange(&g_mm_cancel, 0);
    InterlockedExchange(&g_mm_want, 1);
    g_mm_tx = 0;
    say("match: searching for an opponent%s (build %s, code %s)", kind == 2 ? " for a rollback match (Smash versus)" : "", g_build, g_code);
}
void net_match_find(void) { mm_find(1); }
void net_match_find_rb(void) { mm_find(2); }
void net_match_cancel(void) {
    AcquireSRWLockExclusive(&g_mm_lock);
    int was = g_mm.state;
    if (was == MM_SEARCHING || was == MM_MATCHED || was == MM_ASKING) g_mm.state = MM_IDLE;
    ReleaseSRWLockExclusive(&g_mm_lock);
    if (InterlockedExchange(&g_mm_want, 0)) { InterlockedExchange(&g_mm_cancel, 3); g_mm_tx = 0; say("match: cancelled (%s)", mm_name(was)); }
}
uint32_t net_match_host(void) {
    AcquireSRWLockShared(&g_mm_lock);
    uint32_t h = g_mm.state == MM_MATCHED && g_mm.role == MM_ROLE_JOIN ? g_mm.peer : 0;
    ReleaseSRWLockShared(&g_mm_lock);
    return h;
}
void net_match_get(NetMatch *o) {
    if (g_cfg <= 0) { memset(o, 0, sizeof *o); o->state = MM_OFFLINE; o->players = o->searching = o->code_players = -1; return; }
    AcquireSRWLockShared(&g_mm_lock);
    *o = g_mm;
    ReleaseSRWLockShared(&g_mm_lock);
    if (!g_joined) { o->players = o->searching = o->code_players = -1; if (o->state == MM_IDLE) o->state = MM_OFFLINE; return; }
    if (o->state != MM_SEARCHING && o->state != MM_MATCHED) {   /* (the lobby's own counts between searches: PONG) */
        o->players = (int)g_players; o->searching = (int)g_searching; o->code_players = (int)g_code_players;
    } else o->code_players = (int)g_code_players;
}
static void mm_send(int op) {                           /* (client thread) */
    uint8_t p[4 + 8 + 1 + 4];
    hdr(p, T_MATCH);
    s64(p + 4, g_cookie);
    p[12] = (uint8_t)op;
    s32(p + 13, g_mm_id);
    tx(p, sizeof p, &g_lobby);
}
/* (0.2.53, SSBU_ONLINE_RESULT) a ranked Online match's RESULT (online_elo.c builds the body): sent every second until the lobby's final
 * VERDICT (verdict 1..4) or 30 s; each VERDICT (and the second one with the database's elo, "EL" flag 2) goes to online_elo_verdict
 * once per verdict and elo kind. An older lobby answers nothing: the game just stops after 30 s. NET_CLIENT_LEVEL 6 tells the
 * lobby this game sends it (rk_native_min_level). */
static SRWLOCK g_rk_lock = SRWLOCK_INIT;
static SrQueue g_rk; static volatile LONG g_rk_on;      /* (0.2.58) up to 192 bytes: a room's RESULT (room_mastery.c). (Ranked sets, set_result.h) one, or a few while the switch is on; g_rk_on: how many */
static struct { uint64_t gid; int key; } g_rk_shown[SR_WAIT] = {{0, -1}, {0, -1}, {0, -1}, {0, -1}}; static int g_rk_shown_n;
static int rk_room(void) { return ranked_sets_on() ? SR_WAIT : 1; }
static void rk_put(const uint8_t *body, int n, uint64_t gid) {
    if (n < 61 || n > SR_BODY) return;
    AcquireSRWLockExclusive(&g_rk_lock);
    int lost = sr_put(&g_rk, rk_room(), body, n, gid);
    InterlockedExchange(&g_rk_on, g_rk.n);
    ReleaseSRWLockExclusive(&g_rk_lock);
    if (lost && ranked_sets_on()) say("ranked: a result without a verdict was given up for match %08x", (unsigned)gid);
}
void online_elo_verdict(uint64_t gid, int v, int winner, int reason, const char *text, const uint8_t *el, int el_n);      /* online_elo.c */
void net_ranked_result(const uint8_t *body, int n, uint64_t gid) {      /* (0.2.78) n: 61, or more with online_elo.c's "RH" block */
    rk_put(body, n, gid);
}
/* (0.2.58, room_mastery.c SSBU_ROOM_MASTERY) a room match's RESULT: the same 61 bytes + our "RX" extension (n bytes in all), game id
 * "RM" | match id; sent the same way (every second until a final VERDICT, 30 s at most). One match at a time: it takes the slot. */
void net_room_result(const uint8_t *body, int n, uint64_t gid) {
    rk_put(body, n, gid);
}
static void rk_tick(uint64_t t) {                       /* (client thread, joined) */
    if (!g_rk_on) return;
    for (int i = 0; i < SR_WAIT; i++) {
    uint8_t p[4 + 8 + SR_BODY]; int len = 0;
    AcquireSRWLockExclusive(&g_rk_lock);
    if (i >= g_rk.n) { ReleaseSRWLockExclusive(&g_rk_lock); return; }
    SrResult *r = &g_rk.r[i];
    if (!r->t0) r->t0 = t;
    int stop = t - r->t0 > 30000, due = t - r->tx >= 1000;
    if (due && !stop) { hdr(p, T_RESULT); s64(p + 4, g_cookie); memcpy(p + 12, r->body, (size_t)r->len); len = 12 + r->len; r->tx = t; }
    uint64_t gid = r->gid;
    if (stop) { sr_drop(&g_rk, i); InterlockedExchange(&g_rk_on, g_rk.n); }
    ReleaseSRWLockExclusive(&g_rk_lock);
    if (stop) { say("%s: no verdict from the lobby for match %08x in 30 s (an older lobby?)", (gid >> 48) == 0x524D ? "room mastery" : "ranked", (unsigned)gid); return; }
    if (due && len) tx(p, len, &g_lobby);
    }
}
static void rk_verdict(const uint8_t *b, int n) {      /* (client thread) a VERDICT body: id u64, version, verdict, winner, reason, text[64], "EL" block */
    uint64_t gid = g64(b); int v = b[9], w = b[10], why = b[11];
    char text[65]; memcpy(text, b + 12, 64); text[64] = 0;
    if (v == 0) return;                                 /* (pending: the other game's result is awaited) */
    AcquireSRWLockExclusive(&g_rk_lock);
    sr_drop(&g_rk, sr_find(&g_rk, gid)); InterlockedExchange(&g_rk_on, g_rk.n);
    ReleaseSRWLockExclusive(&g_rk_lock);
    { void online_mastery_verdict(uint64_t gid, const uint8_t *body, int n); online_mastery_verdict(gid, b, n); }      /* (22/11) the "MP" block: online_mastery.c */
    int has_el = n >= 76 + 4 + 68 && b[76] == 'E' && b[77] == 'L', key = v * 256 + (has_el ? b[79] : 0);
    for (int i = 0; i < rk_room(); i++) if (gid == g_rk_shown[i].gid && key == g_rk_shown[i].key) return;      /* (every RESULT sent gets the same answer) */
    { int i = g_rk_shown_n++ % rk_room(); g_rk_shown[i].gid = gid; g_rk_shown[i].key = key; }
    online_elo_verdict(gid, v, w, why, text, has_el ? b + 76 : NULL, has_el ? n - 76 : 0);
}
/* (0.2.84, rules at queue) when the player enters the ranked search the game tells the lobby the hash of the rule it will play:
 *  24 RULES        client: cookie u64, op u8 (1 = entering the ranked queue), path u8 (1 the game's Online mode, 2 classic),
 *                          version u8 (ranked_rule.h RR_VERSION), hash u32, flags u8 (1 the rule was written, 2 the game finds it official)
 *  25 RULES_STATE  lobby:  hash u32, verdict u8 (0 official, 1 not official but noted (ranked_rule_check log / off), 2 refused (void)),
 *                          text[96] (a message for the player, NUL padded)
 * Sent every 250 ms until the answer or the wait ends. An older lobby ignores type 24 (no answer: the search goes on); a newer lobby
 * that never got RULES from a game (an older game) takes it as "unknown" (rb_lobby.c). */
static volatile LONG g_rq_on, g_rq_verdict = -1; static uint32_t g_rq_hash; static uint8_t g_rq_path, g_rq_ver, g_rq_flags; static uint64_t g_rq_tx;
static char g_rq_text[97];
static void rq_tick(uint64_t t) {                       /* (client thread, joined) */
    if (!g_rq_on || t - g_rq_tx < 250) return;
    uint8_t p[4 + 8 + 3 + 4 + 1];
    hdr(p, T_RULES); s64(p + 4, g_cookie); p[12] = 1; p[13] = g_rq_path; p[14] = g_rq_ver; s32(p + 15, g_rq_hash); p[19] = g_rq_flags;
    tx(p, (int)sizeof p, &g_lobby); g_rq_tx = t;
}
/* (29/12) the fighter chosen on the game's Online select, for the lobby's Ranked search by rating (a rating is per fighter, and the game's
 * own search does not name it):
 *  24 RULES        client: cookie u64, op u8 (2 = the fighter chosen), path u8 (1), version u8 (1), ui_chara u64
 * Three times at each change (250 ms apart), again when the player comes back to the Online modes. No answer. An older lobby reads op 1 only
 * and drops it; without it the lobby takes the fighter played last. SSBU_SEARCH_FIGHTER=0: never sent. */
static void fg_tick(uint64_t t) {                       /* (client thread, joined) */
    static int on = -1, left; static uint64_t last, tx_at, ch;
    if (on < 0) { const char *e = getenv("SSBU_SEARCH_FIGHTER"); on = !e || e[0] != '0'; }
    if (!on || t - tx_at < 250) return;
    uint64_t online_search_fighter(void); uint64_t now = online_search_fighter(); tx_at = t;
    if (now != last) { last = now; if (now) { ch = now; left = 3; say("online select: fighter %016llx (told the lobby for the Ranked search)", (unsigned long long)now); } }
    if (left <= 0) return;
    uint8_t p[4 + 8 + 3 + 8]; left--;
    hdr(p, T_RULES); s64(p + 4, g_cookie); p[12] = 2; p[13] = 1; p[14] = 1; s64(p + 15, ch);
    tx(p, (int)sizeof p, &g_lobby);
}
static void rq_state(const uint8_t *b, int n) {        /* (client thread) a RULES_STATE body */
    if (!g_rq_on || n < 5 || g32(b) != g_rq_hash) return;
    int k = n - 5 < 96 ? n - 5 : 96; memcpy(g_rq_text, b + 5, (size_t)k); g_rq_text[k] = 0;
    InterlockedExchange(&g_rq_verdict, b[4] > 2 ? 1 : b[4]);
    InterlockedExchange(&g_rq_on, 0);
}
/* ranked_rule.c: returns the lobby's verdict (0 / 1 / 2), -1 no answer in wait_ms (an older lobby), -2 not connected */
int net_ranked_rules(uint32_t hash, int path, int version, int flags, int wait_ms, char *text, int tn) {
    if (text && tn) text[0] = 0;
    if (!net_rb_ready()) return -2;
    g_rq_hash = hash; g_rq_path = (uint8_t)path; g_rq_ver = (uint8_t)version; g_rq_flags = (uint8_t)flags; g_rq_tx = 0; g_rq_text[0] = 0;
    InterlockedExchange(&g_rq_verdict, -1); InterlockedExchange(&g_rq_on, 1);
    for (int w = 0; w < wait_ms && g_rq_verdict < 0; w += 20) Sleep(20);
    InterlockedExchange(&g_rq_on, 0);
    int v = (int)g_rq_verdict;
    if (v >= 0 && text && tn) snprintf(text, (size_t)tn, "%s", g_rq_text);
    return v;
}
static void mm_tick(uint64_t t) {                       /* (client thread, joined) */
    static int test = -1;
    if (test < 0) { const char *e = getenv("SSBU_MATCH_TEST"); test = e && e[0] == '1'; if (test) { say("match: TEST: searching by itself (SSBU_MATCH_TEST=1)"); net_match_find(); } }
    if (g_mm_cancel > 0) {
        if (t - g_mm_tx >= 300) { mm_send(0); g_mm_tx = t; InterlockedDecrement(&g_mm_cancel); }
        return;
    }
    if (!g_mm_want || t - g_mm_tx < 2000) return;
    if (!g_mm_tx) g_mm_asked = t;
    mm_send((int)g_mm_kind);
    g_mm_tx = t;
    AcquireSRWLockExclusive(&g_mm_lock);
    int old = g_mm.state == MM_ASKING && t - g_mm_asked > 6500;
    if (old) g_mm.state = MM_OLD_LOBBY;
    ReleaseSRWLockExclusive(&g_mm_lock);
    if (old) {
        InterlockedExchange(&g_mm_want, 0);
        say("match: the lobby does not answer MATCH%s (an older lobby server): no matchmaking there", g_mm_kind == 2 ? " for a rollback match" : "");
        if (g_mm_kind != 2) menu_popup("Find an opponent", "This lobby server is an older version: it cannot find opponents.\nCreate a room yourself (Local Wireless > Create Room) or look at F1 > Online.");
    }
}
static void mm_state(const uint8_t *p, uint64_t t) {    /* (client thread) a MATCH_STATE body */
    uint32_t id = g32(p);
    int st = p[4], role = p[5], flags = p[6];
    if (st == 7) st = MM_NO_ACCOUNT; else if (st == 8) st = MM_BLOCKED;      /* (0.2.37) the lobby's 7 / 8: this game's own numbers are taken */
    if (id != g_mm_id || (st > MM_EXPIRED && st != MM_NO_ACCOUNT && st != MM_BLOCKED)) return;
    char name[NAME_LEN + 1];
    for (int k = 0; k < NAME_LEN; k++) name[k] = p[11 + k] && p[11 + k] < 0x20 ? '?' : (char)p[11 + k];
    name[NAME_LEN] = 0;
    if (!name[0]) snprintf(name, sizeof name, "the other player");
    AcquireSRWLockExclusive(&g_mm_lock);
    int was = g_mm.state, want = g_mm_want;
    if (!want) {                                        /* cancelled (or over): the lobby's IDLE ends the cancel; anything else is late */
        if (st == MM_IDLE) InterlockedExchange(&g_mm_cancel, 0);
        ReleaseSRWLockExclusive(&g_mm_lock);
        return;
    }
    int open_before = g_mm.room_open;
    g_mm.state = st;
    g_mm.role = role;
    g_mm.room_open = flags & 1;
    g_mm.peer = g32(p + 7);
    memcpy(g_mm.peer_name, name, sizeof g_mm.peer_name);
    g_mm.searching = g16(p + 43);
    g_mm.players = g16(p + 45);
    g_mm.waited_s = g16(p + 47);
    int room_new = st == MM_MATCHED && role == MM_ROLE_JOIN && g_mm.room_open && (!open_before || was != MM_MATCHED) && !g_mm_room_said;
    if (room_new) g_mm_room_said = 1;
    int rbk = g_mm.kind == 2;
    if (rbk && (st == MM_MATCHED || st == MM_TOGETHER) && g_mm.peer) g_rb_match_peer = g_mm.peer;
    ReleaseSRWLockExclusive(&g_mm_lock);
    if (st >= MM_TIMEOUT) InterlockedExchange(&g_mm_want, 0);
    (void)t;
    if (rbk) {                                          /* (R3 net3) a rollback-match search: rb_net.c's box shows every step; log lines + a mark only */
        if (st == MM_MATCHED && was != MM_MATCHED) { uint32_t ip = g32(p + 7);
            say("match: matched with %s (10.13.%u.%u) for a rollback match: this game is player %d", name, ip >> 8 & 255, ip & 255, role == MM_ROLE_HOST ? 1 : 2); input_mark("match:rb"); }
        else if (st != was && (st == MM_NO_ACCOUNT || st == MM_BLOCKED)) say("match (rollback): %s", mm_name(st));
        else if (st != was && st >= MM_TIMEOUT) {
            static const char *line[] = {"", "", "", "no opponent found in time", "the other player cancelled or left", "both games exchange rollback messages", "the match expired"};
            say("match (rollback): %s%s%s", line[st], st == MM_TIMEOUT ? "" : ": ", st == MM_TIMEOUT ? "" : name);
        } else if (st == MM_SEARCHING && was == MM_ASKING) say("match: the lobby is searching for a rollback match (%d of %d players of this build searching)", g16(p + 43), g16(p + 45));
        return;
    }
    char text[256], title[96];
    if (st == MM_MATCHED && was != MM_MATCHED) {
        uint32_t ip = g32(p + 7);
        say("match: matched with %s (10.13.%u.%u): %s", name, ip >> 8 & 255, ip & 255, role == MM_ROLE_HOST ? "this game hosts" : "this game joins their room");
        snprintf(title, sizeof title, "Matched with %s", name);
        if (role == MM_ROLE_HOST) {
            snprintf(text, sizeof text, "You host: Local Wireless > Create Room (or keep your open room).\nAccept %s's request when it appears.", name);
            input_mark("match:host");
        } else if (flags & 1) {
            snprintf(text, sizeof text, "%s hosts and their room is open:\nLocal Wireless > Rooms List, their room is first. Join it.", name);
            input_mark("match:join");
        } else {
            snprintf(text, sizeof text, "%s hosts: open Local Wireless > Rooms List,\ntheir room will be first as soon as they create it.", name);
            input_mark("match:join");
        }
        menu_popup(title, text);
        if (room_new) { say("match: %s's room is open", name); input_mark("match:room-open"); }
    } else if (room_new) {
        say("match: %s's room is open", name);
        snprintf(title, sizeof title, "%s's room is open", name);
        menu_popup(title, "Local Wireless > Rooms List: their room is first. Join it.");
        input_mark("match:room-open");
    } else if (st != was && st == MM_NO_ACCOUNT) {
        say("match: the lobby needs a signed-in account for this search");
        menu_popup("Sign in to play online", "This search needs your SSBU Arena account.\nClose the game, sign in in the SSBU Arena launcher and press PLAY.");
    } else if (st != was && st == MM_BLOCKED) {
        say("match: blocked by the fair play record");
        menu_popup("Matchmaking blocked", "Your account cannot search for matches for now (fair play: too many disputed or unfinished matches).\nRooms with friends still work.");
    } else if (st != was && st >= MM_TIMEOUT) {
        static const char *line[] = {"", "", "", "no opponent found in time", "the other player cancelled or left", "both in the same room", "the match expired (no room together in time)"};
        say("match: %s%s%s", line[st], st == MM_TIMEOUT ? "" : ": ", st == MM_TIMEOUT ? "" : name);
        if (st == MM_TIMEOUT) menu_popup("No opponent found", "Nobody with your version and mods searched in time.\nTry again later (F1 > Online > Find an opponent), or create a room.");
        else if (st == MM_PEER_LEFT) { snprintf(title, sizeof title, "Match with %s cancelled", name); menu_popup(title, "They cancelled or left the lobby. F1 > Online > Find an opponent searches again."); }
        else if (st == MM_TOGETHER) { snprintf(title, sizeof title, "In a room with %s", name); menu_popup(title, "Have a good match!"); input_mark("match:together"); }
        else { snprintf(title, sizeof title, "Match with %s expired", name); menu_popup(title, "You did not meet in a room in time. F1 > Online > Find an opponent searches again."); }
    } else if (st == MM_SEARCHING && was == MM_ASKING) say("match: the lobby is searching (%d of %d players of this build searching)", g16(p + 43), g16(p + 45));
}

/* ---------------------------------------------------------------- the client thread */
static uint32_t outbound_ip(void) {                 /* the address this PC goes out on (no packet is sent) */
    SOCKET s = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a = {0};
    int len = sizeof a;
    uint32_t ip = 0;
    a.sin_family = AF_INET;
    a.sin_port = htons(53);
    inet_pton(AF_INET, "192.0.2.1", &a.sin_addr);  /* (TEST-NET-1: only the route is looked up) */
    if (s != INVALID_SOCKET && !connect(s, (struct sockaddr *)&a, sizeof a) && !getsockname(s, (struct sockaddr *)&a, &len)) ip = ntohl(a.sin_addr.s_addr);
    if (s != INVALID_SOCKET) closesocket(s);
    return ip;
}

static int lookup(const char *text, uint16_t default_port, struct sockaddr_in *out) {     /* "host[:port]" */
    char host[256];
    snprintf(host, sizeof host, "%s", text);
    uint16_t port = default_port;
    char *colon = strrchr(host, ':');
    if (colon) { *colon = 0; if (atoi(colon + 1) > 0) port = (uint16_t)atoi(colon + 1); }
    struct addrinfo hints = {0}, *res = NULL;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(host, NULL, &hints, &res) || !res) return 0;
    *out = *(struct sockaddr_in *)res->ai_addr;
    out->sin_port = htons(port);
    freeaddrinfo(res);
    return 1;
}
static int test_loopback(void) {                /* SSBU_ONLINE_LOOPBACK=1 (test runs): every socket on 127.0.0.1 only, so the many
                                                 * test exes of one PC do not each raise the Windows firewall prompt */
    static int v = -1; if (v < 0) { const char *e = getenv("SSBU_ONLINE_LOOPBACK"); v = e && e[0] == '1'; } return v;
}
static void bind_client(int loopback_only) {    /* (client thread) binds g_sock; loopback_only: the lobby is on this PC */
    if (test_loopback()) loopback_only = 1;
    g_loopback = loopback_only;
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons(g_local_port);
    a.sin_addr.s_addr = loopback_only ? htonl(INADDR_LOOPBACK) : INADDR_ANY;
    if (bind(g_sock, (struct sockaddr *)&a, sizeof a)) say("cannot bind UDP port %u (error %d)", g_local_port, WSAGetLastError());
    int len = sizeof a;
    if (!getsockname(g_sock, (struct sockaddr *)&a, &len)) g_lan_port = ntohs(a.sin_port);
    g_lan_ip = loopback_only ? INADDR_LOOPBACK : outbound_ip();
}
static SOCKET client_socket(void) {
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return s;
    DWORD timeout = 50, bytes = 0;
    BOOL off = FALSE;
    int big = 1 << 20;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof timeout);
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, (const char *)&big, sizeof big);
#ifdef __APPLE__
    big = 65536;                                 /* (macOS: 9216, and a longer datagram is refused) */
    setsockopt(s, SOL_SOCKET, SO_SNDBUF, (const char *)&big, sizeof big);
#endif
    WSAIoctl(s, SIO_UDP_CONNRESET, &off, sizeof off, NULL, 0, &bytes, NULL, NULL);   /* (no ICMP errors on receive) */
    return s;
}
/* (29/12, SSBU_ONLINE_DIRECT_RESCUE, default 1; 0 = as before) (client thread) a direct path was tried, there is none, and the lobby no longer
 * answers this game's PINGs: whatever the try did to this connection, the room must not pay for it. A new socket takes over at once; its JOIN has
 * the same nonce, so the lobby keeps this game's place, address and room (a game whose router gave it a new port does the same). No more direct
 * paths until the game is started again. In time for the room's host (it lets a silent player go after 6 s) and for a match (5 s). */
#define MUTE_MS 2500
static int muted(uint64_t t) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("SSBU_ONLINE_DIRECT_RESCUE"); on = !(e && *e == '0'); }
    if (!on || !g_tried || !g_direct || g_mode != NET_MODE_LOBBY || g_unanswered < 2 || t - g_last_pong < MUTE_MS) return 0;
    for (int i = 0; i < g_npeers; i++) if (fresh(&g_peers[i], t)) return 0;      /* (the players hear each other: it is the lobby that is away) */
    return 1;
}
static void rescue(void) {
    SOCKET s = client_socket();
    if (s == INVALID_SOCKET) { g_direct = 0; return; }
    struct sockaddr_in a = {0};
    int len = sizeof a;
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = g_loopback ? htonl(INADDR_LOOPBACK) : INADDR_ANY;
    if (bind(s, (struct sockaddr *)&a, sizeof a)) { closesocket(s); g_direct = 0; return; }
    if (!getsockname(s, (struct sockaddr *)&a, &len)) g_lan_port = ntohs(a.sin_port);
    g_direct = 0; g_unanswered = 0; g_rejoining = 1;
    AcquireSRWLockExclusive(&g_peers_lock); g_npeers = 0; g_peers_version = 0; ReleaseSRWLockExclusive(&g_peers_lock);
    g_sock = s;                                  /* (the old one stays open: another thread may be sending with it) */
    say("the lobby does not hear this game since the direct try: a new connection to it, and no more direct paths (not sent by the system: %lld to the lobby, %lld to players)",
        (long long)g_tx_failed_lobby, (long long)g_tx_failed);
}
static int resolve(void) {
    if (!lookup(g_server, VNET_DEFAULT_PORT, &g_lobby)) return 0;
    bind_client((ntohl(g_lobby.sin_addr.s_addr) >> 24) == 127);      /* (lobby on this PC: loopback only) */
    return 1;
}

/* ---------------------------------------------------------------- no server: room codes, STUN, the in-game lobby */
#include "net_minilobby.c"                      /* the lobby of tools_net/ssbu_lobby.py in C: runs inside the host's game */
#include "net_upnp.c"                           /* UPnP-IGD port mapping (HOST mode, online_upnp) */

/* A room code is an IPv4 address and a UDP port (6 bytes) in Crockford base32: 10 characters, shown as XXXXX-XXXXX.
 * Reading it ignores '-', spaces and case; O reads as 0, I and L as 1. "a.b.c.d:port" is accepted as well. */
static const char B32[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
static void code_of(uint32_t ip, uint16_t port, char *out) {   /* out: 12 bytes */
    uint64_t v = (uint64_t)ip << 16 | port;
    char t[10];
    for (int i = 9; i >= 0; i--) { t[i] = B32[v & 31]; v >>= 5; }
    memcpy(out, t, 5); out[5] = '-'; memcpy(out + 6, t + 5, 5); out[11] = 0;
}
static int code_read(const char *s, struct sockaddr_in *out) {
    if (strchr(s, '.')) return lookup(s, VNET_DEFAULT_PORT, out);
    uint64_t v = 0;
    int n = 0;
    for (; *s; s++) {
        int c = toupper((unsigned char)*s), d;
        if (c == '-' || c == ' ') continue;
        if (c == 'O') c = '0'; else if (c == 'I' || c == 'L') c = '1';
        const char *k = strchr(B32, c);
        if (!k || !c) return 0;
        d = (int)(k - B32);
        v = v << 5 | (uint64_t)d;
        n++;
    }
    if (n != 10 || !(v & 0xffff)) return 0;
    memset(out, 0, sizeof *out);
    out->sin_family = AF_INET;
    out->sin_addr.s_addr = htonl((uint32_t)(v >> 16));
    out->sin_port = htons((uint16_t)v);
    return 1;
}
static char g_room_code[64];
static char g_lan_code[16], g_upnp_text[192];           /* U1 (the Online page of the settings menu): HOST mode's code for the same network, the UPnP result */
const char *net_room_code(void) { return g_room_code; }
const char *net_lan_code(void) { return g_lan_code; }
const char *net_upnp_result(void) { return g_upnp_text; }
int net_mode(void) { configure(); return g_mode; }

/* STUN (RFC 5389) Binding request from socket s: the public address the router gives that socket's port. 0 = no answer. */
static int stun_query(SOCKET s, uint32_t *ip, uint16_t *port) {
    struct sockaddr_in srv;
    if (!g_stun[0] || !lookup(g_stun, 3478, &srv)) return 0;
    uint8_t q[20] = {0, 1, 0, 0, 0x21, 0x12, 0xa4, 0x42}, r[512];
    for (int i = 8; i < 20; i++) q[i] = (uint8_t)rnd64();
    for (int tries = 0; tries < 3; tries++) {
        sendto(s, (const char *)q, sizeof q, 0, (struct sockaddr *)&srv, sizeof srv);
        uint64_t until = ms_now() + 700;
        while (ms_now() < until) {
            struct sockaddr_in from; int fl = sizeof from;
            int n = recvfrom(s, (char *)r, sizeof r, 0, (struct sockaddr *)&from, &fl);
            if (n < 20 || r[0] != 1 || r[1] != 1 || memcmp(r + 4, q + 4, 16)) continue;
            for (int o = 20; o + 4 <= n;) {                 /* attributes: 0x20 XOR-MAPPED-ADDRESS, 0x01 MAPPED-ADDRESS */
                int type = g16(r + o), len = g16(r + o + 2);
                if (o + 4 + len > n) break;
                if ((type == 0x20 || type == 0x01) && len >= 8 && r[o + 5] == 1) {
                    *port = g16(r + o + 6); *ip = g32(r + o + 8);
                    if (type == 0x20) { *port ^= 0x2112; *ip ^= 0x2112a442u; }
                    return 1;
                }
                o += 4 + ((len + 3) & ~3);
            }
        }
    }
    return 0;
}
static SOCKET udp_socket(uint32_t ip, uint16_t port, int timeout_ms) {
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return s;
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(ip); a.sin_port = htons(port);
    DWORD to = (DWORD)timeout_ms, bytes = 0; BOOL off = FALSE;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&to, sizeof to);
    WSAIoctl(s, SIO_UDP_CONNRESET, &off, sizeof off, NULL, 0, &bytes, NULL, NULL);
    if (bind(s, (struct sockaddr *)&a, sizeof a)) { closesocket(s); return INVALID_SOCKET; }
    return s;
}
static const char *ip_text(uint32_t ip, char *b) { snprintf(b, 16, "%u.%u.%u.%u", ip >> 24, ip >> 16 & 255, ip >> 8 & 255, ip & 255); return b; }

static uint16_t g_upnp_mapped;
static void upnp_cleanup(void) { if (g_upnp_mapped) upnp_unmap_udp(g_upnp_mapped); }
static int start_host(void) {                   /* HOST mode: the lobby in this game, its code, the NAT opened if we can */
    uint16_t port = g_host_port;
    uint32_t lan = outbound_ip(), pub = 0;
    uint16_t pub_port = 0;
    char a[16], b[16], why[128] = "", ext[32] = "";
    SOCKET probe = udp_socket(test_loopback() ? INADDR_LOOPBACK : 0, port, 300);                  /* STUN from the lobby's own port, before the lobby takes it */
    if (probe == INVALID_SOCKET) { say("host: UDP port %u is in use: set another with online_port", port); return 0; }
    int stun_ok = stun_query(probe, &pub, &pub_port);
    closesocket(probe);
    if (!minilobby_start(test_loopback() ? INADDR_LOOPBACK : 0, port, 1)) { say("host: cannot start the lobby on UDP port %u", port); return 0; }
    int mapped = 0;
    if (g_upnp && lan) {
        mapped = upnp_map_udp(port, lan, "SSBU online room", ext, sizeof ext, why, sizeof why);
        if (mapped) { g_upnp_mapped = port; atexit(upnp_cleanup); say("host: UPnP: the router forwards UDP port %u to this PC%s%s", port, ext[0] ? ", public address " : "", ext);
                      snprintf(g_upnp_text, sizeof g_upnp_text, "UPnP: the router forwards UDP port %u to this PC%s%s", port, ext[0] ? ", public address " : "", ext); }
        else { say("host: UPnP: %s", why); snprintf(g_upnp_text, sizeof g_upnp_text, "UPnP: %s", why); }
        if (mapped && !pub && ext[0] && strcmp(ext, "0.0.0.0")) { struct in_addr x; if (inet_pton(AF_INET, ext, &x) == 1) { pub = ntohl(x.s_addr); pub_port = port; } }
    }
    if (!(g_upnp && lan)) snprintf(g_upnp_text, sizeof g_upnp_text, "UPnP: %s", g_upnp ? "no local address" : "off (online_upnp = off)");
    if (stun_ok) say("host: STUN %s: public address %s:%u", g_stun, ip_text(pub, a), pub_port);
    else if (g_stun[0]) say("host: STUN %s: no answer", g_stun);
    char code[16], lan_code[16];
    code_of(lan ? lan : 0x7f000001u, port, lan_code);
    snprintf(g_lan_code, sizeof g_lan_code, "%s", lan_code);
    if (pub) {
        code_of(pub, mapped ? port : pub_port, code);
        snprintf(g_room_code, sizeof g_room_code, "%s", code);
        say("host: ROOM CODE %s (internet, %s:%u); on the same network: %s (%s:%u)", code, ip_text(pub, a), mapped ? port : pub_port, lan_code, ip_text(lan, b), port);
        if (!mapped && pub != lan)
            say("host: no port mapping: if the other player cannot join, forward UDP port %u to %s on the router, or set online_peer = <the joiner's code>, or use lobby mode", port, ip_text(lan, b));
    } else {
        snprintf(g_room_code, sizeof g_room_code, "%s", lan_code);
        say("host: ROOM CODE %s (this network only, %s:%u: the public address is not known)", lan_code, ip_text(lan ? lan : 0x7f000001u, b), port);
    }
    for (char *s = g_peer; *s;) {                             /* online_peer = code[,code...]: open our NAT towards them */
        char one[64]; size_t k = strcspn(s, ", ;");
        snprintf(one, sizeof one, "%.*s", (int)k, s);
        struct sockaddr_in at;
        if (one[0] && code_read(one, &at)) { minilobby_open_to(&at); say("host: sending NAT-opening datagrams to the joiner %s", one); }
        s += k; while (*s == ',' || *s == ' ' || *s == ';') s++;
    }
    g_lobby.sin_family = AF_INET; g_lobby.sin_addr.s_addr = htonl(INADDR_LOOPBACK); g_lobby.sin_port = htons(port);
    bind_client(1);
    return 1;
}

/* LAN mode: beacon "SU" 1 15: lobby id u64, lobby port u16, code[32], build[40] (multicast + broadcast, every second). */
#define T_BEACON 15
#define BEACON_GROUP "239.255.13.13"
static volatile LONG64 g_lan_lobby_id;          /* our own in-game lobby (0: none) */
static uint16_t g_lan_lobby_port;
static struct { SRWLOCK lock; struct sockaddr_in at; uint64_t id; int pending; } g_switch = {SRWLOCK_INIT};
static SOCKET g_beacon = INVALID_SOCKET;
static SOCKET beacon_socket(void) {
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return s;
    BOOL yes = TRUE; DWORD to = 200, bytes = 0, off = FALSE; int ttl = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof yes);
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, (const char *)&yes, sizeof yes);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&to, sizeof to);
    WSAIoctl(s, SIO_UDP_CONNRESET, &off, sizeof off, NULL, 0, &bytes, NULL, NULL);
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET; a.sin_port = htons(VNET_BEACON_PORT); a.sin_addr.s_addr = test_loopback() ? htonl(INADDR_LOOPBACK) : INADDR_ANY;
    if (bind(s, (struct sockaddr *)&a, sizeof a)) { closesocket(s); return INVALID_SOCKET; }
    struct ip_mreq m = {0};
    inet_pton(AF_INET, BEACON_GROUP, &m.imr_multiaddr);
    m.imr_interface.s_addr = INADDR_ANY;
    setsockopt(s, IPPROTO_IP, IP_ADD_MEMBERSHIP, (const char *)&m, sizeof m);
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, (const char *)&ttl, sizeof ttl);
    yes = TRUE; setsockopt(s, IPPROTO_IP, IP_MULTICAST_LOOP, (const char *)&yes, sizeof yes);
    return s;
}
static int beacon_read(const uint8_t *p, int n, uint64_t *id, uint16_t *port) {   /* 1: a lobby of our code and build */
    if (n < 4 + 8 + 2 + NAME_LEN + BUILD_LEN || p[0] != 'S' || p[1] != 'U' || p[2] != PROTO || p[3] != T_BEACON) return 0;
    char code[NAME_LEN + 1] = "", build[BUILD_LEN + 1] = "";
    memcpy(code, p + 14, NAME_LEN); memcpy(build, p + 14 + NAME_LEN, BUILD_LEN);
    if (strcmp(code, g_code)) return 0;     /* O1: any build (it used to be ours only): its lobby lists the rooms of every build, the
                                               * joins stay within one build (the lobby parts players by build and code) */
    (void)build;
    *id = g64(p + 4); *port = g16(p + 12);
    return *id != 0 && *port != 0;
}
static DWORD WINAPI beacon_thread(LPVOID unused) {    /* sends our lobby's beacon; hears the others' (one lobby per network) */
    (void)unused;
    uint8_t p[4 + 8 + 2 + NAME_LEN + BUILD_LEN] = {0}, r[256];
    struct sockaddr_in grp = {0}, bc = {0};
    grp.sin_family = bc.sin_family = AF_INET;
    grp.sin_port = bc.sin_port = htons(VNET_BEACON_PORT);
    inet_pton(AF_INET, BEACON_GROUP, &grp.sin_addr);
    bc.sin_addr.s_addr = INADDR_BROADCAST;
    uint64_t last = 0;
    for (;;) {
        uint64_t t = ms_now(), mine = (uint64_t)g_lan_lobby_id;
        if (mine && t - last >= 1000) {
            hdr(p, T_BEACON); s64(p + 4, mine); s16(p + 12, g_lan_lobby_port);
            memcpy(p + 14, g_code, strlen(g_code)); memcpy(p + 14 + NAME_LEN, g_build, strlen(g_build));
            sendto(g_beacon, (const char *)p, sizeof p, 0, (struct sockaddr *)&grp, sizeof grp);
            sendto(g_beacon, (const char *)p, sizeof p, 0, (struct sockaddr *)&bc, sizeof bc);
            last = t;
        }
        struct sockaddr_in from; int fl = sizeof from; uint64_t id; uint16_t port;
        int n = recvfrom(g_beacon, (char *)r, sizeof r, 0, (struct sockaddr *)&from, &fl);
        if (n <= 0 || !beacon_read(r, n, &id, &port) || id == mine) continue;
        /* another lobby on this network: the one with the smaller id stays; ours goes if nobody but us is in it and we are
         * in no Local Wireless room (otherwise both stay: their rooms are listed by each lobby to its own players) */
        int players = 0, rooms = 0;
        if (mine) minilobby_counts(&players, &rooms);
        if (mine && (id > mine || players > 1 || nnldn_players())) continue;
        AcquireSRWLockExclusive(&g_switch.lock);
        if (g_switch.id != id) { g_switch.at = from; g_switch.at.sin_port = htons(port); g_switch.id = id; g_switch.pending = 1; }
        ReleaseSRWLockExclusive(&g_switch.lock);
    }
}
static int lan_become_lobby(void) {             /* (client thread) this game runs the network's lobby and announces it */
    uint16_t port = minilobby_start(test_loopback() ? INADDR_LOOPBACK : 0, 0, 1);
    if (!port) { say("lan: cannot start a lobby"); return 0; }
    g_lan_lobby_port = port;
    InterlockedExchange64(&g_lan_lobby_id, (LONG64)(rnd64() >> 1 | 1));
    g_lobby.sin_family = AF_INET; g_lobby.sin_addr.s_addr = htonl(INADDR_LOOPBACK); g_lobby.sin_port = htons(port);
    say("lan: no lobby on this network: this game is the lobby (UDP port %u, beacon on port %u)", port, VNET_BEACON_PORT);
    return 1;
}
static int start_lan(void) {                    /* LAN mode: find the network's lobby for 1.5 s; none -> run it here */
    char a[16];
    g_beacon = beacon_socket();
    if (g_beacon == INVALID_SOCKET) { say("lan: cannot open the beacon port %u", VNET_BEACON_PORT); return 0; }
    HANDLE th = CreateThread(NULL, 0, beacon_thread, NULL, 0, NULL);
    if (th) { SetThreadDescription(th, L"online lan beacon"); CloseHandle(th); }
    Sleep(1500 + (DWORD)(rnd64() % 500));
    AcquireSRWLockExclusive(&g_switch.lock);
    int found = g_switch.pending;
    if (found) { g_lobby = g_switch.at; g_switch.pending = 0; }
    ReleaseSRWLockExclusive(&g_switch.lock);
    if (found) { bind_client(0); say("lan: found the lobby of this network at %s:%u", ip_text(ntohl(g_lobby.sin_addr.s_addr), a), ntohs(g_lobby.sin_port)); return 1; }
    bind_client(0);
    return lan_become_lobby();
}
static void lan_switch_if_asked(void) {         /* (client thread) another network lobby won: join it */
    if (g_mode != NET_MODE_LAN) return;
    AcquireSRWLockExclusive(&g_switch.lock);
    int go = g_switch.pending;
    struct sockaddr_in at = g_switch.at;
    g_switch.pending = 0;
    ReleaseSRWLockExclusive(&g_switch.lock);
    if (!go || same_at(&at, &g_lobby)) return;
    char a[16];
    if (g_lan_lobby_id) { InterlockedExchange64(&g_lan_lobby_id, 0); minilobby_stop(); }
    InterlockedExchange(&g_joined, 0);
    if (ranked_sets_on()) net_set_lobby_gone();
    g_lobby = at;
    g_unjoined_since = ms_now();
    say("lan: another lobby on this network (%s:%u): joining it", ip_text(ntohl(at.sin_addr.s_addr), a), ntohs(at.sin_port));
}
static void lobby_fallback_to_lan(void) {       /* (client thread) auto mode, the lobby server does not answer */
    say("no answer from the lobby %s: looking for players on this network instead (LAN mode)", g_server);
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return;
    DWORD timeout = 50, bytes = 0; BOOL off = FALSE;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof timeout);
    WSAIoctl(s, SIO_UDP_CONNRESET, &off, sizeof off, NULL, 0, &bytes, NULL, NULL);
    SOCKET old = g_sock;
    g_sock = s;                                 /* (net_send sends nothing until joined) */
    closesocket(old);
    g_mode = NET_MODE_LAN;
    if (!start_lan()) say("lan: online play unavailable");
    g_unjoined_since = ms_now();
}
static int setup(void) {                        /* (client thread) where the lobby is, for this mode */
    char a[16];
    switch (g_mode) {
    case NET_MODE_HOST: return start_host();
    case NET_MODE_LAN: return start_lan();
    case NET_MODE_JOIN:
        if (!code_read(g_join, &g_lobby)) { snprintf(g_reject, sizeof g_reject, "not a room code: %s", g_join); say("%s", g_reject); return 0; }
        bind_client((ntohl(g_lobby.sin_addr.s_addr) >> 24) == 127);
        say("join: the host's game at %s:%u (room code %s)", ip_text(ntohl(g_lobby.sin_addr.s_addr), a), ntohs(g_lobby.sin_port), g_join);
        if (!g_loopback) {                       /* our own code: the host can open its NAT towards it (online_peer) */
            uint32_t pub; uint16_t pp;
            if (stun_query(g_sock, &pub, &pp)) { code_of(pub, pp, g_room_code); say("join: your code (only needed if the host's router blocks you: the host sets online_peer = %s)", g_room_code); }
        }
        return 1;
    default:
        if (resolve()) return 1;
        snprintf(g_reject, sizeof g_reject, "cannot find the lobby %s", g_server);
        return 0;
    }
}

static void send_join(void) {
    enum { BASE = 4 + 8 + 2 * NAME_LEN + BUILD_LEN + 4 + 2 + 1 };
    uint8_t p[BASE + 2 + sizeof g_mods_wire + 4 + sizeof g_ticket + 4 + 4 + 40 + 4] = {0};
    hdr(p, T_JOIN);
    s64(p + 4, g_nonce);
    memcpy(p + 12, g_code, strlen(g_code));
    memcpy(p + 12 + NAME_LEN, g_name, strlen(g_name));
    memcpy(p + 12 + 2 * NAME_LEN, g_build, strlen(g_build));
    s32(p + 12 + 2 * NAME_LEN + BUILD_LEN, g_lan_ip);
    s16(p + 16 + 2 * NAME_LEN + BUILD_LEN, g_lan_port);
    p[18 + 2 * NAME_LEN + BUILD_LEN] = (uint8_t)g_direct;
    p[BASE] = 'M'; p[BASE + 1] = 'S';                  /* O1: this game's mod set (an older lobby reads only BASE bytes) */
    memcpy(p + BASE + 2, g_mods_wire, (size_t)g_mods_wire_len);
    int n = BASE + 2 + g_mods_wire_len, tl = (int)strlen(g_ticket);
    if (tl) { p[n] = 'T'; p[n + 1] = 'K'; s16(p + n + 2, (uint16_t)tl); memcpy(p + n + 4, g_ticket, (size_t)tl); n += 4 + tl; }
    p[n] = 'C'; p[n + 1] = 'V'; s16(p + n + 2, NET_CLIENT_LEVEL); n += 4;      /* (0.2.37; an older lobby ignores it) */
    if (g_send_code) {                                 /* (online-mm 15/11) the game code (game_code.c): the lobby pairs only equal ones */
        const char *game_code(void); const char *gc = game_code(); int gl = (int)strlen(gc);
        if (gl > 40) gl = 40;
        p[n] = 'G'; p[n + 1] = 'C'; s16(p + n + 2, (uint16_t)gl); memcpy(p + n + 4, gc, (size_t)gl); n += 4 + gl;
    }
    if (net_sets_play() > 0) { p[n] = 'S'; p[n + 1] = 'T'; s16(p + n + 2, NET_SET_VERSION); n += 4; }      /* this game plays Ranked in sets */
    tx(p, n, &g_lobby);
}

/* ---------------------------------------------------------------- (0.2.68) the own side of the ping
 * (0.2.85, owner 07/12) the default is 0 again: the round trip between the two games (rb_net.c rbn_rtt_ms, the one the input delay
 * is chosen from) under BOTH players, in every online rollback match (ranked too): the relay ping (~20 ms) said little and the
 * other player's slot showed "--" (-1) since the lobby's "PR" list rarely had him. Each game measures the same path, so both
 * screens show (about) the same number; 1 / 2 = the 0.2.68 own side below.
 * (30/12, the owner) never again the round trip between the two games, nor the sum: each player's own ping at that player's place (match, room), this
 * game's own in F2 and the menus: the round trip to the server, or half of the one measured when the players reach each other directly (the same number at
 * both places then). The input delay is chosen as before.
 * SSBU_RB_PING_OWN_SIDE (default on, as from 0.2.68 to 0.2.84; 0 as from 0.2.85 to 0.2.95): the ping shown in an online rollback match (the overlay next to the delay frames and the
 * F2 numbers) is THIS game's round trip to the relay server, not the round trip between the two games. Every message of a
 * match goes through the lobby (relay only), so the round trip between the games is (about) the sum of both players' own
 * sides: 16 ms + 35 ms showed 51 to both players; now each one sees his own 16 or 35.
 *   on this game's own side next to its own player, the other player's own side next to that one: the round trip that game reports in its
 *      PING (+21), sent back in the lobby's PONG list "PR" (rb_lobby.c: the players of the room and the rollback / quick-match
 *      opponent; tools/net/ssbu_lobby.py sends no list); "--" when unknown (never the round trip between the games)
 *   0  as 0.2.14..0.2.67: the round trip between the two games under both players
 * Measured with the lobby's existing PING / PONG (every second, the keepalive; the lobby echoes the 8-byte time as it is):
 * nothing new on the wire and nothing new on the server. The send time is kept here with the high-resolution clock (the
 * PING's own time is GetTickCount64, steps of ~15.6 ms: a 16 ms trip read as 0, 15, 16, 31 or 32) and matched to the echo.
 * The shown value is the median of the last 5. No answer yet: the lobby round trip of the coarse clock, else the round trip
 * between the games (today's number), else "--". The input delay (Auto included), the time sync and every log line of
 * rb_net.c keep using the round trip between the two games (rb_net.c rbn_rtt_ms): only the number shown changes. */
static int own_side_mode(void) {
    static int m = -1;
    if (m < 0) { const char *e = getenv("SSBU_RB_PING_OWN_SIDE"); m = !(e && e[0] == '0'); }
    return m;
}
static double qpc_us(void) {
    static LARGE_INTEGER f; LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1e6 / (double)f.QuadPart;
}
static struct { uint64_t t; double us; } g_os_sent[8];     /* the last PINGs sent (client thread only) */
static unsigned g_os_sent_n;
static volatile LONG g_os_hist[5], g_os_n;                 /* the last 5 own-side round trips, microseconds */
static void own_side_sent(uint64_t t) { unsigned i = g_os_sent_n++ % 8; g_os_sent[i].t = t; g_os_sent[i].us = qpc_us(); }
static int own_side_ms(void) {                             /* the median of the last 5 (fewer at the start), -1 = none yet */
    LONG n = g_os_n; if (n <= 0) return -1;
    long v[5]; int k = n < 5 ? (int)n : 5;
    for (int i = 0; i < k; i++) v[i] = g_os_hist[i];
    for (int i = 1; i < k; i++) for (int j = i; j > 0 && v[j - 1] > v[j]; j--) { long x = v[j]; v[j] = v[j - 1]; v[j - 1] = x; }
    return (int)((v[k / 2] + 500) / 1000);
}
static void own_side_pong(uint64_t echo) {                 /* client thread: a PONG with this PING time */
    double now = qpc_us();
    for (int i = 0; i < 8; i++) {
        if (g_os_sent[i].t != echo || g_os_sent[i].us <= 0) continue;
        double us = now - g_os_sent[i].us; g_os_sent[i].us = 0;
        if (us <= 0 || us >= 5e6) return;
        LONG k = InterlockedIncrement(&g_os_n) - 1; InterlockedExchange(&g_os_hist[k % 5], (LONG)us);
        int rbn_started(void), rbn_rtt_ms(void);
        static int s_was, s_k;
        int st = rbn_started();
        if (st && (!s_was || ++s_k % 10 == 0)) {        /* at a match's start, then every 10 s */
            printf("[net] own side: round trip to the relay %.1f ms, shown %d ms (median of the last %d); between the two games %d ms (the input delay's%s)\n",
                   us / 1000.0, own_side_ms(), k + 1 < 5 ? (int)(k + 1) : 5, rbn_rtt_ms(), own_side_mode() ? "" : ", shown: SSBU_RB_PING_OWN_SIDE=0");
            fflush(stdout);
        }
        if (!st) s_k = 0;
        s_was = st;
        return;
    }
}
static int half_trip(int rt) { return rt < 0 ? -1 : (rt + 1) / 2; }
static int own_side_shown(int rt) {                        /* the number shown for this game; rt: the round trip to the other one, when it goes straight or nothing else is known */
    int own = own_side_ms();
    if (own < 0) own = (int)g_ping;
    return own >= 0 ? own : half_trip(rt > 0 ? rt : -1);
}
static int own_match_shown(void) { int rbn_rtt_ms(void), rt = rbn_rtt_ms(); return net_rb_straight() && rt >= 0 ? half_trip(rt) : own_side_shown(rt); }
static int peer_rtt(uint32_t vip);
static int peer_match_shown(uint32_t vip) { int rbn_rtt_ms(void), rt = rbn_rtt_ms(); return net_rb_straight() && rt >= 0 ? half_trip(rt) : peer_rtt(vip); }      /* the other player's own, at its place; -1: not known */
static int peer_room_shown(uint32_t vip) {
    int rt = -1;
    if (TryAcquireSRWLockShared(&g_peers_lock)) {
        uint64_t t = ms_now(); for (int i = 0; i < g_npeers; i++) if (g_peers[i].ip == vip && fresh(&g_peers[i], t)) { rt = g_peers[i].rtt; break; }
        ReleaseSRWLockShared(&g_peers_lock);
    }
    return rt >= 0 ? half_trip(rt) : peer_rtt(vip);
}
static int own_room_shown(void) {                          /* in a room: half of the way to its first player reached directly, else to the server */
    int rt = -1;
    if (nnldn_players() > 1 && TryAcquireSRWLockShared(&g_peers_lock)) {
        uint64_t t = ms_now(); for (int i = 0; i < g_npeers; i++) if (fresh(&g_peers[i], t)) { rt = g_peers[i].rtt; break; }
        ReleaseSRWLockShared(&g_peers_lock);
    }
    return rt >= 0 ? half_trip(rt) : own_side_shown(-1);
}

/* ---------------------------------------------------------------- (30/12) "Max ping": the most the OPPONENT's own ping (the number shown next to it) may be in the
 * Ranked / Quickplay search; 0 = off, else 25 .. 200 by 25. Launcher (SSBU_NET_MAXPING) and in-game menu (graphics.ini max_ping): one setting.
 * The lobby server does the work, for 300 s of a search at most: every PING ends with  'M' 'L' 1  limit u16  search u8  elapsed u16  (search: 0 = not
 * searching, else a number per search; elapsed: its seconds) and the PONG with  'M' 'L' 1  limit in force u16  seconds left u16. Older servers send none.
 * Before the PONG's, when the lobby wants this game to search again (alone in its waiting room while somebody it may meet is alone in another):
 * 'M' 'S' 1  wish u8, a new number for each wish: net_seek_again, debug_mode.c seek_again_hook. */
static volatile LONG g_maxping = -1, g_mp_force, g_mp_left; static volatile LONG64 g_mp_heard;
int net_maxping_ok(int v) { return v < 13 ? 0 : v > 200 ? 200 : (v + 12) / 25 * 25; }
int net_maxping(void) { if (g_maxping < 0) { const char *e = getenv("SSBU_NET_MAXPING"); InterlockedExchange(&g_maxping, net_maxping_ok(e ? atoi(e) : 0)); } return g_maxping; }
void net_maxping_set(int v) { InterlockedExchange(&g_maxping, net_maxping_ok(v)); }
static int mp_searching(uint64_t t) { return g_mp_force > 0 && t - (uint64_t)g_mp_heard < 3000; }
static void mp_ping_tail(uint8_t *p, uint64_t t) {         /* (client thread) */
    static int n; static uint64_t since; int on = mp_searching(t);
    if (on && !since) { since = t; n = n % 255 + 1; } else if (!on) since = 0;
    p[0] = 'M'; p[1] = 'L'; p[2] = 1; s16(p + 3, (uint16_t)net_maxping()); p[5] = (uint8_t)(on ? n : 0); s16(p + 6, (uint16_t)(on && (t - since) / 1000 < 65535 ? (t - since) / 1000 : 0));
}
static void mp_pong_tail(const uint8_t *p) {               /* the PONG's last 7 bytes */
    if (p[0] != 'M' || p[1] != 'L' || p[2] != 1) return;
    LONG f = g16(p + 3), l = g16(p + 5);
    if ((f > 0) != (g_mp_force > 0)) say(f > 0 ? "search: max ping %ld, opens to everyone in %ld s" : "search: max ping no longer holds (opponent found, search left, or its time is over)", (long)f, (long)l);
    InterlockedExchange(&g_mp_left, l); InterlockedExchange64(&g_mp_heard, (LONG64)ms_now()); InterlockedExchange(&g_mp_force, f);
}
static volatile LONG64 g_seek_wish;                         /* until when (ms_now) the last wish holds; 0: none */
static void mp_again(const uint8_t *p) {
    static int last; if (p[0] != 'M' || p[1] != 'S' || p[2] != 1 || !p[3] || p[3] == last) return;
    last = p[3]; InterlockedExchange64(&g_seek_wish, (LONG64)ms_now() + 30000); say("search: the lobby asks to search again (another player waits alone too, or the opponent left)");
}
int net_seek_again(int done) { int on = g_seek_wish && ms_now() < (uint64_t)g_seek_wish; if (done || !on) InterlockedExchange64(&g_seek_wish, 0); return on; }
static volatile LONG64 g_left_until; void net_left_say(void) { InterlockedExchange64(&g_left_until, (LONG64)ms_now() + 10000); say("search: the opponent left, a new search"); }      /* the player reads it for 10 s */
int net_maxping_text(char *out, size_t n) {                /* what a searching player reads; 0 = nothing (menu.cpp) */
    uint64_t t = ms_now(); if (t < (uint64_t)g_left_until) { snprintf(out, n, "Your opponent left. Searching for a new one..."); return 1; }
    if (!mp_searching(t) || !g_joined) return 0;
    long l = g_mp_left - (long)((t - (uint64_t)g_mp_heard) / 1000); if (l < 0) l = 0;
    snprintf(out, n, "Max ping %ld: opens to everyone in %ld:%02ld", (long)g_mp_force, l / 60, l % 60); return 1;
}

/* the launcher's renewed pass: read into g_ticket_new, taken over by client_thread (g_ticket_new_n 1: there is one to take) */
#include "file_look.h"
static char g_ticket_new[sizeof g_ticket]; static volatile LONG g_ticket_new_n;
static void ticket_look(void) {
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (g_ticket_new_n) return;
    file_look_slow();
    if (GetFileAttributesExA(g_ticket_file, GetFileExInfoStandard, &fa) && memcmp(&fa.ftLastWriteTime, &g_ticket_ft, sizeof g_ticket_ft) != 0) {
        char nt[sizeof g_ticket] = ""; FILE *f = fopen(g_ticket_file, "rb");
        if (f) { size_t r = fread(nt, 1, sizeof nt - 1, f); nt[r] = 0; fclose(f); }
        nt[strcspn(nt, "\r\n \t")] = 0;
        int ok = nt[0] && strchr(nt, '|') && strchr(nt, '.');
        for (const char *q = nt; ok && *q; q++) if (*q < 0x20 || *q > 0x7e) ok = 0;
        if (ok) { g_ticket_ft = fa.ftLastWriteTime; memcpy(g_ticket_new, nt, sizeof nt); InterlockedExchange(&g_ticket_new_n, 1); }
    }
}
static DWORD WINAPI ticket_thread(void *p) { (void)p; for (;;) { ticket_look(); Sleep(2000); } }
/* Ranked in sets (net_set.c; ranked_sets_on alone): what it sends, and the lobby's WELCOME: after its 24 bytes 'S' 'T' + version u16 */
static volatile LONG g_closing;                            /* net_closing: LEAVE was the last word */
static void set_tx(const uint8_t *body, int n) {
    uint8_t p[64];
    if (n < 0 || n > (int)sizeof p - 12) return;
    hdr(p, NET_SET_ACTION); s64(p + 4, g_cookie); memcpy(p + 12, body, (size_t)n);
    tx(p, 12 + n, &g_lobby);
}
static void board_tx(const uint8_t *body, int n) {   /* the leaderboard's BOARD (net_board.c) */
    uint8_t p[32];
    if (n < 0 || n > (int)sizeof p - 12) return;
    hdr(p, NET_BOARD); s64(p + 4, g_cookie); memcpy(p + 12, body, (size_t)n);
    tx(p, 12 + n, &g_lobby);
}
static void set_welcome(const uint8_t *b, int n) {
    char name[NAME_LEN + 1];
    const char *a = strchr(g_ticket, '|'), *e = a ? strchr(a + 1, '|') : NULL;      /* (the lobby lists the player under the pass's name) */
    if (e && e > a + 1) snprintf(name, sizeof name, "%.*s", (int)(e - a - 1), a + 1); else snprintf(name, sizeof name, "%s", g_name);
    net_set_lobby(n >= 28 && b[24] == 'S' && b[25] == 'T' ? g16(b + 26) : 0, g_joined != 0, name, set_tx);
    net_board_lobby(g_joined != 0, board_tx);
}
static DWORD WINAPI client_thread(LPVOID unused) {
    (void)unused;
    /* (0.2.47) the receive thread: it blocks in recvfrom and works for microseconds, but at normal priority it waited behind
     * the game's busy threads (several time-critical, the process above normal) when the processor was full (rollback
     * re-runs): late pads and ping spikes. SSBU_NET_RXPRIO=0: normal priority, as before. */
    { const char *e = getenv("SSBU_NET_RXPRIO"); if (!(e && *e == '0')) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST); }
    static uint8_t buf[65536];
    if (net_sets_play() < 0) {                         /* (Ranked sets) JOIN says whether this game plays them: not before its hooks are in, or have failed */
        uint64_t from = ms_now();
        while (net_sets_play() < 0 && ms_now() - from < 100000) Sleep(20);
        if (net_sets_play() < 0) net_sets_rollback(0);
        g_unjoined_since = ms_now();
    }
    while (!setup()) {
        if (g_mode == NET_MODE_LOBBY && g_auto && ms_now() - g_unjoined_since > GONE_AFTER_MS) { lobby_fallback_to_lan(); break; }
        Sleep(3000);
    }
    g_reject[0] = 0;
    { char a[16]; say("UDP port %u, lobby %s:%u", g_lan_port, ip_text(ntohl(g_lobby.sin_addr.s_addr), a), ntohs(g_lobby.sin_port)); }
    uint64_t last_join = 0, last_ping = 0, last_tick = 0, said_blocked = 0, last_ticket_look = 0;
    for (;;) {
        uint64_t t = ms_now();
        if (g_closing) { Sleep(50); continue; }
        lan_switch_if_asked();
        if (!g_joined && g_auto && g_mode == NET_MODE_LOBBY && t - g_unjoined_since > GONE_AFTER_MS) lobby_fallback_to_lan();
        if (!g_joined && g_mode == NET_MODE_JOIN && !said_blocked && t - g_unjoined_since > LOBBY_TIMEOUT_MS) {
            said_blocked = 1;
            say("join: no answer from the host's game: its router or firewall blocks it. The host can forward its UDP port, turn on online_upnp, "
                "or set online_peer = %s; otherwise use lobby mode", g_room_code[0] ? g_room_code : "<your code>");
            snprintf(g_reject, sizeof g_reject, "no answer from the host (router?)");
        }
        if (!g_joined && t - last_join >= 500) { send_join(); last_join = t; }
        if (g_ticket_file[0] && t - last_ticket_look >= 5000) {      /* (0.2.37) the launcher's renewed pass */
            last_ticket_look = t;
            if (g_pass_warn && g_ticket[0]) {      /* (online-mm 15/11) "<id>|<name>|<expiry>[|<issued>].<mac>": not renewed 5 min before it ends */
                const char *b1 = strchr(g_ticket, '|'), *b2 = b1 ? strchr(b1 + 1, '|') : NULL;
                long long exp = b2 ? strtoll(b2 + 1, NULL, 10) : 0, left = exp - (long long)time(NULL);
                if (exp > 0 && left < 300 && g_pass_warned_exp != exp) {
                    g_pass_warned_exp = exp;
                    say("online pass: %s and the launcher did not renew it: is the SSBU Arena launcher still open (its icon by the clock)? "
                        "The lobby ends this game's online session 5 minutes after the pass", left > 0 ? "ends in less than 5 minutes" : "ended");
                }
            }
            static int looks = -1;                         /* the file is read on a thread of its own (file_look.h): this one brings the other player's inputs */
            if (looks < 0) { HANDLE th = file_look_on(2) ? CreateThread(NULL, 0, ticket_thread, NULL, 0, NULL) : NULL; looks = th != NULL; if (th) CloseHandle(th); }
            if (!looks) ticket_look();
            if (g_ticket_new_n) {
                if (strcmp(g_ticket_new, g_ticket)) {
                    snprintf(g_ticket, sizeof g_ticket, "%s", g_ticket_new);
                    say("lobby pass renewed by the launcher");
                    if (g_joined) send_join();             /* the same nonce: the lobby renews the pass of this game */
                }
                InterlockedExchange(&g_ticket_new_n, 0);
            }
        }
        if (g_joined && t - last_ping >= (ranked_sets_on() ? (uint64_t)net_set_ping_ms() : 1000)) {
            uint8_t p[4 + 8 + 8 + 1 + 2 + 8];                 /* (+2: our round trip to the lobby, for the others' ping overlay; an older lobby ignores it) */
            int nd = 0;
            hdr(p, T_PING);
            s64(p + 4, g_cookie);
            s64(p + 12, t);
            AcquireSRWLockShared(&g_peers_lock);
            for (int i = 0; i < g_npeers; i++) nd += fresh(&g_peers[i], t);
            ReleaseSRWLockShared(&g_peers_lock);
            p[20] = (uint8_t)nd;
            { LONG me = g_ping; if (own_side_mode() && own_side_ms() >= 0) me = own_side_ms();      /* (0.2.68) the fine clock's, for the others' overlay */
              s16(p + 21, me < 0 ? 0xFFFF : me > 65534 ? 65534 : (uint16_t)me); }
            mp_ping_tail(p + 23, t);
            own_side_sent(t);
            tx(p, sizeof p, &g_lobby);
            last_ping = t; g_unanswered++;
        }
        if (g_joined && muted(t)) { rescue(); last_join = 0; }
        if (g_joined && g_rejoining && t - last_join >= 500) { send_join(); last_join = t; }
        if (g_joined && t - g_last_pong > LOBBY_TIMEOUT_MS) {
            g_unjoined_since = t;
            InterlockedExchange(&g_joined, 0);
            InterlockedExchange(&g_ping, -1);
            if (ranked_sets_on()) net_set_lobby_gone();
            AcquireSRWLockExclusive(&g_peers_lock); g_npeers = 0; g_peers_version = 0; ReleaseSRWLockExclusive(&g_peers_lock);
            if (g_mode == NET_MODE_LAN && !g_lan_lobby_id) lan_become_lobby();          /* the network's lobby went away: be it */
            else say("lost the lobby %s: joining again", g_server);
        }
        if (g_joined && t - last_tick >= 50) { peers_tick(t); last_tick = t; }
        if (g_joined && t - (uint64_t)g_rooms_wanted < 5000 && t - g_rooms_sent >= 2000) rooms_ask(t);     /* O1: while someone looks */
        if (g_joined) mm_tick(t);                                                                         /* O2 */
        if (g_joined) rk_tick(t);                                                                         /* (0.2.53) a ranked RESULT */
        if (g_joined) fg_tick(t);                                                                         /* (29/12) the fighter chosen */
        if (g_joined) rq_tick(t);                                                                         /* (0.2.84) the rules at the queue */
        if (g_joined && ranked_sets_on()) { net_set_tick(t); net_board_tick(t); }
        struct sockaddr_in from;
        int flen = sizeof from;
        int n = recvfrom(g_sock, (char *)buf, sizeof buf, 0, (struct sockaddr *)&from, &flen);
        if (n < 4 || buf[0] != 'S' || buf[1] != 'U' || buf[2] != PROTO) continue;
        if (!same_at(&from, &g_lobby)) { if (g_joined && g_direct) from_player(buf, n, &from); continue; }
        switch (buf[3]) {
        case T_DATA:
            if (n >= 16 && g_joined && game_cut(g32(buf + 4))) { InterlockedIncrement64(&g_cut_in); break; }      /* (0.2.89 norb) */
            if (n >= 16 && g_joined) {
                InterlockedIncrement64(&g_in_relay); InterlockedExchange64(&g_in_game_ms, (LONG64)ms_now());
                nnldn_deliver(g32(buf + 4), g16(buf + 12), g32(buf + 8), g16(buf + 14), buf + 16, (uint32_t)(n - 16));
            }
            break;
        case T_WELCOME:
            if (n < 24 || g64(buf + 4) != g_nonce) break;
            g_ip = g32(buf + 12);
            g_cookie = g64(buf + 16);
            g_last_pong = ms_now();
            last_ping = 0;
            if (!g_joined) { char a[16]; say("joined the lobby %s:%u as 10.13.%u.%u (code %s)", ip_text(ntohl(g_lobby.sin_addr.s_addr), a), ntohs(g_lobby.sin_port), g_ip >> 8 & 255, g_ip & 255, g_code); }
            if (g_rejoining) { g_rejoining = 0; say("the lobby hears this game again: same place, same room"); }
            g_unanswered = 0;
            if (ranked_sets_on()) set_welcome(buf, n);
            InterlockedExchange(&g_joined, 1);
            break;
        case T_REJECT:
            if (n >= 12 && g64(buf + 4) == g_nonce && !g_joined) {      /* (joined: rescue()'s JOIN or a renewed pass; the place is kept) */
                snprintf(g_reject, sizeof g_reject, "%.64s", (const char *)buf + 12);
                say("the lobby refused: %s", g_reject);
                Sleep(2000);
            }
            break;
        case T_PONG:
            if (n >= 16) {
                g_last_pong = ms_now(); g_unanswered = 0;
                InterlockedExchange(&g_ping, (LONG)(g_last_pong - g64(buf + 4)));
                own_side_pong(g64(buf + 4));             /* (0.2.68) the same round trip on the fine clock */
                InterlockedExchange(&g_players, g16(buf + 12));
                InterlockedExchange(&g_rooms, g16(buf + 14));
                if (n >= 20) { InterlockedExchange(&g_searching, g16(buf + 16)); InterlockedExchange(&g_code_players, g16(buf + 18)); }   /* O2 (a newer lobby) */
                if (n >= 23 && buf[20] == 'P' && buf[21] == 'R') peer_rtts(buf + 23, buf[22], n - 23);      /* the SSBU Arena lobby: the others' round trips */
                if (n >= 23 + 7) mp_pong_tail(buf + n - 7);
                if (n >= 23 + 11) mp_again(buf + n - 11);
            }
            break;
        case T_MATCH_STATE:
            if (n >= 4 + 49 && g_joined) mm_state(buf + 4, ms_now());
            break;
        case T_RULES_STATE:                              /* (0.2.84) */
            if (n >= 4 + 5 && g_joined) rq_state(buf + 4, n - 4);
            break;
        case NET_SET_STATE:
            if (g_joined && ranked_sets_on()) net_set_state(buf + 4, n - 4);
            break;
        case NET_BOARD_ANSWER:                           /* (Ranked sets) a page of the leaderboard */
            if (g_joined && ranked_sets_on()) net_board_answer(buf + 4, n - 4);
            break;
        case NET_SET_RATINGS:                            /* (Ranked sets) the lobby's rating of each fighter, for the select's panel */
            if (g_joined && ranked_sets_on()) { void online_mastery_ratings(const uint8_t *p, int n); online_mastery_ratings(buf + 4, n - 4); }
            break;
        case T_VERDICT:                                  /* (0.2.53) */
            if (n >= 4 + 76 && g_joined) rk_verdict(buf + 4, n - 4);
            break;
        case T_LISTING:
            if (n >= 12 + NI_SIZE && g_joined) {
                if (n >= 12 + NI_SIZE + BUILD_LEN) {         /* O1: the room's build (a LIST with flag 1) */
                    char b[BUILD_LEN + 1] = "";
                    memcpy(b, buf + 12 + NI_SIZE, BUILD_LEN);
                    listing_build(g32(buf + 8), b);
                }
                nnldn_listing(g32(buf + 4), g32(buf + 8), buf + 12);
            }
            break;
        case T_ROOM_INFO:
            if (g_joined) rooms_info(buf + 4, n - 4);
            break;
        case T_ROOMS_END:
            if (g_joined) rooms_end(buf + 4, n - 4);
            break;
        case T_LIST_END:
            if (n >= 9 && g_joined) nnldn_list_end(g32(buf + 4));
            break;
        case T_PEERS:
            if (g_joined && g_direct) read_peers(buf + 4, n - 4);
            break;
        case T_RB:                                       /* R3: a rollback message of the other player */
            if (n > 8 && g_joined) { uint32_t src = g32(buf + 4), mp = g_rb_match_peer;
                if (mp && src != mp && !nnldn_other_ip()) { InterlockedIncrement64(&g_rb_rx_other); break; }     /* (R3 net3) not our opponent */
                if (src && src != g_ip) { g_rb_peer = src; rbn_rx(buf + 8, n - 8); } }
            break;
        }
    }
}

static void leave(void) {
    if (!g_joined) return;
    uint8_t p[12];
    hdr(p, T_LEAVE);
    s64(p + 4, g_cookie);
    tx(p, sizeof p, &g_lobby);
}
/* The game ends now by ExitProcess, where leave() is not run: in a set the lobby is to know at once that this player is gone, not
 * after its seconds of silence. Said three times (one may be lost), and nothing after it. */
void net_closing(void) {
    if (!ranked_sets_on() || !g_joined || InterlockedExchange(&g_closing, 1)) return;
    say("the game closes: the lobby is told");
    for (int i = 0; i < 3; i++) leave();
}

void net_start(void) {
#ifdef _WIN32
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    BOOL pending;
    InitOnceBeginInitialize(&once, 0, &pending, NULL);
    if (!pending) return;
#else                                                   /* (plat/windows.h has no InitOnceBeginInitialize) a second caller waits for the first the same way */
    static volatile LONG first, done;
    if (InterlockedExchange(&first, 1)) { while (!done) Sleep(1); return; }
#endif
    {   /* U1: "Restart the game now" of the settings menu starts this copy while the old one is still closing: wait for it to
         * end first (its UPnP mapping and its lobby place are removed by its exit handlers; at most 15 s) */
        const char *w = getenv("SSBU_RESTART_WAIT_PID");
        if (w && *w) {
            HANDLE ph = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)strtoul(w, NULL, 10));
            if (ph) { printf("[online] waiting for the previous copy (process %s) to end\n", w); fflush(stdout); WaitForSingleObject(ph, 15000); CloseHandle(ph); }
        }
    }
    if (net_online()) {
        WSADATA wsa;
        WSAStartup(MAKEWORD(2, 2), &wsa);
        g_nonce = rnd64();
        g_unjoined_since = ms_now();
        g_sock = client_socket();
        if (g_sock != INVALID_SOCKET) {
            sim_init();                                  /* SSBU_NET_SIM (test only) */
            HANDLE th = CreateThread(NULL, 0, client_thread, NULL, 0, NULL);
            if (th) { SetThreadDescription(th, L"online lobby client"); CloseHandle(th); }
            atexit(leave);
        } else say("no UDP socket (error %d): online play unavailable", WSAGetLastError());
    }
#ifdef _WIN32
    InitOnceComplete(&once, 0, NULL);
#else
    InterlockedExchange(&done, 1);
#endif
}

/* ---------------------------------------------------------------- the ping overlay (nvn_vk_draw.c ldn_ping_draw)
 * Every game puts its round trip to the lobby in its PING; the SSBU Arena lobby answers each PONG with the
 * round trips of the players of the same Local Wireless room or rollback match (vip u32, ms u16). net_ping_overlay()
 * hands the renderer one value per player slot: each player's ping to the server, -1 not known yet, -2 no player there.
 * Shown in a room (its players in node order) and in an online rollback match (players 1 and 2). SSBU_NET_PING=0: off. */
#define PRTT_MAX 16
static struct { uint32_t vip; int ms; uint64_t at; } g_prtt[PRTT_MAX];
static SRWLOCK g_prtt_lock = SRWLOCK_INIT;
static void peer_rtts(const uint8_t *p, int count, int len) {
    uint64_t t = ms_now();
    AcquireSRWLockExclusive(&g_prtt_lock);
    for (int k = 0; k < count && (k + 1) * 6 <= len; k++) {
        uint32_t vip = g32(p + 6 * k); int ms = g16(p + 6 * k + 4), free_i = -1, i;
        for (i = 0; i < PRTT_MAX && g_prtt[i].vip != vip; i++) if (free_i < 0 && (!g_prtt[i].vip || t - g_prtt[i].at > 15000)) free_i = i;
        if (i == PRTT_MAX) i = free_i;
        if (i >= 0) { g_prtt[i].vip = vip; g_prtt[i].ms = ms == 0xFFFF ? -1 : ms; g_prtt[i].at = t; }
    }
    ReleaseSRWLockExclusive(&g_prtt_lock);
}
static int peer_rtt(uint32_t vip) {
    int ms = -1; uint64_t t = ms_now();
    if (!vip || !TryAcquireSRWLockShared(&g_prtt_lock)) return -1;
    for (int i = 0; i < PRTT_MAX; i++) if (g_prtt[i].vip == vip && t - g_prtt[i].at < 15000) { ms = g_prtt[i].ms; break; }
    ReleaseSRWLockShared(&g_prtt_lock);
    return ms;
}
/* (0.2.8) on / off from the launcher (SSBU_NET_PING) and from the in-game menu (menu.cpp net_ping_set, saved to graphics.ini
 * ping_overlay, which the launcher reads back): one switch in both places */
static volatile LONG g_ping_on = -1;
int net_ping_on(void) {
    if (g_ping_on < 0) { const char *e = getenv("SSBU_NET_PING"); InterlockedExchange(&g_ping_on, !(e && e[0] == '0')); }
    return g_ping_on > 0;
}
void net_ping_set(int on) { InterlockedExchange(&g_ping_on, on ? 1 : 0); }
/* (0.2.52, SSBU_NET_PING_DELAY, default 1; 0 = the ping alone as 0.2.51) the input delay in frames the running rollback match uses
 * (rb_net.c rbn_delay: the agreed one, the fixed one or the auto rule's, as auto_delay chose it at the match's start and after the
 * start barrier), shown next to the ping as "<n>f" (nvn_vk_draw.c ldn_ping_draw); 0 = no rollback match running. */
int net_ping_delay(void) {
    static int on = -1; if (on < 0) { const char *e = getenv("SSBU_NET_PING_DELAY"); on = !(e && e[0] == '0'); }
    if (!on || !net_ping_on()) return 0;
    int rbn_started(void), rbn_delay(void);
    return rbn_started() ? rbn_delay() : 0;
}
int net_ping_match(void) { int rbn_started(void); return rbn_started(); }      /* a rollback match runs, its loading included */
/* (29/12, SSBU_PING_STEADY, default 1; 0 = as before) the pings sit still: one place in a match (ping_place.h), a new number once a second at
 * most, the last good one kept 5 s, the icon where it is whatever the digits (nvn_vk_draw.c ldn_ping_draw) */
int net_ping_steady(void) { static int on = -1; if (on < 0) { const char *e = getenv("SSBU_PING_STEADY"); on = !(e && e[0] == '0'); } return on; }
int net_ping_overlay(int *ms, int max) {
    if (!net_ping_on() || g_cfg <= 0 || !g_joined || max < 2) return 0;
    int rbn_started(void), rbn_local_player(void);
    if (rbn_started()) {                                  /* an online rollback match: players 1 and 2 */
        int me = rbn_local_player() ? 1 : 0;
        uint32_t other = nnldn_other_ip(); if (!other) other = g_rb_match_peer; if (!other) other = g_rb_peer;
        /* (0.2.14) the round trip between the two games (rb_net.c's own pings, the number the input delay is chosen from) under
         * both players: each one's ping to the lobby said little in a match (the relay's path is what the inputs take) */
        int rbn_rtt_ms(void), rt = rbn_rtt_ms(), mode = own_side_mode();
        if (mode) { ms[me] = own_match_shown(); ms[1 - me] = peer_match_shown(other); return 2; }      /* (0.2.68, 30/12) each player's own side */
        if (rt > 0 || (rt == 0 && net_ping_steady())) { ms[0] = ms[1] = rt; return 2; }      /* (0: under 1 ms, two PCs of one home; -1: none yet) */
        ms[me] = (int)g_ping; ms[1 - me] = peer_rtt(other);
        return 2;
    }
    uint32_t ips[8]; int nodes = nnldn_node_ips(ips, 8), n = 0;      /* a Local Wireless room: its players in node order */
    for (int i = 0; i < nodes && i < max; i++) {
        ms[i] = -2;
        if (!ips[i]) continue;
        ms[i] = ips[i] == g_ip ? own_side_mode() ? own_room_shown() : (int)g_ping : own_side_mode() ? peer_room_shown(ips[i]) : peer_rtt(ips[i]);
        n = i + 1;
    }
    return n;
}

/* net_stats.h: the F2 overlay's online fields, read once per drawn frame on the render thread; never blocks.
 *   state    NET_OFFLINE (online play off), NET_CONNECTING (asked for, no lobby answer yet), NET_CONNECTED (joined the
 *            lobby), NET_DISCONNECTED (no answer from the lobby for GONE_AFTER_MS, or refused)
 *   players  in this player's Local Wireless room (this PC included); 1 while in the lobby but in no room
 *   ping_ms  round trip to the other player of the room: the direct path's last hello answer when the path is direct,
 *            otherwise the round trip to the lobby (relayed: the lobby is in between); -1 = unknown
 *   delay, rollback_*  0: the game's own Local Wireless netcode is delay based and is not ours to measure (rollback, N1). */
void net_stats_get(NetStats *o) {
    memset(o, 0, sizeof *o);
    o->ping_ms = -1;
    if (g_cfg <= 0) { o->state = NET_OFFLINE; return; }
    if (!g_joined) { o->state = net_lobby_gone() || g_reject[0] ? NET_DISCONNECTED : NET_CONNECTING; return; }
    o->state = NET_CONNECTED;
    {   /* R3: an online rollback match (rb_net.c / rb_rollback.c) fills delay and rollback; its own round trip */
        int rbn_started(void), rbn_rtt_ms(void); void rbn_stats(int *delay, int *last, int *maxk);
        if (rbn_started()) { rbn_stats(&o->delay, &o->rollback_last, &o->rollback_max); o->players = 2; o->ping_ms = own_side_mode() ? own_match_shown() : rbn_rtt_ms(); return; }      /* (0.2.68) own side */
    }
    int in_room = nnldn_players();
    o->players = in_room ? in_room : 1;
    o->ping_ms = (int)g_ping;
    if (own_side_mode()) { o->ping_ms = own_room_shown(); return; }
    if (in_room > 1 && TryAcquireSRWLockShared(&g_peers_lock)) {
        uint64_t t = ms_now();
        for (int i = 0; i < g_npeers; i++) if (fresh(&g_peers[i], t)) { o->ping_ms = g_peers[i].rtt; break; }
        ReleaseSRWLockShared(&g_peers_lock);
    }
}

void net_status(char *out, size_t n) {
    if (!net_online()) { if (n) out[0] = 0; return; }
    if (!g_joined) { snprintf(out, n, "online: %s", g_reject[0] ? g_reject : "connecting to the lobby"); return; }
    static const char *m[] = {"lobby", "LAN", "host", "join"};
    char srch[32] = "";
    if (g_searching >= 0) snprintf(srch, sizeof srch, " (%ld searching)", (long)g_searching);
    snprintf(out, n, "online (%s): %ld players%s, %ld rooms, 10.13.%u.%u, ping %ld ms%s%s", m[g_mode], (long)g_players, srch, (long)g_rooms, g_ip >> 8 & 255, g_ip & 255,
             (long)g_ping, g_mode == NET_MODE_HOST && g_room_code[0] ? ", room code " : "", g_mode == NET_MODE_HOST ? g_room_code : "");
}
