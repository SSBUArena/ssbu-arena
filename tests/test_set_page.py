"""What Ranked's stage page says between two games of a set: hle_set_select.c's board_of, page_early and show_placed as they stand, with the
game around them made up; the point for the game won (gpu_set_point.h), the page's coming (gpu_set_enter.h) and "Time's up" (set_time_out.h),
each alone. No game, no lobby, no pictures (those: set_page_test.py). Compiler: test_ranked_set.py."""
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from src_cut import HAVE, ROOT  # noqa: E402
from test_ranked_set import build  # noqa: E402

SELECT = (ROOT / 'runtime/hle_set_select.c').read_text(encoding='utf-8')
LAYOUT = (ROOT / 'runtime/hle_set_layout.c').read_text(encoding='utf-8')
STRIKE, BAN, PICK, PLAY, FIGHTER = 1, 2, 3, 4, 7
THEIRS = 19   # frames
STEPS = r"""#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gpu_set.h"
#include "ranked_set.h"
#include "set_steps.h"
#include "set_first.h"
#include "set_time_out.h"
typedef uint8_t u8; typedef uint32_t u32; typedef uint64_t u64;
typedef struct { int none; } Cpu;
int os_log(const char *f, ...) { return 0; }
enum { LOOK_OPEN, LOOK_CLOSED, LOOK_MARKED, SET_LAYOUT_TILES = RS_STAGES };
static SetSteps now;
static int look[RS_STAGES], done_tick, drawn_state, panel_kind, late, late_for, out, tile_hand = -1, second, rated[2];
typedef unsigned long long ULONGLONG;
static ULONGLONG held_at;
static int held_ms;                /* the picture has been held for so long (0: since now) */
static ULONGLONG GetTickCount64(void) { return 100000; }
static int point_to, quick, point_on, held, there, shown, early_ms;   /* (the point, and the picture held before the page) */
int set_quick(void) { return quick; }
int set_board_point(void) { return point_on; }
int set_between_held(void) { return held; }
void set_between_end(const char *why) { held = 0; printf("held=%%s\n", why); }
int set_ending_begin(const SetBoard *n) { return 0; }
void set_board_ready(const SetBoard *n) { printf("ready=1\nready_say=%%s\n", n->say); }
int set_page_second(void) { return second; }
static int one, slices;
int set_one_press(void) { return second && one; }
static int own, menu;   /* this player's request is open */
int set_menu_on(void) { return menu; }
int set_page_slices(void) { return slices; }
static int conn;
int set_conn_line(char *to, unsigned size, const char *they) { if (conn) snprintf(to, size, conn == 1 ? "Connection lost." : "%%s disconnected.", they); return conn; }   /* (gpu_set.c: tests/test_ranked_set.py) */
void set_vote_board(char *hint, unsigned size, int *hint_key, char *notice, unsigned notice_size, int *ask, int *sel, int *secs, int *open, int *share) { if (own) { snprintf(hint, size, "Voted to cancel...  6"); *share = 40; } (void)hint_key; (void)notice; (void)notice_size; (void)ask; (void)sel; (void)secs; (void)open; }   /* (hle_set_vote.c: tests/test_set_vote.py) */
static void board_changed(SetBoard *b) { (void)b; }
static void board_ratings(int rating[2]) { rating[0] = rated[0]; rating[1] = rated[1]; }
static u64 panel, had, theirs_had;
static u64 first_fighter(int *colour) { if (panel_kind == 3) return 0; *colour = 5; return panel; }
u64 set_fighter_had(int *colour) { *colour = had ? 3 : 0; return had; }
u64 set_fighter_theirs(int *colour) { *colour = theirs_had ? 4 : 0; return theirs_had; }
int set_fighter_number_of(u64 chara) { return (int)chara; }
static int first, first_ms, first_seen, frames = 1;   /* the page is drawn for so long (0: since now) */
static int from_ms;                /* it could have been there for so long */
static ULONGLONG first_at, first_from;
static FirstSure first_same;
static u32 ticks = 7, dark_ready;
static int first_on(void) { return first; }
static int count_theirs, first_late, first_came;
static int counts_theirs(void) { return count_theirs; }
static u64 first_theirs(u64 mine, int *colour, int *random) { if (theirs_had == 99) { *random = 1; return 0; } *colour = first_costume(theirs_had == mine, *colour, 5); return theirs_had; }
static int fighter_random(u64 chara) { return chara == 99; }
static int tile_count(u64 ui) { (void)ui; return RS_STAGES; }
static int tile_stage(u64 ui, int i) { (void)ui; return RS_STAGES - 1 - i; }
static void tile_frame(Cpu *c, u64 ui, int tile, const char *anim, float frame) { (void)c; (void)ui; (void)tile; (void)anim; (void)frame; }
static char notes[RS_STAGES][32], names[RS_STAGES][40], tab[128];
static void set_layout_turn(const char *t) { snprintf(tab, sizeof tab, "%%s", t); }
enum { SET_TILE_AS_IT_IS, SET_TILE_OPEN, SET_TILE_MARKED, SET_TILE_CLOSED };
static void set_layout_tile_dark(int tile, int how) { (void)tile; (void)how; }
static void set_layout_tile_say(int i, const char *note, const char *name) { snprintf(names[i], sizeof names[i], "%%s", name); snprintf(notes[i], sizeof notes[i], "%%s", note); }
int set_board_state(void) { return drawn_state; }
int set_board_there(void) { return there; }
int set_page_enter(void) { return 2; }
static int black, black_there;    /* the held picture has been black for a moment */
int set_enter_black(void) { return black; }
int set_between_black(void) { return black_there; }
void set_between_next(void) { if (black) printf("next=1\n"); }
void set_board_enter(int how) { if (shown && !early_ms) exit(4); printf("enter=%%d\n", how); }
int set_between_shown(SetBetween *b) { memset(b, 0, sizeof *b); b->up = held; b->ms = held ? early_ms : 0; return held; }
void set_board_end(int at_once) { printf("end=%%d\n", at_once); }
void set_steps_look(SetSteps *o) { *o = now; }
static int up, point_early, page_seen;   /* (page_seen: the page's song starts by it) */
static SetBoard board;
static SetMark marks[SET_MARKS];
void set_board_show(const SetBoard *n, const SetMark *m) { board = *n; memcpy(marks, m, sizeof marks); shown = 1; }
%s
int main(int argc, char **argv) {
    static const struct { const char *name; int *at; } SET[] = {
        {"phase", &now.phase}, {"game", &now.game}, {"wins", &now.wins}, {"losses", &now.losses}, {"my_turn", &now.my_turn}, {"can_act", &now.can_act},
        {"waiting", &now.waiting}, {"secs", &now.secs}, {"to_mark", &now.to_mark}, {"marked", &now.marked}, {"ready", &now.ready},
        {"confirmed", &now.confirmed}, {"yours", (int *)&now.yours}, {"theirs", (int *)&now.theirs}, {"closed", (int *)&now.closed},
        {"marks", (int *)&now.marks}, {"stage", &now.stage}, {"again", &now.again}, {"done", &done_tick}, {"state", &drawn_state}, {"panel_kind", &panel_kind},
        {"id", (int *)&now.id}, {"second", &second}, {"late", &late}, {"late_for", &late_for}, {"out", &out}, {"hand", &tile_hand}, {"rating", &rated[0]},
        {"their_rating", &rated[1]}, {"one", &one}, {"slices", &slices}, {"conn", &conn}, {"quick", &quick}, {"point_on", &point_on}, {"point_to", &point_to}, {"held", &held}, {"there", &there}, {"held_ms", &held_ms}, {"early", &early_ms}, {"black", &black}, {"own", &own}, {"menu", &menu}, {"black_there", &black_there},
        {"first", &first}, {"frames", &frames}, {"from_ms", &from_ms}, {"page_seen", &page_seen}, {"first_ms", &first_ms}, {"first_seen", &first_seen}, {"first_late", &first_late}, {"count_theirs", &count_theirs}};
    strcpy(now.you, "Alpha"); strcpy(now.they, "Bravo"); strcpy(now.turn, "Tab"); strcpy(now.say, "Bravo left");
    for (int i = 1; i < argc; i++) {
        char name[32];
        int v, found = 0;
        if (sscanf(argv[i], "%%31[^=]=%%d", name, &v) != 2) return 2;
        for (size_t j = 0; j < sizeof SET / sizeof *SET; j++) if (!strcmp(name, SET[j].name)) { *SET[j].at = v; found = 1; }
        if (!strcmp(name, "panel")) { panel = (u64)v; found = 1; }
        if (!strcmp(name, "had")) { had = (u64)v; found = 1; }
        if (!strcmp(name, "theirs_had")) { theirs_had = (u64)v; found = 1; }
        if (!found) return 3;
    }
    if (from_ms) first_from = GetTickCount64() - (ULONGLONG)from_ms;
    if (first_ms) first_at = GetTickCount64() - (ULONGLONG)first_ms;
    if (held_ms) held_at = GetTickCount64() - (ULONGLONG)held_ms;
    if (early_ms) set_select_early(); else { int was = page_seen, n = 0; while (n < frames && !shown) { n++; show_placed(NULL, 0); } if (was && shown) page_seen = 1; if (first) printf("after=%%d\ndark=%%d\n", n, dark_ready != 0); }
    if (page_seen != shown) return 5;
    if (early_ms && !shown) return 0;
    printf("tab=%%s\n", tab);
    if (shown) printf("name0=%%s\nname1=%%s\nword=%%s\nwins=%%d %%d\nnumber=%%d %%d\ncolour=%%d %%d\ngame=%%d\nturn=%%d\ndecided=%%d\nlocked=%%d\nbutton=%%d %%d %%d\n"
                      "count=%%d %%d %%d\n", board.name[0], board.name[1], board.word, board.wins[0], board.wins[1], board.number[0], board.number[1],
                      board.colour[0], board.colour[1], board.game, board.turn, board.decided, board.locked, board.mine, board.keys, board.ready,
                      board.to_mark, board.marked, board.check);
    if (slices) {
        printf("vote=%%s|%%d|%%s|%%d|%%d\n", board.hint, board.hint_key, board.notice, board.vote, board.vote_share);
        printf("came=%%d\nsay=%%s\nagain=%%d\npoint=%%d\n", first_came, board.say, board.again, board.point);
        printf("look=%%d\nhand=%%d\nshut=%%d\nmarks=", board.look, board.hand, board.shut);
        for (int k = 0; k < RS_STAGES; k++) printf("%%d", marks[k].kind);
        printf("\n");
        return 0;
    }
    if (shown && board.look == 2) {
        printf("point=%%d\n", board.point);
        printf("key=%%d%%s\none=%%d\nsay=%%s\nsecs=%%d\nunmark=%%d\nrating=%%d %%d\nby=", board.key, board.does, board.one, board.say, board.secs, board.unmark, board.rating[0], board.rating[1]);
        for (int i = 0; i < RS_STAGES; i++) printf("%%d", marks[RS_STAGES - 1 - i].by);
        printf("\nnames=");
        for (int i = 0; i < RS_STAGES; i++) printf("%%s|", names[RS_STAGES - 1 - i]);
        printf("\n");
    }
    for (int i = 0; i < RS_STAGES; i++)
        printf("%%d=%%d|%%d|%%g|%%g|%%d|%%s\n", i, marks[RS_STAGES - 1 - i].kind, marks[RS_STAGES - 1 - i].open, marks[RS_STAGES - 1 - i].x, marks[RS_STAGES - 1 - i].y,
               look[i] == LOOK_CLOSED, notes[RS_STAGES - 1 - i]);
    return 0;
}
"""


POINT = r'''#include <math.h>
#include <stdio.h>
enum { NEW_RAYS, NEW_POINT, NEW_RING, NEW_SPARK, NEW_WAS };
%s
int main(void) {
    PointPiece p[POINT_SPARKS + 8 + 1];
    for (int which = 0; which < 2; which++) for (int who = 1; who <= 2; who++) for (int ms = 0; ms <= POINT_END_MS + 5; ms++) {
        int n = point_pieces(p, &POINT_AT[which], who, ms), was = 0, medal = -1;
        if (n > POINT_SPARKS + 8) return 1;
        for (int i = 0; i < n; i++) {
            if (!(p[i].a >= 0 && p[i].a <= 1.001f && p[i].z > 0 && p[i].z < 3)) { printf("%%d: piece %%d z %%g a %%g\n", ms, p[i].cell, p[i].z, p[i].a); return 2; }
            was += p[i].cell == NEW_WAS;
            if (p[i].cell == NEW_POINT) medal = i;
        }
        if (was != (which ? ms >= POINT_END_MS : ms < POINT_LAND_MS)) return 3;   /* the old count until it lands; the third look: nothing there until then, and it stays */
        if (ms >= POINT_END_MS && n != which) return 4;
        if (ms >= POINT_WAIT_MS && ms < POINT_END_MS && medal < 0) return 5;
        if (ms == POINT_END_MS - 1 && (p[medal].x != POINT_AT[which].x[who - 1] || p[medal].y != POINT_AT[which].y || fabsf(p[medal].z * POINT_Z / POINT_AT[which].z - 1) > 0.001f)) return 6;   /* (as the card has it: it goes unseen) */
    }
    return 0;
}
'''
ENTER = r'''#include "ranked_set.h"
#include "gpu_set_enter.h"
int main(void) {
    EnterParts was = enter_parts(ENTER_PIECES, 0), e = was;
    if (was.ground || was.halves < 960 || was.top < 58 || was.low || enter_ms(ENTER_NONE)) return 1;   /* (nothing of it at first) */
    for (int i = 0; i < RS_STAGES; i++) if (was.seen[i]) return 2;
    for (int ms = 0; ms <= ENTER_MS + 50; ms++, was = e) {
        e = enter_parts(ENTER_PIECES, ms);
        if (e.ground < was.ground || e.halves > was.halves || e.top > was.top || e.low < was.low || e.glow < 0 || e.glow > 1) return 3;
        for (int i = 0; i < RS_STAGES; i++) if (e.stage[i] > was.stage[i] || e.seen[i] < was.seen[i] || (i && e.stage[i] < e.stage[i - 1])) return 4;
        if (ms >= ENTER_COVER_MS && (e.ground < 1 || e.halves > 0)) return 5;                          /* (the held picture goes then) */
        if (enter_black(ms) < 1 && enter_light(ms) > 0) return 6;
        if (ms < ENTER_MS - 100) continue;                                                             /* (it stands still a moment before the point) */
        if (e.top > 0 || e.low < 1 || e.glow > 0 || enter_light(ms) < 1) return 7;
        for (int i = 0; i < RS_STAGES; i++) if (e.stage[i] > 0 || e.seen[i] < 1) return 8;
    }
    e = enter_parts(ENTER_NONE, 0);
    return e.ground == 1 && e.low == 1 && !e.halves && !e.top && !e.glow && !e.stage[RS_STAGES - 1] && e.seen[RS_STAGES - 1] == 1 ? 0 : 9;
}
'''
OUT = r'''#include <stdio.h>
#include <string.h>
#include "ranked_set.h"
#include "set_steps.h"
#include "set_time_out.h"
int main(void) {
    TimeOut t = {0};
    SetSteps s = {.id = 1};
    char line[96];
    int frames;
    strcpy(s.they, "Bravo");
    while (scanf("%d %d %d %d %d %d %d %d %d", &frames, &s.step, &s.phase, &s.my_turn, &s.secs, &s.confirmed, &s.waiting, &s.to_mark, &s.marked) == 9) {
        int from = 0;   /* the first of these frames in which it is out */
        for (int i = 1; i <= frames; i++) if (time_out(&t, &s) && !from) from = i;
        time_out_line(line, sizeof line, &s);
        printf("%d %s\n", from, line);
    }
    return 0;
}
'''


@unittest.skipUnless(HAVE, 'Windows, with clang')
class Alone(unittest.TestCase):
    def runs(self, code):
        with tempfile.TemporaryDirectory() as d:
            r = subprocess.run([build(d, 'alone', code)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout)

    def test_the_point_at_every_moment(self):
        code = (ROOT / 'runtime/gpu_set_point.h').read_text(encoding='utf-8')
        self.runs(POINT % (code[:code.index('static void point_medal(')] + code[code.index('typedef struct { int cell;'):]))

    def test_how_the_page_comes(self):
        self.runs(ENTER)


@unittest.skipUnless(HAVE, 'Windows, with clang')
class Steps(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        places = [x for x in LAYOUT.split('\n') if x.startswith(('#define TILE_W ', '#define TILE_H ', '#define GAP ', '#define ROW_1 ',
                                                                  '#define ROW_2 ', 'static float column(', 'static float row('))]
        at = LAYOUT.index('int set_layout_tile(')
        places.append(LAYOUT[at:LAYOUT.index('\n}\n', at) + 3])
        code = '\n'.join(places) + SELECT[SELECT.index('static int fighter_number('):SELECT.index('static void show(Cpu *c, u64 ui) {')]
        cls.exe = build(cls.tmp.name, 'steps', STEPS % code)

    def board(self, **kw):
        said = dict(dict(id=1, game=2, secs=30, stage=-1, second=1, slices=1, one=1, quick=1, wins=1, to_mark=2), **kw)
        r = subprocess.run([self.exe, *(f'{k}={v}' for k, v in said.items())], capture_output=True, text=True, encoding='utf-8')
        self.assertEqual(r.returncode, 0, r.stderr)
        return dict(x.split('=', 1) for x in r.stdout.splitlines())

    def test_the_point(self):
        """Who won the game before is said while the point is on its way; then the bans."""
        ban, pick = 2, 3
        for phase, mine, point, who in ((ban, 1, 1, 'Alpha'), (ban, 0, 2, 'Bravo'), (pick, 1, 2, 'Bravo'), (pick, 0, 1, 'Alpha')):
            with self.subTest(phase=phase, mine=mine):
                kw = dict(phase=phase, my_turn=mine, can_act=mine)
                out = self.board(point_on=1, **kw)
                self.assertEqual((out['point'], out['turn'], out['say'], out['word'], out['button'].split()[1]),
                                 (str(point), str(point), f'{who} won Game 1!', '', '0'))
                out = self.board(**kw)
                self.assertEqual((out['point'], out['turn'], out['button'].split()[1]), (str(point), '1' if mine else '2', str(mine)))
                self.assertEqual(self.board(quick=0, point_on=1, **kw)['point'], '0')
        self.assertEqual(self.board(phase=1, my_turn=1, game=1, wins=0, point_on=1)['point'], '0')   # (no game before the first)
        self.assertEqual(self.board(phase=ban, my_turn=0, point_to=1)['point'], '1')                  # (as long as the page is up)
        self.assertEqual(self.board(phase=4, stage=3)['point'], '0')                                  # (played again: no steps)

    def test_a_draw(self):
        """A drawn game played again says so, whatever the score, and nobody has won the one before."""
        kw = dict(slices=1, one=1, phase=4, stage=3, secs=-1, yours=0b1, theirs=0b110)
        for game, wins, losses in ((1, 0, 0), (2, 1, 0), (2, 0, 1), (3, 1, 1)):
            for more in ({}, dict(held=1, there=0, black=1)):   # (made under the held picture too)
                out = self.board(game=game, wins=wins, losses=losses, again=1, **kw, **more)
                self.assertEqual(out.get('ready_say', out['say']), f'Game {game} again on the same stage!')
                if not more:
                    self.assertEqual((out['again'], out['point'], out['decided']), ('1', '0', '1'))
        out = self.board(game=2, **kw)
        self.assertEqual((out['again'], out['say']), ('0', 'Game 2 will be played here!'))
        self.assertEqual(self.board(game=2, slices=1, one=1, phase=2, my_turn=1, can_act=1, again=1)['again'], '0')   # (only with a stage)

    def test_the_page_before_its_scene(self):
        """It is made once the lobby has said the step, comes when the held picture is dark, with the point and the closed stages."""
        kw = dict(phase=2, my_turn=1, can_act=1, slices=1, one=1, state=1, closed=0b100)
        for more in (dict(early=100), dict(early=100, held=1), dict(early=379, held=1)):
            out = self.board(**dict(kw, **more))
            self.assertIn('ready', out), self.assertNotIn('look', out)
        out = self.board(**kw, early=380, held=1)
        self.assertEqual((out['look'], out['enter'], out['turn'], out['word'], out['shut'], out['marks']), ('3', '2', '1', '', '2', '005000'))
        for more in (dict(phase=4, stage=3), dict(phase=4), dict(game=1), dict(id=0), dict(state=-1)):   # (the lobby has not said it yet, game 1, the page can't be drawn)
            out = self.board(**dict(kw, **more), early=500, held=1)
            self.assertNotIn('ready', out), self.assertNotIn('look', out)

    def test_black_before_the_page(self):
        """The page waits for the black, which waits for the page's picture; also once the scene is there."""
        kw = dict(phase=2, my_turn=1, can_act=1, slices=1, one=1, state=1, closed=0b100, held=1, black=1)
        for more in (dict(early=100), dict(early=900), dict(held_ms=100, quick=1)):
            out = self.board(**dict(kw, **more))
            self.assertIn('ready', out), self.assertNotIn('next', out), self.assertNotIn('enter', out)
            out = self.board(**dict(kw, **more), there=1)
            self.assertIn('ready', out), self.assertIn('next', out), self.assertNotIn('enter', out)
            out = self.board(**dict(kw, **more), there=1, black_there=1)
            self.assertEqual((out['look'], out['enter']), ('3', '2')), self.assertNotIn('next', out)
        self.assertIn('held', self.board(**kw, there=1, held_ms=2000))      # (it never stays black for good)
        self.assertIn('held', self.board(**kw, there=2, black_there=1))

    def test_the_held_picture(self):
        """The page is made under it, and it goes when that is there, after two seconds, or when no page can be drawn."""
        kw = dict(phase=2, my_turn=1, held=1)                          # (the page comes up over it, and it goes once that covers all)
        for there in 0, 1:
            out = self.board(**kw, state=1, there=there, held_ms=1900)   # (on the clock: the game runs fast under it)
            self.assertNotIn('held', out), self.assertIn('look', out), self.assertEqual(out['enter'], '2')
        for more in (dict(state=1, there=2), dict(held_ms=2000), dict(state=-1)):
            self.assertIn('held', self.board(**dict(kw, **more)))


@unittest.skipUnless(HAVE, 'Windows, with clang')
class TimeOut(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.exe = build(cls.tmp.name, 'out', OUT)

    def told(self, *states):
        """A state: (frames, step, phase, my turn, seconds[, confirmed[, waiting[, to mark[, marked]]]]). -> [(from which frame, the line)]"""
        said = [' '.join(map(str, (*s, *(0, 0, 2, 0)[len(s) - 5:]))) for s in states]
        r = subprocess.run([self.exe], input='\n'.join(said), capture_output=True, text=True, check=True)
        return [(int(line.split(' ', 1)[0]), line.split(' ', 1)[1]) for line in r.stdout.splitlines()]

    def out(self, *states):
        return [n for n, _ in self.told(*states)]

    def test_when(self):
        """This player's at once, the other's a moment later, in case they were in time; until the next step."""
        self.assertEqual(self.out((9, 1, STRIKE, 1, 1), (9, 1, STRIKE, 1, 0), (9, 2, STRIKE, 0, 30)), [0, 1, 0])
        self.assertEqual(self.out((9, 1, STRIKE, 0, 1), (30, 1, STRIKE, 0, 0), (9, 2, STRIKE, 1, 30)), [0, THEIRS, 0])
        self.assertEqual(self.out((THEIRS - 1, 1, STRIKE, 0, 0), (30, 2, STRIKE, 0, 0)), [0, THEIRS])   # (counted anew)
        self.assertEqual(self.out((9, 1, BAN, 1, 0), (9, 1, BAN, 1, 3), (9, 1, BAN, 1, 0)), [1, 0, 1])   # (the lobby's clock is the one that counts)

    def test_not(self):
        """Sent in time, the other game not there yet, no clock, and what is no step of stages."""
        self.assertEqual(self.out((40, 1, STRIKE, 1, 0, 1), (40, 1, STRIKE, 1, 0, 0, 1), (40, 1, STRIKE, 1, -1), (40, 1, FIGHTER, 1, 0), (40, 1, PLAY, 0, 0)), [0] * 5)

    def test_the_words(self):
        """What is chosen at random, for whom, and only what is missing."""
        def say(phase, mine, n, marked=0):
            return self.told((1, 1, phase, mine, 0, 0, 0, n, marked))[0][1]
        self.assertEqual(say(STRIKE, 1, 1), 'Striking 1 stage at random...')
        self.assertEqual(say(STRIKE, 1, 2), 'Striking 2 stages at random...')
        self.assertEqual(say(STRIKE, 1, 2, 1), 'Striking 1 more at random...')
        self.assertEqual(say(BAN, 1, 2), 'Banning 2 stages at random...')
        self.assertEqual(say(BAN, 0, 2, 1), 'Banning 1 more at random for Bravo...')
        self.assertEqual(say(PICK, 1, 1), 'Picking a random stage...')
        self.assertEqual(say(PICK, 0, 1), 'Picking a random stage for Bravo...')
        self.assertEqual(say(STRIKE, 0, 2, 2), "Time's up!")


if __name__ == '__main__':
    unittest.main()
