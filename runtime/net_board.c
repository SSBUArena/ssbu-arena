/* Ranked's leaderboard, the lobby's side (net_board.h). BOARD asks for a page when the player turns to it, again after 2 s without its
 * BOARD_ROWS, and every 10 s while the page can be opened. A lobby that never answered has none: it is asked three times, and then every
 * 30 s. No socket here: net_relay.c's client thread calls the "client thread" parts and gives the function that sends.
 *
 * All of it big-endian, after the "SU" header:
 *  32 BOARD        client: cookie u64, region u8 (net_region.h's row + 1; 0: the lobby's own), first u32 (a row of that list, 0 the best)
 *  33 BOARD_ROWS   lobby: region u8 (whose list), region u8 (the lobby's own), first u32 (as asked), players on the list u32, rows u8 (8 at
 *                  most; 0 past the end), own u8 (1: one row more, the asker's own, wherever it is), then each row: place u32, rating u32,
 *                  won u32, lost u32, flags u8 (1 the asker's), fighter u64 (its ui_chara, 0 not known), name[32] (UTF-8, zeros after it) */
#define _CRT_SECURE_NO_WARNINGS
#include <string.h>

#include <windows.h>
#include "net_board.h"
#include "net_set.h"
#include "ranked_sets.h"

enum { ASK_SIZE = 1 + 4, HEAD = 1 + 1 + 4 + 4 + 1 + 1, ROW = 4 * 4 + 1 + 8 + 32 };
enum { AGAIN_MS = 2000, EVERY_MS = 10000, NONE_MS = 30000, WAIT_MS = 3000, READ_MS = 3000, NONE_ASKS = 3 };   /* (WAIT: unanswered this long is no answer) */
static u32 get32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }

static SRWLOCK lock = SRWLOCK_INIT;
static struct {                          /* (lock) */
    NetBoard now;
    int region, soon;                    /* the list wanted, 0 the lobby's own; ask at once */
    u32 first;
    u64 read, since, sent;               /* when it was last looked at; the first ask not answered yet (0: none); the last ask */
    int asks;                            /* without an answer in this stay */
} at;
static NetBoardSend *lobby_send;         /* (client thread) */

static int right(void) { return at.now.answers && at.now.first == at.first && at.now.region == (at.region ? at.region : at.now.home); }   /* (locked) the page wanted is here */

void net_board_lobby(int again, NetBoardSend *send) {
    lobby_send = send;
    if (again) return;
    AcquireSRWLockExclusive(&lock);
    memset(&at.now, 0, sizeof at.now);
    at.since = at.sent = 0; at.asks = 0;
    ReleaseSRWLockExclusive(&lock);
}

void net_board_tick(u64 t) {
    if (!net_sets_on() || !lobby_send) return;
    AcquireSRWLockExclusive(&lock);
    u64 gap = !at.now.answers && at.asks >= NONE_ASKS ? NONE_MS : at.since ? AGAIN_MS : EVERY_MS;
    int looks = at.read && t - at.read < READ_MS, due = looks && ((at.soon && gap != NONE_MS) || !at.sent || t - at.sent >= gap);
    u8 p[ASK_SIZE] = {(u8)at.region, (u8)(at.first >> 24), (u8)(at.first >> 16), (u8)(at.first >> 8), (u8)at.first};
    if (!looks) at.since = 0;
    if (due) { at.soon = 0; at.sent = t; at.asks++; if (!at.since) at.since = t; }
    ReleaseSRWLockExclusive(&lock);
    if (due) lobby_send(p, sizeof p);
}

static NetBoardRow row_of(const u8 *p) {
    NetBoardRow r = {.place = get32(p), .rating = get32(p + 4), .won = get32(p + 8), .lost = get32(p + 12), .mine = p[16] & 1,
                     .fighter = (u64)get32(p + 17) << 32 | get32(p + 21)};
    net_name_read(r.name, p + 25);
    return r;
}
void net_board_answer(const u8 *p, int n) {   /* taken whole or not at all */
    if (!net_sets_on() || n < HEAD) return;
    int count = p[10], own = p[11] == 1;
    NetBoard b = {.region = p[0], .home = p[1], .first = get32(p + 2), .players = get32(p + 6), .count = count};
    if (count > NET_BOARD_ROWS || n < HEAD + (count + own) * ROW) return;
    if (b.region < 1 || b.region > NET_BOARD_REGIONS || b.home < 1 || b.home > NET_BOARD_REGIONS) return;
    for (int i = 0; i < count; i++) b.rows[i] = row_of(p + HEAD + i * ROW);
    if (own) b.own = row_of(p + HEAD + count * ROW);
    AcquireSRWLockExclusive(&lock);
    if (b.first == at.first && b.region == (at.region ? at.region : b.home)) {   /* (else the answer to the ask before) */
        b.answers = at.now.answers + 1;
        at.now = b;
        at.since = 0; at.asks = 0;
    }
    ReleaseSRWLockExclusive(&lock);
}

int net_board_get(NetBoard *out) {
    memset(out, 0, sizeof *out);
    if (!net_sets_on()) return 0;
    u64 t = GetTickCount64();
    AcquireSRWLockExclusive(&lock);
    *out = at.now;
    out->state = at.since && t > at.since && t - at.since > WAIT_MS ? NET_BOARD_NO_ANSWER : right() ? NET_BOARD_LISTED : NET_BOARD_ASKING;
    if (!at.read || t - at.read >= READ_MS) at.soon = 1;   /* (looked at again: a new one at once) */
    at.read = t;
    ReleaseSRWLockExclusive(&lock);
    return 1;
}

void net_board_page(int region, u32 first) {
    AcquireSRWLockExclusive(&lock);
    at.region = region >= 1 && region <= NET_BOARD_REGIONS ? region : 0;
    at.first = first;
    at.soon = 1; at.since = 0;           /* (another page: its own time to be answered) */
    ReleaseSRWLockExclusive(&lock);
}
