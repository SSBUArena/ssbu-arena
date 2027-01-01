"""The end of a Ranked set on the stage page (runtime/gpu_set_end.h as it is, around a made-up page, clock and lobby): what comes when,
what is heard, and that it always ends. No game, no picture. Compiler: test_ranked_set.py."""
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from src_cut import HAVE, ROOT  # noqa: E402
from test_ranked_set import build  # noqa: E402

HARNESS = r'''
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "os_types.h"
#include "net_set.h"
#include "ranked_set.h"
#include "gpu_set.h"
#include "set_menu_sound.h"
static u64 t = 100000;
static NetSet lobby;
static u32 tell_lost;
static volatile LONG ending_on, ending_select, way_out_on, between_won, between_score, between_read, banner_seen, banner_a, set_mmr_said;
static volatile LONG64 between_at, between_next, ending_lights;
static struct { int on; } set_notice;
static int page_ok = 1, drawn_after = 100, up, ending, said, seen; static u64 ready_at, black_at, in_at, out_at; static SetBoard on_page; static int band = -1;
enum { SET_SEEN_MS = 1000 };
static ULONGLONG between_now(void) { return t; }
static void out(const char *f, ...) { va_list a; va_start(a, f); printf("%5d ", between_at ? (int)(t - between_at) : -1); vprintf(f, a); va_end(a); printf("\n"); }
int os_log(const char *f, ...) { return 0; }
static int set_banner_on(void) { return 1; }
int set_page_slices(void) { return 1; }
int set_page_enter(void) { return 2; }
int set_board_state(void) { return page_ok < 0 ? -1 : 1; }
int set_closed(void) { return lobby.phase == RS_OVER; }
int net_set_get(NetSet *s) { *s = lobby; return 1; }
void net_set_seen(u32 id) { seen++; out("seen %u", id); }
static void set_left_text(char *to, size_t n, const NetSet *s) { snprintf(to, n, "%s %s", s->why == RS_WHY_YOU_LEFT ? "You" : s->name, s->how_left == RS_HOW_DROPPED ? "disconnected" : s->how_left == RS_HOW_FORFEITED ? "forfeited" : "left"); }
void set_board_ready(const SetBoard *b) { if (!ready_at) ready_at = t; on_page = *b; }
int set_board_there(void) { return page_ok > 0 && ready_at && t - ready_at >= drawn_after; }
void set_between_next(void) { if (!black_at) black_at = t; }
int set_between_black(void) { return black_at && t - black_at >= 300; }
void set_board_enter(int how) { }
void set_board_show(const SetBoard *b, const SetMark m[SET_MARKS]) {
    if (!up) { up = 1; in_at = t; out("page %d-%d rating %d: %s", b->wins[0], b->wins[1], b->rating[0], b->say); }
    else if (strcmp(on_page.say, b->say) || b->key != on_page.key || b->rating[0] != on_page.rating[0]) out("page rating %d %d: %s%s%s", b->rating[0], b->rating[1], b->say, b->key ? " / " : "", b->key ? b->does : "");
    on_page = *b;
}
void set_board_end(int now) { if (up && (now || !out_at)) { out(now ? "page gone" : "page goes"); } if (now) up = 0; else out_at = t; }
int set_board_up(void) { return up && !(out_at && t - out_at >= 300); }
int set_board_band_due(void) { int after = 1080 + (on_page.point ? 2100 : 200); return up && t - in_at >= after ? (int)(t - in_at) - after : -1; }
void set_board_band(int ms) { band = ms; }
int set_board_point_heard(void) { int ms = up && on_page.point ? (int)(t - in_at) - 1080 : -1; return ms < 120 || ms >= 1900 ? 0 : ms < 900 ? 1 : 2; }
unsigned set_banner_moved(unsigned was, unsigned now, int ms) { unsigned all = now > was ? now - was : was - now; return ms < 1150 ? 0 : ms >= 2300 ? all : all * (unsigned)(ms - 1150) / 1150; }
void set_end_sound(int which) { static int ticks; if (which == END_SOUND_TICK) { ticks++; return; } if (which >= END_SOUND_UP) printf("      ticks %d\n", ticks); out("heard %s", which == END_SOUND_POINT ? "point" : which == END_SOUND_LANDS ? "lands" : which == END_SOUND_UP ? "up" : "down"); }
static void set_end_say(const NetSet *s) { out("said in words"); }
static void set_end_shown(const NetSet *s) { }
void set_between_end(const char *why) { out("over: %s", why); between_at = 0; }
void ovl_rect(float x, float y, float w, float h, u32 c) { }
#define OVL_RGBA(r, g, b, a) ((u32)(a) << 24)
#include "gpu_set_end.h"
int main(int argc, char **argv) {   /* why how wins losses was now, the fighter select after, A at.. */
    SetBoard who = {.name = {"Alpha", "Bravo"}, .number = {1, 2}, .rating = {0, 1400}};
    int select = atoi(argv[7]);
    lobby = (NetSet){.id = 7, .phase = RS_OVER, .why = atoi(argv[1]), .how_left = atoi(argv[2]), .wins = atoi(argv[3]), .losses = atoi(argv[4]), .mmr_was = atoi(argv[5]), .mmr = atoi(argv[6])};
    snprintf(lobby.name, sizeof lobby.name, "Bravo");
    for (int i = 8; i < argc; i++) { if (!strcmp(argv[i], "broken")) page_ok = -1; if (!strcmp(argv[i], "never")) page_ok = 0; if (!strncmp(argv[i], "theirs", 6)) lobby.theirs_new = atoi(argv[i] + 6); }
    int due = set_ending_due();
    if (page_ok < 0) { printf("due %d\n", due); page_ok = 0; }
    else if (due != 1) { printf("due %d\n", due); return 0; }
    if (!set_ending_begin(&who)) return 1;
    u64 from = t;
    for (; t < from + 60000; t += 16) {
        if (select >= 0 && t - from >= select) ending_select = 1;
        for (int i = 8; i < argc; i++) { int at = atoi(argv[i]); if (at > 0 && (int)(t - from) / 16 == at / 16 && banner_seen) banner_a = 1; }
        ending_follow();
        if (!ending_on) { ending_follow(); printf("band %d seen %d\n", band, seen); return 0; }
    }
    printf("it never ended\n");
    return 0;
}
'''


@unittest.skipUnless(HAVE, 'Windows, with clang')
class End(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        cls.addClassCleanup(cls.dir.cleanup)
        cls.exe = build(cls.dir.name, 'end', HARNESS)

    def play(self, *a):
        r = subprocess.run([self.exe, *map(str, a)], capture_output=True, text=True, timeout=60)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        return r.stdout.splitlines()

    @staticmethod
    def why(name):
        """a value of the RS_WHY_ or RS_HOW_ enum"""
        for p in (ROOT / 'runtime').glob('*.h'):
            for m in re.finditer(r'enum(?:\s+\w+)?\s*\{([^}]*)\}', re.sub(r'/\*.*?\*/', '', p.read_text(encoding='utf-8', errors='ignore'), flags=re.S)):
                n = -1
                for item in filter(None, (x.strip() for x in m.group(1).split(','))):
                    key, _, value = (x.strip() for x in item.partition('='))
                    if value and not value.lstrip('-').isdigit():
                        break
                    n = int(value) if value else n + 1
                    if key == name:
                        return n
        raise KeyError(name)

    def text(self, *a):
        return [x[6:] if x[:5].strip().lstrip('-').isdigit() else x for x in self.play(*a)]

    def test_won(self):
        got = self.text(self.why('RS_WHY_WON'), 0, 2, 1, 1532, 1548, 3000, 'theirs1384')
        ticks = got.pop(next(i for i, x in enumerate(got) if x.strip().startswith('ticks')))
        self.assertIn(int(ticks.split()[1]), range(10, 17))
        self.assertEqual(got, ['page 2-1 rating 1532: Alpha won Game 3!', 'heard point', 'heard lands', 'page rating 1532 1400: Alpha won the set 2-1!', 'seen 7', 'heard up',
                               'page rating 1548 1384: Alpha won the set 2-1! / Continue', 'page goes', 'page gone', 'over: the fighter select is shown', 'band -1 seen 1'])

    def test_lost(self):
        got = self.text(self.why('RS_WHY_LOST'), 0, 0, 2, 1500, 1484, 3000)
        self.assertEqual(got[0], 'page 0-2 rating 1500: Bravo won Game 2!')
        self.assertIn('heard down', got)
        self.assertNotIn('heard up', got)
        # (an older lobby doesn't say the other's new one: it stays)
        self.assertIn('page rating 1484 1400: Bravo won the set 2-0! / Continue', got)

    def test_a_player_forfeited(self):
        """no point: the game was not won"""
        got = self.text(self.why('RS_WHY_THEY_LEFT'), self.why('RS_HOW_FORFEITED'), 1, 0, 1500, 1516, 3000)
        self.assertEqual(got[0], 'page 1-0 rating 1500: Bravo forfeited the set')
        self.assertNotIn('heard point', got)
        self.assertIn('page rating 1516 1400: Bravo forfeited the set / Continue', got)

    def test_no_change(self):
        """a set that isn't rated: the count is silent"""
        got = self.text(self.why('RS_WHY_WON'), 0, 2, 0, 1500, 1500, 3000)
        self.assertFalse([x for x in got if x in ('heard up', 'heard down')])

    def end_at(self, *a):
        return int(next(x for x in self.play(*a) if 'over:' in x)[:5])

    def test_a_press(self):
        """A once: the count is done; again: on to the fighter select, as soon as it is there"""
        won = (self.why('RS_WHY_WON'), 0, 2, 0, 1500, 1516)
        plain = self.end_at(*won, 3000)
        self.assertLess(plain, 8600)
        self.assertLess(self.end_at(*won, 3000, 4400, 5000), plain - 2000)
        self.assertGreater(self.end_at(*won, 12000, 4400, 5000), 12400)         # (not before the select is there)
        self.assertLess(self.end_at(*won, 12000, 4400, 5000), 13000)

    def test_it_always_ends(self):
        won = (self.why('RS_WHY_WON'), 0, 2, 0, 1500, 1516)
        self.assertIn('over: no fighter select came', self.text(*won, -1))
        self.assertEqual(self.text(*won, 3000, 'never')[-3:], ['said in words', 'over: the page did not come', 'band -1 seen 0'])
        self.assertEqual(self.text(*won, 3000, 'broken')[0], 'due -1')

    def test_what_has_no_page(self):
        self.assertEqual(self.text(self.why('RS_WHY_CANCELLED'), 0, 1, 0, 1500, 1500, 3000), ['due -1'])
        self.assertEqual(self.text(self.why('RS_WHY_YOU_LEFT'), self.why('RS_HOW_DROPPED'), 1, 0, 1500, 1484, 3000), ['due -1'])
        self.assertEqual(self.text(self.why('RS_WHY_WON'), 0, 2, 0, 9990, 10006, 3000), ['due -1'])


if __name__ == '__main__':
    unittest.main()
