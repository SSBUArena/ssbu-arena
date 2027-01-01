/* A page of Ranked's leaderboard, as the lobby has it (net_board.c; net_relay.c carries it). Three separate lists, one a server region
 * (net_region.h's table), never one of everyone. Only with ranked_sets_on(). */
#pragma once
#include "os_types.h"

enum { NET_BOARD = 32, NET_BOARD_ANSWER = 33 };          /* the messages' types: BOARD, BOARD_ROWS */
enum { NET_BOARD_ROWS = 8, NET_BOARD_REGIONS = 3 };
enum { NET_BOARD_ASKING, NET_BOARD_LISTED, NET_BOARD_NO_ANSWER };
typedef struct NetBoardRow {
    u32 place, rating, won, lost;                         /* of a player's best fighter; place 0: no row */
    int mine;                                             /* this player's */
    u64 fighter;                                          /* that fighter, a ui_chara id without its place in the game's list; 0 not known */
    char name[33];                                        /* text with no control characters; "": it is not shown */
} NetBoardRow;
typedef struct NetBoard {
    int state;                                            /* NET_BOARD_*, of the page asked for; the rest is the last answer's */
    u32 answers;                                          /* 0: this lobby never answered (one without a leaderboard) */
    int region, home;                                     /* whose list, and this lobby's own region: net_region.h's row + 1 */
    u32 first, players;
    int count;
    NetBoardRow rows[NET_BOARD_ROWS], own;                /* own: this player's, wherever it is on the list */
} NetBoard;
/* any thread */
int net_board_get(NetBoard *out);                         /* 0: no lobby that plays sets. The lobby is asked while this is called */
void net_board_page(int region, u32 first);               /* the page wanted, asked for at once: from that row on, 0 the best; region 0: the lobby's own */
/* the client thread (net_relay.c) */
typedef void NetBoardSend(const u8 *body, int n);         /* sends a BOARD: n bytes after its header and cookie */
void net_board_lobby(int again, NetBoardSend *send);      /* WELCOME; again: it is the same stay in the lobby */
void net_board_tick(u64 t);                               /* joined, some 20 times a second; t: GetTickCount64 */
void net_board_answer(const u8 *p, int n);                /* a BOARD_ROWS, without its header */
