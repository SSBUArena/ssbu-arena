/* The stage a Ranked search waits in is quiet, with ranked_sets_on(): no items, one CPU in place of three, and it stands still until the
 * player asks for more; the room's own plates at the bottom, its status and its clock at the top right are gone.
 *
 * In the game (read off 13.0.5; the addresses here are 13.0.4's):
 *   main+0x1790100 = sets that stage up: the melee mode 13, items on their level 2, this player's record, and in records 4, 5
 *                  and 6 the same fighter as a CPU of level 1, in a costume drawn at random
 *   a record nobody has: the fighter "none", its kind 0xff, its type 2. The match set-up passes those by, as it
 *                  does every place without a player: two of the CPUs become that
 *   main+0x6b7ae0 = a CPU's thinking, each frame: what it presses comes from there alone. The game itself leaves it at once for a
 *                  CPU that is not to think (its byte + 0x69), so the one that is left out here stands, and still falls, is hit and
 *                  comes back as any fighter
 *   main+0x1bc83a0 = a choice in the room's menu: which setting (0 the CPUs' number, 1 their movement), and which of its values. The
 *                  number is left out here, or more CPUs could be asked for: it stays what the room began with
 *   main+0x13cdd00 = makes that menu: [[[x0 + 0x50] + 0x130] + 0x80]. Its + 0x428 is how the CPUs behave, 7 "attack" or 1 "stop", and
 *                  + 0x270 the text that says it. The stage reads the value every frame, so "stop" is put there, and
 *                  said, as the menu is made; with "attack" picked in it the CPU thinks again
 *   info_waiting  = the room's layout (hle_set_layout.c takes the panes out as it is built): players (the row at the bottom),
 *                  info_progress (the status), info_timer, info_shoot. The menu with "Leave" stays
 *   [[0x710532e7c8] + 8] = the black between two scenes. Its byte + 0x69: it is on, from the frame it begins until the frame it goes
 *                  again (the scripts ask for it as FadeManager's is_faded; the game's main loop sets it)
 *   main+0x37a3ea0 = (messages, label) -> a label's text. "mel_chara_select_anyone_single" is the title of Quickplay's fighter select, asked
 *                  for as that select is built, "mnu_anyone_title" that of the panel before it (competitive.c goes past it): a search given
 *                  up comes back there. With a lobby that plays sets both say "Ranked"; any other text is the game's own
 * Only Ranked's, and only while that stage is what was set up last: a fight, and every other mode, has its CPUs and items. What is written
 * is written as that stage is set up and as its menu is made: never in a match with rollback. The hooks go in with the others (os_port.c). */
#include "os_port.h"
#include "gpu_set.h"
#include "hle_set_layout.h"
#include "net_set.h"

#define MELEE         GA(0x71052c41b0ull)   /* a byte: the melee mode of what was set up last */
#define WAITING_STAGE 13
#define ITEMS         (MELEE + 0x54)    /* how often items come: 0 never */
#define RECORD(i)     (MELEE + 0x580 + 0x260 * (u64)(i))
#define RECORD_KIND   0x8               /* (from a record) the fighter's kind, 16 bits, */
#define RECORD_TYPE   0xa               /* and who plays it: 0 a player, 1 a CPU, 2 nobody */
#define NO_FIGHTER    0xC1FFFF0000000000ull
#define FADES         GA(0x710532e7c8ull)
#define PANE_TEXT     GA(0x7103779b70ull)   /* (a pane's place, a label) */
enum { MENU_BEHAVES = 0x428, MENU_SAYS = 0x270, STOP = 1, ATTACK = 7 };
enum { FIRST_CPU = 4, CPUS = 3 };

void set_keep_take(int first);          /* hle_set_keep.c */
int set_quickplay(Cpu *c);              /* hle_set_select.c: the MODE there is now is Quickplay, which Ranked is here */
static const char LABEL_STOP[] = "mel_mockbattle_cp_stop";   /* (the game's own text of that name) */

static volatile int quiet;              /* the waiting stage set up last is Ranked's */
static volatile int thinks;             /* and the player has picked "attack" in its menu */

int set_room_quiet(void) { return quiet && ld8(MELEE) == WAITING_STAGE; }
int set_room_black(void) {
    u64 fades = os_sets_hooked() > 0 ? ld64(FADES) : 0, black = fades ? ld64(fades + 8) : 0;
    return black && ld8(black + 0x69);
}

HLE_WRAP(7101790100) {
    f_7101790100_orig(c);
    quiet = net_sets_on() && ld8(MELEE) == WAITING_STAGE && set_quickplay(c);
    set_layout_room(quiet);
    thinks = 0;
    if (!quiet) return;
    set_keep_take(1);
    u32 items = ld32(ITEMS);
    int gone = 0;
    st32(ITEMS, 0);
    for (int i = FIRST_CPU + 1; i < FIRST_CPU + CPUS; i++) {
        u64 r = RECORD(i);
        if (ld8(r + RECORD_TYPE) != 1) continue;
        st64(r, NO_FIGHTER);
        st16(r + RECORD_KIND, 0xff);
        st8(r + RECORD_TYPE, 2);
        gone++;
    }
    os_log("[set] room: quiet: items %u to 0, %d CPUs gone, one stands still (its type %u)\n", items, gone, ld8(RECORD(FIRST_CPU) + RECORD_TYPE));
}

HLE_WRAP(71006b7ae0) {
    if (quiet && !thinks && set_room_quiet()) return;
    f_71006b7ae0_orig(c);
}

HLE_WRAP(7101bc83a0) {
    if (quiet && set_room_quiet()) {
        u32 which = ld32(c->x[1]), value = ld32(c->x[2]);
        if (!which) return;
        if (which == 1 && value <= 1) thinks = !value;   /* (0 attack, 1 stop) */
    }
    f_7101bc83a0_orig(c);
}

HLE_WRAP(71013cdd00) {
    u64 stage = ld64(c->x[0] + 0x50);
    f_71013cdd00_orig(c);
    if (!quiet || !set_room_quiet()) return;
    u64 made = stage ? ld64(stage + 0x130) : 0, menu = made ? ld64(made + 0x80) : 0;
    if (!menu || ld32(menu + MENU_BEHAVES) != ATTACK) { os_log("[set] room: its menu is not as expected: left alone\n"); return; }
    st32(menu + MENU_BEHAVES, STOP);
    c->x[0] = menu + MENU_SAYS; c->x[1] = H2G(LABEL_STOP);
    rt_call(c, PANE_TEXT);
    os_log("[set] room: its menu says that the CPU stands still\n");
}

/* ---- the search's end, and the select's title ---- */
static const u16 TITLE[] = {'R', 'a', 'n', 'k', 'e', 'd', 0};   /* (English in every language of the game, as the texts of a set are) */
HLE_WRAP(71037a3ea0) {
    const char *label = c->x[1] ? P(const char, c->x[1]) : "";
    if (!net_sets_on() || (strcmp(label, "mel_chara_select_anyone_single") && strcmp(label, "mnu_anyone_title"))) { f_71037a3ea0_orig(c); return; }
    set_search_on(0);
    c->x[0] = H2G(TITLE);
}
