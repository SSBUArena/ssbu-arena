/* After a Ranked set the fighter select has this player's fighter and costume again
 * also where the game lost them: the set ended on the stage page, or the other player was gone.
 *
 * In the game (13.0.5, read off the binary, and seen in runs; the addresses in the code are 13.0.4's):
 *   main+0x1765b20 = keeps the select as this player left it, in SAVED, at a match's set-up: after the stage page, so a set
 *                  that ends there has no copy. SAVED_THERE until it is put back
 *   main+0x2317050 (sequence) = leaves the match's room, each frame until it is out. Then it puts SAVED back, if it is there
 *   main+0x178c070 (mode) = a select set up anew: every panel is emptied
 *   main+0x1846880 (view) = a fighter select's start: main+0x1839390 loads the pictures of the costumes the panels name, then
 *                  main+0x183be60 starts the panels (put back only there, another costume than the first had no picture). It
 *                  takes a panel's fighter as chosen only when that player has a controller already (PANELS + 0xe50, 0x240
 *                  each player: -1 none, or not on this PC); else they join, and pick, anew
 *
 * After "Rematch?" and No the fighter is still there. A set that ends on the stage page has no copy to put back. With the other
 * player gone and the match's connection closed before the results are over, the game does not ask "Rematch?" and comes to the
 * select without main+0x2317050, with no copy and no fighter (r1-04): there the set's match set up since tells. So
 * this player's panel and controller are kept here from the search's waiting stage, and put back first as the select
 * starts without a fighter: only the select it was, only in Ranked, only after a match's room or a set's match, and once. */
#include <stdio.h>
#include <string.h>

#include "os_port.h"
#include "net_set.h"

#define KEEP_MS     30000
#define MODE        GA(0x71053040f0ull)
#define MODE_SOLO   0x07010101u
#define SAVED       GA(0x710530d398ull)
#define SAVED_THERE GA(0x7105312ef8ull)   /* a byte: 1 from the match found until it is put back */
#define SAVED_MODE  GA(0x7105307530ull)
#define PANELS      GA(0x7105307760ull)
#define PANEL_KIND  0x40              /* (from PANELS or SAVED) the first panel: 3 nobody, */
#define PANEL_CHARA 0x48              /* the fighter, */
#define PANEL_COLOUR 0x58             /* the costume */
#define NOBODY      3

int game_fight_on(void);

static volatile LONG64 left_ms;       /* the room was left and the game put its copy back; 0: not, or a select has started since */

/* what is kept: the first panel, and that player's controller, without which the select has them join anew */
#define PANEL_1     (PANELS + 0x10)
#define PLAYER_1    (PANELS + 0xe50)
enum { PANEL_SIZE = 0x1c8, PLAYER_SIZE = 0x240 };
static u8 panel_1[PANEL_SIZE], player_1[PLAYER_SIZE];
static int took, renew;     /* a pick is kept; a search has started since, so the next one seen takes its place */
static volatile int fought;  /* a Ranked set's match was set up since the last select */

static int has_fighter(u64 at) {
    u64 chara = ld64(at + PANEL_CHARA);
    return chara >> 56 == 0xC1 && (chara & 0xffffffffffull) && ld32(at + PANEL_KIND) != NOBODY;
}

static void look(const char *where) {
    os_log("[set] keep: %s: select %08x, panel 1 kind %u fighter %016llx costume %u; the copy: there %u, select %08x, kind %u fighter %016llx costume %u; left %d, match %d, controller %08x\n",
            where, ld32(MODE), ld32(PANELS + PANEL_KIND), (unsigned long long)ld64(PANELS + PANEL_CHARA), ld8(PANELS + PANEL_COLOUR),
            ld8(SAVED_THERE), ld32(SAVED_MODE), ld32(SAVED + PANEL_KIND), (unsigned long long)ld64(SAVED + PANEL_CHARA), ld8(SAVED + PANEL_COLOUR),
            left_ms != 0, fought, ld32(PANELS + 0xe50));
}

HLE_WRAP(710178c150) {   /* (13.0.5: main+0x178c070) */
    f_710178c150_orig(c);
    if (!took && !fought) return;
    if (ld32(MODE) != MODE_SOLO) fought = 0;   /* (another select: that set is behind) */
    look("a select set up anew");
}

/* The game's thread: a search's waiting stage is set up (first, hle_set_room.c), and each frame of it (hle_set_select.c), as the
 * panels can still be empty at the first. This player's is the one with a controller here: in a room of someone else's the
 * first panel is theirs. Each game of a set has a waiting stage too: the pick before stays until there is another */
void set_keep_take(int first) {
    if (first) renew = 1;
    for (u64 i = 0; i < 8 && renew; i++) {
        if (!has_fighter(PANELS + i * PANEL_SIZE) || (i32)ld32(PLAYER_1 + i * PLAYER_SIZE) < 0) continue;
        took = 1; renew = 0;
        memcpy(panel_1, P(u8, PANEL_1 + i * PANEL_SIZE), PANEL_SIZE);
        memcpy(player_1, P(u8, PLAYER_1 + i * PLAYER_SIZE), PLAYER_SIZE);
        os_log("[set] keep: panel %d is this player's\n", (int)i + 1);
        look(first ? "taken as the search starts" : "taken in the waiting stage");
    }
}

/* (hle_set_select.c set_match_applied) a Ranked set's match is set up */
void set_keep_match(void) { fought = 1; }

HLE_WRAP(7102316c00) {   /* (13.0.5: main+0x2317050) */
    if (took) left_ms = (LONG64)GetTickCount64();
    f_7102316c00_orig(c);
}

static void put_back(void) {
    LONG64 left = left_ms;
    int match = fought;
    if (!took && !fought) return;
    look("a select starts");
    fought = 0;
    if (ld32(MODE) != MODE_SOLO) return;
    int due = took && !game_fight_on() && (match || ld8(SAVED_THERE) || (left && (LONG64)GetTickCount64() - left < KEEP_MS));
    left_ms = took = renew = 0;
    if (!due || has_fighter(PANELS)) return;
    u8 station = ld8(PANEL_1);
    os_wrote(PANEL_1, PANEL_SIZE);
    memcpy(P(u8, PANEL_1), panel_1, PANEL_SIZE);
    st8(PANEL_1, station);
    os_wrote(PLAYER_1, PLAYER_SIZE);
    memcpy(P(u8, PLAYER_1), player_1, PLAYER_SIZE);
    look("put back");
}

HLE_WRAP(7101846880) {
    put_back();
    f_7101846880_orig(c);
}
