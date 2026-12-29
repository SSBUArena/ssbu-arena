/* Rollback netcode, the parts that do not touch the game (plan\phases\N1_rollback_netcode.md, N1b_slippi_rollback_study.md):
 * pad records, the input queues (local delay, remote prediction, mismatch = where a rollback starts), the wire format of
 * the input messages and the time sync decision. Written for this project after the design of Slippi's netplay
 * (project-slippi/Ishiiruka, GPL-2.0-or-later) and of melee-unlocked's mu_net (GPL-2.0-or-later); no code copied.
 * Plain C, no Windows, no game: tests\rb_test.c checks it alone.
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef RB_H
#define RB_H
#include <stdint.h>
#include <stddef.h>

#define RB_MAX_PLAYERS 8
#define RB_RING 256                                /* frames kept per player (must be a power of two) */
#define RB_MAX_ROLLBACK 7                          /* frames a rollback can reach back (Slippi: 7) */
#define RB_STICK_REST 1600                         /* |stick| at or below this is exactly 0 (noise must not cause rollbacks) */

typedef struct { uint64_t buttons; int16_t lx, ly, rx, ry; } RbPad;      /* as nnhid.c fill_pad builds it */

/* ---------------------------------------------------------------- input queues (rb_input.c) */
void rb_input_reset(int nplayers, int local, int delay);   /* frames are counted from 1 */
int rb_input_delay(void);
int rb_input_delay_more(int n, int most);          /* the local delay longer from the next pad on, in a match (the last pad held); returns it */
RbPad rb_pad_rest(RbPad p);                        /* the stick clamp both sides apply before a pad is stored or sent */
int rb_pad_equal(const RbPad *a, const RbPad *b);
/* the local player's pad read at `frame`: kept for frame + delay; returns the pad that applies at `frame` (empty in the first frames) */
RbPad rb_input_local(int frame, RbPad now);
int rb_input_local_latest(void);                   /* newest frame with a local pad (frame + delay of the last call) */
int rb_input_local_get(int frame, RbPad *out);     /* 1 when that frame's local pad is known (to send it again) */
/* a pad of player `p` for `frame` from the network; a frame already known is ignored (redundant copies) */
void rb_input_remote_put(int p, int frame, RbPad pad);
int rb_input_remote_latest(int p);                 /* newest consecutive frame received from player p (0 = none) */
/* the pad player p uses at `frame`: the real one, or the last real one repeated (*predicted = 1, recorded for the check) */
RbPad rb_input_get(int p, int frame, int *predicted);
/* a hint: what player p's controller held shortly before `frame`'s pad was read (RB_MSG_HINT). Only the guess uses it: the real pad of a
 * frame always wins, and a hint never marks a frame wrong. seq: the newer of two hints for one frame counts */
void rb_input_remote_hint(int p, int frame, int seq, RbPad pad);
typedef struct { long long got, late, frames, other, saved, harmed; } RbHintStat;      /* hints received, for a frame already known; frames that ran on a guess, on a
                                                    * guess changed by a hint; of those: right where the old guess was wrong, and the reverse */
void rb_input_hint_stat(RbHintStat *o);
/* the earliest frame whose prediction was wrong since the last call, or 0; the caller rolls back to it */
int rb_input_take_mismatch(void);
/* the newest frame every player's real pad is known for (the "finalized" frame: no rollback can reach before it) */
int rb_input_finalized(void);

/* ---------------------------------------------------------------- wire format (rb_wire.c), little-endian */
enum { RB_MSG_PADS = 1, RB_MSG_ACK = 2, RB_MSG_PING = 3, RB_MSG_PONG = 4,
       RB_MSG_HINT = 5 };                          /* HINT: player, count = its number (u16), newest = the frame it is about, pads[0]; a game that does not know it drops it */
#define RB_HINT_LEN 24
#define RB_PAD_WIRE 16
#define RB_PADS_HEAD 20
#define RB_MAX_PADS_PER_MSG 64
typedef struct {
    int type;
    int player, count;                             /* PADS: who sent, how many pads (newest first) */
    int32_t newest, ack, check_frame;              /* PADS: frame of the first pad; the sender's ack of our pads; checksum frame */
    uint32_t check;
    RbPad pads[RB_MAX_PADS_PER_MSG];
    uint64_t time_us, echo_us;                     /* PING: time_us; PONG: echo_us = the ping's, time_us = the answerer's */
    int32_t frame;                                 /* ACK, PING, PONG: the sender's current frame */
} RbMsg;
size_t rb_msg_build(uint8_t *buf, size_t cap, const RbMsg *m);           /* bytes written, 0 when it does not fit */
int rb_msg_parse(const uint8_t *buf, size_t len, RbMsg *m);              /* 1 = a valid message */

/* ---------------------------------------------------------------- time sync (rb_timesync.c) */
typedef struct { int skip, advance; double speed; } RbSyncAction;
void rb_ts_reset(int frame_us);
/* one sample: how far (microseconds) this side's frame clock is ahead of the peer's (positive = ahead) */
void rb_ts_sample(int32_t offset_us);
/* every 30 frames: what to do (skip one frame, run `advance` extra frames spread out, or a speed factor) */
RbSyncAction rb_ts_decide(int frame);
int32_t rb_ts_offset(void);                        /* the current estimate */
void rb_ts_clear(void);                            /* (0.2.80) the samples dropped, the estimate kept (SSBU_RB_NET_TSFRESH) */
int rb_ts_count(void);                             /* samples since the last reset / clear (at most 30) */

/* ---------------------------------------------------------------- pace telemetry (rb_pace.c, local only: nothing goes on the wire) */
/* Each normal tick is timed from one go to the next (the paced frame period); ticks with a rollback, a stall for the other
 * player or a time sync extra are not counted. A PC is "behind" when the mean of its last RB_PACE_SPAN counted ticks (each at
 * most RB_PACE_CLAMP_MS) is over RB_PACE_BEHIND_MS. Verdict at the match's end, speed first. */
#define RB_PACE_FRAME_MS (1000.0 / 60)
#define RB_PACE_LATE_MS (RB_PACE_FRAME_MS + 2.0)
#define RB_PACE_BEHIND_MS (RB_PACE_FRAME_MS + 1.5)
#define RB_PACE_CLAMP_MS 50.0
#define RB_PACE_SPAN 60
#define RB_PACE_SPEED 0.95
#define RB_PACE_BEHIND_SHARE 0.10    /* (M109.5: was 0.25; two-PC rounds p8/p9: slow laptop 25% behind (17% late), healthy PCs 0-4%) */
#define RB_PACE_CATCH_SHARE 0.25
typedef struct RbPace { uint8_t late[RB_PACE_SPAN]; double ms[RB_PACE_SPAN]; int n, next, nlate; } RbPace;
void rb_pace_reset(RbPace *p);
int rb_pace_frame(RbPace *p, double ms);           /* one counted tick; 1 = late (past RB_PACE_LATE_MS) */
double rb_pace_mean(const RbPace *p);
int rb_pace_behind(const RbPace *p);
enum { RB_PACE_FULL, RB_PACE_OURS, RB_PACE_LINK, RB_PACE_CATCH };
int rb_pace_verdict(double own_behind, double speed, double catch_share);

#endif
