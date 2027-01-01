"""Between two games of a Ranked set (runtime/set_flow.c, hle_set_skip.c, hle_set_between.c as they are, around a made-up game): the results
left out once the fight's RESULT is on the way, the waiting stage left out, "Rematch?" answered, no sudden death; and the sound and the
darkness of the picture held meanwhile (audio_fade.h, set_between_black.h). No game, no lobby. Compiler: test_ranked_set.py."""
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from src_cut import HAVE, ROOT  # noqa: E402
from test_ranked_set import build  # noqa: E402

FILES = ('set_flow.c', 'hle_set_skip.c', 'hle_set_between.c')
PORT = r'''/* in os_port.h's place: the game's memory is 64 KB here */
#pragma once
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "runtime.h"
#include "os_types.h"
typedef Ctx Cpu;
extern u8 mem[0x10010];
extern u64 now_ms;
#define GA(a) (a)
#define AT(t, a) (*(t *)(mem + ((a) & 0xffff)))
#define ld8(a) AT(u8, a)
#define ld16(a) AT(u16, a)
#define ld32(a) AT(u32, a)
#define ld64(a) AT(u64, a)
#define st8(a, v) (void)(AT(u8, a) = (u8)(v))
#define st16(a, v) (void)(AT(u16, a) = (u16)(v))
#define st32(a, v) (void)(AT(u32, a) = (u32)(v))
#define st64(a, v) (void)(AT(u64, a) = (u64)(v))
#define GetTickCount64() now_ms
#define HLE_WRAP(addr) void f_##addr##_orig(Cpu *c); void hle_wrap_##addr(Cpu *c)
void rt_call(Cpu *c, u64 a);
static inline u64 fight_hash40(const char *s) { return s[11] | (u64)strlen(s) << 32; }   /* (told apart is all that is wanted) */
u64 rt_symbol(const char *name);
u64 rt_now_ns(void);
int os_log(const char *fmt, ...);
'''
GAME = r'''
#include "os_port.h"
#include <stdarg.h>
#include "net_set.h"
#include "gpu_set.h"
#include "ranked_set.h"
#include "hle_set_select.h"
#include "set_flow.h"
u8 mem[0x10010]; u64 now_ms = 1000;
enum { MGR_AT = 0x100, MGR = 0x110, IMPL = 0x200, OWNER = 0x400, CARD = 0x4000, UPS = 0x600, PART = 0x700, STATES = 0x720, SEQ = 0x800, Q = 0x900, R = 0x1000,
       NODE_1 = 0x1800, NODE_2 = 0x1840, CURTAIN = 0x1900, TABLE = 0x1a00, START = 0x1b00, REMATCH = 0x1c00, ASK = 0x1d00, HOLDER = 0x1e00 };
static int versus, page = -1, sets = 1, called_off, closed, owns, scene, held, noted, early, steps_run; static u64 clears_at; static NetSet net; static SetMatch match;
int os_log(const char *f, ...) { return 0; }
u64 rt_now_ns(void) { return now_ms * 1000000; }
u64 rt_symbol(const char *n) { return strstr(n, "SingletonI") ? MGR_AT : strstr(n, "is_result_mode") ? ASK : 0; }
void rt_call(Cpu *c, u64 a) {
    if (a == START) { printf("curtain%s ", c->x[0] == CURTAIN ? "" : "?"); c->x[0] = c->x[5] = 99; }
    else if (a == ASK) { c->x[0] = scene; c->x[5] = 98; }
    else printf("call? ");
}
int ranked_sets_on(void) { return sets; }
int net_set_end2(void) { return sets; }
int set_quick(void) { return sets; }
int set_closed(void) { return closed; }
int set_match(SetMatch *m) { if (!match.on) return 0; if (m) *m = match; return 1; }
int net_set_get(NetSet *o) { *o = net; return sets; }
int set_results_cover(void) { if (!called_off) return 0; printf("covered "); return 1; }
void set_results_cover_read(void) { printf("cover-read "); }
int set_between_held(void) { return held; }
void set_between_begin(int won, int mine, int theirs, int game) { if (!held) printf("held won=%d %d-%d game=%d ", won, mine, theirs, game); held = 1; noted = 1; }
void set_between_read(void) { printf("read "); }
void set_results_frame(int n) { printf("scene=%d ", n); }
int set_ending_due(void) { return closed ? page : page < 0 ? -1 : 0; }
int set_end_page(void) { printf("end-page "); return 1; }
void set_select_early(void) { early++; }
int set_versus_takes(void) { return versus; }
static int hand_put; int set_hand_put(void) { return hand_put; }
int set_leave_wait(void) { return owns && now_ms < clears_at; }
void hle_wrap_710150e5f0(Cpu *); void hle_wrap_7102318d30(Cpu *); void hle_wrap_71016ad190(Cpu *); void hle_wrap_71015792f0(Cpu *); void hle_wrap_71016aced0(Cpu *);
void hle_wrap_7103313970(Cpu *); void f_7103313970_orig(Cpu *c) { c->x[0] = 1; } void hle_wrap_71032e5e10(Cpu *); void hle_wrap_7103290ba0(Cpu *); void hle_wrap_710147f960(Cpu *); void hle_wrap_710147f480(Cpu *);
void f_710150e5f0_orig(Cpu *c) { steps_run++; c->x[0] = 1; }
void f_7102318d30_orig(Cpu *c) { }
void f_71016ad190_orig(Cpu *c) { printf("renewed "); }
void f_71015792f0_orig(Cpu *c) { }                       /* x0 is its answer already */
void f_71016aced0_orig(Cpu *c) { }                       /* (the same) */
static int asks = 1, takes;
void f_7103290ba0_orig(Cpu *c) { printf("popup "); c->x[0] = 1; }
void f_710147f960_orig(Cpu *c) { printf("start "); c->x[1] = asks ? 0x58ffff1cb2b11288ull : 5; hle_wrap_7103290ba0(c); }
void f_710147f480_orig(Cpu *c) { takes++; }
void f_71032e5e10_orig(Cpu *c) {                         /* the card, of what the select and the rules say now */
    printf("card %d/%d %d/%d kind %d stocks %d time %d ", (int)ld64(0x71053077b0ull), ld8(0x71053077b8ull), (int)ld64(0x7105307978ull), ld8(0x7105307980ull),
           ld8(0x7105309975ull), ld8(0x710530997aull), ld16(0x7105309978ull));
    st64(HOLDER + 0x80, CARD); st8(CARD + 0xfc4, 1); st8(CARD + 0xfc5, 1);
}
static void begin(void) {
    st64(0x71052c25d0ull, HOLDER + 0x40); st64(HOLDER + 0x48, R);
    st32(R + 0x340, 1); st32(R + 0x33c, 2); st32(R + 0x2f0 + 8, 1);
    st64(R + 0x10, NODE_1); st64(NODE_1, NODE_2); st64(NODE_1 + 0x10, 0x5500148c4f3360ull); st64(NODE_1 + 0x18, CURTAIN);
    st64(NODE_2, 0); st64(NODE_2 + 0x10, 0x770012f0ece0c7ull); st64(NODE_2 + 0x18, REMATCH);
    st64(CURTAIN, TABLE); st64(TABLE + 0x20, START); st8(CURTAIN + 8, 0); st8(REMATCH + 0xa, 0);
    st64(MGR_AT, MGR); st64(MGR, IMPL); st8(IMPL + 0xd2, 1);
    held = 0; early = 0;
}
int main(void) {
    char line[200], word[100]; int a, b, d;
    begin();
    while (fgets(line, sizeof line, stdin)) {
        Cpu c; memset(&c, 0, sizeof c);
        if (sscanf(line, "game %d %d %d", &a, &b, &d) == 3) {
            net.id = 5; net.phase = RS_PLAY; net.wins = b; net.losses = d; match = (SetMatch){1, 3, a, 3, 420, 5};
            begin(); set_flow_setup(); set_flow_begin(); printf("fight=%d stage=%d", rb_set_fight(), rb_set_stage_on());
        } else if (!strncmp(line, "other", 5)) { begin(); set_flow_setup(); printf("fight=%d", rb_set_fight()); }
        else if (!strncmp(line, "not agreed", 10)) { set_flow_none("its match was not agreed"); printf("fight=%d", rb_set_fight()); }
        else if (sscanf(line, "conduct %d", &a) == 1) { now_ms += 60000; c.x[0] = a; hle_wrap_71016aced0(&c); printf("%d", (int)c.x[0]); }
        else if (sscanf(line, "flag %d", &a) == 1) { st8(IMPL + 0xd2, a); continue; }
        else if (sscanf(line, "phase %d", &a) == 1) { net.phase = a; continue; }
        else if (sscanf(line, "called off %d", &a) == 1) { called_off = a; continue; }
        else if (sscanf(line, "closed %d", &a) == 1) { closed = a; continue; }
        else if (sscanf(line, "page %d", &a) == 1) { page = a; continue; }          /* 1: a set's end has its page */
        else if (sscanf(line, "room %d %d", &a, &b) == 2) { owns = a; clears_at = now_ms + b; continue; }
        else if (sscanf(line, "said %d %d", &a, &b) == 2) { set_flow_end(a, b); printf("ended=%d stage=%d", rb_set_ended(), rb_set_stage_on()); }
        else if (sscanf(line, "results %d %d", &a, &scene) == 2) {      /* so many frames of the results' step, the winner's scene or not */
            steps_run = 0;
            for (int i = 0; i < a; i++) { now_ms += 16; c.x[0] = 7; c.x[5] = 5; hle_wrap_710150e5f0(&c); if (c.x[0] != 1 || c.x[5] != 5) printf("registers? "); }
            printf("ran=%d step=%d start=%d yes=%d", steps_run, ld32(R + 0x2f8), ld8(CURTAIN + 8), ld8(REMATCH + 0xa));
        } else if (!strncmp(line, "lost", 4)) { st64(R + 0x10, 0); continue; }                  /* the parts are not found */
        else if (!strncmp(line, "clean", 5)) { set_flow_results_over(); printf("."); }
        else if (sscanf(line, "sequence %d %d", &a, &b) == 2) {         /* the state that ran, and what it asks for */
            st64(SEQ + 0xe8, Q); st32(Q + 0x178, a); st32(Q + 0x174, 1); st32(Q + 0x128 + 4, b); st32(Q + 0x128 + 8, 0);
            c.x[0] = SEQ; early = 0; hle_wrap_7102318d30(&c); printf("at=%d %d %d early=%d", ld32(Q + 0x174), ld32(Q + 0x12c), ld32(Q + 0x130), early);
        } else if (sscanf(line, "words %d", &a) == 1) { st64(0x71052c2950ull, a); hle_wrap_71016ad190(&c); printf("."); }
        else if (sscanf(line, "tie %d", &a) == 1) { now_ms += 60000; c.x[0] = a; hle_wrap_71015792f0(&c); printf("%d", (int)c.x[0]); }
        else if (sscanf(line, "sound %d %s", &versus, word) == 2) { c.x[0] = 7; c.x[1] = fight_hash40(word) | 0x110000000000ull; hle_wrap_7103313970(&c); printf("%d", (int)c.x[0]); }
        else if (sscanf(line, "put %d", &a) == 1) { hand_put = a; continue; }
        else if (sscanf(line, "asks %d", &a) == 1) { asks = a; continue; }
        else if (sscanf(line, "rematch %d %d", &a, &b) == 2) {          /* this game owns the room; the other leaves after so many ms */
            u64 from = now_ms; owns = a; clears_at = now_ms + b; takes = 0;
            st64(0x710532e820ull, HOLDER + 0x60); st64(HOLDER + 0x68, UPS); st32(UPS + 0x118, 0); st64(PART + 0x10, STATES);
            c.x[0] = PART; hle_wrap_710147f960(&c);
            for (; !takes && now_ms < from + 20000; now_ms += 10) { memset(&c, 0, sizeof c); c.x[0] = STATES; hle_wrap_710147f480(&c); if (takes) break; }
            printf("answer=%d after=%d", ld32(UPS + 0x118), (int)(now_ms - from));
        } else if (!strncmp(line, "card", 4)) {                         /* the select had 1/1 and 2/2, 5 stocks and 480 s; the match has 11/3 and 12/4 */
            st64(OWNER + 0xa8, HOLDER); st64(HOLDER + 0x80, 0);
            for (int i = 0; i < 2; i++) { u64 p = 0x7105307798ull + 0x1c8 * i, m = 0x71052c41b0ull + 0x580 + 0x260 * i;
                st32(p + 8, 0); st64(p + 0x18, i + 1); st8(p + 0x20, i + 1); st64(m, 11 + i); st8(m + 0x19, 3 + i); }
            st8(0x7105309975ull, 3); st16(0x7105309978ull, 480); st8(0x710530997aull, 5); st32(0x71052c41b0ull + 0x48, 180 * 60); st8(0x71052c41b0ull + 0x4c, 1);
            c.x[0] = OWNER; hle_wrap_71032e5e10(&c);
            printf("items=%d after %d/%d stocks %d time %d", ld8(CARD + 0xfc4), (int)ld64(0x71053077b0ull), ld8(0x71053077b8ull), ld8(0x710530997aull), ld16(0x7105309978ull));
        } else return 2;
        printf("\n");
    }
    return 0;
}
'''
FADE = r'''#include <stdio.h>
#include "audio_fade.h"
int main(int argc, char **argv) {   /* 10 ms at a time: shown 2, hidden 10, shown 40; the first and last sample of each. An argument: the page's song ends the hold */
    float gain = 1;
    for (int n = 0; n < 52; n++) {
        short s[960];
        for (int i = 0; i < 960; i++) s[i] = i & 1 ? -10000 : 10000;
        audio_fade(s, 480, n >= 2 && n < 12, argc > 1 ? FADE_SONG : FADE_IN, &gain);
        printf("%d %d %d\n", s[0], s[958], s[959]);
    }
    return 0;
}
'''
BLACK = r'''#include "set_between_black.h"
int main(void) {
    for (int next = -1; next < 3000; next += next < 0 ? 1 : 37) {
        unsigned was = 0;
        int black_at = -1;
        for (int ms = 0; ms < 5000; ms++) {
            unsigned is = black_of(ms, next);
            if (is < was || is > was + 3) return 1;                       /* (darker only, and never at a jump) */
            if ((next < 0 || ms < next) && is > BLACK_SOME) return 2;     /* (the fight is still seen while nothing else is there) */
            if (is == 255 && black_at < 0) black_at = ms;
            if (black_stood(ms, next) && (is < 255 || ms < black_at + BLACK_STAYS_MS)) return 3;
            was = is;
        }
        if (next < 0 ? was < 100 || was == 255 : was < 255 || !black_stood(next + BLACK_MS + BLACK_STAYS_MS, next)) return 4;
    }
    return black_of(BLACK_MS, 0) == 255 && black_stood(BLACK_MS + BLACK_STAYS_MS, 0) ? 0 : 5;
}
'''
OUT = 'read ran=1 step=22 start=1 yes=7'
AS_EVER = 'step=1 start=0 yes=0'


@unittest.skipUnless(HAVE, 'Windows, with clang')
class Between(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        d = Path(cls.tmp.name)
        (d / 'os_port.h').write_text(PORT, encoding='utf-8')
        for f in FILES:
            shutil.copy(ROOT / 'runtime' / f, d / f)
        cls.exe = build(d, 'between', GAME, *(d / f for f in FILES))

    def play(self, *lines):
        r = subprocess.run([self.exe], input='\n'.join(lines) + '\n', capture_output=True, text=True, timeout=60)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        return r.stdout.splitlines()

    def test_the_results_are_left_out(self):
        """After a game the set goes on from, whoever won it: at the first step once the RESULT is on the way, one time."""
        for won, score in ((1, '1-0'), (0, '0-1'), (-1, '0-0')):
            got = self.play('game 1 0 0', 'flag 0', f'said {won} 0', 'results 1 0', 'results 5 1')
            self.assertEqual(got, ['fight=1 stage=1', 'ended=0 stage=0', f'held won={won} {score} game=1 curtain {OUT}', 'ran=5 step=22 start=1 yes=7'])
        self.assertIn('held won=0 1-1 game=2', self.play('game 2 1 0', 'flag 0', 'said 0 0', 'results 1 0')[-1])

    def test_not_after_the_last(self):
        for game, won, left in (('2 1 0', 1, 0), ('2 0 1', 0, 0), ('3 1 1', 1, 0), ('3 1 1', 0, 0), ('1 0 0', 1, 1)):
            got = self.play(f'game {game}', 'flag 0', f'said {won} {left}', 'results 3 0')
            self.assertEqual(got[1:], ['ended=1 stage=0', f'ran=3 {AS_EVER}'])
        self.assertEqual(self.play('game 3 1 1', 'flag 0', 'said -1 0', 'results 1 0')[1], 'ended=0 stage=0')     # (a draw: again)
        self.assertEqual(self.play('game 1 0 0', 'phase 6', 'flag 0', 'said 1 0')[1], 'ended=1 stage=0')          # (called off by then)
        self.assertEqual(self.play('game 1 0 0', 'closed 1', 'flag 0', 'said 1 0', 'results 2 0')[2], f'ran=2 {AS_EVER}')

    def test_the_end_has_a_page(self):
        """After the last game, once the lobby has said the end: the page, and the results are left out with No. The room's owner waits for the other."""
        last = ('page 1', 'game 2 1 0', 'flag 0', 'said 1 0')
        self.assertEqual(self.play(*last, 'results 3 0', 'closed 1', 'results 1 0', 'results 3 1')[2:],
                         [f'ran=0 {AS_EVER}', 'end-page curtain read ran=1 step=22 start=1 yes=1'.replace('read ', 'cover-read '), 'ran=3 step=22 start=1 yes=1'])
        for leaves, frames in ((800, 49), (60000, 250)):
            got = self.play(*last, 'closed 1', f'room 1 {leaves}', 'results 400 0')[-1]
            self.assertEqual(got, f'end-page curtain cover-read ran={400 - frames} step=22 start=1 yes=1')
        self.assertEqual(self.play(*last, 'results 400 0')[-1], f'ran=150 {AS_EVER}')               # (nothing said in 4 s: the game's own way)
        self.assertEqual(self.play(*last, 'results 400 0', 'closed 1', 'results 9 0')[-1], f'ran=9 {AS_EVER}')   # (and it stays that)
        self.assertEqual(self.play('page 1', 'game 1 0 0', 'closed 1', 'flag 0', 'said 0 0', 'results 1 0')[-1], 'end-page curtain cover-read ran=1 step=22 start=1 yes=1')   # (they forfeited)

    def test_a_set_called_off_is_left_at_once(self):
        got = self.play('page -1', 'game 1 0 0', 'phase 6', 'closed 1', 'called off 1', 'flag 0', 'said 1 0', 'results 1 0', 'results 2 1', 'clean')
        self.assertEqual(got[2:], ['covered curtain cover-read ran=1 step=22 start=1 yes=1', 'ran=2 step=22 start=1 yes=1', '.'])

    def test_they_wait_for_the_result(self):
        """Not while the fight's flag is on: the rollback may run that frame again. And not for ever."""
        self.assertEqual(self.play('game 1 0 0', 'results 3 0')[1], f'ran=3 {AS_EVER}')
        self.assertEqual(self.play('game 1 0 0', 'flag 0', 'results 2 0', 'said 1 0', 'results 1 0')[1:],
                         [f'ran=0 {AS_EVER}', 'ended=0 stage=0', f'held won=1 1-0 game=1 curtain {OUT}'])
        self.assertEqual(self.play('game 1 0 0', 'flag 0', 'results 100 0')[1], f'ran=40 {AS_EVER}')

    def test_other_fights(self):
        self.assertEqual(self.play('other', 'flag 0', 'said 1 0', 'results 2 1', 'tie 1', 'sequence 5 3'),
                         ['fight=0', 'ended=0 stage=0', f'ran=2 {AS_EVER}', '1', 'at=1 3 0 early=0'])
        self.assertEqual(self.play('game 1 0 0', 'flag 0', 'said 1 0', 'other', 'flag 0', 'results 2 0')[-1], f'ran=2 {AS_EVER}')
        self.assertEqual(self.play('game 1 0 0', 'lost', 'flag 0', 'said 1 0', 'results 2 0')[-1], f'ran=2 {AS_EVER}')

    def test_the_waiting_stage_is_left_out(self):
        head = ('game 1 0 0', 'flag 0', 'said 1 0', 'results 1 0')
        self.assertEqual(self.play(*head, 'sequence 5 3', 'sequence 5 5', 'sequence 4 3')[3:],
                         ['at=2 4 12 early=1', 'at=1 5 0 early=1', 'at=1 3 0 early=1'])
        self.assertEqual(self.play(*head, 'closed 1', 'sequence 5 3')[-1], 'at=1 3 0 early=0')       # (called off meanwhile: the game's own way)
        self.assertEqual(self.play('words 0', 'words 1'), ['.', 'renewed .'])

    def test_no_sudden_death(self):
        self.assertEqual(self.play('game 1 0 0', 'tie 1', 'tie 0')[1:], ['0', '0'])

    def test_no_misconduct(self):
        """The game's own misconduct check: 0 for the whole of a set's fight, also once the lobby has ended the set and in a match that was
        not agreed on; as the game has it in every other fight, and in the waiting stage after it."""
        self.assertEqual(self.play('conduct 6', 'game 1 0 0', 'conduct 6', 'conduct 0', f'phase {6}', 'conduct 6', 'said 1 0', 'conduct 2', 'other', 'conduct 6',
                                   f'phase {4}', 'game 2 1 0', 'not agreed', 'conduct 6', 'other', 'conduct 9'),
                         ['6', 'fight=1 stage=1', '0', '0', '0', 'ended=1 stage=0', '0', 'fight=0', '6', 'fight=1 stage=1', 'fight=0', '0', 'fight=0', '9'])

    def test_rematch(self):
        """After the set's last results: No, and the room's owner takes it once the other player is out, or after 4 s."""
        last = ('game 2 1 0', 'flag 0', 'said 1 0')
        for owns, leaves, after in ((1, 700, 700), (1, 60000, 4000), (0, 60000, 0), (1, 0, 0)):
            self.assertEqual(self.play(*last, f'rematch {owns} {leaves}')[-1], f'start answer=1 after={after}')
        self.assertEqual(self.play('game 1 0 0', 'flag 0', 'said 1 0', 'rematch 1 60000')[-1], 'start answer=2 after=0')
        self.assertEqual(self.play('game 1 0 0', 'flag 0', 'said 1 0', 'closed 1', 'rematch 0 0')[-1], 'start answer=1 after=0')
        self.assertEqual(self.play(*last, 'asks 0', 'rematch 1 60000')[-1], 'start popup answer=0 after=0')
        self.assertEqual(self.play('other', 'rematch 1 60000')[-1], 'start popup answer=0 after=0')

    def test_the_winners_scene(self):
        """The band for the set's end counts from the winner's scene on, after the set's last game alone."""
        self.assertEqual(self.play('game 2 1 0', 'flag 0', 'said 1 0', 'results 2 0', 'results 2 1', 'clean', 'results 1 1', 'clean')[2:],
                         [f'ran=2 {AS_EVER}', f'scene=1 scene=2 ran=2 {AS_EVER}', 'scene=-1 .', f'ran=1 {AS_EVER}', '.'])

    def test_a_set_called_off_has_no_winners_scene(self):
        """Black over it, from its first frame or from the lobby's word on; and what is under it counts as read once it is over."""
        ended = ('game 1 0 0', 'phase 6', 'called off 1', 'flag 0', 'said 1 0')
        self.assertEqual(self.play(*ended, 'results 2 0', 'results 2 1', 'clean')[2:], [f'ran=2 {AS_EVER}', f'scene=1 covered scene=2 ran=2 {AS_EVER}', 'scene=-1 cover-read .'])
        self.assertEqual(self.play('game 2 1 0', 'flag 0', 'said 1 0', 'results 1 1', 'called off 1', 'closed 1', 'results 2 1')[2:],
                         [f'scene=1 ran=1 {AS_EVER}', f'scene=2 covered scene=3 ran=2 {AS_EVER}'])
        self.assertNotIn('covered', ''.join(self.play('other', 'called off 1', 'closed 1', 'flag 0', 'results 2 1')))

    def test_the_versus_card(self):
        """The match's fighters, costumes, stocks and time, without items; the select's own are put back."""
        self.assertEqual(self.play('game 1 0 0', 'card')[1], 'card 11/3 12/4 kind 1 stocks 1 time 180 items=0 after 1/1 stocks 5 time 480')
        self.assertIn('card 1/1 2/2 kind 3 stocks 5 time 480 items=1', self.play('other', 'card')[1])

    def test_the_cards_sounds(self):
        """Not played while the versus screen covers it; without that screen, and in every other fight, as the game has them. No other sound is touched."""
        for name in ('mark', 'mark_fast', 'silhouette', 'display', 'envi'):
            ask = f'se_matchup_{name}'
            self.assertEqual(self.play('game 1 0 0', f'sound 2 {ask}', f'sound 1 {ask}', f'sound 0 {ask}', 'other', f'sound 2 {ask}')[1:], ['0', '0', '1', 'fight=0', '1'], name)
        self.assertEqual(self.play('game 1 0 0', 'sound 2 se_system_fixed_l', 'sound 2 se_matchup_winning')[1:], ['1', '1'])

    def test_the_cursor_put_without_a_press_is_silent(self):
        self.assertEqual(self.play('sound 0 se_system_cursor', 'put 1', 'sound 0 se_system_cursor', 'sound 0 se_system_allbattle_countup', 'put 0', 'sound 0 se_system_cursor'), ['1', '0', '1', '1'])


@unittest.skipUnless(HAVE, 'Windows, with clang')
class Held(unittest.TestCase):
    def test_the_sound(self):
        with tempfile.TemporaryDirectory() as d:
            exe = build(d, 'fade', FADE)
            got, song = ([tuple(map(int, x.split())) for x in subprocess.run([exe, *a], capture_output=True, text=True, check=True).stdout.splitlines()]
                         for a in ([], ['song']))
        self.assertEqual((song[:12], song[14:]), (got[:12], [(10000, 10000, -10000)] * 38))   # (20 ms: its first note is not lost)
        self.assertEqual(got[:2], [(10000, 10000, -10000)] * 2)
        self.assertEqual(got[8:12], [(0, 0, 0)] * 4)                       # (60 ms)
        self.assertEqual(got[38:], [(10000, 10000, -10000)] * 14)          # (250 ms)
        level = [x for a, b, _c in got for x in (a, b)]
        self.assertLess(max(abs(a - b) for a, b in zip(level, level[1:])), 1700)   # (no jump)

    def test_the_darkness(self):
        with tempfile.TemporaryDirectory() as d:
            self.assertEqual(subprocess.run([build(d, 'black', BLACK)]).returncode, 0)


if __name__ == '__main__':
    unittest.main()
