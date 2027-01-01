/* How long a player of a Ranked set's fight has stood still, for the lobby's idle rule (ARENA.md): the game's own misconduct check has no
 * say in a set. Counted in frames of the fight whose pads of both players are here for good, so both games count the same, and a wait
 * for the other player, or loading, is no time. An input is any change of the buttons or of a stick's side; a stick that only trembles
 * is none, and neither is one held for good (a shield, a charge). A player's time stands while the other one has done nothing for
 * SI_BOTH: two who both rest keep nobody waiting. It also stands, and is not lost, in each frame in which that player's fighter could not
 * act or it cannot be told: si_can_act. No drawing, no network, no game memory. tests/test_set_idle.py. */
#pragma once
#include <stdint.h>
#include <string.h>
enum { SI_SECOND = 60, SI_BOTH = 10 * SI_SECOND, SI_STICK = 12000 };
typedef struct { uint32_t was[2]; int still[2], count[2]; } SetIdle;
static inline uint32_t si_side(int v) { return v > SI_STICK ? 1 : v < -SI_STICK ? 2 : 0; }
static inline uint32_t si_key(uint64_t buttons, int lx, int ly, int rx, int ry) {   /* (the bits above 16 are the sticks once more) */
    return (uint32_t)(buttons & 0xffff) | si_side(lx) << 16 | si_side(ly) << 18 | si_side(rx) << 20 | si_side(ry) << 22;
}
static inline void si_begin(SetIdle *s) { memset(s, 0, sizeof *s); }
/* The game's own numbers of what a fighter is doing (its constants FIGHTER_STATUS_KIND_*, read from 13.0.5), those alone in which it takes
 * an input. All others are no time: hit, flying, thrown, grabbed, down, dizzy, asleep, buried, frozen, shield stun, dead, on the
 * platform, the entrance, the ends, a Final Smash and its target, and from SI_OWN on each fighter's own, whose numbers mean another
 * thing for every fighter. */
enum { SI_WAIT = 0, SI_FALL_AERIAL = 15,                /* standing, walking, running, turning, jumping, falling */
       SI_SQUAT = 17, SI_LANDING_LIGHT = 23, SI_GUARD_ON = 27, SI_GUARD_OFF = 29,
       SI_ATTACK = 39, SI_ATTACK_100 = 40, SI_S4_HOLD = 46, SI_LW4_HOLD = 49, SI_HI4_HOLD = 52,      /* (a jab or a smash attack held) */
       SI_PASS = 116, SI_CLIFF_WAIT = 119, SI_OTTOTTO = 126, SI_OTTOTTO_WAIT = 127,
       SI_DEAD = 181, SI_STANDBY = 470, SI_SPECIAL_N = 476, SI_SPECIAL_LW = 479, SI_OWN = 481 };
static inline int si_acts(int st) {
    return (st >= SI_WAIT && st <= SI_FALL_AERIAL) || (st >= SI_SQUAT && st <= SI_LANDING_LIGHT) || (st >= SI_GUARD_ON && st <= SI_GUARD_OFF) ||
           st == SI_ATTACK || st == SI_ATTACK_100 || st == SI_S4_HOLD || st == SI_LW4_HOLD || st == SI_HI4_HOLD ||
           st == SI_PASS || st == SI_CLIFF_WAIT || st == SI_OTTOTTO || st == SI_OTTOTTO_WAIT || (st >= SI_SPECIAL_N && st <= SI_SPECIAL_LW);
}
/* Could the player's fighter act in a frame? lines: that frame's, one per fighter, as set_result.h has them (the player s32 at 0, the
 * status s32 at 4, the motion u64 at 8, its frame and the place floats at 16, 20, 24); was: the frame's before. No line: no. A player's
 * second fighter (the Ice Climbers, a Pokemon that waits) has to be able to act too, but for one that is out while another one is not.
 * A fighter that stands (SI_WAIT) and whose motion does not go on is held by the game: a scene, a pause. */
static inline int si_can_act(const uint8_t (*lines)[40], int n, const uint8_t (*was)[40], int nwas, int player) {
    int can = 0;
    for (int i = 0; i < n; i++) {
        int32_t who, st;
        memcpy(&who, lines[i], 4); memcpy(&st, lines[i] + 4, 4);
        if (who != player || st == SI_STANDBY || st == SI_DEAD) continue;
        if (!si_acts(st)) return 0;
        if (st == SI_WAIT) for (int k = 0; k < nwas; k++) if (!memcmp(lines[i], was[k], 28)) return 0;
        can = 1;
    }
    return can;
}
/* one frame: both players' keys, and who could act in it (bit 0, bit 1) */
static inline void si_frame(SetIdle *s, uint32_t a, uint32_t b, int act) {
    const uint32_t is[2] = {a, b};
    for (int i = 0; i < 2; i++) {
        if (is[i] != s->was[i]) { s->was[i] = is[i]; s->still[i] = s->count[i] = 0; }
        else s->still[i]++;
    }
    for (int i = 0; i < 2; i++) if (s->still[i] && s->still[!i] < SI_BOTH && act >> i & 1) s->count[i]++;
}
static inline int si_seconds(const SetIdle *s, int player) { return s->count[player] / SI_SECOND; }
