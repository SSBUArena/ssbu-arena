/* Between two games of a Ranked set (only with ranked_sets_on(); hooks: os_port.c. Addresses: 13.0.4, through GA):
 * the versus card shows the match that is played, and "Rematch?" is not asked while the set goes on.
 *
 * In the game (read off 13.0.5):
 *   main+0x32e5e10 (the loading screens' owner) = makes the versus card: [[+ 0xa8] + 0x80] the card. It takes each player's
 *                  fighter and costume from the fighter select's panels, and the rules from the rules chosen there. Both
 *                  are still the search's in a set: the lobby's fighters, time and stocks are written in the match's
 *                  set-up alone (debug_mode.c)
 *   PANEL(i)       + 8 its kind (3: nobody), + 0x18 the fighter that plays, + 0x20 the costume
 *   RULES          + 0 the kind (0 time, 1 stock, 2 stamina), + 3 the time, seconds (16 bits), + 5 the stocks
 *   the card       + 0xfc4, + 0xfc5: the marks for the Smash Ball and for other items
 *   the match's set-up: MATCH + 0x48 the time in frames, + 0x4c the stocks; + 0x580 the players, 0x260 each: + 0 the
 *                  fighter, + 0x19 the costume
 *   main+0x147f960 (a part of the results' scene) = opens "Rematch?", or another popup in its place. Its next state waits
 *                  until no popup is up and takes the answer from [[POPUPS] + 8] + 0x118 (0 none, 1 No, 2 Yes)
 *   main+0x3290ba0 (the popups' table, id) = 1: the table has that popup. With 0 the part opens none, and goes on as above
 *
 * So the card is made with the match's values in the panels and rules, which are put back at once; and the popup is said
 * not to be there, with Yes as its answer: all that Yes does is done by the game itself.
 * After the set's last game too, with No as the answer: Yes would go into Quickplay's waiting room. The
 * room's owner gives it once the other player is out of the room, or after OWNER_WAIT_MS: with the owner out first the other
 * game stood on a black picture for 9 s more (m5-02). main+0x147f960 runs once, at the part's start; the state it asks for
 * (main+0x147f480, [part + 0x10] its x0) runs once a frame until it has the answer, and is not run meanwhile.
 *
 * The card's own sounds are left out while the versus screen (gpu_set_versus.h) covers it: they go with what the card shows.
 *   main+0x3313970 (the menus' sounds, the name's hash40, a kind) = may this sound be played; the card asks before each of its
 *                  five (main+0x1eec30c to 0x1eecfd0), and goes on without where the answer is no. The stage select asks as
 *                  well: its cursor is silent when it is put on a stage without a press, as the point for the game before comes up
 */
#include "os_port.h"
#include "net_set.h"
#include "gpu_set.h"
#include "set_flow.h"

#define OWNER_WAIT_MS 4000
int set_hand_put(void);      /* (hle_set_select.c) 1: the stage page is up, and its cursor is where it was put before this player could move it */
int set_leave_wait(void);    /* (hle_set_select.c) 1: this game owns the room and the other player is still in it */

#define PANEL(i)      (GA(0x7105307798ull) + 0x1c8ull * (u64)(i))
#define RULES         GA(0x7105309975ull)
#define MATCH         GA(0x71052c41b0ull)
#define PLAYER(i)     (MATCH + 0x580 + 0x260ull * (u64)(i))
#define POPUPS        GA(0x710532e820ull)
#define REMATCH       0x58ffff1cb2b11288ull   /* the popup's id */
enum { NOBODY = 3, KIND_STOCK = 1, ANSWER_NO = 1, ANSWER_YES = 2, PLAYERS = 2 };

/* ---- the versus card --------------------------------------------------------------------------------- */

static u64 card_of(u64 owner) {
    u64 a = ld64(owner + 0xa8);
    return a ? ld64(a + 0x80) : 0;
}
static u64 card_owner;   /* (the game's thread) the owner of the last card made in a set */
/* (the game's thread, rb_rollback.c, once a frame of the entrances) 1: the game's card still covers the fight. The game takes
 * it out of [owner + 0xa8] when its picture is over; how long that takes differs from game to game (1.5 to 2.8 s measured) */
int set_card_there(void) {
    static u64 was = ~0ull;
    u64 card = card_owner ? card_of(card_owner) : 0, is = card ? ld64(card + 0xfa0) : 1;
    if (is != was) { was = is; os_log("[set] versus card: %s, state %08x %08x\n", card ? "there" : "gone", (u32)is, (u32)(is >> 32)); }
    return card != 0;
}
HLE_WRAP(71032e5e10) {
    if (!rb_set_stage_on()) { f_71032e5e10_orig(c); return; }
    u64 owner = c->x[0], before = card_of(owner);
    u64 chara[PLAYERS]; u8 colour[PLAYERS], kind = ld8(RULES), stocks = ld8(RULES + 5);
    u16 time = ld16(RULES + 3);
    for (int i = 0; i < PLAYERS; i++) {
        chara[i] = ld64(PANEL(i) + 0x18); colour[i] = ld8(PANEL(i) + 0x20);
        if (ld32(PANEL(i) + 8) == NOBODY || !ld64(PLAYER(i))) continue;
        st64(PANEL(i) + 0x18, ld64(PLAYER(i))); st8(PANEL(i) + 0x20, ld8(PLAYER(i) + 0x19));
    }
    st8(RULES, KIND_STOCK); st16(RULES + 3, (u16)(ld32(MATCH + 0x48) / 60)); st8(RULES + 5, ld8(MATCH + 0x4c));
    f_71032e5e10_orig(c);
    u64 card = card_of(owner);
    if (card && card != before) {
        card_owner = owner;
        st8(card + 0xfc4, 0); st8(card + 0xfc5, 0);   /* (a set has no items) */
        os_log("[set] versus card: %016llx colour %u, %016llx colour %u, %u stocks, %u s (the select had %016llx %u, %016llx %u, kind %u, %u stocks, %u s)\n",
                (unsigned long long)ld64(PANEL(0) + 0x18), ld8(PANEL(0) + 0x20), (unsigned long long)ld64(PANEL(1) + 0x18), ld8(PANEL(1) + 0x20),
                ld8(RULES + 5), ld16(RULES + 3), (unsigned long long)chara[0], colour[0], (unsigned long long)chara[1], colour[1], kind, stocks, time);
    }
    for (int i = 0; i < PLAYERS; i++) { st64(PANEL(i) + 0x18, chara[i]); st8(PANEL(i) + 0x20, colour[i]); }
    st8(RULES, kind); st16(RULES + 3, time); st8(RULES + 5, stocks);
}

/* Its sounds. Where the versus screen can't be shown the card is seen, and heard */
HLE_WRAP(7103313970) {
    static const char *const CARDS[] = {"se_matchup_mark", "se_matchup_mark_fast", "se_matchup_silhouette", "se_matchup_display", "se_matchup_envi"};
    static u64 hash[sizeof CARDS / sizeof *CARDS];
    enum { N = sizeof CARDS / sizeof *CARDS };
    if (rb_set_stage_on()) {
        u64 is = c->x[1] & 0xffffffffffull;
        for (int i = 0; i < N; i++) {
            if (!hash[i]) hash[i] = fight_hash40(CARDS[i]);
            if (is != hash[i]) continue;
            if (!set_versus_takes()) break;
            os_log("[set] versus card: its %s left out\n", CARDS[i]);
            c->x[0] = 0;
            return;
        }
    }
    static u64 cursor;
    if (!cursor) cursor = fight_hash40("se_system_cursor");
    if ((c->x[1] & 0xffffffffffull) == cursor && set_hand_put()) {   /* (the point for the game before is heard alone) */
        os_log("[set] stage select: the cursor's sound left out: no press moved it\n");
        c->x[0] = 0;
        return;
    }
    f_7103313970_orig(c);
}

/* ---- "Rematch?" -------------------------------------------------------------------------------------- */

static u64 owner_state; static ULONGLONG owner_ms;   /* (the game's thread) the part's states held, since when. 0: none */

static int asking, left_out;   /* (the game's thread) the part runs, in a set that goes on; it was about to ask */

HLE_WRAP(7103290ba0) {
    if (asking && c->x[1] == REMATCH) { left_out = 1; c->x[0] = 0; return; }
    f_7103290ba0_orig(c);
}

HLE_WRAP(710147f960) {
    int over = rb_set_ended() || (net_set_end2() && set_quick() && set_closed());   /* (closed: the other player went, or it is void) */
    if (!rb_set_fight() || (over && !net_set_end2())) { f_710147f960_orig(c); return; }
    u64 part = c->x[0];
    asking = 1; left_out = 0;
    f_710147f960_orig(c);
    asking = 0;
    if (!left_out) { os_log("[set] after the results: \"Rematch?\" was not what the game was about to ask: left to it\n"); return; }
    u64 a = ld64(POPUPS), popups = a ? ld64(a + 8) : 0;
    if (popups) st32(popups + 0x118, over ? ANSWER_NO : ANSWER_YES);
    os_log("[set] after the results: \"Rematch?\" left out, the set %s%s\n", over ? "is over" : "goes on",
            !popups ? ": NO popups to answer in" : over ? " (as No)" : " (as Yes)");
    owner_state = over && popups && set_leave_wait() ? ld64(part + 0x10) : 0;
    owner_ms = GetTickCount64();
    if (owner_state) os_log("[set] after the results: this game owns the room: the other goes first\n");
}

/* (the part's states) state 1, run once a frame: nothing while a popup is up, then the answer is taken and the part ends */
HLE_WRAP(710147f480) {
    if (owner_state && c->x[0] == owner_state) {
        ULONGLONG held = GetTickCount64() - owner_ms;
        int in = set_leave_wait();
        if (in && held < OWNER_WAIT_MS) return;
        os_log("[set] after the results: the other player is %s after %llu ms\n", in ? "still in the room" : "out of the room", (unsigned long long)held);
        owner_state = 0;
    }
    f_710147f480_orig(c);
}
