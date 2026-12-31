/* Where the pings are drawn (nvn_vk_draw.c ldn_ping_draw), decided so that they sit still. No Windows, no Vulkan: tests/ping_place_test.py checks it.
 * "compute" is the sign of a fight's picture the renderer has, taken at each present: the game ran compute work since the last one. A picture shown
 * again, a hitch, a pause or a screen faster than the game leaves it out for some presents, so it says that a fight is there, never that it is gone:
 *  - a rollback match: nothing until the fight is seen, then next to the stock icons until the match is over, whatever the presents say;
 *  - after it: nothing until the fight's pictures are gone for PING_GONE_MS, then the list (the room, the select);
 *  - a room's fight on the game's own netcode, 2 players: next to the stock icons, held PING_GONE_MS over presents without compute;
 *  - else the list, top right. */
#pragma once
#include <stdint.h>
enum { PING_HIDE, PING_FIGHT, PING_LIST };
#define PING_SEEN 30                                    /* presents with compute, none more than PING_GAP_MS from the next: a fight */
#define PING_GAP_MS 500
#define PING_GONE_MS 3000
typedef struct { int match, after, fight, seen; uint64_t at, ended; } PingPlace;
static int ping_place(PingPlace *p, int match, int compute, int players, uint64_t now) {
    if (now - p->at > PING_GAP_MS) p->seen = 0;
    if (match && !p->match) { p->match = 1; p->after = p->fight = p->seen = 0; }
    if (!match && p->match) { p->match = 0; p->after = 1; p->fight = 0; p->ended = now; }
    if (compute) { p->at = now; if (p->seen < PING_SEEN) p->seen++; }
    if (p->seen >= PING_SEEN) p->fight = 1;
    if (match) return p->fight ? PING_FIGHT : PING_HIDE;
    if (now - p->at >= PING_GONE_MS) { p->fight = 0; if (now - p->ended >= PING_GONE_MS) p->after = 0; }
    return p->after ? PING_HIDE : p->fight && players == 2 ? PING_FIGHT : PING_LIST;
}
/* Whose number stands left in a fight: order = the game's own number of player 1 and of player 2 on this screen (0 left, 1 right). A Ranked match
 * numbers its own player first, so player 2's screen has player 2 left. side[] = where each one's is drawn; two numbers that are not a 0 and a 1
 * (not set up yet, or gone again) leave it as it is: the caller starts from {0, 1}. */
static inline void ping_sides(const uint32_t order[2], int side[2]) {
    if (order[0] <= 1 && order[1] == 1 - order[0]) { side[0] = (int)order[0]; side[1] = (int)order[1]; }
}
