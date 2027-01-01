/* What a Ranked set's drawing asks of the fight that runs (gpu_set_port.h): has it begun, and where its two damage panels are, for the
 * stars of the games won (gpu_set.h set_panels_look). Both are only read, on the game's thread, as it places a layout, and kept here for
 * the thread that presents, which must not look into the game's memory by itself.
 *
 * In the game (13.0.4):
 *   main+0x58700 = nn::ui2d::Pane::Calculate (x0 the pane): a layout's root, then all under it. A pane's + 0x18 is its parent (0: a root),
 *                  + 0x20 the list of its children (each by its + 8), + 0x30 and + 0x34 its place, + 0x48 its scale, + 0x58 bit 0 shown,
 *                  + 0x59 its alpha, + 0xb0 its name
 *   info_melee   = the fight's layout: the panels are the panes p1 and p2, right under its root
 *   0x71052b7f00 = the fight's camera manager, 0 without a fight's scene
 *   FighterManager: its ready-go flag (impl + 0xd2)
 * The players' names (hle_fight_names.c) go in from here too, from the fight's scene on: before its GO!, while the fighters come in.
 * A pass that the rollback runs again is left alone altogether: the picture is another pass's. */
#include "os_port.h"
#include "gpu_set.h"
#include "gpu_set_port.h"
#include "hle_fight_names.h"
int r1_ra_phase(void);                 /* r1_state.c: 2 a pass run again */
int set_in_fight(void);                /* gpu_set.c */
uint64_t hook_address(const char *name);   /* fighter_sdk\hook_host.c */

#define CAMERA_MANAGER GA(0x71052b7f00ull)

static struct { SetHudPlace place; int seen; ULONGLONG at; } panels;
static SRWLOCK panels_lock = SRWLOCK_INIT;
static volatile LONG fight_flag;
int game_fight_on(void) { return (int)fight_flag; }

/* Only the root's own children are looked at, just after the game placed them: after a fight another screen's layout can have the
 * root's address, and the panels' memory is given back by then */
static int panels_of(u64 root, u64 pane[2]) {
    int n = 0;
    pane[0] = pane[1] = 0;
    for (u64 node = ld64(root + 0x28); node && node != root + 0x20 && n < 256; node = ld64(node + 8), n++) {
        const char *name = P(char, node - 8 + 0xb0);
        if (name[0] == 'p' && (name[1] == '1' || name[1] == '2') && !name[2]) pane[name[1] - '1'] = node - 8;
    }
    return pane[0] && pane[1];
}
static void panels_placed(u64 root) {
    SetHudPlace p;
    u64 pane[2];
    int seen = 1;
    if (!panels_of(root, pane)) return;
    for (int i = 0; i < 2; i++) {
        u64 q = pane[i];
        p.x[i] = ldf(q + 0x30); p.y[i] = ldf(q + 0x34); p.z[i] = ldf(q + 0x48);
        p.a[i] = (float)ld8(q + 0x59) / 255 * (float)ld8(root + 0x59) / 255;
        if (!(ld8(q + 0x58) & 1) || !(ld8(root + 0x58) & 1) || p.y[i] > -200 || p.z[i] < 0.2f || p.z[i] > 3) seen = 0;
    }
    AcquireSRWLockExclusive(&panels_lock);
    panels.place = p; panels.seen = seen; panels.at = GetTickCount64();
    ReleaseSRWLockExclusive(&panels_lock);
}
int set_panels_look(SetHudPlace *p) {
    memset(p, 0, sizeof *p);
    if (os_sets_hooked() <= 0 || !ld64(CAMERA_MANAGER)) return -1;
    AcquireSRWLockShared(&panels_lock);
    int seen = panels.at && panels.seen && GetTickCount64() - panels.at < 1000;
    if (panels.at) *p = panels.place;
    ReleaseSRWLockShared(&panels_lock);
    return seen;
}
static int ready_go(void) {
    static u64 inst;
    if (!inst) inst = hook_address("_ZN3lib9SingletonIN3app14FighterManagerEE9instance_E");
    u64 mgr = inst ? ld64(inst) : 0, impl = mgr ? ld64(mgr) : 0;
    return impl && ld8(impl + 0xd2);
}

HLE_WRAP(7100058700) {
    u64 pane = c->x[0];
    if (r1_ra_phase() != 2 && !ld64(pane + 0x18) && ld64(CAMERA_MANAGER)) fight_names_frame(c, pane);   /* (it keeps the registers) */
    if (!set_in_fight() || r1_ra_phase() == 2 || ld64(pane + 0x18)) {   /* (every pane of every layout comes by here) */
        if (fight_flag && !set_in_fight()) InterlockedExchange(&fight_flag, 0);
        f_7100058700_orig(c);
        return;
    }
    f_7100058700_orig(c);
    InterlockedExchange(&fight_flag, ready_go());
    if (ld64(CAMERA_MANAGER)) panels_placed(pane);
}
