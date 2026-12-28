/* "Get Ready" for good: in the game's Online modes the opponent is found, "Get Ready" shows on the waiting stage, the other game
 * goes away before the match is set up, and both plates stay at "Waiting..." with no way back.
 *
 * WHAT THE GAME DOES (13.0.5 main.elf, read and run function by function in an emulator on made-up memory; the two code addresses
 * below are the same on 13.0.4 and in both builds' function lists). The waiting stage (melee mode 13) is a machine of steps, the
 * next one at mode + 0x1d0:
 *   - the wait for an opponent (main+0x1564a30) looks at the network error queue first (online manager + 0x78, count + 0x28): not
 *     empty -> the error step (main+0x1565570: waits for the error dialog to be closed, then stops the stage's own steps);
 *   - the stage's scene leaves by the finish code at mode + 0x17c: the finish check (main+0x1563610) turns 1 into 5, which the scene
 *     answers with its fade and exit (main+0x151b208). 0, all the error step alone leaves, it answers with nothing: the stage stays up;
 *   - "Get Ready" (main+0x1566f30) waits for ONE byte of the matchmaking manager M (online manager + 0x88): M + 0x26a62, "the
 *     players agreed, or one left in time". Until it is set the step does not look at the error queue, at a request to leave, or
 *     at a clock. After it, it does go to the same error step when the queue is not empty;
 *   - an error that comes meanwhile is taken off the queue by the menu layer, which tells the Online scene. The scene closes the
 *     network, and that clears the byte. Then the scene waits, without a time limit, for its child scene (the waiting stage) to
 *     end. No job is left to set the byte: each waits for the other. (Inferred: that none of the byte's other writers, the message
 *     handlers and the fight netcode, runs with the network closed.)
 * Also inferred: that a player's stuck game was in this step (its log fits: the ban check the scene makes on such an error, no traffic
 * in or out from that second, the waiting stage running on). The "[online] Get Ready" lines below say so next time.
 *
 * WHAT THIS FILE DOES: a hook on the Get Ready step, which sees when the wait cannot end any more (online_getready.h gr_step: the
 * byte not set, M with nothing to do for 1 s, and its network closed, or an error seen and the other game silent).
 *   - Default: a line in the log, a notice, the finish code 1 and the game's own error step as the next step. The stage fades out and
 *     the menu comes back. Nothing else is written, no message is sent, no match state is touched: a match, a set-up or a player
 *     who waits for an opponent is never in this step.
 *   - SSBU_ONLINE_GETREADY=0: nothing hooked, as 0.2.92.
 * When the other game is only silent (its own traffic and the rollback pings, SSBU_ONLINE_GETREADY_S seconds, this game's lobby
 * link alive) the log and the player are told, and nothing else is done in any mode: the game may still end the wait. Whether it
 * always does is not known; with the network left open, no job and no error, this file does not end it.
 * Not in Local Wireless rooms (the same waiting stage, not looked at here).
 * 13.0.4 and 13.0.2: not checked on a dump; both functions' fingerprints are checked first and on any difference nothing is
 * hooked (as online_penalty.c). The Get Ready step's covers the byte's offset. */
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>
#include "runtime.h"
#include "hostrt.h"
#include "online_getready.h"

int hook_install(uint64_t addr, void (*repl)(Ctx *, void *), void *user, ImportFn *orig);      /* fighter_sdk\hook_host.c */
const char *hook_error(void);

static ImportFn g_gr_orig;
static GrWatch g_gr;
static int g_gr_quiet = 10;     /* (10 s: a choice. in two logged pairings the game's traffic in averaged 3.7 and 5.5 packets a second, from 10 s counters; the longest gap was not measured) */

static uint64_t gr_r64(uint64_t a) { return *(volatile uint64_t *)(uintptr_t)a; }
static uint32_t gr_r32(uint64_t a) { return *(volatile uint32_t *)(uintptr_t)a; }

/* the game's own way out of the waiting stage: the finish code and the error step (above) */
static void gr_end_stage(uint64_t mode) {
    void r1_wrote(uint64_t, uint64_t);
    r1_wrote(mode + 0x17c, 4); r1_wrote(mode + 0x1d0, 16);      /* marked for run-ahead's restore and the rollback ring (r1_state.c) */
    *(volatile uint32_t *)(uintptr_t)(mode + 0x17c) = 1;
    *(volatile uint64_t *)(uintptr_t)(mode + 0x1d0) = GA(0x7101565570ull);      /* the next step, as the game writes it (a plain function: + 0x1d8 = 0) */
    *(volatile uint64_t *)(uintptr_t)(mode + 0x1d8) = 0;
}
/* the Get Ready step (x0 = the melee mode), every frame of it on the game's main thread */
static void gr_hook(Ctx *c, void *user) {
    (void)user;
    int nnldn_role(void), nnldn_text_it(void); long long net_game_heard_at(void), net_lobby_heard_ms(void), rbn_heard_at(void);
    void menu_popup_ms(const char *title, const char *text, int ms); int r1_ra_phase(void);
    if (r1_ra_phase() == 1) { g_gr_orig(c); return; }      /* run-ahead (r1_state.c): a speculative pass is undone, the real pass decides */
    uint64_t mode = c->x[0], g = gr_r64(GA(0x71052c3c58ull)), x = g ? gr_r64(g + 8) : 0, q = x ? gr_r64(x + 0x78) : 0, m = x ? gr_r64(x + 0x88) : 0;
    if (!q || !m || nnldn_role()) { g_gr_orig(c); return; }
    long long now = (long long)GetTickCount64(), game = net_game_heard_at(), rb = rbn_heard_at();
    GrIn in = { *(volatile uint8_t *)(uintptr_t)(m + 0x26a62), gr_r64(m + 0x30) || gr_r64(m + 0x60) || gr_r32(m + 0x70), (int)gr_r32(m + 0x74),
                (int)gr_r64(q + 0x28), game > rb ? game : rb, net_lobby_heard_ms() };
    int d = gr_step(&g_gr, &in, now, g_gr_quiet);
    if (d == GR_WAIT) { g_gr_orig(c); return; }
    printf("[online] Get Ready: %s after %.1f s: the other game's own traffic heard %.1f s ago, its rollback messages %.1f s ago (-1 never), lobby answered %lld ms ago; "
           "network %d, %s, error seen %d%s\n", d == GR_LEAVE ? "the wait cannot end any more" : "the other game is silent", (now - g_gr.start) / 1000.0,
           game > 0 ? (now - game) / 1000.0 : -1.0, rb > 0 ? (now - rb) / 1000.0 : -1.0, in.lobby_ago, in.net, in.busy ? "busy" : "nothing to do", g_gr.err,
           d == GR_SAY ? "" : ": the game's own error step ends the waiting stage");
    fflush(stdout);
    int it = nnldn_text_it();                           /* (words true whichever side the cause is on: an error may be this game's own, a silence may end) */
    menu_popup_ms(d == GR_SAY ? it ? "Nessuna risposta dall'avversario" : "No answer from the opponent" : it ? "Connessione persa" : "Connection lost", "", 15000);
    if (d == GR_LEAVE) { gr_end_stage(mode); g_gr = (GrWatch){0}; return; }
    g_gr_orig(c);
}

void online_getready_init(void) {                       /* boot.c, after the game's static constructors */
    const char *e = getenv("SSBU_ONLINE_GETREADY"), *s = getenv("SSBU_ONLINE_GETREADY_S");
    if (e && e[0] == '0') { printf("[online] Get Ready: not watched (SSBU_ONLINE_GETREADY=0)\n"); fflush(stdout); return; }
    if (s && *s) { g_gr_quiet = atoi(s); if (g_gr_quiet < 5) g_gr_quiet = 5; if (g_gr_quiet > 60) g_gr_quiet = 60; }
    int k1 = ga_code_check(GA(0x7101566f30ull)), k2 = ga_code_check(GA(0x7101565570ull));
    if (k1 != 1 || k2 != 1) printf("[online] Get Ready: the game's code is not the one this build knows on %s (code checks %d %d): not watched\n", game_build_name(), k1, k2);
    else if (!hook_install(GA(0x7101566f30ull), gr_hook, NULL, &g_gr_orig)) printf("[online] Get Ready: hook FAILED (%s): not watched\n", hook_error());
    else printf("[online] Get Ready: watched, ended with the game's own error step when it cannot end by itself (SSBU_ONLINE_GETREADY=0: off; %s)\n", game_build_name());
    fflush(stdout);
}
