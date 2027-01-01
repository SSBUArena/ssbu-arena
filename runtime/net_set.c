/* Ranked's best-of-3 sets, the lobby's side (net_set.h, ranked_set.h): the lobby's SET_STATE kept, this game's marks said with
 * SET_ACTION at once and every second until the step moves on. hello goes as soon as the lobby was joined and every 5 s until a
 * SET_STATE came: any SET_ACTION is answered with one, so a hello that got lost is said again. A set the lobby is silent about
 * for that long is asked for in the same way (a SET_STATE that got lost). No socket here: net_relay.c's client thread calls the
 * "client thread" parts and gives the function that sends. tests/test_set_steps.py builds it with a clock of its own.
 *
 * All of it big-endian, after the "SU" header:
 *  28 SET_ACTION   client: cookie u64, set id u32 (0 in hello), step u16, kind u8 (ranked_set.h RS_ACT_*), marks u16 (stage bits; 1 in a
 *                  hello: this game says SEEN; in RS_ACT_IDLE seconds, see there), fighter u64, colour u8 (both in RS_ACT_FIGHTER alone)
 *  29 SET_STATE    lobby: set id u32, step u16, phase u8 (RS_*), game u8, best of u8, this player's wins u8, the other's u8, turn u8 (1
 *                  this player, 2 the other), stages to mark u8, stage u8 (255 none; in RS_OVER RS_VOID_* or RS_HOW_*), yours u16, theirs
 *                  u16, closed u16, the other's marks so far u16, tenths of a second left u16 (300 until both are ready), why u8, rating
 *                  before u32, rating now u32, the other's name[32], fighter u64, colour u8; and from a lobby with the further rules:
 *                  vote u8, seconds to answer it u8, how the last ended u8, may ask u8, stocks u8, seconds u16, flags u8 (RS_FLAG_*),
 *                  the other's rating u32 */
#define _CRT_SECURE_NO_WARNINGS
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <windows.h>
#include "os_types.h"
#include "net_set.h"
#include "ranked_set.h"
#include "ranked_sets.h"

int os_log(const char *fmt, ...);   /* (os_port.c) */

static u16 get16(const u8 *p) { return (u16)(p[0] << 8 | p[1]); }
static u32 get32(const u8 *p) { return (u32)get16(p) << 16 | get16(p + 2); }
static u64 get64(const u8 *p) { return (u64)get32(p) << 32 | get32(p + 4); }
static void put16(u8 *p, u16 v) { p[0] = (u8)(v >> 8); p[1] = (u8)v; }
static void put32(u8 *p, u32 v) { put16(p, (u16)(v >> 16)); put16(p + 2, (u16)v); }
static void put64(u8 *p, u64 v) { put32(p, (u32)(v >> 32)); put32(p + 4, (u32)v); }
static u64 now_ms(void) { return GetTickCount64(); }

enum { SET_NAME_LEN = 32 };
#define SET_ACTION_SIZE (4 + 2 + 1 + 2 + 8 + 1)   /* (after the cookie) */
#define SET_STATE_SIZE (4 + 2 + 8 + 5 * 2 + 1 + 4 + 4 + SET_NAME_LEN + 8 + 1)
#define SET_HELLO_MS 5000
#define SET_AGAIN_MS 1000
#define SET_UNAPPLIED_TIMES 4
#define SET_STALE_MS 1500   /* (more time left than this over what is counted here: an old SET_STATE) */
#define SET_LEFT_WAITING 300   /* (a step's time in tenths, as it stands until both players are ready) */
static SRWLOCK set_lock = SRWLOCK_INIT;
static NetSet set_now;                                        /* (set_lock) */
static u64 set_heard;                                         /* (set_lock) when the lobby last said it */
static int set_said, set_soon;                                /* (set_lock) RS_ACT_* to say until the step moves on (0 none); at once */
static u32 set_over;                                          /* (client thread) the last set that ended: a late word of it is passed over */
static u32 set_ready_id;                                      /* (set_lock) the strike screen is up for this set, */
static int set_ready_step;                                    /* (set_lock) and this step */
static int set_unapplied, set_unapplied_step;                 /* (set_lock) times still to say, in this step, that this fight is played without the stage */
static int set_unapplied_on;                                  /* (set_lock) 1: such a fight is under way; 2: and it was said */
static int set_unapplied_here;                                /* (set_lock) 1: this step's alone, for the match never began */
static u32 set_fight_id;                                      /* (set_lock) the set and step the last match was set up in */
static int set_fight_step;
static volatile LONG set_idle_now = -1;                       /* RS_ACT_IDLE's marks; -1: no fight */
static u64 set_idle_sent;                                     /* (client thread) */
static u32 set_begun_id;                                      /* (set_lock) the set and game whose steps are under way, */
static int set_begun_game, set_begun;                         /* (set_lock) and 1: their time runs */
static u64 set_ready_sent, set_unapplied_sent;                /* (client thread) */
static int set_answered;                                      /* (client thread) a SET_STATE came from this lobby */
static int set_vote_kind, set_vote_times;                     /* (set_lock) RS_ACT_CANCEL_* to say, and how often still */
static u64 set_vote_sent;
#define SET_VOTE_TIMES 3                                      /* (until a SET_STATE shows it; a message may be lost) */
#define SET_VOTE_AGAIN_MS 400
static u64 set_sent, set_hello_sent;                          /* (client thread) */
static u32 set_seen_id;                                       /* (set_lock) the set whose end was shown, */
static int set_seen_times;                                    /* (set_lock) and how often still to say so (a message may be lost) */
static u64 set_seen_sent;
#define SET_SEEN_TIMES 3

static volatile LONG lobby_plays;                             /* 1: joined to a lobby whose WELCOME says that it plays sets */
static NetSetSend *lobby_send;                                /* (client thread) */
static char player_name[SET_NAME_LEN + 1];                    /* (set_lock to write; read a moment old at most) */

static volatile LONG sets_rollback = 1, sets_wait;
void net_sets_rollback(int on) { InterlockedExchange(&sets_rollback, on != 0); InterlockedExchange(&sets_wait, 0); }
void net_sets_wait(void) { InterlockedExchange(&sets_wait, 1); }
int net_sets_play(void) { return !ranked_sets_on() ? 0 : sets_wait ? -1 : sets_rollback != 0; }
int net_sets_on(void) { return lobby_plays && sets_rollback; }
int net_sets_need_rollback(void) { return lobby_plays && !sets_rollback; }
int net_set_rules_on(void) { return ranked_sets_on(); }
int net_set_end2(void) { return ranked_sets_on(); }
const char *net_player_name(void) { return player_name; }

static void set_new_start(void) {   /* (client thread) a set that goes on there is said again: hello asks */
    AcquireSRWLockExclusive(&set_lock);
    memset(&set_now, 0, sizeof set_now);
    set_said = set_soon = 0;
    set_begun_id = 0;
    set_vote_times = 0;
    ReleaseSRWLockExclusive(&set_lock);
    set_answered = 0;
    set_hello_sent = 0;
    set_over = 0;
}

void net_set_lobby(int version, int again, const char *name, NetSetSend *send) {
    if (!ranked_sets_on()) return;
    int plays = version >= 1;
    if (!again) set_new_start();
    AcquireSRWLockExclusive(&set_lock);
    snprintf(player_name, sizeof player_name, "%s", name ? name : "");
    ReleaseSRWLockExclusive(&set_lock);
    lobby_send = send;
    if (InterlockedExchange(&lobby_plays, plays) != plays || !again)
        os_log(plays ? "[set] this lobby plays Ranked in sets\n" : "[set] this lobby does not play Ranked in sets: single matches, as without ranked_sets\n");
}
void net_set_lobby_gone(void) { InterlockedExchange(&lobby_plays, 0); }

/* The next character of UTF-8 text, and past it; 0xFFFD for a byte that is none */
static unsigned utf8_next(const char **s) {
    const u8 *p = (const u8 *)*s;
    int more = p[0] < 0x80 ? 0 : p[0] >= 0xC2 && p[0] < 0xE0 ? 1 : p[0] >= 0xE0 && p[0] < 0xF0 ? 2 : p[0] >= 0xF0 && p[0] < 0xF5 ? 3 : -1;
    unsigned c = more <= 0 ? p[0] : p[0] & (0x3Fu >> more);
    for (int i = 1; i <= more; i++) {
        if ((p[i] & 0xC0) != 0x80) { more = -1; break; }
        c = c << 6 | (p[i] & 0x3F);
    }
    if (more < 0 || (more == 2 && (c < 0x800 || (c >= 0xD800 && c < 0xE000))) || (more == 3 && (c < 0x10000 || c > 0x10FFFF))) { *s += 1; return 0xFFFD; }
    *s += more + 1;
    return c;
}
/* A player's name (32 bytes of a message) as text that can be shown: a "?" for what would move, hide or turn the text around it */
void net_name_read(char *out, const u8 *p) {
    char in[SET_NAME_LEN + 1];
    int o = 0;
    memcpy(in, p, SET_NAME_LEN);
    in[SET_NAME_LEN] = 0;
    for (const char *s = in; *s;) {
        const char *at = s;
        unsigned c = utf8_next(&s);
        if (c < 0x20 || (c >= 0x7F && c < 0xA0) || c == 0xAD || c == 0x61C || (c >= 0x200B && c <= 0x200F) || (c >= 0x2028 && c <= 0x202E)
            || (c >= 0x2060 && c <= 0x206F) || c == 0xFEFF || c == 0xFFFD) { out[o++] = '?'; continue; }
        memcpy(out + o, at, (size_t)(s - at));
        o += (int)(s - at);
    }
    out[o] = 0;
}

static void set_send(u32 id, int step, int kind, u32 marks, u64 fighter, int colour) {
    u8 p[SET_ACTION_SIZE];
    put32(p, id);
    put16(p + 4, (u16)step);
    p[6] = (u8)kind;
    put16(p + 7, (u16)marks);
    put64(p + 9, fighter);
    p[17] = (u8)colour;
    if (lobby_send) lobby_send(p, sizeof p);
}

void net_set_tick(u64 t) {   /* (client thread, joined) */
    if (!net_sets_on()) return;
    AcquireSRWLockExclusive(&set_lock);
    int kind = set_said, due = kind && (set_soon || t - set_sent >= SET_AGAIN_MS);
    int lost = set_now.phase != RS_NONE && set_now.phase != RS_OVER && t - set_heard >= SET_HELLO_MS;
    NetSet s = set_now;
    if (due) set_soon = 0;
    int up = !kind && s.id && s.waiting && set_ready_id == s.id && set_ready_step == s.step && t - set_ready_sent >= SET_AGAIN_MS;
    int first = set_unapplied_on == 1;   /* (at once in the strikes too, which go on without this game's screen; again in each step) */
    if (set_unapplied_step != s.step && (set_unapplied_here || !set_unapplied_on)) set_unapplied = set_unapplied_on = set_unapplied_here = 0;   /* (the game played again is another one) */
    if (set_unapplied_on && set_unapplied_step != s.step) { set_unapplied_step = s.step; set_unapplied = SET_UNAPPLIED_TIMES; }
    int tell = !kind && set_unapplied && s.id && (rs_stepping(s.phase) || s.phase == RS_PLAY) && t - set_unapplied_sent >= SET_AGAIN_MS;
    if (tell) { set_unapplied--; if (set_unapplied_on) set_unapplied_on = 2; }
    int vote = set_vote_times > 0 && s.id && t - set_vote_sent >= SET_VOTE_AGAIN_MS ? set_vote_kind : 0;
    if (vote) { set_vote_times--; set_vote_sent = t; }
    LONG idle = set_idle_now;
    int still = idle >= 0 && ((idle & 0xff) >= RS_IDLE_SAYS || idle >> 8 >= RS_IDLE_SAYS) && s.id && s.phase == RS_PLAY && s.id == set_fight_id && s.step == set_fight_step
                && t - set_idle_sent >= SET_AGAIN_MS;
    u32 seen = set_seen_times > 0 && t - set_seen_sent >= SET_VOTE_AGAIN_MS ? set_seen_id : 0;
    if (seen) { set_seen_times--; set_seen_sent = t; }
    ReleaseSRWLockExclusive(&set_lock);
    if (vote) set_send(s.id, s.step, vote, 0, 0, 0);
    if (seen) set_send(seen, 0, RS_ACT_SEEN, 0, 0, 0);
    if (still) { set_send(s.id, s.step, RS_ACT_IDLE, (u32)idle, 0, 0); set_idle_sent = t; }
    if (due) { set_send(s.id, s.step, kind, s.mine, kind == RS_ACT_FIGHTER ? s.fighter : 0, kind == RS_ACT_FIGHTER ? s.colour : 0); set_sent = t; }
    if (up) { set_send(s.id, s.step, RS_ACT_READY, 0, 0, 0); set_ready_sent = t; }
    if (tell) {
        if (first) os_log("[set] step %d: the lobby is told that game %d is played without its stage and rules\n", s.step, s.game);
        set_send(s.id, s.step, RS_ACT_NOT_APPLIED, 0, 0, 0);
        set_unapplied_sent = t;
    }
    if (!kind && (!set_answered || lost) && (!set_hello_sent || t - set_hello_sent >= SET_HELLO_MS)) {
        if (!set_hello_sent) os_log("[set] hello said\n");
        set_send(0, 0, RS_ACT_HELLO, 1, 0, 0);
        set_hello_sent = t;
    }
}

static void say_more(char *line, size_t size, const char *fmt, ...) {
    size_t at = strlen(line);
    va_list a;
    va_start(a, fmt);
    if (at < size) vsnprintf(line + at, size - at, fmt, a);
    va_end(a);
}
void net_set_state(const u8 *p, int n) {   /* (client thread) n bytes: taken whole or not at all */
    if (n < SET_STATE_SIZE || !net_sets_on()) return;
    static const char *const PHASE[] = {"no set", "strike", "ban", "pick", "play", "the next game's search", "over", "fighter"};
    static const char *const WHY[] = {"", "won", "lost", "won: the other player left", "lost: this player left", "void", "cancelled: both players agreed"};
    const u8 *x = n >= SET_STATE_SIZE + RS_EXTRA ? p + SET_STATE_SIZE : NULL;   /* (a lobby's further rules) */
    int cancelled = x && p[6] == RS_OVER && p[24] == RS_WHY_CANCELLED;
    static const char *wrong_said;
    RankedState r = {.id = get32(p), .phase = p[6], .game = p[7], .best_of = p[8], .wins = p[9], .losses = p[10], .turn = p[11],
                     .to_mark = p[12], .stage = p[13], .yours = get16(p + 14), .theirs = get16(p + 16), .closed = get16(p + 18),
                     .marks = get16(p + 20), .why = cancelled ? RS_WHY_VOID : p[24], .fighter = get64(p + 33 + SET_NAME_LEN), .colour = p[41 + SET_NAME_LEN]};
    int step = get16(p + 4);
    const char *wrong = rs_state_wrong(&r);
    if (wrong) {
        if (wrong != wrong_said) os_log("[set] a SET_STATE of the lobby not understood (%s): passed over\n", wrong);
        wrong_said = wrong;
        return;
    }
    set_answered = 1;
    NetSet s = {0};
    if (r.phase != RS_NONE) {
        if (r.id == set_over && r.phase != RS_OVER) return;
        if (rs_over_late(r.phase, r.id, set_over, set_now.id)) return;   /* (only this thread writes set_now) */
        s = (NetSet){.id = r.id, .step = step, .phase = r.phase, .game = r.game, .wins = r.wins, .losses = r.losses,
                     .my_turn = (rs_stepping(r.phase) || (r.phase == RS_PLAY && r.fighter)) && r.turn == 1,
                     .to_mark = rs_marking(r.phase) ? r.to_mark : 0,
                     .fighter = r.phase == RS_PLAY ? r.fighter : 0, .colour = r.phase == RS_PLAY ? r.colour : 0,
                     .stage = (r.phase == RS_PLAY || r.phase == RS_SEARCH || r.phase == RS_FIGHTER) && r.stage < RS_STAGES ? r.stage : -1,
                     .yours = r.yours, .theirs = r.theirs, .closed = r.closed, .marks = r.marks,
                     .left_ms = get16(p + 22) * 100, .why = r.phase == RS_OVER ? r.why : 0, .void_why = rs_void_why(&r), .how_left = rs_how_left(&r), .mmr_was = get32(p + 25), .mmr = get32(p + 29)};
        net_name_read(s.name, p + 33);
        if (cancelled) s.why = RS_WHY_CANCELLED;
        if (x) {
            s.vote = x[0] <= RS_VOTE_THEIRS ? x[0] : RS_VOTE_NONE; s.vote_left_s = x[1];
            s.vote_end = x[2] <= RS_VOTE_NO_ANSWER ? x[2] : RS_VOTE_END_NONE; s.may_ask = x[3] == 1;
            s.stocks = rs_game_stocks(x[4]); s.seconds = rs_game_seconds(get16(x + 5));
            if (!s.stocks || !s.seconds) s.stocks = s.seconds = 0;
            s.unrated = (x[7] & RS_FLAG_NOT_RATED) != 0;
            s.silent = (x[7] & RS_FLAG_SILENT) != 0;
            if (s.phase == RS_PLAY) s.idle = x[7] & RS_FLAG_IDLE_YOU ? RS_IDLE_YOU : x[7] & RS_FLAG_IDLE_THEY ? RS_IDLE_THEY : x[7] & RS_FLAG_IDLE_WARN ? RS_IDLE_WARN : RS_IDLE_NONE;
            s.theirs_mmr = get32(x + 8);
            if (s.phase == RS_OVER && n >= SET_STATE_SIZE + RS_EXTRA_NEW) s.theirs_new = get32(x + 12);
        }
    }
    AcquireSRWLockExclusive(&set_lock);
    NetSet was = set_now;
    if (s.id && s.id == was.id && !rs_step_newer(step, was.step)) { ReleaseSRWLockExclusive(&set_lock); return; }   /* (an older one, late) */
    int same = s.id && s.id == was.id, steps = rs_stepping(s.phase);
    if (same && steps && s.step == was.step && s.phase == was.phase && !was.waiting && was.left_ms > 0) {
        /* (within a step the time only runs down: with more of it left, this one is older than the one there is) */
        double left = was.left_ms - (double)(now_ms() - set_heard);
        if (s.left_ms > (left > 0 ? left : 0) + SET_STALE_MS) {
            ReleaseSRWLockExclusive(&set_lock);
            static int stale;
            if (stale++ < 20) os_log("[set] stale state dropped: step %d with %d.%d s left, %.1f s here\n", step, s.left_ms / 1000, s.left_ms / 100 % 10, left / 1000);
            return;
        }
    }
    if (!steps || s.id != set_begun_id || s.game != set_begun_game) { set_begun_id = s.id; set_begun_game = steps ? s.game : 0; set_begun = 0; }
    int runs = steps && !set_begun && get16(p + 22) < SET_LEFT_WAITING;
    if (runs) set_begun = 1;
    s.waiting = steps && !set_begun;   /* (a later step begins with the whole time too, but its time runs) */
    if (same) s.quitting = was.quitting;
    if (same && s.step == was.step) {
        s.mine = was.mine; s.confirmed = was.confirmed;
        if (s.phase == RS_FIGHTER) { s.fighter = was.fighter; s.colour = was.colour; }
    }
    else if (!s.quitting || s.phase == RS_OVER) set_said = 0;
    if (s.phase == RS_NONE || s.phase == RS_OVER) { set_said = 0; s.quitting = 0; }
    if (s.vote != was.vote || s.vote_end != was.vote_end || s.id != was.id) set_vote_times = 0;   /* (it was heard) */
    set_now = s;
    set_heard = now_ms();
    ReleaseSRWLockExclusive(&set_lock);
    if (s.phase == RS_OVER) set_over = s.id;
    if (s.id && s.id == was.id) {   /* (the vote to cancel, and a game's own rules: said at each change) */
        static const char *const END[] = {"", "both agreed", "declined", "no answer"};
        if (s.vote != was.vote && s.vote) os_log("[set] vote: %s to cancel the set, %d s to answer\n", s.vote == RS_VOTE_YOURS ? "this player asks" : "the other player asks", s.vote_left_s);
        static const char *const IDLE[] = {"", "this player stands still: it has to move now", "this player stood still too long and loses this game", "the other player stood still too long and loses this game"};
        if (s.idle != was.idle && s.idle) os_log("[set] game %d: %s\n", s.game, IDLE[s.idle]);
        if (s.vote_end != was.vote_end && s.vote_end) os_log("[set] vote: over: %s\n", END[s.vote_end]);
        if (s.stocks != was.stocks && s.stocks) os_log("[set] game %d is played with %d stock%s and %d:%02d\n", s.game, s.stocks, s.stocks == 1 ? "" : "s", s.seconds / 60, s.seconds % 60);
    }
    if (s.id && s.id != was.id && s.unrated) os_log("[set] set %08x is not rated: no rating changes\n", (unsigned)s.id);
    if (runs) os_log("[set] game %d: the steps' time runs\n", s.game);
    if (s.id == was.id && s.phase == was.phase && (!s.id || s.step == was.step)) return;
    if (!s.id) { if (was.id) os_log("[set] the lobby has no set for this player any more\n"); return; }
    if (s.id != was.id) os_log("[set] set %08x: best of 3 against \"%s\"\n", (unsigned)s.id, s.name);
    char line[512] = "";
    say_more(line, sizeof line, "[set] step %d: %s, game %d, %d-%d", s.step, PHASE[s.phase], s.game, s.wins, s.losses);
    if (s.phase == RS_FIGHTER) say_more(line, sizeof line, ", %s to choose, %d.%d s", s.my_turn ? "this player" : "the other", s.left_ms / 1000, s.left_ms / 100 % 10);
    if (rs_marking(s.phase))
        say_more(line, sizeof line, ", %s turn, %d to mark, yours %02x, theirs %02x, closed %02x, %d.%d s", s.my_turn ? "this player's" : "the other's", s.to_mark,
                (unsigned)s.yours, (unsigned)s.theirs, (unsigned)s.closed, s.left_ms / 1000, s.left_ms / 100 % 10);
    if (s.stage >= 0) say_more(line, sizeof line, ", stage %d (%s)", s.stage, RANKED_STAGES[s.stage].name);
    if (s.phase == RS_PLAY && s.fighter)
        say_more(line, sizeof line, ", %s fighter is %016llx, costume %d", s.my_turn ? "this player's" : "the other's", (unsigned long long)s.fighter, s.colour);
    static const char *const HOW[RS_HOWS] = {"", " (went)", " (connection lost)", " (forfeited)"};
    if (s.phase == RS_OVER) say_more(line, sizeof line, ": %s%s, %s%s%srating %u -> %u", WHY[s.why], HOW[s.how_left], s.void_why ? "(" : "", rs_void_text(s.void_why), s.void_why ? "), " : "", (unsigned)s.mmr_was, (unsigned)s.mmr);
    os_log("%s\n", line);
}

int net_set_get(NetSet *out) {
    memset(out, 0, sizeof *out);
    out->stage = -1;
    if (!net_sets_on()) return 0;
    u64 t = now_ms();
    AcquireSRWLockShared(&set_lock);
    if (set_now.id) *out = set_now;
    u64 ago = t > set_heard ? t - set_heard : 0;
    ReleaseSRWLockShared(&set_lock);
    out->heard_ms = ago > 0xFFFFFFFFu ? 0xFFFFFFFFu : (u32)ago;
    if (!out->waiting) out->left_ms = out->left_ms > (int)out->heard_ms && out->heard_ms < 0x7FFFFFFF ? out->left_ms - (int)out->heard_ms : 0;
    return 1;
}

/* PING: once a second, in a set four times. The lobby's --gone-after takes 3 s without a word for a player who is gone, and where
 * nothing else is sent two PINGs lost in a row were that. */
int net_set_ping_ms(void) {
    if (!net_sets_on()) return 1000;
    AcquireSRWLockShared(&set_lock);
    int on = set_now.id && set_now.phase != RS_NONE && set_now.phase != RS_OVER;
    ReleaseSRWLockShared(&set_lock);
    return on ? 250 : 1000;
}

static int set_say(u32 id, int step, u32 marks, int kind) {
    if (!net_sets_on()) return 0;
    AcquireSRWLockExclusive(&set_lock);
    NetSet *s = &set_now;
    int ok = s->id == id && s->step == step && rs_marking(s->phase) && s->my_turn && !s->confirmed && !s->quitting
             && !(marks & ~rs_allowed(s->yours, s->theirs, s->closed)) && rs_count(marks) <= s->to_mark
             && (kind != RS_ACT_CONFIRM || rs_count(marks) == s->to_mark);
    int news = ok && (kind == RS_ACT_CONFIRM || marks != s->mine);
    if (news) { s->mine = marks; s->confirmed = kind == RS_ACT_CONFIRM; set_said = kind; set_soon = 1; }
    ReleaseSRWLockExclusive(&set_lock);
    if (news) os_log("[set] step %d: this player's marks %02x%s\n", step, (unsigned)marks, kind == RS_ACT_CONFIRM ? ", confirmed" : "");
    return ok;
}
int net_set_mark(u32 id, int step, u32 marks) { return set_say(id, step, marks, RS_ACT_MARKS); }
int net_set_confirm(u32 id, int step, u32 marks) { return set_say(id, step, marks, RS_ACT_CONFIRM); }
int net_set_fighter(u32 id, int step, u64 fighter, int colour) {
    if (!net_sets_on()) return 0;
    AcquireSRWLockExclusive(&set_lock);
    NetSet *s = &set_now;
    int ok = s->id == id && s->step == step && s->phase == RS_FIGHTER && s->my_turn && !s->confirmed && !s->quitting && rs_fighter_ok(fighter, colour);
    if (ok) { s->fighter = fighter; s->colour = colour; s->confirmed = 1; set_said = RS_ACT_FIGHTER; set_soon = 1; }
    ReleaseSRWLockExclusive(&set_lock);
    if (ok && fighter) os_log("[set] step %d: this player changes to %016llx, costume %d\n", step, (unsigned long long)fighter, colour);
    else if (ok) os_log("[set] step %d: this player keeps the fighter\n", step);
    return ok;
}

int net_set_cancel(int yes) {
    if (!net_sets_on()) return 0;
    AcquireSRWLockExclusive(&set_lock);
    NetSet *s = &set_now;
    int live = s->id && s->phase != RS_NONE && s->phase != RS_OVER && !s->quitting;
    int ok = live && (yes ? s->vote == RS_VOTE_THEIRS || (s->vote == RS_VOTE_NONE && s->may_ask) : s->vote == RS_VOTE_THEIRS);
    int asks = ok && yes && s->vote == RS_VOTE_NONE;
    if (ok) { set_vote_kind = yes ? RS_ACT_CANCEL_YES : RS_ACT_CANCEL_NO; set_vote_times = SET_VOTE_TIMES; set_vote_sent = 0; }
    ReleaseSRWLockExclusive(&set_lock);
    if (ok) os_log("[set] vote: this player %s\n", asks ? "asks to cancel the set" : yes ? "agrees to cancel the set" : "declines to cancel the set");
    return ok;
}

void net_set_quit(void) {
    if (!net_sets_on()) return;
    AcquireSRWLockExclusive(&set_lock);
    int ok = set_now.phase != RS_NONE && set_now.phase != RS_OVER && !set_now.quitting;
    if (ok) { set_now.quitting = 1; set_said = RS_ACT_QUIT; set_soon = 1; }
    ReleaseSRWLockExclusive(&set_lock);
    if (ok) os_log("[set] this player gives the set up\n");
}

void net_set_seen(u32 id) {
    if (!net_sets_on()) return;
    AcquireSRWLockExclusive(&set_lock);
    set_seen_id = id; set_seen_times = SET_SEEN_TIMES; set_seen_sent = 0;
    ReleaseSRWLockExclusive(&set_lock);
    os_log("[set] the end of set %08x was shown: the lobby is told\n", (unsigned)id);
}

void net_set_idle(int mine, int theirs) {
    InterlockedExchange(&set_idle_now, mine < 0 || theirs < 0 ? -1 : (mine > 255 ? 255 : mine) | (theirs > 255 ? 255 : theirs) << 8);
}

void net_set_ready(u32 id, int step) {
    AcquireSRWLockExclusive(&set_lock);
    int news = id && (set_ready_id != id || set_ready_step != step);
    set_ready_id = id; set_ready_step = step;
    int said = news && set_now.id == id && set_now.waiting;
    ReleaseSRWLockExclusive(&set_lock);
    if (said) os_log("[set] step %d: this game is ready; waiting for the other one\n", step);
}

void net_set_not_applied(int on) {
    if (on && !net_sets_on()) return;
    AcquireSRWLockExclusive(&set_lock);
    if (on == 2 && set_fight_id && set_fight_id == set_now.id && set_fight_step != set_now.step) {
        /* (the walk off the stage took its time, and the RESULT had told the lobby: what it says now is the game played again) */
        int step = set_fight_step;
        ReleaseSRWLockExclusive(&set_lock);
        os_log("[set] the game of step %d did not begin, as the lobby knows: it has gone on\n", step);
        return;
    }
    if (!on) { set_fight_id = set_now.id; set_fight_step = set_now.step; }   /* (said at each set-up) */
    if (on || set_unapplied_on != 1 || set_unapplied_step != set_now.step) {
        set_unapplied = on ? SET_UNAPPLIED_TIMES : 0;
        set_unapplied_step = set_now.step;
    }   /* (else it is over before it was said: said all the same, in this step) */
    set_unapplied_on = on != 0;
    set_unapplied_here = on == 2;
    ReleaseSRWLockExclusive(&set_lock);
    if (on) os_log(on == 2 ? "[set] this game of the set did not begin: it is to be played again\n" : "[set] this fight is played without the lobby's stage and rules\n");
}
